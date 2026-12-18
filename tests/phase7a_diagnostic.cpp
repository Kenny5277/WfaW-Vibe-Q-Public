#include "SaturationPresets.h"
#include "ThresholdState.h"
#if WFAW_SATURATION_CANDIDATES
 #include "RegionGraph.h"
 #include "SaturationStrip.h"
 #include "DesignLab.h"
 #if WFAW_DESIGN_LAB
  #include "ParameterMapping.h"
  #include "EqEditor.h"
  #include "CreativeEditor.h"
 #endif
 #include <complex>
#endif
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <new>

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter();

namespace {
thread_local bool watching{};
thread_local unsigned allocations{};
}

void* operator new(std::size_t count)
{
    if (watching) ++allocations;
    if (auto* p = std::malloc(std::max(count, std::size_t(1)))) return p;
    throw std::bad_alloc{};
}
void* operator new[](std::size_t count) { return ::operator new(count); }
void operator delete(void* pointer) noexcept { std::free(pointer); }
void operator delete[](void* pointer) noexcept { std::free(pointer); }
void operator delete(void* pointer, std::size_t) noexcept { std::free(pointer); }
void operator delete[](void* pointer, std::size_t) noexcept { std::free(pointer); }

namespace {
using namespace wfaw::saturation_diagnostic;
struct EditorCloser
{
    juce::AudioProcessor* processor;
    void operator()(juce::AudioProcessorEditor* editor) const
    {
        processor->editorBeingDeleted(editor);
        delete editor;
    }
};
using OwnedEditor = std::unique_ptr<juce::AudioProcessorEditor, EditorCloser>;

constexpr auto phase8Bytes = wfaw::state8::size;

bool configure(juce::AudioProcessor& plugin, const Preferences& desired)
{
    juce::MemoryBlock state;
    plugin.getStateInformation(state);
    if (state.getSize() != phase8Bytes + trailerSize) return false;
    const auto trailer = encode(desired);
    std::memcpy(static_cast<std::uint8_t*>(state.getData()) + phase8Bytes, trailer.data(), trailer.size());
    plugin.setStateInformation(state.getData(), int(state.getSize()));
    return true;
}

template<class T>
bool verify(unsigned level, int channels, wfaw::saturation::Model model = wfaw::saturation::Model::plate)
{
    std::unique_ptr<juce::AudioProcessor> instance(createPluginFilter());
    auto& plugin = *instance;
    if (plugin.getName() != product || plugin.getParameters().size() != 339
        || plugin.getLatencySamples() != int(latency)) return false;
    auto layout = plugin.getBusesLayout();
    layout.inputBuses.set(0, channels == 1 ? juce::AudioChannelSet::mono() : juce::AudioChannelSet::stereo());
    layout.inputBuses.set(1, juce::AudioChannelSet::stereo());
    layout.outputBuses.set(0, layout.inputBuses[0]);
    if (!plugin.setBusesLayout(layout)) return false;
    plugin.setProcessingPrecision(std::is_same_v<T, double>
        ? juce::AudioProcessor::doublePrecision : juce::AudioProcessor::singlePrecision);
    Preferences prefs;
    prefs.settings.level = level;
    prefs.settings.regions[0].enabled = true;
    prefs.settings.regions[0].driveDb = 24;
    prefs.settings.regions[0].model = model;
    if (!configure(plugin, prefs)) return false;
    juce::AudioBuffer<T> audio(channels + 2, 1025);
    juce::MidiBuffer midi;
    std::vector<T> reference(6144);
    T difference{};
    for (bool offline : {false, true})
    {
        plugin.setNonRealtime(offline);
        plugin.setRateAndBufferSizeDetails(48000., 127);
        plugin.prepareToPlay(48000., 127);
        unsigned position{};
        while (position < reference.size())
        {
            const auto count = int(std::min(reference.size() - position, offline ? std::size_t(1 + position % 211) : std::size_t(1025)));
            audio.setSize(channels + 2, count, false, false, true);
            for (int i = 0; i < count; ++i)
            {
                audio.setSample(0, i, T(.35 * std::sin((position + i) * .104)));
                if (channels == 2) audio.setSample(1, i, T(0));
                for (int c = channels; c < channels + 2; ++c) audio.setSample(c, i, T(.72));
            }
            watching = true;
            plugin.processBlock(audio, midi);
            watching = false;
            for (int i = 0; i < count; ++i)
            {
                const auto value = audio.getSample(0, i);
                if (!std::isfinite(value) || (channels == 2 && audio.getSample(1, i) != 0)) return false;
                if (offline && value != reference[position + i]) return false;
                if (!offline) reference[position + i] = value;
                for (int c = channels; c < channels + 2; ++c) if (audio.getSample(c, i) != T(.72)) return false;
                if (position + i > 3000)
                    difference = std::max(difference, std::abs(value - T(.35 * std::sin((position + i - latency) * .104))));
            }
            position += count;
        }
        plugin.releaseResources();
    }

    juce::MemoryBlock saved;
    plugin.getStateInformation(saved);
    if (saved.getSize() != phase8Bytes + trailerSize) return false;
    const auto* bytes = static_cast<const std::uint8_t*>(saved.getData());
    const auto recalled = decode({bytes + phase8Bytes, trailerSize});
    if (!recalled || recalled->settings != prefs.settings || difference < T(.02)) return false;
    static_cast<std::uint8_t*>(saved.getData())[phase8Bytes + tag.size()] = 255;
    plugin.setStateInformation(saved.getData(), int(saved.getSize()));
    juce::MemoryBlock after;
    plugin.getStateInformation(after);
    const auto* afterBytes = static_cast<const std::uint8_t*>(after.getData());
    const auto afterInvalid = decode({afterBytes + phase8Bytes, trailerSize});
    if (!afterInvalid || afterInvalid->settings != prefs.settings) return false;

    plugin.prepareToPlay(48000., 127);
    audio.setSize(channels + 2, 281, false, false, true);
    audio.clear();
    audio.setSample(0, 266, T(.58));
    plugin.processBlock(audio, midi);
    audio.clear();
    audio.setSample(channels, 0, T(.75));
    plugin.processBlockBypassed(audio, midi);
    if (audio.getSample(0, 266 + latency - 281) != T(.58)
        || audio.getSample(channels, 0) != T(.75)) return false;
    plugin.releaseResources();
    return true;
}

bool qualityAndCapture()
{
    const auto storage = std::make_unique<RenderPath<double>>();
    auto& render = *storage;
    Control control;
    control.preferences.settings.regions[0].enabled = true;
    control.preferences.settings.regions[0].model = wfaw::saturation::Model::symmetric;
    control.preferences.settings.regions[0].driveDb = 21;
    render.prepare(48000., control);
    render.startBlock(false, false, false, false, false, nullptr, 127);
    Port port;
    // Settling audio to establish a valid input/output pair.
    const auto run = [&](unsigned first, unsigned end)
    {
        for (auto i = first; i < end; ++i)
        {
            const auto x = .35 * std::sin(i * .12);
            render.process({x, 0.}, {x, 0.}, 1, 1., 1., 1.);
        }
        render.publish(port);
    };
    run(0, 4000);
    control.match = 1;
    render.select(control);
    run(4000, 108000);
    if (port.status() != MatchStatus::matched || port.saved().held < 1.f) return false;
    const auto previous = port.saved().held;
    control.match = 2;
    render.select(control);
    run(108000, 110000);
    control.preferences.settings.level = 5;
    render.select(control);
#if WFAW_SATURATION_CANDIDATES
    run(110000, 110128);
    if (!port.switching.load() || render.activeLevel() != 0 || port.status() != MatchStatus::qualityPending) return false;
    run(110128, 115000);
    if (render.activeLevel() != 5 || port.switching.load() || port.saved().held != previous
        || port.status() == MatchStatus::qualityPending) return false;
    render.reset();
    if (render.activeLevel() != 5) return false;

    // A request made without callbacks is consumed even by a raw bypass block.
    control.preferences.settings.level = 3;
    render.select(control);
    double data[256]{};
    data[0] = .25;
    double* channels[]{data};
    render.bypass(channels, 1, 256);
    render.publish(port);
    if (render.activeLevel() != 3 || data[latency] != .25 || port.saved().held != previous) return false;
    run(115000, 117000);
    if (render.activeLevel() != 3) return false;
    control.preferences.settings.level = 5;
#else
    run(110000, 115000);
    if (render.activeLevel() != 0 || port.saved().held != previous
        || port.status() != MatchStatus::qualityPending) return false;
    render.reset();
    if (render.activeLevel() != 0) return false;
#endif
    render.prepare(48000., control);
    return render.activeLevel() == 5;
}

bool clipboardAndLegacy()
{
    const auto fail = [](const char* stage) { std::cerr << "Settings verification failed at " << stage << '\n'; return false; };
    std::unique_ptr<juce::AudioProcessor> first(createPluginFilter()), second(createPluginFilter()), reference(createPluginFilter());
    juce::MemoryBlock initial, configured, destination, recalledDestination, roundTrip;
    first->getStateInformation(initial);
#if WFAW_SLOT_A || WFAW_SLOT_B
    const auto fresh=decode({static_cast<const std::uint8_t*>(initial.getData())+phase8Bytes,trailerSize});
    if (!fresh) return fail("Slot factory");
    for (const auto& r : fresh->settings.regions)
        if (r.tapeOptions.architecture!=wfaw::tape::Architecture::optimized) return fail("Slot architecture");
#endif
    for (auto* p : first->getParameters())
    {
        const auto* id = dynamic_cast<const juce::AudioProcessorParameterWithID*>(p);
        if (id && id->paramID == "band.01.gainDb") p->setValueNotifyingHost(.67f);
    }
    Preferences prefs;
    prefs.held = 28.125f;
    prefs.settings.level = 5;
    prefs.settings.compensation = true;
    auto& region = prefs.settings.regions[8];
    region = {4321.678f, 4.231f, 23.2f, .732f, wfaw::saturation::Model::tape9,
              wfaw::routing::Placement::side, true};
    region.tapeOptions = {wfaw::tape::Architecture::quadratic, wfaw::tape::Mapping::anchorB};
    prefs.settings.regions[7].model = wfaw::saturation::Model::tape8;
    prefs.settings.regions[7].tapeOptions.architecture = wfaw::tape::Architecture::optimized;
    if (!configure(*first, prefs)) return fail("initial state");
    first->getStateInformation(configured);
    const auto json = clipboard::encodeText(configured);
    if (json.isEmpty()) return fail("Copy");
    const auto parsed = clipboard::decodeText(json);
    if (!parsed) return fail("JSON validation");
    if (*parsed != configured) return fail("JSON round trip");

    juce::UndoManager undo;
    second->getStateInformation(destination);
    // The existing EQ loader maps physical values through normalized float
    // host controls. Compare Undo to that same complete factory-state recall.
    reference->setStateInformation(destination.getData(), int(destination.getSize()));
    reference->getStateInformation(recalledDestination);
    std::vector<float> priorParameters;
    for (auto* parameter : second->getParameters()) priorParameters.push_back(parameter->getValue());
    if (!clipboard::paste(*second, undo, json)) return fail("Paste");
    second->getStateInformation(roundTrip);
    if (roundTrip != configured)
    {
        auto a = static_cast<const std::uint8_t*>(roundTrip.getData());
        auto b = static_cast<const std::uint8_t*>(configured.getData());
        if (roundTrip.getSize() == configured.getSize())
            std::cerr << "First restored byte difference: " << std::distance(a, std::mismatch(a, a + roundTrip.getSize(), b).first) << '\n';
        return fail("restored Paste state");
    }
    if (!clipboard::paste(*second, undo, json)) return fail("repeat Paste");
    const juce::String badInputs[] = {
        json + "x", json.replace("\"version\": 1", "\"version\": 2"),
        json.replace("\"tape9\"", "\"invalid\""), json.replace("28.125", "30.1"),
        json.replace("\"slot\": 8", "\"slot\": 7"),
        json.replace("\"slot\": 8", "\"slot\": 8, \"slot\": 8")
    };
    for (unsigned i = 0; i < std::size(badInputs); ++i)
        if (badInputs[i] == json || clipboard::paste(*second, undo, badInputs[i]))
        {
            std::cerr << "Rejected fixture index " << i << '\n';
            return fail("invalid Paste");
        }
    second->getStateInformation(roundTrip);
    if (roundTrip != configured || !undo.undo()) return fail("atomic rejection or Undo");
    second->getStateInformation(roundTrip);
    if (roundTrip != recalledDestination) return fail("Undo restore");
    for (std::size_t index = 0; index < priorParameters.size(); ++index)
        if (second->getParameters()[int(index)]->getValue() != priorParameters[index]) return fail("Undo host parameter");
    if (!undo.redo()) return fail("Redo");
    second->getStateInformation(roundTrip);
    if (roundTrip != configured) return fail("Redo restore");

    const auto* current = static_cast<const std::uint8_t*>(initial.getData()) + phase8Bytes;
    juce::MemoryBlock legacy(initial.getData(), phase8Bytes);
    std::array<std::uint8_t, legacyTrailerSize> trailer{};
    std::copy_n(current, 8, trailer.begin());
    trailer[4] = 1;
    for (unsigned i = 0; i < wfaw::saturation::regionCount; ++i)
        std::copy_n(current + 8 + 21 * i, 19, trailer.begin() + 8 + 19 * i);
    legacy.append(trailer.data(), trailer.size());
    second->setStateInformation(legacy.getData(), int(legacy.getSize()));
    second->getStateInformation(roundTrip);
    // A v1 trailer never carried an architecture. It must still restore
    // rateAware even though the fresh Slot factory now uses optimized.
    if (!configure(*reference,Preferences{})) return fail("legacy oracle");
    reference->getStateInformation(recalledDestination);
    return roundTrip == recalledDestination || fail("legacy migration");
}

bool captureReasons()
{
    Port port;
    const auto path = std::make_unique<RenderPath<float>>();
    auto control = *port.read();
    path->prepare(48000., control);
    const auto check = [&](bool offline, bool audition, bool missing, bool bypassed, bool edited, MatchStatus expected)
    {
        port.match(0);
        path->select(*port.read());
        path->startBlock(offline, audition, missing, bypassed, edited, nullptr, 128);
        path->publish(port);
        if (port.status() == expected) return true;
        std::cerr << "Match cause expected " << unsigned(expected) << ", got " << unsigned(port.status()) << '\n';
        return false;
    };
    if (!check(true, true, true, true, true, MatchStatus::bypass)
        || !check(false, true, true, false, false, MatchStatus::audition)
        || !check(false, false, true, false, false, MatchStatus::missingDetector)
        || !check(true, false, false, false, false, MatchStatus::offline)
        || !check(false, false, false, false, true, MatchStatus::eqChanged)) return false;
    struct PlayHead final : juce::AudioPlayHead
    {
        juce::Optional<PositionInfo> getPosition() const override { return position; }
        PositionInfo position;
    } playHead;
    playHead.position.setIsPlaying(true);
    playHead.position.setTimeInSamples(1000);
    path->startBlock(false, false, false, false, false, &playHead, 128);
    port.match(0);
    path->select(*port.read());
    playHead.position.setTimeInSamples(2000);
    path->startBlock(false, false, false, false, false, &playHead, 128);
    path->publish(port);
    if (port.status() != MatchStatus::transport) return false;
    port.edit([](auto& s) { s.level = 4; });
    port.match(0);
    path->publish(port);
    if (port.status() != MatchStatus::qualityPending) return false;
    const auto prepared = *port.read();
    port.prepared(prepared.ticket);
    if (port.status() != MatchStatus::idle) return false;
    port.edit([](auto& s) { s.neutral = true; });
    port.match(0);
    path->select(*port.read());
    path->publish(port);
    if (port.status() != MatchStatus::neutral) return false;
    path->startBlock(false, false, false, false, false, nullptr, 256);
    float peak{};
    for (unsigned i = 0; i < 256; ++i)
        peak = std::max(peak, path->process({2., 0.}, {2., 0.}, 1, 1., 1., 1.)[0]);
    path->publish(port);
    if (peak != 2.f || !port.overload()) return false;
#if WFAW_SATURATION_CANDIDATES
    playHead.position.setIsPlaying(false);
    port.edit([](auto& s) { s.neutral = false; s.regions[0].enabled = true; });
    const auto stopped = [&]
    {
        path->select(*port.read());
        path->startBlock(false,false,false,false,false,&playHead,127);
        for (int i=0; i<127; ++i) path->process({}, {}, 2, 1., 1., 1.);
        path->publish(port);
    };
    for (int i=0; i<16; ++i) stopped();
    port.edit([](auto& s) { s.level = 1; });
    port.edit([](auto& s) { s.level = 5; });
    if (path->activeLevel()!=4 || port.saved().settings.level!=5) return false;
    stopped();
    if (!port.switching.load()) return false;
    for (int i=0; i<7; ++i) stopped();
    if (port.switching.load() || path->activeLevel()!=5) return false;
#endif
    return true;
}

#if WFAW_SATURATION_CANDIDATES
juce::Component* findVisualControl(juce::Component& parent, const juce::String& name)
{
    if (parent.getName() == name) return &parent;
    for (auto* child : parent.getChildren())
        if (auto* match = findVisualControl(*child, name)) return match;
    return nullptr;
}

#if WFAW_DESIGN_LAB
bool historyBoundaryChecks()
{
    const auto fail=[](int line){ std::cerr<<"History boundary line "<<line<<'\n'; return false; };
    std::unique_ptr<juce::AudioProcessor> plugin(createPluginFilter());
    const auto save=[&]
    {
        juce::MemoryBlock state;
        plugin->getStateInformation(state);
        return state;
    };
    const auto recall=[&](const juce::MemoryBlock& state)
    {
        plugin->setStateInformation(state.getData(),int(state.getSize()));
    };
    juce::RangedAudioParameter* gain{};
    for (auto* p : plugin->getParameters())
        if (auto* param=dynamic_cast<juce::RangedAudioParameter*>(p))
        {
            const auto id=param->getParameterID();
            if (id=="band.01.present") param->setValueNotifyingHost(1.f);
            if (id=="band.01.shape") param->setValueNotifyingHost(0.f);
            if (id=="band.01.gainDb") gain=param;
        }
    if (!gain) return fail(__LINE__);
    gain->setValueNotifyingHost(gain->convertTo0to1(0.f));
    recall(save());
    const auto base=save();
    const auto json=clipboard::encodeText(base);
    OwnedEditor editor(plugin->createEditorAndMakeActive(),EditorCloser{plugin.get()});
    auto* view=dynamic_cast<wfaw::saturation_diagnostic::Editor*>(editor.get());
    if (!view || json.isEmpty()) return fail(__LINE__);
    auto* back=dynamic_cast<juce::Button*>(view->findChildWithID("shared-undo"));
    auto* ahead=dynamic_cast<juce::Button*>(view->findChildWithID("shared-redo"));
    auto* global=dynamic_cast<Strip*>(findVisualControl(*view,"Global"));
    auto* eqPage=dynamic_cast<juce::Button*>(findVisualControl(*view,"EQ page"));
    wfaw::ui::EqEditor* eq{};
    for (auto* child : view->getChildren())
        if (auto* embedded=dynamic_cast<wfaw::ui::EqEditor*>(child)) eq=embedded;
    if (!eq || !back || !ahead || !global || !eqPage) return fail(__LINE__);
    eqPage->onClick();
    auto* field=dynamic_cast<wfaw::ui::NumericField*>(eq->findChildWithID("overview-gainDb-01"));
    if (!field || !field->isEnabled()) return fail(__LINE__);
    struct Events final : juce::AudioProcessorParameter::Listener
    {
        juce::AudioProcessorParameter& parameter;
        int starts{},ends{};
        explicit Events(juce::AudioProcessorParameter& p):parameter(p){parameter.addListener(this);}
        ~Events() override {parameter.removeListener(this);}
        void parameterValueChanged(int,float) override {}
        void parameterGestureChanged(int,bool start) override {if (start) ++starts; else ++ends;}
    } events(*gain);
    const auto gainIs=[&](float db){return std::abs(gain->convertFrom0to1(gain->getValue())-db)<.001f;};
    const auto inert=[&]
    {
        const auto before=save();
        back->onClick();
        if (save()!=before || back->isEnabled() || ahead->isEnabled()) return false;
        ahead->onClick();
        return save()==before && !back->isEnabled() && !ahead->isEnabled();
    };

    // Finish a pending host gesture before Paste. Undo stops at its captured state.
    field->setValueFromUser(2.);
    field->onBegin();
    field->setValueFromUser(5.,true);
    if (!gainIs(5) || events.starts!=events.ends+1 || !view->pasteSettings(json)
        || !gainIs(0) || events.starts!=events.ends) return fail(__LINE__);
    field->setValueFromUser(8.,true);
    field->onEnd();
    if (!gainIs(0) || view->pasteSettings("invalid")) return fail(__LINE__);
    back->onClick();
    if (!gainIs(5) || back->isEnabled() || !ahead->isEnabled()) return fail(__LINE__);
    const auto prior=save();
    back->onClick();
    if (save()!=prior) return fail(__LINE__);
    ahead->onClick();
    if (!gainIs(0) || !back->isEnabled() || ahead->isEnabled()) return fail(__LINE__);

    // A same-byte host recall invalidates even a matching Paste action.
    recall(save());
    if (!inert()) return fail(__LINE__);
    field->setValueFromUser(3.);
    global->enable.onClick();
    back->onClick();
    if (!back->isEnabled() || !ahead->isEnabled()) return fail(__LINE__);
    recall(base);
    if (!inert()) return fail(__LINE__);
    field->setValueFromUser(3.);
    if (!view->pasteSettings(json)) return fail(__LINE__);
    back->onClick();
    if (!ahead->isEnabled() || !gainIs(3)) return fail(__LINE__);
    recall(save());
    ahead->onClick();
    if (!gainIs(3) || !inert()) return fail(__LINE__);

    // SAT-only presets remain ordinary edits. Full presets start a new boundary.
    field->setValueFromUser(4.);
    const auto satOnly=std::find_if(presets::library.begin(),presets::library.end(),
        [](const auto& entry){return entry.id==presets::Id::global8;});
    if (satOnly==presets::library.end() || satOnly->flatEq || !view->loadPreset(*satOnly))
        return fail(__LINE__);
    back->onClick();
    if (!gainIs(4) || !back->isEnabled()) return fail(__LINE__);
    ahead->onClick();
    if (!view->loadPreset(presets::library.front()) || !gainIs(0)) return fail(__LINE__);
    // Flat presets contain no occupied bands. Use the shared EQ output on this side.
    const auto flat=save();
    eq->sharedOutput().setValueFromUser(6.);
    if (save()==flat) return fail(__LINE__);
    global->enable.onClick();
    back->onClick();
    back->onClick();
    if (save()!=flat || !ahead->isEnabled()) return fail(__LINE__);
    back->onClick();
    if (!gainIs(4) || back->isEnabled() || !ahead->isEnabled()) return fail(__LINE__);
    ahead->onClick();
    if (save()!=flat || ahead->isEnabled()) return fail(__LINE__);
    back->onClick();
    if (!gainIs(4) || !ahead->isEnabled()) return fail(__LINE__);
    // A new edit after crossing discards the old full-preset Redo.
    field->setValueFromUser(7.);
    ahead->onClick();
    if (!gainIs(7) || ahead->isEnabled()) return fail(__LINE__);

    // Neither direction of a full restore may overwrite a host automation change.
    if (!view->pasteSettings(json)) return fail(__LINE__);
    gain->setValueNotifyingHost(gain->convertTo0to1(-3.f));
    if (!inert() || !gainIs(-3) || !view->pasteSettings(json)) return fail(__LINE__);
    back->onClick();
    if (!gainIs(-3) || !ahead->isEnabled()) return fail(__LINE__);
    gain->setValueNotifyingHost(gain->convertTo0to1(-6.f));
    ahead->onClick();
    if (!gainIs(-6) || !inert()) return fail(__LINE__);

    // An external recall closes pending EQ and SAT gestures before late input.
    field->onBegin();
    field->setValueFromUser(8.,true);
    global->mix.onDragStart();
    recall(base);
    if (!inert() || events.starts!=events.ends) return fail(__LINE__);
    const auto restored=save();
    field->setValueFromUser(9.,true);
    field->onEnd();
    global->mix.setValue(31.,juce::sendNotificationSync);
    global->mix.onDragEnd();
    if (save()!=restored || !inert()) return fail(__LINE__);
    return true;
}

bool refinementChecks()
{
    using namespace wfaw::ui;
    const auto fail=[](int line){ std::cerr<<"Refinement test line "<<line<<'\n'; return false; };
    juce::TemporaryFile profile(juce::String(".json"));
    juce::ScopedValueSetter<juce::File> isolate(visualPreferenceOverride(),profile.getFile());
    std::unique_ptr<juce::AudioProcessor> processor(createPluginFilter());
    Preferences prefs;
    for (auto& region : prefs.settings.regions) region.enabled=false;
    if (!configure(*processor,prefs)) return fail(__LINE__);
    const auto set=[&](const juce::String& id,float value)
    {
        for (auto* entry : processor->getParameters())
            if (auto* param=dynamic_cast<juce::RangedAudioParameter*>(entry); param && param->getParameterID()==id)
            {
                param->setValueNotifyingHost(param->convertTo0to1(value));
                return true;
            }
        return false;
    };
    for (const auto* band : {"band.01.","band.02."})
    {
        const juce::String prefix(band);
        if (!set(prefix+"present",1) || !set(prefix+"dynamicEnabled",1)
            || !set(prefix+"frequencyHz",1000) || !set(prefix+"gainDb",0)) return fail(__LINE__);
    }
    if (!set("global.autoGain",1) || !set("band.01.shape",0) || !set("band.01.enabled",0) || !set("band.02.shape",3)) return fail(__LINE__);
    OwnedEditor editor(processor->createEditorAndMakeActive(),EditorCloser{processor.get()});
    if (!editor) return fail(__LINE__);
    EqEditor* eq{};
    for (auto* child : editor->getChildren())
        if (auto* embedded=dynamic_cast<EqEditor*>(child)) eq=embedded;
    auto* graph=dynamic_cast<RegionGraph*>(findVisualControl(*editor,"Saturation regions"));
    auto* lab=dynamic_cast<DesignLab*>(findVisualControl(*editor,"Native Design Lab"));
    auto* global=dynamic_cast<Strip*>(findVisualControl(*editor,"Global"));
    auto* held=dynamic_cast<juce::Label*>(editor->findChildWithID("sat-held"));
    auto* badge=dynamic_cast<juce::Label*>(editor->findChildWithID("build-identifier"));
    auto* feedback=editor->findChildWithID("header-feedback");
    if (!eq || !graph || !lab || !lab->apply || !global || !held || !feedback || !badge ||
        !badge->getText().contains(wfaw::build::revision) || !badge->getText().contains(wfaw::build::phase)
        || (developmentSlot[0] && !badge->getText().startsWith(developmentSlot))) return fail(__LINE__);
    const auto click=[&](const char* name)
    {
        auto* button=dynamic_cast<juce::Button*>(findVisualControl(*editor,name));
        if (!button || !button->onClick) return false;
        button->onClick();
        return true;
    };
    const auto event=[](juce::Component& target,juce::Point<float> p,int flags=0)
    {
        const auto now=juce::Time::getCurrentTime();
        return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),p,juce::ModifierKeys(flags),
            0.f,0.f,0.f,0.f,0.f,&target,&target,now,p,now,1,false);
    };
    // Two coincident SAT nodes prefer the current slot. Disabled non-current nodes are excluded.
    auto overlap=prefs.settings;
    overlap.regions[1].enabled=true;
    overlap.regions[2]=overlap.regions[1];
    graph->update(overlap,2,48000.);
    const auto p=graph->centre(2);
    graph->mouseEnter(event(*graph,p));
    if (graph->hoverNode()!=2) return fail(__LINE__);
    graph->mouseExit(event(*graph,p));
    if (graph->hoverNode()) return fail(__LINE__);
    overlap.regions[2].frequency=15000;
    graph->update(overlap,2,48000.);
    graph->mouseMove(event(*graph,p.translated(16.5f,0.f)));
    if (graph->hoverNode()) return fail(__LINE__);
    graph->mouseMove(event(*graph,p.translated(15.5f,0.f)));
    if (graph->hoverNode()!=1) return fail(__LINE__);
    overlap.regions[1].enabled=false;
    graph->update(overlap,2,48000.);
    if (graph->hoverNode()) return fail(__LINE__);
    graph->update(overlap,1,48000.);
    if (graph->hoverNode()!=1) return fail(__LINE__);
    graph->mouseDown(event(*graph,p,juce::ModifierKeys::leftButtonModifier));
    if (graph->hoverNode()) return fail(__LINE__);
    graph->mouseUp(event(*graph,p));
    if (!graph->hoverNode() || !click("EQ page") || graph->hoverNode()) return fail(__LINE__);
    const auto point=eq->nodeCentre(0);
    eq->mouseEnter(event(*eq,point));
    if (eq->hoverNode()!=0u) return fail(__LINE__);
    eq->mouseExit(event(*eq,point));
    if (eq->hoverNode()) return fail(__LINE__);
    eq->mouseEnter(event(*eq,point.translated(13.5f,0.f)));
    if (eq->hoverNode()) return fail(__LINE__);
    eq->mouseEnter(event(*eq,point.translated(12.5f,0.f)));
    if (eq->hoverNode()!=0u) return fail(__LINE__);
    eq->mouseDown(event(*eq,point,juce::ModifierKeys::leftButtonModifier));
    if (eq->hoverNode()) return fail(__LINE__);
    eq->mouseUp(event(*eq,point));
    eq->mouseEnter(event(*eq,point));
    if (!click("Saturation page") || eq->hoverNode()) return fail(__LINE__);

    const auto control=[&](const char* id){return dynamic_cast<juce::Button*>(eq->findChildWithID(id));};
    auto* disclosure=control("dynamic-expand");
    auto* selectOne=control("slot-01");
    auto* selectTwo=control("slot-02");
    auto* dyn=control("overview-dynamics-01");
    auto* enable=control("overview-enable-01");
    auto* grab=control("analyzer-grab");
    auto* phones=control("audition-mode");
    const auto* detector=eq->findChildWithID("dynamic-detector");
    if (!disclosure || !selectOne || !selectTwo || !dyn || !enable || !detector ||
        !grab || !phones || !click("EQ page") || !grab->isVisible() || !phones->isVisible()) return fail(__LINE__);
    selectTwo->onClick();
    if (!selectTwo->getToggleState() || enable->getToggleState() || !dyn->getToggleState()) return fail(__LINE__);
    dyn->onClick();
    if (dyn->getToggleState() || !dyn->isVisible() || dyn->getTooltip().isEmpty() ||
        !selectTwo->getToggleState() || detector->isVisible() || enable->getToggleState()) return fail(__LINE__);
    enable->onClick();
    dyn->onClick();
    if (!selectTwo->getToggleState() || selectOne->getToggleState() || !dyn->getToggleState() ||
        !enable->getToggleState() || detector->isVisible()) return fail(__LINE__);
    selectOne->onClick();

    // Exercise the real JUCE focus chain, including controls reparented to the outer editor.
    editor->addToDesktop(0);
    editor->setVisible(true);
    editor->toFront(true);
    const auto dispatchKey=[&](int code,int flags=0)
    {
        auto* peer=editor->getPeer();
        if (!peer || !peer->handleKeyPress(juce::KeyPress(code,juce::ModifierKeys(flags),0))) return false;
       #if JUCE_WINDOWS
        // TextEditor delivers Escape asynchronously, as in the processor smoke tests.
        MSG message{};
        for (int i=0;i<128 && PeekMessageW(&message,nullptr,0,0,PM_REMOVE);++i)
        {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
       #endif
        return true;
    };
    auto& bypass=eq->sharedBypass();
    auto& output=eq->sharedOutput();
    auto* gain=dynamic_cast<NumericField*>(eq->findChildWithID("overview-gainDb-01"));
    auto* back=dynamic_cast<juce::Button*>(editor->findChildWithID("shared-undo"));
    auto* ahead=dynamic_cast<juce::Button*>(editor->findChildWithID("shared-redo"));
    if (!gain || !gain->isEnabled() || !back || !ahead) return fail(__LINE__);
    eq->grabKeyboardFocus();
    if (!eq->hasKeyboardFocus(false) || !dispatchKey(juce::KeyPress::F6Key) || !bypass.hasKeyboardFocus(false)
        || !dispatchKey(juce::KeyPress::F6Key) || !eq->hasKeyboardFocus(false)) return fail(__LINE__);

    const auto matches=[&](int stage)
    {
        juce::MemoryBlock state;
        processor->getStateInformation(state);
        if (state.getSize()!=phase8Bytes+trailerSize) return false;
        const auto saved=decode({static_cast<const std::uint8_t*>(state.getData())+phase8Bytes,trailerSize});
        return saved && saved->settings.level==(stage>=1 ? 2u : prefs.settings.level)
            && std::abs(gain->getValue()-(stage>=2 ? 3. : 0.))<.001
            && dyn->getToggleState()==(stage<3)
            && saved->settings.regions[0].enabled==(stage>=4)
            && std::abs(output.getValue()-(stage>=5 ? -4. : 0.))<.001
            && bypass.getToggleState()==(stage>=6);
    };
    if (!matches(0) || !click("Quality 4") || !matches(1)) return fail(__LINE__);
    gain->onBegin();
    gain->setValueFromUser(1.,true);
    gain->setValueFromUser(3.,true);
    gain->onEnd();
    if (!matches(2)) return fail(__LINE__);
    dyn->onClick();
    if (!matches(3) || !click("Saturation page") || !global->enable.onClick) return fail(__LINE__);
    global->enable.onClick();
    if (!matches(4)) return fail(__LINE__);
    output.setValueFromUser(-4.);
    if (!matches(5)) return fail(__LINE__);
    bypass.setToggleState(true,juce::dontSendNotification);
    bypass.onClick();
    if (!matches(6)) return fail(__LINE__);
    output.beginText();
    auto* text=dynamic_cast<juce::TextEditor*>(juce::Component::getCurrentlyFocusedComponent());
    if (!text || !output.isParentOf(text)) return fail(__LINE__);
    text->insertTextAtCaret("9");
    constexpr int ctrl=juce::ModifierKeys::ctrlModifier;
    if (!dispatchKey('Z',ctrl) || !matches(6) || text->getText()=="9" || !dispatchKey(juce::KeyPress::escapeKey)
        || text->isVisible() || !matches(6))
        return fail(__LINE__);
    bypass.grabKeyboardFocus();
    if (!dispatchKey('Z',ctrl) || !matches(5) || !back->isEnabled()) return fail(__LINE__);
    back->onClick();
    if (!matches(4) || !click("EQ page")) return fail(__LINE__);
    eq->grabKeyboardFocus();
    for (int stage=3;stage>=0;--stage)
        if (!dispatchKey('Z',ctrl) || !matches(stage)) return fail(__LINE__);
    if (!ahead->isEnabled()) return fail(__LINE__);
    ahead->onClick();
    if (!matches(1) || !dispatchKey('Y',ctrl) || !matches(2) || !click("Saturation page")) return fail(__LINE__);
    bypass.grabKeyboardFocus();
    for (int stage=3;stage<=6;++stage)
        if (!dispatchKey('Z',ctrl|juce::ModifierKeys::shiftModifier) || !matches(stage)) return fail(__LINE__);
    for (int stage=5;stage>=0;--stage)
    {
        back->onClick();
        if (!matches(stage)) return fail(__LINE__);
    }
    // A new edit on the other page must invalidate the old redo branch.
    if (!click("EQ page")) return fail(__LINE__);
    dyn->onClick();
    eq->grabKeyboardFocus();
    if (!dispatchKey('Y',ctrl) || ahead->isEnabled() || dyn->getToggleState() || !dispatchKey('Z',ctrl) || !matches(0))
        return fail(__LINE__);
    editor->removeFromDesktop();
    if (!click("Saturation page")) return fail(__LINE__);

    std::array<Strip*,8> regions{};
    for (unsigned i=0;i<8;++i)
    {
        regions[i]=dynamic_cast<Strip*>(findVisualControl(*editor,"Region "+juce::String(i+1)));
        if (!regions[i] || !regions[i]->enable.onClick) return fail(__LINE__);
    }
    auto extreme=profile03;
    for (std::size_t i=0;i<visualFields.size();++i) extreme.values[i]=visualFields[i].maximum;
    for (const auto& design : {renaissanceDesign,profile03,extreme})
    {
        lab->apply(design);
        for (const bool show : {false,true})
        {
            if (lab->isVisible()!=show && !click("Design Lab")) return fail(__LINE__);
            for (const auto size : {juce::Point{800,574},juce::Point{960,663},juce::Point{1260,663},juce::Point{1800,1034}})
            {
                editor->setSize(size.x,size.y);
                for (const auto* key : {"Quality 1","Quality 2","Quality 4","Quality 8","Quality 16","Quality 32"})
                {
                    auto* factor=findVisualControl(*editor,key);
                    if (!factor || !factor->isVisible() || factor->getWidth()<26 || factor->getHeight()<17 ||
                        !editor->getLocalBounds().contains(factor->getBounds())) return fail(__LINE__);
                }
                if (badge->getWidth()<100 || feedback->getWidth()<90 || held->getWidth()<200 ||
                    !held->getText().startsWith("Held ") || !click("EQ page")) return fail(__LINE__);
                const auto* status=dynamic_cast<juce::Label*>(eq->findChildWithID("auto-gain-status"));
                const auto* ms=dynamic_cast<juce::Button*>(eq->findChildWithID("response-view-2"));
                if (!status || status->getText().isEmpty() || !ms || ms->getButtonText()!="M/S") return fail(__LINE__);
                const auto fits=[](const juce::Label& label)
                {
                    juce::GlyphArrangement glyphs;
                    glyphs.addLineOfText(label.getFont(),label.getText(),0.f,0.f);
                    return glyphs.getBoundingBox(0,-1,true).getWidth()<=float(label.getWidth()-8);
                };
                if (!fits(*status) || !fits(*held)) return fail(__LINE__);
                for (const auto* suffix : {"01","02"})
                {
                    const auto id=juce::String(suffix);
                    auto* indicator=dynamic_cast<juce::Button*>(eq->findChildWithID("overview-dynamics-"+id));
                    const auto* slot=eq->findChildWithID("slot-"+id);
                    const auto* placement=eq->findChildWithID("overview-placement-"+id);
                    if (!indicator || !slot || !placement || !indicator->isVisible() || indicator->getButtonText()!="DYN" ||
                        indicator->getWidth()<30 || slot->getRight()>indicator->getX() || indicator->getBounds().intersects(placement->getBounds()) ||
                        indicator->getY()!=placement->getBottom() || indicator->getHeight()<19)
                        return fail(__LINE__);
                }
                juce::MemoryBlock beforeDock,afterDock;
                processor->getStateInformation(beforeDock);
                const auto beforeY=disclosure->getY();
                const auto nodeBefore=eq->nodeCentre(0);
                disclosure->onClick();
                const auto bounds=eq->visibleInspectorBounds();
                if (bounds.getHeight()!=design.get(VisualKey::dockHeight) || bounds.getBottom()>beforeY ||
                    !(eq->nodeCentre(0).y<nodeBefore.y) || !selectOne->getToggleState()) return fail(__LINE__);
                std::vector<juce::Rectangle<int>> boxes;
                for (auto id : {"inspector-band-enable","context-placement","inspector-frequency","inspector-gain",
                                "inspector-q","dynamic-range","dynamic-detector","dynamic-threshold","dynamic-attack",
                                "dynamic-release","dynamic-learn","dynamic-source-internal","dynamic-source-external",
                                "dynamic-direction-above","dynamic-direction-below"})
                {
                    const auto* component=eq->findChildWithID(id);
                    if (!component || !component->isVisible() || component->getBounds().isEmpty() ||
                        !bounds.contains(component->getBounds())) return fail(__LINE__);
                    for (const auto& other : boxes)
                        if (other.intersects(component->getBounds())) return fail(__LINE__);
                    boxes.push_back(component->getBounds());
                }
                disclosure->onClick();
                processor->getStateInformation(afterDock);
                if (beforeDock!=afterDock || !dyn->getToggleState() || detector->isVisible() ||
                    !eq->visibleInspectorBounds().isEmpty() || eq->nodeCentre(0)!=nodeBefore) return fail(__LINE__);
                if (!click("Saturation page") || !click("Fold inactive regions")) return fail(__LINE__);
                for (const unsigned count : {0u,1u,3u,8u})
                {
                    for (unsigned i=0;i<8;++i)
                        if (regions[i]->active!=(i<count)) regions[i]->enable.onClick();
                    if (!global->isVisible() || global->mix.getWidth()>200 || global->getWidth()<160 ||
                        !editor->getLocalBounds().contains(global->getBounds())) return fail(__LINE__);
                    if (!global->compact.isVisible() || global->compact.getWidth()<100 ||
                        global->compact.getNumItems()!=int(wfaw::saturation::modelCount)) return fail(__LINE__);
                    for (unsigned j=0;j<musicalNames.size();++j)
                    {
                        const auto& b=global->swatches[j];
                        if (b.getButtonText()!=musicalNames[j] || !b.isVisible() || !b.pigment ||
                            b.getWidth()<20 || b.getHeight()<22 || b.getTooltip()!=musicalNames[j] ||
                            global->compact.getItemText(int(j))!=musicalNames[j]) return fail(__LINE__);
                    }
                    for (unsigned i=0;i<8;++i)
                    {
                        const auto* r=regions[i];
                        if (r->isVisible()!=(i<count)) return fail(__LINE__);
                        if (i<count && (r->getWidth()<60 || r->getRight()>global->getX() ||
                            r->drive.getY()!=global->drive.getY() || r->mix.getY()!=global->mix.getY() ||
                            r->percent.getY()!=global->percent.getY())) return fail(__LINE__);
                    }
                }
                if (!click("Fold inactive regions") || !click("Collapse saturation panels") || global->isVisible()
                    || !click("Collapse saturation panels") || !global->isVisible()) return fail(__LINE__);
            }
        }
        if (!click("Design Lab")) return fail(__LINE__);
    }
    return true;
}

bool designLabChecks()
{
    using namespace wfaw::ui;
    const auto fail = [](int line){ std::cerr << "Design Lab test line " << line << '\n'; return false; };
    juce::TemporaryFile temporary(juce::String(".json"));
    juce::ScopedValueSetter<juce::File> useTemporary(visualPreferenceOverride(), temporary.getFile());
    auto plugin = std::unique_ptr<juce::AudioProcessor>(createPluginFilter());
    OwnedEditor editor(plugin->createEditorAndMakeActive(),EditorCloser{plugin.get()});
    if (!editor) return fail(__LINE__);
    // All palettes: test actual rounded JUCE Colours, not ideal floats.
    for (const auto& palette : palettes)
        for (const auto model : musicalModels)
        {
            const auto ink=palette.ink(model);
            const auto readable=visualTextInk(ink,5.5);
            const auto alternative=visualTextInk(ink.interpolatedWith(juce::Colour(0xff77777c),.25f));
            if (visualTextContrast(readable,juce::Colour(0xff303034)) < 5.5 ||
                visualTextContrast(alternative,juce::Colour(0xff303034)) < 4.5)
                return fail(__LINE__);
        }
    const auto original = visualDesign(*editor);
    const auto expectedProfile=importVisualDesign(R"json({
  "format": "wfaw-vibe-q-design",
  "version": 1,
  "visual": {
    "face": 0,
    "weight": 1,
    "typeScale": 130,
    "headerType": 2,
    "toolbarType": 2,
    "contextType": 3,
    "panelType": -2,
    "valueType": 1,
    "axisType": -2,
    "headerHeight": 57,
    "toolbarHeight": 38,
    "panelHeight": 16,
    "padding": 0,
    "lineSpacing": 2,
    "controlSpacing": 3,
    "globalWidth": 16,
    "graphGap": 0,
    "dot": 93,
    "checkbox": 17,
    "swatch": 15,
    "slider": 6,
    "caret": 129,
    "background": -8,
    "separator": 158,
    "highlight": 60,
    "grid": 88,
    "node": 83,
    "ring": 190,
    "ringGap": 3,
    "ringInk": 2,
    "cloud": 61,
    "ribbon": 130,
    "globalGap": 7,
    "palette": 1
  }
})json");
    if (!expectedProfile || *expectedProfile!=profile03 ||
        original!=renaissanceDesign) return fail(__LINE__);
    const auto encoded = exportVisualDesign(original);
    if (importVisualDesign(encoded) != original || importVisualDesign("{}")) return fail(__LINE__);
    auto object = juce::JSON::parse(encoded);
    object.getDynamicObject()->setProperty("version",3);
    if (importVisualDesign(juce::JSON::toString(object))) return fail(__LINE__);
    object.getDynamicObject()->setProperty("version",2);
    object.getDynamicObject()->getProperty("visual").getDynamicObject()->setProperty("cloud", 101);
    if (importVisualDesign(juce::JSON::toString(object))) return fail(__LINE__);
    juce::MemoryBlock before, after;
    plugin->getStateInformation(before);

    auto* lab=dynamic_cast<DesignLab*>(findVisualControl(*editor,"Native Design Lab"));
    auto* graph=dynamic_cast<RegionGraph*>(findVisualControl(*editor,"Saturation regions"));
    auto* typography=dynamic_cast<juce::Slider*>(findVisualControl(*editor,"Typography"));
    auto* header=dynamic_cast<juce::Slider*>(findVisualControl(*editor,"Header height"));
    auto* eqPage=dynamic_cast<juce::TextButton*>(findVisualControl(*editor,"EQ page"));
    auto* satPage=dynamic_cast<juce::TextButton*>(findVisualControl(*editor,"Saturation page"));
    auto* open=dynamic_cast<juce::TextButton*>(findVisualControl(*editor,"Design Lab"));
    if (!lab || !graph || !typography || !header || !eqPage || !satPage || !open || lab->isVisible()) return fail(__LINE__);
    if (!lab->apply) return fail(__LINE__);
    lab->apply(renaissanceDesign);
    const auto baselineGraph=graph->getBounds();
    open->onClick();
    editor->setSize(800,574);
    if (!lab->isVisible() || lab->getWidth()!=DesignLab::width || !editor->getLocalBounds().contains(lab->getBounds()))
        return fail(__LINE__);
    auto extreme=original;
    for (std::size_t n=0;n<extreme.values.size();++n) extreme.values[n]=visualFields[n].maximum;
    const auto restored=importVisualDesign(exportVisualDesign(extreme));
    if (!restored || *restored!=extreme) return fail(__LINE__);
    lab->apply(*restored);
    if (graph->getWidth()!=776 || graph->getHeight()<100 || visualDesign(*graph)!=extreme) return fail(__LINE__);
    for (unsigned slot=1;slot<=8;++slot)
    {
        const auto* column=dynamic_cast<Strip*>(findVisualControl(*editor,"Region "+juce::String(slot)));
        if (!column || column->getWidth()<60 || column->number.getBounds().intersects(column->route.getBounds()) ||
            !column->getLocalBounds().contains(column->q.getBounds()) ||
            !column->getLocalBounds().contains(column->percent.getBounds())) return fail(__LINE__);
    }
    const auto graphY=graph->getY();
    header->setValue(51,juce::sendNotificationSync);
    typography->setValue(113,juce::sendNotificationSync);
    if (graph->getY()>=graphY || visualDesign(*editor).get(VisualKey::typeScale)!=113 ||
        visualDesign(*editor).get(VisualKey::headerHeight)!=51) return fail(__LINE__);
    eqPage->onClick();
    if (graph->isVisible() || !lab->isVisible()) return fail(__LINE__);
    const auto shared=visualDesign(*editor);
    EqEditor* eq{};
    for (auto* child : editor->getChildren())
        if (auto* embedded=dynamic_cast<EqEditor*>(child)) eq=embedded;
    if (!eq || !eq->isVisible() || visualDesign(*eq)!=shared ||
        eq->getY()!=shared.get(VisualKey::headerHeight)) return fail(__LINE__);
    const auto* ms=eq->findChildWithID("response-view-2");
    const auto* range30=eq->findChildWithID("graph-gain-range-30");
    const auto* automatic=eq->findChildWithID("auto-gain");
    const auto* autoStatus=eq->findChildWithID("auto-gain-status");
    const auto* match=eq->findChildWithID("auto-gain-match");
    const auto* badge=editor->findChildWithID("build-identifier");
    if (!ms || !range30 || !automatic || !autoStatus || !match || !badge
        || !badge->isVisible() || badge->getWidth()<80
        || ms->getWidth()<48 || autoStatus->getWidth()<150
        || range30->getRight()>automatic->getX()
        || automatic->getRight()>autoStatus->getX()
        || autoStatus->getRight()>match->getX()) return fail(__LINE__);
    editor->setSize(1180,680);
    if (lab->getX()!=880 || !editor->getLocalBounds().contains(lab->getBounds())) return fail(__LINE__);
    satPage->onClick();
    if (!graph->isVisible() || graph->getWidth()>=1180-DesignLab::width) return fail(__LINE__);
    plugin->getStateInformation(after);
    if (before!=after) return fail(__LINE__);
    editor.reset(); // Flush the final visual edit into the isolated file.
    if (readVisualPreference(temporary.getFile()) != shared) return fail(__LINE__);
    editor.reset(plugin->createEditorAndMakeActive());
    if (!editor || visualDesign(*editor)!=shared) return fail(__LINE__);
    lab=dynamic_cast<DesignLab*>(findVisualControl(*editor,"Native Design Lab"));
    if (!lab || lab->isVisible() || !lab->apply) return fail(__LINE__);
    juce::TextButton* reset{};
    for (auto* child : lab->getChildren())
        if (auto* button=dynamic_cast<juce::TextButton*>(child);
            button && button->getButtonText()=="Reset to Renaissance Defaults")
            reset=button;
    if (!reset || !reset->onClick) return fail(__LINE__);
    reset->onClick();
    graph=dynamic_cast<RegionGraph*>(findVisualControl(*editor,"Saturation regions"));
    if (!graph || graph->getBounds()!=baselineGraph || visualDesign(*editor)!=renaissanceDesign) return fail(__LINE__);
    plugin->getStateInformation(after);
    if (after!=before) return fail(__LINE__);

    if (const auto file = juce::SystemStats::getEnvironmentVariable("WFAW_SATURATION_SCREENSHOT", {}); file.isNotEmpty())
    {
        auto* button=dynamic_cast<juce::TextButton*>(findVisualControl(*editor,"Design Lab"));
        if (!button) return fail(__LINE__);
        button->onClick();
        editor->setSize(1260,663);
        const auto write=[&](const char* suffix)
        {
            juce::FileOutputStream stream{juce::File(file+suffix)};
            return stream.openedOk() && juce::PNGImageFormat{}.writeImageToStream(
                editor->createComponentSnapshot(editor->getLocalBounds()), stream);
        };
        lab->apply(profile03);
        if (!write(".lab-sat.png")) return fail(__LINE__);
        auto* page=dynamic_cast<juce::TextButton*>(findVisualControl(*editor,"EQ page"));
        if (!page) return fail(__LINE__);
        page->onClick();
        if (!write(".lab-eq.png")) return fail(__LINE__);
    }
    std::cout << "Design Lab profile, live layout, isolated persistence, reopen and reset checks passed\n";
    return true;
}
#endif
#endif

bool diagnosticPresets()
{
    using namespace wfaw;
    std::unique_ptr<juce::AudioProcessor> plugin(createPluginFilter());
    Port port;
    Preferences initial;
    initial.settings.level = 4;
    if (!configure(*plugin,initial)) return (std::cerr << "Editor check failed on line " << __LINE__ << std::endl, false);
    port.restore(initial);
    juce::UndoManager history;
    for (const auto& entry : presets::library)
    {
        const auto candidate = presets::make(entry.id,4);
        const auto decoded = decode(encode(candidate));
        if (!decoded || !candidate.settings.valid() || decoded->settings != candidate.settings
            || decoded->held != candidate.held) return (std::cerr << "Editor check failed on line " << __LINE__ << std::endl, false);
        if (!entry.flatEq)
        {
            if (!presets::load(*plugin,port,history,entry) || port.saved().settings != candidate.settings
                || !history.undo() || port.saved().settings != initial.settings
                || !history.redo() || port.saved().settings != candidate.settings || !history.undo()) return (std::cerr << "Editor check failed on line " << __LINE__ << std::endl, false);
        }
    }
    const auto& owner = *std::find_if(presets::library.begin(),presets::library.end(),
        [](const auto& entry) { return entry.id == presets::Id::owner; });
    const auto expected = presets::make(owner.id,4);
    if (expected.held != 2.15f || !expected.settings.compensation
        || expected.settings.regions[1].frequency != 3390 || expected.settings.regions[1].driveDb != 26.8f
        || expected.settings.regions[2].frequency != 1081 || expected.settings.regions[2].q != .7f) return (std::cerr << "Editor check failed on line " << __LINE__ << std::endl, false);
    juce::MemoryBlock before, after, recalled;
    plugin->getStateInformation(before);
    if (!presets::load(*plugin,port,history,owner)) return (std::cerr << "Editor check failed on line " << __LINE__ << std::endl, false);
    plugin->getStateInformation(after);
    if (after.getSize() != state8::size + trailerSize) return (std::cerr << "Editor check failed on line " << __LINE__ << std::endl, false);
    const auto* bytes = static_cast<const std::uint8_t*>(after.getData());
    const auto flat = state8::decode({bytes,state8::size});
    const auto restoredPreset = decode({bytes + state8::size,trailerSize});
    if (!flat || flat->outputGainDb != 0 || flat->autoGain || flat->eq.bypass
        || std::any_of(flat->eq.bands.begin(),flat->eq.bands.end(),[](const auto& band) { return band.present; })
        || !restoredPreset || restoredPreset->settings != expected.settings || restoredPreset->held != expected.held
        || !history.undo()) return (std::cerr << "Editor check failed on line " << __LINE__ << std::endl, false);
    plugin->getStateInformation(recalled);
    if (recalled != before || !history.redo()) return (std::cerr << "Editor check failed on line " << __LINE__ << std::endl, false);
    plugin->getStateInformation(recalled);
    if (recalled != after) return (std::cerr << "Editor check failed on line " << __LINE__ << std::endl, false);

    port.restore(expected);
    for (auto field : {presets::Field::architecture,presets::Field::model,presets::Field::drive,presets::Field::mix})
    {
        auto setup = expected;
        auto& source = setup.settings.regions[8]; // Disabled source can supply a value.
        source.model = saturation::Model::tape9;
        source.mix = .2f;
        port.restore(setup);
        auto changed = setup.settings;
        for (auto& region : changed.regions) if (region.enabled) presets::copyField(region,source,field);
        if (!presets::bulk(*plugin,port,history,8,field) || port.saved().settings != changed
            || !history.undo() || port.saved().settings != setup.settings
            || !history.redo() || port.saved().settings != changed) return (std::cerr << "Editor check failed on line " << __LINE__ << std::endl, false);
    }

    auto text = clipboard::encodeText(after);
    juce::String diagnostic;
    auto parsed = juce::JSON::parse(text);
    parsed.getDynamicObject()->setProperty("eqState","invalid");
    if (clipboard::paste(*plugin,history,juce::JSON::toString(parsed),&diagnostic)
        || diagnostic != "Malformed EQ state payload") return (std::cerr << "Editor check failed on line " << __LINE__ << std::endl, false);
    plugin->getStateInformation(recalled);
    if (recalled != after) return (std::cerr << "Editor check failed on line " << __LINE__ << std::endl, false);

    OwnedEditor editor(plugin->createEditorAndMakeActive(),EditorCloser{plugin.get()});
    if (!editor || !editor->getConstrainer() || editor->getWidth() != 960 || editor->getHeight() != 663) return (std::cerr << "Editor check failed on line " << __LINE__ << std::endl, false);
#if WFAW_SATURATION_CANDIDATES
    if (juce::String(wfaw::build::phase) != "8E" || juce::String(wfaw::build::milestone) != "Renaissance")
        return (std::cerr << "Editor check failed on line " << __LINE__ << std::endl, false);
    const auto symmetric = presets::make(presets::Id::globalSymmetric, 4);
    auto expectedSymmetric = presets::make(presets::Id::global8, 4);
    expectedSymmetric.settings.regions[0].model = saturation::Model::symmetric;
    if (symmetric.settings != expectedSymmetric.settings || symmetric.held != expectedSymmetric.held) return (std::cerr << "Editor check failed on line " << __LINE__ << std::endl, false);
    auto find = [&](const juce::String& name) -> juce::Component*
    {
        for (auto* child : editor->getChildren()) if (child->getName()==name) return child;
        return nullptr;
    };
    auto strip=[&](unsigned i){return dynamic_cast<Strip*>(find(i ? "Region "+juce::String(i) : juce::String("Global")));};
    for (unsigned i=0;i<9;++i) if (!strip(i)) return (std::cerr << "Editor check failed on line " << __LINE__ << std::endl, false);
    strip(1)->number.onClick();
    auto* modelMenu=dynamic_cast<juce::ComboBox*>(find("Historical models"));
    constexpr std::array expectedMenuIds{8, 9, 2, 10, 11, 1, 3, 4, 5, 6, 7};
    if (!modelMenu || modelMenu->getNumItems() != int(expectedMenuIds.size())) return (std::cerr << "Editor check failed on line " << __LINE__ << std::endl, false);
    for (int i = 0; i < int(expectedMenuIds.size()); ++i)
    {
        const auto id = expectedMenuIds[std::size_t(i)];
        if (modelMenu->getItemId(i) != id || !modelMenu->isItemEnabled(id)) return (std::cerr << "Editor check failed on line " << __LINE__ << std::endl, false);
        modelMenu->setSelectedId(id, juce::sendNotificationSync);
        juce::MemoryBlock state;
        plugin->getStateInformation(state);
        if (state.getSize() != phase8Bytes + trailerSize) return (std::cerr << "Editor check failed on line " << __LINE__ << std::endl, false);
        const auto* payload = static_cast<const std::uint8_t*>(state.getData()) + phase8Bytes;
        const auto preferences = decode({payload, trailerSize});
        if (!preferences || int(preferences->settings.regions[1].model) != id - 1) return (std::cerr << "Editor check failed on line " << __LINE__ << std::endl, false);
    }
    auto* graph=dynamic_cast<RegionGraph*>(find("Saturation regions"));
    auto* global=&strip(0)->swatches[2];
    auto* architecture=find("Tape processing architecture");
    if (!graph || !global || !architecture || architecture->isVisible()) return (std::cerr << "Editor check failed on line " << __LINE__ << std::endl, false);
    auto readback = [&]
    {
        juce::MemoryBlock data;
        plugin->getStateInformation(data);
        return decode({static_cast<const std::uint8_t*>(data.getData())+phase8Bytes,trailerSize}).value().settings;
    };
    for (int id : {10,11,2})
    {
        strip(0)->compact.setSelectedId(id,juce::sendNotificationSync);
        if (int(readback().regions[0].model)!=id-1) return false;
    }
    strip(1)->number.onClick();
    const auto prior=readback();
    for (unsigned i=1;i<=8;++i)
    {
        auto* button=&strip(i)->number;
        if (!button || !button->onClick) return (std::cerr << "Editor check failed on line " << __LINE__ << std::endl, false);
        button->onClick();
        strip(i)->swatches[i%2 ? 0 : 1].onClick();
        if (readback().regions[i].model!=(i%2 ? saturation::Model::tape8 : saturation::Model::tape9)) return (std::cerr << "Editor check failed on line " << __LINE__ << std::endl, false);
    }
    if (readback().regions[0]!=prior.regions[0]) return (std::cerr << "Editor check failed on line " << __LINE__ << std::endl, false);
    global->onClick();
    if (readback().regions[0].model!=saturation::Model::symmetric) return (std::cerr << "Editor check failed on line " << __LINE__ << std::endl, false);
    auto& firstStrip=*strip(1);
    firstStrip.number.onClick();
    firstStrip.hz.setValueFromUser(1000);
    firstStrip.drive.setValueFromUser(6);
    firstStrip.q.setValueFromUser(2);
    const auto beforeDrag=readback();
    const auto point=graph->centre(1);
    graph->begin(point);
    graph->drag(point+juce::Point<float>(45.f,-15.f),false);
    graph->gesture(false);
    graph->widthAt(graph->centre(1),1.f,false);
    const auto moved=readback();
    if (moved.regions[1].frequency<=1000 || moved.regions[1].driveDb<=6 || moved.regions[1].q<=2) return (std::cerr << "Editor check failed on line " << __LINE__ << std::endl, false);
    for (unsigned i=0;i<9;++i) if (i!=1 && moved.regions[i]!=beforeDrag.regions[i]) return (std::cerr << "Editor check failed on line " << __LINE__ << std::endl, false);
    graph->place(graph->centre(1));
    if (readback().regions[1].enabled==moved.regions[1].enabled) return (std::cerr << "Editor check failed on line " << __LINE__ << std::endl, false);
    for (double rate : {44100.,48000.,96000.})
        for (float freq : {120.f,1800.f,20000.f})
            for (double probe : {100.,1600.,16000.})
            {
                saturation::Region r;
                r.frequency=freq;
                saturation::Extraction filter;
                filter.set(freq,r.q,rate);
                std::complex<double> response{};
                for (int n=0;n<32768;++n)
                    response+=filter.tick(n==0?1.:0.)*std::polar(1.,-2.*std::numbers::pi*probe*n/rate);
                if (std::abs(std::abs(response)-extractionWeight(probe,r,rate))>1.e-7) return (std::cerr << "Editor check failed on line " << __LINE__ << std::endl, false);
            }
    const auto press=[&](const char* name,bool on)
    {
        auto* button=dynamic_cast<juce::TextButton*>(find(name));
        if (!button || !button->onClick) return (std::cerr << "Editor check failed on line " << __LINE__ << std::endl, false);
        if (juce::String(name)!="Advanced") button->setToggleState(on,juce::dontSendNotification);
        button->onClick();
        return true;
    };
    if (!press("Bypass EQ",true)) return (std::cerr << "Editor check failed on line " << __LINE__ << std::endl, false);
    juce::MemoryBlock bypassed;
    plugin->getStateInformation(bypassed);
    auto roundTrip=clipboard::decodeText(clipboard::encodeText(bypassed));
    if (!roundTrip || *roundTrip!=bypassed) return (std::cerr << "Editor check failed on line " << __LINE__ << std::endl, false);
    const auto prefsOff=decode({static_cast<const std::uint8_t*>(bypassed.getData())+phase8Bytes,trailerSize});
    if (!prefsOff || !prefsOff->eqBypass || plugin->getBypassParameter()->getValue()!=0.f) return (std::cerr << "Editor check failed on line " << __LINE__ << std::endl, false);
    if (!press("Advanced",true) || !find("Quality 8")->isVisible() ||
        !press("Bypass EQ",false) || !press("Bypass Sat",true) || !readback().neutral ||
        !press("Bypass Sat",false) || !press("Quality 8",true) || readback().level!=3 || !press("Advanced",false) || !find("Quality 8")->isVisible()) return (std::cerr << "Editor check failed on line " << __LINE__ << std::endl, false);
    if (readback().regions[8].enabled) strip(8)->enable.onClick();
    strip(1)->number.onClick();
    strip(8)->enable.onClick();
    if (!strip(1)->selected || strip(8)->selected || !readback().regions[8].enabled) return false;
    strip(8)->number.onClick();
    strip(8)->swatches[2].onClick();
    if (!strip(8)->selected || readback().regions[8].model!=saturation::Model::symmetric) return false;
    if (!press("Collapse saturation panels",true) || !press("Region RECT",true) ||
        readback().regions[8].model!=Model::rect || !press("Region FUZZ",true) ||
        readback().regions[8].model!=Model::fuzz || !press("Region Tanh",true) ||
        !press("Collapse saturation panels",false)) return false;
    strip(8)->drive.setValueFromUser(-32);
    if (readback().regions[8].driveDb!=-32.f || graph->centre(8).y>=float(graph->getHeight()-28)) return (std::cerr << "Editor check failed on line " << __LINE__ << std::endl, false);
    auto* master=dynamic_cast<juce::Slider*>(find("Master Saturation Mix"));
    if (!master) return (std::cerr << "Editor check failed on line " << __LINE__ << std::endl, false);
    master->setValue(43.2,juce::sendNotificationSync);
    if (readback().masterMix!=432) return (std::cerr << "Editor check failed on line " << __LINE__ << std::endl, false);
    const auto layoutOnly=readback();
    const auto height=graph->getHeight();
    if (!press("Fold inactive regions",true) || !strip(8)->isVisible() ||
        strip(3)->isVisible()!=layoutOnly.regions[3].enabled) return false;
    if (!press("Collapse saturation panels",true) || graph->getHeight()<=height ||
        strip(0)->isVisible() || !find("Selected region Mix")->isVisible() || readback()!=layoutOnly) return false;
    auto* selectedMix=dynamic_cast<juce::Slider*>(find("Selected region Mix"));
    if (!selectedMix) return false;
    selectedMix->setValue(43.2,juce::sendNotificationSync);
    if (std::abs(readback().regions[8].mix-.432f)>1.e-6f) return false;
    if (!press("Collapse saturation panels",false) || !strip(8)->isVisible() ||
        strip(3)->isVisible()!=layoutOnly.regions[3].enabled ||
        !press("Fold inactive regions",false) || !strip(3)->isVisible()) return false;
    if (!press("EQ page",true) || graph->isVisible() || find("Master Saturation Mix")->isVisible() ||
        !press("Bypass Sat",true) || graph->isVisible() || !readback().neutral ||
        !press("Bypass Sat",false) || !press("Saturation page",true) || !graph->isVisible()) return false;
    if (palettes.back().ink(Model::tape8).getARGB()!=0xffe47b42u ||
        palettes.back().ink(Model::tape9).getARGB()!=0xff648acbu ||
        palettes.back().ink(Model::symmetric).getARGB()!=0xffc7ae66u ||
        palettes.back().ink(Model::rect).getARGB()!=0xff45b8a2u ||
        palettes.back().ink(Model::fuzz).getARGB()!=0xffba77c9u) return false;
    for (const auto& theme : palettes)
        for (auto a : musicalModels) for (auto b : musicalModels)
            if (a!=b && theme.ink(a)==theme.ink(b)) return (std::cerr << "Editor check failed on line " << __LINE__ << std::endl, false);
    for (float q : {.25f,.5f,1.f,4.f,16.f})
    {
        float priorWeight=0.f;
        for (int step=0;step<=100;++step)
        {
            const float m=float(step)/100.f;
            const auto weight=cloudWeight(m,q,1.f);
            if (weight<priorWeight || weight>m*m || (step==100 && weight!=1.f)) return false;
            priorWeight=weight;
        }
    }
    if (cloudWeight(.5f,.25f,1.f)>=.1f || cloudWeight(.8f,.25f,1.f)<=.25f) return false;
    graph->appearance(0,false);
    Settings overlap;
    overlap.regions[1]={1000,1,12,1,saturation::Model::tape8,routing::Placement::stereo,true};
    overlap.regions[2]=overlap.regions[1];
    overlap.regions[2].model=saturation::Model::tape9;
    graph->update(overlap,2,48000.);
    const auto white=juce::Colours::white;
    auto colour=graph->tint(1000,white);
    if (colour.getBlue()<=colour.getRed()) return (std::cerr << "Editor check failed on line " << __LINE__ << std::endl, false);
    overlap.regions[2].mix=0;
    graph->update(overlap,2,48000.);
    colour=graph->tint(1000,white);
    if (colour.getRed()<=colour.getBlue()) return (std::cerr << "Editor check failed on line " << __LINE__ << std::endl, false);
    std::cout << "7D.2 nine strips, direct controls, EQ bypass persistence and spectral overlap tint passed\n";
    std::cout << "Phase 7D eight slots, global isolation, node drag, Q, enable and 27 extraction projections passed\n";
#endif
    for (auto shape : {juce::Point{800,574},juce::Point{1500,1034}})
    {
        editor->setSize(shape.x,shape.y);
#if WFAW_SATURATION_CANDIDATES
        for (unsigned i=0;i<9;++i)
        {
            auto* pane=strip(i);
            for (auto* item : pane->getChildren())
                if (item->isVisible() && (item->getBounds().isEmpty() || !pane->getLocalBounds().contains(item->getBounds()))) return (std::cerr << "Editor check failed on line " << __LINE__ << std::endl, false);
            for (unsigned j=0;j<i;++j) if (pane->getBounds().intersects(strip(j)->getBounds())) return (std::cerr << "Editor check failed on line " << __LINE__ << std::endl, false);
        }
#endif
        for (auto name : {
#if WFAW_SATURATION_CANDIDATES
                          "Saturation regions","Global","Region 1","Region 8","Collapse saturation panels","Master Saturation Mix",
                          "Quality 1","Quality 2","Quality 4","Quality 8","Quality 16","Quality 32","Pre","Post","Bypass EQ","Bypass Sat"
#else
                          "Diagnostic presets","Requested oversampling quality",
                          "Copy selected stage setting to all enabled stages, including Global",
                          "Frequency","Q","Drive","Mix"
#endif
                          })
        {
            bool found{};
            for (auto* child : editor->getChildren())
                if (child->getName() == name && child->isVisible())
                    found = !child->getBounds().isEmpty() && editor->getLocalBounds().contains(child->getBounds());
            if (!found) return (std::cerr << "Editor check failed on line " << __LINE__ << std::endl, false);
        }
    }
    return true;
}

#if WFAW_SATURATION_CANDIDATES
template<class T>
bool creativeMix()
{
    using namespace wfaw;
    using Bank=saturation::Bank<T>;
    using Frame=typename Bank::Frame;
    constexpr double fs=48000.;
    auto wet=std::make_unique<Bank>();
    auto blend=std::make_unique<Bank>();
    Settings s;
    s.level=2;
    s.regions[0]={100,2,12,1,Model::symmetric,routing::Placement::stereo,true};
    s.regions[1]={220,1,18,.7f,Model::tape8,routing::Placement::left,true};
    s.regions[2]={1100,2,18,.8f,Model::tape9,routing::Placement::mid,true};
    const auto signal=[](int n)->Frame
    {
        if (n<0) return {};
        return {T(.39*std::sin(n*.036)),T(.27*std::cos(n*.147))};
    };
    wet->prepare(fs,s);
    s.masterMix=375;
    blend->prepare(fs,s);
    double peak{};
    for (int n=0;n<8192;++n)
    {
        const auto dry=signal(n-int(latency));
        const auto full=wet->tick(signal(n),2,true);
        const auto part=blend->tick(signal(n),2,true);
        for (int ch=0;ch<2;++ch)
        {
            peak=std::max(peak,std::abs(double(full[ch])-dry[ch]));
            if (std::abs(std::lerp(double(dry[ch]),double(full[ch]),.375)-part[ch])>2.e-6) return false;
        }
    }
    if (peak<.01) return false;
    s.compensation=true;
    s.masterMix=0;
    blend->restoreGain(9.);
    blend->prepare(fs,s);
    blend->requestMatch();
    for (int n=0;n<4096;++n)
        if (blend->tick(signal(n),2,true)!=signal(n-int(latency))) return false;
    if (blend->held()!=9.) return false;

    s.level=0;
    s.regions[1].enabled=s.regions[2].enabled=false;
    const auto drive=std::pow(10.,.6);
    const auto out=std::tanh(.4*drive)/drive;
    for (unsigned mix : {0u,1u,9u,10u,250u,500u,1000u})
    {
        s.masterMix=mix;
        blend->restoreGain(6.);
        blend->prepare(fs,s);
        const auto expected=std::lerp(.4,out,s.wet())*std::pow(10.,6.*s.wet()/20.);
        Frame result{};
        for (int n=0;n<4096;++n) result=blend->tick({T(.4),0},1,true);
        if (std::abs(result[0]-expected)>2.e-6 || blend->held()!=6.) return false;
        blend->requestMatch();
        for (int n=0;n<103000;++n) blend->tick({T(n%48<24?.4:-.4),0},1,true);
        if (mix<10)
        {
            if (blend->held()!=6.) return false;
        }
        else
        {
            const double applied=20.*std::log10(.4/std::lerp(.4,out,s.wet()));
            if (std::abs(s.appliedDb(blend->held())-applied)>2.e-4 ||
                blend->matchStatus()!=saturation::MatchStatus::matched) return false;
        }
    }
    const double held=blend->held();
    s.masterMix=0;
    blend->select(s);
    for (int n=0;n<1100;++n) blend->tick({T(.4),0},1,true);
    s.masterMix=1000;
    blend->select(s);
    double previous=.4;
    for (int n=0;n<1100;++n)
    {
        const double value=blend->tick({T(.4),0},1,true)[0];
        if (!std::isfinite(value) || std::abs(value-previous)>.002 || held!=blend->held()) return false;
        previous=value;
    }
    return std::abs(previous-.4)<2.e-5;
}

bool mixRecall()
{
    for (unsigned mix : {0u,1u,9u,250u,876u,999u,1000u})
        for (bool eqOff : {false,true})
        {
            Preferences p;
            p.eqBypass=eqOff;
            p.settings.masterMix=mix;
            p.settings.neutral=true;
            p.settings.compensation=true;
            p.held=-8.f;
            const auto bytes=encode(p);
            if (bytes[4]!=(mix==1000 ? (eqOff ? 3 : 2) : 4)) return false;
            const auto r=decode(bytes);
            if (!r || r->settings!=p.settings || r->held!=p.held || r->eqBypass!=eqOff) return false;
        }
    for (auto model : {wfaw::saturation::Model::rect,wfaw::saturation::Model::fuzz})
        for (bool enabled : {false,true}) for (unsigned mix : {0u,567u,1000u})
        {
            Preferences fresh;
            fresh.settings.masterMix=mix;
            fresh.eqBypass=enabled;
            fresh.settings.regions[8].model=model;
            fresh.settings.regions[8].enabled=enabled;
            auto data=encode(fresh);
            const auto back=decode(data);
            if (data[4]!=5 || !back || back->settings!=fresh.settings || back->eqBypass!=enabled) return false;
            data[4]=4;
            if (decode(data)) return false;
            data[4]=5;
            data[9+8*21]=11;
            if (decode(data)) return false;
        }
    auto invalid=encode(Preferences{});
    invalid[4]=4; invalid[7]=255;
    if (decode(invalid)) return false;
    std::unique_ptr<juce::AudioProcessor> one(createPluginFilter()),two(createPluginFilter());
    Preferences p;
    p.settings.masterMix=467;
    p.settings.compensation=p.eqBypass=true;
    p.held=7.5f;
    if (!configure(*one,p)) return false;
    juce::MemoryBlock state;
    one->getStateInformation(state);
    const auto legacyJson=clipboard::decodeText(clipboard::encodeText(state));
    if (!legacyJson || *legacyJson!=state) return false;
    two->setStateInformation(state.getData(),int(state.getSize()));
    juce::MemoryBlock oldCopy;
    two->getStateInformation(oldCopy);
    if (oldCopy!=state) return false;
    p.settings.regions[2].model=wfaw::saturation::Model::rect;
    p.settings.regions[4].model=wfaw::saturation::Model::fuzz;
    p.settings.regions[4].enabled=true;
    if (!configure(*one,p)) return false;
    one->getStateInformation(state);
    const auto json=clipboard::decodeText(clipboard::encodeText(state));
    if (!json || *json!=state) return false;
    two->setStateInformation(state.getData(),int(state.getSize()));
    juce::MemoryBlock copy;
    two->getStateInformation(copy);
    if (copy.getSize()!=phase8Bytes+trailerSize) return false;
    const auto restored=decode({static_cast<const std::uint8_t*>(copy.getData())+phase8Bytes,trailerSize});
    if (!restored || restored->settings!=p.settings || !restored->eqBypass || restored->held!=p.held) return false;
    // Loading an EQ-only payload preserves the original saturation defaults.
    juce::UndoManager undo;
    if (!clipboard::apply(*two,undo,juce::MemoryBlock(state.getData(),phase8Bytes),"EQ only")) return false;
    two->getStateInformation(copy);
    if (copy.getSize()!=phase8Bytes+trailerSize) return false;
    const auto eq=decode({static_cast<const std::uint8_t*>(copy.getData())+phase8Bytes,trailerSize});
    if (!eq || eq->settings!=Settings{} || eq->eqBypass || eq->held!=0 || !undo.undo()) return false;
    two->getStateInformation(copy);
    return copy==state;
}

template<class T>
bool sectionBoundaries()
{
    using namespace wfaw;
    auto path=std::make_unique<RenderPath<T>>();
    analysis::TapRing<> eq,sat;
    for (bool eqOff : {false,true})
        for (bool satOff : {false,true})
        {
            eq.configure(48000.,2);
            sat.configure(48000.,2);
            eq.setCapture(true);
            sat.setCapture(true);
            Control c;
            c.preferences.eqBypass=eqOff;
            c.preferences.settings.neutral=satOff;
            auto& b=c.preferences.settings.regions[0];
            b.enabled=true;
            b.model=saturation::Model::symmetric;
            b.driveDb=12;
            const auto saved=decode(encode(c.preferences));
            if (!saved || saved->eqBypass!=eqOff || saved->settings!=c.preferences.settings) return false;
            path->prepare(48000.,c);
            path->meters.begin(eq,sat,2,false);
            const auto drive=double(T(std::pow(10.,.6)));
            const auto boundary=eqOff ? .4 : .15;
            const auto result=satOff ? boundary : std::tanh(boundary*drive)/drive;
            watching=true;
            std::array<T,2> audio{};
            for (int n=0;n<4099;++n)
                audio=path->process({.4,-.4},{.3,-.3},2,.5,.75,1.);
            path->meters.flush();
            watching=false;
            std::array<analysis::TapFrame,7> a{},z{};
            for (int n=0;n<4099;)
            {
                const auto k=eq.pop(a);
                if (!k || sat.pop(z)!=k) return false;
                for (std::size_t j=0;j<k;++j,++n)
                {
                    if (a[j].postL!=z[j].preL || a[j].postR!=z[j].preR || a[j].preL!=.4f
                        || std::abs(z[j].preL-boundary)>1.e-6 || z[j].sample!=unsigned(n)) return false;
                    if (n>4000 && (std::abs(z[j].postL-result)>2.e-6 || std::abs(z[j].postR+result)>2.e-6)) return false;
                }
            }
            if (std::abs(audio[0]-.75*result)>2.e-6) return false;
            path->meters.begin(eq,sat,2,true);
            path->process({.4,-.4},{.3,-.3},2,.5,.75,1.);
            path->meters.flush();
            if (eq.pop(a) || sat.pop(z)) return false;
        }
    return true;
}
#endif

template<class T>
bool benchmark()
{
    std::unique_ptr<juce::AudioProcessor> instance(createPluginFilter());
    auto& plugin = *instance;
    plugin.setNonRealtime(true);
    plugin.setProcessingPrecision(std::is_same_v<T, double>
        ? juce::AudioProcessor::doublePrecision : juce::AudioProcessor::singlePrecision);
    juce::MidiBuffer midi;
    // Keep an actual EQ and dynamic path running alongside each saturation count.
    for (auto* p : plugin.getParameters())
    {
        const auto* id = dynamic_cast<const juce::AudioProcessorParameterWithID*>(p);
        if (!id) continue;
        if (id->paramID == "band.01.dynamicEnabled") p->setValueNotifyingHost(1.f);
        if (id->paramID == "band.01.gainDb") p->setValueNotifyingHost(.59f);
        if (id->paramID == "band.01.dynamicRangeDb") p->setValueNotifyingHost(.4f);
    }

    for (unsigned count : {0, 1, 3, 5, 9})
        for (unsigned quality = 0; quality < 6; ++quality)
            for (int frames : {32, 128, 512})
            {
                Preferences prefs;
                prefs.settings.level = quality;
                for (unsigned i = 0; i < count; ++i)
                    prefs.settings.regions[i] = {220.f + 340.f * i, 2, 15, .55f,
                        i % 3 == 0 ? wfaw::saturation::Model::tape9 : i % 3 == 1
                            ? wfaw::saturation::Model::tape8 : wfaw::saturation::Model::biased,
                        wfaw::routing::Placement::stereo, true};
                if (!configure(plugin, prefs)) return false;
                plugin.setRateAndBufferSizeDetails(48000., frames);
                plugin.prepareToPlay(48000., frames);
                juce::AudioBuffer<T> audio(2, frames);
                std::array<double, 40> timing{};
                using Microseconds = std::chrono::duration<double, std::micro>;
                unsigned time{};
                for (unsigned block = 0; block < 16 + timing.size(); ++block)
                {
                    for (int i = 0; i < frames; ++i)
                    {
                        audio.setSample(0, i, T(.36 * std::sin((time + i) * .071)));
                        audio.setSample(1, i, T(.34 * std::cos((time + i) * .21)));
                    }
                    watching = true;
                    const auto begin = std::chrono::steady_clock::now();
                    plugin.processBlock(audio, midi);
                    const auto elapsed = Microseconds(std::chrono::steady_clock::now() - begin).count();
                    watching = false;
                    if (block >= 16) timing[block - 16] = elapsed;
                    time += frames;
                }
                plugin.releaseResources();
                double total{};
                unsigned misses{};
                for (double value : timing) { total += value; misses += value > 1e6 * frames / 48000.; }
                std::ranges::sort(timing);
                std::cout << sizeof(T) * 8 << ',' << count << ',' << (1u << quality) << ',' << frames << ','
                          << total / timing.size() << ',' << timing[37] << ',' << timing.back() << ','
                          << misses << ',' << sizeof(RenderPath<T>) << '\n';
            }
    return allocations == 0;
}
}

int main(int argc, char**)
{
    juce::ScopedJuceInitialiser_GUI gui;
#if WFAW_SATURATION_CANDIDATES
    struct TemporaryAppearance
    {
        juce::TemporaryFile folder;
        ~TemporaryAppearance()
        {
            for (const auto* key : {"folded.txt","collapsed.txt","palette.txt"})
                folder.getFile().getChildFile(key).deleteFile();
        }
    } appearanceFiles;
    juce::ScopedValueSetter<juce::File> appearanceScope(wfaw::saturation_diagnostic::Appearance::directoryOverride(),appearanceFiles.folder.getFile());
#endif
    if (argc == 2)
    {
        std::cout << "bits,branches,factor,frames,mean_us,p95_us,max_us,deadline_misses,state_bytes\n";
        return benchmark<float>() && benchmark<double>() ? 0 : 1;
    }
    for (unsigned level = 0; level < 6; ++level)
        for (int channels : {1, 2})
            if (!verify<float>(level, channels) || !verify<double>(level, channels))
            {
                std::cerr << "Processor check failed at level " << level << ", channels " << channels << '\n';
                return 1;
            }
#if WFAW_SATURATION_CANDIDATES
    for (auto mode : {wfaw::saturation::Model::rect,wfaw::saturation::Model::fuzz})
        for (unsigned level=0;level<6;++level) for (int channels : {1,2})
            if (!verify<float>(level,channels,mode) || !verify<double>(level,channels,mode)) return 1;
#endif
    if (!qualityAndCapture())
    {
        std::cerr << "Held saturation matching or pending-quality boundary failed\n";
        return 2;
    }
#if WFAW_SATURATION_CANDIDATES
    if (!creativeMix<float>() || !creativeMix<double>()) { std::cerr<<"Master blend or proportional Match failed\n"; return 2; }
    if (!mixRecall()) { std::cerr<<"Master Mix recall failed\n"; return 2; }
    std::cout<<"7D.2 Master Mix, held correction, quiet-end guard, ramp continuity, blend Match and recall passed\n";
    if (!sectionBoundaries<float>() || !sectionBoundaries<double>()) { std::cerr<<"Section validation failed\n"; return 2; }
    std::cout<<"7D.2 paired analyzer boundaries and four independent bypass combinations passed in both precisions\n";
#endif
#if WFAW_DESIGN_LAB
    juce::TemporaryFile profileFile(juce::String(".json"));
    juce::ScopedValueSetter<juce::File> profileScope(wfaw::ui::visualPreferenceOverride(),profileFile.getFile());
    if (!designLabChecks() || !refinementChecks() || !historyBoundaryChecks()) return 2;
    std::cout<<"History boundaries, host recall, conflicting automation and gesture closure passed\n";
    std::cout<<"Profile 03, node hover, responsive controls and folded Global layout passed\n";
#endif
    const bool editorPassed=diagnosticPresets();
    if (!editorPassed)
    {
        std::cerr << "Native diagnostic presets, resizing or bulk edit failed\n";
    }
    if (!clipboardAndLegacy() || !captureReasons())
    {
        std::cerr << "Clipboard, legacy recall or Match status failed\n";
        return 2;
    }
    if (const auto screenshot = juce::SystemStats::getEnvironmentVariable("WFAW_SATURATION_SCREENSHOT", {}); screenshot.isNotEmpty())
    {
        std::unique_ptr<juce::AudioProcessor> plugin(createPluginFilter());
        Preferences settings;
        settings.settings.level = 4;
        settings.settings.regions[0].enabled = true;
        settings.settings.regions[0].model = wfaw::saturation::Model::tape9;
#if WFAW_SATURATION_CANDIDATES
        settings.settings.level=2;
        settings.settings.regions[3]={2200.f,2.f,12.f,.5f,wfaw::saturation::Model::rect,wfaw::routing::Placement::left,true};
        settings.settings.regions[4]={550.f,2.f,12.f,.5f,wfaw::saturation::Model::fuzz,wfaw::routing::Placement::right,true};
        settings.settings.regions[1]={3390.f,1.3f,18.f,.75f,wfaw::saturation::Model::tape9,wfaw::routing::Placement::mid,true};
        settings.settings.regions[2]={140.f,1.6f,12.f,1.f,wfaw::saturation::Model::tape8,wfaw::routing::Placement::stereo,true};
        settings.settings.regions[5]={780.f,2.f,6.f,.5f,wfaw::saturation::Model::symmetric,wfaw::routing::Placement::side,true};
#endif
        if (!configure(*plugin, settings)) return 3;
#if WFAW_DESIGN_LAB
        // Explicit settings for captures only. Do not change factory or migration defaults.
        const auto write=[&](const juce::String& id,float value)
        {
            for (auto* entry : plugin->getParameters())
                if (auto* p=dynamic_cast<juce::RangedAudioParameter*>(entry); p && p->getParameterID()==id)
                {
                    p->setValueNotifyingHost(p->convertTo0to1(value));
                    return true;
                }
            return false;
        };
        const float gains[]{2.4f,-3.6f,7.1f,0.f,-6.1f,3.2f,.2f,2.f};
        for (int i=0;i<8;++i)
        {
            const auto prefix="band.0"+juce::String(i+1)+".";
            if (!write(prefix+"gainDb",gains[i]) || !write(prefix+"shape",i==0 ? 1.f : i==7 ? 2.f : 0.f))
                return 3;
        }
        if (!write("band.03.dynamicEnabled",1.f) || !write("band.03.dynamicRangeDb",-6.f) ||
            !write("band.03.dynamicThresholdDb",-24.f)) return 3;
#endif
        plugin->prepareToPlay(48000., 127);
        OwnedEditor editor(plugin->createEditorAndMakeActive(),EditorCloser{plugin.get()});
#if WFAW_SATURATION_CANDIDATES
        if (!editor) return 3;
        // Actual tap and FFT on a deterministic, harmonically rich synthetic signal.
        RegionGraph* graph{};
        for (auto* child : editor->getChildren())
            if (auto* view=dynamic_cast<RegionGraph*>(child)) graph=view;
        if (!graph) return 3;
        for (auto* child : editor->getChildren())
            if (auto* button=dynamic_cast<juce::ToggleButton*>(child); button && button->getName()=="Post")
            {
                button->setToggleState(true,juce::dontSendNotification);
                if (button->onClick) button->onClick();
            }
        juce::AudioBuffer<float> data(2,127);
        juce::MidiBuffer midi;
        std::uint32_t rng=123;
        double low=0;
        const auto feedSpectrum=[&]
        {
            for (int block=0;block<146;++block)
            {
                for (int i=0;i<127;++i)
                {
                    const auto time=(block*127+i)/48000.;
                    rng=rng*1664525u+1013904223u;
                    low+=.145*(double(rng)/2147483648.-1.-low);
                    double signal=.155*low;
                    for (double hz : {110.,164.81,220.,277.18,329.63})
                        for (int h=1;h<=38;++h)
                            signal+=.058*std::sin(2.*std::numbers::pi*time*hz*h+.71*h*h)/std::pow(h,.91);
                    data.setSample(0,i,float(signal));
                    data.setSample(1,i,float(.87*signal+.06*low));
                }
                plugin->processBlock(data,midi);
            }
        };
        feedSpectrum();
        for (int n=0;n<150 && !graph->pull();++n) juce::Thread::sleep(4);
        if (!graph->pull()) { std::cerr<<"No live saturation spectrum\n"; return 3; }
#endif
        const auto image = editor->createComponentSnapshot(editor->getLocalBounds());
        juce::FileOutputStream stream{juce::File(screenshot)};
        if (!stream.openedOk() || !juce::PNGImageFormat{}.writeImageToStream(image, stream)) return 3;
#if WFAW_SATURATION_CANDIDATES
        const auto capturePage=[&](const char* name,const char* suffix)
        {
            for (auto* c : editor->getChildren())
                if (auto* b=dynamic_cast<juce::TextButton*>(c); b && b->getName()==name && b->onClick)
                {
                    b->onClick();
                    if (!suffix) return true;
                    const auto page=editor->createComponentSnapshot(editor->getLocalBounds());
                    juce::FileOutputStream dest{juce::File(screenshot+suffix)};
                    return dest.openedOk() && juce::PNGImageFormat{}.writeImageToStream(page,dest);
                }
            return false;
        };
        if (!capturePage("Fold inactive regions",".folded.png")
            || !capturePage("Collapse saturation panels",".collapsed.png")
            || !capturePage("Collapse saturation panels",".restored.png")
            || !capturePage("Fold inactive regions",".all-restored.png")) return 3;
       #if WFAW_DESIGN_LAB
        wfaw::ui::EqEditor* eq{};
        for (auto* child : editor->getChildren())
            if (auto* view=dynamic_cast<wfaw::ui::EqEditor*>(child)) eq=view;
        if (!eq) return 3;
        std::uint64_t lastFrame{};
        const auto capture=[&](const char* suffix,int w,int h,float scale=1.f)
        {
            editor->setSize(w,h);
            if (eq->isVisible())
            {
                // A fresh worker frame is required for every EQ size, even after slow PNG writes.
                std::uint64_t frame{};
                for (int attempt=0;attempt<250;++attempt)
                {
                    frame=eq->pollMainSpectrum();
                    if (frame>lastFrame) break;
                    juce::Thread::sleep(4);
                }
                if (frame<=lastFrame) { std::cerr<<"No fresh EQ spectrum "<<suffix<<'\n'; return false; }
                lastFrame=frame;
            }
            const auto start=juce::Time::getMillisecondCounterHiRes();
            const auto page=editor->createComponentSnapshot(editor->getLocalBounds(),true,scale);
            const auto ms=juce::Time::getMillisecondCounterHiRes()-start;
            if (eq->isVisible())
            {
                if (eq->paintedSpectrum()!=lastFrame) return false;
                std::cout<<"Live EQ post spectrum painted, frame "<<lastFrame<<'\n';
            }
            std::cout<<"Native editor snapshot "<<suffix<<" "<<page.getWidth()<<"x"<<page.getHeight()
                     <<" paint_ms="<<ms<<'\n';
            juce::FileOutputStream dest{juce::File(screenshot+suffix)};
            return page.getWidth()==juce::roundToInt(w*scale) && page.getHeight()==juce::roundToInt(h*scale)
                && dest.openedOk() && juce::PNGImageFormat{}.writeImageToStream(page,dest);
        };
        if (!capture(".sat-min.png",800,574) || !capture(".sat-wide.png",1480,900)) return 3;
        editor->setSize(960,663);
        if (!capturePage("EQ page",nullptr) || graph->isVisible() || !eq->isVisible()) return 3;
        auto* post=dynamic_cast<juce::Button*>(eq->findChildWithID("analyzer-post"));
        if (!post || !post->onClick) return 3;
        post->setToggleState(true,juce::dontSendNotification);
        post->onClick();
        feedSpectrum();
        eq->pollDynamics();
        if (!capture(".eq.png",960,663)) return 3;
        const auto button=[&](const char* id){return dynamic_cast<juce::Button*>(eq->findChildWithID(id));};
        auto* select=button("slot-03");
        auto* dock=button("dynamic-expand");
        auto* learn=button("dynamic-learn");
        if (!select || !dock || !learn) return 3;
        select->onClick();
        dock->onClick();
        if (!learn->isVisible() || !learn->isEnabled()) return 3;
        learn->onClick();
        // Keep Learn running with the dock hidden, then check the original circular progress face.
        dock->onClick();
        for (int block=0;block<378;++block)
        {
            for (int i=0;i<127;++i)
            {
                const auto tone=.17f*float(std::sin(2.*std::numbers::pi*250.*(block*127+i)/48000.));
                for (int ch=0;ch<2;++ch) data.setSample(ch,i,tone);
            }
            plugin->processBlock(data,midi);
            if ((block%12)==11) eq->pollDynamics();
        }
        eq->pollDynamics();
        if (!eq->displaysLiveDynamics() || learn->isVisible()) return 3;
        dock->onClick();
        eq->pollDynamics();
        if (!learn->getDescription().contains("50%") || learn->getButtonText()!="Stop")
        {
            std::cerr<<"Dock Learn failed: "<<learn->getDescription()<<'\n';
            return 3;
        }
        if (!capture(".eq-dock.png",1480,900)) return 3;
        learn->onClick();
        feedSpectrum();
        eq->pollDynamics();
        if (!capture(".eq-min.png",800,574)) return 3;
        feedSpectrum();
        eq->pollDynamics();
        if (!capture(".eq-2x.png",960,663,2.f)) return 3;
        dock->onClick();
       #else
        if (!capturePage("EQ page",".eq.png") || graph->isVisible()) return 3;
       #endif
        if (!capturePage("Saturation page",".return.png") || !graph->isVisible()) return 3;
        if (!capturePage("Bypass EQ",".eq-bypassed.png") || !capturePage("Bypass EQ",".eq-enabled.png")
            || !capturePage("Bypass Sat",".sat-bypassed.png") || !capturePage("Bypass Sat",".sat-enabled.png")
            || !capturePage("Full Drive",".full-drive.png")
            || !capturePage("Focused Drive",".focused-drive.png")) return 3;
        editor->setSize(800,574);
        if (!capturePage("Advanced",".advanced.png")) return 3;
#endif
    }
    if (!editorPassed) return 2;
    if (allocations != 0) return 4;
    std::cout << "Linked diagnostic recall/rate/precision cases passed, held Match and pending quality verified\n";
    std::cout << "Complete settings JSON round trip, rejection, repeated paste, undo/redo, legacy state and Match causes passed\n";
}
