#include "ThresholdState.h"
#include "ParameterMapping.h"
#include "EqEditor.h"
#include "SpectrumSource.h"
#include "AuditionMonitor.h"
#include "AutoGainRuntime.h"
#include <juce_audio_processors/juce_audio_processors.h>
#include <atomic>
#include <mutex>
#if WFAW_SATURATION_DIAGNOSTIC
 #if WFAW_SATURATION_CANDIDATES
  #include "CreativeEditor.h"
 #else
  #include "SaturationDiagnosticEditor.h"
 #endif
#elif WFAW_OVERSAMPLING_DIAGNOSTIC
 #include "OversamplingDiagnostic.h"
#endif
#define WFAW_DELAYED_DIAGNOSTIC (WFAW_OVERSAMPLING_DIAGNOSTIC || WFAW_SATURATION_DIAGNOSTIC)
#if WFAW_LIFECYCLE_TELEMETRY
 #if !WFAW_SATURATION_DIAGNOSTIC
  #error "Lifecycle telemetry requires the saturation diagnostic"
 #endif
 #include "LifecycleTelemetry.h"
#endif

namespace
{
namespace learn = wfaw::learn;
juce::NormalisableRange<float> hostRange(wfaw::mapping::Range range)
{
    return { static_cast<float>(range.lo), static_cast<float>(range.hi),
             [range](float, float, float normalized)
             {
                 return static_cast<float>(range.fromNormalized(normalized).value_or(range.lo));
             },
             [range](float lo, float hi, float physical)
             {
                 if (physical <= lo) return 0.0f;
                 if (physical >= hi) return 1.0f;
                 return static_cast<float>(range.toNormalized(physical).value_or(0.0));
             } };
}

class EqProcessor final : public juce::AudioProcessor, public wfaw::analysis::SpectrumSource,
                          public wfaw::telemetry::ResponseSource,
                         #if WFAW_LIFECYCLE_TELEMETRY
                          public wfaw::lifecycle::Source,
                         #endif
                          private juce::AudioProcessorParameter::Listener
{
public:
    EqProcessor()
        : AudioProcessor(BusesProperties().withInput("Input", juce::AudioChannelSet::stereo(), true)
                                          .withInput("Sidechain", juce::AudioChannelSet::stereo(), false)
                                          .withOutput("Output", juce::AudioChannelSet::stereo(), true))
    {
        constexpr std::array<float, 8> initialHz{40, 100, 250, 500, 1000, 2500, 6000, 15000};
        bypass = add<juce::AudioParameterBool>({ "global.bypass", 1 }, "Bypass", false);
        for (std::size_t index = 0; index < bands.size(); ++index)
        {
            const auto number = juce::String(static_cast<int>(index + 1));
            const auto prefix = "band." + number.paddedLeft('0', 2) + ".";
            const auto name = "Band " + number + " ";
            auto& band = bands[index];
            band.present = add<juce::AudioParameterBool>({ prefix + "present", 2 }, name + "Present", index < initialHz.size());
            band.enabled = add<juce::AudioParameterBool>({ prefix + "enabled", 2 }, name + "Enabled", true);
            band.shape = add<juce::AudioParameterChoice>({ prefix + "shape", 2 }, name + "Shape",
                juce::StringArray { "Bell", "Low Shelf", "High Shelf", "Low Cut", "High Cut" }, 0);
            band.frequency = add<juce::AudioParameterFloat>({ prefix + "frequencyHz", 2 }, name + "Frequency",
                hostRange(wfaw::mapping::frequency), index < initialHz.size() ? initialHz[index] : 1000.0f,
                juce::AudioParameterFloatAttributes().withLabel("Hz"));
            band.gain = add<juce::AudioParameterFloat>({ prefix + "gainDb", 2 }, name + "Gain",
                hostRange(wfaw::mapping::gain), 0.0f, juce::AudioParameterFloatAttributes().withLabel("dB"));
            band.q = add<juce::AudioParameterFloat>({ prefix + "q", 2 }, name + "Q",
                hostRange(wfaw::mapping::q), 1.0f);
        }
        outputGain = add<juce::AudioParameterFloat>({"global.outputGainDb", 3}, "Output Gain",
            hostRange(wfaw::mapping::gain), 0.0f, juce::AudioParameterFloatAttributes().withLabel("dB"));
        autoGain = add<juce::AudioParameterBool>({"global.autoGain", 4}, "Auto Gain", false);
        for (std::size_t index = 0; index < bands.size(); ++index)
        {
            const auto number = juce::String(static_cast<int>(index + 1));
            bands[index].placement = add<juce::AudioParameterChoice>(
                {"band." + number.paddedLeft('0', 2) + ".placement", 5}, "Band " + number + " Placement",
                juce::StringArray{"Stereo", "Left", "Right", "Mid", "Side"}, 0);
        }
        constexpr wfaw::dsp::DynamicSettings defaults;
        for (std::size_t index = 0; index < bands.size(); ++index)
        {
            const auto number = juce::String(static_cast<int>(index + 1));
            const auto prefix = "band." + number.paddedLeft('0', 2) + ".";
            const auto name = "Band " + number + " Dynamic ";
            auto& band = bands[index];
            band.dynamicEnabled = add<juce::AudioParameterBool>(
                {prefix + "dynamicEnabled", 6}, name + "Enabled", defaults.enabled);
            band.dynamicRange = add<juce::AudioParameterFloat>(
                {prefix + "dynamicRangeDb", 6}, name + "Range", hostRange(wfaw::mapping::gain),
                static_cast<float>(defaults.rangeDb), juce::AudioParameterFloatAttributes().withLabel("dB"));
            band.dynamicThreshold = add<juce::AudioParameterFloat>(
                {prefix + "dynamicThresholdDb", 6}, name + "Threshold", hostRange(wfaw::mapping::dynamicThreshold),
                static_cast<float>(defaults.thresholdDb), juce::AudioParameterFloatAttributes().withLabel("dBFS"));
            band.dynamicAttack = add<juce::AudioParameterFloat>(
                {prefix + "dynamicAttackMs", 6}, name + "Attack", hostRange(wfaw::mapping::dynamicAttack),
                static_cast<float>(defaults.attackMs), juce::AudioParameterFloatAttributes().withLabel("ms"));
            band.dynamicRelease = add<juce::AudioParameterFloat>(
                {prefix + "dynamicReleaseMs", 6}, name + "Release", hostRange(wfaw::mapping::dynamicRelease),
                static_cast<float>(defaults.releaseMs), juce::AudioParameterFloatAttributes().withLabel("ms"));
        }
        for (std::size_t index = 0; index < bands.size(); ++index)
        {
            const auto number = juce::String(static_cast<int>(index + 1));
            bands[index].detectorSource = add<juce::AudioParameterChoice>(
                {"band." + number.paddedLeft('0', 2) + ".detectorSource", 7}, "Band " + number + " Detector Source",
                juce::StringArray{"Internal", "External"}, 0);
        }
        for (std::size_t index = 0; index < bands.size(); ++index)
        {
            const auto number = juce::String(static_cast<int>(index + 1));
            bands[index].thresholdDirection = add<juce::AudioParameterChoice>(
                {"band." + number.paddedLeft('0', 2) + ".thresholdDirection", 8}, "Band " + number + " Threshold Direction",
                juce::StringArray{"Above", "Below"}, 0);
        }
        bypass->addListener(this);
        for (const auto& band : bands)
            for (auto* parameter : band.learningParameters()) parameter->addListener(this);
       #if WFAW_DRAG_DIAGNOSTICS
        for (auto* parameter : getParameters())
            parameter->addListener(&trace);
       #endif
       #if WFAW_DELAYED_DIAGNOSTIC
        setLatencySamples(wfaw::oversampling::sessionLatency);
       #endif
    }

    ~EqProcessor() override
    {
        bypass->removeListener(this);
        for (const auto& band : bands)
            for (auto* parameter : band.learningParameters()) parameter->removeListener(this);
       #if WFAW_DRAG_DIAGNOSTICS
        for (auto* parameter : getParameters())
            parameter->removeListener(&trace);
       #endif
    }

    const juce::String getName() const override
    {
       #if WFAW_SATURATION_DIAGNOSTIC
        return wfaw::saturation_diagnostic::product;
       #elif WFAW_OVERSAMPLING_DIAGNOSTIC
        return "WfaW Vibe Q Oversampling Diagnostic";
       #else
        return "WfaW Vibe Q";
       #endif
    }
    bool isBusesLayoutSupported(const BusesLayout& layout) const override
    {
        if (layout.inputBuses.size() != 2 || layout.outputBuses.size() != 1)
            return false;
        const auto input = layout.getMainInputChannelSet();
        const auto aux = layout.inputBuses[1];
        return input == layout.getMainOutputChannelSet()
            && (input == juce::AudioChannelSet::mono() || input == juce::AudioChannelSet::stereo())
            && (aux.isDisabled() || aux == juce::AudioChannelSet::mono() || aux == juce::AudioChannelSet::stereo());
    }

    void numChannelsChanged() override
    {
        publishAuxChannels(static_cast<unsigned>(getChannelCountOfBus(true, 1)));
    }

   #if WFAW_LIFECYCLE_TELEMETRY
    wfaw::lifecycle::Snapshot lifecycleSnapshot() const override
    {
        auto snapshot = lifecycleRecorder.read();
        if (const auto controls = saturationControls.read())
        {
            snapshot.requested = controls->preferences.settings.level;
            snapshot.requestedKnown = true;
        }
        snapshot.reportedActive = diagnosticActive.load(std::memory_order_relaxed);
        return snapshot;
    }

    void prepareToPlay(double sampleRate, int maximumBlock) override
   #else
    void prepareToPlay(double sampleRate, int) override
   #endif
    {
       #if WFAW_LIFECYCLE_TELEMETRY
        const auto observation = lifecycleRecorder.prepareStarted(describePreparation(sampleRate, maximumBlock));
       #endif
        learning.cancel();
        publishAuxChannels(static_cast<unsigned>(getChannelCountOfBus(true, 1)));
        revokeMonitoring();
        precisionInUse = 0;
        transportPlaying.reset();
        responsePosition.reset();
        responses.prepare(sampleRate);
        preparedChannels = static_cast<unsigned>(getTotalNumOutputChannels());
        monitorsReady = monitorFloat.prepare(sampleRate, preparedChannels)
                      && monitorDouble.prepare(sampleRate, preparedChannels);
        automatic.prepare(sampleRate, preparedChannels);
        lastAudio = readAudioTargets(true).value_or(AudioTargets{});
        prepared = engine.prepare(sampleRate, preparedChannels, lastAudio.targets.eq)
                && trim.prepare(sampleRate, lastAudio.targets.outputGainDb);
        displaySampleRate.store(prepared ? sampleRate : 0.0);
        tap.configure(prepared ? sampleRate : 0.0, prepared ? static_cast<unsigned>(getTotalNumOutputChannels()) : 0);
       #if WFAW_SATURATION_CANDIDATES
        saturationControls.saturationTap.configure(prepared ? sampleRate : 0.0, prepared ? static_cast<unsigned>(getTotalNumOutputChannels()) : 0);
       #endif
        sidechainTap.invalidate();
       #if WFAW_DELAYED_DIAGNOSTIC
        diagnosticRate = prepared ? sampleRate : 48000.;
        resetDiagnostic();
       #endif
       #if WFAW_LIFECYCLE_TELEMETRY
        lifecycleRecorder.prepareFinished(observation, describePreparation(sampleRate, maximumBlock), prepared);
       #endif
    }
    void releaseResources() override
    {
        learning.cancel();
        revokeMonitoring();
        monitorsReady = false;
        displaySampleRate.store(0.0);
        prepared = false;
        responses.invalidate();
        automatic.stop();
        tap.configure(0.0, 0);
       #if WFAW_SATURATION_CANDIDATES
        saturationControls.saturationTap.configure(0.0, 0);
       #endif
        sidechainTap.invalidate();
       #if WFAW_LIFECYCLE_TELEMETRY
        lifecycleRecorder.releaseFinished();
       #endif
    }
    bool supportsDoublePrecisionProcessing() const override { return true; }
    wfaw::analysis::TapRing<>& spectrumTap() noexcept override { return tap; }
    wfaw::analysis::TapRing<>& sidechainSpectrumTap() noexcept override { return sidechainTap; }
    wfaw::telemetry::ResponseStream& responseStream() noexcept override { return responses; }

    void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override { process(buffer); }
    void processBlock(juce::AudioBuffer<double>& buffer, juce::MidiBuffer&) override { process(buffer); }

    void processBlockBypassed(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override
    {
        hostBypass();
       #if WFAW_DELAYED_DIAGNOSTIC
        delayHostBypass(buffer);
       #else
        juce::ignoreUnused(buffer);
       #endif
    }

    void processBlockBypassed(juce::AudioBuffer<double>& buffer, juce::MidiBuffer&) override
    {
        hostBypass();
       #if WFAW_DELAYED_DIAGNOSTIC
        delayHostBypass(buffer);
       #else
        juce::ignoreUnused(buffer);
       #endif
    }

   #if WFAW_DELAYED_DIAGNOSTIC
    void reset() override
    {
        learning.cancel();
        revokeMonitoring();
       #if WFAW_SATURATION_DIAGNOSTIC
        resetSaturationHistories();
       #else
        resetDiagnostic();
       #endif
       #if WFAW_LIFECYCLE_TELEMETRY
        lifecycleRecorder.hostReset(); // counter only: a host may call this on its audio thread
       #endif
    }
   #endif

    void setNonRealtime(bool value) noexcept override
    {
        if (value) learning.cancel();
        AudioProcessor::setNonRealtime(value);
        automatic.setOffline(value);
        if (auditionControl.offline.exchange(value, std::memory_order_acq_rel) != value)
        {
            auditionControl.requests.invalidate();
            sidechainTap.invalidate();
            responses.invalidate();
        }
    }

    juce::AudioProcessorParameter* getBypassParameter() const override { return bypass; }
    bool hasEditor() const override { return true; }
    juce::AudioProcessorEditor* createEditor() override
    {
        auto* editor = new wfaw::ui::EqEditor(*this, [this] { return editorSnapshot(); },
                                     [this](std::span<wfaw::ui::ParameterEdit> edits, std::uint64_t revision)
                                     { return applyEditorEdits(edits, revision); }, trace, tap, workerClaim,
                                     sidechainTap, sidechainWorkerClaim, analyzerPreference,
                                     auditionControl, graphRangePreference, [this] { automatic.match(); }, responses, learning);
       #if WFAW_SATURATION_DIAGNOSTIC
        return new wfaw::saturation_diagnostic::Editor(*this, std::unique_ptr<juce::AudioProcessorEditor>(editor),
       #if WFAW_LIFECYCLE_TELEMETRY
                                                        saturationControls, diagnosticActive, *this);
       #else
                                                        saturationControls, diagnosticActive);
       #endif
       #elif WFAW_OVERSAMPLING_DIAGNOSTIC
        return new wfaw::diagnostic::Editor(*this, std::unique_ptr<juce::AudioProcessorEditor>(editor),
                                             diagnosticControls, diagnosticActive);
       #else
        return editor;
       #endif
    }
    double getTailLengthSeconds() const override
    {
       #if WFAW_DELAYED_DIAGNOSTIC
        const auto rate = displaySampleRate.load(std::memory_order_relaxed);
        if (rate > 0) return 2. * wfaw::oversampling::sessionLatency / rate;
       #endif
        return 0.0;
    }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return {}; }
    void changeProgramName(int, const juce::String&) override {}

    void getStateInformation(juce::MemoryBlock& dest) override
    {
        const std::lock_guard lock(stateMutex);
        auto targets = readParameters();
        targets.held = heldForSave(targets, restoreRevision.load());
        if (const auto bytes = wfaw::state8::encode(targets))
        {
            dest.replaceAll(bytes->data(), bytes->size());
           #if WFAW_DELAYED_DIAGNOSTIC
            #if WFAW_SATURATION_DIAGNOSTIC
            const auto trailer = wfaw::saturation_diagnostic::encode(saturationControls.saved());
            #else
            const auto trailer = wfaw::diagnostic::encode(diagnosticSettings());
            #endif
            dest.append(trailer.data(), trailer.size());
           #endif
        }
    }

    void setStateInformation(const void* data, int size) override
    {
       #if WFAW_LIFECYCLE_TELEMETRY
        if (data == nullptr || size <= 0)
        {
            rejectRestore(wfaw::lifecycle::Restore::rejectedEmpty, size);
            return;
        }
        // Refined below when a saturation trailer is present.
        auto outcome = wfaw::lifecycle::Restore::eqOnlyDefaults;
       #else
        if (data == nullptr || size <= 0)
            return;
       #endif

        auto bytes = std::span{static_cast<const std::uint8_t*>(data), static_cast<std::size_t>(size)};
       #if WFAW_DELAYED_DIAGNOSTIC
        #if WFAW_SATURATION_DIAGNOSTIC
        using namespace wfaw::saturation_diagnostic;
        Preferences preferences;
        #else
        using namespace wfaw::diagnostic;
        Settings preferences;
        #endif
        if (bytes.size() == wfaw::state8::size + trailerSize
           #if WFAW_SATURATION_DIAGNOSTIC
            || bytes.size() == wfaw::state8::size + legacyTrailerSize
           #endif
            )
        {
            const auto decoded = decode(bytes.subspan(wfaw::state8::size));
           #if WFAW_LIFECYCLE_TELEMETRY
            if (!decoded)
            {
                rejectRestore(wfaw::lifecycle::Restore::rejectedTrailer, size);
                return;
            }
            outcome = bytes.size() == wfaw::state8::size + trailerSize ? wfaw::lifecycle::Restore::current
                                                                      : wfaw::lifecycle::Restore::legacyTrailer;
           #else
            if (!decoded) return;
           #endif
            preferences = *decoded;
            bytes = bytes.first(wfaw::state8::size);
        }
       #endif
        const auto restored = wfaw::state8::decode(bytes);
       #if WFAW_LIFECYCLE_TELEMETRY
        if (!restored)
        {
            rejectRestore(wfaw::lifecycle::Restore::rejectedEq, size);
            return;
        }
       #else
        if (!restored)
            return;
       #endif

        learning.cancel();
        bool bypassChanged = false, gainChanged = false, autoChanged = false;
        {
            const std::lock_guard lock(stateMutex);
            stateEpoch.fetch_add(1);
           #if WFAW_DELAYED_DIAGNOSTIC
            #if WFAW_SATURATION_DIAGNOSTIC
            saturationControls.restore(preferences);
            #else
            diagnosticControls.store(preferences.packed(), std::memory_order_relaxed);
            #endif
           #endif
            auditionControl.requests.invalidate();
            if (trace.isRecording())
                trace.record({"state.restore-begin", "Processor.setStateInformation", -1,
                              static_cast<std::int64_t>(stateEpoch.load()), size});
            bypassChanged = bypass->get() != restored->eq.bypass;
            setPhysical(*bypass, restored->eq.bypass);
            const auto previousGain = outputGain->get();
            setPhysical(*outputGain, restored->outputGainDb);
            gainChanged = outputGain->get() != previousGain;
            autoChanged = autoGain->get() != restored->autoGain;
            setPhysical(*autoGain, restored->autoGain);
            for (std::size_t index = 0; index < bands.size(); ++index)
            {
                const auto& band = bands[index];
                const auto& value = restored->eq.bands[index];
                setPhysical(*band.present, value.present);
                setPhysical(*band.enabled, value.enabled);
                setPhysical(*band.shape, static_cast<int>(value.spec.shape));
                setPhysical(*band.frequency, value.spec.frequencyHz);
                setPhysical(*band.gain, value.spec.gainDb);
                setPhysical(*band.q, value.spec.q);
                setPhysical(*band.placement, static_cast<int>(value.placement));
                setPhysical(*band.dynamicEnabled, value.dynamics.enabled);
                setPhysical(*band.dynamicRange, value.dynamics.rangeDb);
                setPhysical(*band.dynamicThreshold, value.dynamics.thresholdDb);
                setPhysical(*band.dynamicAttack, value.dynamics.attackMs);
                setPhysical(*band.dynamicRelease, value.dynamics.releaseMs);
                setPhysical(*band.detectorSource, static_cast<int>(value.detectorSource));
                setPhysical(*band.thresholdDirection, static_cast<int>(value.dynamics.direction));
            }
            const auto revision = restoreRevision.fetch_add(1) + 1;
            restoredGain.write({wfaw::gain::audibleBands(readParameters().eq, 384000),
                                restored->held, revision, 384000});
            responses.invalidate();
            stateEpoch.fetch_add(1);
           #if WFAW_LIFECYCLE_TELEMETRY
            recordRestore(outcome, size, preferences.settings.level);
           #endif
            if (trace.isRecording())
                trace.record({"state.restore-published", "Processor.setStateInformation", -1,
                              static_cast<std::int64_t>(stateEpoch.load()),
                              static_cast<std::int64_t>(restoreRevision.load())});
        }
        // The VST3 controller resyncs all values in setComponentState.
        // Refresh the attached editor control after publication, outside the lock.
        if (bypassChanged)
            bypass->sendValueChangedMessageToListeners(bypass->get() ? 1.0f : 0.0f);
        if (gainChanged)
            outputGain->sendValueChangedMessageToListeners(outputGain->convertTo0to1(outputGain->get()));
        if (autoChanged)
            autoGain->sendValueChangedMessageToListeners(autoGain->get() ? 1.0f : 0.0f);
    }

private:
   #if WFAW_LIFECYCLE_TELEMETRY
    // Sampled at call boundaries. Request and active are separate observations.
    wfaw::lifecycle::Preparation describePreparation(double sampleRate, int maximumBlock) const
    {
        wfaw::lifecycle::Preparation result;
        result.sampleRate = sampleRate;
        result.maximumBlock = maximumBlock;
        result.channels = static_cast<unsigned>(getTotalNumOutputChannels());
        const auto settings = saturationControls.read();
        result.requestedKnown = settings.has_value();
        if (settings) result.requested = settings->preferences.settings.level;
        result.active = diagnosticActive.load(std::memory_order_relaxed);
        result.doublePrecision = isUsingDoublePrecision();
        result.offline = isNonRealtime();
        return result;
    }

    void recordRestore(wfaw::lifecycle::Restore result, int size, std::optional<unsigned> committedRequest = {})
    {
        wfaw::lifecycle::Restoration restoration;
        restoration.result = result;
        restoration.bytes = size > 0 ? static_cast<std::size_t>(size) : 0;
        restoration.requestedKnown = committedRequest.has_value();
        if (committedRequest) restoration.requested = *committedRequest;
        else if (const auto controls = saturationControls.read())
        {
            restoration.requested = controls->preferences.settings.level;
            restoration.requestedKnown = true;
        }
        restoration.active = diagnosticActive.load(std::memory_order_relaxed);
        lifecycleRecorder.restored(restoration);
    }

    void rejectRestore(wfaw::lifecycle::Restore result, int size)
    {
        recordRestore(result, size);
    }

   #endif
   #if WFAW_DELAYED_DIAGNOSTIC
    #if WFAW_SATURATION_DIAGNOSTIC
    void resetSaturationHistories() noexcept
    {
        diagnosticFloat.reset();
        diagnosticDouble.reset();
       #if WFAW_SATURATION_CANDIDATES
        if (diagnosticPrecision)
            diagnosticActive.store(diagnosticPrecision == 2 ? diagnosticDouble.activeLevel() : diagnosticFloat.activeLevel(),
                                   std::memory_order_relaxed);
        saturationControls.switching.store(false);
       #endif
        diagnosticAuditionToken = 0;
        diagnosticPrecision = 0;
    }
    #else
    wfaw::diagnostic::Settings diagnosticSettings() const noexcept
    {
        return wfaw::diagnostic::Settings::unpack(diagnosticControls.load(std::memory_order_relaxed));
    }
    #endif

    template<class Sample>
    auto& diagnosticPath() noexcept
    {
        if constexpr (std::is_same_v<Sample, float>) return diagnosticFloat;
        else return diagnosticDouble;
    }

    void resetDiagnostic() noexcept
    {
        #if WFAW_SATURATION_DIAGNOSTIC
        auto settings = saturationControls.read().value_or(lastAudio.diagnostic);
        settings.preferences.held = saturationControls.heldFor(settings.restore, settings.preferences.held);
        #else
        const auto settings = diagnosticSettings();
        #endif
        diagnosticFloat.prepare(diagnosticRate, settings);
        diagnosticDouble.prepare(diagnosticRate, settings);
        diagnosticActive.store(diagnosticFloat.activeLevel(), std::memory_order_relaxed);
        #if WFAW_SATURATION_DIAGNOSTIC
        saturationControls.switching.store(false);
        saturationControls.prepared(settings.ticket);
        #endif
        diagnosticAuditionToken = 0;
        diagnosticPrecision = 0;
    }

    template<class Sample>
    auto& selectDiagnosticPath() noexcept
    {
        constexpr unsigned precision = std::is_same_v<Sample, float> ? 1 : 2;
        if (diagnosticPrecision != 0 && diagnosticPrecision != precision)
        {
           #if WFAW_SATURATION_DIAGNOSTIC
           #if WFAW_LIFECYCLE_TELEMETRY
            lifecycleRecorder.precisionSwitched();
           #endif
            resetSaturationHistories();
            // Reapply the latest controls to the newly selected precision.
            if (const auto controls = saturationControls.read())
            {
                auto selected = *controls;
                selected.preferences.held = saturationControls.heldFor(selected.restore, selected.preferences.held);
                diagnosticPath<Sample>().select(selected);
                diagnosticPath<Sample>().restoreHeld(selected.preferences.held);
            }
           #else
            resetDiagnostic();
           #endif
        }
        diagnosticPrecision = precision;
        return diagnosticPath<Sample>();
    }

    template<class Sample>
    void delayHostBypass(juce::AudioBuffer<Sample>& hostBuffer) noexcept
    {
       #if WFAW_LIFECYCLE_TELEMETRY
        if (!prepared || hostBuffer.getNumChannels() < int(preparedChannels) || !hostBuffer.getNumSamples())
        {
            if (!prepared) lifecycleRecorder.unpreparedBlock();
            return;
        }
       #else
        if (!prepared || hostBuffer.getNumChannels() < int(preparedChannels) || !hostBuffer.getNumSamples()) return;
       #endif
        const juce::ScopedNoDenormals noDenormals;
        auto main = getBusBuffer(hostBuffer, false, 0);
        auto& path = selectDiagnosticPath<Sample>();
       #if WFAW_SATURATION_DIAGNOSTIC
        if (const auto controls = saturationControls.read()) path.select(*controls);
       #endif
        path.resetAudition();
        diagnosticAuditionToken = 0;
        path.bypass(main.getArrayOfWritePointers(), preparedChannels, unsigned(main.getNumSamples()));
       #if WFAW_SATURATION_DIAGNOSTIC
       #if WFAW_SATURATION_CANDIDATES
        diagnosticActive.store(path.activeLevel(), std::memory_order_relaxed);
       #endif
        path.publish(saturationControls);
       #endif
    }
   #endif

    void hostBypass() noexcept
    {
        // The validated main-in and main-out layouts match on the shared buffer.
        // Leaving those samples dry also leaves the auxiliary channels intact.
        learning.cancel();
        revokeMonitoring(true);
        sidechainTap.invalidate();
        responses.invalidate();
    }

    void publishAuxChannels(unsigned channels) noexcept
    {
        if (auxChannels.exchange(channels) == channels) return;
        sidechainTap.invalidate();
        if (const auto ticket = learning.current(); ticket
            && bands[learn::Capture::slot(ticket)].detectorSource->getIndex() == 1)
            learning.cancel(ticket);
        if (const auto request = auditionControl.requests.read(); request
            && (auditionControl.externalToken.load(std::memory_order_acquire) == request->token
                || (request->slot && bands[*request->slot].detectorSource->getIndex() == 1)))
            auditionControl.requests.invalidateIfCurrent(request->token);
        responses.invalidate();
    }

    void parameterValueChanged(int index, float value) override
    {
        if (index >= bands.front().detectorSource->getParameterIndex()
            && index <= bands.back().thresholdDirection->getParameterIndex())
            responses.invalidate();
        if (index == bypass->getParameterIndex())
        {
            if (value >= 0.5f)
            {
                learning.cancel();
                auditionControl.suspendForBypass();
            }
            return;
        }
        if (const auto ticket = learning.current())
        {
            const auto& band = bands[learn::Capture::slot(ticket)];
            for (const auto* parameter : band.learningParameters())
                if (parameter->getParameterIndex() == index
                    && (parameter != band.dynamicRange || value == band.dynamicRange->convertTo0to1(0.f)))
                {
                    learning.cancel(ticket);
                    break;
                }
        }
        if (const auto request = auditionControl.requests.read(); request && request->slot)
        {
            const auto& band = bands[*request->slot];
            const auto is = [index](const auto* p) { return index == p->getParameterIndex(); };
            const bool external = band.detectorSource->getIndex() == 1;
            if ((is(band.present) && value < 0.5f) || is(band.detectorSource)
                || (external && (is(band.placement) || is(band.shape) || is(band.dynamicEnabled) || is(band.enabled)
                    || (is(band.dynamicRange) && value == band.dynamicRange->convertTo0to1(0.f)))))
                auditionControl.requests.invalidateIfCurrent(request->token);
        }
    }

    void parameterGestureChanged(int, bool) override {}

    // Only stopped lifecycle calls and the audio callback may touch the filters.
    void revokeMonitoring(bool forBypass = false) noexcept
    {
        if (forBypass)
        {
            if (auditionControl.requests.read()) auditionControl.suspendForBypass();
        }
        else auditionControl.requests.invalidate();
        auditionControl.audibleToken.store(0, std::memory_order_release);
        auditionControl.externalToken.store(0, std::memory_order_release);
        monitorFloat.forceDry();
        monitorDouble.forceDry();
    }

    struct BandParameters
    {
        juce::AudioParameterBool* present{};
        juce::AudioParameterBool* enabled{};
        juce::AudioParameterChoice* shape{};
        juce::AudioParameterFloat* frequency{};
        juce::AudioParameterFloat* gain{};
        juce::AudioParameterFloat* q{};
        juce::AudioParameterChoice* placement{};
        juce::AudioParameterBool* dynamicEnabled{};
        juce::AudioParameterFloat* dynamicRange{};
        juce::AudioParameterFloat* dynamicThreshold{};
        juce::AudioParameterFloat* dynamicAttack{};
        juce::AudioParameterFloat* dynamicRelease{};
        juce::AudioParameterChoice* detectorSource{};
        juce::AudioParameterChoice* thresholdDirection{};

        auto learningParameters() const noexcept -> std::array<juce::RangedAudioParameter*, 11>
        {
            return {present, enabled, shape, frequency, q, placement, dynamicEnabled, dynamicThreshold, dynamicRange,
                    detectorSource, thresholdDirection};
        }
    };

    template <typename Parameter, typename... Args>
    Parameter* add(juce::ParameterID id, Args&&... args)
    {
        auto parameter = std::make_unique<Parameter>(std::move(id), std::forward<Args>(args)...);
        auto* result = parameter.get();
        addParameter(parameter.release());
        return result;
    }

    static void setPhysical(juce::RangedAudioParameter& parameter, double value)
    {
        parameter.setValue(parameter.convertTo0to1(static_cast<float>(value)));
    }

    wfaw::state::Targets readParameters() const noexcept
    {
        wfaw::state::Targets targets;
        targets.eq.bypass = bypass->get();
        targets.outputGainDb = outputGain->get();
        targets.autoGain = autoGain->get();
        for (std::size_t index = 0; index < bands.size(); ++index)
        {
            const auto& band = bands[index];
            targets.eq.bands[index] = { band.present->get(), band.enabled->get(),
                { static_cast<wfaw::dsp::FilterShape>(band.shape->getIndex()),
                  band.frequency->get(), band.gain->get(), band.q->get() },
                static_cast<wfaw::routing::Placement>(band.placement->getIndex()),
                { band.dynamicEnabled->get(), band.dynamicRange->get(), band.dynamicThreshold->get(),
                  band.dynamicAttack->get(), band.dynamicRelease->get(),
                  static_cast<wfaw::dsp::ThresholdDirection>(band.thresholdDirection->getIndex()) },
                static_cast<wfaw::dsp::DetectorSource>(band.detectorSource->getIndex()) };
        }
        return targets;
    }

    struct AudioTargets
    {
        wfaw::state::Targets targets;
        std::uint64_t revision{};
       #if WFAW_DELAYED_DIAGNOSTIC
        #if WFAW_SATURATION_DIAGNOSTIC
        wfaw::saturation_diagnostic::Control diagnostic;
        #else
        wfaw::diagnostic::Settings diagnostic;
        #endif
       #endif
    };

    wfaw::state::HeldCorrection heldForSave(const wfaw::state::Targets& targets, std::uint64_t revision) const noexcept
    {
        if (!targets.autoGain) return {};
        if (const auto accepted = automatic.saved(targets.eq, revision)) return *accepted;
        if (automatic.hasAppliedRestore(revision)) return {};
        const auto restored = restoredGain.read();
        if (restored && restored->restoreRevision == revision
            && restored->response == wfaw::gain::audibleBands(targets.eq, restored->rate))
            return restored->held;
        return {};
    }

    std::optional<AudioTargets> readAudioTargets(bool audioOwner = false) const noexcept
    {
        // The JUCE parameter values are atomic. The epoch rejects a single read
        // interrupted by a preset restore. The callback keeps its last targets.
        const auto before = stateEpoch.load();
        if ((before & 1u) != 0)
            return std::nullopt;
        AudioTargets snapshot{readParameters(), restoreRevision.load()};
       #if WFAW_DELAYED_DIAGNOSTIC
        #if WFAW_SATURATION_DIAGNOSTIC
        const auto controls = saturationControls.read();
        if (!controls) return std::nullopt;
        snapshot.diagnostic = *controls;
        #else
        snapshot.diagnostic = diagnosticSettings();
        #endif
       #endif
        if (audioOwner && automatic.needsRestore(snapshot.revision))
            snapshot.targets.held = heldForSave(snapshot.targets, snapshot.revision);
        std::atomic_thread_fence(std::memory_order_seq_cst);
        if (stateEpoch.load() != before || !wfaw::gain::OutputGain::validDb(snapshot.targets.outputGainDb))
            return std::nullopt;
        return snapshot;
    }

    std::optional<wfaw::ui::EditorSnapshot> editorSnapshot() noexcept
    {
        const auto revision = stateEpoch.load();
        const auto targets = readAudioTargets();
        const auto rate = displaySampleRate.load();
        const auto restored = restoreRevision.load();
        const bool current = targets && stateEpoch.load() == revision;
        if (trace.isRecording())
            trace.record({current ? "snapshot.accepted" : "snapshot.rejected", "Processor.editorSnapshot", -1,
                          static_cast<std::int64_t>(revision), static_cast<std::int64_t>(restored),
                          static_cast<double>(stateEpoch.load()), rate, targets.has_value() ? 1.0 : 0.0});
        if (!current)
            return std::nullopt;
        return wfaw::ui::EditorSnapshot{targets->targets.eq, rate, restored, targets->targets.outputGainDb,
                                        targets->targets.autoGain, automatic.view(),
                                        getTotalNumOutputChannels() == 1 ? 1u : 2u, auxChannels.load()};
    }

    bool applyEditorEdits(std::span<wfaw::ui::ParameterEdit> edits, std::uint64_t revision)
    {
        {
            const std::lock_guard lock(stateMutex);
            const auto actualRevision = restoreRevision.load();
            if (actualRevision != revision)
            {
                trace.record({"edits.restore-conflict", "Processor.applyEditorEdits", -1,
                              static_cast<std::int64_t>(revision), static_cast<std::int64_t>(actualRevision)});
                return false;
            }

            for (const auto& edit : edits)
            {
                const auto observed = edit.parameter->getValue();
                if (!wfaw::ui::matchesEditInput(edit, observed))
                {
                    trace.record({"parameter.conflict", "Processor.applyEditorEdits", edit.parameter->getParameterIndex(),
                                  0, 0, edit.before, observed, edit.after});
                    return false;
                }
            }

            stateEpoch.fetch_add(1);
            for (auto& edit : edits)
            {
                trace.record({"parameter.commit-request", "Processor.applyEditorEdits", edit.parameter->getParameterIndex(),
                              0, 0, edit.before, edit.after});
                edit.parameter->setValue(edit.after);
                edit.after = edit.parameter->getValue();
                trace.record({"parameter.applied", "Processor.applyEditorEdits", edit.parameter->getParameterIndex(),
                              0, 0, edit.after});
            }
            stateEpoch.fetch_add(1);
        }
        for (const auto& edit : edits)
        {
            const auto observed = edit.parameter->getValue();
            const auto graph = !edit.recentGraphValues.empty();
            if (trace.isRecording())
                trace.record({"parameter.before-notify", "Processor.applyEditorEdits", edit.parameter->getParameterIndex(),
                              0, 0, edit.after, observed});
            if (graph && !wfaw::ui::matchesParameterValue(*edit.parameter, edit.after, observed)
                && !wfaw::ui::matchesEditInput(edit, observed))
            {
                trace.record({"parameter.notify-conflict", "Processor.applyEditorEdits", edit.parameter->getParameterIndex(),
                              0, 0, edit.after, observed});
                continue;
            }
            edit.parameter->sendValueChangedMessageToListeners(graph ? edit.after : observed);
            if (trace.isRecording())
                trace.record({"parameter.after-notify", "Processor.applyEditorEdits", edit.parameter->getParameterIndex(),
                              0, 0, edit.after, edit.parameter->getValue()});
        }
        return true;
    }

    template <typename Sample>
    void process(juce::AudioBuffer<Sample>& hostBuffer) noexcept
    {
       #if WFAW_LIFECYCLE_TELEMETRY
        if (!prepared || hostBuffer.getNumChannels() < static_cast<int>(preparedChannels))
        {
            if (!prepared) lifecycleRecorder.unpreparedBlock();
            return;
        }
       #else
        if (!prepared || hostBuffer.getNumChannels() < static_cast<int>(preparedChannels)) return;
       #endif
       #if WFAW_DELAYED_DIAGNOSTIC
        const juce::ScopedNoDenormals noDenormals;
        auto& path = selectDiagnosticPath<Sample>();
       #endif
        auto buffer = getBusBuffer(hostBuffer, false, 0);
        wfaw::dsp::SidechainInput<Sample> sidechain;
        const auto available = getChannelCountOfBus(true, 1);
        if ((available == 1 || available == 2) && hostBuffer.getNumChannels() >= buffer.getNumChannels() + available)
        {
            const auto auxiliary = getBusBuffer(hostBuffer, true, 1);
            sidechain = {auxiliary.getReadPointer(0), available == 2 ? auxiliary.getReadPointer(1) : nullptr};
        }
       #if WFAW_SATURATION_DIAGNOSTIC
        bool saturationInputChanged = sidechain.channels() != auxChannels.load(std::memory_order_relaxed);
       #endif
        publishAuxChannels(sidechain.channels());
        const auto responseEpoch = responses.generation();
        const auto next = readAudioTargets(true);
        if (next)
        {
           #if WFAW_SATURATION_DIAGNOSTIC
            saturationInputChanged |= lastAudio.revision != next->revision || lastAudio.targets.autoGain != next->targets.autoGain;
           #endif
            lastAudio = *next;
            const auto& current = engine.targets();
            const auto& targets = next->targets;
            if (targets.eq.bypass != current.bypass
                || !std::equal(targets.eq.bands.begin(), targets.eq.bands.end(), current.bands.begin(), wfaw::dsp::sameTarget))
            {
                engine.setTargets(targets.eq);
               #if WFAW_SATURATION_DIAGNOSTIC
                saturationInputChanged = true;
               #endif
            }
            trim.setTarget(targets.outputGainDb);
        }
       #if WFAW_DELAYED_DIAGNOSTIC
        path.select(lastAudio.diagnostic);
       #endif
       #if WFAW_LIFECYCLE_TELEMETRY
        if (isNonRealtime() && lastAudio.diagnostic.preferences.settings.level != path.activeLevel())
            lifecycleRecorder.offlinePendingBlock();
       #endif
        const auto channels = static_cast<unsigned>(buffer.getNumChannels());
        const auto frames = static_cast<std::size_t>(buffer.getNumSamples());
        const auto offline = isNonRealtime();
        if (!offline && sidechain.channels() && (sidechainTap.captureTicket() & 1))
        {
            const Sample* input[]{sidechain.left, sidechain.right};
            sidechainTap.captureInput(input, sidechain.channels(), frames, displaySampleRate.load(std::memory_order_relaxed));
        }
        bool transportChanged = false, responseDiscontinuity = false, responseStopped = false;
        const auto readingResponse = responses.hasReader() && !offline;
        const auto learningTicket = learning.current();
        if ((lastAudio.targets.autoGain && !offline) || readingResponse || learningTicket)
            if (auto* head = getPlayHead())
                if (const auto position = head->getPosition())
                {
                    const auto playing = position->getIsPlaying();
                    if (lastAudio.targets.autoGain)
                    {
                        transportChanged = transportPlaying && *transportPlaying != playing;
                        transportPlaying = playing;
                    }
                    if (readingResponse || learningTicket)
                    {
                        responseStopped = !playing;
                        const auto sample = position->getTimeInSamples();
                        responseDiscontinuity = playing && sample && responsePosition && *sample != *responsePosition;
                        responsePosition.reset();
                        if (playing && sample && *sample <= std::numeric_limits<std::int64_t>::max()
                                                             - static_cast<std::int64_t>(frames))
                            responsePosition = *sample + static_cast<std::int64_t>(frames);
                    }
                }
        if (!readingResponse && !learningTicket)
            responsePosition.reset();
        automatic.update(lastAudio.targets, lastAudio.revision, offline, transportChanged,
                         buffer.getArrayOfReadPointers(), channels, frames);
        constexpr auto precision = std::is_same_v<Sample, float> ? 1u : 2u;
        if (precisionInUse != 0 && precisionInUse != precision)
        {
            learning.cancel(learningTicket);
            revokeMonitoring();
            responseDiscontinuity = true;
        }
        precisionInUse = precision;

        auto& monitor = [&]() -> auto&
        {
            if constexpr (std::is_same_v<Sample, float>) return monitorFloat;
            else return monitorDouble;
        }();
        const auto request = auditionControl.requests.read();
        const bool canMonitor = monitorsReady && channels == preparedChannels && !offline && !bypass->get()
            && (!next || !next->targets.eq.bypass);
        if (!canMonitor && request && request->armed)
        {
            if (bypass->get()) auditionControl.suspendForBypass();
            else auditionControl.requests.invalidateIfCurrent(request->token);
        }

        const bool current = canMonitor && next && request
            && request->token == auditionControl.requests.currentToken();
       #if WFAW_DELAYED_DIAGNOSTIC
        if (!current || (request->armed && diagnosticAuditionToken != request->token))
        {
            path.resetAudition();
            diagnosticAuditionToken = current ? request->token : 0;
        }
       #endif
        if (!current)
            monitor.forceDry();
        else if (request->armed && request->slot)
        {
            const auto& band = next->targets.eq.bands[*request->slot];
            const bool external = wfaw::dsp::active(band) && wfaw::dsp::dynamicShape(band.spec.shape)
                && band.dynamics.enabled && band.dynamics.rangeDb != 0.
                && band.detectorSource == wfaw::dsp::DetectorSource::external;
            if (monitor.active() && monitor.external() != external) monitor.forceDry();
            const auto q = band.spec.shape == wfaw::dsp::FilterShape::bell ? band.spec.q : 1.0;
            const bool accepted = band.present && wfaw::dsp::validSpec(band.spec)
                && (external
                    ? monitor.setExternalTarget(sidechain.channels(), channels, band.spec.frequencyHz, q, band.placement)
                    : monitor.setTarget(true, band.spec.frequencyHz, q, band.placement));
            if (!accepted)
            {
                // A failed external hold stays silent as a monitor request. Bus
                // topology changes revoke the token and require a new hold.
                if (!external) auditionControl.requests.invalidateIfCurrent(request->token);
                monitor.forceDry();
            }
        }
        else if (monitor.active())
            monitor.setTarget(false);
        auditionControl.externalToken.store(current && monitor.active() && monitor.external() ? request->token : 0,
                                             std::memory_order_release);

        // A monitor fade can replace the normal output even when the request has
        // just ended. The EQ still processes raw input and keeps its histories warm.
        const bool publishResponse = readingResponse && next && channels == preparedChannels
            && !responseDiscontinuity && !responseStopped && !monitor.active();
        if (readingResponse && !publishResponse)
            responses.invalidate();
        const auto& eq = lastAudio.targets.eq;
        if (learningTicket && (offline || eq.bypass || responseDiscontinuity
            || !learn::eligible(eq.bands[learn::Capture::slot(learningTicket)], channels, sidechain.channels())))
            learning.cancel(learningTicket);
        auto* capture = learningTicket && next && !responseStopped && learning.current() == learningTicket
            && learning.beginBlock(learningTicket, displaySampleRate.load()) ? &learning : nullptr;
        if (current && request->token != auditionControl.requests.currentToken()) monitor.forceDry();
       #if WFAW_SATURATION_DIAGNOSTIC
        const auto missingDetector = !sidechain.channels()
            && std::any_of(eq.bands.begin(), eq.bands.end(), [](const auto& band)
            {
                return wfaw::dsp::active(band) && band.dynamics.enabled && band.dynamics.rangeDb != 0.
                    && band.detectorSource == wfaw::dsp::DetectorSource::external;
            });
        path.startBlock(offline, monitor.active(), missingDetector, eq.bypass,
                        saturationInputChanged, getPlayHead(), frames);
       #endif
        auto* data = buffer.getArrayOfWritePointers();
        const auto result = monitor.run(data, channels, frames, [&]() noexcept
        {
           #if WFAW_SATURATION_CANDIDATES
            path.meters.begin(tap,saturationControls.saturationTap,channels,offline);
           #else
            tap.beginBlock(buffer.getArrayOfReadPointers(), channels, frames, !offline);
           #endif
           #if WFAW_DELAYED_DIAGNOSTIC
            responses.process(engine, data, channels, frames, trim, automatic.stage, responseEpoch, publishResponse,
                              capture, sidechain,
                              [&path](auto dry, auto equalized, unsigned count, double correction, double output, double wet
                                     #if WFAW_SATURATION_DIAGNOSTIC
                                     , bool valid
                                     #endif
                                     ) noexcept
                              {
                                 #if WFAW_SATURATION_DIAGNOSTIC
                                  return path.process(dry, equalized, count, correction, output, wet, valid);
                                 #else
                                  return path.process(dry, equalized, count, correction, output, wet);
                                 #endif
                              });
            diagnosticActive.store(path.activeLevel(), std::memory_order_relaxed);
           #if WFAW_SATURATION_DIAGNOSTIC
            path.publish(saturationControls);
           #endif
           #else
            responses.process(engine, data, channels, frames, trim, automatic.stage, responseEpoch, publishResponse, capture, sidechain);
           #endif
           #if WFAW_SATURATION_CANDIDATES
            path.meters.flush();
           #else
            tap.endBlock(buffer.getArrayOfReadPointers(), channels, frames);
           #endif
            if (monitor.active() && monitor.external()
                && request->token != auditionControl.requests.currentToken())
                monitor.forceDry();
        }, sidechain
       #if WFAW_DELAYED_DIAGNOSTIC
        , [&path](auto frame) noexcept { return path.alignAudition(frame); }
       #endif
        );
        using Result = typename wfaw::audition::Monitor<Sample>::Result;
        if (request && (result == Result::oversized || result == Result::invalid))
            auditionControl.requests.invalidateIfCurrent(request->token);
        if (frames != 0 || !monitor.active())
            auditionControl.audibleToken.store(request && monitor.active() && result == Result::audition
                ? request->token : 0, std::memory_order_release);
    }

    juce::AudioParameterBool* bypass = nullptr;
    juce::AudioParameterFloat* outputGain = nullptr;
    juce::AudioParameterBool* autoGain = nullptr;
    std::array<BandParameters, wfaw::dsp::bandCount> bands{};
    static_assert(std::atomic<float>::is_always_lock_free && std::atomic<std::uint64_t>::is_always_lock_free);
    std::atomic<std::uint64_t> stateEpoch{0};
    std::atomic<std::uint64_t> restoreRevision{0};
    static_assert(std::atomic<double>::is_always_lock_free);
    std::atomic<double> displaySampleRate{0.0};
    std::atomic<unsigned> auxChannels{0};
    std::mutex stateMutex;
    wfaw::ui::DragTrace trace;
    wfaw::dsp::EqEngine engine;
    wfaw::gain::OutputGain trim;
    wfaw::gain::AutoGainRuntime automatic;
    wfaw::gain::GainPublication<wfaw::gain::AcceptedGain> restoredGain;
    AudioTargets lastAudio;
    std::optional<bool> transportPlaying;
    std::optional<std::int64_t> responsePosition;
    wfaw::telemetry::ResponseStream responses;
    wfaw::learn::Capture learning;
    wfaw::analysis::TapRing<> tap;
    wfaw::analysis::TapRing<> sidechainTap;
    std::atomic_bool workerClaim{false};
    std::atomic_bool sidechainWorkerClaim{false};
    // Editor preference only. Never read by audio or serialized into project state.
    std::atomic<unsigned> analyzerPreference{2};
    wfaw::ui::GainRange graphRangePreference{wfaw::ui::defaultGainRange};
    wfaw::audition::Control auditionControl;
    wfaw::audition::Monitor<float> monitorFloat;
    wfaw::audition::Monitor<double> monitorDouble;
    unsigned precisionInUse = 0, preparedChannels = 0;
    bool monitorsReady = false;
    bool prepared = false;
   #if WFAW_DELAYED_DIAGNOSTIC
    static_assert(std::atomic<unsigned>::is_always_lock_free);
    std::atomic<unsigned> diagnosticActive{0};
    #if WFAW_SATURATION_DIAGNOSTIC
    wfaw::saturation_diagnostic::Port saturationControls;
   #if WFAW_LIFECYCLE_TELEMETRY
    wfaw::lifecycle::Recorder lifecycleRecorder;
   #endif
    wfaw::saturation_diagnostic::RenderPath<float> diagnosticFloat;
    wfaw::saturation_diagnostic::RenderPath<double> diagnosticDouble;
    #else
    std::atomic<unsigned> diagnosticControls{wfaw::diagnostic::Settings{}.packed()};
    wfaw::diagnostic::RenderPath<float> diagnosticFloat;
    wfaw::diagnostic::RenderPath<double> diagnosticDouble;
    #endif
    double diagnosticRate{48000.};
    std::uint64_t diagnosticAuditionToken{};
    unsigned diagnosticPrecision{};
   #endif
};
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new EqProcessor; }
