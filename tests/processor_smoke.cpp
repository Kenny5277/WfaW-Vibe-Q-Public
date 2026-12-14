#include <juce_audio_processors/juce_audio_processors.h>
#include "ThresholdState.h"
#include "GraphWorkspace.h"
#include "ParameterMapping.h"
#include "../src/plugin/DragTrace.h"
#include "../src/plugin/EqControls.h"
#include "../src/plugin/EqEditor.h"
#include "../src/plugin/SpectrumSource.h"
#include <array>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <type_traits>
#include <numbers>
#include <chrono>
#include <thread>
#include <tuple>
#include <string_view>
#include <vector>
#include <cstdlib>
#include <new>

#if JUCE_WINDOWS
 #ifndef NOMINMAX
  #define NOMINMAX
 #endif
 #include <windows.h>
 #include <psapi.h>
#endif

// Count C++ allocations on the calling thread only. Allocate the host buffers,
// and create the diagnostic listeners, before arming the probe.
namespace
{
thread_local unsigned* callbackAllocations = nullptr;
}

void* operator new(std::size_t bytes)
{
    if (callbackAllocations) ++*callbackAllocations;
    if (auto* result = std::malloc(std::max<std::size_t>(bytes, 1))) return result;
    throw std::bad_alloc{};
}

void* operator new[](std::size_t bytes) { return ::operator new(bytes); }
void operator delete(void* pointer) noexcept { std::free(pointer); }
void operator delete[](void* pointer) noexcept { ::operator delete(pointer); }
void operator delete(void* pointer, std::size_t) noexcept { ::operator delete(pointer); }
void operator delete[](void* pointer, std::size_t) noexcept { ::operator delete(pointer); }

namespace
{
void require(bool condition, const char* message)
{
    if (!condition)
        throw std::runtime_error(message);
}

juce::RangedAudioParameter& parameter(juce::AudioProcessor& processor, const juce::String& id)
{
    for (auto* entry : processor.getParameters())
        if (auto* ranged = dynamic_cast<juce::RangedAudioParameter*>(entry);
            ranged != nullptr && ranged->getParameterID() == id)
            return *ranged;
    throw std::runtime_error("missing parameter: " + id.toStdString());
}

wfaw::state::Targets savedState(juce::AudioProcessor& processor)
{
    juce::MemoryBlock saved;
    processor.getStateInformation(saved);
    const auto decoded = wfaw::state8::decode({ static_cast<const std::uint8_t*>(saved.getData()), saved.getSize() });
    require(saved.getSize() == wfaw::state8::size && decoded.has_value(), "invalid saved schema 8");
    return *decoded;
}

wfaw::dsp::EqTargets savedTargets(juce::AudioProcessor& processor) { return savedState(processor).eq; }

void checkParameterContract(juce::AudioProcessor& processor)
{
    require(processor.getParameters().size() == 339, "parameter count");
    auto& autoGain = parameter(processor, "global.autoGain");
    require(autoGain.getParameterIndex() == 146 && autoGain.getVersionHint() == 4
            && autoGain.isBoolean() && autoGain.isAutomatable() && autoGain.getDefaultValue() == 0,
            "new auto gain parameter contract");
    auto& bypass = parameter(processor, "global.bypass");
    require(&bypass == processor.getBypassParameter() && bypass.getVersionHint() == 1, "changed bypass ID");
    auto& output = parameter(processor, "global.outputGainDb");
    require(output.getParameterIndex() == 145 && output.getVersionHint() == 3 && output.isAutomatable()
            && output.getName(32) == "Output Gain" && output.getLabel() == "dB"
            && output.getDefaultValue() == .5f && output.convertFrom0to1(0) == -30
            && output.convertFrom0to1(1) == 30 && output.convertFrom0to1(output.getValue()) == 0,
            "output gain parameter contract");
    for (int i = 1; i <= 24; ++i)
    {
        const auto prefix = "band." + juce::String(i).paddedLeft('0', 2) + ".";
        const auto& source = parameter(processor, prefix + "detectorSource");
        require(source.getParameterIndex() == 290 + i && source.getVersionHint() == 7
                && source.isAutomatable() && source.getDefaultValue() == 0.f && source.getNumSteps() == 2,
                "detector-source parameter contract");
        const auto& direction = parameter(processor, prefix + "thresholdDirection");
        require(direction.getParameterIndex() == 314 + i && direction.getVersionHint() == 8
                && direction.isAutomatable() && direction.getDefaultValue() == 0.f && direction.getNumSteps() == 2
                && direction.getText(0.f, 16) == "Above" && direction.getText(1.f, 16) == "Below",
                "threshold-direction parameter contract");
        auto& placement = parameter(processor, prefix + "placement");
        require(placement.getParameterIndex() == 146 + i && placement.getVersionHint() == 5
                && placement.getDefaultValue() == 0 && placement.getNumSteps() == 5 && placement.isAutomatable(),
                "placement parameter contract");
        int index = 1 + (i - 1) * 6;
        for (const auto* field : { "present", "enabled", "shape", "frequencyHz", "gainDb", "q" })
        {
            auto& p = parameter(processor, prefix + field);
            require(p.getVersionHint() == 2 && p.getParameterIndex() == index++, "band parameter order/version hint");
        }
        index = 171 + (i - 1) * 5;
        auto& dynamicEnabled = parameter(processor, prefix + "dynamicEnabled");
        require(dynamicEnabled.getParameterIndex() == index++ && dynamicEnabled.getVersionHint() == 6
                && dynamicEnabled.isBoolean() && dynamicEnabled.isAutomatable() && dynamicEnabled.getDefaultValue() == 0,
                "dynamic enable parameter contract");
        constexpr wfaw::dsp::DynamicSettings defaults;
        for (const auto& [field, range, expectedDefault] : {
            std::tuple{"dynamicRangeDb", wfaw::mapping::gain, defaults.rangeDb},
            std::tuple{"dynamicThresholdDb", wfaw::mapping::dynamicThreshold, defaults.thresholdDb},
            std::tuple{"dynamicAttackMs", wfaw::mapping::dynamicAttack, defaults.attackMs},
            std::tuple{"dynamicReleaseMs", wfaw::mapping::dynamicRelease, defaults.releaseMs} })
        {
            auto& control = parameter(processor, prefix + field);
            require(control.getVersionHint() == 6 && control.getParameterIndex() == index++ && control.isAutomatable()
                    && std::abs(control.convertFrom0to1(control.getDefaultValue()) - expectedDefault) < .001,
                    "dynamic parameter order/version/default");
            const auto original = control.getValue();
            for (const float normalized : {0.f, .13f, .5f, .91f, 1.f})
            {
                control.setValueNotifyingHost(normalized);
                const auto expected = *range.fromNormalized(normalized);
                require(std::abs(control.getValue() - normalized) < 2e-6
                        && std::abs(control.convertFrom0to1(normalized) - expected) < 2e-6 * (1 + std::abs(expected)),
                        "dynamic host mapping differs from portable mapping");
            }
            control.setValueNotifyingHost(original);
        }
        for (const auto& [field, range] : { std::pair{"frequencyHz", wfaw::mapping::frequency},
                                          std::pair{"gainDb", wfaw::mapping::gain},
                                          std::pair{"q", wfaw::mapping::q} })
        {
            auto& control = parameter(processor, prefix + field);
            const auto original = control.getValue();
            for (const float n : { 0.0f, 0.13f, 0.5f, 0.91f, 1.0f })
            {
                control.setValueNotifyingHost(n);
                require(std::abs(control.getValue() - n) < 2e-6, "host normalized round trip");
                const auto expected = *range.fromNormalized(n);
                require(std::abs(control.convertFrom0to1(n) - expected) < 2e-6 * (1 + std::abs(expected)),
                        "host mapping differs from portable mapping");
            }
            control.setValueNotifyingHost(original);
        }
    }
}

void checkOutputGainRestore()
{
    using namespace wfaw;
    std::unique_ptr<juce::AudioProcessor> processor(createPluginFilter()), fresh(createPluginFilter());
    state::Targets targets;
    targets.eq.bands[0] = {true, true, {dsp::FilterShape::bell, 375, -9, 2}};
    targets.outputGainDb = 12.0;
    auto valid = *state::encode(targets);
    auto& gain = parameter(*processor, "global.outputGainDb");
    processor->setStateInformation(valid.data(), static_cast<int>(valid.size()));
    require(std::abs(savedState(*processor).outputGainDb - 12) < 1e-5
            && savedTargets(*processor).bands[0].present && savedState(*fresh).outputGainDb == 0,
            "v3 restore or independent instance");
    juce::MemoryBlock before, after;
    processor->getStateInformation(before);
    auto corrupt = valid;
    corrupt[5] = 1; // A valid change that must not apply if the gain field is corrupt.
    state::putDouble(corrupt, state::schema2Size, std::numeric_limits<double>::quiet_NaN());
    processor->setStateInformation(corrupt.data(), static_cast<int>(corrupt.size()));
    processor->setStateInformation(valid.data(), static_cast<int>(valid.size()) - 1);
    const auto trailing = [&]
    {
        juce::MemoryBlock bytes(valid.data(), valid.size());
        const std::uint8_t extra = 0;
        bytes.append(&extra, 1);
        return bytes;
    }();
    processor->setStateInformation(trailing.getData(), static_cast<int>(trailing.getSize()));
    processor->getStateInformation(after);
    require(after == before, "invalid output state partially applied");

    valid[4] = 2;
    processor->setStateInformation(valid.data(), static_cast<int>(state::schema2Size));
    require(gain.getValue() == .5f && savedTargets(*processor).bands[0].present, "v2 did not default to unity");
    gain.setValueNotifyingHost(0);
    const auto v1 = encodeBypass(true);
    processor->setStateInformation(v1.data(), static_cast<int>(v1.size()));
    require(gain.getValue() == .5f && savedTargets(*processor).bypass && !savedTargets(*processor).bands[0].present,
            "v1 did not default to unity");
}

template <typename Sample>
void checkProcessorOutputGain(int channels)
{
    using namespace wfaw;
    std::unique_ptr<juce::AudioProcessor> processor(createPluginFilter()), reference(createPluginFilter());
    for (auto* instance : {processor.get(), reference.get()})
    {
        auto layout = instance->getBusesLayout();
        layout.inputBuses.getReference(0) = juce::AudioChannelSet::canonicalChannelSet(channels);
        layout.outputBuses.getReference(0) = layout.inputBuses[0];
        require(instance->setBusesLayout(layout), "output gain layout");
        instance->setProcessingPrecision(std::is_same_v<Sample, double>
            ? juce::AudioProcessor::doublePrecision : juce::AudioProcessor::singlePrecision);
        instance->setRateAndBufferSizeDetails(48000, 256);
    }
    auto& p = parameter(*processor, "global.outputGainDb");
    auto& tap = dynamic_cast<analysis::SpectrumSource&>(*processor).spectrumTap();
    juce::MidiBuffer midi;
    const auto run = [&](juce::AudioBuffer<Sample>& audio)
    {
        unsigned allocations = 0;
        callbackAllocations = &allocations;
        processor->processBlock(audio, midi);
        callbackAllocations = nullptr;
        require(allocations == 0, "output gain caused a C++ callback allocation");
    };
    const auto fill = [](juce::AudioBuffer<Sample>& audio, bool signal)
    {
        for (int c = 0; c < audio.getNumChannels(); ++c)
            for (int i = 0; i < audio.getNumSamples(); ++i)
                audio.setSample(c, i, static_cast<Sample>((c == 0 ? .125 : -.125)
                    * (signal ? std::sin(2 * std::numbers::pi * i / 48) : 1)));
    };
    juce::AudioBuffer<Sample> large(channels, 33024), expected(channels, 33024);
    for (bool activeEq : {false, true})
        for (const double db : {-30., -6., 0., 6., 30.})
        {
            state::Targets targets;
            targets.eq.bands[0] = {activeEq, true, {dsp::FilterShape::bell, 1000, 8, 2}};
            targets.outputGainDb = db;
            const auto trimmed = *state::encode(targets);
            const auto unity = *state::encode({targets.eq});
            processor->setStateInformation(trimmed.data(), static_cast<int>(trimmed.size()));
            reference->setStateInformation(unity.data(), static_cast<int>(unity.size()));
            processor->prepareToPlay(48000, 256);
            reference->prepareToPlay(48000, 256);
            fill(large, activeEq);
            expected.makeCopyOf(large);
            run(large);
            reference->processBlock(expected, midi);
            const auto scale = std::pow(10.0, static_cast<double>(p.convertFrom0to1(p.getValue())) / 20.0);
            for (int c = 0; c < channels; ++c)
                for (int i = 0; i < large.getNumSamples(); ++i)
                {
                    const auto want = expected.getSample(c, i);
                    const auto got = large.getSample(c, i);
                    require(db == 0 ? std::memcmp(&got, &want, sizeof(Sample)) == 0
                                    : std::abs(got - want * scale) <= 3e-7 * (1 + std::abs(want * scale)),
                            "recalled trim did not scale normal EQ at prepare");
                }
            if (!activeEq && db == 30)
                require(large.getSample(0, 32000) > 1, "output gain limited a floating-point boost");
            processor->releaseResources();
            reference->releaseResources();
        }

    const auto blank = *state::encode({});
    processor->setStateInformation(blank.data(), static_cast<int>(blank.size()));
    processor->prepareToPlay(48000, 256);
    require((tap.captureTicket() & 1u) == 0 && processor->getActiveEditor() == nullptr,
            "automation fixture must start editor closed");
    tap.setCapture(true);
    int sample = 0;
    for (int block : {113, 173, 674})
    {
        p.setValueNotifyingHost(1.0f);
        juce::AudioBuffer<Sample> audio(channels, block);
        std::vector<analysis::TapFrame> tapFrames(static_cast<std::size_t>(block));
        fill(audio, false);
        run(audio);
        require(tap.pop(tapFrames) == tapFrames.size(), "trim changed tap block pairing");
        for (int i = 0; i < block; ++i)
        {
            const auto level = std::pow(10.0, 30.0 * ++sample / (960.0 * 20));
            const auto left = audio.getSample(0, i);
            const auto& frame = tapFrames[static_cast<std::size_t>(i)];
            require(std::abs(left - .125 * level) < 5e-7 && frame.preL == .125f
                    && frame.postL == static_cast<float>(left)
                    && (channels == 1 || (audio.getSample(1, i) == -left
                        && frame.preR == -.125f && frame.postR == -frame.postL)),
                    "trim ramp duration, repeated target, stereo link or Pre/Post");
        }
    }
    tap.setCapture(false);
    juce::AudioBuffer<Sample> faded(channels, 1024);
    processor->getBypassParameter()->setValueNotifyingHost(1.0f);
    fill(faded, false);
    run(faded);
    require(faded.getSample(0, 0) > 3.9 && faded.getSample(0, 240) > .125
            && faded.getSample(0, 240) < faded.getSample(0, 0) && faded.getSample(0, 1023) == .125,
            "bypass transition did not fade from trimmed wet to exact dry");
    p.setValueNotifyingHost(0.0f);
    fill(faded, false);
    run(faded);
    require(faded.getSample(0, 0) == .125 && faded.getSample(0, 1023) == .125, "trim affected settled dry bypass");
    processor->getBypassParameter()->setValueNotifyingHost(0.0f);
    fill(faded, false);
    run(faded);
    require(std::abs(faded.getSample(0, 1023) - .125 * std::pow(10.0, -1.5)) < 1e-8
            && processor->getLatencySamples() == 0, "bypass release or trim changed reported latency");
    processor->releaseResources();
}

template <typename Sample>
void checkProcessorSpectrum(int channels)
{
    std::unique_ptr<juce::AudioProcessor> processor(createPluginFilter());
    auto* source = dynamic_cast<wfaw::analysis::SpectrumSource*>(processor.get());
    require(source != nullptr, "missing processor spectrum source");
    auto& tap = source->spectrumTap();
    require((tap.captureTicket() & 1u) == 0, "closed editor started analyzer capture");
    auto layout = processor->getBusesLayout();
    layout.inputBuses.getReference(0) = juce::AudioChannelSet::canonicalChannelSet(channels);
    layout.outputBuses.getReference(0) = layout.inputBuses[0];
    require(processor->setBusesLayout(layout), "spectrum test layout");
    processor->setProcessingPrecision(std::is_same_v<Sample, double>
        ? juce::AudioProcessor::doublePrecision : juce::AudioProcessor::singlePrecision);
    processor->setRateAndBufferSizeDetails(48000, 256);
    processor->prepareToPlay(48000, 256);
    constexpr int count = 256;
    juce::AudioBuffer<Sample> buffer(channels, count);
    juce::MidiBuffer midi;
    std::array<wfaw::analysis::TapFrame, count> frames{};
    for (int channel = 0; channel < channels; ++channel)
        for (int i = 0; i < count; ++i)
            buffer.setSample(channel, i, Sample((channel ? -1 : 1) * .25 * std::sin(i * .13)));
    juce::AudioBuffer<Sample> original(channels, count);
    original.makeCopyOf(buffer);
    processor->processBlock(buffer, midi);
    require(tap.pop(frames) == 0, "closed editor captured samples");
    for (int channel = 0; channel < channels; ++channel)
        for (int i = 0; i < count; ++i)
            require(buffer.getSample(channel, i) == original.getSample(channel, i),
                    "default spectrum path changed transparent audio");
    const auto ticket = tap.setCapture(true);
    processor->processBlock(buffer, midi);
    require(tap.pop(frames) == count, "processor did not publish paired capture");
    for (int i = 0; i < count; ++i)
    {
        require(frames[i].ticket == ticket && frames[i].rate == 48000
                && frames[i].channels == static_cast<unsigned>(channels)
                && frames[i].sample == static_cast<std::uint64_t>(count + i),
                "processor capture metadata");
        require(frames[i].preL == static_cast<float>(original.getSample(0, i))
                && frames[i].postL == frames[i].preL
                && (channels == 1 || (frames[i].preR == static_cast<float>(original.getSample(1, i))
                    && frames[i].postR == frames[i].preR)), "processor pre/post transparency");
    }
    auto& gain = parameter(*processor, "band.05.gainDb");
    gain.setValueNotifyingHost(gain.convertTo0to1(6.0f));
    bool sawEq = false;
    for (int block = 0; block < 40; ++block)
    {
        buffer.makeCopyOf(original);
        processor->processBlock(buffer, midi);
        require(tap.pop(frames) == count, "active EQ capture block");
        if (block == 39)
            for (const auto& frame : frames)
                sawEq |= std::abs(frame.postL - frame.preL) > .001f;
    }
    require(sawEq, "active EQ post spectrum equals pre spectrum");
    auto& bypass = parameter(*processor, "global.bypass");
    bypass.setValueNotifyingHost(1.0f);
    for (int block = 0; block < 20; ++block)
    {
        buffer.makeCopyOf(original);
        processor->processBlock(buffer, midi);
        require(tap.pop(frames) == count, "bypass capture block");
    }
    for (const auto& frame : frames)
        require(frame.postL == frame.preL && (channels == 1 || frame.postR == frame.preR),
                "settled bypass spectrum is not dry");
    processor->setNonRealtime(true);
    processor->processBlock(buffer, midi);
    require(tap.pop(frames) == 0, "offline render captured analysis samples");
    processor->setNonRealtime(false);
    juce::AudioBuffer<Sample> oversized(channels, 32769);
    oversized.clear();
    const auto dropped = tap.droppedSamples();
    processor->processBlock(oversized, midi);
    require(tap.pop(frames) == 0 && tap.droppedSamples() - dropped == 32769,
            "oversized native block did not drop analysis only");
    tap.setCapture(false);
    processor->releaseResources();
    require(processor->getLatencySamples() == 0, "analyzer added audio latency");
}

template <typename Sample>
void checkEq(juce::AudioProcessor& processor)
{
    const auto set = [&](const char* id, float value)
    {
        auto& p = parameter(processor, id);
        p.setValueNotifyingHost(p.convertTo0to1(value));
    };
    set("global.bypass", 0);
    set("band.24.present", 0);
    processor.setProcessingPrecision(std::is_same_v<Sample, double>
        ? juce::AudioProcessor::doublePrecision : juce::AudioProcessor::singlePrecision);
    processor.setRateAndBufferSizeDetails(48000, 480);
    processor.prepareToPlay(48000, 480);

    const auto gainOverLastBlock = [&]
    {
        juce::AudioBuffer<Sample> buffer(2, 480);
        juce::MidiBuffer midi;
        double measuredDb = 0;
        for (int block = 0; block < 40; ++block)
        {
            double inputPower = 0;
            for (int sample = 0; sample < buffer.getNumSamples(); ++sample)
            {
                const auto value = static_cast<Sample>(0.1 * std::sin(2 * std::numbers::pi * sample / 48));
                buffer.setSample(0, sample, value);
                buffer.setSample(1, sample, Sample{});
                inputPower += static_cast<double>(value) * value;
            }
            processor.processBlock(buffer, midi);
            double outputPower = 0;
            for (int sample = 0; sample < buffer.getNumSamples(); ++sample)
            {
                const auto output = static_cast<double>(buffer.getSample(0, sample));
                outputPower += output * output;
                require(buffer.getSample(1, sample) == Sample{}, "stereo leakage");
            }
            measuredDb = 10 * std::log10(outputPower / inputPower);
        }
        return measuredDb;
    };

    set("band.24.frequencyHz", 1000);
    set("band.24.gainDb", 12);
    set("band.24.present", 1);
    require(std::abs(gainOverLastBlock() - 12) < 0.01, "automated bell boost response");
    set("band.24.gainDb", -9);
    require(std::abs(gainOverLastBlock() + 9) < 0.01, "automated bell cut response");
    set("global.bypass", 1);
    require(gainOverLastBlock() == 0, "settled bypass is not dry");
    set("global.bypass", 0);
    set("band.24.enabled", 0);
    require(gainOverLastBlock() == 0, "disabled band is not dry");
    set("band.24.enabled", 1);
    processor.releaseResources();
}

template <typename Sample>
void checkAudio(juce::AudioProcessor& processor, int channels)
{
    processor.setProcessingPrecision(std::is_same_v<Sample, double>
        ? juce::AudioProcessor::doublePrecision : juce::AudioProcessor::singlePrecision);
    for (const auto rate : { 44100.0, 48000.0, 96000.0, 192000.0 })
    {
        processor.setRateAndBufferSizeDetails(rate, 1024);
        processor.prepareToPlay(rate, 1024);
        for (int frames : { 0, 1, 17, 256, 1024, 31 })
        {
            juce::AudioBuffer<Sample> buffer(channels, frames);
            for (int ch = 0; ch < channels; ++ch)
                for (int i = 0; i < frames; ++i)
                    buffer.setSample(ch, i, i % 7 == 0 ? -Sample(0)
                        : Sample((i * 17 + ch * 5) % 31 - 15) / Sample(8));
            juce::AudioBuffer<Sample> original;
            original.makeCopyOf(buffer);
            juce::MidiBuffer midi;
            for (const float state : { 0.f, 1.f })
            {
                processor.getBypassParameter()->setValueNotifyingHost(state);
                processor.processBlock(buffer, midi);
                for (int ch = 0; ch < channels && frames > 0; ++ch)
                    require(std::memcmp(buffer.getReadPointer(ch), original.getReadPointer(ch),
                                        sizeof(Sample) * static_cast<std::size_t>(frames)) == 0,
                            "sample bits changed");
            }
        }
        processor.releaseResources();
    }
}
}

namespace
{
template <typename Component>
Component& control(juce::Component& editor, const juce::String& id)
{
    for (auto* child : editor.getChildren())
        if (child->getComponentID() == id)
            if (auto* result = dynamic_cast<Component*>(child))
                return *result;
    throw std::runtime_error("missing editor control: " + id.toStdString());
}

template <typename Predicate>
void awaitRefresh(Predicate ready, const char* message)
{
    using namespace std::chrono_literals;
    const auto deadline = std::chrono::steady_clock::now() + 2s;
    do
    {
        juce::Timer::callPendingTimersSynchronously();
        if (ready())
            return;
        std::this_thread::sleep_for(5ms);
    } while (std::chrono::steady_clock::now() < deadline);
    require(false, message);
}

struct ParameterEvents final : juce::AudioProcessorParameter::Listener
{
    explicit ParameterEvents(juce::AudioProcessorParameter& p) : parameter(p) { parameter.addListener(this); }
    ~ParameterEvents() override { parameter.removeListener(this); }
    void parameterValueChanged(int, float) override { ++values; }
    void parameterGestureChanged(int, bool starting) override { starting ? ++begins : ++ends; }
    juce::AudioProcessorParameter& parameter;
    int values = 0, begins = 0, ends = 0;
};

void checkEditor(juce::AudioProcessor& processor, juce::AudioProcessorEditor& editor)
{
    auto& add = control<juce::TextButton>(editor, "band-add");
    auto& remove = control<juce::TextButton>(editor, "band-remove");
    auto& enabled = control<juce::ToggleButton>(editor, "band-enabled");
    auto& bypass = control<juce::ToggleButton>(editor, "global-bypass");
    auto& shape = control<juce::ComboBox>(editor, "band-shape");
    auto& frequency = control<juce::Slider>(editor, "band-frequency");
    auto& gain = control<juce::Slider>(editor, "band-gain");
    auto& q = control<juce::Slider>(editor, "band-q");
    auto& info = control<juce::Label>(editor, "response-info");
    const auto select = [&](int index)
    {
        control<juce::TextButton>(editor, "slot-" + juce::String(index).paddedLeft('0', 2)).onClick();
    };
    const auto setText = [](juce::Slider& slider, const juce::String& text)
    {
        slider.setValue(slider.getValueFromText(text), juce::sendNotificationSync);
    };

    for (int index = 1; index <= 24; ++index)
    {
        select(index);
        const auto band = savedTargets(processor).bands[static_cast<std::size_t>(index - 1)];
        require(band.present && band.enabled && band.spec.shape == wfaw::dsp::FilterShape::bell
                && std::abs(band.spec.frequencyHz - 1000) < 0.01
                && band.spec.gainDb == 0 && std::abs(band.spec.q - 1) < 1e-5, "new band defaults");
        setText(gain, juce::String(index / 2.0) + " dB");
        require(std::abs(savedTargets(processor).bands[static_cast<std::size_t>(index - 1)].spec.gainDb
                - index / 2.0) < 1e-4, "editor changed the wrong slot");
    }
    select(1);
    require(std::abs(gain.getValue() - 0.5) < 1e-4, "slot 1 rebound incorrectly");
    select(24);
    require(std::abs(gain.getValue() - 12) < 1e-4, "slot 24 rebound incorrectly");
    setText(frequency, "2400 Hz");
    setText(q, "4.00");
    for (int choice = 1; choice <= 5; ++choice)
    {
        shape.setSelectedId(choice, juce::sendNotificationSync);
        awaitRefresh([&] { return q.isEnabled() == (choice == 1) && gain.isEnabled() == (choice <= 3); },
                     "shape-dependent editor availability");
        const auto spec = savedTargets(processor).bands[23].spec;
        require(static_cast<int>(spec.shape) == choice - 1 && std::abs(spec.q - 4) < 1e-4
                && std::abs(spec.gainDb - 12) < 1e-4
                && std::abs(spec.frequencyHz - 2400) < 0.01, "shape or retained values");
    }

    enabled.setToggleState(false, juce::sendNotificationSync);
    require(!savedTargets(processor).bands[23].enabled, "editor enable did not reach host parameter");
    enabled.setToggleState(true, juce::sendNotificationSync);
    require(savedTargets(processor).bands[23].enabled, "editor re-enable");
    bypass.setToggleState(true, juce::sendNotificationSync);
    require(savedTargets(processor).bypass, "editor bypass did not reach host parameter");

    auto& present = parameter(processor, "band.24.present");
    auto& hostGain = parameter(processor, "band.24.gainDb");
    parameter(processor, "band.24.dynamicEnabled").setValueNotifyingHost(1);
    auto& dynamicThreshold = parameter(processor, "band.24.dynamicThresholdDb");
    dynamicThreshold.setValueNotifyingHost(dynamicThreshold.convertTo0to1(-73));
    require(savedTargets(processor).bands[23].dynamics.enabled && !wfaw::dsp::dynamicShape(savedTargets(processor).bands[23].spec.shape),
            "cut shape did not retain requested dynamics");
    ParameterEvents presenceEvents(present), gainEvents(hostGain);
    remove.onClick();
    require(!savedTargets(processor).bands[23].present && presenceEvents.values == 1
            && presenceEvents.begins == 1 && presenceEvents.ends == 1, "removal gesture");
    add.onClick();
    const auto reset = savedTargets(processor);
    require(reset.bands[23].present && reset.bands[23].spec.gainDb == 0
            && std::abs(reset.bands[23].spec.frequencyHz - 1000) < 0.01
            && !reset.bands[23].dynamics.enabled && std::abs(reset.bands[23].dynamics.thresholdDb + 24) < .001
            && presenceEvents.values == 2 && presenceEvents.begins == 2 && presenceEvents.ends == 2
            && gainEvents.values == 1 && gainEvents.begins == 1 && gainEvents.ends == 1, "reset gesture");
    require(std::abs(reset.bands[0].spec.gainDb - 0.5) < 1e-4, "reset changed unrelated band");

    hostGain.setValueNotifyingHost(hostGain.convertTo0to1(-9.0f));
    awaitRefresh([&] { return std::abs(gain.getValue() + 9) < 1e-4; }, "host automation to editor");
    wfaw::dsp::EqTargets recalled{};
    recalled.bands[23] = { true, true, { wfaw::dsp::FilterShape::bell, 1000, 12, 2 } };
    const auto encoded = *wfaw::state::encode({recalled});
    const auto previousEvents = gainEvents.values;
    processor.setStateInformation(encoded.data(), static_cast<int>(encoded.size()));
    awaitRefresh([&] { return std::abs(gain.getValue() - 12) < 1e-4 && !bypass.getToggleState(); }, "state restore editor refresh");
    require(gainEvents.values == previousEvents && gainEvents.begins == 1 && gainEvents.ends == 1, "restore fed back into host");

    processor.prepareToPlay(44100, 512);
    awaitRefresh([&] { return info.getText().contains("44.1 kHz"); }, "editor did not follow prepared sample rate");
    setText(gain, "-9 dB");
    require(std::abs(savedTargets(processor).bands[23].spec.gainDb + 9) < 1e-4, "editor gain after restore");
    juce::AudioBuffer<float> tone(2, 441);
    juce::MidiBuffer midi;
    double inputPower = 0, outputPower = 0;
    for (int block = 0; block < 40; ++block)
    {
        inputPower = 0;
        for (int sample = 0; sample < 441; ++sample)
        {
            const auto x = static_cast<float>(0.1 * std::sin(2 * std::numbers::pi * sample * 10 / 441));
            inputPower += static_cast<double>(x) * x;
            tone.setSample(0, sample, x);
            tone.setSample(1, sample, 0);
        }
        processor.processBlock(tone, midi);
        outputPower = 0;
        for (int sample = 0; sample < 441; ++sample)
        {
            const auto y = static_cast<double>(tone.getSample(0, sample));
            outputPower += y * y;
        }
    }
    require(std::abs(10 * std::log10(outputPower / inputPower) + 9) < 0.01, "editor gain did not reach audio");
    juce::Image image(juce::Image::ARGB, editor.getWidth(), editor.getHeight(), true);
    juce::Graphics graphics(image);
    editor.paintEntireComponent(graphics, false);
    processor.releaseResources();
    const auto legacy = wfaw::encodeBypass(true);
    processor.setStateInformation(legacy.data(), static_cast<int>(legacy.size()));
    awaitRefresh([&] { return add.isEnabled() && !gain.isEnabled() && bypass.getToggleState()
                            && info.getText().contains("48 kHz preview"); }, "legacy editor refresh");
}

void checkGraphInteraction(juce::AudioProcessor& processor, juce::AudioProcessorEditor& editor)
{
    editor.setSize(1040, 610);
    const auto point = [](double hz, double db)
    {
        // Plot insets are part of the native editor layout. Use a resized editor.
        return juce::Point<float>{60.0f + 922.0f * static_cast<float>(wfaw::ui::xNormalized(hz)),
                                 80.0f + 360.0f * static_cast<float>(wfaw::ui::yNormalized(db))};
    };
    const auto event = [&](juce::Point<float> position, int flags, int clicks, bool dragged = false)
    {
        const auto time = juce::Time::getCurrentTime();
        return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(), position,
            juce::ModifierKeys(flags), 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, &editor, &editor,
            time, position, time, clicks, dragged);
    };
    constexpr int left = juce::ModifierKeys::leftButtonModifier;
    auto& undo = control<juce::TextButton>(editor, "undo");
    auto& redo = control<juce::TextButton>(editor, "redo");
    const auto first = point(180, 8);
    editor.mouseDoubleClick(event(first, left, 2));
    const auto initial = savedTargets(processor);
    require(initial.bands[0].present && std::abs(initial.bands[0].spec.frequencyHz - 180) < 1
            && std::abs(initial.bands[0].spec.gainDb - 8) < 0.2, "graph double-click position");
    editor.mouseDoubleClick(event(first, left, 2));
    require(!savedTargets(processor).bands[1].present
            && std::abs(savedTargets(processor).bands[0].spec.gainDb) < 1e-4,
            "double-click did not reset gain without duplicating the node");
    undo.onClick();
    require(std::abs(savedTargets(processor).bands[0].spec.gainDb - 8) < 1e-4,
            "node gain reset was not a single undo step");
    redo.onClick();
    require(std::abs(savedTargets(processor).bands[0].spec.gainDb) < 1e-4, "node reset redo");
    undo.onClick();

    const auto second = point(6100, -6);
    editor.mouseDoubleClick(event(second, left, 2));
    editor.mouseDown(event(first, left | juce::ModifierKeys::ctrlModifier, 1));
    editor.mouseUp(event(first, 0, 1));
    const auto before = savedTargets(processor);
    auto& firstFrequency = parameter(processor, "band.01.frequencyHz");
    ParameterEvents events(firstFrequency);
    editor.mouseDown(event(first, left, 1));
    const auto moved = first + juce::Point<float>{60, -20};
    editor.mouseDrag(event(moved, left, 1, true));
    editor.mouseDrag(event(moved + juce::Point<float>{10, 0}, left | juce::ModifierKeys::shiftModifier, 1, true));
    editor.mouseUp(event(moved, 0, 1, true));
    const auto after = savedTargets(processor);
    const auto ratio = [](const auto& t) { return t.bands[1].spec.frequencyHz / t.bands[0].spec.frequencyHz; };
    require(after.bands[0].spec.frequencyHz > before.bands[0].spec.frequencyHz * 1.4
            && std::abs(ratio(after) / ratio(before) - 1) < 1e-5
            && events.begins == 1 && events.ends == 1, "group drag and paired gesture");
    undo.onClick();
    require(std::abs(savedTargets(processor).bands[0].spec.frequencyHz - before.bands[0].spec.frequencyHz) < 0.01,
            "group undo");
    redo.onClick();
    require(std::abs(savedTargets(processor).bands[0].spec.frequencyHz - after.bands[0].spec.frequencyHz) < 0.01,
            "group redo");

    auto& secondGain = parameter(processor, "band.02.gainDb");
    secondGain.setValueNotifyingHost(secondGain.convertTo0to1(-4.0f));
    undo.onClick();
    require(std::abs(savedTargets(processor).bands[1].spec.gainDb + 4) < 1e-4
            && std::abs(savedTargets(processor).bands[0].spec.frequencyHz - after.bands[0].spec.frequencyHz) < 0.01,
            "undo overwrote a conflicting host edit");

    control<juce::TextButton>(editor, "slot-01").onClick();
    juce::MouseWheelDetails wheel{};
    wheel.deltaY = 0.5f;
    ParameterEvents qEvents(parameter(processor, "band.01.q"));
    editor.mouseWheelMove(event(point(10000, 24), 0, 0), wheel);
    editor.mouseWheelMove(event(point(10000, 24), 0, 0), wheel);
    require(savedTargets(processor).bands[0].spec.q > 1.5
            && qEvents.begins == 1 && qEvents.ends == 0, "wheel events should share a gesture");
    auto recalled = savedTargets(processor);
    recalled.bands[0].spec.q = 3;
    const auto restored = *wfaw::state::encode({recalled});
    processor.setStateInformation(restored.data(), static_cast<int>(restored.size()));
    auto& q = control<juce::Slider>(editor, "band-q");
    awaitRefresh([&] { return std::abs(q.getValue() - 3) < 1e-4; }, "restore during wheel gesture");
    require(qEvents.ends == 1 && !undo.isEnabled(), "restore did not end gesture and reset history");

    auto& slot = control<juce::Component>(editor, "slot-01");
    const auto startHz = savedTargets(processor).bands[0].spec.frequencyHz;
    require(slot.keyPressed(juce::KeyPress(juce::KeyPress::rightKey, juce::ModifierKeys(), 0)),
            "navigator ignored frequency key");
    require(std::abs(savedTargets(processor).bands[0].spec.frequencyHz / startHz
                     - std::pow(2.0, 1.0 / 12)) < 1e-5, "keyboard semitone movement");
}

juce::Point<float> dragPoint(double hz, double db)
{
    return {60.0f + 922.0f * static_cast<float>(wfaw::ui::xNormalized(hz)),
            80.0f + 360.0f * static_cast<float>(wfaw::ui::yNormalized(db))};
}

// Use JUCE's native component peer and input-source dispatch. The flags here
// represent the host's event stream even when the OS has no physical button down.
class GraphPointer
{
public:
    explicit GraphPointer(juce::AudioProcessorEditor& editor, juce::Component* host = nullptr) : view(&editor)
    {
        editor.setSize(1040, 610);
        if (host)
        {
            host->setBounds(40, 40, 1040, 610);
            host->addToDesktop(0);
            host->addAndMakeVisible(editor);
            host->setVisible(true);
        }
        else
        {
            editor.setTopLeftPosition(40, 40);
            editor.addToDesktop(0);
            editor.setVisible(true);
        }
    }

    ~GraphPointer()
    {
        if (view != nullptr && view->isOnDesktop())
            view->removeFromDesktop();
    }

    void send(juce::Point<float> position, int flags)
    {
        auto* peer = view->getPeer();
        require(peer != nullptr, "native graph test peer");
        // JUCE records button state in the source, but reads Ctrl and Shift
        // from currentModifiers during dispatch, as a native peer sets them.
        const juce::ScopedValueSetter modifiers(juce::ModifierKeys::currentModifiers,
                                                juce::ModifierKeys(flags));
        peer->handleMouseEvent(juce::MouseInputSource::InputSourceType::mouse, position,
                               juce::ModifierKeys(flags), 0.0f, 0.0f,
                               juce::Time::currentTimeMillis());
    }

#if JUCE_WINDOWS
    void nativeMouse(UINT message, juce::Point<float> position, WPARAM flags)
    {
        auto* peer = view->getPeer();
        const auto hwnd = static_cast<HWND>(peer->getNativeHandle());
        const auto scale = peer->getPlatformScaleFactor();
        SendMessageW(hwnd, message, flags,
                     MAKELPARAM(juce::roundToInt(position.x * scale), juce::roundToInt(position.y * scale)));
    }

    void beginNativeCapture(juce::Point<float> position)
    {
        auto* peer = view->getPeer();
        const auto hwnd = static_cast<HWND>(peer->getNativeHandle());
        const auto scale = peer->getPlatformScaleFactor();
        SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON,
                     MAKELPARAM(juce::roundToInt(position.x * scale), juce::roundToInt(position.y * scale)));
        require(GetCapture() == hwnd, "Windows peer did not capture the graph pointer");
    }
#endif

    void grabDown(juce::Point<float> p)
    {
       #if JUCE_WINDOWS
        beginNativeCapture(p);
       #else
        send(p, juce::ModifierKeys::leftButtonModifier);
       #endif
    }

    void grabUp(juce::Point<float> p)
    {
       #if JUCE_WINDOWS
        nativeMouse(WM_LBUTTONUP, p, 0);
       #else
        send(p, 0);
       #endif
    }

    void click(juce::Point<float> p)
    {
        grabDown(p);
        grabUp(p);
    }

private:
    juce::Component::SafePointer<juce::AudioProcessorEditor> view;
};

void fixtureState(juce::AudioProcessor& processor, juce::AudioProcessorEditor& editor,
                  const wfaw::dsp::EqTargets& targets, double outputGainDb = 0)
{
    const auto bytes = *wfaw::state::encode({targets, outputGainDb});
    processor.setStateInformation(bytes.data(), static_cast<int>(bytes.size()));
    auto& info = control<juce::Label>(editor, "response-info");
    const auto count = std::count_if(targets.bands.begin(), targets.bands.end(),
                                     [](const auto& band) { return band.present; });
    awaitRefresh([&]
    {
        if (!info.getText().contains(juce::String(static_cast<int>(count)) + "/24")
            || info.getText().contains("Bypassed") != targets.bypass
            || std::abs(control<wfaw::ui::NumericField>(editor, "output-gain").getValue() - outputGainDb) > .001)
            return false;
        for (std::size_t i = 0; i < targets.bands.size(); ++i)
        {
            const auto suffix = "-" + juce::String(static_cast<int>(i + 1)).paddedLeft('0', 2);
            const auto& band = targets.bands[i];
            if (control<juce::Component>(editor, "overview-shape" + suffix).isEnabled() != band.present)
                return false;
            if (!band.present) continue;
            const auto shownHz = control<wfaw::ui::NumericField>(editor, "overview-frequencyHz" + suffix).getValue();
            const auto shownGain = control<wfaw::ui::NumericField>(editor, "overview-gainDb" + suffix).getValue();
            if (std::abs(shownHz - band.spec.frequencyHz) > .001 + band.spec.frequencyHz * 2e-6
                || std::abs(shownGain - band.spec.gainDb) > .001)
                return false;
        }
        return true;
    }, "drag fixture did not publish the restored band positions");
}

void dispatchNativeMessages()
{
   #if JUCE_WINDOWS
    MSG message{};
    for (int i = 0; i < 128 && PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE); ++i)
    {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
   #endif
}

void checkNativeNumbers(juce::AudioProcessor& processor, juce::AudioProcessorEditor& editor)
{
   #if JUCE_WINDOWS
    wfaw::dsp::EqTargets targets;
    targets.bands[0] = {true, true, {wfaw::dsp::FilterShape::bell, 333.12345, 5.5, 2.5}};
    targets.bands[8] = {true, true, {wfaw::dsp::FilterShape::bell, 680, 1, 2}};
    fixtureState(processor, editor, targets);
    control<juce::TextButton>(editor, "slot-01").onClick();
    GraphPointer pointer(editor);
    auto& undo = control<juce::TextButton>(editor, "undo");
    const auto point = [&](juce::Component& c)
    {
        return editor.getLocalArea(&c, c.getLocalBounds()).getCentre().toFloat();
    };
    const auto inlineEditor = [](wfaw::ui::NumericField& field) -> juce::TextEditor&
    {
        auto* text = dynamic_cast<juce::TextEditor*>(field.getChildComponent(0));
        require(text != nullptr, "numeric field missing its editor");
        return *text;
    };
    const auto pressKey = [&](int code, juce::juce_wchar character = 0)
    {
        require(editor.getPeer()->handleKeyPress(juce::KeyPress(code, {}, character)),
                "numeric peer rejected key");
        dispatchNativeMessages();
    };
    const auto checkReset = [&](const char* fieldId, const char* parameterId, double defaultValue)
    {
        auto& field = control<wfaw::ui::NumericField>(editor, fieldId);
        auto& text = inlineEditor(field);
        auto& p = parameter(processor, parameterId);
        const auto before = p.getValue();
        const auto original = savedTargets(processor);
        ParameterEvents events(p);
        const auto center = point(field);
        pointer.click(center);
        require(text.isShowing() && text.getHighlightedRegion().getLength() == text.getText().length()
                && p.getValue() == before && events.begins == 0 && events.values == 0,
                "native first click did not select text without a host write");
        auto* hit = editor.getComponentAt(center.roundToInt());
        require(hit == &text || text.isParentOf(hit), "second native click would miss the inline child");
        pointer.click(center);
        require(!text.isVisible() && std::abs(p.convertFrom0to1(p.getValue()) - defaultValue) < .015
                && events.begins == 1 && events.ends == 1 && events.values == 1,
                "native child click did not reset the individual parameter exactly once");
        undo.onClick();
        require(p.getValue() == before && wfaw::ui::sameTargets(original, savedTargets(processor)),
                "native reset undo did not restore the original target");
        std::cout << "Native parent click and child reset: " << parameterId << '\n';
    };

    checkReset("overview-frequencyHz-01", "band.01.frequencyHz", 40.0);
    checkReset("overview-gainDb-01", "band.01.gainDb", 0.0);
    checkReset("overview-q-01", "band.01.q", 1.0);
    control<wfaw::ui::VectorArrowButton>(editor, "overview-next").onClick();
    checkReset("overview-frequencyHz-09", "band.09.frequencyHz", 1000.0);
    control<wfaw::ui::VectorArrowButton>(editor, "overview-previous").onClick();

    auto& hz = control<wfaw::ui::NumericField>(editor, "overview-frequencyHz-01");
    auto& text = inlineEditor(hz);
    auto& frequency = parameter(processor, "band.01.frequencyHz");
    const auto center = point(hz);
    const auto before = frequency.getValue();
    pointer.click(center);
    editor.grabKeyboardFocus();
    dispatchNativeMessages();
    require(frequency.getValue() == before && !text.isVisible(), "unchanged rounded text wrote on focus loss");

    pointer.click(center);
    for (char ch : std::string("550")) pressKey(ch, ch);
    pressKey(juce::KeyPress::returnKey);
    require(std::abs(frequency.convertFrom0to1(frequency.getValue()) - 550) < .02 && !text.isVisible(),
            "native typing and Enter did not commit selected text");
    undo.onClick();

    pointer.click(center);
    pressKey('X', 'x');
    pressKey(juce::KeyPress::returnKey);
    require(frequency.getValue() == before, "malformed native text changed frequency");
    pointer.click(center);
    pressKey('8', '8');
    pressKey(juce::KeyPress::escapeKey);
    require(frequency.getValue() == before, "Escape did not cancel native text");

    pointer.click(center);
    require(text.isShowing() && text.hasKeyboardFocus(true), "numeric click after Escape did not reopen text");
    text.setText("700 Hz", false);
    editor.grabKeyboardFocus();
    awaitRefresh([&]
    {
        dispatchNativeMessages();
        return !text.isVisible() && std::abs(frequency.convertFrom0to1(frequency.getValue()) - 700) < .02;
    }, "edited valid text did not commit on focus loss");
    undo.onClick();

    pointer.click(center);
    pointer.grabDown(center);
    constexpr auto left = juce::ModifierKeys::leftButtonModifier;
    pointer.send(center - juce::Point<float>{0, 18}, left);
    const auto dragValue = frequency.getValue();
    pointer.send(center - juce::Point<float>{0, 36}, left | juce::ModifierKeys::shiftModifier);
    pointer.grabUp(center - juce::Point<float>{0, 36});
    require(!text.isVisible() && dragValue > before && frequency.getValue() > dragValue
            && frequency.getValue() - dragValue < dragValue - before, "drag from visible text lost Shift or reset the value");
    undo.onClick();
    require(frequency.getValue() == before, "native child drag did not undo in one step");

    pointer.click(center);
    {
        ParameterEvents events(frequency);
        pointer.grabDown(center);
        pointer.send(center - juce::Point<float>{0, 18}, left);
        require(frequency.getValue() > before, "child drag did not start before Escape");
        pressKey(juce::KeyPress::escapeKey);
        pointer.grabUp(center - juce::Point<float>{0, 18});
        require(frequency.getValue() == before && !text.isVisible() && events.begins == 1 && events.ends == 1,
                "Escape left a child drag open or failed to restore the original value");
    }

    pointer.click(center);
    text.setText("1010 Hz", false);
    frequency.setValueNotifyingHost(frequency.convertTo0to1(880));
    editor.grabKeyboardFocus();
    dispatchNativeMessages();
    require(std::abs(frequency.convertFrom0to1(frequency.getValue()) - 880) < .02,
            "dirty inline edit overwrote external automation");
    pointer.click(center);
    text.setText("1200 Hz", false);
    fixtureState(processor, editor, targets);
    editor.grabKeyboardFocus();
    dispatchNativeMessages();
    require(frequency.getValue() == before && !text.isVisible(), "restore left a stale numeric edit");

    pointer.click(center);
    text.setText("1200 Hz", false);
    editor.setVisible(false);
    dispatchNativeMessages();
    require(frequency.getValue() == before && !text.isVisible(), "editor hide wrote stale text");
    editor.setVisible(true);
    pointer.grabDown(center);
    ReleaseCapture();
    pointer.grabUp(center);
    require(!text.isVisible() && frequency.getValue() == before, "capture loss acted as a numeric click");

    pointer.click(center);
    text.setText("1200 Hz", false);
    auto& present = parameter(processor, "band.01.present");
    present.setValueNotifyingHost(0);
    editor.grabKeyboardFocus();
    dispatchNativeMessages();
    require(present.getValue() == 0 && frequency.getValue() == before, "deleted slot received stale numeric text");
   #else
    juce::ignoreUnused(processor, editor);
   #endif
}

void saveNativeEditor(juce::AudioProcessorEditor& editor, const juce::File& output,
                      juce::Component* popup = nullptr, float renderScale = 1.0f)
{
    auto area = editor.getScreenBounds();
    if (popup) area = area.getUnion(popup->getScreenBounds());
    const auto widthToRender = popup ? area.getWidth() : editor.getWidth();
    const auto heightToRender = popup ? area.getHeight() : editor.getHeight();
    juce::Image image(juce::Image::ARGB, juce::roundToInt(widthToRender * renderScale),
                      juce::roundToInt(heightToRender * renderScale), true);
    {
        juce::Graphics graphics(image);
        graphics.fillAll(juce::Colours::black);
        if (renderScale != 1.0f) graphics.addTransform(juce::AffineTransform::scale(renderScale));
        auto paint = [&](juce::Component& component)
        {
            juce::Graphics::ScopedSaveState save(graphics);
            graphics.setOrigin(component.getScreenBounds().getPosition() - area.getPosition());
            component.paintEntireComponent(graphics, true);
        };
        paint(editor);
        if (popup) paint(*popup);
    }
    output.getParentDirectory().createDirectory();
    auto stream = output.createOutputStream();
    require(stream != nullptr, "native editor screenshot stream");
    const auto width = image.getWidth(), height = image.getHeight();
    const auto stride = (width * 3 + 3) & ~3;
    std::array<std::uint8_t, 54> header{};
    header[0] = 'B'; header[1] = 'M';
    const auto put32 = [&header](std::size_t offset, std::uint32_t value)
    {
        for (int byte = 0; byte < 4; ++byte)
            header[offset + static_cast<std::size_t>(byte)] = static_cast<std::uint8_t>(value >> (8 * byte));
    };
    put32(2, static_cast<std::uint32_t>(54 + stride * height));
    put32(10, 54); put32(14, 40);
    put32(18, static_cast<std::uint32_t>(width));
    put32(22, static_cast<std::uint32_t>(height));
    header[26] = 1; header[28] = 24;
    put32(34, static_cast<std::uint32_t>(stride * height));
    require(stream->write(header.data(), header.size()), "native editor screenshot header");
    std::vector<std::uint8_t> row(static_cast<std::size_t>(stride));
    for (int y = height - 1; y >= 0; --y)
    {
        for (int x = 0; x < width; ++x)
        {
            const auto pixel = image.getPixelAt(x, y);
            const auto offset = static_cast<std::size_t>(x * 3);
            row[offset] = pixel.getBlue();
            row[offset + 1] = pixel.getGreen();
            row[offset + 2] = pixel.getRed();
        }
        require(stream->write(row.data(), row.size()), "native editor screenshot pixels");
    }
}

juce::TextButton& rangeButton(juce::AudioProcessorEditor& editor, int db)
{
    return control<juce::TextButton>(editor, "graph-gain-range-" + juce::String(db));
}

void setGraphRange(juce::AudioProcessorEditor& editor, int db)
{
    auto& button = rangeButton(editor, db);
    button.setToggleState(true, juce::dontSendNotification);
    button.onClick();
}

void checkPhase4AMaintenance()
{
   #if JUCE_WINDOWS
    using namespace wfaw;
    std::unique_ptr<juce::AudioProcessor> processor(createPluginFilter());
    std::unique_ptr<juce::AudioProcessorEditor> editor(processor->createEditorAndMakeActive());
    dsp::EqTargets targets;
    targets.bands[0] = {true, true, {dsp::FilterShape::bell, 200, 4, 1}};
    targets.bands[1] = {true, false, {dsp::FilterShape::bell, 1000, -4, 1}};
    targets.bands[2] = {true, true, {dsp::FilterShape::bell, 6000, 0, 1}};
    fixtureState(*processor, *editor, targets);
    GraphPointer pointer(*editor);
    const auto slot = [&](int n) -> juce::TextButton&
    {
        return control<juce::TextButton>(*editor, "slot-0" + juce::String(n));
    };
    const auto checkSelected = [&](bool first, bool second, bool third, const char* why)
    {
        const std::array actual{slot(1).getToggleState(), slot(2).getToggleState(), slot(3).getToggleState()};
        if (actual != std::array{first, second, third})
            std::cerr << why << ": selected slots 1–3 = " << actual[0] << actual[1] << actual[2] << '\n';
        require(actual == std::array{first, second, third}, why);
    };
    const auto path = juce::SystemStats::getEnvironmentVariable("WFAW_ROUTING_MAINTENANCE_SCREENSHOT", {});
    const auto capture = [&](const juce::String& name)
    {
        if (path.isNotEmpty()) saveNativeEditor(*editor, juce::File(path).getSiblingFile("editor-phase-4A-" + name + ".bmp"));
    };
    auto& enable = control<juce::ToggleButton>(*editor, "overview-enable-02");
    pointer.send(enable.getBounds().getCentre().toFloat(), 0);
    pointer.click(enable.getBounds().getCentre().toFloat());
    checkSelected(false, true, false, "enabling a band did not select it");
    require(savedTargets(*processor).bands[1].enabled, "enable click did not reach processor");
    pointer.click(enable.getBounds().getCentre().toFloat());
    require(!savedTargets(*processor).bands[1].enabled, "second enable click did not disable the band");
    checkSelected(false, true, false, "disabling a band lost its selection");
    auto& disabledGain = control<ui::NumericField>(*editor, "overview-gainDb-02");
    require(disabledGain.isEnabled(), "disabled band lost its gain editor");
    auto& bandwidth = control<ui::NumericField>(*editor, "overview-q-02");
    slot(1).onClick();
    pointer.click(bandwidth.getBounds().getCentre().toFloat());
    checkSelected(false, true, false, "clicking a disabled band's Q did not select it");
    require(editor->getPeer()->handleKeyPress(juce::KeyPress(juce::KeyPress::escapeKey)), "cancel inline Q edit");
    dispatchNativeMessages();

    setGraphRange(*editor, 30);
    const juce::Point<float> start(345, 155), end(655, 335), extra(735, 165), right(865, 338);
    constexpr auto left = juce::ModifierKeys::leftButtonModifier;
    constexpr auto shift = juce::ModifierKeys::shiftModifier;
    pointer.send(start, 0);
    pointer.grabDown(start);
    pointer.send(end, left);
    capture("marquee");
    pointer.grabUp(end);
    checkSelected(true, true, false, "marquee omitted an enabled or disabled node");
    pointer.send(extra, 0);
    // A posted Shift flag cannot change GetAsyncKeyState in JUCE's Windows peer.
    // Deliver the modifier through peer dispatch, then establish native capture
    // with the button already held so the HWND delivers the matching release.
    {
        const juce::ScopedValueSetter held(juce::ModifierKeys::currentModifiers,
                                           juce::ModifierKeys(left | shift));
        pointer.send(extra, left | shift);
        pointer.grabDown(extra);
    }
    pointer.send(right, left | shift);
    capture("marquee-shift");
    pointer.grabUp(right);
    checkSelected(true, true, true, "Shift marquee did not add to selection");

    pointer.grabDown(start);
    pointer.send(end, left);
    require(editor->getPeer()->handleKeyPress(juce::KeyPress(juce::KeyPress::escapeKey)), "marquee Escape unhandled");
    pointer.grabUp(end);
    checkSelected(true, true, true, "Escape committed a marquee");
    pointer.grabDown(extra);
    pointer.send(right, left);
    require(ReleaseCapture() != 0, "native marquee capture was unavailable");
    pointer.grabUp(right);
    checkSelected(true, true, true, "capture loss committed a marquee");

    auto& dynamicEnable = parameter(*processor, "band.01.dynamicEnabled");
    auto& dynamicRange = parameter(*processor, "band.02.dynamicRangeDb");
    dynamicEnable.setValueNotifyingHost(1);
    dynamicRange.setValueNotifyingHost(dynamicRange.convertTo0to1(11));
    const auto beforeReset = savedTargets(*processor);
    auto& resetGain = parameter(*processor, "band.01.gainDb");
    auto& resetEnabled = parameter(*processor, "band.02.enabled");
    {
        ParameterEvents gainEvents(resetGain), enabledEvents(resetEnabled);
        require(editor->getPeer()->handleKeyPress(juce::KeyPress(juce::KeyPress::backspaceKey)), "marquee Backspace");
        const auto reset = savedTargets(*processor);
        for (std::size_t i = 0; i < 3; ++i)
            require(reset.bands[i].present && reset.bands[i].enabled
                    && reset.bands[i].spec.shape == dsp::FilterShape::bell
                    && std::abs(reset.bands[i].spec.frequencyHz - 1000) < .002
                    && reset.bands[i].spec.gainDb == 0 && std::abs(reset.bands[i].spec.q - 1) < .0001
                    && reset.bands[i].placement == routing::Placement::stereo, "group reset defaults");
        require(!reset.bands[0].dynamics.enabled && std::abs(reset.bands[1].dynamics.rangeDb + 6) < .001,
                "group reset left dynamic settings");
        require(gainEvents.begins == 1 && gainEvents.ends == 1 && gainEvents.values == 1
                && enabledEvents.begins == 1 && enabledEvents.ends == 1 && enabledEvents.values == 1,
                "group reset host gestures and notifications");
    }
    checkSelected(true, true, true, "group reset changed selection");
    auto& undoReset = control<juce::TextButton>(*editor, "undo");
    undoReset.onClick();
    require(ui::sameTargets(savedTargets(*processor), beforeReset), "group reset Undo");
    control<juce::TextButton>(*editor, "redo").onClick();
    require(std::abs(savedTargets(*processor).bands[2].spec.frequencyHz - 1000) < .002, "group reset Redo");
    undoReset.onClick();
    require(savedTargets(*processor).bands[0].dynamics.enabled, "group reset second Undo lost dynamics");

    const auto first = dragPoint(200, 4);
    pointer.send(first, 0);
    pointer.send(first, left);
    pointer.send(first - juce::Point<float>{0, 18}, left);
    pointer.send(first - juce::Point<float>{0, 18}, 0);
    const auto edited = savedTargets(*processor);
    for (std::size_t i = 0; i < 3; ++i)
        require(std::abs(edited.bands[i].spec.gainDb - targets.bands[i].spec.gainDb - 3) < .001,
                "marquee group did not share the drag delta");
    control<juce::TextButton>(*editor, "undo").onClick();
    const auto undone = savedTargets(*processor);
    for (std::size_t i = 0; i < 3; ++i)
        require(std::abs(undone.bands[i].spec.gainDb - targets.bands[i].spec.gainDb) < .001,
                "marquee group did not undo in one step");
    slot(1).onClick();
    setGraphRange(*editor, 3);
    control<juce::ToggleButton>(*editor, "global-bypass").grabKeyboardFocus();
    capture("bypass-focus");
    control<juce::ToggleButton>(*editor, "audition-mode").grabKeyboardFocus();
    capture("headphone-focus");
    slot(1).grabKeyboardFocus();
    capture("band-focus");
    processor->editorBeingDeleted(editor.get());
   #endif
}

void checkPhase4ARoutedAllocations()
{
    using namespace wfaw;
    dsp::EqEngine engine;
    dsp::EqTargets targets;
    targets.bands[0] = {true, true, {dsp::FilterShape::bell, 1000, 8, 2}};
    require(engine.prepare(48000, 2, targets), "prepare internal routed path");
    targets.bands[0].placement = routing::Placement::side;
    const auto routed = state::encode({targets});
    require(routed && state::decode(*routed)->eq.bands[0].placement == routing::Placement::side,
            "schema 5 lost routed placement");
    require(engine.setTargets(targets), "retarget internal routing");
    float left[1024]{}, right[1024]{};
    left[0] = .2f;
    right[0] = -.2f;
    float* buffers[]{left, right};
    unsigned allocations = 0;
    callbackAllocations = &allocations;
    const auto processed = engine.process(buffers, 2, 1024);
    callbackAllocations = nullptr;
    require(processed && allocations == 0 && engine.latencySamples() == 0, "mixed routing allocation or latency");
}

template<class Sample>
void checkPhase4BCProcessor()
{
    using namespace wfaw;
    using routing::Placement;
    std::unique_ptr<juce::AudioProcessor> processor(createPluginFilter());
    state::Targets setup;
    setup.eq.bands[0] = {true, true, {dsp::FilterShape::bell, 997, 9, 2}, Placement::side};
    setup.eq.bands[1] = {true, true, {dsp::FilterShape::bell, 731, -4, 1}, Placement::left};
    const auto restore = [&](const auto& target)
    {
        const auto bytes = state::encode(target);
        require(bytes.has_value(), "routed state encodes");
        processor->setStateInformation(bytes->data(), static_cast<int>(bytes->size()));
    };
    restore(setup);
    auto& choice = parameter(*processor, "band.01.placement");
    juce::MidiBuffer midi;
    constexpr int frames = 256;
    for (int channels : {2, 1, 2})
    {
        auto layout = processor->getBusesLayout();
        layout.inputBuses.getReference(0) = juce::AudioChannelSet::canonicalChannelSet(channels);
        layout.outputBuses.getReference(0) = layout.inputBuses[0];
        require(processor->setBusesLayout(layout), "routed layout change");
        processor->prepareToPlay(48000, frames);
        require(savedTargets(*processor).bands[0].placement == Placement::side, "layout lost stored Side placement");
        dsp::EqEngine reference;
        require(reference.prepare(48000, channels, savedTargets(*processor)), "prepare ordered native audio reference");
        juce::AudioBuffer<Sample> buffer(channels, frames);
        std::array<std::array<Sample, frames>, 2> expected{};
        Sample* referenceSamples[]{expected[0].data(), expected[1].data()};
        for (int block = 0; block < 30; ++block)
        {
            const int ordinal = block == 29 ? 4 : block % 5;
            choice.setValueNotifyingHost(choice.convertTo0to1(static_cast<float>(ordinal)));
            const auto targets = savedTargets(*processor);
            require(targets.bands[0].placement == Placement(ordinal) && reference.setTargets(targets),
                    "native automated ordinal");
            for (int ch = 0; ch < channels; ++ch)
                for (int i = 0; i < frames; ++i)
                {
                    const auto val = Sample(.15 * std::sin((block * frames + i) * (.11 + .017 * ch)));
                    buffer.setSample(ch, i, val);
                    expected[ch][i] = val;
                }
            unsigned allocations = 0;
            callbackAllocations = &allocations;
            processor->processBlock(buffer, midi);
            callbackAllocations = nullptr;
            require(allocations == 0 && reference.process(referenceSamples, channels, frames), "routed callback allocation/shape");
            for (int ch = 0; ch < channels; ++ch)
                require(std::memcmp(buffer.getReadPointer(ch), expected[ch].data(), sizeof(Sample) * frames) == 0,
                        "native routed cascade diverged during automation");
        }
        processor->releaseResources();
    }

    // Use a saved stereo correction on the matching layout and reject it for
    // mono on the first offline block, where learning is unavailable.
    setup.autoGain = true;
    setup.held = {-6, true, false, 2};
    for (int channels : {2, 1})
    {
        auto layout = processor->getBusesLayout();
        layout.inputBuses.getReference(0) = juce::AudioChannelSet::canonicalChannelSet(channels);
        layout.outputBuses.getReference(0) = layout.inputBuses[0];
        require(processor->setBusesLayout(layout), "routed recall layout");
        restore(setup);
        processor->setNonRealtime(true);
        processor->prepareToPlay(48000, frames);
        juce::AudioBuffer<Sample> buffer(channels, frames);
        buffer.clear();
        buffer.setSample(0, 0, Sample(.25));
        processor->processBlock(buffer, midi);
        const auto recalled = savedState(*processor).held;
        require(recalled.valid == (channels == 2) && (channels != 2 || recalled.db == -6)
                && (channels != 1 || buffer.getSample(0, 0) == Sample(.25)),
                "routed held recall survived incompatible layout or changed compatible correction");
        require(processor->getLatencySamples() == 0, "routed processor introduced latency");
        processor->releaseResources();
    }
}

void checkPhase4BCEditor()
{
   #if JUCE_WINDOWS
    using namespace wfaw;
    std::unique_ptr<juce::AudioProcessor> processor(createPluginFilter());
    std::unique_ptr<juce::AudioProcessorEditor> editor(processor->createEditorAndMakeActive());
    GraphPointer pointer(*editor);
    dsp::EqTargets targets;
    targets.bands[0] = {true, true, {dsp::FilterShape::bell, 180, 8, 2}, routing::Placement::left};
    targets.bands[1] = {true, false, {dsp::FilterShape::bell, 770, -4, 1}, routing::Placement::right};
    targets.bands[8] = {true, true, {dsp::FilterShape::bell, 1100, 6, 1}, routing::Placement::mid};
    targets.bands[9] = {true, true, {dsp::FilterShape::bell, 8700, 3, 1}};
    targets.bands[23] = {true, true, {dsp::FilterShape::bell, 3900, -7, 1}, routing::Placement::side};
    fixtureState(*processor, *editor, targets);
    const auto click = [&](juce::Component& c)
    {
        const auto position = c.getBounds().getCentre().toFloat();
        pointer.send(position, 0);
        pointer.click(position);
    };
    const auto file = juce::SystemStats::getEnvironmentVariable("WFAW_ROUTED_EDITOR_SCREENSHOT", {});
    const auto capture = [&](const juce::String& name, float scale = 1.0f)
    {
        if (file.isNotEmpty()) saveNativeEditor(*editor, juce::File(file).getSiblingFile("editor-phase-4E-" + name + ".bmp"), nullptr, scale);
    };
    const auto key = [&](int code, int flags = 0)
    {
        require(editor->getPeer()->handleKeyPress(juce::KeyPress(code, juce::ModifierKeys(flags), 0)),
                "routed editor ignored native keyboard input");
        dispatchNativeMessages();
    };
    const auto beforeView = savedTargets(*processor);
    for (int i = 0; i < 3; ++i)
    {
        auto& view = control<juce::TextButton>(*editor, "response-view-" + juce::String(i));
        click(view);
        require(view.getToggleState() && ui::sameTargets(beforeView, savedTargets(*processor)),
                "response view selection altered state");
        capture(i == 0 ? "all" : i == 1 ? "left-right" : "mid-side");
    }
    auto& freq02 = control<ui::NumericField>(*editor, "overview-frequencyHz-02");
    const juce::Point<float> background(static_cast<float>(freq02.getRight() + 6), static_cast<float>(freq02.getBounds().getCentreY()));
    pointer.send(background, 0);
    pointer.click(background);
    auto& slot02 = control<juce::TextButton>(*editor, "slot-02");
    require(slot02.getToggleState() && ui::sameTargets(beforeView, savedTargets(*processor)),
            "disabled band margin did not select without editing");
    auto& placement = control<juce::TextButton>(*editor,"overview-placement-02");
    require(placement.getTitle().contains("Right"),"placement button accessibility name");
    click(placement);
    awaitRefresh([] { return juce::Component::getCurrentlyModalComponent() != nullptr; }, "native placement menu");
    auto& popup = *juce::Component::getCurrentlyModalComponent();
    const auto placementSize = popup.getLocalBounds();
    require(placementSize.getHeight() >= 5 * ui::BandMenuLook::rowHeight && placementSize.getWidth() < 200,
            "placement menu was not sized to its contents");
    if (file.isNotEmpty())
        saveNativeEditor(*editor, juce::File(file).getSiblingFile("editor-phase-4E-placement-menu.bmp"), &popup);
    require(popup.keyPressed(juce::KeyPress(juce::KeyPress::upKey))
         && popup.keyPressed(juce::KeyPress(juce::KeyPress::returnKey)), "placement menu keyboard selection");
    awaitRefresh([&]
    {
        dispatchNativeMessages();
        return juce::Component::getCurrentlyModalComponent() == nullptr
            && savedTargets(*processor).bands[1].placement == routing::Placement::left;
    },
                 "placement menu did not update the host parameter");
    control<juce::TextButton>(*editor,"undo").onClick();
    require(savedTargets(*processor).bands[1].placement == routing::Placement::right, "placement menu Undo");
    click(control<ui::ShapeIconButton>(*editor,"overview-shape-02"));
    awaitRefresh([] { return juce::Component::getCurrentlyModalComponent() != nullptr; }, "native filter menu");
    auto& shapePopup = *juce::Component::getCurrentlyModalComponent();
    require(shapePopup.getHeight() == placementSize.getHeight() && shapePopup.getWidth() > placementSize.getWidth(),
            "menus should share row sizing while fitting their labels");
    if (file.isNotEmpty())
        saveNativeEditor(*editor, juce::File(file).getSiblingFile("editor-phase-4E-filter-menu.bmp"), &shapePopup);
    require(shapePopup.keyPressed(juce::KeyPress(juce::KeyPress::escapeKey)), "dismiss filter menu");
    awaitRefresh([] { dispatchNativeMessages(); return juce::Component::getCurrentlyModalComponent() == nullptr; },
                 "filter menu dismissal");
    slot02.grabKeyboardFocus();
    key(juce::KeyPress::tabKey);
    auto& slot09 = control<juce::TextButton>(*editor, "slot-09");
    require(slot09.getToggleState() && slot09.isShowing(), "Tab did not skip empty slots or reveal page");
    capture("keyboard");
    auto& p = parameter(*processor,"band.09.q");
    ParameterEvents qEvents(p);
    key(juce::KeyPress::upKey, juce::ModifierKeys::ctrlModifier);
    require(std::abs(savedTargets(*processor).bands[8].spec.q - 1.1) < .0001
            && qEvents.begins == 1 && qEvents.ends == 1, "keyboard Q gesture");
    key(juce::KeyPress::returnKey);
    const auto field = [&](const char* name) -> juce::TextEditor&
    {
        auto& entry = control<ui::NumericField>(*editor, juce::String("overview-") + name + "-09");
        auto& text = *dynamic_cast<juce::TextEditor*>(entry.getChildComponent(0));
        require(text.isShowing() && text.hasKeyboardFocus(false), "numeric keyboard field did not get focus");
        return text;
    };
    field("frequencyHz").setText("12500",false);
    field("frequencyHz").setCaretPosition(5);
    key(juce::KeyPress::backspaceKey);
    require(field("frequencyHz").getText() == "1250", "Backspace in a numerical field performed a band reset");
    capture("numeric");
    key(juce::KeyPress::tabKey);
    field("gainDb").setText("-17",false);
    key(juce::KeyPress::escapeKey);
    const auto edited = savedTargets(*processor);
    require(std::abs(edited.bands[8].spec.frequencyHz - 1250) < .002 && std::abs(edited.bands[8].spec.gainDb - 6) < .001
            && slot09.hasKeyboardFocus(false), "numeric Tab/Escape transaction");
    key('Z',juce::ModifierKeys::ctrlModifier);
    require(std::abs(savedTargets(*processor).bands[8].spec.frequencyHz - 1100) < .002, "keyboard Undo");
    const auto singleBefore = savedTargets(*processor);
    key(juce::KeyPress::backspaceKey);
    const auto singleReset = savedTargets(*processor);
    require(singleReset.bands[8].present && std::abs(singleReset.bands[8].spec.frequencyHz - 1000) < .002
            && singleReset.bands[8].spec.gainDb == 0
            && singleReset.bands[8].placement == routing::Placement::stereo && slot09.getToggleState(), "single Backspace reset");
    key('Z',juce::ModifierKeys::ctrlModifier);
    require(ui::sameTargets(savedTargets(*processor), singleBefore), "single reset Undo");
    key(juce::KeyPress::F6Key);
    require(control<juce::ToggleButton>(*editor, "global-bypass").hasKeyboardFocus(false), "F6 exit from band navigation");
    editor->setSize(800,490);
    capture("minimum-150pct",1.5f);
    editor->setSize(1240,700);
    capture("expanded");
    editor->setSize(1040,610);
    processor->prepareToPlay(48000, 512);
    awaitRefresh([&] { return control<juce::Label>(*editor,"response-info").getText().startsWith("48.0 kHz"); },
                 "routed audition fixture");
    auto& headphone = control<juce::ToggleButton>(*editor, "audition-mode");
    click(headphone);
    setGraphRange(*editor,30);
    const auto position = dragPoint(180,8);
    pointer.send(position,0);
    capture("inspector");
    pointer.grabDown(position);
    juce::AudioBuffer<double> stereo(2,512);
    juce::MidiBuffer midi;
    for (int block = 0; block < 24; ++block)
    {
        for (int i = 0; i < stereo.getNumSamples(); ++i)
        {
            const auto x = .12 * std::sin(2 * std::numbers::pi * 180 * (block * 512 + i) / 48000.);
            stereo.setSample(0,i,x);
            stereo.setSample(1,i,-x);
        }
        processor->processBlock(stereo,midi);
    }
    auto& graph = dynamic_cast<ui::EqEditor&>(*editor);
    require(graph.hasAudibleAudition() && stereo.getRMSLevel(0,0,512) > .07
            && stereo.getMagnitude(1,0,512) < 1e-12, "native Left audition did not retain the source position");
    pointer.grabUp(position);
    rangeButton(*editor, 6).grabKeyboardFocus();
    require(rangeButton(*editor, 6).hasKeyboardFocus(false) && rangeButton(*editor, 30).getToggleState(),
            "scale keyboard focus changed the selected graph range");
    capture("range-focus");
    auto extreme = savedTargets(*processor);
    extreme.bands[0] = {true, true, {dsp::FilterShape::bell, 30000, 30, 24}};
    fixtureState(*processor, *editor, extreme);
    const auto edge = dragPoint(.49 * 48000,30) + juce::Point<float>{0,23};
    pointer.send(edge,0);
    require(control<juce::TextButton>(*editor,"context-placement").isShowing(), "maximum-value inspector is not visible");
    capture("inspector-maximum");
    processor->releaseResources();
    processor->editorBeingDeleted(editor.get());
   #endif
}

void checkDynamicEditor()
{
   #if JUCE_WINDOWS
    using namespace wfaw;
    constexpr int left = juce::ModifierKeys::leftButtonModifier;
    constexpr int shift = juce::ModifierKeys::shiftModifier;
    std::unique_ptr<juce::AudioProcessor> processor(createPluginFilter());
    std::unique_ptr<juce::AudioProcessorEditor> view(processor->createEditorAndMakeActive());
    auto& editor = dynamic_cast<ui::EqEditor&>(*view);
    GraphPointer pointer(editor);
    dsp::EqTargets targets;
    targets.bands[0] = {true, true, {dsp::FilterShape::bell, 1000, 0, 1}, routing::Placement::mid};
    targets.bands[1] = {true, true, {dsp::FilterShape::highShelf, 2400, 0, 1}, routing::Placement::right};
    fixtureState(*processor, editor, targets);
    setGraphRange(editor, 30);
    processor->prepareToPlay(48000, 1024);
    const auto destination = juce::SystemStats::getEnvironmentVariable("WFAW_DYNAMIC_EDITOR_SCREENSHOT", {});
    const auto capture = [&](const char* name, float scale = 1.0f)
    {
        if (destination.isNotEmpty())
            saveNativeEditor(editor, juce::File(destination).getSiblingFile("editor-phase-5C-dynamic-" + juce::String(name) + ".bmp"),
                             nullptr, scale);
    };
    auto& range = control<ui::NumericField>(editor, "dynamic-range");
    auto& meter = control<ui::NumericField>(editor, "dynamic-detector");
    auto& expand = control<juce::Button>(editor, "dynamic-expand");
    auto& threshold = control<ui::NumericField>(editor, "dynamic-threshold");
    auto& attack = control<ui::NumericField>(editor, "dynamic-attack");
    auto& release = control<ui::NumericField>(editor, "dynamic-release");
    auto& undo = control<juce::TextButton>(editor, "undo");
    auto& enabled = parameter(*processor, "band.01.dynamicEnabled");
    const auto node = dragPoint(1000, 0);
    const auto position = [&]
    {
        return meter.getPosition().toFloat() + meter.thresholdHandle().toFloat();
    };
    const auto write = [&](const juce::String& id, float physical)
    {
        auto& field = parameter(*processor, id);
        field.setValueNotifyingHost(field.convertTo0to1(physical));
    };
    const auto numeric = [&](ui::NumericField& field, const juce::String& value)
    {
        field.beginText();
        auto& input = *dynamic_cast<juce::TextEditor*>(field.getChildComponent(0));
        require(input.isShowing() && input.hasKeyboardFocus(false), "dynamic numeric input did not take focus");
        input.setText(value, false);
        input.onReturnKey();
    };

    pointer.send(node, 0);
    require(!editor.visibleInspectorBounds().isEmpty() && !range.isVisible(), "static inspector geometry");
    capture("static");
    pointer.grabDown(node);
    const auto staticHeld = editor.visibleInspectorBounds();
    require(!staticHeld.isEmpty() && !staticHeld.expanded(24).contains(node.roundToInt()),
            "static inspector lost clearance during capture");
    pointer.grabUp(node);
    require(!editor.visibleInspectorBounds().isEmpty(), "static inspector did not return on release");
    editor.grabKeyboardFocus();
    pointer.send({18, 25}, 0);
    const auto chooseDynamics = [&]
    {
        require(editor.getPeer()->handleKeyPress(juce::KeyPress(juce::KeyPress::F10Key, juce::ModifierKeys(shift), 0)),
                "node menu keyboard shortcut did not open");
        awaitRefresh([] { return juce::Component::getCurrentlyModalComponent() != nullptr; }, "dynamic node menu");
        auto& popup = *juce::Component::getCurrentlyModalComponent();
        for (int i = 0; i < 4; ++i)
            require(popup.keyPressed(juce::KeyPress(juce::KeyPress::downKey)), "dynamic menu row navigation");
        require(popup.keyPressed(juce::KeyPress(juce::KeyPress::returnKey)), "dynamic menu commit");
        awaitRefresh([] { dispatchNativeMessages(); return juce::Component::getCurrentlyModalComponent() == nullptr; },
                     "dynamic menu dismissal");
    };
    chooseDynamics();
    require(enabled.getValue() == 1, "node context action did not enable dynamics");
    chooseDynamics();
    require(enabled.getValue() == 0, "node context action did not disable dynamics");
    undo.onClick();
    require(enabled.getValue() == 1, "dynamic toggle Undo");
    control<juce::TextButton>(editor, "overview-dynamics-01").onClick();
    require(range.isVisible() && meter.isVisible() && expand.isVisible() && !threshold.isVisible(),
            "dynamic inspector should start collapsed");

    juce::AudioBuffer<float> block(2, 1024);
    juce::MidiBuffer midi;
    std::size_t sample = 0;
    const auto feed = [&]
    {
        for (int i = 0; i < block.getNumSamples(); ++i, ++sample)
        {
            const auto x = float(.24 * std::sin(2 * std::numbers::pi * double(sample) / 48)
                               + .09 * std::sin(2 * std::numbers::pi * double(sample) / 12));
            block.setSample(0, i, x);
            block.setSample(1, i, x);
        }
        processor->processBlock(block, midi);
        editor.pollDynamics();
    };
    write("band.01.dynamicThresholdDb", -40);
    awaitRefresh([&] { feed(); return editor.displaysLiveDynamics() && std::abs(meter.getValue() + 40) < .01; },
                 "combined response or threshold automation did not update");
    editor.grabKeyboardFocus();
    capture("compact");
    const auto compactBounds = editor.visibleInspectorBounds();
    const auto start = position();
    auto& hostThreshold = parameter(*processor, "band.01.dynamicThresholdDb");
    {
        ParameterEvents events(hostThreshold);
        pointer.send(start, 0);
        pointer.grabDown(start);
        const auto high = start - juce::Point<float>{0, 16};
        pointer.send(high, left);
        pointer.send(high + juce::Point<float>{0, 8}, left | shift);
        require(editor.visibleInspectorBounds() == compactBounds && meter.showsThresholdValue(), "meter moved during drag");
        capture("threshold-drag");
        pointer.grabUp(high + juce::Point<float>{0, 8});
        const auto expected = -40.0 + (16.0 - .8) * 100.0 / (meter.getHeight() - 18);
        require(events.begins == 1 && events.ends == 1 && events.values == 2
                && std::abs(savedTargets(*processor).bands[0].dynamics.thresholdDb - expected) < .01,
                "meter travel, Shift precision or host gesture");
    }
    undo.onClick();
    require(std::abs(meter.getValue() + 40) < .01, "meter drag was not one Undo");
    meter.grabKeyboardFocus();
    const auto keyUp = juce::KeyPress(juce::KeyPress::upKey, juce::ModifierKeys(shift), 0);
    require(meter.keyPressed(keyUp) && std::abs(meter.getValue() + 39.94) < .01, "accessible threshold fine key");
    numeric(meter, "-100 dBFS");
    require(meter.getValue() == -100, "meter numeric endpoint");

    expand.onClick();
    const auto expandedBounds = editor.visibleInspectorBounds();
    require(threshold.isVisible() && attack.isVisible() && release.isVisible()
            && expandedBounds.getWidth() > compactBounds.getWidth() && expandedBounds.getHeight() == compactBounds.getHeight(),
            "advanced column did not expand horizontally");
    numeric(threshold, "-37.25 dBFS");
    numeric(range, "+18.5 dB");
    numeric(attack, "0.25 ms");
    numeric(release, "1234 ms");
    const auto settings = savedTargets(*processor).bands[0].dynamics;
    require(std::abs(settings.thresholdDb + 37.25) < .001 && std::abs(settings.rangeDb - 18.5) < .001
            && std::abs(settings.attackMs - .25) < .001 && std::abs(settings.releaseMs - 1234) < .01
            && editor.visibleInspectorBounds() == expandedBounds, "advanced numeric edit or position");
    capture("expanded-inspector");
    editor.grabKeyboardFocus();
    pointer.send(node, 0);
    pointer.grabDown(node);
    const auto held = editor.visibleInspectorBounds();
    require(!held.isEmpty() && threshold.isVisible() && !held.expanded(24).contains(node.roundToInt())
            && editor.getComponentAt(threshold.getBounds().getCentre()) == &editor,
            "expanded inspector obstructed node drag or intercepted capture");
    const auto moved = node + juce::Point<float>{36, 28};
    pointer.send(moved, left);
    require(!editor.visibleInspectorBounds().isEmpty()
            && !editor.visibleInspectorBounds().expanded(24).contains(moved.roundToInt()),
            "expanded inspector failed to clear the moving pointer");
    pointer.grabUp(moved);
    require(!editor.visibleInspectorBounds().isEmpty() && threshold.isVisible(), "expanded inspector did not return");
    undo.onClick();
    require(std::abs(savedTargets(*processor).bands[0].spec.frequencyHz - 1000) < .01, "graph drag Undo after inspector edit");
    expand.onClick();
    require(!threshold.isVisible() && range.isVisible(), "advanced column did not retract");

    write("band.02.dynamicEnabled", 1);
    write("band.02.dynamicThresholdDb", -46);
    for (int i = 0; i < 12; ++i) feed();
    awaitRefresh([&] { feed(); return editor.displaysLiveDynamics(); }, "two-band live display");
    capture("boost-and-cut");
    write("global.bypass", 1);
    awaitRefresh([&] { feed(); return !editor.displaysLiveDynamics(); }, "bypass retained animated response");
    write("global.bypass", 0);
    write("band.01.shape", 3);
    awaitRefresh([&] { feed(); return !meter.isEnabled() && range.isVisible(); }, "unsupported shape hid stored dynamics");
    require(savedTargets(*processor).bands[0].dynamics.enabled, "cut discarded dynamics");
    write("band.01.shape", 0);
    awaitRefresh([&] { feed(); return meter.isEnabled(); }, "return to Bell did not restore dynamics");

    write("band.02.frequencyHz", 1000);
    awaitRefresh([&] { feed(); return control<juce::TextButton>(editor, "overview-dynamics-02").isVisible(); },
                 "overlapping dynamic band was not accessible from the overview");
    control<juce::TextButton>(editor, "overview-dynamics-02").onClick();
    require(std::abs(meter.getValue() + 46) < .01, "overlapping band inspector showed the other band's threshold");
    editor.grabKeyboardFocus();
    capture("overlapping-bands");
    control<juce::TextButton>(editor, "overview-dynamics-01").onClick();
    editor.grabKeyboardFocus();
    for (const auto size : {juce::Point<int>{800, 490}, juce::Point<int>{1240, 700}})
    {
        editor.setSize(size.x, size.y);
        const float hz = size.x == 800 ? 30000.f : 10.f;
        write("band.01.frequencyHz", hz);
        for (const float db : {30.f, -30.f})
        {
            write("band.01.gainDb", db);
            auto& overviewGain = control<ui::NumericField>(editor, "overview-gainDb-01");
            awaitRefresh([&] { feed(); return std::abs(overviewGain.getValue() - db) < .001; },
                         "edge inspector did not follow the node target");
            if (!threshold.isVisible()) expand.onClick();
            const auto bounds = editor.visibleInspectorBounds();
            const ui::graph::Rect plot{60., 80., double(size.x - 118), double(size.y - 250)};
            const auto nodeAtEdge = ui::graph::nodePosition(plot, savedTargets(*processor).bands[0].spec);
            require(editor.getLocalBounds().contains(bounds) && bounds.contains(threshold.getBounds())
                    && bounds.contains(meter.getBounds()) && nodeAtEdge
                    && !bounds.expanded(13).contains(juce::roundToInt(nodeAtEdge->x), juce::roundToInt(nodeAtEdge->y)),
                    "expanded inspector clipped or obstructed a graph corner");
            if (db != 30.f || size.x == 800)
            {
                for (int i = 0; i < 8; ++i) feed();
                capture(size.x == 800 ? (db > 0 ? "minimum-right-top-150pct" : "minimum-right-bottom-150pct")
                                      : "expanded-left-bottom-200pct", size.x == 800 ? 1.5f : 2.0f);
            }
        }
    }
    juce::MemoryBlock stored;
    processor->getStateInformation(stored);
    processor->setNonRealtime(true);
    feed();
    require(!editor.displaysLiveDynamics(), "offline processing retained a live response");
    processor->setNonRealtime(false);
    processor->releaseResources();
    editor.pollDynamics();
    require(!editor.displaysLiveDynamics(), "stopped processor displayed stale response");
    processor->editorBeingDeleted(&editor);
    view.reset();
    processor->setStateInformation(stored.getData(), static_cast<int>(stored.getSize()));
    processor->prepareToPlay(48000, 1024);
    view.reset(processor->createEditorAndMakeActive());
    auto& reopened = dynamic_cast<ui::EqEditor&>(*view);
    GraphPointer reopenedPeer(reopened);
    control<juce::TextButton>(reopened, "overview-dynamics-01").onClick();
    const auto& restoredMeter = control<ui::NumericField>(reopened, "dynamic-detector");
    require(restoredMeter.isVisible() && std::abs(restoredMeter.getValue() + 37.25) < .001
            && !control<ui::NumericField>(reopened, "dynamic-threshold").isVisible()
            && !reopened.displaysLiveDynamics(), "reopened inspector state or telemetry epoch");
    processor->releaseResources();
    processor->editorBeingDeleted(&reopened);
   #endif
}

void checkPhase5cDrags()
{
   #if JUCE_WINDOWS
    using namespace wfaw;
    constexpr int left = juce::ModifierKeys::leftButtonModifier;
    constexpr int shift = juce::ModifierKeys::shiftModifier;
    std::unique_ptr<juce::AudioProcessor> processor(createPluginFilter());
    std::unique_ptr<juce::AudioProcessorEditor> view(processor->createEditorAndMakeActive());
    auto& editor = dynamic_cast<ui::EqEditor&>(*view);
    juce::Component host;
    GraphPointer pointer(editor, &host);
    auto& undo = control<juce::TextButton>(editor, "undo");
    auto& frequency = control<ui::NumericField>(editor, "overview-frequencyHz-01");
    auto& gain = control<ui::NumericField>(editor, "overview-gainDb-01");
    const std::array fixtures{std::pair{juce::Point<int>{1040, 610}, 1.f},
                              std::pair{juce::Point<int>{800, 490}, 1.5f},
                              std::pair{juce::Point<int>{960, 575}, 2.f}};
    for (const auto& [size, componentScale] : fixtures)
    {
        editor.setScaleFactor(componentScale);
        editor.setSize(size.x, size.y);
        host.setSize(juce::roundToInt(size.x * componentScale), juce::roundToInt(size.y * componentScale));
        const ui::graph::Rect plot{60., 80., double(size.x - 118), double(size.y - 250)};
        const auto coordinates = [&](juce::Point<float> p)
        {
            return host.getLocalPoint(&editor, p);
        };
        for (auto scale : ui::gainRanges)
        {
            const auto edge = ui::gainLimit(scale);
            setGraphRange(editor, edge);
            for (const bool dynamic : {false, true})
            {
                // Use the visible part of the scaled editor even on a small runner desktop.
                // Alternating nodes also keeps successive presses out of the double-click gesture.
                const double startHz = dynamic ? 140. : 75.;
                state::Targets targets;
                targets.eq.bands[0] = {true, true, {dsp::FilterShape::bell, startHz, 0, 1},
                                       routing::Placement::mid, {dynamic, -8, -24, 10, 100}};
                const auto wire = *state6::encode(targets);
                processor->setStateInformation(wire.data(), static_cast<int>(wire.size()));
                awaitRefresh([&] { return std::abs(frequency.getValue() - startHz) < .01
                                         && std::abs(gain.getValue()) < .001; }, "scale fixture restored targets");
                const auto start = *ui::graph::nodePosition(plot, targets.eq.bands[0].spec, scale);
                const juce::Point<float> node{float(2 * std::round(start.x * .5)), float(2 * std::round(start.y * .5))};
                pointer.send(coordinates({12, 14}), 0);
                pointer.send(coordinates(node), 0);
                awaitRefresh([&] { return editor.visibleInspectorBounds().isEmpty() == false; }, "scale fixture inspector");
                const auto nativeStart = coordinates(node);
                const auto nativeEnd = coordinates(node + juce::Point<float>{22, -24});
                std::cout << "Press " << size.x << 'x' << size.y << " @ " << componentScale
                          << ", range " << edge << ", dynamic " << dynamic << ", host "
                          << host.getWidth() << 'x' << host.getHeight() << ", peer point "
                          << nativeStart.x << ',' << nativeStart.y << '\n';
                auto& gainParam = parameter(*processor, "band.01.gainDb");
                ParameterEvents gestures(gainParam);
                pointer.grabDown(coordinates(node));
                const auto held = editor.visibleInspectorBounds();
                require(!held.isEmpty() && !held.expanded(24).contains(node.roundToInt()),
                        "scale drag inspector covered the node");
                const juce::Point<float> normal{22, -24}, fine{14, -16};
                pointer.send(coordinates(node + normal), left);
                const auto panel = editor.visibleInspectorBounds();
                require(panel.isEmpty() || !panel.expanded(24).contains((node + normal).roundToInt()),
                        "scale drag inspector covered the pointer");
                if (dynamic && edge == 12)
                    if (const auto path = juce::SystemStats::getEnvironmentVariable("WFAW_LEARN_SCREENSHOTS", {});
                        path.isNotEmpty())
                        saveNativeEditor(editor, juce::File(path).getChildFile("editor-phase-5F-drag-"
                            + juce::String(juce::roundToInt(componentScale * 100)) + "pct.bmp"), nullptr, componentScale);
                const auto ordinary = savedTargets(*processor).bands[0];
                const auto expectedOrdinaryGain = 48. * edge / plot.h;
                std::cout << "Scale fixture " << size.x << 'x' << size.y << " @ " << componentScale
                          << ", range " << edge << ", dynamic " << dynamic << ", native coordinates "
                          << nativeStart.x << ',' << nativeStart.y << " to " << nativeEnd.x << ',' << nativeEnd.y
                          << ", gain " << ordinary.spec.gainDb << " (expected " << expectedOrdinaryGain
                          << "), frequency " << ordinary.spec.frequencyHz << '\n';
                require(std::abs(ordinary.spec.gainDb - expectedOrdinaryGain) < .001,
                        "node did not follow vertical pointer at the selected scale");
                pointer.send(coordinates(node + normal + fine), left | shift);
                pointer.grabUp(coordinates(node + normal + fine));
                const auto moved = savedTargets(*processor).bands[0];
                const auto expectedGain = 2. * edge * (24. + 1.6) / plot.h;
                const auto expectedFrequency = startHz * std::pow(3000., (22. + 1.4) / plot.w);
                require(std::abs(moved.spec.gainDb - expectedGain) < .002
                        && std::abs(moved.spec.frequencyHz - expectedFrequency) < .15
                        && moved.dynamics.enabled == dynamic
                        && gestures.begins == 1 && gestures.ends == 1
                        && !editor.visibleInspectorBounds().isEmpty(), "scale gesture, frequency, Shift or release");
                undo.onClick();
                require(std::abs(savedTargets(*processor).bands[0].spec.gainDb) < .001
                        && !undo.isEnabled(), "scale drag should undo in one step");
            }
        }
    }
    std::cout << "Phase 5C native pointer alignment: 30 static/dynamic EQ scale, editor-size and host-scale cases passed.\n";
    processor->editorBeingDeleted(&editor);
   #endif
}

void checkPhase5cInspector()
{
   #if JUCE_WINDOWS
    using namespace wfaw;
    constexpr int left = juce::ModifierKeys::leftButtonModifier;
    constexpr int shift = juce::ModifierKeys::shiftModifier;
    std::unique_ptr<juce::AudioProcessor> processor(createPluginFilter());
    std::unique_ptr<juce::AudioProcessorEditor> view(processor->createEditorAndMakeActive());
    auto& editor = dynamic_cast<ui::EqEditor&>(*view);
    GraphPointer pointer(editor);
    dsp::EqTargets targets;
    targets.bands[0] = {true, true, {dsp::FilterShape::bell, 1000, 0, 1}};
    fixtureState(*processor, editor, targets);
    setGraphRange(editor, 30);
    const auto node = dragPoint(1000, 0);
    const auto destination = juce::SystemStats::getEnvironmentVariable("WFAW_INSPECTOR_SCREENSHOT", {});
    const auto capture = [&](const char* name, float scale = 1.f, juce::Component* popup = nullptr)
    {
        if (destination.isNotEmpty())
            saveNativeEditor(editor, juce::File(destination).getSiblingFile("editor-phase-5C-" + juce::String(name) + ".bmp"),
                             popup, scale);
    };
    auto& hz = control<ui::NumericField>(editor, "inspector-frequency");
    auto& db = control<ui::NumericField>(editor, "inspector-gain");
    auto& q = control<ui::NumericField>(editor, "inspector-q");
    auto& range = control<ui::NumericField>(editor, "dynamic-range");
    auto& meter = control<ui::NumericField>(editor, "dynamic-detector");
    auto& threshold = control<ui::NumericField>(editor, "dynamic-threshold");
    auto& attack = control<ui::NumericField>(editor, "dynamic-attack");
    auto& release = control<ui::NumericField>(editor, "dynamic-release");
    auto& expand = control<juce::Button>(editor, "dynamic-expand");
    auto& enable = control<juce::TextButton>(editor, "inspector-band-enable");
    auto& badge = control<juce::TextButton>(editor, "build-phase");
    auto& undo = control<juce::TextButton>(editor, "undo");
    const auto key = [&](int code, int flags = 0, juce::juce_wchar text = 0)
    {
        require(editor.getPeer()->handleKeyPress(juce::KeyPress(code, juce::ModifierKeys(flags), text)),
                "native inspector key was ignored");
    };
    const auto type = [&](const juce::String& text)
    {
        for (auto chars = text.getCharPointer(); !chars.isEmpty();)
        {
            const auto c = chars.getAndAdvance();
            key(int(c), 0, c);
        }
    };
    const auto requireFocus = [](ui::NumericField& field)
    {
        require(field.hasKeyboardFocus(false), "inspector Tab did not focus the expected field");
    };
    const auto tooltip = badge.getTooltip();
    const auto expectedPhase = juce::SystemStats::getEnvironmentVariable("WFAW_EXPECTED_PHASE", build::phase);
    const auto expectedRevision = juce::SystemStats::getEnvironmentVariable("WFAW_EXPECTED_REVISION", build::revision);
    require(badge.getButtonText() == "Phase " + expectedPhase && tooltip.isEmpty()
            && expectedRevision == build::revision && juce::String(build::date).length() == 10,
            "compiled build badge metadata");
    badge.grabKeyboardFocus();
    key(juce::KeyPress::returnKey);
    awaitRefresh([] { dispatchNativeMessages(); return juce::Component::getCurrentlyModalComponent() != nullptr; },
                 "persistent build information");
    auto& about = *juce::Component::getCurrentlyModalComponent();
    capture("build-information", 1.f, &about);
    require(about.keyPressed(juce::KeyPress(juce::KeyPress::returnKey)), "build information close button");
    awaitRefresh([] { dispatchNativeMessages(); return juce::Component::getCurrentlyModalComponent() == nullptr; },
                 "build information dismissal");
    std::cout << "Visible build: " << badge.getButtonText() << " " << build::revision << " " << build::date << " UTC\n";

    pointer.send(node, 0);
    require(hz.isVisible() && db.isVisible() && q.isVisible(), "static inspector fields missing");
    const auto staticBounds = editor.visibleInspectorBounds();
    capture("static");
    hz.grabKeyboardFocus();
    type("1250");
    key(juce::KeyPress::tabKey);
    requireFocus(db);
    type("-2.5");
    key(juce::KeyPress::tabKey);
    requireFocus(q);
    type("1.8");
    key(juce::KeyPress::tabKey, shift);
    requireFocus(db);
    capture("keyboard-focus");
    type("-8");
    key(juce::KeyPress::escapeKey);
    require(std::abs(hz.getValue() - 1250) < .01 && std::abs(db.getValue() + 2.5) < .001
            && std::abs(q.getValue() - 1.8) < .001 && editor.visibleInspectorBounds() == staticBounds,
            "static keyboard values, Escape or panel stability");
    const auto qCenter = q.getBounds().getCentre().toFloat();
    {
        ParameterEvents events(parameter(*processor, "band.01.q"));
        pointer.send(qCenter, 0);
        pointer.grabDown(qCenter);
        pointer.send(qCenter - juce::Point<float>{0, 13}, left);
        pointer.grabUp(qCenter - juce::Point<float>{0, 13});
        require(q.getValue() > 2.1 && events.begins == 1 && events.ends == 1
                && editor.visibleInspectorBounds() == staticBounds, "static inspector drag transaction");
    }
    undo.onClick();
    require(std::abs(q.getValue() - 1.8) < .001, "static inspector drag Undo");
    enable.triggerClick();
    awaitRefresh([&] { dispatchNativeMessages(); return !savedTargets(*processor).bands[0].enabled; }, "band number toggle");
    require(savedTargets(*processor).bands[0].present && hz.isEnabled(), "band number removed or disabled editing");
    capture("disabled-band");
    undo.onClick();
    require(savedTargets(*processor).bands[0].enabled, "enable toggle Undo");
    auto& placement = control<juce::TextButton>(editor, "context-placement");
    placement.onClick();
    awaitRefresh([] { return juce::Component::getCurrentlyModalComponent() != nullptr; }, "floating placement menu");
    auto& popup = *juce::Component::getCurrentlyModalComponent();
    capture("placement-menu", 1.f, &popup);
    require(popup.keyPressed(juce::KeyPress(juce::KeyPress::downKey))
            && popup.keyPressed(juce::KeyPress(juce::KeyPress::returnKey)), "floating placement selection");
    awaitRefresh([&] { dispatchNativeMessages(); return savedTargets(*processor).bands[0].placement == routing::Placement::left; },
                 "floating placement did not apply");
    undo.onClick();
    require(savedTargets(*processor).bands[0].placement == routing::Placement::stereo, "floating placement Undo");

    db.grabKeyboardFocus();
    type("-14");
    key(juce::KeyPress::returnKey);
    const auto newNode = dragPoint(hz.getValue(), db.getValue()).roundToInt();
    require(std::abs(db.getValue() + 14) < .001 && !editor.visibleInspectorBounds().expanded(13).contains(newNode),
            "committed inspector gain left the node behind the panel");
    undo.onClick();
    require(std::abs(db.getValue() + 2.5) < .001, "inspector gain clearance Undo");

    parameter(*processor, "band.01.dynamicEnabled").setValueNotifyingHost(1);
    awaitRefresh([&] { return meter.isVisible(); }, "compact dynamic fields");
    auto compact = editor.visibleInspectorBounds();
    capture("compact");
    const auto handle = [&] { return meter.getPosition().toFloat() + meter.thresholdHandle().toFloat(); };
    pointer.send(handle(), 0);
    pointer.click(handle());
    require(!meter.getChildComponent(0)->isVisible(), "single click left a meter text editor");
    const auto readout = editor.thresholdReadoutBounds();
    require(!readout.isEmpty(), "compact threshold hover did not show a readout");
    require(!readout.intersects(meter.getBounds()), "threshold readout covered the meter");
    require(editor.getComponentAt(handle().roundToInt()) == &meter
            && editor.getComponentAt(readout.getCentre()) == &editor, "threshold readout intercepted pointer input");
    const auto start = handle();
    pointer.grabDown(start);
    pointer.send(start + juce::Point<float>{0, 6}, left);
    capture("compact-adjusting");
    pointer.grabUp(start + juce::Point<float>{0, 6});
    pointer.send({12, 14}, 0);
    awaitRefresh([&] { return editor.thresholdReadoutBounds().isEmpty(); }, "threshold readout remained after pointer left");
    capture("compact-pointer-outside");
    meter.grabKeyboardFocus();
    key(juce::KeyPress::returnKey);
    require(meter.getChildComponent(0)->isShowing(), "focused compact meter did not open deliberate numerical entry");
    type("-32.5");
    key(juce::KeyPress::returnKey);
    require(std::abs(meter.getValue() + 32.5) < .001, "compact exact threshold entry");
    pointer.click(handle());
    pointer.click(handle());
    require(meter.getChildComponent(0)->isShowing(), "compact meter double-click did not open exact entry");
    type("-71.25");
    key(juce::KeyPress::escapeKey);
    require(!meter.getChildComponent(0)->isVisible() && std::abs(meter.getValue() + 32.5) < .001,
            "compact meter Escape did not cancel exact entry");
    expand.onClick();
    const auto expanded = editor.visibleInspectorBounds();
    require(expanded.getHeight() == 104 && compact.getHeight() == 104
            && expanded.getWidth() == 384 && compact.getWidth() == 184, "compact and expanded inspector dimensions");
    std::cout << "Phase 5C inspector logical bounds: " << staticBounds.getWidth() << " x " << staticBounds.getHeight()
              << ", " << compact.getWidth() << " x " << compact.getHeight()
              << ", " << expanded.getWidth() << " x " << expanded.getHeight() << '\n';
    capture("expanded");
    const auto expandedHandle = handle();
    pointer.send(expandedHandle, 0);
    pointer.grabDown(expandedHandle);
    pointer.send(expandedHandle + juce::Point<float>{0, 6}, left);
    require(editor.thresholdReadoutBounds().isEmpty() && threshold.getValue() < -33.,
            "expanded meter showed duplicate tooltip or missed live threshold");
    capture("expanded-adjusting");
    pointer.grabUp(expandedHandle + juce::Point<float>{0, 6});
    hz.grabKeyboardFocus();
    type("1400"); key(juce::KeyPress::tabKey);
    requireFocus(db);
    type("1.5"); key(juce::KeyPress::tabKey);
    requireFocus(q);
    type("1.4"); key(juce::KeyPress::tabKey);
    requireFocus(range);
    type("-9"); key(juce::KeyPress::tabKey);
    requireFocus(threshold);
    type("-34"); key(juce::KeyPress::tabKey);
    requireFocus(attack);
    type("5 ms"); key(juce::KeyPress::tabKey);
    requireFocus(release);
    type("150 ms"); key(juce::KeyPress::tabKey, shift);
    requireFocus(attack);
    require(std::abs(hz.getValue() - 1400) < .03 && std::abs(db.getValue() - 1.5) < .001
            && std::abs(q.getValue() - 1.4) < .001 && std::abs(range.getValue() + 9) < .001
            && std::abs(threshold.getValue() + 34) < .001 && attack.displayText() == "5 ms"
            && release.displayText() == "150 ms" && editor.visibleInspectorBounds() == expanded,
            "expanded numeric field chain, formatting or stationary panel");
    key(juce::KeyPress::F6Key);
    require(editor.hasKeyboardFocus(false), "F6 did not return to graph navigation");
    for (const auto size : {juce::Point<int>{800, 490}, juce::Point<int>{1240, 700}})
    {
        editor.setSize(size.x, size.y);
        const auto bounds = editor.visibleInspectorBounds();
        require(editor.getLocalBounds().contains(bounds) && bounds.contains(attack.getBounds()),
                "scaled inspector clipped");
        capture(size.x == 800 ? "minimum-150pct" : "expanded-200pct", size.x == 800 ? 1.5f : 2.f);
    }
    processor->editorBeingDeleted(&editor);
   #endif
}

void checkPhase5dLearn()
{
   #if JUCE_WINDOWS
    using namespace wfaw;
    using Clock = std::chrono::steady_clock;
    for (const double rate : {44100., 48000., 96000.})
    {
        std::unique_ptr<juce::AudioProcessor> processor(createPluginFilter());
        state::Targets settings;
        settings.eq.bands[0] = {true, true, {dsp::FilterShape::bell, 1000, 0, 2},
                                routing::Placement::stereo, {true, -8, -40, 10, 100}};
        const auto initial = *state6::encode(settings);
        processor->setStateInformation(initial.data(), static_cast<int>(initial.size()));
        processor->prepareToPlay(rate, 512);
        std::unique_ptr<juce::AudioProcessorEditor> view(processor->createEditorAndMakeActive());
        auto& editor = dynamic_cast<ui::EqEditor&>(*view);
        GraphPointer pointer(editor);
        control<juce::TextButton>(editor, "overview-dynamics-01").onClick();
        control<juce::Button>(editor, "dynamic-expand").onClick();
        auto& button = control<juce::TextButton>(editor, "dynamic-learn");
        auto& p = parameter(*processor, "band.01.dynamicThresholdDb");
        const auto actual = [&] { return double(p.convertFrom0to1(p.getValue())); };
        auto& undo = control<juce::TextButton>(editor, "undo");
        auto& redo = control<juce::TextButton>(editor, "redo");
        const auto capture = [&](const char* name)
        {
            const auto directory = juce::SystemStats::getEnvironmentVariable("WFAW_LEARN_SCREENSHOTS", {});
            if (rate == 48000. && directory.isNotEmpty())
                saveNativeEditor(editor, juce::File(directory).getChildFile("editor-phase-5D-" + juce::String(name) + ".bmp"));
        };
        juce::AudioBuffer<float> audio(2, 512);
        juce::MidiBuffer midi;
        std::uint64_t sample = 0;
        const auto feed = [&](double seconds, double amplitude)
        {
            double elapsed = 0.;
            for (int remaining = static_cast<int>(std::lround(seconds * rate)); remaining > 0;)
            {
                const int frames = std::min(remaining, 113 + static_cast<int>(sample % 399));
                audio.setSize(2, frames, false, false, true);
                for (int n = 0; n < frames; ++n, ++sample)
                {
                    const auto value = float(amplitude * std::sin(2. * std::numbers::pi * 1000. * double(sample) / rate));
                    audio.setSample(0, n, value);
                    audio.setSample(1, n, value);
                }
                unsigned allocations = 0;
                callbackAllocations = &allocations;
                const auto before = Clock::now();
                processor->processBlock(audio, midi);
                elapsed += std::chrono::duration<double, std::milli>(Clock::now() - before).count();
                callbackAllocations = nullptr;
                require(allocations == 0, "threshold capture allocated in the audio callback");
                remaining -= frames;
            }
            return elapsed / seconds;
        };
        const auto baseline = feed(2., .20);
        require(button.isShowing() && button.isEnabled(), "Learn action is unavailable");
        const auto click = [&]
        {
            const auto position = button.getBounds().getCentre().toFloat();
            pointer.send(position, 0);
            pointer.click(position);
        };
        capture("ready");
        click();
        require(button.getButtonText() == "Stop", "native Learn action did not start");
        capture("capturing");
        ParameterEvents events(p);
        const auto active = feed(2., .20);
        require(std::abs(actual() + 40.) < .001, "audio callback committed threshold directly");
        const auto finish = Clock::now();
        awaitRefresh([&] { return button.getButtonText() == "Learn"; }, "learned threshold was not committed");
        const double finishMs = std::chrono::duration<double, std::milli>(Clock::now() - finish).count();
        const auto learned = actual();
        require(learned > -25. && learned < -5. && events.begins == 1 && events.ends == 1
                && processor->getLatencySamples() == 0, "learned threshold, gesture or latency");
        capture("complete");
        require(savedTargets(*processor).bands[0].spec.gainDb == 0., "Learn changed static gain");
        feed(.15, .55);
        require(actual() == learned, "Learn continued adapting");
        undo.onClick();
        require(std::abs(actual() + 40.) < .001, "Learn Undo");
        redo.onClick();
        require(actual() == learned, "Learn Redo");
        juce::MemoryBlock stored;
        processor->getStateInformation(stored);
        std::unique_ptr<juce::AudioProcessor> second(createPluginFilter());
        second->setStateInformation(stored.getData(), static_cast<int>(stored.getSize()));
        require(std::abs(savedTargets(*second).bands[0].dynamics.thresholdDb - learned) < .001,
                "learned threshold did not recall independently");
        click();
        const auto cancel = Clock::now();
        click();
        const double cancelMs = std::chrono::duration<double, std::milli>(Clock::now() - cancel).count();
        feed(2., .35);
        require(actual() == learned, "canceled Learn changed threshold");
        click();
        p.setValueNotifyingHost(p.convertTo0to1(-58.f));
        feed(2., .35);
        awaitRefresh([&] { return button.getButtonText() == "Learn"; }, "automation did not cancel Learn");
        require(std::abs(actual() + 58.) < .001, "stale Learn overwrote automation");
        feed(.75, 0.);
        click();
        feed(2., 0.);
        awaitRefresh([&] { return button.getButtonText() == "Learn"; }, "silent Learn did not complete");
        require(std::abs(actual() + 58.) < .001, "silent Learn changed threshold");
        capture("insufficient");
        click();
        processor->setStateInformation(stored.getData(), static_cast<int>(stored.getSize()));
        feed(2., .35);
        awaitRefresh([&] { return button.getButtonText() == "Learn"; }, "state restore did not cancel Learn");
        require(std::abs(actual() - learned) < .001, "state restore accepted a stale result");
        click();
        processor->setNonRealtime(true);
        feed(2., .35);
        awaitRefresh([&] { return button.getButtonText() == "Learn"; }, "offline transition did not cancel Learn");
        processor->setNonRealtime(false);
        require(std::abs(actual() - learned) < .001, "offline Learn changed threshold");
        click();
        feed(2., .35);
        std::cout << "learn_perf," << rate << ',' << baseline << ',' << active << ','
                  << sizeof(learn::Capture) << ',' << finishMs << ',' << cancelMs << '\n';
        processor->editorBeingDeleted(&editor);
        view.reset();
        view.reset(processor->createEditorAndMakeActive());
        awaitRefresh([&] { return std::abs(actual() - learned) < .001; }, "editor close leaked a pending Learn result");
        processor->editorBeingDeleted(view.get());
        processor->releaseResources();
    }
   #endif
}

void checkPhase5fInspector()
{
   #if JUCE_WINDOWS
    using namespace wfaw;
    std::unique_ptr<juce::AudioProcessor> processor(createPluginFilter());
    auto layout = processor->getBusesLayout();
    require(layout.inputBuses.size() == 2 && layout.inputBuses[1].isDisabled(), "optional auxiliary layout");
    layout.inputBuses.set(1, juce::AudioChannelSet::mono());
    require(processor->setBusesLayout(layout), "mono auxiliary layout rejected");
    state::Targets settings;
    settings.eq.bands[0] = {true, true, {dsp::FilterShape::bell, 1000, 3, 4}, routing::Placement::stereo,
                            {true, -8, -58.936, 4, 100}};
    settings.eq.bands[1] = {true, false, {dsp::FilterShape::lowCut, 340, 0, 4}, routing::Placement::left,
                            {true, 5, -33, 2, 60}, dsp::DetectorSource::external};
    const auto wire = *state7::encode(settings);
    processor->setStateInformation(wire.data(), static_cast<int>(wire.size()));
    processor->prepareToPlay(48000, 256);
    std::unique_ptr<juce::AudioProcessorEditor> view(processor->createEditorAndMakeActive());
    auto& editor = dynamic_cast<ui::EqEditor&>(*view);
    GraphPointer pointer(editor);
    setGraphRange(editor, 30);
    auto& expand = control<juce::Button>(editor, "dynamic-expand");
    auto& button = control<juce::TextButton>(editor, "dynamic-learn");
    auto& source = control<juce::TextButton>(editor, "dynamic-source-external");
    auto& internal = control<juce::TextButton>(editor, "dynamic-source-internal");
    auto& below = control<juce::TextButton>(editor, "dynamic-direction-below");
    auto& above = control<juce::TextButton>(editor, "dynamic-direction-above");
    auto& threshold = control<ui::NumericField>(editor, "dynamic-threshold");
    auto& undo = control<juce::TextButton>(editor, "undo");
    auto& redo = control<juce::TextButton>(editor, "redo");
    const auto dest = juce::SystemStats::getEnvironmentVariable("WFAW_LEARN_SCREENSHOTS", {});
    const auto capture = [&](const char* name, float scale = 1.f, juce::Component* popup = nullptr)
    {
        if (dest.isNotEmpty())
            saveNativeEditor(editor, juce::File(dest).getChildFile("editor-phase-5F-" + juce::String(name) + ".bmp"), popup, scale);
    };
    const auto click = [&](juce::Component& target)
    {
        const auto p = target.getBounds().getCentre().toFloat();
        pointer.send(p, 0);
        pointer.click(p);
    };
    control<juce::TextButton>(editor, "overview-dynamics-01").onClick();
    expand.onClick();
    require(internal.getToggleState() && threshold.displayText() == "-58.9 dBFS", "source default or threshold resting format");
    require(above.getToggleState() && below.getWantsKeyboardFocus() && button.getTooltip().isEmpty()
        && !button.hitTest(0, 0) && button.hitTest(button.getWidth() / 2, button.getHeight() / 2),
        "direction defaults or Learn circular hit area and accessibility");
    click(source);
    require(source.getToggleState() && savedTargets(*processor).bands[0].detectorSource == dsp::DetectorSource::external,
            "native external source selection");
    undo.onClick();
    require(internal.getToggleState(), "source Undo");
    redo.onClick();
    require(source.getToggleState(), "source Redo");
    capture("ready");
    juce::AudioBuffer<float> audio(3, 256);
    juce::MidiBuffer midi;
    audio.clear();
    audio.setSample(0, 0, .321f);
    audio.setSample(2, 0, -.54f);
    processor->processBlockBypassed(audio, midi);
    require(audio.getSample(0, 0) == .321f && audio.getSample(1, 0) == 0.f
            && audio.getSample(2, 0) == -.54f, "host bypass changed main or aux samples");
    std::size_t sample = 0;
    const auto feed = [&](int frames)
    {
        while (frames > 0)
        {
            const auto count = std::min(frames, 256);
            audio.setSize(3, count, false, false, true);
            audio.clear();
            for (int n = 0; n < count; ++n, ++sample)
                audio.setSample(2, n, float(.2 * std::sin(2. * std::numbers::pi * 1000. * sample / 48000.)));
            unsigned allocations = 0;
            callbackAllocations = &allocations;
            processor->processBlock(audio, midi);
            callbackAllocations = nullptr;
            require(allocations == 0 && audio.getMagnitude(0, 0, count) == 0 && audio.getMagnitude(1, 0, count) == 0,
                    "native aux leak or callback allocation");
            require(audio.getSample(2, count - 1) == float(.2 * std::sin(2. * std::numbers::pi * 1000. * (sample - 1) / 48000.)),
                    "native processor overwrote the read-only auxiliary signal");
            frames -= count;
        }
    };
    click(button);
    feed(48000);
    awaitRefresh([&] { return button.getDescription().contains("50%"); }, "Learn did not show detector capture progress");
    require(button.getButtonText() == "Stop" && std::abs(threshold.getValue() + 58.936) < .001,
            "external Learn changed threshold while capturing");
    capture("half-capture");
    feed(48000);
    awaitRefresh([&] { return button.getButtonText() == "Learn"; }, "external Learn did not complete");
    require(std::abs(threshold.getValue() + 13.99) < .2, "external Learn calibration");
    capture("learned");
    click(button);
    feed(24000);
    click(below);
    require(below.getToggleState() && savedTargets(*processor).bands[0].dynamics.direction == dsp::ThresholdDirection::below,
            "native Below selection did not notify the host");
    feed(96000);
    awaitRefresh([&] { return button.getButtonText() == "Learn"; }, "direction switch did not cancel Learn");
    require(std::abs(threshold.getValue() + 13.99) < .2, "direction switch accepted a stale result");
    undo.onClick();
    require(above.getToggleState(), "direction Undo");
    redo.onClick();
    require(below.getToggleState(), "direction Redo");
    click(button);
    feed(96000);
    awaitRefresh([&] { return button.getButtonText() == "Learn"; }, "Below Learn did not finish");
    require(std::abs(threshold.getValue() + 19.99) < .2, "Below Learn sustained calibration");
    auto& direction = parameter(*processor, "band.01.thresholdDirection");
    direction.setValueNotifyingHost(0.f);
    awaitRefresh([&] { return above.getToggleState(); }, "direction automation did not update choice");
    const auto activateFromKeyboard = [&](juce::Button& target, auto ready)
    {
        target.grabKeyboardFocus();
        require(editor.getPeer()->handleKeyPress(juce::KeyPress(juce::KeyPress::returnKey)), "inspector keyboard activation");
        awaitRefresh([&] { dispatchNativeMessages(); return ready(); }, "inspector keyboard action did not fire");
    };
    activateFromKeyboard(below, [&] { return below.getToggleState(); });
    activateFromKeyboard(button, [&] { return button.getButtonText() == "Stop"; });
    activateFromKeyboard(button, [&] { return button.getButtonText() == "Learn"; });
    activateFromKeyboard(above, [&] { return above.getToggleState(); });
    expand.onClick();
    require(!threshold.isVisible(), "context Learn fixture did not collapse");
    const auto node = dragPoint(1000, 3);
    pointer.send(node, 0);
    pointer.click(node);
    require(editor.getPeer()->handleKeyPress(juce::KeyPress(juce::KeyPress::F10Key,
                juce::ModifierKeys(juce::ModifierKeys::shiftModifier), 0)), "sidechain node menu keyboard action");
    awaitRefresh([] { return juce::Component::getCurrentlyModalComponent() != nullptr; }, "sidechain context menu");
    auto& popup = *juce::Component::getCurrentlyModalComponent();
    capture("node-menu", 1.f, &popup);
    for (int i = 0; i < 5; ++i)
        require(popup.keyPressed(juce::KeyPress(juce::KeyPress::downKey)), "context Learn navigation");
    require(popup.keyPressed(juce::KeyPress(juce::KeyPress::returnKey)), "context Learn invocation");
    awaitRefresh([&] { dispatchNativeMessages(); return button.isShowing() && button.getButtonText() == "Stop"; },
                 "context Learn did not reveal the active expanded inspector");
    click(internal);
    feed(96000);
    awaitRefresh([&] { return button.getButtonText() == "Learn"; }, "source switch did not cancel Learn");
    require(std::abs(threshold.getValue() + 19.99) < .2, "canceled external Learn changed the threshold");
    click(source);
    click(below);
    click(button);
    layout.inputBuses.set(1, juce::AudioChannelSet::disabled());
    require(processor->setBusesLayout(layout), "disable auxiliary layout");
    awaitRefresh([&] { return button.getButtonText() == "Learn" && !button.isEnabled(); }, "disabled bus did not invalidate Learn");
    capture("no-aux");
    require(source.getToggleState(), "disabled bus changed the selected source");
    control<juce::TextButton>(editor, "overview-dynamics-02").onClick();
    require(!threshold.isVisible(), "new inspector inherited another band's expansion");
    control<juce::TextButton>(editor, "overview-dynamics-01").onClick();
    require(threshold.isVisible(), "returning band forgot its expansion");
    editor.grabKeyboardFocus();
    pointer.send(node, 0);
    pointer.grabDown(node);
    require(threshold.isVisible() && !editor.visibleInspectorBounds().expanded(24).contains(node.roundToInt()),
            "captured drag did not preserve the expanded inspector with clearance");
    pointer.grabUp(node);
    require(threshold.isVisible(), "expanded inspector was not restored after drag");
    editor.setSize(800, 490);
    capture("minimum-150pct", 1.5f);
    const auto minimumNode = *ui::graph::nodePosition({60., 80., 682., 240.}, savedTargets(*processor).bands[0].spec);
    const juce::Point<float> minimumGrab{static_cast<float>(std::round(minimumNode.x)), static_cast<float>(std::round(minimumNode.y))};
    pointer.send(minimumGrab, 0);
    pointer.grabDown(minimumGrab);
    const auto stable = editor.visibleInspectorBounds();
    require(!stable.isEmpty(), "expanded inspector did not fit at the supported minimum");
    pointer.send(minimumGrab + juce::Point<float>{2.f, 0.f}, juce::ModifierKeys::leftButtonModifier);
    require(editor.visibleInspectorBounds() == stable, "minor drag made a safe panel jump");
    capture("minimum-expanded-drag-150pct", 1.5f);
    // Simulate a host temporarily assigning a smaller bounds than the advertised minimum.
    editor.setSize(440, 360);
    require(editor.visibleInspectorBounds().isEmpty() && !threshold.isVisible()
            && GetCapture() == static_cast<HWND>(editor.getPeer()->getNativeHandle()), "fallback disturbed the native grab");
    editor.setSize(800, 490);
    pointer.grabUp(minimumGrab + juce::Point<float>{2.f, 0.f});
    require(threshold.isVisible(), "expanded inspector was not restored after an undersized host layout");
    undo.onClick();
    editor.setSize(1240, 700);
    capture("expanded-200pct", 2.f);
    editor.setSize(1040, 610);
    const auto beforeReset = savedTargets(*processor).bands[0];
    const auto doubleClick = [&](juce::Point<float> p)
    {
        pointer.send(p, 0);
        pointer.click(p);
        pointer.click(p);
    };
    doubleClick(node);
    const auto hasDefaults = [](const dsp::BandTarget& band)
    {
        const dsp::DynamicSettings defaults;
        const auto& d = band.dynamics;
        return band.enabled && band.spec.shape == dsp::FilterShape::bell
            && std::abs(band.spec.gainDb) < .001 && std::abs(band.spec.q - 1.) < .001
            && band.placement == routing::Placement::stereo && !d.enabled
            && std::abs(d.rangeDb - defaults.rangeDb) < .001
            && std::abs(d.thresholdDb - defaults.thresholdDb) < .001
            && std::abs(d.attackMs - defaults.attackMs) < .001
            && std::abs(d.releaseMs - defaults.releaseMs) < .001
            && band.detectorSource == dsp::DetectorSource::internal && d.direction == dsp::ThresholdDirection::above;
    };
    const auto reset = savedTargets(*processor).bands[0];
    auto gainOnly = beforeReset;
    gainOnly.spec.gainDb = 0.;
    require(dsp::sameTarget(reset, gainOnly), "graph double-click changed settings besides gain");
    undo.onClick();
    require(dsp::sameTarget(savedTargets(*processor).bands[0], beforeReset), "gain-only reset Undo");
    redo.onClick();
    require(dsp::sameTarget(savedTargets(*processor).bands[0], gainOnly), "gain-only reset Redo");
    const auto dormant = savedTargets(*processor).bands[1];
    const auto dormantNode = dragPoint(dormant.spec.frequencyHz, ui::graph::nodeGain(dormant.spec));
    doubleClick(dormantNode);
    require(dsp::sameTarget(savedTargets(*processor).bands[1], dormant), "double-click changed a cut band");
    require(editor.keyPressed(juce::KeyPress(juce::KeyPress::backspaceKey)), "canonical Backspace unhandled");
    require(hasDefaults(savedTargets(*processor).bands[1]), "Backspace did not reset the complete band");
    undo.onClick();
    require(dsp::sameTarget(savedTargets(*processor).bands[1], dormant), "dormant node Undo");
    processor->editorBeingDeleted(&editor);
    processor->releaseResources();
   #endif
}

void checkPhase5fExternalTools()
{
   #if JUCE_WINDOWS
    using namespace wfaw;
    std::unique_ptr<juce::AudioProcessor> processor(createPluginFilter());
    auto layout = processor->getBusesLayout();
    layout.inputBuses.set(1, juce::AudioChannelSet::stereo());
    require(processor->setBusesLayout(layout), "stereo auxiliary layout");
    state::Targets settings;
    for (auto& band : settings.eq.bands) band.present = false;
    settings.eq.bands[0] = {true, true, {dsp::FilterShape::bell, 1000., 0., 8.}, routing::Placement::stereo,
        {true, -8., -24., 10., 50., dsp::ThresholdDirection::below}, dsp::DetectorSource::external};
    const auto wire = *state8::encode(settings);
    processor->setStateInformation(wire.data(), static_cast<int>(wire.size()));
    constexpr int frames = 480;
    processor->setRateAndBufferSizeDetails(48000, frames);
    processor->prepareToPlay(48000, frames);
    std::unique_ptr<juce::AudioProcessorEditor> view(processor->createEditorAndMakeActive());
    auto& editor = dynamic_cast<ui::EqEditor&>(*view);
    GraphPointer mouse(editor);
    setGraphRange(editor, 30);
    auto& audition = control<juce::ToggleButton>(editor, "audition-mode");
    auto& pre = control<juce::ToggleButton>(editor, "analyzer-pre");
    auto& post = control<juce::ToggleButton>(editor, "analyzer-post");
    auto& sc = control<juce::ToggleButton>(editor, "analyzer-sc");
    const auto press = [&](juce::Component& target)
    {
        const auto p = target.getBounds().getCentre().toFloat();
        mouse.send(p, 0);
        mouse.click(p);
    };
    const auto capture = [&](const char* name)
    {
        if (const auto path = juce::SystemStats::getEnvironmentVariable("WFAW_LEARN_SCREENSHOTS", {}); path.isNotEmpty())
            saveNativeEditor(editor, juce::File(path).getChildFile("editor-phase-5F-" + juce::String(name) + ".bmp"));
    };
    juce::AudioBuffer<float> audio(4, frames);
    juce::MidiBuffer midi;
    std::size_t sample = 0;
    const auto block = [&](double hz = 1000., bool main = false)
    {
        audio.clear();
        for (int n = 0; n < frames; ++n, ++sample)
        {
            const auto time = sample / 48000.;
            const auto aux = float(.25 * std::sin(2. * std::numbers::pi * hz * time));
            const auto signal = main ? float(.04 * std::sin(2. * std::numbers::pi * 450. * time)
                                               + .05 * std::sin(2. * std::numbers::pi * 3000. * time)) : 0.f;
            audio.setSample(0, n, signal);
            audio.setSample(1, n, -signal);
            audio.setSample(2, n, aux);
            audio.setSample(3, n, -aux);
        }
        unsigned allocations = 0;
        callbackAllocations = &allocations;
        processor->processBlock(audio, midi);
        callbackAllocations = nullptr;
        require(allocations == 0 && audio.getSample(2, frames - 1) == -audio.getSample(3, frames - 1),
                "external tooling allocated or overwrote the read-only bus");
        return audio.getMagnitude(0, 0, frames);
    };
    require(!sc.getToggleState() && post.getToggleState(), "SC default preference");
    press(post);
    require(!post.getToggleState() && !pre.getToggleState(), "ordinary analyzers did not turn off");
    press(sc);
    awaitRefresh([&] { require(block(1250.) == 0.f, "SC-only mode leaked aux"); return editor.hasLiveSidechainSpectrum(); },
                 "independent SC worker did not publish");
    require(!editor.hasLiveSpectrum() && !editor.hasArmedSpectrumPeak(), "SC became a Grab or main source");
    capture("sc-only");
    press(pre);
    press(post);
    awaitRefresh([&] { block(1250., true); return editor.hasLiveSpectrum() && editor.hasLiveSidechainSpectrum(); },
                 "Pre/Post and SC could not coexist");
    for (int b = 0; b < 32; ++b) block(1250., true);
    awaitRefresh([&] { block(1250., true); return editor.hasLiveSidechainSpectrum(); }, "SC trace did not refresh");
    capture("sc-pre-post");
    press(pre);
    press(post);
    press(sc);
    require(!editor.hasLiveSidechainSpectrum() && !editor.hasLiveSpectrum(), "analyzer switch left a trace");

    const auto center = dragPoint(1000., 0.);
    bool right = true;
    auto hold = [&]
    {
        if (!audition.getToggleState()) press(audition);
        const auto p = center + juce::Point<float>{right ? 6.f : -6.f, 0.f};
        right = !right;
        mouse.send(p, 0);
        mouse.grabDown(p);
        for (int b = 0; b < 10; ++b) block();
        require(block() > .245f && editor.hasAudibleAudition(), "external hold did not monitor the sentinel");
        return p;
    };
    // Let the preceding main signal's narrow IIR tail settle. Only the
    // auxiliary sentinel is present in the subsequent monitored blocks.
    for (int b = 0; b < 32; ++b) block();
    require(block() < 1e-8f && !editor.hasAudibleAudition(), "external audible while idle");
    auto p = hold();
    capture("external-audition");
    for (int b = 0; b < 10; ++b) block(8000.);
    require(block(8000.) < .005f, "external audition failed frequency selectivity");
    for (int b = 0; b < 10; ++b) block();
    mouse.grabUp(p);
    require(block() > 0.f && block() == 0.f && audition.getToggleState(), "external release was abrupt or left stale audio");
    p = hold();
    require(ReleaseCapture() != 0, "external audition did not take native capture");
    block();
    require(block() == 0.f && !editor.hasAudibleAudition(), "capture loss left external audition active");

    p = hold();
    processor->getBypassParameter()->setValueNotifyingHost(1.f);
    require(block() == 0.f, "external audition audible under bypass");
    processor->getBypassParameter()->setValueNotifyingHost(0.f);
    require(block() == 0.f && audition.getToggleState(), "bypass revived the old hold or disarmed the preference");
    mouse.grabUp(p);
    p = hold();
    processor->setNonRealtime(true);
    require(block() == 0.f, "external audition audible during offline render");
    processor->setNonRealtime(false);
    require(block() == 0.f, "offline exit revived the old hold");
    mouse.grabUp(p);
    awaitRefresh([&] { return !audition.getToggleState(); }, "offline disarm");

    press(sc);
    awaitRefresh([&] { block(); return editor.hasLiveSidechainSpectrum(); }, "SC did not restart");
    p = hold();
    layout.inputBuses.set(1, juce::AudioChannelSet::disabled());
    require(processor->setBusesLayout(layout) && !editor.hasLiveSidechainSpectrum(), "auxiliary removal kept stale SC spectrum");
    require(block() == 0.f, "removed auxiliary remained audible");
    layout.inputBuses.set(1, juce::AudioChannelSet::stereo());
    require(processor->setBusesLayout(layout) && block() == 0.f, "auxiliary reconnection revived old monitor");
    mouse.grabUp(p);
    awaitRefresh([&] { return !audition.getToggleState(); }, "auxiliary disarm");

    p = hold();
    const auto automate = [&](const char* suffix, float physical)
    {
        auto& control = parameter(*processor, juce::String("band.01.") + suffix);
        control.setValueNotifyingHost(control.convertTo0to1(physical));
    };
    automate("placement", 1.f);
    require(block() == 0.f, "placement change kept old external monitor");
    automate("placement", 0.f);
    require(block() == 0.f, "placement restoration revived the old hold");
    mouse.grabUp(p);
    awaitRefresh([&] { return !audition.getToggleState(); }, "placement disarm");
    p = hold();
    automate("detectorSource", 0.f);
    require(block() == 0.f, "source change kept old external monitor");
    automate("detectorSource", 1.f);
    mouse.grabUp(p);
    awaitRefresh([&] { return !audition.getToggleState(); }, "detector source disarm");

    p = hold();
    automate("present", 0.f);
    automate("present", 1.f);
    require(block() == 0.f, "reused slot revived external monitoring");
    mouse.grabUp(p);
    awaitRefresh([&] { return !audition.getToggleState(); }, "removed band disarm");
    p = hold();
    processor->setStateInformation(wire.data(), static_cast<int>(wire.size()));
    require(block() == 0.f, "restored state carried an external request");
    mouse.grabUp(p);
    awaitRefresh([&] { return !audition.getToggleState(); }, "state restore disarm");
    p = hold();
    processor->releaseResources();
    processor->prepareToPlay(48000, frames);
    require(block() == 0.f, "replaced processing carried an external request");
    mouse.grabUp(p);
    awaitRefresh([&] { return !audition.getToggleState(); }, "processing replacement disarm");
    hold();
    view.reset();
    require(block() == 0.f, "closed editor kept external monitoring");
    processor->releaseResources();
   #endif
}

template<typename Sample>
void checkPhase5eOffline()
{
    using namespace wfaw;
    constexpr int samples = 24000;
    const auto render = [](bool connected, bool silent, bool bypassed, int blockSize,
        dsp::ThresholdDirection direction = dsp::ThresholdDirection::above, bool offline = true, bool showSC = false)
    {
        std::unique_ptr<juce::AudioProcessor> processor(createPluginFilter());
        auto layout = processor->getBusesLayout();
        layout.inputBuses.set(1, connected ? juce::AudioChannelSet::stereo() : juce::AudioChannelSet::disabled());
        require(processor->setBusesLayout(layout), "offline sidechain layout");
        state::Targets settings;
        settings.eq.bypass = bypassed;
        settings.eq.bands[0] = {true, true, {dsp::FilterShape::bell, 1000, 3, 3},
            routing::Placement::stereo, {true, -8, -50, 1, 50, direction}, dsp::DetectorSource::external};
        const auto wire = *state8::encode(settings);
        processor->setStateInformation(wire.data(), static_cast<int>(wire.size()));
        processor->setProcessingPrecision(std::is_same_v<Sample, double>
            ? juce::AudioProcessor::doublePrecision : juce::AudioProcessor::singlePrecision);
        processor->setNonRealtime(offline);
        processor->prepareToPlay(48000., blockSize);
        auto& tap = dynamic_cast<analysis::SpectrumSource&>(*processor).sidechainSpectrumTap();
        tap.setCapture(showSC);
        juce::AudioBuffer<Sample> audio(connected ? 4 : 2, blockSize);
        juce::MidiBuffer midi;
        std::vector<Sample> result;
        result.reserve(samples);
        const auto sine = [](int n) { return std::sin(2. * std::numbers::pi * 1000. * n / 48000.); };
        for (int offset = 0; offset < samples;)
        {
            const auto count = std::min(blockSize, samples - offset);
            audio.setSize(connected ? 4 : 2, count, false, false, true);
            for (int i = 0; i < count; ++i)
            {
                const auto tone = sine(offset + i);
                audio.setSample(0, i, Sample(.1 * tone));
                audio.setSample(1, i, Sample(.1 * tone));
                if (connected)
                {
                    audio.setSample(2, i, silent ? Sample(0) : Sample(.25 * tone));
                    audio.setSample(3, i, silent ? Sample(0) : Sample(.25 * tone));
                }
            }
            processor->processBlock(audio, midi);
            for (int i = 0; i < count; ++i)
            {
                if (bypassed)
                    require(audio.getSample(0, i) == Sample(.1 * sine(offset + i)), "internal bypass altered the dry main");
                if (connected)
                    require(audio.getSample(2, i) == (silent ? Sample(0) : Sample(.25 * sine(offset + i))),
                            "offline callback modified the auxiliary view");
                result.push_back(audio.getSample(0, i));
            }
            offset += count;
        }
        std::array<analysis::TapFrame, 1> captured{};
        require(tap.pop(captured) == (showSC && !offline && connected ? 1u : 0u), "SC offline or enable capture policy");
        processor->releaseResources();
        return result;
    };
    const auto live = render(true, false, false, 257);
    require(live == render(true, false, false, 503), "external offline render depended on callback partition");
    const auto unkeyed = render(false, true, false, 397);
    require(unkeyed == render(true, true, false, 317), "silent and disabled aux produced different settled EQ");
    double keyedPower = 0., unkeyedPower = 0.;
    for (int i = samples / 2; i < samples; ++i)
    {
        keyedPower += double(live[i]) * live[i];
        unkeyedPower += double(unkeyed[i]) * unkeyed[i];
    }
    require(10. * std::log10(unkeyedPower / keyedPower) > 7.5, "sidechain did not attenuate the audible main signal");
    render(true, false, true, 359);
    constexpr auto below = dsp::ThresholdDirection::below;
    const auto quiet = render(true, true, false, 257, below, false, true);
    require(quiet == render(true, true, false, 503, below, false, false)
        && quiet == render(true, true, false, 397, below, true, true),
        "SC analyzer or render mode changed Below audio");
    require(quiet != render(false, true, false, 397, below), "Below conflated silence and unavailable audio");
}

void benchmarkSidechainDynamics(bool extended)
{
    using namespace wfaw;
    using Clock = std::chrono::steady_clock;
    const auto tag = extended ? "phase5f_perf" : "phase5e_perf";
    std::cout << tag << ",rate_hz,main_channels,aux_channels,dynamic_bands,source,direction,callback_ms_per_second,"
        "p99_callback_ms,engine_bytes,capture_bytes\n";
    for (double rate : {44100., 48000., 96000.})
        for (int main : {1, 2})
            for (int aux : {1, 2})
            {
                if (extended && (main != 2 || aux != 2)) continue;
                for (int count : {0, 1, 4, 8, 24})
                    for (int mode = 0; mode < (count == 0 ? 1 : extended ? 5 : 3); ++mode)
                    {
                        const int source = mode % 3;
                        std::unique_ptr<juce::AudioProcessor> processor(createPluginFilter());
                        const auto channelSet = [](int channels) { return juce::AudioChannelSet::canonicalChannelSet(channels); };
                        auto layout = processor->getBusesLayout();
                        layout.inputBuses.set(0, channelSet(main));
                        layout.inputBuses.set(1, channelSet(aux));
                        layout.outputBuses.set(0, channelSet(main));
                        require(processor->setBusesLayout(layout), "sidechain benchmark layout");
                        state::Targets settings;
                        for (unsigned i = 0; i < dsp::bandCount; ++i)
                        {
                            const bool below = extended && (mode >= 3 || (mode == 2 && i % 2 == 0));
                            settings.eq.bands[i] = {true, true, {dsp::FilterShape(i % 3), 55. * std::pow(1.25, i), 1., 2.},
                                routing::Placement(i % 5), {i < static_cast<unsigned>(count), i % 2 ? -8. : 8., -45., 10., 100.,
                                    below ? dsp::ThresholdDirection::below : dsp::ThresholdDirection::above},
                                source == 1 || (source == 2 && (i / 2) % 2 == 0)
                                    ? dsp::DetectorSource::external : dsp::DetectorSource::internal};
                        }
                        const auto wire = *state8::encode(settings);
                        processor->setStateInformation(wire.data(), static_cast<int>(wire.size()));
                        processor->setProcessingPrecision(juce::AudioProcessor::doublePrecision);
                        constexpr int frames = 512, blocks = 36;
                        const int warmup = extended ? static_cast<int>(std::ceil(.16 * rate / frames)) : 4;
                        processor->prepareToPlay(rate, frames);
                        juce::AudioBuffer<double> buffer(main + aux, frames);
                        juce::MidiBuffer midi;
                        double elapsed = 0.;
                        std::array<double, blocks> duration{};
                        for (int block = 0; block < blocks + warmup; ++block)
                        {
                            for (int c = 0; c < main + aux; ++c)
                                for (int n = 0; n < frames; ++n)
                                    buffer.setSample(c, n, .24 * std::sin(2. * std::numbers::pi
                                        * (197. + 677. * c) * (block * frames + n) / rate));
                            const auto start = Clock::now();
                            unsigned allocations = 0;
                            callbackAllocations = &allocations;
                            processor->processBlock(buffer, midi);
                            callbackAllocations = nullptr;
                            const auto time = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
                            require(allocations == 0, "sidechain benchmark callback allocated");
                            if (block >= warmup)
                            {
                                elapsed += time;
                                duration[static_cast<std::size_t>(block - warmup)] = time;
                            }
                        }
                        std::sort(duration.begin(), duration.end());
                        std::cout << tag << ',' << rate << ',' << main << ',' << aux << ',' << count << ','
                                  << (count == 0 ? "static" : source == 0 ? "internal" : source == 1 ? "external" : "mixed")
                                  << ',' << (mode >= 3 ? "below" : extended && mode == 2 ? "mixed" : "above")
                                  << ',' << elapsed * rate / (blocks * frames) << ',' << duration.back() << ',' << sizeof(dsp::EqEngine)
                                  << ',' << sizeof(learn::Capture) << '\n';
                        processor->releaseResources();
                    }
            }
}

void benchmarkPhase5fTools()
{
   #if JUCE_WINDOWS
    using namespace wfaw;
    using Clock = std::chrono::steady_clock;
    using Milliseconds = std::chrono::duration<double, std::milli>;
    std::cout << "phase5f_tools,rate_hz,configuration,callback_ms_per_second,p99_callback_ms,paint_ms,"
        "drag_dispatch_ms,allocations,sc_ring_storage_bytes,sc_worker_bytes,sc_display_bytes\n";
    for (double rate : {44100., 48000., 96000.})
    {
        std::unique_ptr<juce::AudioProcessor> processor(createPluginFilter());
        auto layout = processor->getBusesLayout();
        layout.inputBuses.set(1, juce::AudioChannelSet::stereo());
        require(processor->setBusesLayout(layout), "benchmark accepts a stereo auxiliary");
        state::Targets settings;
        for (auto& band : settings.eq.bands) band.present = false;
        for (unsigned i = 0; i < 4; ++i)
            settings.eq.bands[i] = {true, true, {dsp::FilterShape::bell, 1000. * std::pow(2., i), 0., 4.},
                routing::Placement::stereo, {true, -6., -48., 5., 30.,
                    i % 2 == 0 ? dsp::ThresholdDirection::below : dsp::ThresholdDirection::above},
                dsp::DetectorSource::external};
        const auto wire = *state8::encode(settings);
        processor->setStateInformation(wire.data(), static_cast<int>(wire.size()));
        constexpr int frames = 512, blocks = 100;
        processor->setRateAndBufferSizeDetails(rate, frames);
        processor->prepareToPlay(rate, frames);
        std::unique_ptr<juce::AudioProcessorEditor> view(processor->createEditorAndMakeActive());
        auto& editor = dynamic_cast<ui::EqEditor&>(*view);
        GraphPointer mouse(editor);
        setGraphRange(editor, 30);
        auto& pre = control<juce::ToggleButton>(editor, "analyzer-pre");
        auto& post = control<juce::ToggleButton>(editor, "analyzer-post");
        auto& sc = control<juce::ToggleButton>(editor, "analyzer-sc");
        auto& audition = control<juce::ToggleButton>(editor, "audition-mode");
        const auto toggle = [](auto& button, bool value)
        {
            button.setToggleState(value, juce::dontSendNotification);
            button.onClick();
        };
        auto center = dragPoint(1000., 0.);
        juce::AudioBuffer<float> audio(4, frames);
        juce::MidiBuffer midi;
        juce::Image image(juce::Image::ARGB, editor.getWidth(), editor.getHeight(), true);
        juce::Graphics graphics(image);
        std::size_t sample = 0;
        unsigned allocations = 0;
        const auto block = [&]
        {
            for (int n = 0; n < frames; ++n, ++sample)
                for (int c = 0; c < 4; ++c)
                    audio.setSample(c, n, float(.13 * std::sin(2. * std::numbers::pi
                        * (1000. + c * 562.) * sample / rate)));
            callbackAllocations = &allocations;
            const auto begin = Clock::now();
            processor->processBlock(audio, midi);
            const auto end = Clock::now();
            callbackAllocations = nullptr;
            return Milliseconds(end - begin).count();
        };
        const std::array configurations{std::tuple{"none", false, false, false}, std::tuple{"pre-post", true, false, false},
            std::tuple{"sc", false, true, false}, std::tuple{"all", true, true, false},
            std::tuple{"external-audition", false, false, true}, std::tuple{"all-with-audition", true, true, true}};
        for (auto [name, main, aux, monitor] : configurations)
        {
            toggle(pre, main);
            toggle(post, main);
            toggle(sc, aux);
            toggle(audition, monitor);
            const auto point = center + juce::Point<float>{aux ? -6.f : 6.f, 0.f};
            if (monitor)
            {
                mouse.send(point, 0);
                mouse.grabDown(point);
            }
            awaitRefresh([&]
            {
                block();
                return (!main || editor.hasLiveSpectrum()) && (!aux || editor.hasLiveSidechainSpectrum())
                    && (!monitor || editor.hasAudibleAudition());
            }, "phase 5F benchmark configuration did not activate");
            std::array<double, blocks> duration{};
            double elapsed = 0., paint = 0.;
            int paints = 0;
            for (int b = 0; b < blocks; ++b)
            {
                duration[b] = block();
                elapsed += duration[b];
                if (b % 4 == 0)
                {
                    editor.pollDynamics();
                    const auto begin = Clock::now();
                    editor.paintEntireComponent(graphics, true);
                    paint += Milliseconds(Clock::now() - begin).count();
                    ++paints;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            std::sort(duration.begin(), duration.end());
            if (monitor) mouse.grabUp(point);
            std::cout << "phase5f_tools," << rate << ',' << name << ',' << elapsed * rate / (blocks * frames)
                << ',' << duration[98] << ',' << paint / paints << ",0," << allocations << ','
                << 32768 * sizeof(analysis::TapFrame) + sizeof(analysis::TapRing<>) << ','
                << sizeof(analysis::SpectrumWorker) << ',' << sizeof(analysis::SpectrumWorker::Display) << '\n';
        }
        toggle(audition, false);
        control<juce::TextButton>(editor, "overview-dynamics-01").onClick();
        control<juce::Button>(editor, "dynamic-expand").onClick();
        mouse.send(center, 0);
        mouse.grabDown(center);
        double drag = 0.;
        std::size_t timesMoved = 0;
        auto previous = editor.visibleInspectorBounds();
        const auto side = previous.getCentreY() < center.y ? -1.f : 1.f;
        for (int i = 0; i < 40; ++i)
        {
            const auto point = center + juce::Point<float>{static_cast<float>(i * 4 - 80),
                side * 6.f * std::min(i, 40 - i)};
            const auto begin = Clock::now();
            mouse.send(point, juce::ModifierKeys::leftButtonModifier);
            drag += Milliseconds(Clock::now() - begin).count();
            const auto current = editor.visibleInspectorBounds();
            require(current.isEmpty() || !current.expanded(24).contains(point.roundToInt()), "benchmark drag obstructed the pointer");
            if (current != previous) ++timesMoved;
            previous = current;
        }
        mouse.grabUp(center);
        require(allocations == 0 && timesMoved > 0 && timesMoved < 20, "callback allocation or representative drag placement");
        std::cout << "phase5f_tools," << rate << ",expanded-drag,0,0,0," << drag / 40. << ',' << allocations << ",0,0,0\n";
        std::cout << "Phase 5F inspector repositioned " << timesMoved << " times in 40 native drag events at " << rate << " Hz\n";
        view.reset();
        processor->releaseResources();
    }
   #endif
}

void benchmarkDynamicDisplay()
{
   #if JUCE_WINDOWS
    using namespace wfaw;
    using Clock = std::chrono::steady_clock;
    std::cout << "ui_rate_hz,dynamic_bands,callback_ms_per_audio_second,snapshot_and_path_ms,editor_paint_ms,compact_paint_ms,expanded_paint_ms\n";
    for (const double rate : {44100., 48000., 96000.})
        for (const unsigned count : {0u, 1u, 24u})
        {
            const int frames = static_cast<int>(rate / 30);
            std::unique_ptr<juce::AudioProcessor> processor(createPluginFilter());
            state::Targets settings;
            for (unsigned i = 0; i < dsp::bandCount; ++i)
                settings.eq.bands[i] = {true, true, {dsp::FilterShape(i % 3), 45. * std::pow(1.30, i), 3, 2},
                                        routing::Placement(i % 5), {count == 24 || (count == 1 && i == 10), -12, -36, 1, 8}};
            const auto wire = *state6::encode(settings);
            processor->setStateInformation(wire.data(), static_cast<int>(wire.size()));
            processor->setRateAndBufferSizeDetails(rate, frames);
            processor->prepareToPlay(rate, frames);
            std::unique_ptr<juce::AudioProcessorEditor> view(processor->createEditorAndMakeActive());
            auto& editor = dynamic_cast<ui::EqEditor&>(*view);
            GraphPointer pointer(editor);
            juce::AudioBuffer<float> audio(2, frames);
            juce::MidiBuffer midi;
            juce::Image image(juce::Image::ARGB, editor.getWidth(), editor.getHeight(), true);
            juce::Graphics g(image);
            double audioMs = 0, pathsMs = 0, paintMs = 0;
            bool modulationObserved = false;
            constexpr int warmBlocks = 4, measuredBlocks = 14;
            const auto fillBlock = [&](int block)
            {
                for (int i = 0; i < frames; ++i)
                {
                    const auto seconds = (block * frames + i) / rate;
                    const auto amplitude = block % 2 ? .23 : .04;
                    audio.setSample(0, i, float(amplitude * std::sin(2 * std::numbers::pi * 611 * seconds)));
                    audio.setSample(1, i, float(amplitude * std::cos(2 * std::numbers::pi * 3173 * seconds)));
                }
            };
            for (int block = 0; block < warmBlocks + measuredBlocks; ++block)
            {
                fillBlock(block);
                const auto start = Clock::now();
                processor->processBlock(audio, midi);
                const auto afterAudio = Clock::now();
                editor.pollDynamics();
                const auto afterPaths = Clock::now();
                if (const auto* frame = editor.liveResponse())
                    modulationObserved |= std::abs(frame->slots[10].modulation) > .1;
                editor.paintEntireComponent(g, true);
                const auto afterPaint = Clock::now();
                if (block >= warmBlocks)
                {
                    using Milliseconds = std::chrono::duration<double, std::milli>;
                    audioMs += Milliseconds(afterAudio - start).count();
                    pathsMs += Milliseconds(afterPaths - afterAudio).count();
                    paintMs += Milliseconds(afterPaint - afterPaths).count();
                }
            }
            require(editor.displaysLiveDynamics() == (count != 0), "UI benchmark did not exercise the intended response path");
            require(modulationObserved == (count != 0), "UI benchmark missed detector modulation");
            double compactPaintMs = 0, expandedPaintMs = 0;
            if (count != 0)
            {
                control<juce::TextButton>(editor, count == 1 ? "overview-dynamics-11" : "overview-dynamics-01").onClick();
                auto& expand = control<juce::Button>(editor, "dynamic-expand");
                expand.onClick();
                require(control<ui::NumericField>(editor, "dynamic-attack").isShowing(), "expanded inspector paint benchmark");
                expand.onClick();
                const auto paint = [&]
                {
                    const auto begin = Clock::now();
                    editor.paintEntireComponent(g, true);
                    return std::chrono::duration<double, std::milli>(Clock::now() - begin).count();
                };
                for (int i = 0; i < warmBlocks + measuredBlocks; ++i)
                {
                    fillBlock(i + warmBlocks + measuredBlocks);
                    processor->processBlock(audio, midi);
                    editor.pollDynamics();
                    // Measure both layouts against the same response and alternate their order.
                    const bool expandedFirst = i % 2 != 0;
                    if (expandedFirst) expand.onClick();
                    const auto first = paint();
                    expand.onClick();
                    const auto second = paint();
                    if (i >= warmBlocks)
                    {
                        compactPaintMs += expandedFirst ? second : first;
                        expandedPaintMs += expandedFirst ? first : second;
                    }
                    if (!expandedFirst) expand.onClick();
                }
            }
            std::cout << rate << ',' << count << ',' << audioMs * rate / (measuredBlocks * frames)
                      << ',' << pathsMs / measuredBlocks << ',' << paintMs / measuredBlocks
                      << ',' << compactPaintMs / measuredBlocks << ',' << expandedPaintMs / measuredBlocks << '\n';
            processor->editorBeingDeleted(&editor);
            processor->releaseResources();
        }
   #endif
}

void checkPhase4DNodeRendering()
{
    using namespace wfaw;
    using routing::Placement;
    const juce::Colour accent(ui::graph::bandColors[0]);
    for (float dpi : {1.f, 1.5f, 2.f})
        for (const auto mode : {Placement::stereo, Placement::left, Placement::right, Placement::mid, Placement::side})
        {
            juce::Image image(juce::Image::RGB, 64, 64, true);
            {
                juce::Graphics g(image);
                g.addTransform(juce::AffineTransform::scale(dpi));
                ui::paintBandNode(g, {4, 4, 21, 21}, accent, mode, true);
            }
            const auto pixel = [&](float x, float y)
            {
                return image.getPixelAt(static_cast<int>(x*dpi), static_cast<int>(y*dpi));
            };
            require(pixel(10,9) == (mode == Placement::right ? juce::Colours::black : accent)
                 && pixel(19,9) == (mode == Placement::left ? juce::Colours::black : accent), "node fill and channel split");
            if (mode == Placement::stereo)
                require(pixel(14,14) == accent, "Stereo node center must be unlettered");
        }
}

void checkPhase4BCNativeAuto()
{
    using namespace wfaw;
    using routing::Placement;
    using Clock = std::chrono::steady_clock;
    using namespace std::chrono_literals;
    constexpr double rate = 48000;
    constexpr int frames = 512;
    std::array<std::unique_ptr<juce::AudioProcessor>,2> processors{
        std::unique_ptr<juce::AudioProcessor>(createPluginFilter()), std::unique_ptr<juce::AudioProcessor>(createPluginFilter())};
    state::Targets setup;
    setup.autoGain = true;
    setup.eq.bands[0] = {true,true,{dsp::FilterShape::bell,1500,6,1},Placement::side};
    for (std::size_t i = 1; i < setup.eq.bands.size(); ++i)
        setup.eq.bands[i] = {true,true,{dsp::FilterShape::bell,3400. + 340. * i,i % 2 ? .8 : -.8,1.},Placement(i % 5)};
    const auto bytes = *state::encode(setup);
    for (auto& processor : processors)
    {
        processor->setStateInformation(bytes.data(),static_cast<int>(bytes.size()));
        processor->prepareToPlay(rate,frames);
    }
    const auto matrix = dsp::EqEngine::targetMatrix(savedTargets(*processors[0]),1500,rate);
    require(matrix.has_value(),"multi-instance routed response matrix");
    const auto expected = [&](double correlation)
    {
        return -10 * std::log10(*routing::outputPower(*matrix, {.5,.5,{.5 * correlation,0}}));
    };
    std::array buffers{juce::AudioBuffer<float>(2,frames),juce::AudioBuffer<float>(2,frames)};
    juce::MidiBuffer midi;
    unsigned blocks = 0;
    std::array<double,2> elapsed{};
    const auto block = [&](bool reverse)
    {
        for (std::size_t j = 0; j < processors.size(); ++j)
        {
            for (int i = 0; i < frames; ++i)
            {
                const auto x = float(.09 * std::sin(2 * std::numbers::pi * 1500 * (blocks * frames + i) / rate));
                buffers[j].setSample(0,i,x);
                buffers[j].setSample(1,i,(bool(j) == reverse) ? x : -x);
            }
            const auto start = Clock::now();
            unsigned allocations = 0;
            callbackAllocations = &allocations;
            processors[j]->processBlock(buffers[j],midi);
            callbackAllocations = nullptr;
            elapsed[j] += std::chrono::duration<double>(Clock::now() - start).count();
            require(allocations == 0,"multi-instance routed capture allocated on callback");
        }
        ++blocks;
        std::this_thread::sleep_for(3ms);
    };
    std::array<state::HeldCorrection,2> held{};
    const auto deadline = Clock::now() + 4s;
    while (Clock::now() < deadline)
    {
        block(false);
        held = {savedState(*processors[0]).held,savedState(*processors[1]).held};
        if (held[0].valid && held[1].valid) break;
    }
    require(held[0].valid && held[1].valid && held[0].channels == 2 && held[1].channels == 2,
            "two native routed Auto instances did not learn with the editors closed");
    require(std::abs(held[0].db - expected(1)) < .06 && std::abs(held[1].db - expected(-1)) < .06,
            "native routed Auto estimates do not reflect the input covariance");
    for (int i = 0; i < 90; ++i) block(true);
    for (std::size_t j = 0; j < processors.size(); ++j)
    {
        require(savedState(*processors[j]).held.db == held[j].db,"a source-only change published a new routed correction");
        processors[j]->releaseResources();
    }
    std::cout << "Two native 24-band routed Auto instances at 48 kHz: "
              << elapsed[0] * 1000 * rate / (blocks * frames) << " / "
              << elapsed[1] * 1000 * rate / (blocks * frames) << " ms callback per audio second; held "
              << held[0].db << " / " << held[1].db << " dB\n";
}

void checkNativeOutputControl()
{
   #if JUCE_WINDOWS
    using namespace wfaw;
    std::unique_ptr<juce::AudioProcessor> processor(createPluginFilter());
    std::unique_ptr<juce::AudioProcessorEditor> editor(processor->createEditorAndMakeActive());
    dsp::EqTargets targets;
    targets.bands[0] = {true, true, {dsp::FilterShape::bell, 18.0, 2.4, 1.2}};
    targets.bands[1] = {true, true, {dsp::FilterShape::bell, 4000, -1.8, 1.4}};
    fixtureState(*processor, *editor, targets);
    GraphPointer pointer(*editor);
    auto& field = control<ui::NumericField>(*editor, "output-gain");
    auto& text = *dynamic_cast<juce::TextEditor*>(field.getChildComponent(0));
    auto& p = parameter(*processor, "global.outputGainDb");
    auto& undo = control<juce::TextButton>(*editor, "undo");
    auto& redo = control<juce::TextButton>(*editor, "redo");
    auto& selected = control<juce::TextButton>(*editor, "slot-02");
    selected.onClick();
    const auto gainIs = [&](double value) { return std::abs(p.convertFrom0to1(p.getValue()) - value) < .001; };
    const auto key = [&](int code)
    {
        require(editor->getPeer()->handleKeyPress(juce::KeyPress(code)), "native output field ignored key");
        dispatchNativeMessages();
    };
    const auto center = field.getBounds().getCentre().toFloat();
    pointer.send(center, 0);
    ParameterEvents events(p);
    pointer.click(center);
    require(text.isShowing() && text.getHighlightedRegion().getLength() == text.getText().length()
            && events.values == 0, "output gain single click did not enter text without editing");
    text.setText("+6 dB", false);
    key(juce::KeyPress::returnKey);
    require(gainIs(6) && selected.getToggleState() && events.begins == 1 && events.ends == 1,
            "output text did not commit once or changed band selection");
    undo.onClick();
    require(gainIs(0), "output text undo");
    redo.onClick();
    require(gainIs(6), "output text redo");

    pointer.click(center);
    require(text.isVisible(), "reset double-click did not start in the inline editor");
    pointer.click(center);
    require(!text.isVisible() && gainIs(0), "output double-click did not reset to unity");
    undo.onClick();
    require(gainIs(6), "output reset undo");

    constexpr auto left = juce::ModifierKeys::leftButtonModifier;
    const auto startCount = events.begins;
    const auto raised = center - juce::Point<float>{0, 20};
    const auto fine = center - juce::Point<float>{0, 40};
    pointer.grabDown(center);
    pointer.send(raised, left);
    require(gainIs(10), "output vertical drag sensitivity");
    pointer.send(fine, left | juce::ModifierKeys::shiftModifier);
    pointer.grabUp(fine);
    require(gainIs(10.4) && events.begins == startCount + 1 && events.ends == events.begins,
            "fine output drag or host gesture pairing");
    undo.onClick();
    require(gainIs(6), "output drag undo");
    redo.onClick();
    require(gainIs(10.4), "output drag redo");
    pointer.grabDown(center);
    pointer.send(raised, left);
    key(juce::KeyPress::escapeKey);
    pointer.grabUp(raised);
    require(gainIs(10.4), "Escape did not revert the output drag");
    require(std::abs(field.getValue() - 10.4) < .001, "canceled drag left a stale output display value");

    const auto wheel = [&](bool shift)
    {
        const auto now = juce::Time::getCurrentTime();
        const auto position = field.getLocalBounds().getCentre().toFloat();
        juce::MouseWheelDetails details{};
        details.deltaY = .1f;
        field.mouseWheelMove(juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(), position,
            juce::ModifierKeys(shift ? juce::ModifierKeys::shiftModifier : 0), 0, 0, 0, 0, 0, &field, &field,
            now, position, now, 1, false), details);
    };
    wheel(false);
    if (!gainIs(11)) std::cerr << "Output wheel observed parameter " << p.convertFrom0to1(p.getValue())
                              << ", display " << field.getValue() << '\n';
    require(gainIs(11), "output gain wheel");
    wheel(true);
    require(gainIs(11.06), "output gain fine wheel");
    pointer.click(center);
    text.setText("invalid dB", false);
    key(juce::KeyPress::returnKey);
    require(gainIs(11.06), "output invalid numerical input published");
    pointer.click(center);
    text.setText("21", false);
    p.setValueNotifyingHost(p.convertTo0to1(4.5f));
    awaitRefresh([&] { return std::abs(field.getValue() - 4.5) < .001 && !text.isVisible(); },
                 "host automation did not supersede pending output text");
    pointer.click(center);
    text.setText("20", false);
    const auto restored = *state::encode({targets, -3});
    processor->setStateInformation(restored.data(), static_cast<int>(restored.size()));
    awaitRefresh([&] { return gainIs(-3) && !text.isVisible() && !undo.isEnabled(); }, "output restore left a stale edit");

    const auto screenshot = juce::SystemStats::getEnvironmentVariable("WFAW_OUTPUT_GAIN_SCREENSHOT", {});
    fixtureState(*processor, *editor, targets, 4.5);
    awaitRefresh([&] { return std::abs(field.getValue() - 4.5) < .001; }, "screenshot trim did not refresh");
    setGraphRange(*editor, 3);
    control<juce::TextButton>(*editor, "slot-01").onClick();
    for (const auto size : std::array{juce::Point<int>{800, 490}, juce::Point<int>{960, 575}, juce::Point<int>{1240, 700}})
    {
        editor->setSize(size.x, size.y);
        const auto bounds = field.getBounds();
        require(editor->getLocalBounds().contains(bounds) && bounds.getHeight() >= 24
                && rangeButton(*editor, 30).getRight() < bounds.getX(), "output or range layout was clipped");
        for (const int db : {3, 6, 12, 18, 30})
        {
            const auto& button = rangeButton(*editor, db);
            require(button.isShowing() && button.getWidth() >= 42 && button.getHeight() >= 25,
                    "range tap target was clipped");
        }
        if (screenshot.isNotEmpty())
        {
            const auto output = juce::File(screenshot);
            editor->grabKeyboardFocus();
            pointer.send({360, 215}, 0);
            if (size.x == 800)
                saveNativeEditor(*editor, output.getSiblingFile("editor-phase-3.4B-minimum-150pct.bmp"), nullptr, 1.5f);
            else
                saveNativeEditor(*editor, size.x == 960 ? output : output.getSiblingFile("editor-phase-3.4B-expanded.bmp"));
        }
    }
    processor->editorBeingDeleted(editor.get());
    editor.reset();
   #endif
}

void checkOfflineAutoGain()
{
    using namespace wfaw;
    const auto render = [](std::array<int, 3> partition)
    {
        state::Targets targets;
        targets.eq.bands[0] = {true, true, {dsp::FilterShape::bell, 1000, 6, 1}};
        targets.outputGainDb = 3;
        targets.autoGain = true;
        targets.held = {-6, true, false};
        std::unique_ptr<juce::AudioProcessor> processor(createPluginFilter());
        auto wire = *state::encode(targets);
        wire[4] = 4;
        processor->setStateInformation(wire.data(), static_cast<int>(state::schema4Size));
        require(savedState(*processor).held.db == targets.held.db, "schema 4 held dB changed on migration");
        processor->setNonRealtime(true);
        processor->setRateAndBufferSizeDetails(48000, 257);
        processor->prepareToPlay(48000, 257);
        auto& gain = parameter(*processor, "band.01.gainDb");
        juce::MidiBuffer midi;
        std::vector<float> samples;
        constexpr float input = .125f;
        for (int segment = 0; segment < 2; ++segment)
        {
            if (segment) gain.setValueNotifyingHost(gain.convertTo0to1(-6));
            for (const auto n : partition)
            {
                juce::AudioBuffer<float> block(2, n);
                for (int i = 0; i < n; ++i)
                {
                    block.setSample(0, i, input);
                    block.setSample(1, i, -input);
                }
                processor->processBlock(block, midi);
                samples.insert(samples.end(), block.getReadPointer(0), block.getReadPointer(0) + n);
            }
        }
        processor->releaseResources();
        const auto b = dsp::design(targets.eq.bands[0].spec, 48000)->coefficients;
        const auto expected = input * b.b0 * std::pow(10.0, (3.0 - 6.0) / 20);
        require(std::abs(samples.front() - expected) < 1e-6, "offline recall missed the first sample");
        return samples;
    };
    require(render({64, 64, 128}) == render({11, 70, 175}),
            "offline Auto Gain changed with host partition or worker scheduling");
}

void checkOfflineDynamicPartitions()
{
    using namespace wfaw;
    const auto render = [](int chunk)
    {
        state::Targets targets;
        targets.eq.bands[0] = {true, true, {dsp::FilterShape::bell, 1000, 0, 2},
                               routing::Placement::side, {true, -9, -45, 1, 50}};
        targets.eq.bands[1] = {true, true, {dsp::FilterShape::lowShelf, 500, 3, 1},
                               routing::Placement::left, {true, 6, -54, 7, 70}};
        const auto wire = *state6::encode(targets);
        std::unique_ptr<juce::AudioProcessor> processor(createPluginFilter());
        processor->setStateInformation(wire.data(), static_cast<int>(wire.size()));
        processor->setNonRealtime(true);
        processor->setRateAndBufferSizeDetails(48000, chunk);
        processor->prepareToPlay(48000, chunk);
        juce::AudioBuffer<float> block(2, chunk);
        juce::MidiBuffer midi;
        constexpr int event = 4096, total = 12288;
        std::vector<float> samples;
        samples.reserve(total * 2);
        for (int start = 0; start < total;)
        {
            if (start == event)
            {
                auto& range = parameter(*processor, "band.01.dynamicRangeDb");
                range.setValueNotifyingHost(range.convertTo0to1(8));
            }
            const int frames = std::min(chunk, (start < event ? event : total) - start);
            block.setSize(2, frames, false, false, true);
            for (int i = 0; i < frames; ++i)
            {
                const auto x = float(.22 * std::sin(2 * std::numbers::pi * (start + i) / 48));
                block.setSample(0, i, x);
                block.setSample(1, i, -x);
            }
            processor->processBlock(block, midi);
            for (int i = 0; i < frames; ++i)
                for (int channel = 0; channel < 2; ++channel)
                    samples.push_back(block.getSample(channel, i));
            start += frames;
        }
        processor->releaseResources();
        return samples;
    };
    const auto a = render(113), b = render(1024);
    require(a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0,
            "offline dynamic processing changed with host partition");
}

template<class Sample>
void checkDynamicProcessor(int channels)
{
    using namespace wfaw;
    std::unique_ptr<juce::AudioProcessor> processor(createPluginFilter()), reference(createPluginFilter());
    state::Targets targets;
    for (unsigned i = 0; i < 5; ++i)
        targets.eq.bands[i] = {true, true, {dsp::FilterShape(i % 3), 300. + 400. * i, 0, 2},
                               routing::Placement(i), {true, i % 2 ? 3. : -4., -70., 1., 100.}};
    const auto wire = *state6::encode(targets);
    for (auto* instance : {processor.get(), reference.get()})
    {
        auto layout = instance->getBusesLayout();
        layout.inputBuses.getReference(0) = juce::AudioChannelSet::canonicalChannelSet(channels);
        layout.outputBuses.getReference(0) = layout.inputBuses[0];
        require(instance->setBusesLayout(layout), "dynamic fixture layout");
        instance->setProcessingPrecision(std::is_same_v<Sample, double> ? juce::AudioProcessor::doublePrecision
                                                                        : juce::AudioProcessor::singlePrecision);
        instance->setStateInformation(wire.data(), static_cast<int>(wire.size()));
        instance->setRateAndBufferSizeDetails(48000, 1024);
        instance->prepareToPlay(48000, 1024);
        require(instance->getLatencySamples() == 0, "dynamic EQ reported latency");
    }
    auto& stream = dynamic_cast<telemetry::ResponseSource&>(*processor).responseStream();
    auto reader = std::make_unique<telemetry::ResponseStream::Reader>(stream);
    telemetry::ResponseStream::Reader competing(stream);
    require(stream.hasReader(), "no response subscriber");
    juce::AudioBuffer<Sample> actual(channels, 1024), expected(channels, 1024);
    juce::MidiBuffer midi;
    struct PlayHead final : juce::AudioPlayHead
    {
        juce::Optional<PositionInfo> getPosition() const override { return position; }
        PositionInfo position;
    } playHead;
    int sample = 0;
    bool audible = false;
    auto run = [&](int frames, bool invalid = false)
    {
        actual.setSize(channels, frames, false, false, true);
        expected.setSize(channels, frames, false, false, true);
        for (int i = 0; i < frames; ++i, ++sample)
            for (int channel = 0; channel < channels; ++channel)
            {
                const auto x = Sample(.16 * std::sin(.039 * sample + channel)
                                    + .19 * std::sin(.235 * sample - channel));
                actual.setSample(channel, i, x);
                expected.setSample(channel, i, x);
            }
        if (invalid)
        {
            actual.setSample(0, frames - 1, std::numeric_limits<Sample>::infinity());
            expected.setSample(0, frames - 1, std::numeric_limits<Sample>::infinity());
        }
        const auto first = actual.getSample(0, 0);
        unsigned allocations = 0;
        callbackAllocations = &allocations;
        processor->processBlock(actual, midi);
        callbackAllocations = nullptr;
        reference->processBlock(expected, midi);
        for (int channel = 0; channel < channels; ++channel)
            require(std::memcmp(actual.getReadPointer(channel), expected.getReadPointer(channel),
                                sizeof(Sample) * static_cast<std::size_t>(frames)) == 0,
                    "telemetry changed audio bits");
        require(allocations == 0, "dynamic callback allocated");
        audible |= actual.getSample(0, 0) != first;
    };
    auto pairWrite = [&](const juce::String& id, float value)
    {
        for (auto* instance : {processor.get(), reference.get()})
        {
            auto& control = parameter(*instance, id);
            control.setValueNotifyingHost(control.convertTo0to1(value));
        }
    };

    std::uint64_t newest = 0;
    for (unsigned i = 0; i < 90; ++i)
    {
        if (i % 3 == 0) pairWrite("band.01.dynamicRangeDb", i % 2 ? 9.f : -15.f);
        if (i % 5 == 0) pairWrite("band.02.dynamicThresholdDb", -50.f - float(i % 25));
        if (i % 7 == 0) pairWrite("band.03.shape", float(i % 5));
        if (i % 11 == 0) pairWrite("band.04.enabled", i % 2 ? 1.f : 0.f);
        run(1 + int((i * 211) % 1024));
        reader->poll(1000 + i);
        if (const auto* frame = reader->get(1000 + i))
        {
            require(frame->sample % 800 == 0 && frame->sample >= newest && frame->fs == 48000
                    && frame->channels == unsigned(channels), "response cadence or metadata");
            require(channels == 1 ? frame->mono(1000).has_value() : frame->matrix(1000).has_value(),
                    "invalid native response descriptor");
            newest = frame->sample;
        }
    }
    require(newest > 0 && audible && !reader->get(1300), "missing native modulation or freshness expiry");
    run(1024, true);
    reader->poll(1301);
    require(!reader->get(1301), "nonfinite input left a valid response");
    run(1024);
    reader->poll(1302);
    require(reader->get(1302), "response failed to recover from nonfinite input");

    juce::MemoryBlock saved, after;
    processor->getStateInformation(saved);
    auto corrupt = saved;
    auto* bytes = static_cast<std::uint8_t*>(corrupt.getData());
    bytes[5] = 1;
    bytes[state::stateSize] = 3;
    processor->setStateInformation(bytes, static_cast<int>(corrupt.getSize()));
    processor->getStateInformation(after);
    require(after == saved, "invalid dynamics restore partially applied a valid field");
    auto recall = std::unique_ptr<juce::AudioProcessor>(createPluginFilter());
    recall->setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
    require(std::abs(savedTargets(*recall).bands[0].dynamics.rangeDb - savedTargets(*processor).bands[0].dynamics.rangeDb)
                < 1e-4, "host dynamics recall");
    const auto legacy = *state::encode(targets);
    recall->setStateInformation(legacy.data(), static_cast<int>(legacy.size()));
    require(!savedTargets(*recall).bands[0].dynamics.enabled, "legacy restore retained previous dynamics");

    for (auto* instance : {processor.get(), reference.get()})
        instance->setStateInformation(wire.data(), static_cast<int>(wire.size()));
    require(!reader->get(1302), "restore failed to invalidate the prior response epoch");
    run(1024);
    reader->poll(1303);
    require(reader->get(1303), "new restore epoch did not publish");
    reader.reset();
    require(!stream.hasReader(), "reader teardown did not release claim");
    reader = std::make_unique<telemetry::ResponseStream::Reader>(stream);
    reader->poll(1304);
    require(!reader->get(1304), "reopened reader accepted previous frames");
    pairWrite("global.bypass", 1);
    run(1024);
    run(1024);
    reader->poll(1305);
    const auto* bypassed = reader->get(1305);
    require(bypassed && bypassed->wet == 0 && !bypassed->slots[0].meterValid, "settled bypass descriptor");
    for (auto* instance : {processor.get(), reference.get()})
        instance->setNonRealtime(true);
    run(1024);
    reader->poll(1306);
    require(!reader->get(1306), "offline processing published a live response");
    for (auto* instance : {processor.get(), reference.get()})
    {
        instance->releaseResources();
        instance->setNonRealtime(false);
        instance->setPlayHead(&playHead);
        instance->prepareToPlay(48000, 1024);
    }
    playHead.position.setIsPlaying(true);
    playHead.position.setTimeInSamples(100000);
    run(1024);
    reader->poll(1307);
    require(reader->get(1307) && reader->get(1307)->sample == 800, "prepare did not restart the response clock");
    playHead.position.setTimeInSamples(10000);
    run(1024);
    reader->poll(1308);
    require(!reader->get(1308), "transport seek exposed an old response");
    playHead.position.setTimeInSamples(11024);
    run(1024);
    reader->poll(1309);
    require(reader->get(1309), "response did not resume after seek");
    playHead.position.setIsPlaying(false);
    run(1024);
    reader->poll(1310);
    require(!reader->get(1310), "stopped transport exposed a live response");
    for (auto* instance : {processor.get(), reference.get()})
    {
        instance->setPlayHead(nullptr);
        instance->releaseResources();
    }
}

void checkDynamicReplay()
{
    using namespace wfaw;
    using Clock = std::chrono::steady_clock;
    using namespace std::chrono_literals;
    constexpr double rate = 48000;
    constexpr int frames = 512;
    state::Targets targets;
    targets.autoGain = true;
    targets.eq.bands[0] = {true, true, {dsp::FilterShape::bell, 80, 6, 24}, routing::Placement::mid,
                           {true, -10, -60, 1, 100}};
    targets.eq.bands[1] = {true, true, {dsp::FilterShape::highShelf, 1000, -3, 1}, routing::Placement::stereo,
                           {true, 6, -60, 1, 100}};
    std::unique_ptr<juce::AudioProcessor> processor(createPluginFilter());
    const auto wire = *state6::encode(targets);
    processor->setStateInformation(wire.data(), static_cast<int>(wire.size()));
    processor->prepareToPlay(rate, frames);
    const auto response = gain::audibleBands(savedTargets(*processor), rate);
    require(response.mixed && gain::needsPrecisionReplay(response.specs(), rate, 32768), "missing replay fixture");
    const auto input = [](std::uint64_t sample)
    {
        return static_cast<float>(.12 * std::sin(2 * std::numbers::pi * 80 * double(sample % 48000) / rate)
                                + .045 * std::sin(2 * std::numbers::pi * 4000 * double(sample % 48000) / rate));
    };
    gain::ReplayGain oracle;
    require(oracle.configure(rate, 2, 1), "replay reference prepare");
    for (std::uint64_t i = 0; i < 384000; ++i)
    {
        const auto value = input(i);
        oracle.feed({value, value, 1, i});
    }
    const auto ordered = response.ordered();
    const auto expected = oracle.predictRouted(std::span(ordered).first(response.count));
    require(expected.status == gain::ReplayGain::Status::ready, "K-weighted replay reference");

    auto& stream = dynamic_cast<telemetry::ResponseSource&>(*processor).responseStream();
    telemetry::ResponseStream::Reader reader(stream);
    auto analyzer = std::make_unique<analysis::SpectrumWorker>(
        dynamic_cast<analysis::SpectrumSource&>(*processor).spectrumTap());
    auto display = std::make_unique<analysis::SpectrumWorker::Display>();
    auto& range = parameter(*processor, "band.01.dynamicRangeDb");
    juce::AudioBuffer<float> block(2, frames);
    juce::MidiBuffer midi;
    std::uint64_t n = 0;
    unsigned callbacks = 0, allocations = 0;
    double seconds = 0;
    bool spectrum = false, applied = false;
    state::HeldCorrection held;
    const auto deadline = Clock::now() + 12s;
    do
    {
        for (int i = 0; i < frames; ++i, ++n)
        {
            const auto value = input(n);
            for (int channel = 0; channel < 2; ++channel) block.setSample(channel, i, value);
        }
        if (callbacks % 9 == 0)
            range.setValueNotifyingHost(range.convertTo0to1(callbacks % 2 ? -8.f : -12.f));
        const auto start = Clock::now();
        callbackAllocations = &allocations;
        processor->processBlock(block, midi);
        callbackAllocations = nullptr;
        seconds += std::chrono::duration<double>(Clock::now() - start).count();
        reader.poll(callbacks * 11);
        if (const auto* snapshot = reader.get(callbacks * 11))
            applied |= snapshot->slots[0].modulation < -3;
        spectrum |= analyzer->readLatest(*display) && display->valid;
        held = savedState(*processor).held;
        if (++callbacks % 4 == 0) std::this_thread::sleep_for(7ms);
    } while (!held.valid && Clock::now() < deadline);
    require(applied && spectrum && allocations == 0 && held.valid && held.channels == 2
            && std::abs(held.db - expected.db) < .08,
            "active dynamics, analyzer and automation affected the static-only K-weighted replay");
    std::cout << "Native 48 kHz active dynamics, analyzer, automation and routed precision replay: "
              << seconds * 1000 * rate / double(n) << " ms callback/audio second, "
              << std::abs(held.db - expected.db) << " dB error vs static K-weighted replay, no callback allocations.\n";
    analyzer.reset();
    processor->releaseResources();
}

void benchmarkDynamics()
{
    using namespace wfaw;
    using Clock = std::chrono::steady_clock;
    constexpr int frames = 512;
    std::cout << "rate_hz,dynamic_bands,mode,ms_per_audio_second,p99_ms,max_ms,"
                 "engine_bytes,response_stream_bytes,auto_worker_estimated_bytes,private_process_bytes\n";
    for (double rate : {48000., 96000., 192000., 384000.})
        for (unsigned count : {0u, 1u, 4u, 8u, 24u})
            for (bool telemetryOn : {false, true})
            {
                std::unique_ptr<juce::AudioProcessor> processor(createPluginFilter());
                state::Targets targets;
                for (unsigned i = 0; i < dsp::bandCount; ++i)
                    targets.eq.bands[i] = {true, true, {dsp::FilterShape(i % 3), 36. * std::pow(1.27, i), 1, 2},
                                           routing::Placement(i % 5), {i < count, -8, -49, 10, 100}};
                const auto wire = *state6::encode(targets);
                processor->setStateInformation(wire.data(), static_cast<int>(wire.size()));
                processor->setProcessingPrecision(juce::AudioProcessor::doublePrecision);
                processor->setRateAndBufferSizeDetails(rate, frames);
                processor->prepareToPlay(rate, frames);
                auto& stream = dynamic_cast<telemetry::ResponseSource&>(*processor).responseStream();
                auto reader = telemetryOn ? std::make_unique<telemetry::ResponseStream::Reader>(stream) : nullptr;
                std::unique_ptr<analysis::SpectrumWorker> analyzer;
                if (telemetryOn)
                    analyzer = std::make_unique<analysis::SpectrumWorker>(
                        dynamic_cast<analysis::SpectrumSource&>(*processor).spectrumTap());
                juce::AudioBuffer<double> audio(2, frames);
                juce::MidiBuffer midi;
                auto& range = parameter(*processor, "band.01.dynamicRangeDb");
                const int warmup = static_cast<int>(rate / frames / 4);
                const int blocks = static_cast<int>(rate / frames);
                std::vector<double> durations;
                durations.reserve(blocks);
                double sum = 0;
                for (int block = 0; block < warmup + blocks; ++block)
                {
                    for (int i = 0; i < frames; ++i)
                    {
                        const double time = (block * frames + i) / rate;
                        audio.setSample(0, i, .19 * std::sin(2 * std::numbers::pi * 73 * time)
                                            + .14 * std::sin(2 * std::numbers::pi * 997 * time));
                        audio.setSample(1, i, .17 * std::cos(2 * std::numbers::pi * 147 * time)
                                            + .11 * std::sin(2 * std::numbers::pi * 2743 * time));
                    }
                    if (telemetryOn && block % 7 == 0)
                        range.setValueNotifyingHost(range.convertTo0to1(block % 2 ? -12.f : 4.f));
                    unsigned allocations = 0;
                    callbackAllocations = &allocations;
                    const auto start = Clock::now();
                    processor->processBlock(audio, midi);
                    const auto elapsed = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
                    callbackAllocations = nullptr;
                    require(allocations == 0 && std::isfinite(audio.getSample(0, frames - 1)), "benchmark callback");
                    if (reader) reader->poll(static_cast<std::uint64_t>(block * frames * 1000. / rate));
                    if (block >= warmup)
                    {
                        sum += elapsed;
                        durations.push_back(elapsed);
                    }
                }
                std::sort(durations.begin(), durations.end());
                std::size_t processBytes = 0;
               #if JUCE_WINDOWS
                PROCESS_MEMORY_COUNTERS_EX counters{};
                counters.cb = sizeof(counters);
                if (K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters),
                                            sizeof(counters)))
                    processBytes = counters.PrivateUsage;
               #endif
                std::cout << rate << ',' << count << ',' << (telemetryOn ? "telemetry_analyzer_automation" : "closed")
                          << ',' << sum * rate / (blocks * frames)
                          << ',' << durations[std::size_t(blocks - 1) * 99 / 100] << ',' << durations.back()
                          << ',' << sizeof(dsp::EqEngine) << ',' << sizeof(telemetry::ResponseStream)
                          << ',' << gain::AutoGainWorker::storageBytes(rate) << ',' << processBytes << '\n';
                analyzer.reset();
                processor->releaseResources();
            }
}

void checkAutoGainMonitoring()
{
    using namespace wfaw;
    std::unique_ptr<juce::AudioProcessor> processor(createPluginFilter());
    state::Targets targets;
    targets.eq.bands[0] = {true, true, {dsp::FilterShape::bell, 1000, 6, 1}};
    targets.outputGainDb = 3;
    targets.autoGain = true;
    targets.held = {-6, true, false};
    targets.eq.bands[0].dynamics = {true, -4, -60, 1, 100};
    const auto wire = *state6::encode(targets);
    processor->setStateInformation(wire.data(), static_cast<int>(wire.size()));
    processor->setRateAndBufferSizeDetails(48000, 480);
    processor->prepareToPlay(48000, 480);
    std::unique_ptr<juce::AudioProcessorEditor> editor(processor->createEditorAndMakeActive());
    auto& graph = dynamic_cast<ui::EqEditor&>(*editor);
    GraphPointer pointer(graph);
    setGraphRange(graph, 30);
    auto& post = control<juce::ToggleButton>(graph, "analyzer-post");
    post.setToggleState(false, juce::dontSendNotification);
    post.onClick();
    auto& tap = dynamic_cast<analysis::SpectrumSource&>(*processor).spectrumTap();
    tap.setCapture(true);
    constexpr int n = 480;
    juce::AudioBuffer<float> buffer(2, n);
    juce::MidiBuffer midi;
    const auto processTone = [&]
    {
        for (int i = 0; i < n; ++i)
        {
            const auto value = static_cast<float>(.1 * std::sin(2 * std::numbers::pi * i / 48));
            buffer.setSample(0, i, value);
            buffer.setSample(1, i, -value);
        }
        processor->processBlock(buffer, midi);
        std::array<analysis::TapFrame, n> frames{};
        require(tap.pop(frames) == frames.size(), "Auto Gain altered Pre/Post tap pairing");
        double pre = 0, post = 0, audible = 0;
        for (int i = 0; i < n; ++i)
        {
            const auto& frame = frames[static_cast<std::size_t>(i)];
            require(frame.preL == static_cast<float>(.1 * std::sin(2 * std::numbers::pi * i / 48))
                    && frame.preR == -frame.preL && frame.postR == -frame.postL,
                    "Auto Gain contaminated the raw input or unlinked stereo tap");
            pre += double(frame.preL) * frame.preL;
            post += double(frame.postL) * frame.postL;
            const auto value = buffer.getSample(0, i);
            audible += double(value) * value;
        }
        return std::pair{10 * std::log10(post / pre), 10 * std::log10(audible / pre)};
    };
    const auto settle = [&]
    {
        for (int i = 0; i < 10; ++i) processTone();
        return processTone();
    };
    const auto [unheldPost, unheldOutput] = settle();
    require(std::abs(unheldPost + 1) < .01 && unheldOutput == unheldPost,
            "Post omitted dynamics, held Auto Gain or independent trim");
    auto& audition = control<juce::ToggleButton>(graph, "audition-mode");
    pointer.send(audition.getBounds().getCentre().toFloat(), 0);
    pointer.click(audition.getBounds().getCentre().toFloat());
    const auto held = dragPoint(1000, 6);
    pointer.grabDown(held);
    const auto [monitorPost, monitorOutput] = settle();
    require(graph.hasAudibleAudition() && std::abs(monitorPost + 1) < .01 && std::abs(monitorOutput) < .03
            && graph.liveResponse() == nullptr, "dynamics changed audition level, Post tap or response validity");
    pointer.grabUp(held);
    const auto [releasedPost, releasedOutput] = settle();
    require(!graph.hasAudibleAudition() && std::abs(releasedPost + 1) < .01 && releasedOutput == releasedPost,
            "audition did not return to the trimmed and compensated output");
    processor->getBypassParameter()->setValueNotifyingHost(1);
    const auto [bypassedPost, bypassedOutput] = settle();
    require(bypassedPost == 0 && bypassedOutput == 0, "settled bypass was affected by Auto Gain");
    tap.setCapture(false);
    processor->editorBeingDeleted(editor.get());
    processor->releaseResources();
}

void checkNativeAutoGain()
{
    using namespace wfaw;
    std::unique_ptr<juce::AudioProcessor> processor(createPluginFilter());
    auto& enable = parameter(*processor, "global.autoGain");
    auto& band = parameter(*processor, "band.01.gainDb");
    state::Targets targets;
    targets.eq.bands[0] = {true, true, {dsp::FilterShape::bell, 1000, 6, 1}};
    targets.outputGainDb = 3;
    auto state = *state::encode(targets);
    processor->setStateInformation(state.data(), static_cast<int>(state.size()));
    processor->setRateAndBufferSizeDetails(48000, 1024);
    processor->prepareToPlay(48000, 1024);
    juce::AudioBuffer<float> block(2, 1024);
    juce::MidiBuffer midi;
    std::size_t sample{};
    auto feed = [&](double hz)
    {
        for (int i = 0; i < block.getNumSamples(); ++i)
        {
            const auto value = static_cast<float>(.1 * std::sin(2 * std::numbers::pi * hz * sample++ / 48000));
            block.setSample(0, i, value);
            block.setSample(1, i, -value);
        }
        unsigned allocations{};
        callbackAllocations = &allocations;
        processor->processBlock(block, midi);
        callbackAllocations = nullptr;
        require(allocations == 0, "Auto Gain allocated on the callback");
    };
    enable.setValueNotifyingHost(1);
    awaitRefresh([&] { feed(1000); return savedState(*processor).held.valid; }, "editor-closed Auto Gain never matched");
    const auto correction = savedState(*processor).held.db;
    require(std::abs(correction + 6) < .12 && !processor->getActiveEditor(), "learned RMS correction");
    for (int i = 0; i < 85; ++i)
    {
        feed(8000);
        if (i % 4 == 0) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    require(savedState(*processor).held.db == correction, "a source-only change rematched");
    for (const auto& [field, value] : {std::pair{"dynamicEnabled", 1.f}, std::pair{"dynamicRangeDb", 12.f},
                                      std::pair{"dynamicThresholdDb", -60.f}, std::pair{"dynamicAttackMs", 2.f},
                                      std::pair{"dynamicReleaseMs", 37.f}})
    {
        auto& control = parameter(*processor, "band.01." + juce::String(field));
        control.setValueNotifyingHost(control.convertTo0to1(value));
        feed(8000);
        require(savedState(*processor).held.db == correction, "dynamics-only automation invalidated a held match");
    }
    auto& freq = parameter(*processor, "band.01.frequencyHz");
    freq.setValueNotifyingHost(freq.convertTo0to1(8000));
    require(!savedState(*processor).held.valid, "state saved correction from a different response");
    awaitRefresh([&] { feed(8000); return savedState(*processor).held.valid; }, "an EQ edit never matched");
    const auto edited = savedState(*processor);
    require(edited.autoGain && edited.held.db < -3 && std::abs(edited.outputGainDb - 3) < .001,
            "edit-triggered correction or independent manual trim");
    processor->setNonRealtime(true);
    band.setValueNotifyingHost(band.convertTo0to1(-6));
    for (int i = 0; i < 32; ++i) feed(8000);
    require(!savedState(*processor).held.valid, "offline automation replaced the accepted correction");
    processor->setNonRealtime(false);
    const auto dynamicState = *state6::encode(edited);
    processor->setStateInformation(dynamicState.data(), static_cast<int>(dynamicState.size()));
    for (int i = 0; i < 10; ++i) feed(1000);
    require(savedState(*processor).held.db == edited.held.db, "restored correction changed from fresh material alone");
    {
        std::unique_ptr<juce::AudioProcessorEditor> editor(processor->createEditorAndMakeActive());
        GraphPointer pointer(*editor);
        auto& toggle = control<juce::ToggleButton>(*editor, "auto-gain");
        auto& status = control<juce::Label>(*editor, "auto-gain-status");
        auto& match = control<juce::TextButton>(*editor, "auto-gain-match");
        awaitRefresh([&] { feed(1000); return toggle.getToggleState() && match.isEnabled(); }, "Auto controls not refreshed");
        require(status.getText().contains("dB"), "missing held correction label");
        pointer.click(match.getBounds().getCentre().toFloat());
        awaitRefresh([&] { feed(1000); return std::abs(savedState(*processor).held.db - edited.held.db) > .1; },
                     "native Match button did not refresh the correction");
        const auto screenshot = juce::SystemStats::getEnvironmentVariable("WFAW_AUTO_GAIN_SCREENSHOT", {});
        if (screenshot.isNotEmpty())
        {
            auto output = juce::File(screenshot);
            for (const auto size : std::array{juce::Point<int>{800,490}, juce::Point<int>{960,575}, juce::Point<int>{1240,700}})
            {
                editor->setSize(size.x, size.y);
                require(rangeButton(*editor, 30).getRight() < toggle.getX()
                        && editor->getLocalBounds().contains(match.getBounds()), "Auto controls collide at minimum size");
                const auto prefix = size.x == 800 ? "minimum-150pct" : size.x == 1240 ? "expanded" : "normal";
                setGraphRange(*editor, 3);
                if (size.x == 800) control<juce::Component>(*editor, "output-gain").grabKeyboardFocus();
                else if (size.x == 1240) rangeButton(*editor, 3).grabKeyboardFocus();
                else editor->grabKeyboardFocus();
                pointer.send({430, 210}, 0);
                saveNativeEditor(*editor, output.getSiblingFile("editor-phase-3.4C-" + juce::String(prefix) + ".bmp"),
                                 nullptr, size.x == 800 ? 1.5f : 1.0f);
            }
            control<juce::ToggleButton>(*editor, "analyzer-pre").grabKeyboardFocus();
            saveNativeEditor(*editor, output.getSiblingFile("editor-phase-3.4C-analyzer-focus.bmp"));
        }
        pointer.click(toggle.getBounds().getCentre().toFloat());
        feed(1000);
        require(!savedState(*processor).autoGain && !savedState(*processor).held.valid, "Auto Off did not clear held gain");
        control<juce::TextButton>(*editor, "undo").onClick();
        require(enable.getValue() == 1, "Auto toggle did not use undo");
        processor->editorBeingDeleted(editor.get());
    }
    processor->releaseResources();
    require(processor->getLatencySamples() == 0, "Auto Gain added latency");
}

void checkNativeGraphRange()
{
    using namespace wfaw;
    std::unique_ptr<juce::AudioProcessor> processor(createPluginFilter()), reference(createPluginFilter());
    dsp::EqTargets targets;
    targets.bands[0] = {true, true, {dsp::FilterShape::bell, 500, 9, 1}};
    targets.bands[1] = {true, true, {dsp::FilterShape::bell, 2800, -8, 1.4}};
    for (auto* instance : {processor.get(), reference.get()})
    {
        const auto bytes = *state::encode({targets, 4.5});
        instance->setStateInformation(bytes.data(), static_cast<int>(bytes.size()));
        instance->setRateAndBufferSizeDetails(48000, 256);
        instance->prepareToPlay(48000, 256);
    }
    std::unique_ptr<juce::AudioProcessorEditor> editor(processor->createEditorAndMakeActive());
    GraphPointer pointer(*editor);
    auto& undo = control<juce::TextButton>(*editor, "undo");
    auto& redo = control<juce::TextButton>(*editor, "redo");
    require(rangeButton(*editor, 12).getToggleState(), "graph range default");
    juce::MemoryBlock before;
    processor->getStateInformation(before);
    const auto destination = juce::SystemStats::getEnvironmentVariable("WFAW_GRAPH_RANGE_SCREENSHOT", {});
    auto& gain = parameter(*processor, "band.01.gainDb");
    {
        ParameterEvents events(gain);
        auto& tap = dynamic_cast<analysis::SpectrumSource&>(*processor).spectrumTap();
        const auto captureTicket = tap.captureTicket();
        for (const int db : {3, 6, 12, 18, 30})
        {
            const auto center = rangeButton(*editor, db).getBounds().getCentre().toFloat();
            pointer.send(center, 0);
            pointer.click(center);
            for (const int candidate : {3, 6, 12, 18, 30})
                require(rangeButton(*editor, candidate).getToggleState() == (candidate == db),
                        "native range click did not select exclusively");
            juce::MemoryBlock after;
            processor->getStateInformation(after);
            require(after == before && !undo.isEnabled() && tap.captureTicket() == captureTicket,
                    "range selection changed state, edit history or spectrum capture");
            juce::AudioBuffer<float> actual(2, 256), expected(2, 256);
            for (int channel = 0; channel < actual.getNumChannels(); ++channel)
                for (int i = 0; i < actual.getNumSamples(); ++i)
                    actual.setSample(channel, i, static_cast<float>(0.2 * std::sin(0.07 * (db * 256 + i) + channel)));
            expected.makeCopyOf(actual);
            juce::MidiBuffer midi;
            processor->processBlock(actual, midi);
            reference->processBlock(expected, midi);
            for (int channel = 0; channel < actual.getNumChannels(); ++channel)
                require(std::equal(actual.getReadPointer(channel), actual.getReadPointer(channel) + 256,
                                   expected.getReadPointer(channel)), "graph range affected processed audio");
            if (destination.isNotEmpty() && (db == 6 || db == 12 || db == 30))
                saveNativeEditor(*editor, juce::File(destination).getSiblingFile(
                    "editor-phase-3.4A-range-" + juce::String(db) + ".bmp"));
        }
        require(events.begins == 0 && events.ends == 0, "range selection opened a parameter gesture");
    }
   #if JUCE_WINDOWS
    rangeButton(*editor, 12).grabKeyboardFocus();
    require(editor->getPeer()->handleKeyPress(juce::KeyPress(juce::KeyPress::returnKey)), "range keyboard activation");
    awaitRefresh([&]
    {
        dispatchNativeMessages();
        return rangeButton(*editor, 12).getToggleState();
    }, "keyboard did not select the requested display range");
   #endif

    constexpr ui::graph::Rect plot{60, 80, 922, 360};
    const auto nodeAtSix = [&](const dsp::BandSpec& spec)
    {
        const auto point = *ui::graph::nodePosition(plot, spec, ui::GainRange::db6);
        return juce::Point<float>{static_cast<float>(point.x), static_cast<float>(point.y)};
    };
    constexpr auto left = juce::ModifierKeys::leftButtonModifier;
    setGraphRange(*editor, 6);
    const auto offScale = nodeAtSix(targets.bands[1].spec);
    pointer.send(offScale, left);
    pointer.send(offScale - juce::Point<float>{0, 6}, left);
    require(std::abs(savedTargets(*processor).bands[1].spec.gainDb + 7) < .001,
            "off-scale drag did not increment its actual gain");
    pointer.send(offScale - juce::Point<float>{0, 15}, left);
    pointer.send(offScale - juce::Point<float>{0, 15}, 0);
    require(control<juce::TextButton>(*editor, "slot-02").getToggleState()
            && std::abs(savedTargets(*processor).bands[1].spec.gainDb + 5.9) < .001
            && rangeButton(*editor, 6).getToggleState(), "off-scale drag did not re-enter continuously");
    undo.onClick();
    require(std::abs(savedTargets(*processor).bands[1].spec.gainDb + 8) < .001 && !undo.isEnabled(),
            "off-scale drag did not undo once");

    gain.setValueNotifyingHost(0.0f);
    require(std::abs(gain.convertFrom0to1(gain.getValue()) + 30) < .001f, "range limited host gain");
    gain.setValueNotifyingHost(1.0f);
    require(std::abs(gain.convertFrom0to1(gain.getValue()) - 30) < .001f, "range limited host gain");
    gain.setValueNotifyingHost(gain.convertTo0to1(5.0f));
    auto& visibleGain = control<wfaw::ui::NumericField>(*editor, "overview-gainDb-01");
    awaitRefresh([&] { return std::abs(visibleGain.getValue() - 5) < .001; }, "host gain did not refresh in narrow range");
    auto dragSpec = targets.bands[0].spec;
    dragSpec.gainDb = 5;
    const auto anchor = nodeAtSix(dragSpec);
    const auto above = anchor - juce::Point<float>{0, 180};
    const auto reverse = above + juce::Point<float>{0, 10};
    {
        ParameterEvents events(gain);
        pointer.send(anchor, left);
        pointer.send(above, left);
        require(std::abs(gain.convertFrom0to1(gain.getValue()) - 30) < .001f
                && rangeButton(*editor, 6).getToggleState(), "graph drag did not reach the physical bound");
        pointer.send(reverse, left);
        pointer.send(reverse, 0);
        require(std::abs(gain.convertFrom0to1(gain.getValue()) - (30 - 600.0 / plot.h)) < .001
                && events.begins == 1 && events.ends == 1, "boundary reversal lost incremental drag or gesture");
    }
    undo.onClick();
    require(std::abs(gain.convertFrom0to1(gain.getValue()) - 5) < .001f
            && !undo.isEnabled() && rangeButton(*editor, 6).getToggleState(), "off-scale drag did not undo in one step");
    setGraphRange(*editor, 18);
    require(redo.isEnabled(), "graph range selection cleared redo");
    redo.onClick();
    require(std::abs(gain.convertFrom0to1(gain.getValue()) - (30 - 600.0 / plot.h)) < .001
            && rangeButton(*editor, 18).getToggleState(), "redo changed the graph range");
    editor->removeFromDesktop();
    processor->editorBeingDeleted(editor.get());
    editor.reset();
    editor.reset(processor->createEditorAndMakeActive());
    require(rangeButton(*editor, 18).getToggleState(),
            "graph range did not survive reopening the editor");
    processor->editorBeingDeleted(editor.get());
    editor.reset();
    processor->releaseResources();
    reference->releaseResources();
}

template <typename Sample>
void checkNativeAudition(int channels)
{
    constexpr auto twoPi = 2 * std::numbers::pi_v<double>;
    std::cout << "Testing native audition " << (std::is_same_v<Sample, float> ? "float " : "double ")
              << channels << "ch\n";
    std::unique_ptr<juce::AudioProcessor> processor(createPluginFilter());
    auto layout = processor->getBusesLayout();
    layout.inputBuses.getReference(0) = juce::AudioChannelSet::canonicalChannelSet(channels);
    layout.outputBuses.getReference(0) = layout.inputBuses[0];
    require(processor->setBusesLayout(layout), "audition bus layout");
    processor->setProcessingPrecision(std::is_same_v<Sample, double>
        ? juce::AudioProcessor::doublePrecision : juce::AudioProcessor::singlePrecision);
    wfaw::dsp::EqTargets targets;
    targets.bands[0] = {true, true, {wfaw::dsp::FilterShape::bell, 1000, 18, 4}};
    targets.bands[1] = {true, false, {wfaw::dsp::FilterShape::bell, 8000, 0, 2}};
    constexpr auto trimDb = -6.0;
    const auto state = *wfaw::state::encode({targets, trimDb});
    processor->setStateInformation(state.data(), static_cast<int>(state.size()));
    processor->setRateAndBufferSizeDetails(48000, 480);
    processor->prepareToPlay(48000, 480);
    std::unique_ptr<juce::AudioProcessorEditor> editor(processor->createEditorAndMakeActive());
    auto& graph = dynamic_cast<wfaw::ui::EqEditor&>(*editor);
    setGraphRange(graph, 30);
    GraphPointer pointer(graph);
    auto& audition = control<juce::ToggleButton>(graph, "audition-mode");
    auto& post = control<juce::ToggleButton>(graph, "analyzer-post");
    post.setToggleState(false, juce::dontSendNotification);
    post.onClick();
    auto& tap = dynamic_cast<wfaw::analysis::SpectrumSource&>(*processor).spectrumTap();
    tap.setCapture(true); // This fixture is the sole consumer, instead of an editor worker.
    require(!audition.getToggleState() && audition.getWantsKeyboardFocus()
            && audition.getTitle().containsIgnoreCase("audition"), "audition default or accessibility");
    const auto toggle = [&]
    {
        const auto center = audition.getBounds().getCentre().toFloat();
        // The preceding fixture can destroy a peer while its synthetic button
        // is held. Deliver the physical idle state to JUCE's shared input source.
        pointer.send(center, 0);
        pointer.click(center);
    };
    const auto arm = [&] { if (!audition.getToggleState()) toggle(); };
    const auto nearBand = [&](float offset)
    {
        const auto spec = savedTargets(*processor).bands[0].spec;
        return dragPoint(spec.frequencyHz, spec.gainDb) + juce::Point<float>{offset, 0};
    };
    wfaw::dsp::EqEngine oracle;
    wfaw::gain::OutputGain oracleTrim;
    const auto recalled = savedState(*processor);
    require(oracleTrim.prepare(48000, recalled.outputGainDb), "audition trim oracle prepare");
    require(oracle.prepare(48000, static_cast<unsigned>(channels), recalled.eq), "audition oracle prepare");
    std::uint64_t cursor = 0;
    juce::MidiBuffer midi;
    auto block = [&](double tone, bool equalToEq = false, int n = 480)
    {
        juce::AudioBuffer<Sample> actual(channels, n), expected(channels, n);
        for (int i = 0; i < n; ++i)
        {
            const auto phase = twoPi * tone * static_cast<double>(cursor++) / 48000;
            const auto value = static_cast<Sample>(.032 * std::sin(phase));
            actual.setSample(0, i, value);
            if (channels == 2) actual.setSample(1, i, -value);
        }
        expected.makeCopyOf(actual);
        const auto next = savedTargets(*processor);
        if (!wfaw::ui::sameTargets(next, oracle.targets()))
            require(oracle.setTargets(next), "audition oracle update");
        require(oracle.process(expected.getArrayOfWritePointers(), static_cast<unsigned>(channels),
                               static_cast<std::size_t>(n), &oracleTrim), "audition oracle process");
        processor->processBlock(actual, midi);
        if (equalToEq && n > 0)
            for (int c = 0; c < channels; ++c)
                require(std::memcmp(actual.getReadPointer(c), expected.getReadPointer(c),
                                    static_cast<std::size_t>(n) * sizeof(Sample)) == 0,
                        "audition changed the normal EQ output");
        std::vector<wfaw::analysis::TapFrame> frames(static_cast<std::size_t>(n));
        const auto captured = tap.pop(frames);
        const auto expectsCapture = !processor->isNonRealtime() && n <= 32768;
        require(captured == (expectsCapture ? static_cast<std::size_t>(n) : 0), "audition tap frame count");
        double energy = 0.0;
        for (int i = 0; i < n; ++i)
        {
            const auto x = static_cast<double>(actual.getSample(0, i));
            require(std::isfinite(x) && std::abs(x) <= .35, "audition transition produced excessive or invalid output");
            if (channels == 2)
                require(actual.getSample(1, i) == -actual.getSample(0, i), "audition stereo independence");
            if (expectsCapture)
            {
                const auto phase = twoPi * tone * static_cast<double>(cursor - n + i) / 48000;
                const auto input = static_cast<float>(static_cast<Sample>(.032 * std::sin(phase)));
                const auto& frame = frames[static_cast<std::size_t>(i)];
                require(frame.preL == input && frame.postL == static_cast<float>(expected.getSample(0, i)),
                        "audition contaminated Pre/Post taps");
                if (channels == 2)
                    require(frame.preR == -input && frame.postR == static_cast<float>(expected.getSample(1, i)),
                            "audition contaminated right Pre/Post taps");
            }
            energy += x * x;
        }
        return n ? std::sqrt(energy / n) : 0.0;
    };
    const auto settle = [&](double tone)
    {
        double amplitude = 0;
        for (int i = 0; i < 24; ++i) amplitude = block(tone);
        return amplitude;
    };
    juce::MemoryBlock before, after;
    processor->getStateInformation(before);
    arm();
    require(audition.getToggleState(), "headphone button did not arm");
    control<juce::TextButton>(graph, "slot-01").onClick();
    double normal = 0;
    for (int i = 0; i < 24; ++i) normal = block(1000, true);
    require(!graph.hasAudibleAudition(), "selection activated sustained audition");
    require(std::abs(normal - .032 * std::pow(10.0, (18.0 + trimDb) / 20.0) / std::sqrt(2.0)) < .0002,
            "normal EQ fixture did not include output trim");

    const auto first = nearBand(-5);
    pointer.grabDown(first);
    block(1000, true, 0);
    block(1000, false, 1);
    block(1000, false, 513);
    const auto center = settle(1000);
    require(std::abs(center - .032 / std::sqrt(2.0)) < .0002 && graph.hasAudibleAudition(),
            "held audition did not monitor unity pre-EQ center");
    const auto narrow = settle(1400);
    auto& q = parameter(*processor, "band.01.q");
    q.setValueNotifyingHost(q.convertTo0to1(.5f));
    require(settle(1400) > narrow * 2, "live Q did not widen audition passband");
    q.setValueNotifyingHost(q.convertTo0to1(4));
    const auto swept = first + juce::Point<float>{static_cast<float>(922.0 * std::log(3.0) / std::log(3000.0)), 0};
    pointer.send(swept, juce::ModifierKeys::leftButtonModifier);
    // WM_LBUTTONDOWN is integer-pixel. Its origin may round by half a pixel.
    require(std::abs(savedTargets(*processor).bands[0].spec.frequencyHz - 3000) < 18
            && settle(3000) > center * .97 && settle(1000) < center * .2,
            "node drag did not sweep the audible passband and EQ");

    if constexpr (std::is_same_v<Sample, float>)
        if (channels == 2)
            if (const auto path = juce::SystemStats::getEnvironmentVariable("WFAW_AUDITION_SCREENSHOT", {});
                path.isNotEmpty())
            {
                awaitRefresh([&] { return graph.hasAudibleAudition(); }, "audition indicator did not become active");
                saveNativeEditor(graph, juce::File(path));
            }

    pointer.grabUp(swept);
    block(1000); // 10 ms return to the normal path.
    block(1000, true);
    require(audition.getToggleState() && !graph.hasAudibleAudition(), "release disarmed mode or left audition active");
    control<juce::TextButton>(graph, "undo").onClick();
    require(std::abs(savedTargets(*processor).bands[0].spec.frequencyHz - 1000) < .02,
            "audition added undo or broke graph undo");
    processor->getStateInformation(after);
    require(before == after, "audition changed serialized EQ state");

    bool useRight = true;
    auto hold = [&]
    {
        arm();
        const auto p = nearBand(useRight ? 6.f : -6.f);
        useRight = !useRight;
        pointer.grabDown(p);
        block(1000);
        require(graph.hasAudibleAudition(), "momentary audition did not start on repeated hold");
        return p;
    };
   #if JUCE_WINDOWS
    auto p = hold();
    ReleaseCapture();
    block(1000);
    block(1000, true);
    require(audition.getToggleState() && !graph.hasAudibleAudition(), "capture loss left audition active");
   #else
    juce::Point<float> p;
   #endif
    p = hold();
    require(graph.keyPressed(juce::KeyPress(juce::KeyPress::escapeKey)), "audition Escape unhandled");
    pointer.grabUp(p);
    block(1000);
    block(1000, true);

    p = hold();
    audition.setToggleState(false, juce::dontSendNotification);
    audition.onClick();
    pointer.grabUp(p);
    block(1000);
    block(1000, true);

    p = hold();
    processor->setNonRealtime(true);
    block(1000, true);
    processor->setNonRealtime(false);
    block(1000, true);
    pointer.grabUp(p);
    awaitRefresh([&] { return !audition.getToggleState(); }, "offline did not revoke arming");

    p = hold();
    processor->getBypassParameter()->setValueNotifyingHost(1);
    block(1000, true);
    processor->getBypassParameter()->setValueNotifyingHost(0);
    block(1000, true);
    pointer.grabUp(p);
    dispatchNativeMessages();
    require(audition.getToggleState() && !graph.hasAudibleAudition(),
            "bypass changed the headphone preference or resumed a held node");

    p = hold();
    processor->setStateInformation(state.data(), static_cast<int>(state.size()));
    block(1000, true);
    pointer.grabUp(p);
    awaitRefresh([&] { return !audition.getToggleState(); }, "restore did not revoke arming");

    p = hold();
    auto& present = parameter(*processor, "band.01.present");
    present.setValueNotifyingHost(0);
    present.setValueNotifyingHost(1);
    block(1000, true);
    pointer.grabUp(p);
    awaitRefresh([&] { return !audition.getToggleState(); }, "removed and reused slot resumed audition");

    p = hold();
    block(1000, false, 32768);
    require(graph.hasAudibleAudition(), "capacity-sized block stopped monitoring");
    block(1000, true, 32769);
    block(1000, true);
    pointer.grabUp(p);
    awaitRefresh([&] { return !audition.getToggleState(); }, "oversized block did not revoke audition");

    p = hold();
    editor->setVisible(false);
    block(1000, true);
    editor->setVisible(true);
   #if JUCE_WINDOWS
    ReleaseCapture();
   #endif
    pointer.grabUp(p);
    require(!audition.getToggleState(), "showing a hidden editor restored audition");

    if constexpr (std::is_same_v<Sample, float>)
        if (channels == 2)
        {
            // Exercise an unexpected precision change without disturbing the
            // oracle's sample history, then check an ordinary float block.
            p = hold();
            juce::AudioBuffer<double> precisionChange(2, 0);
            processor->processBlock(precisionChange, midi);
            block(1000, true);
            pointer.grabUp(p);
            awaitRefresh([&] { return !audition.getToggleState(); }, "precision change did not revoke audition");

            p = hold();
            processor->releaseResources();
            auto mono = layout;
            mono.inputBuses.getReference(0) = mono.outputBuses.getReference(0) = juce::AudioChannelSet::mono();
            require(processor->setBusesLayout(mono), "audition reprepare mono layout");
            processor->setRateAndBufferSizeDetails(96000, 480);
            processor->prepareToPlay(96000, 480);
            juce::AudioBuffer<float> changed(1, 480);
            changed.clear();
            processor->processBlock(changed, midi);
            std::array<wfaw::analysis::TapFrame, 480> transitionFrames{};
            require(tap.pop(transitionFrames) == transitionFrames.size()
                    && transitionFrames.front().rate == 96000 && transitionFrames.front().channels == 1
                    && !graph.hasAudibleAudition(), "rate and layout change resumed audition or broke the tap");
            pointer.grabUp(p);
            awaitRefresh([&] { return !audition.getToggleState(); }, "reprepare did not revoke arming");

            processor->releaseResources();
            require(processor->setBusesLayout(layout), "audition restore original layout");
            processor->setRateAndBufferSizeDetails(48000, 480);
            processor->prepareToPlay(48000, 480);
            require(oracle.prepare(48000, 2, savedTargets(*processor)), "audition oracle reprepare");
        }

    hold();
    processor->editorBeingDeleted(editor.get());
    editor.reset();
    block(1000, true);
    std::unique_ptr<juce::AudioProcessorEditor> reopened(processor->createEditorAndMakeActive());
    require(reopened && !control<juce::ToggleButton>(*reopened, "audition-mode").getToggleState()
            && processor->getLatencySamples() == 0, "reopen or latency contract");
    {
        GraphPointer freshPeer(*reopened);
        freshPeer.send({400, 100}, 0);
    }
    processor->editorBeingDeleted(reopened.get());
    reopened.reset();
    processor->releaseResources();
    std::cout << "Native momentary audition " << (std::is_same_v<Sample, float> ? "float " : "double ")
              << channels << "ch passed\n";
}

void checkNativeShapeMenu(juce::AudioProcessor& processor, juce::AudioProcessorEditor& editor)
{
    const auto saved = savedTargets(processor);
    wfaw::dsp::EqTargets visual{};
    constexpr std::array frequencies{40.0, 100.0, 250.0, 500.0, 1000.0, 2500.0, 6000.0, 15000.0};
    constexpr std::array gains{0.0, -3.0, 4.0, -2.0, 3.0, -4.0, 5.0, 0.0};
    using Shape = wfaw::dsp::FilterShape;
    constexpr std::array shapes{Shape::lowCut, Shape::lowShelf, Shape::bell, Shape::bell,
                                Shape::bell, Shape::bell, Shape::highShelf, Shape::highCut};
    for (std::size_t i = 0; i < frequencies.size(); ++i)
        visual.bands[i] = {true, true, {shapes[i], frequencies[i], gains[i], 1.0}};
    fixtureState(processor, editor, visual);
    control<juce::TextButton>(editor, "slot-05").onClick();
    GraphPointer pointer(editor);
    auto& button = control<wfaw::ui::ShapeIconButton>(editor, "overview-shape-05");
    auto& dot = control<juce::ToggleButton>(editor, "overview-enable-05");
    auto& number = control<juce::TextButton>(editor, "slot-05");
    const auto expected = wfaw::ui::ShapeIconButton::glyphPath(Shape::bell, {0, 0, 36, 18}).getBounds();
    for (const auto size : std::array{juce::Point<int>{800, 490}, juce::Point<int>{960, 575}, juce::Point<int>{1240, 700}})
    {
        editor.setSize(size.x, size.y);
        const auto bounds = wfaw::ui::ShapeIconButton::glyphPath(Shape::bell, button.getLocalBounds().toFloat()).getBounds();
        require(std::abs(bounds.getWidth() - expected.getWidth()) < 0.01f
                && std::abs(bounds.getHeight() - expected.getHeight()) < 0.01f, "overview glyph stretched or shrank");
        require(std::abs(dot.getBounds().getUnion(number.getBounds()).getCentreX() - button.getBounds().getCentreX()) <= 1,
                "heading group not centered above glyph");
    }
    const auto destination = juce::SystemStats::getEnvironmentVariable("WFAW_EDITOR_SCREENSHOT", {});
    const auto output = destination.isNotEmpty() ? juce::File(destination) : juce::File{};
    if (destination.isNotEmpty())
        saveNativeEditor(editor, output.getSiblingFile("editor-phase-3.2-expanded.bmp"));
    editor.setSize(960, 575);
    if (destination.isNotEmpty())
        saveNativeEditor(editor, output);

    const auto open = [&]() -> juce::Component&
    {
        pointer.click(button.getBounds().getCentre().toFloat());
        awaitRefresh([&] { return juce::Component::getCurrentlyModalComponent() != nullptr; },
                     "native shape button did not open a popup");
        return *juce::Component::getCurrentlyModalComponent();
    };
    const auto applyResult = [&]
    {
        awaitRefresh([&] { dispatchNativeMessages(); return juce::Component::getCurrentlyModalComponent() == nullptr; },
                     "shape popup did not close");
        dispatchNativeMessages();
    };
    auto& popup = open();
    if (destination.isNotEmpty())
        saveNativeEditor(editor, output.getSiblingFile("editor-phase-3.2-menu.bmp"), &popup);
    require(popup.keyPressed(juce::KeyPress(juce::KeyPress::downKey)), "shape menu ignored keyboard selection");
    require(popup.keyPressed(juce::KeyPress(juce::KeyPress::returnKey)), "shape menu ignored Enter");
    applyResult();
    awaitRefresh([&] { dispatchNativeMessages(); return savedTargets(processor).bands[4].spec.shape == Shape::lowShelf; },
                 "native shape menu did not apply the keyboard selection");
    control<juce::TextButton>(editor, "undo").onClick();
    require(savedTargets(processor).bands[4].spec.shape == Shape::bell, "native shape change not undoable");

    auto& stalePopup = open();
    fixtureState(processor, editor, visual);
    require(stalePopup.keyPressed(juce::KeyPress(juce::KeyPress::downKey)), "stale popup did not retain focus");
    require(stalePopup.keyPressed(juce::KeyPress(juce::KeyPress::returnKey)), "stale popup did not submit");
    applyResult();
    require(savedTargets(processor).bands[4].spec.shape == Shape::bell, "stale popup changed the restored band");
    fixtureState(processor, editor, saved);
}

void setAnalyzer(juce::AudioProcessorEditor& editor, const char* id, bool on)
{
    auto& toggle = control<juce::ToggleButton>(editor, id);
    if (toggle.getToggleState() != on)
    {
        toggle.setToggleState(on, juce::dontSendNotification);
        toggle.onClick();
    }
}

class SpectrumFixture
{
public:
    explicit SpectrumFixture(juce::AudioProcessor& processor) : owner(processor)
    {
        owner.setProcessingPrecision(juce::AudioProcessor::singlePrecision);
        owner.setRateAndBufferSizeDetails(48000, 256);
        owner.prepareToPlay(48000, 256);
    }
    ~SpectrumFixture() { owner.releaseResources(); }

    void feed()
    {
        for (int i = 0; i < audio.getNumSamples(); ++i)
        {
            const auto n = static_cast<double>(sampleIndex++);
            const auto value = static_cast<float>(.18 * std::sin(2 * std::numbers::pi * 375 * n / 48000)
                                                 + .09 * std::sin(2 * std::numbers::pi * 3000 * n / 48000));
            audio.setSample(0, i, value);
            audio.setSample(1, i, -value);
        }
        owner.processBlock(audio, midi);
    }

    void arm(GraphPointer& pointer, wfaw::ui::EqEditor& editor, juce::Point<float> point, const char* scenario)
    {
        awaitRefresh([&] { feed(); return editor.hasLiveSpectrum(); }, "peak fixture did not publish an FFT frame");
        pointer.send({point.x, point.y + 35.0f}, 0);
        pointer.send(point, 0);
        awaitRefresh([&] { feed(); return editor.hasArmedSpectrumPeak(); }, scenario);
    }

private:
    juce::AudioProcessor& owner;
    juce::AudioBuffer<float> audio{2, 256};
    juce::MidiBuffer midi;
    std::uint64_t sampleIndex = 0;
};

juce::Point<float> testPeak(const juce::AudioProcessorEditor& editor, double hz = 375.0, double amplitude = .18)
{
    const auto plot = editor.getLocalBounds().reduced(12).withTrimmedTop(42).withTrimmedBottom(130)
        .withTrimmedLeft(48).withTrimmedRight(46).withTrimmedTop(26).withTrimmedBottom(28);
    return {plot.getX() + plot.getWidth() * static_cast<float>(wfaw::ui::xNormalized(hz)),
            plot.getY() - plot.getHeight() * static_cast<float>(20 * std::log10(amplitude) / 90.0)};
}

void checkSpectrumGrab(juce::AudioProcessor& processor, wfaw::ui::EqEditor& editor)
{
    fixtureState(processor, editor, {});
    SpectrumFixture audio(processor);
    GraphPointer pointer(editor);
    constexpr auto left = juce::ModifierKeys::leftButtonModifier;
    auto& presence = parameter(processor, "band.01.present");
    ParameterEvents events(presence);
    auto peak = testPeak(editor);
    pointer.send(peak, 0);
    awaitRefresh([&] { audio.feed(); return editor.hasLiveSpectrum(); }, "Grab Off disabled spectrum");
    const auto offAt = juce::Time::getMillisecondCounter();
    awaitRefresh([&] { audio.feed(); return juce::Time::getMillisecondCounter() - offAt > 280; },
                 "Grab Off fixture did not finish dwelling");
    require(!editor.hasArmedSpectrumPeak(), "Grab offered a peak while Off");
    setAnalyzer(editor, "analyzer-grab", true);
    auto startPreview = [&](float delta, const char* scenario)
    {
        audio.arm(pointer, editor, peak, scenario);
        pointer.grabDown(peak);
        pointer.send(peak + juce::Point<float>{0, delta}, left);
        require(editor.hasSpectrumGrabPreview(), "native peak drag did not preview");
        require(presence.getValue() == 0, "preview changed band presence");
    };
    auto hasOnlyFirst = [&]
    {
        const auto t = savedTargets(processor);
        return t.bands.front().present
            && std::none_of(t.bands.begin() + 1, t.bands.end(), [](const auto& b) { return b.present; });
    };
    startPreview(45, "cut: peak did not arm");
    require(events.begins == 0 && events.ends == 0, "preview opened a host gesture");
    pointer.grabUp(peak + juce::Point<float>{0, 45});
    auto cut = savedTargets(processor).bands.front();
    require(hasOnlyFirst() && cut.spec.shape == wfaw::dsp::FilterShape::bell
            && std::abs(cut.spec.frequencyHz - 375) < .15 && cut.spec.gainDb < -6 && std::abs(cut.spec.q - 4) < 1e-5
            && events.begins == 1 && events.ends == 1, "native cut did not commit once");
    auto& undo = control<juce::TextButton>(editor, "undo");
    undo.onClick();
    require(presence.getValue() == 0, "grab creation not undone in one step");
    control<juce::TextButton>(editor, "redo").onClick();
    require(wfaw::dsp::sameTarget(savedTargets(processor).bands.front(), cut), "grab redo changed the band");
    undo.onClick();

    editor.setSize(800, 490);
    peak = testPeak(editor, 3000.0, .09);
    startPreview(-35, "boost at minimum size: peak did not arm");
    pointer.grabUp(peak - juce::Point<float>{0, 35});
    require(hasOnlyFirst() && savedTargets(processor).bands.front().spec.gainDb > 6, "native boost failed at minimum size");
    undo.onClick();

    peak = testPeak(editor);
    audio.arm(pointer, editor, peak, "click only: peak did not arm");
    pointer.grabDown(peak);
    pointer.grabUp(peak);
    require(presence.getValue() == 0, "peak click created a band");
    peak = testPeak(editor, 3000.0, .09);
    startPreview(35, "Escape cancellation: peak did not arm");
    require(editor.keyPressed(juce::KeyPress(juce::KeyPress::escapeKey)), "Escape not handled");
    pointer.grabUp(peak + juce::Point<float>{0, 35});
    require(presence.getValue() == 0 && !editor.hasSpectrumGrabPreview(), "Escape committed a preview");

    peak = testPeak(editor);
    startPreview(35, "restore cancellation: peak did not arm");
    fixtureState(processor, editor, {});
    pointer.grabUp(peak + juce::Point<float>{0, 35});
    require(presence.getValue() == 0 && !editor.hasSpectrumGrabPreview(), "restore committed a preview");

   #if JUCE_WINDOWS
    peak = testPeak(editor, 3000.0, .09);
    startPreview(35, "capture-loss cancellation: peak did not arm");
    ReleaseCapture();
    pointer.grabUp(peak + juce::Point<float>{0, 35});
    require(presence.getValue() == 0 && !editor.hasSpectrumGrabPreview(), "native capture loss committed a preview");
   #endif

    wfaw::dsp::EqTargets occupied;
    occupied.bypass = true;
    const auto coincidence = (0.5 + std::log10(.18) * 20 / 90.0) * 60;
    occupied.bands[0] = {true, true, {wfaw::dsp::FilterShape::bell, 375, coincidence, 1}};
    fixtureState(processor, editor, occupied);
    peak = testPeak(editor);
    pointer.send(peak, 0);
    pointer.send(peak, left);
    pointer.send(peak + juce::Point<float>{0, 25}, left);
    pointer.send(peak + juce::Point<float>{0, 25}, 0);
    require(!editor.hasSpectrumGrabPreview() && hasOnlyFirst()
            && savedTargets(processor).bands[0].spec.gainDb < occupied.bands[0].spec.gainDb - 1,
            "existing handle lost priority over the peak");

    // Fill the slots at unity. A stack of coincident boosted bells would
    // contaminate the analyzer's release envelope during the bypass fade.
    occupied.bands.fill({true, true, {wfaw::dsp::FilterShape::bell, 375, 0, 1}});
    fixtureState(processor, editor, occupied);
    pointer.send(testPeak(editor, 3000.0, .09), 0);
    const auto start = juce::Time::getMillisecondCounter();
    awaitRefresh([&] { audio.feed(); return juce::Time::getMillisecondCounter() - start > 300; },
                 "full-slot fixture did not finish dwelling");
    require(!editor.hasArmedSpectrumPeak(), "full slots offered a spectrum peak");

    fixtureState(processor, editor, {});
    // Restart on Pre so the transport timeout case has its own FFT history.
    setAnalyzer(editor, "analyzer-post", false);
    setAnalyzer(editor, "analyzer-pre", true);
    audio.arm(pointer, editor, peak, "stop after full slots: peak did not arm");
    awaitRefresh([&] { return !editor.hasLiveSpectrum(); }, "stopped spectrum stayed live");
    require(!editor.hasArmedSpectrumPeak(), "stopped spectrum kept an armed peak");
    setAnalyzer(editor, "analyzer-post", true);
    setAnalyzer(editor, "analyzer-pre", false);
    setAnalyzer(editor, "analyzer-grab", false);
}

void checkOverview(juce::AudioProcessor& processor, juce::AudioProcessorEditor& editor)
{
    fixtureState(processor, editor, {});
    editor.setSize(960, 575);
    auto& first = control<juce::Component>(editor, "slot-01");
    auto& ninth = control<juce::Component>(editor, "slot-09");
    auto& last = control<juce::TextButton>(editor, "slot-24");
    auto& next = control<wfaw::ui::VectorArrowButton>(editor, "overview-next");
    auto& previous = control<wfaw::ui::VectorArrowButton>(editor, "overview-previous");
    auto& toggle = control<wfaw::ui::VectorArrowButton>(editor, "overview-toggle");
    require(first.isVisible() && !ninth.isVisible() && toggle.isVisible(), "eight overview columns");
    for (int step = 0; step < 8; ++step) next.onClick();
    require(!first.isVisible() && ninth.isVisible(), "overview did not scroll forward");
    require(ninth.keyPressed(juce::KeyPress(juce::KeyPress::returnKey))
            && savedTargets(processor).bands[8].present,
            "keyboard Enter did not create an empty overview slot");
    for (int step = 0; step < 8; ++step) next.onClick();
    require(last.isVisible(), "overview did not reach band 24");
    previous.onClick();
    require(control<juce::Component>(editor, "slot-16").isVisible() && !last.isVisible(),
            "overview did not scroll backward by one column");
    last.onClick();
    require(last.isVisible() && savedTargets(processor).bands[23].present,
            "empty slot did not create its own band and scroll into view");

    auto& hz = control<wfaw::ui::NumericField>(editor, "overview-frequencyHz-24");
    auto& gain = control<wfaw::ui::NumericField>(editor, "overview-gainDb-24");
    auto& q = control<wfaw::ui::NumericField>(editor, "overview-q-24");
    auto& shape = control<wfaw::ui::ShapeIconButton>(editor, "overview-shape-24");
    auto& enabled = control<juce::ToggleButton>(editor, "overview-enable-24");
    require(hz.isEnabled() && hz.getWidth() > 50,
            "overview value must be numeric and visible");
    require(std::abs(hz.parseText("2.5 kHz").value_or(0) - 2500) < .01,
            "overview frequency entry parser");
    hz.setValueFromUser(2500);
    gain.setValueFromUser(6);
    q.setValueFromUser(2);
    require(std::abs(savedTargets(processor).bands[23].spec.frequencyHz - 2500) < .01
            && std::abs(savedTargets(processor).bands[23].spec.gainDb - 6) < 1e-4
            && std::abs(savedTargets(processor).bands[23].spec.q - 2) < 1e-4,
            "overview numeric values did not reach host parameters");
    auto* text = dynamic_cast<juce::TextEditor*>(hz.getChildComponent(0));
    require(text != nullptr, "numeric entry editor absent");
    hz.beginText();
    text->setText("3.2 kHz", false);
    text->onReturnKey();
    require(std::abs(savedTargets(processor).bands[23].spec.frequencyHz - 3200) < .01,
            "numeric Enter did not commit exact text");
    hz.beginText();
    text->setText("8 kHz", false);
    text->onEscapeKey();
    require(std::abs(savedTargets(processor).bands[23].spec.frequencyHz - 3200) < .01,
            "numeric Escape changed the value");
    hz.setValueFromUser(2500);
    juce::MouseWheelDetails wheel{};
    wheel.deltaY = 0.5f;
    const auto wheelPosition = q.getLocalBounds().getCentre().toFloat();
    const auto wheelTime = juce::Time::getCurrentTime();
    q.mouseWheelMove(juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(), wheelPosition,
        juce::ModifierKeys(), 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, &q, &q,
        wheelTime, wheelPosition, wheelTime, 0, false), wheel);
    require(savedTargets(processor).bands[23].spec.q > 2, "overview wheel adjustment");
    shape.chooseShape(wfaw::dsp::FilterShape::lowCut);
    require(savedTargets(processor).bands[23].spec.shape == wfaw::dsp::FilterShape::lowCut
            && !gain.isEnabled() && !q.isEnabled(), "overview cut availability");
    enabled.setToggleState(false, juce::sendNotificationSync);
    require(!savedTargets(processor).bands[23].enabled && savedTargets(processor).bands[23].present,
            "overview disable lost band settings");
    shape.chooseShape(wfaw::dsp::FilterShape::bell);
    enabled.setToggleState(true, juce::sendNotificationSync);
    require(shape.isVisible() && shape.getWidth() > 30 && shape.getHeight() >= 18,
            "filter shape icon layout is missing");
    std::array<std::uint64_t, 5> iconSignatures{};
    for (int index = 0; index < 5; ++index)
    {
        shape.setShape(static_cast<wfaw::dsp::FilterShape>(index));
        juce::Image image(juce::Image::ARGB, shape.getWidth(), shape.getHeight(), true);
        {
            juce::Graphics graphics(image);
            shape.paintButton(graphics, false, false);
        }
        auto& signature = iconSignatures[static_cast<std::size_t>(index)];
        for (int y = 0; y < image.getHeight(); ++y)
            for (int x = 0; x < image.getWidth(); ++x)
                signature = signature * 1315423911u + image.getPixelAt(x, y).getARGB();
    }
    std::sort(iconSignatures.begin(), iconSignatures.end());
    require(iconSignatures.front() != 0
            && std::adjacent_find(iconSignatures.begin(), iconSignatures.end()) == iconSignatures.end(),
            "filter shape vector icons are missing or indistinguishable");
    shape.setShape(wfaw::dsp::FilterShape::bell);

    auto& reset = control<juce::TextButton>(editor, "band-reset");
    reset.onClick();
    require(savedTargets(processor).bands[23].spec.shape == wfaw::dsp::FilterShape::bell
            && std::abs(savedTargets(processor).bands[23].spec.frequencyHz - 1000) < .01
            && savedTargets(processor).bands[23].spec.gainDb == 0,
            "explicit full-band reset");
    control<juce::TextButton>(editor, "undo").onClick();
    require(std::abs(savedTargets(processor).bands[23].spec.frequencyHz - 2500) < .01,
            "full-band reset undo");
    auto& contextPitch = control<juce::Label>(editor, "context-pitch");
    require(!contextPitch.isVisible(), "legacy contextual pitch label remained visible");
    control<juce::TextButton>(editor, "band-deselect").onClick();
    require(!contextPitch.isVisible(), "contextual display remained after deselection");
    last.onClick();
    toggle.onClick();
    require(!last.isVisible() && !next.isVisible() && !previous.isVisible()
            && !reset.isVisible() && toggle.isVisible(), "collapsed overview layout");
    const juce::Point<float> reclaimed{500, 470};
    const auto time = juce::Time::getCurrentTime();
    const auto left = juce::ModifierKeys::leftButtonModifier;
    editor.mouseDoubleClick(juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(), reclaimed,
        juce::ModifierKeys(left), 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, &editor, &editor,
        time, reclaimed, time, 2, false));
    require(savedTargets(processor).bands[0].present, "collapsed overview did not return graph editing space");
    toggle.onClick();
    require(last.isVisible() && next.isVisible(), "overview expansion did not restore position");
    editor.setSize(1200, 800);
    require(last.isVisible() && hz.getWidth() > 70, "scaled overview layout");
    require(control<juce::Component>(editor, "slot-24").keyPressed(
                juce::KeyPress(juce::KeyPress::pageUpKey)), "overview keyboard paging");
}

void checkOverviewNativeDrag(juce::AudioProcessor& processor, juce::AudioProcessorEditor& editor)
{
    fixtureState(processor, editor, {});
    control<juce::TextButton>(editor, "slot-01").onClick();
    GraphPointer pointer(editor);
    auto& gain = control<wfaw::ui::NumericField>(editor, "overview-gainDb-01");
    const auto bounds = editor.getLocalArea(&gain, gain.getLocalBounds());
    const auto start = juce::Point<float>{static_cast<float>(bounds.getCentreX()),
                                          static_cast<float>(bounds.getCentreY())};
    constexpr int left = juce::ModifierKeys::leftButtonModifier;
    ParameterEvents events(parameter(processor, "band.01.gainDb"));
    pointer.send(start, left);
    pointer.send(start + juce::Point<float>{0, -30}, left);
    const auto normal = savedTargets(processor).bands[0].spec.gainDb;
    pointer.send(start + juce::Point<float>{0, -60}, left | juce::ModifierKeys::shiftModifier);
    pointer.send(start + juce::Point<float>{0, -60}, 0);
    const auto fine = savedTargets(processor).bands[0].spec.gainDb - normal;
    require(normal > 1 && fine > 0 && fine < normal && events.begins == 1 && events.ends == 1,
            "native overview drag, Shift fine adjustment or gesture pairing");
    control<juce::TextButton>(editor, "undo").onClick();
    require(std::abs(savedTargets(processor).bands[0].spec.gainDb) < 1e-4,
            "native overview gesture was not a single undo step");
}

void checkDragAcrossRefresh(juce::AudioProcessor& processor, juce::AudioProcessorEditor& editor)
{
    wfaw::dsp::EqTargets targets{};
    targets.bands[0] = { true, true, { wfaw::dsp::FilterShape::bell, 180, 8, 1 } };
    fixtureState(processor, editor, targets);
    auto& info = control<juce::Label>(editor, "response-info");

    GraphPointer pointer(editor);
    constexpr int left = juce::ModifierKeys::leftButtonModifier;
    const auto start = dragPoint(180, 8);
    auto& gain = parameter(processor, "band.01.gainDb");
    ParameterEvents events(gain);
    pointer.send(start, 0);
    pointer.send(start, left);
    pointer.send(start + juce::Point<float>{0, -6}, left);
    require(savedTargets(processor).bands[0].spec.gainDb > 8.5
            && events.begins == 1 && events.ends == 0, "native peer did not start graph drag");

    processor.getBypassParameter()->setValueNotifyingHost(1.0f);
    awaitRefresh([&] { return info.getText().contains("Bypassed"); }, "timer did not refresh during drag");
    require(events.ends == 0, "editor timer terminated the graph drag while the input source still held it");
    for (int step = 2; step <= 16; ++step)
        pointer.send(start + juce::Point<float>{0, -static_cast<float>(step * 6)}, left);
    pointer.send(start + juce::Point<float>{0, -96}, 0);
    require(savedTargets(processor).bands[0].spec.gainDb > 22
            && events.begins == 1 && events.ends == 1, "drag stopped before native release");
}

struct ParameterEcho final : juce::AudioProcessorParameter::Listener
{
    explicit ParameterEcho(juce::RangedAudioParameter& p) : parameter(p) { parameter.addListener(this); }
    ~ParameterEcho() override { parameter.removeListener(this); }

    void parameterValueChanged(int, float value) override
    {
        // Exercise physical-to-normalized conversion followed by adjacent
        // float feedback, including feedback delivered inside the notification.
        const auto roundTrip = parameter.convertTo0to1(parameter.convertFrom0to1(value));
        const auto echo = std::nextafter(std::nextafter(roundTrip, 1.0f), 1.0f);
        parameter.setValue(echo);
        if (parameter.getValue() != value)
            ++changedValues;
    }
    void parameterGestureChanged(int, bool) override {}

    juce::RangedAudioParameter& parameter;
    int changedValues = 0;
};

void checkContinuousEdits(juce::AudioProcessor& processor, juce::AudioProcessorEditor& editor)
{
    wfaw::dsp::EqTargets targets{};
    targets.bands[0] = { true, true, { wfaw::dsp::FilterShape::bell, 180, 8, 1 } };
    targets.bands[1] = { true, true, { wfaw::dsp::FilterShape::bell, 5000, -6, 1 } };
    fixtureState(processor, editor, targets);
    editor.setSize(1040, 610);
    constexpr int left = juce::ModifierKeys::leftButtonModifier;
    auto& undo = control<juce::TextButton>(editor, "undo");
    auto& info = control<juce::Label>(editor, "response-info");
    auto& frequency = parameter(processor, "band.01.frequencyHz");
    auto& gain = parameter(processor, "band.01.gainDb");
    ParameterEvents frequencyEvents(frequency), gainEvents(gain);
    const auto start = dragPoint(180, 8).roundToInt().toFloat();

    {
        ParameterEcho echo(frequency);
        // This fixture isolates parameter echoes and timer refreshes. The
        // dedicated native graph cases exercise Windows capture separately.
        const auto pressTime = juce::Time::getCurrentTime();
        const auto event = [&](juce::Point<float> pos, int flags, bool dragged)
        {
            return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(), pos,
                juce::ModifierKeys(flags), 0.f, 0.f, 0.f, 0.f, 0.f, &editor, &editor,
                juce::Time::getCurrentTime(), start, pressTime, 1, dragged);
        };
        editor.mouseDown(event(start, left, false));
        for (int step = 1; step <= 32; ++step)
        {
            editor.mouseDrag(event(start + juce::Point<float>{static_cast<float>(2 * step), 0}, left, true));
            if (step % 8 == 0)
            {
                const bool on = (step / 8) % 2 != 0;
                processor.getBypassParameter()->setValueNotifyingHost(on ? 1.0f : 0.0f);
                awaitRefresh([&] { return info.getText().contains("Bypassed") == on; },
                             "host feedback did not refresh during sustained drag");
            }
        }
        editor.mouseUp(event(start + juce::Point<float>{64, 0}, 0, true));
        const auto moved = savedTargets(processor).bands[0].spec;
        std::cout << "Sustained host-feedback drag: " << moved.frequencyHz << " Hz, " << moved.gainDb
                  << " dB, " << echo.changedValues << " echoes, " << frequencyEvents.begins << '/'
                  << frequencyEvents.ends << " gestures\n";
        require(echo.changedValues > 20 && frequencyEvents.begins == 1 && frequencyEvents.ends == 1
                && std::abs(moved.frequencyHz / 180 - std::exp(64.0 / 922.0 * std::log(3000.0))) < 0.001
                && std::abs(moved.gainDb - 8) < 1e-4, "horizontal drag stopped or lost precision under host feedback");
    }

    undo.onClick();
    require(std::abs(savedTargets(processor).bands[0].spec.frequencyHz - 180) < 0.01,
            "one undo did not restore the full horizontal gesture");

    GraphPointer pointer(editor);
    pointer.send(dragPoint(5000, -6), left);
    pointer.send(dragPoint(5000, -6), 0);
    pointer.send(start, left | juce::ModifierKeys::ctrlModifier);
    pointer.send(start, 0);
    pointer.send(start, left);
    for (int step = 1; step <= 24; ++step)
        pointer.send(start + juce::Point<float>{static_cast<float>(step * 2), -static_cast<float>(step * 2)},
                     left | (step > 12 ? juce::ModifierKeys::shiftModifier : 0));
    pointer.send(start + juce::Point<float>{48, -48}, 0);
    const auto grouped = savedTargets(processor);
    const auto expectedRatio = std::exp(26.4 / 922.0 * std::log(3000.0));
    const auto expectedGain = 26.4 / 360.0 * 60;
    for (std::size_t i = 0; i < 2; ++i)
    {
        require(std::abs(grouped.bands[i].spec.frequencyHz / targets.bands[i].spec.frequencyHz
                         - expectedRatio) < 0.001, "diagonal group frequency or fine increment");
        require(std::abs(grouped.bands[i].spec.gainDb - targets.bands[i].spec.gainDb - expectedGain)
                         < 0.001, "diagonal group gain or fine increment");
    }
    undo.onClick();
    require(std::abs(savedTargets(processor).bands[1].spec.frequencyHz - 5000) < 0.01
         && std::abs(savedTargets(processor).bands[0].spec.gainDb - 8) < 0.001, "group gesture undo");

    pointer.send(start, left);
    pointer.send(start + juce::Point<float>{12, -12}, left);
    const auto beforeCancel = frequencyEvents.ends;
    require(editor.keyPressed(juce::KeyPress(juce::KeyPress::escapeKey)), "Escape did not cancel graph gesture");
    pointer.send(start + juce::Point<float>{24, -24}, left);
    pointer.send(start + juce::Point<float>{24, -24}, 0);
    require(frequencyEvents.ends == beforeCancel + 1
            && std::abs(savedTargets(processor).bands[0].spec.frequencyHz - 180) < 0.01,
            "cancellation failed to restore or paired gestures twice");

    pointer.send(start, left);
    pointer.send(start + juce::Point<float>{12, 0}, left);
    frequency.setValueNotifyingHost(frequency.convertTo0to1(220.0f));
    pointer.send(start + juce::Point<float>{24, 0}, left);
    pointer.send(start + juce::Point<float>{24, 0}, 0);
    require(std::abs(savedTargets(processor).bands[0].spec.frequencyHz - 220) < 0.01
            && frequencyEvents.begins == frequencyEvents.ends, "conflicting host automation was overwritten");

    const auto restoredAnchor = dragPoint(220, 8);
    pointer.send(restoredAnchor, left);
    pointer.send(restoredAnchor + juce::Point<float>{12, 0}, left);
    const auto beforeRestore = frequencyEvents.ends;
    auto replacement = targets;
    replacement.bypass = true;
    replacement.bands[0].spec.frequencyHz = 220;
    fixtureState(processor, editor, replacement);
    pointer.send(restoredAnchor + juce::Point<float>{24, 0}, left);
    pointer.send(restoredAnchor + juce::Point<float>{24, 0}, 0);
    require(frequencyEvents.ends == beforeRestore + 1
            && std::abs(savedTargets(processor).bands[0].spec.frequencyHz - 220) < 0.01,
            "state restoration did not supersede the active drag");

   #if JUCE_WINDOWS
    pointer.beginNativeCapture(restoredAnchor);
    pointer.send(restoredAnchor + juce::Point<float>{12, 0}, left);
    const auto beforeLoss = frequencyEvents.ends;
    require(frequencyEvents.begins == beforeLoss + 1, "capture test did not start a parameter gesture");
    require(ReleaseCapture() != 0, "native capture release failed");
    require(frequencyEvents.ends == beforeLoss + 1, "capture loss did not terminate the gesture");
   #endif
    require(frequencyEvents.begins == frequencyEvents.ends && gainEvents.begins == gainEvents.ends,
            "graph gesture pairing");

}

void checkCloseDuringDrag(juce::AudioProcessor& processor,
                          std::unique_ptr<juce::AudioProcessorEditor>& editor)
{
    wfaw::dsp::EqTargets targets{};
    targets.bands[0] = {true, true, {wfaw::dsp::FilterShape::bell, 180, 8, 1}};
    fixtureState(processor, *editor, targets);
    GraphPointer pointer(*editor);
    ParameterEvents events(parameter(processor, "band.01.frequencyHz"));
    constexpr auto left = juce::ModifierKeys::leftButtonModifier;
    const auto start = dragPoint(180, 8);
    pointer.send(start, left);
    pointer.send(start + juce::Point<float>{18, 0}, left);
    require(events.begins == 1 && events.ends == 0, "close test did not start graph gesture");
    processor.editorBeingDeleted(editor.get());
    editor.reset();
    require(events.ends == 1, "editor destruction did not end the active graph gesture");
}

void checkAbletonFeedbackReplay(juce::AudioProcessor& processor, juce::AudioProcessorEditor& editor)
{
    constexpr float priorHz = 0.447761208f, priorGain = 0.532577991f;
    constexpr float sentHz = 0.448909312f, sentGain = 0.535410881f;
    constexpr float initialGain = 0.521246433f;
    auto& frequency = parameter(processor, "band.01.frequencyHz");
    auto& gain = parameter(processor, "band.01.gainDb");
    wfaw::dsp::EqTargets targets{};
    targets.bypass = true;
    targets.bands[0] = {true, true, {wfaw::dsp::FilterShape::bell, frequency.convertFrom0to1(priorHz),
                                   gain.convertFrom0to1(initialGain), 1}};
    fixtureState(processor, editor, targets);
    GraphPointer pointer(editor);
    // Keep the recorded plot geometry after adding the overview and spectrum scale.
    editor.setSize(989, 603);
    constexpr int left = juce::ModifierKeys::leftButtonModifier;
    const juce::Point<float> start{455, 255};
    ParameterEvents hzEvents(frequency), gainEvents(gain);
    pointer.send(start, left);
    for (int i = 1; i <= 4; ++i)
        pointer.send(start + juce::Point<float>{0, -static_cast<float>(i)}, left);
    pointer.send({456, 250}, left);
    require(std::abs(frequency.getValue() - sentHz) < 2e-6f && std::abs(gain.getValue() - sentGain) < 2e-6f,
            "Ableton replay did not reach the recorded diagonal edit");

    // Events 358–359 arrive after the current edit has already been published.
    gain.setValueNotifyingHost(priorGain);
    frequency.setValueNotifyingHost(priorHz);
    pointer.send({456, 249}, left);
    require(hzEvents.ends == 0 && gainEvents.ends == 0 && gain.getValue() > sentGain + 0.002f,
            "recorded Ableton feedback cancelled or rebased the drag");

    // Events 372–373 return the previously sent pair while the pointer is still moving.
    frequency.setValueNotifyingHost(sentHz);
    gain.setValueNotifyingHost(sentGain);
    for (int i = 1; i <= 16; ++i)
        pointer.send({456.0f + i, 249.0f - i}, left);
    const auto finalHz = frequency.getValue();
    const auto finalGain = gain.getValue();
    require(std::abs(finalHz - (priorHz + 17.f / 871.f)) < 2e-5f
            && std::abs(finalGain - (initialGain + 22.f / 353.f)) < 2e-5f,
            "delayed feedback changed the continuous graph trajectory");

    frequency.setValueNotifyingHost(finalHz - 1.f / 871.f);
    gain.setValueNotifyingHost(finalGain - 1.f / 353.f);
    pointer.send({472, 233}, 0);
    require(std::abs(frequency.getValue() - finalHz) < 2e-6f && std::abs(gain.getValue() - finalGain) < 2e-6f
            && hzEvents.begins == 1 && hzEvents.ends == 1 && gainEvents.begins == 1 && gainEvents.ends == 1,
            "release did not reconcile the final drag pair");
    control<juce::TextButton>(editor, "undo").onClick();
    require(std::abs(frequency.getValue() - priorHz) < 2e-6f && std::abs(gain.getValue() - initialGain) < 2e-6f,
            "one undo did not restore the captured drag's original pair");
}

#if WFAW_DRAG_DIAGNOSTICS
void checkDiagnosticWriter(juce::AudioProcessor& processor, juce::AudioProcessorEditor& editor)
{
    const auto& badge = control<juce::Label>(editor, "drag-diagnostic-build");
    require(badge.getText() == "DIAG 2.5 " WFAW_DIAGNOSTIC_BUILD_ID, "diagnostic build badge mismatch");

    juce::TemporaryFile temporary(".log");
    wfaw::ui::DragTrace trace;
    wfaw::ui::DragTraceFile writer(trace);
    require(writer.start(temporary.getFile(), processor).wasOk(), "diagnostic log did not open");
    auto& gain = parameter(processor, "band.01.gainDb");
    gain.addListener(&trace);
    gain.beginChangeGesture();
    std::thread host([&] { gain.setValueNotifyingHost(0.75f); });
    host.join();
    gain.endChangeGesture();
    gain.removeListener(&trace);
    for (std::uint32_t n = 0; n < wfaw::ui::DragTrace::capacity + 200; ++n)
        trace.record({"test.event", "test", -1, n});
    writer.stop();
    const auto contents = temporary.getFile().loadFileAsString();
    require(!writer.failed() && contents.contains("Phase 2.5 drag diagnostic " WFAW_DIAGNOSTIC_BUILD_ID)
            && contents.contains("band.01.gainDb") && contents.contains("parameter.begin")
            && contents.contains("parameter.notify-value") && contents.contains("parameter.end"),
            "diagnostic log did not record identity and parameter notifications");
    require(trace.full() && !trace.isRecording() && trace.size() == wfaw::ui::DragTrace::capacity
            && contents.contains("# limit reached") && !contents.contains("# incomplete event"),
            "diagnostic capture did not stop at its record limit");
}
#endif
}

int main(int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI gui;
    try
    {
        if (argc == 2 && std::string_view(argv[1]) == "--phase5a-benchmark")
        {
            benchmarkDynamics();
            return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--phase5c-graph")
        {
            checkPhase5cDrags();
            return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--phase5c-inspector")
        {
            checkPhase5cInspector();
            return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--phase5d-learn")
        {
            checkPhase5dLearn();
            return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--phase5e-sidechain")
        {
            checkPhase5eOffline<float>();
            checkPhase5eOffline<double>();
            return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--phase5f-inspector")
        {
            checkPhase5fInspector();
            return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--phase5f-sidechain-tools")
        {
            checkPhase5fExternalTools();
            return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--phase5e-performance")
        {
            benchmarkSidechainDynamics(false);
            return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--phase5f-performance")
        {
            benchmarkSidechainDynamics(true);
            benchmarkPhase5fTools();
            return 0;
        }
        std::unique_ptr<juce::AudioProcessor> p(createPluginFilter());
        require(p->getName() == "WfaW Vibe Q" && p->getLatencySamples() == 0
                && p->supportsDoublePrecisionProcessing(), "metadata");
        constexpr std::array<double, 8> initialHz{40, 100, 250, 500, 1000, 2500, 6000, 15000};
        const auto initial = savedTargets(*p);
        for (std::size_t i = 0; i < initial.bands.size(); ++i)
            require(initial.bands[i].present == (i < initialHz.size())
                    && (!initial.bands[i].present || (initial.bands[i].enabled
                        && initial.bands[i].spec.shape == wfaw::dsp::FilterShape::bell
                        && std::abs(initial.bands[i].spec.frequencyHz - initialHz[i]) < 0.01
                        && initial.bands[i].spec.gainDb == 0
                        && std::abs(initial.bands[i].spec.q - 1) < 1e-5)), "eight-band new instance defaults");
        checkParameterContract(*p);
        checkOutputGainRestore();
        checkNativeOutputControl();
        checkNativeGraphRange();
        checkPhase4AMaintenance();
        checkPhase4ARoutedAllocations();
        checkPhase4BCProcessor<float>();
        checkPhase4BCProcessor<double>();
        checkPhase4BCEditor();
        checkPhase4DNodeRendering();
        checkDynamicEditor();
        benchmarkDynamicDisplay();
        checkPhase4BCNativeAuto();
        checkNativeAutoGain();
        checkOfflineAutoGain();
        checkOfflineDynamicPartitions();
        checkDynamicReplay();
        checkAutoGainMonitoring();
        for (int channels : {1, 2})
        {
            checkDynamicProcessor<float>(channels);
            checkDynamicProcessor<double>(channels);
            checkProcessorSpectrum<float>(channels);
            checkProcessorSpectrum<double>(channels);
            checkProcessorOutputGain<float>(channels);
            checkProcessorOutputGain<double>(channels);
            checkNativeAudition<float>(channels);
            checkNativeAudition<double>(channels);
        }
        auto layout = p->getBusesLayout();
        for (const auto channels : { 1, 2 })
        {
            layout.inputBuses.getReference(0) = juce::AudioChannelSet::canonicalChannelSet(channels);
            layout.outputBuses.getReference(0) = layout.inputBuses[0];
            require(p->setBusesLayout(layout), "supported layout rejected");
            checkAudio<float>(*p, channels);
            checkAudio<double>(*p, channels);
        }
        layout.inputBuses.getReference(0) = juce::AudioChannelSet::mono();
        require(!p->setBusesLayout(layout), "mismatched layout accepted");
        layout.inputBuses.getReference(0) = juce::AudioChannelSet::create5point1();
        layout.outputBuses.getReference(0) = layout.inputBuses[0];
        require(!p->setBusesLayout(layout), "surround layout accepted");

        checkEq<float>(*p);
        checkEq<double>(*p);
        auto& storedFrequency = parameter(*p, "band.24.frequencyHz");
        storedFrequency.setValueNotifyingHost(1.0f);
        juce::MemoryBlock saved;
        p->getBypassParameter()->setValueNotifyingHost(1.f);
        p->getStateInformation(saved);
        std::unique_ptr<juce::AudioProcessor> restored(createPluginFilter());
        require(restored->getBypassParameter()->getValue() == 0.f, "default bypass");
        const auto emptyState = *wfaw::state::encode({});
        restored->setStateInformation(emptyState.data(), static_cast<int>(emptyState.size()));
        const auto restoredEmpty = savedTargets(*restored);
        require(std::none_of(restoredEmpty.bands.begin(), restoredEmpty.bands.end(),
                [](const auto& band) { return band.present; }), "empty state gained default bands");
        restored->setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
        require(restored->getBypassParameter()->getValue() == 1.f, "state round trip");
        const auto roundTrip = savedTargets(*restored);
        require(roundTrip.bands[23].present && roundTrip.bands[23].spec.frequencyHz == 30000
                && std::abs(roundTrip.bands[23].spec.gainDb + 9) < 1e-4, "EQ state round trip");
        auto corrupt = saved;
        static_cast<std::uint8_t*>(corrupt.getData())[wfaw::state::headerSize + 23 * wfaw::state::slotSize + 2] = 255;
        restored->setStateInformation(corrupt.getData(), static_cast<int>(corrupt.getSize()));
        require(wfaw::dsp::sameTarget(roundTrip.bands[23], savedTargets(*restored).bands[23]),
                "malformed restore changed valid state");
        restored->setStateInformation("WVQS\002\000", 6);
        require(restored->getBypassParameter()->getValue() == 1.f, "unknown state changed bypass");
        const auto legacy = wfaw::encodeBypass(false);
        restored->setStateInformation(legacy.data(), static_cast<int>(legacy.size()));
        const auto migrated = savedTargets(*restored);
        require(!migrated.bypass && std::none_of(migrated.bands.begin(), migrated.bands.end(),
                [](const auto& band) { return band.present; }), "Phase 0 migration");
        require(savedTargets(*p).bands[23].present, "migration affected a separate instance");
        std::unique_ptr<juce::AudioProcessorEditor> editor(restored->createEditorAndMakeActive());
        require(editor && editor->getWidth() > 0 && editor->getHeight() > 0, "editor construction");
        const auto containsLab = [](auto&& self, const juce::Component& node) -> bool
        {
            if (node.getName() == "Design Lab" || node.getName() == "Native Design Lab") return true;
            for (auto* child : node.getChildren())
                if (self(self, *child)) return true;
            return false;
        };
        require(!containsLab(containsLab, *editor), "production editor includes development-only visual controls");
        require(restored->getActiveEditor() == editor.get(), "active editor registration");
        setGraphRange(*editor, 30);
        auto& pre = control<juce::ToggleButton>(*editor, "analyzer-pre");
        auto& post = control<juce::ToggleButton>(*editor, "analyzer-post");
        auto& grab = control<juce::ToggleButton>(*editor, "analyzer-grab");
        auto& restoredTap = dynamic_cast<wfaw::analysis::SpectrumSource&>(*restored).spectrumTap();
        const auto postTicket = restoredTap.captureTicket();
        require(!pre.getToggleState() && post.getToggleState() && (postTicket & 1u),
                "editor did not start default Post analyzer");
        require(!grab.getToggleState() && grab.getWantsKeyboardFocus(), "Grab is not an accessible opt-in");
        require(pre.getTitle().contains("pre-EQ") && post.getTitle().contains("post-EQ")
                && pre.getWantsKeyboardFocus() && post.getWantsKeyboardFocus(), "analyzer toggle accessibility");
        setAnalyzer(*editor, "analyzer-pre", true);
        require(restoredTap.captureTicket() == postTicket, "combined mode restarted capture");
        setAnalyzer(*editor, "analyzer-post", false);
        require(restoredTap.captureTicket() == postTicket, "Pre mode restarted capture");
        setAnalyzer(*editor, "analyzer-pre", false);
        require((restoredTap.captureTicket() & 1u) == 0, "Off mode kept worker capture");
        setAnalyzer(*editor, "analyzer-post", true);
        require(restoredTap.captureTicket() & 1u, "Post mode did not restart capture");
       #if WFAW_DRAG_DIAGNOSTICS
        checkDiagnosticWriter(*p, *editor);
       #endif
        checkEditor(*restored, *editor);
        checkGraphInteraction(*restored, *editor);
        checkOverview(*restored, *editor);
        checkOverviewNativeDrag(*restored, *editor);
        checkDragAcrossRefresh(*restored, *editor);
        checkContinuousEdits(*restored, *editor);
        checkAbletonFeedbackReplay(*restored, *editor);
        const auto beforeGrab = savedTargets(*restored);
        checkSpectrumGrab(*restored, dynamic_cast<wfaw::ui::EqEditor&>(*editor));
        fixtureState(*restored, *editor, beforeGrab);
        const auto beforeInterfaceChecks = savedTargets(*restored);
        checkNativeNumbers(*restored, *editor);
        fixtureState(*restored, *editor, beforeInterfaceChecks);
        checkNativeShapeMenu(*restored, *editor);
        setAnalyzer(*editor, "analyzer-pre", true);
        setAnalyzer(*editor, "analyzer-post", false);
        restored->editorBeingDeleted(editor.get());
        editor.reset();
        require(restored->getActiveEditor() == nullptr, "editor teardown");
        require((restoredTap.captureTicket() & 1u) == 0, "closed editor kept analyzer capture");
        editor.reset(restored->createEditorAndMakeActive());
        require(control<juce::ToggleButton>(*editor, "analyzer-pre").getToggleState()
                && !control<juce::ToggleButton>(*editor, "analyzer-post").getToggleState()
                && (restoredTap.captureTicket() & 1u), "reopened editor lost its Pre only preference");
        require(editor && control<juce::ToggleButton>(*editor, "global-bypass").getToggleState(),
                "reopened editor missed restored bypass");
        checkCloseDuringDrag(*restored, editor);
        std::cout << "Processor lifecycle, transparent audio, state and editor passed\n";
    }
    catch (const std::exception& e)
    {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
