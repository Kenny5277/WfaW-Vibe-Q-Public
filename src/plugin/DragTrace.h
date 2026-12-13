#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <cstdint>

#if WFAW_DRAG_DIAGNOSTICS
#include <algorithm>
#include <atomic>
#include <chrono>
#include <memory>
#include <thread>
#endif

namespace wfaw::ui
{
struct DragTraceEvent
{
    const char* name;
    const char* path;
    int parameter = -1;
    std::int64_t a = 0, b = 0;
    double x = 0, y = 0, z = 0, w = 0;
};

#if WFAW_DRAG_DIAGNOSTICS

// Producers only reserve and publish a fixed-size slot. String pointers must
// refer to static literals. A capture is one-shot so slots are never recycled
// while a host callback may still own one.
class DragTrace final : public juce::AudioProcessorParameter::Listener
{
public:
    static constexpr std::uint32_t capacity = 16384;
    static_assert(std::atomic<bool>::is_always_lock_free);
    static_assert(std::atomic<std::uint32_t>::is_always_lock_free);

    void arm()
    {
        slots = std::make_unique<Slot[]>(capacity);
        startTick = juce::Time::getHighResolutionTicks();
        recording.store(true, std::memory_order_release);
    }

    bool isRecording() const noexcept { return recording.load(std::memory_order_acquire); }
    bool used() const noexcept { return slots != nullptr; } // UI thread only
    void seal() noexcept { recording.store(false, std::memory_order_release); }
    bool full() const noexcept { return count.load(std::memory_order_acquire) >= capacity; }

    void record(DragTraceEvent event) noexcept
    {
        if (!isRecording())
            return;

        const auto index = count.fetch_add(1, std::memory_order_relaxed);
        if (index >= capacity)
        {
            seal();
            return;
        }

        auto& slot = slots[index];
        slot.tick = juce::Time::getHighResolutionTicks() - startTick;
        slot.event = event;
        slot.ready.store(true, std::memory_order_release);
        if (index + 1 == capacity)
            seal();
    }

    // JUCE may call these listeners from the real-time thread.
    void parameterValueChanged(int index, float value) override
    {
        record({"parameter.notify-value", "JUCE.Listener", index, 0, 0, value});
    }

    void parameterGestureChanged(int index, bool begin) override
    {
        record({begin ? "parameter.begin" : "parameter.end", "JUCE.Listener", index});
    }

    struct Slot
    {
        DragTraceEvent event{};
        juce::int64 tick = 0;
        std::atomic<bool> ready{false};
    };

    const Slot& operator[](std::uint32_t index) const noexcept { return slots[index]; }
    std::uint32_t size() const noexcept { return std::min(count.load(std::memory_order_acquire), capacity); }

private:
    std::unique_ptr<Slot[]> slots;
    juce::int64 startTick = 0;
    std::atomic<bool> recording{false};
    std::atomic<std::uint32_t> count{0};
};

class DragTraceFile
{
public:
    explicit DragTraceFile(DragTrace& traceToWrite) : trace(traceToWrite) {}
    ~DragTraceFile() { stop(); }

    static juce::File location()
    {
        const auto local = juce::SystemStats::getEnvironmentVariable("LOCALAPPDATA", {});
        return local.isEmpty() ? juce::File{} : juce::File(local)
            .getChildFile("WfaW").getChildFile("Vibe Q").getChildFile("Phase-2.5-drag.log");
    }

    bool active() const noexcept { return writer.joinable(); }
    bool failed() const noexcept { return writeFailed.load(std::memory_order_acquire); }

    juce::Result start(const juce::File& file, const juce::AudioProcessor& processor)
    {
        if (trace.used() || active())
            return juce::Result::fail("This instance's trace was used");
        if (busy.test_and_set())
            return juce::Result::fail("Stop the other trace first");

        try
        {
            if (file == juce::File{} || !file.getParentDirectory().createDirectory().wasOk())
                return startFailed("Log folder unavailable");

            auto output = std::make_unique<juce::FileOutputStream>(file);
            if (!output->openedOk() || !output->setPosition(0) || !output->truncate().wasOk())
                return startFailed("Could not open the log");

            juce::String header = "WfaW Vibe Q Phase 2.5 drag diagnostic " WFAW_DIAGNOSTIC_BUILD_ID "\n";
            header += "Limit: " + juce::String(DragTrace::capacity) + " events\n";
            header += "# seq elapsed_ms event path p a b x y z w (parameter values normalized unless noted)\n";
            for (auto* parameter : processor.getParameters())
                if (const auto* ranged = dynamic_cast<const juce::RangedAudioParameter*>(parameter))
                    header += "# p=" + juce::String(parameter->getParameterIndex()) + " " + ranged->getParameterID() + "\n";
            if (!output->writeText(header, false, false, "\n"))
                return startFailed("Could not write the log header");

            trace.arm();
            trace.record({"trace.start", "user"});
            writer = std::jthread([this, stream = std::move(output)](std::stop_token token)
                                   { drain(token, *stream); });
        }
        catch (...)
        {
            trace.seal();
            return startFailed("Could not start trace writer");
        }

        return juce::Result::ok();
    }

    void stop()
    {
        if (!active())
            return;
        trace.record({"trace.stop", "user-or-editor-close"});
        trace.seal();
        writer.request_stop();
        writer.join();
        busy.clear();
    }

private:
    juce::Result startFailed(const char* message)
    {
        busy.clear();
        return juce::Result::fail(message);
    }

    void drain(std::stop_token token, juce::FileOutputStream& output)
    {
        std::uint32_t next = 0;
        const auto tickToMs = 1000.0 / static_cast<double>(juce::Time::getHighResolutionTicksPerSecond());
        const auto writeReady = [&](bool final)
        {
            juce::MemoryOutputStream batch;
            for (const auto end = trace.size(); next < end; ++next)
            {
                const auto& slot = trace[next];
                if (!slot.ready.load(std::memory_order_acquire))
                {
                    if (!final)
                        break;
                    batch << "# incomplete event " << static_cast<int>(next) << "\n";
                    continue;
                }

                const auto& e = slot.event;
                batch << static_cast<int>(next) << " " << juce::String(slot.tick * tickToMs, 3)
                      << " " << e.name << " " << e.path << " " << e.parameter
                      << " " << static_cast<juce::int64>(e.a) << " " << static_cast<juce::int64>(e.b)
                      << " " << juce::String(e.x, 9) << " " << juce::String(e.y, 9)
                      << " " << juce::String(e.z, 9) << " " << juce::String(e.w, 9) << "\n";
            }
            if (final)
                batch << (trace.full() ? "# limit reached\n" : "# capture ended\n");
            if (batch.getDataSize() != 0)
            {
                if (!output.write(batch.getData(), batch.getDataSize()))
                    writeFailed.store(true, std::memory_order_release);
                output.flush();
                if (output.getStatus().failed())
                    writeFailed.store(true, std::memory_order_release);
            }
        };

        while (!token.stop_requested())
        {
            writeReady(false);
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        writeReady(true);
    }

    inline static std::atomic_flag busy{};
    DragTrace& trace;
    std::atomic<bool> writeFailed{false};
    std::jthread writer;
};

#else

class DragTrace
{
public:
    bool isRecording() const noexcept { return false; }
    void record(DragTraceEvent) noexcept {}
};

#endif
} // namespace wfaw::ui
