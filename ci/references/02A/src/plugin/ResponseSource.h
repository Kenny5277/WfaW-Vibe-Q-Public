#pragma once

#include "ResponseFreshness.h"
#include "ResponseQueue.h"
#include "ThresholdLearn.h"

namespace wfaw::telemetry {

// One audio producer. A single editor or native test can claim the consumer.
// The queue belongs to the processor and is never reset during either lifetime.
class ResponseStream
{
public:
    class Reader
    {
    public:
        explicit Reader(ResponseStream& owner) noexcept
        {
            if (!owner.claimed.exchange(true, std::memory_order_acq_rel))
            {
                stream = &owner;
                stream->invalidate();
            }
        }

        ~Reader()
        {
            if (stream)
                stream->claimed.store(false, std::memory_order_release);
        }

        Reader(const Reader&) = delete;
        Reader& operator=(const Reader&) = delete;

        void poll(std::uint64_t nowMs) noexcept
        {
            if (!stream) return;
            const auto current = stream->generation();
            if (expected != current)
            {
                expected = current;
                freshness.reset(expected);
            }
            dsp::ResponseFrame frame;
            for (unsigned i = 0; i < 3 && stream->queue.pop(frame); ++i)
                freshness.accept(frame, nowMs);
        }

        const dsp::ResponseFrame* get(std::uint64_t nowMs) const noexcept
        {
            if (!stream || stream->generation() != expected) return nullptr;
            const auto* frame = freshness.get(nowMs);
            if (!frame) return nullptr;
            const auto latest = stream->audioSample.load(std::memory_order_acquire);
            return latest >= frame->sample && latest - frame->sample <= static_cast<std::uint64_t>(frame->fs / 10)
                && stream->generation() == expected
                ? frame : nullptr;
        }

    private:
        ResponseStream* stream{};
        std::uint64_t expected{};
        ResponseFreshness freshness;
    };

    bool hasReader() const noexcept { return claimed.load(std::memory_order_acquire); }
    std::uint64_t generation() const noexcept { return epoch.load(std::memory_order_acquire); }
    void invalidate() noexcept { epoch.fetch_add(1, std::memory_order_acq_rel); }

    // Only called by the audio owner. Boundaries use the absolute processed
    // sample count so changing host block sizes does not move the cadence.
    void prepare(double sampleRate) noexcept
    {
        sample = 0;
        interval = dsp::supportedSampleRate(sampleRate)
            ? static_cast<unsigned>(std::lround(sampleRate / 60.0)) : 1u;
        audioSample.store(0, std::memory_order_release);
        invalidate();
    }

    template<class Sample, class AfterEq = std::nullptr_t>
    void process(dsp::EqEngine& engine, Sample* const* data, unsigned channels, std::size_t frames,
                 gain::OutputGain& trim, gain::AutoGainStage& automatic, std::uint64_t generation,
                 bool usable, learn::Capture* learning = nullptr, dsp::SidechainInput<Sample> sidechain = {},
                 AfterEq afterEq = nullptr) noexcept
    {
        usable = usable && hasReader();
        if ((!usable && !learning) || channels < 1 || channels > 2 || frames == 0
            || !data || !data[0] || (channels == 2 && (!data[1] || data[0] == data[1])))
        {
            engine.process(data, channels, frames, &trim, &automatic, sidechain, afterEq);
            sample += frames;
            return;
        }

        const auto before = engine.stats();
        std::size_t offset = 0;
        while (offset < frames)
        {
            auto count = frames - offset;
            if (usable) count = std::min<std::size_t>(count, interval - sample % interval);
            if (learning) count = std::min(count, learning->untilReading());
            Sample* slice[]{data[0] + offset, channels == 2 ? data[1] + offset : nullptr};
            const auto beforeSlice = learning ? engine.stats() : dsp::EngineStats{};
            const auto processed = engine.process(slice, channels, count, &trim, &automatic, sidechain.offset(offset), afterEq);
            offset += count;
            sample += count;
            const auto after = engine.stats();
            if (learning)
            {
                const bool validSignal = learning->usesExternal(engine)
                    ? beforeSlice.invalidSidechain == after.invalidSidechain : beforeSlice.invalidInput == after.invalidInput;
                learning->advance(count, engine, processed && validSignal);
            }
            if (usable && (!processed || before.invalidInput != after.invalidInput || before.overflow != after.overflow))
            {
                usable = false;
                invalidate();
            }
            if (usable && sample % interval == 0 && generation == this->generation())
            {
                audioSample.store(sample, std::memory_order_release);
                queue.push(engine.responseFrame(generation, sample));
            }
        }
    }

private:
    static_assert(std::atomic_bool::is_always_lock_free && std::atomic<std::uint64_t>::is_always_lock_free);
    SpscQueue<dsp::ResponseFrame> queue;
    std::atomic_bool claimed{false};
    std::atomic<std::uint64_t> epoch{1}, audioSample{0};
    std::uint64_t sample{};
    unsigned interval{1};
};

class ResponseSource
{
public:
    virtual ~ResponseSource() = default;
    virtual ResponseStream& responseStream() noexcept = 0;
};
} // namespace wfaw::telemetry
