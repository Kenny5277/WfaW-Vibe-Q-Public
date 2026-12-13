#pragma once
#include "EqState.h"
#include "HybridGain.h"
#include "ReplayGain.h"
#include "StereoCovarianceSpectrum.h"
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

namespace wfaw::gain {

struct ResponseBands
{
    std::array<dsp::BandSpec, dsp::bandCount> bands{};
    std::array<routing::Placement, dsp::bandCount> placements{};
    std::size_t count{};
    bool mixed{};

    std::span<const dsp::BandSpec> specs() const { return {bands.data(), count}; }
    auto ordered() const noexcept
    {
        std::array<routing::RoutedBand, dsp::bandCount> result{};
        for (std::size_t i = 0; i < count; ++i) result[i] = {placements[i], bands[i]};
        return result;
    }
    bool operator==(const ResponseBands& other) const
    {
        return count == other.count && mixed == other.mixed
            && std::equal(placements.begin(), placements.begin() + count, other.placements.begin())
            && std::equal(bands.begin(), bands.begin() + count, other.bands.begin(), dsp::sameSpec);
    }
};

inline ResponseBands audibleBands(const dsp::EqTargets& eq, double rate, unsigned channels = 2)
{
    using Shape = dsp::FilterShape;
    ResponseBands result;
    for (const auto& target : eq.bands)
    {
        if (!dsp::active(target) || (channels == 1 && !routing::monoActive(target.placement))) continue;
        auto band = target.spec;
        const bool cut = band.shape == Shape::lowCut || band.shape == Shape::highCut;
        if (!cut && band.gainDb == 0) continue;
        band.frequencyHz = std::min(band.frequencyHz, .49 * rate);
        if (cut) band.gainDb = 0;
        if (band.shape != Shape::bell) band.q = 1;
        auto placement = channels == 1 ? routing::Placement::stereo : target.placement;
        result.mixed |= placement != routing::Placement::stereo;
        result.placements[result.count] = placement;
        result.bands[result.count++] = band;
    }
    if (!result.mixed)
        std::sort(result.bands.begin(), result.bands.begin() + result.count, [](const auto& a, const auto& b)
    {
        if (a.shape != b.shape) return a.shape < b.shape;
        if (a.frequencyHz != b.frequencyHz) return a.frequencyHz < b.frequencyHz;
        if (a.gainDb != b.gainDb) return a.gainDb < b.gainDb;
        return a.q < b.q;
    });
    return result;
}

template<class T, std::size_t Capacity = 8>
class GainQueue
{
public:
    bool push(const T& value) noexcept
    {
        const auto next = written.load(std::memory_order_relaxed);
        if (next - read.load(std::memory_order_acquire) >= Capacity) return false;
        items[next % Capacity] = value;
        written.store(next + 1, std::memory_order_release);
        return true;
    }

    bool pop(T& value) noexcept
    {
        const auto next = read.load(std::memory_order_relaxed);
        if (next == written.load(std::memory_order_acquire)) return false;
        value = items[next % Capacity];
        read.store(next + 1, std::memory_order_release);
        return true;
    }

private:
    std::array<T, Capacity> items{};
    alignas(64) std::atomic<std::uint64_t> written{0};
    alignas(64) std::atomic<std::uint64_t> read{0};
};

class AutoGainWorker
{
    using Clock = std::chrono::steady_clock;
public:
    struct Request { ResponseBands response; std::uint64_t generation{}, serial{}; };
    struct Reply { std::uint64_t generation{}, serial{}, learning{}; state::HeldCorrection held; };

    AutoGainWorker(double rate, unsigned channels, const std::atomic_bool& offline)
        : rate(rate), channels(channels), offline(offline)
    {
        // Allocation and FFT setup happen on a worker. Only the input ring is
        // needed before audio starts. Both threads are joined by stopped lifecycle calls.
        replayThread = std::jthread([this](std::stop_token stop)
        {
            if (this->rate <= 48000) runReplay<32768>(stop);
            else if (this->rate <= 96000) runReplay<65536>(stop);
            else runReplay<131072>(stop);
        });
        captureThread = std::jthread([this](std::stop_token stop)
        {
            if (this->rate <= 48000) runCapture<32768>(stop);
            else if (this->rate <= 96000) runCapture<65536>(stop);
            else runCapture<131072>(stop);
        });
    }

    ~AutoGainWorker()
    {
        captureThread.request_stop();
        replayThread.request_stop();
        replayReady.notify_all();
        captureThread.join();
        replayThread.join();
    }

    void configure(std::uint64_t stream, std::uint64_t requestedSerial, bool enabled) noexcept
    {
        generation.store(stream, std::memory_order_release);
        serial.store(requestedSerial, std::memory_order_release);
        live.store(enabled, std::memory_order_release);
    }

    bool request(const Request& next) noexcept { return requests.push(next); }
    bool reply(Reply& result) noexcept { return replies.pop(result); }
    bool canMatch() const noexcept { return learningReady.load(std::memory_order_acquire); }
    bool isCurrent(const Reply& result) const noexcept
    {
        return current(result.generation, result.serial)
            && learningEpoch.load(std::memory_order_acquire) == result.learning && canMatch();
    }

    template<class Sample>
    bool capture(const Sample* const* data, unsigned count, std::size_t frames, std::uint64_t stream) noexcept
    {
        return ring.push(data, count, frames, stream, true);
    }

    static std::size_t storageBytes(double rate, unsigned channels = 2) noexcept
    {
        const auto model = rate <= 48000 ? sizeof(StereoCovarianceSpectrum<32768>) + sizeof(HybridGain<32768>)
                         : rate <= 96000 ? sizeof(StereoCovarianceSpectrum<65536>) + sizeof(HybridGain<65536>)
                                         : sizeof(StereoCovarianceSpectrum<131072>) + sizeof(HybridGain<131072>);
        const auto bins = (rate <= 48000 ? 16384 : rate <= 96000 ? 32768 : 65536) + 1;
        const auto covarianceBytes = channels == 2 ? 2 * bins * sizeof(routing::Covariance) : 0;
        return model + covarianceBytes + 65536 * sizeof(InputFrame)
            + 2 * static_cast<std::size_t>(std::ceil(rate * 8)) * sizeof(std::array<float,2>);
    }

private:
    bool current(std::uint64_t stream, std::uint64_t revision) const noexcept
    {
        return live.load(std::memory_order_acquire)
            && !offline.load(std::memory_order_acquire)
            && generation.load(std::memory_order_acquire) == stream
            && serial.load(std::memory_order_acquire) == revision;
    }

    void invalidateLearning() noexcept
    {
        learningReady.store(false, std::memory_order_release);
        learningEpoch.fetch_add(1, std::memory_order_acq_rel);
    }

    template<std::size_t N>
    void runCapture(std::stop_token stop)
    {
        using namespace std::chrono_literals;
        using Spectrum = StereoCovarianceSpectrum<N>;
        // One of each allocation for the active rate. If resources are
        // unavailable, remain at the last held value and show waiting.
        try
        {
            while (!live.load(std::memory_order_acquire) && !stop.stop_requested())
                std::this_thread::sleep_for(15ms);
            if (stop.stop_requested()) return;
            auto fft = std::make_unique<Spectrum>();
            auto model = std::make_shared<HybridGain<N>>();
            std::vector<routing::Covariance> learned(channels == 2 ? Spectrum::bins : 0);
            workerCovariance.resize(learned.size());
            ReplayGain history;
            if (!history.configure(rate, channels, 0) || !replayHistory.configure(rate, channels, 0)) return;
            if (!model->prepare(rate)) return;
            // The replay worker can outlive capture during shutdown. Keep the
            // shared, immutable bin table alive without a second allocation.
            predictionWeights = std::shared_ptr<const double>(model, model->binWeights().data());
            std::array<InputFrame, 2048> frames{};
            std::optional<Request> pending;
            std::optional<Reply> outgoing;
            std::uint64_t stream = 0, expected = 0, completed = 0;
            bool continuous = false, freshFrame = false, active = false, haveCovariance = false;
            auto lastInput = Clock::now(), lastEdit = lastInput, lastPrediction = lastInput - 100ms;
            auto lastReplay = lastInput - 500ms;
            while (!stop.stop_requested())
            {
                const auto nextStream = generation.load(std::memory_order_acquire);
                const auto enabled = live.load(std::memory_order_acquire)
                                  && !offline.load(std::memory_order_acquire);
                if (stream != nextStream || enabled != active)
                {
                    stream = nextStream;
                    active = enabled;
                    fft->configure(rate, channels, stream);
                    history.setGeneration(stream);
                    model->invalidateLearning();
                    invalidateLearning();
                    continuous = freshFrame = haveCovariance = false;
                    pending.reset();
                    outgoing.reset();
                    completed = 0;
                }
                Request next;
                while (requests.pop(next))
                    if (current(next.generation, next.serial))
                    {
                        pending = next;
                        freshFrame = false;
                        lastEdit = Clock::now();
                    }

                const auto count = ring.pop(frames);
                for (std::size_t i = 0; active && i < count; ++i)
                {
                    const auto& frame = frames[i];
                    if (frame.generation != stream) continue;
                    if (continuous && frame.sample != expected)
                    {
                        invalidateLearning();
                        model->invalidateLearning();
                        freshFrame = haveCovariance = false;
                    }
                    continuous = true;
                    expected = frame.sample + 1;
                    history.feed(frame);
                    if (fft->feed(frame) == Spectrum::Feed::ready)
                    {
                        // A Hann window spreads a constant into bin 1. Detect
                        // DC-only frames before that leakage can qualify as audio.
                        freshFrame = !fft->isConstant() && model->learn(fft->powers(), fft->elapsed());
                        if (fft->isConstant()) model->invalidateLearning();
                        if (freshFrame && channels == 2)
                        {
                            const auto& covariance = fft->covariance();
                            if (haveCovariance)
                                freshFrame = routing::blendCovariance(learned, covariance,
                                    -std::expm1(-fft->elapsed() / 1.5));
                            else
                                std::copy(covariance.begin(), covariance.end(), learned.begin());
                            haveCovariance = freshFrame;
                            if (!freshFrame) model->invalidateLearning();
                        }
                        else haveCovariance = false;
                        if (freshFrame) learningReady.store(true, std::memory_order_release);
                        else invalidateLearning();
                    }
                }

                const auto now = Clock::now();
                if (active && count != 0 && continuous) lastInput = now;
                if (continuous && now - lastInput > 450ms)
                {
                    continuous = freshFrame = haveCovariance = false;
                    fft->reset();
                    history.reset();
                    model->invalidateLearning();
                    invalidateLearning();
                }
                if (auto result = takeReplay(); result && current(result->generation, result->serial))
                {
                    if (result->held.valid && isCurrent(*result)) outgoing = *result;
                    else completed = 0;
                }
                if (outgoing)
                {
                    if (!isCurrent(*outgoing))
                    {
                        if (pending && outgoing->serial == pending->serial) completed = 0;
                        outgoing.reset();
                    }
                    else if (replies.push(*outgoing)) outgoing.reset();
                }
                if (pending && active && freshFrame && now - lastPrediction >= 100ms
                    && pending->serial != completed && current(pending->generation, pending->serial))
                {
                    const auto specs = pending->response.specs();
                    if (needsPrecisionReplay(specs, rate, N))
                    {
                        if (now - lastEdit >= 150ms && now - lastReplay >= 500ms
                            && history.ready() && startReplay(history, *pending))
                        {
                            completed = pending->serial;
                            lastReplay = now;
                        }
                    }
                    else if (pending->response.mixed)
                    {
                        if (haveCovariance && startPrediction(learned, *pending))
                        {
                            completed = pending->serial;
                            lastPrediction = now;
                        }
                    }
                    else
                    {
                        model->setBands(specs);
                        model->setEnabled(true);
                        const auto result = model->result();
                        model->setEnabled(false);
                        lastPrediction = now;
                        if (result.valid)
                        {
                            outgoing = Reply{stream, pending->serial, learningEpoch.load(),
                                             {result.db, true, result.limited}};
                            completed = pending->serial;
                        }
                    }
                }
                if (count == 0) std::this_thread::sleep_for(active ? 2ms : 15ms);
            }
        }
        catch (const std::bad_alloc&)
        {
            invalidateLearning();
        }
    }

    bool startReplay(const ReplayGain& source, const Request& next)
    {
        std::unique_lock lock(replayMutex, std::try_to_lock);
        if (!lock || replayBusy || !source.copyReadyHistory(replayHistory)) return false;
        replayCompletion.reset();
        setWorkerJob(next, true);
        lock.unlock();
        replayReady.notify_one();
        return true;
    }

    bool startPrediction(std::span<const routing::Covariance> covariance, const Request& next)
    {
        std::unique_lock lock(replayMutex, std::try_to_lock);
        if (!lock || replayBusy) return false;
        std::copy(covariance.begin(), covariance.end(), workerCovariance.begin());
        setWorkerJob(next, false);
        lock.unlock();
        replayReady.notify_one();
        return true;
    }

    void setWorkerJob(const Request& next, bool useReplay) noexcept
    {
        replayCompletion.reset();
        replayRequest = next;
        replayEpoch = learningEpoch.load(std::memory_order_acquire);
        replayBusy = true;
        replayJob = useReplay;
    }

    std::optional<Reply> takeReplay()
    {
        std::unique_lock lock(replayMutex, std::try_to_lock);
        if (!lock) return {};
        return std::exchange(replayCompletion, std::nullopt);
    }

    template<std::size_t N>
    void runReplay(std::stop_token stop)
    {
        std::unique_lock lock(replayMutex);
        while (replayReady.wait(lock, stop, [this] { return replayBusy; }))
        {
            const auto job = replayRequest;
            const auto epoch = replayEpoch;
            const bool useReplay = replayJob;
            lock.unlock();
            const auto cancelled = [&]
            {
                return stop.stop_requested() || !current(job.generation, job.serial)
                    || learningEpoch.load(std::memory_order_acquire) != epoch;
            };
            state::HeldCorrection held;
            if (useReplay && !job.response.mixed)
            {
                const auto result = replayHistory.predict(job.response.specs(), cancelled);
                held = {result.db, result.status == ReplayGain::Status::ready, result.limited};
            }
            else
            {
                const auto ordered = job.response.ordered();
                const auto bands = std::span(ordered.data(), job.response.count);
                if (useReplay)
                {
                    const auto result = replayHistory.predict(bands, cancelled);
                    held = {result.db, result.status == ReplayGain::Status::ready, result.limited};
                }
                else if (const auto result = routing::predict<N>(
                             bands, workerCovariance, {predictionWeights.get(), N / 2 + 1},
                             rate, channels, cancelled))
                    held = {result->db, true, result->limited};
            }
            lock.lock();
            // A non-ready result lets the same request try again on fresh history.
            replayCompletion = Reply{job.generation, job.serial, epoch, held};
            replayBusy = false;
        }
    }

    const double rate;
    const unsigned channels;
    const std::atomic_bool& offline;
    AutoGainInputRing<> ring;
    GainQueue<Request> requests;
    GainQueue<Reply> replies;
    std::atomic<std::uint64_t> generation{0}, serial{0}, learningEpoch{0};
    std::atomic<bool> live{false}, learningReady{false};
    std::mutex replayMutex;
    std::condition_variable_any replayReady;
    ReplayGain replayHistory;
    std::vector<routing::Covariance> workerCovariance;
    std::shared_ptr<const double> predictionWeights;
    Request replayRequest;
    std::uint64_t replayEpoch{};
    std::optional<Reply> replayCompletion;
    bool replayBusy{}, replayJob{};
    std::jthread replayThread, captureThread;
};
}
