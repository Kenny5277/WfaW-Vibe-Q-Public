#pragma once
#include "AutoGainWorker.h"
#include <cstring>

namespace wfaw::gain {

// Single writer, one bounded read for any reader. Each word is atomic so an
// overlapping read can be rejected without racing ordinary memory.
template<class Value>
class GainPublication
{
    static_assert(std::is_trivially_copyable_v<Value>);
    using Words = std::array<std::uint64_t, (sizeof(Value) + 7) / 8>;
    static_assert(std::atomic<std::uint64_t>::is_always_lock_free);
public:
    void write(const Value& value) noexcept
    {
        Words words{};
        std::memcpy(words.data(), &value, sizeof(value));
        sequence.fetch_add(1);
        for (std::size_t i = 0; i < words.size(); ++i) data[i].store(words[i]);
        sequence.fetch_add(1);
    }
    std::optional<Value> read() const noexcept
    {
        const auto before = sequence.load();
        if (!before || (before & 1)) return {};
        Words words;
        for (std::size_t i = 0; i < words.size(); ++i) words[i] = data[i].load();
        if (before != sequence.load()) return {};
        Value value{};
        std::memcpy(&value, words.data(), sizeof(value));
        return value;
    }
private:
    std::atomic<std::uint64_t> sequence{0};
    std::array<std::atomic<std::uint64_t>, std::tuple_size_v<Words>> data{};
};

struct AcceptedGain
{
    ResponseBands response;
    state::HeldCorrection held;
    std::uint64_t restoreRevision{};
    double rate{};
    unsigned channels{2};
};

struct GainView
{
    state::HeldCorrection held;
    bool waiting{}, canMatch{};
};

class AutoGainRuntime
{
public:
    void prepare(double sampleRate, unsigned channels)
    {
        stop();
        rate = sampleRate;
        channelCount = channels;
        stage.prepare(rate);
        first = true;
        if (dsp::supportedSampleRate(rate) && (channels == 1 || channels == 2))
        {
            try { worker = std::make_unique<AutoGainWorker>(rate, channels, offlineRequested); }
            catch (const std::bad_alloc&) {}
            catch (const std::system_error&) {}
        }
    }

    void stop()
    {
        worker.reset();
        lastView.canMatch = false;
        publishedView.write(lastView);
    }
    void setOffline(bool value) noexcept { offlineRequested.store(value, std::memory_order_release); }
    void match() noexcept { matchSerial.fetch_add(1, std::memory_order_relaxed); }
    GainView view() const noexcept { return publishedView.read().value_or(GainView{}); }
    bool hasAppliedRestore(std::uint64_t revision) const noexcept
    {
        return appliedRestore.load(std::memory_order_acquire) == revision;
    }

    std::optional<state::HeldCorrection> saved(const dsp::EqTargets& eq, std::uint64_t revision) const noexcept
    {
        const auto current = publication.read();
        if (!current || current->restoreRevision != revision) return {};
        if (current->held.valid && current->response == audibleBands(eq, current->rate, current->channels))
        {
            auto held = current->held;
            held.channels = state::hasRoutedResponse(eq) ? current->channels : 0;
            return held;
        }
        return state::HeldCorrection{};
    }

    template<class Sample>
    void update(const state::Targets& targets, std::uint64_t revision, bool offline, bool transportChanged,
                const Sample* const* input, unsigned channels, std::size_t frames) noexcept
    {
        const auto command = matchSerial.load(std::memory_order_relaxed);
        const bool restored = first || revision != lastRestore;
        const bool changedBands = restored || !std::equal(targets.eq.bands.begin(), targets.eq.bands.end(),
                                                           rawBands.begin(), dsp::sameStaticBand);
        bool changedResponse = false;
        if (changedBands)
        {
            const auto next = audibleBands(targets.eq, rate, channelCount);
            changedResponse = !(response == next);
            response = next;
            routed = state::hasRoutedResponse(targets.eq);
            rawBands = targets.eq.bands;
        }
        const bool enabling = targets.autoGain && !enabled;
        const bool transition = restored || enabled != targets.autoGain || offline != wasOffline;
        if (transition || transportChanged) ++generation;
        enabled = targets.autoGain;
        wasOffline = offline;
        lastRestore = revision;

        if (restored)
        {
            const auto saved = targets.held;
            held = enabled && (!routed || saved.channels == channelCount) ? saved : state::HeldCorrection{};
            if (held.valid && response.count == 0) held = {0, true, false};
            if (held.valid) held.channels = routed ? channelCount : 0;
            heldResponse = response;
            stage.prepare(rate, held.db); // a recalled target is live on the first sample
            publishAccepted();
        }
        if (!enabled && transition)
        {
            held = {};
            stage.setTarget(0);
            publishAccepted();
        }

        const bool live = enabled && !offline && worker != nullptr;
        if (!live) { pending = false; send = false; }
        else if ((restored && !held.valid) || (!restored && (enabling || changedResponse || command != lastCommand))
                 || (transition && !restored && !(held.valid && heldResponse == response)))
        {
            if (response.count == 0)
            {
                accept({0, true, false});
                ++serial;
            }
            else
                request();
        }
        else if (live && transition && !restored)
        {
            pending = send = false;
        }
        if (live && transportChanged && pending) request();

        if (worker)
        {
            worker->configure(generation, serial, live);
            if (live && channels == channelCount && frames && !worker->capture(input, channels, frames, generation))
            {
                ++generation;
                if (pending) request();
                worker->configure(generation, serial, live);
            }
            if (live && send && worker->request({response, generation, serial})) send = false;
            AutoGainWorker::Reply reply;
            if (worker->reply(reply) && live && pending && reply.generation == generation && reply.serial == serial)
            {
                if (reply.held.valid && worker->isCurrent(reply)) accept(reply.held);
                else request();
            }
        }

        const GainView now{held, enabled && ((!held.valid && !offline) || pending),
                           live && worker->canMatch()};
        if (first || now.waiting != lastView.waiting || now.canMatch != lastView.canMatch
            || now.held.db != lastView.held.db || now.held.valid != lastView.held.valid
            || now.held.limited != lastView.held.limited)
        {
            publishedView.write(now);
            lastView = now;
        }
        lastCommand = command;
        first = false;
    }

    bool needsRestore(std::uint64_t revision) const noexcept { return first || revision != lastRestore; }
    AutoGainStage stage;

private:
    void request() noexcept { ++serial; pending = send = true; }
    void accept(state::HeldCorrection result) noexcept
    {
        held = result;
        if (held.valid) held.channels = routed ? channelCount : 0;
        heldResponse = response;
        pending = send = false;
        stage.setTarget(held.db);
        publishAccepted();
    }
    void publishAccepted() noexcept
    {
        publication.write({heldResponse, held, lastRestore, rate, channelCount});
        appliedRestore.store(lastRestore, std::memory_order_release);
    }

    std::atomic_bool offlineRequested{false};
    std::unique_ptr<AutoGainWorker> worker;
    GainPublication<AcceptedGain> publication;
    GainPublication<GainView> publishedView;
    std::atomic<std::uint64_t> appliedRestore{~std::uint64_t{0}};
    std::atomic<std::uint64_t> matchSerial{0};
    std::uint64_t generation{0}, serial{0}, lastRestore{0}, lastCommand{0};
    ResponseBands response, heldResponse;
    std::array<dsp::BandTarget, dsp::bandCount> rawBands{};
    state::HeldCorrection held;
    GainView lastView;
    double rate{};
    unsigned channelCount{};
    bool enabled{}, wasOffline{}, first{true}, pending{}, send{}, routed{};
};
}
