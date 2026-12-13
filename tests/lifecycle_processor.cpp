// Engineering 02A, M-A. Lifecycle qualification of the instrumented diagnostic
// processor, linked directly (no VST3 wrapper involved).
//
//   lifecycle_processor                 mandatory assertions
//   lifecycle_processor --characterize  reports present behaviour and asserts none of it
#include "LifecycleTelemetry.h"
#include "SaturationPresets.h"
#include "ThresholdState.h"
#include "TapePerformanceFixtures.h"
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <malloc.h>
#include <new>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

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
void* operator new(std::size_t count, std::align_val_t alignment)
{
    if (watching) ++allocations;
    if (auto* p = _aligned_malloc(std::max(count, std::size_t(1)), std::size_t(alignment))) return p;
    throw std::bad_alloc{};
}
void* operator new[](std::size_t count, std::align_val_t alignment) { return ::operator new(count, alignment); }
void operator delete(void* pointer, std::align_val_t) noexcept { _aligned_free(pointer); }
void operator delete[](void* pointer, std::align_val_t) noexcept { _aligned_free(pointer); }
void operator delete(void* pointer, std::size_t, std::align_val_t) noexcept { _aligned_free(pointer); }
void operator delete[](void* pointer, std::size_t, std::align_val_t) noexcept { _aligned_free(pointer); }

namespace {
using namespace wfaw::saturation_diagnostic;
namespace life = wfaw::lifecycle;
using wfaw::saturation::Model;
using wfaw::routing::Placement;
constexpr auto eqBytes = wfaw::state8::size;
constexpr int maximumBlock = 512;

unsigned failures{};

void expect(bool condition, const std::string& what)
{
    if (condition) return;
    if (++failures <= 60) std::cerr << "FAIL " << what << '\n';
}

using Plugin = std::unique_ptr<juce::AudioProcessor>;
Plugin create() { return Plugin(createPluginFilter()); }

life::Snapshot observe(const juce::AudioProcessor& plugin)
{
    return dynamic_cast<const life::Source&>(plugin).lifecycleSnapshot();
}

Preferences tapes(unsigned level)
{
    Preferences prefs;
    auto& s = prefs.settings;
    s.level = level;
    s.regions[0] = {100.f, 1.4f, 24.f, 1.f, Model::tape9, Placement::stereo, true};
    s.regions[0].tapeOptions.mapping = wfaw::tape::Mapping::anchorC;
    s.regions[2] = {410.f, 2.f, 18.f, .8f, Model::tape8, Placement::left, true};
    s.regions[4] = {3390.f, 1.f, 26.8f, 1.f, Model::tape9, Placement::mid, true};
    s.regions[4].tapeOptions.architecture = wfaw::tape::Architecture::optimized;
    return prefs;
}

wfaw::state::Targets activeEq()
{
    wfaw::state::Targets targets;
    targets.eq.bands[0] = {true, true, {wfaw::dsp::FilterShape::bell, 375., -9., 2.}};
    targets.eq.bands[0].placement = Placement::side;
    targets.eq.bands[1] = {true, true, {wfaw::dsp::FilterShape::highShelf, 2500., 5., .8}};
    targets.eq.bands[1].dynamics.enabled = true;
    targets.eq.bands[1].dynamics.rangeDb = -9.;
    targets.eq.bands[1].dynamics.thresholdDb = -30.;
    targets.outputGainDb = -4.5;
    return targets;
}

juce::MemoryBlock stateBytes(const Preferences& prefs, const wfaw::state::Targets& targets = {})
{
    const auto eq = wfaw::state8::encode(targets);
    if (!eq)
    {
        std::cerr << "Test fixture EQ state is invalid\n";
        std::exit(3);
    }
    juce::MemoryBlock block(eq->data(), eq->size());
    const auto trailer = encode(prefs);
    block.append(trailer.data(), trailer.size());
    return block;
}

void apply(juce::AudioProcessor& plugin, const juce::MemoryBlock& state)
{
    plugin.setStateInformation(state.getData(), int(state.getSize()));
}

juce::MemoryBlock save(juce::AudioProcessor& plugin)
{
    juce::MemoryBlock state;
    plugin.getStateInformation(state);
    return state;
}

std::optional<Preferences> savedPreferences(juce::AudioProcessor& plugin)
{
    const auto state = save(plugin);
    if (state.getSize() != eqBytes + trailerSize) return {};
    return decode({static_cast<const std::uint8_t*>(state.getData()) + eqBytes, trailerSize});
}

template<class T>
void configure(juce::AudioProcessor& plugin, int channels)
{
    auto layout = plugin.getBusesLayout();
    layout.inputBuses.set(0, channels == 1 ? juce::AudioChannelSet::mono() : juce::AudioChannelSet::stereo());
    layout.inputBuses.set(1, juce::AudioChannelSet::disabled());
    layout.outputBuses.set(0, layout.inputBuses[0]);
    expect(plugin.setBusesLayout(layout), "bus layout");
    plugin.setProcessingPrecision(std::is_same_v<T, double>
        ? juce::AudioProcessor::doublePrecision : juce::AudioProcessor::singlePrecision);
    plugin.setNonRealtime(true);
}

void prepare(juce::AudioProcessor& plugin, double rate)
{
    plugin.setRateAndBufferSizeDetails(rate, maximumBlock);
    plugin.prepareToPlay(rate, maximumBlock);
}

template<class T>
T source(unsigned position, int channel)
{
    return T(1.6 * wfaw::tape_performance::signal(position, unsigned(channel)) + (channel == 0 ? .17 : -.11));
}

enum class Path { normal, hostBypass };

// pattern 0 uses full blocks; any other value gives irregular partitions.
template<class T>
std::vector<T> render(juce::AudioProcessor& plugin, int channels, unsigned frames, unsigned pattern,
                      Path path = Path::normal)
{
    std::vector<T> result;
    result.reserve(std::size_t(frames) * unsigned(channels));
    juce::MidiBuffer midi;
    for (unsigned position = 0, block = 0; position < frames; ++block)
    {
        const auto wanted = pattern == 0 ? unsigned(maximumBlock) : 1u + (block * pattern) % 509u;
        const auto count = std::min(frames - position, wanted);
        juce::AudioBuffer<T> audio(channels, int(count));
        for (int c = 0; c < channels; ++c)
            for (unsigned i = 0; i < count; ++i) audio.setSample(c, int(i), source<T>(position + i, c));
        watching = true;
        if (path == Path::normal) plugin.processBlock(audio, midi);
        else plugin.processBlockBypassed(audio, midi);
        watching = false;
        for (unsigned i = 0; i < count; ++i)
            for (int c = 0; c < channels; ++c)
            {
                const auto sample = audio.getSample(c, int(i));
                if (!std::isfinite(sample)) throw std::runtime_error("nonfinite linked processor render");
                result.push_back(sample);
            }
        position += count;
    }
    return result;
}

template<class T>
bool same(const std::vector<T>& a, const std::vector<T>& b)
{
    const auto finite = [](const auto& audio) {
        return std::all_of(audio.begin(), audio.end(), [](T value) { return std::isfinite(value); });
    };
    return a.size() == b.size() && finite(a) && finite(b)
        && std::memcmp(a.data(), b.data(), a.size() * sizeof(T)) == 0;
}

template<class T>
bool delayedInput(const std::vector<T>& output, int channels)
{
    for (std::size_t i = 0; i < output.size(); ++i)
    {
        const auto n = unsigned(i / unsigned(channels));
        const auto c = int(i % unsigned(channels));
        if (!std::isfinite(output[i]) || output[i] != (n >= latency ? source<T>(n - latency, c) : T(0))) return false;
    }
    return true;
}

unsigned window(double rate) { return unsigned(rate * .03) + 1600; }

template<class T>
std::vector<T> freshRender(const juce::MemoryBlock& state, double rate, int channels, unsigned pattern)
{
    auto plugin = create();
    configure<T>(*plugin, channels);
    apply(*plugin, state);
    prepare(*plugin, rate);
    return render<T>(*plugin, channels, window(rate), pattern);
}

void fixedLatency(juce::AudioProcessor& plugin, double preparedRate, const std::string& id)
{
    expect(plugin.getLatencySamples() == int(latency), id + " reported latency");
    const auto tail = preparedRate > 0 ? 2. * latency / preparedRate : 0.;
    expect(plugin.getTailLengthSeconds() == tail, id + " tail length");
}

// P1: counts, order and the separation of attempted, successful and prepared.
void countsAndOrder()
{
    auto plugin = create();
    auto s = observe(*plugin);
    expect(s.events == 0 && s.prepareAttempts == 0 && s.releases == 0 && s.resets == 0 && !s.prepared, "P1 initial");
    fixedLatency(*plugin, 0, "P1 initial");
    plugin->reset(); // before any preparation
    configure<float>(*plugin, 2);
    prepare(*plugin, 48000.);
    s = observe(*plugin);
    expect(s.prepared && s.prepareAttempts == 1 && s.prepareCompletions == 1 && s.prepareSuccesses == 1, "P1 prepare");
    expect(s.lastSuccess.sampleRate == 48000. && s.lastSuccess.maximumBlock == maximumBlock
           && s.lastSuccess.channels == 2 && !s.lastSuccess.doublePrecision && s.lastSuccess.offline, "P1 record");
    fixedLatency(*plugin, 48000., "P1 prepared");
    render<float>(*plugin, 2, 2000, 73);
    plugin->reset();
    fixedLatency(*plugin, 48000., "P1 reset");
    plugin->releaseResources();
    fixedLatency(*plugin, 0, "P1 released");
    s = observe(*plugin);
    expect(!s.prepared && s.released && s.releases == 1 && s.resets == 2 && s.unpreparedBlocks == 0, "P1 release");
    expect(s.historyCount == 3 && s.history[0].event == life::Event::prepareBegin && s.history[0].resets == 1
           && s.history[1].event == life::Event::prepareAccepted && s.history[2].event == life::Event::release
           && s.history[2].resets == 2, "P1 history");
    render<float>(*plugin, 2, 64, 0);
    expect(observe(*plugin).unpreparedBlocks == 1, "P1 block after release");
}

// P2: restoration before preparation, in each call order.
void restoreThenPrepare()
{
    for (unsigned level = 0; level < 6; ++level)
    {
        const auto state = stateBytes(tapes(level));
        const auto check = [&](juce::AudioProcessor& plugin, const std::string& id)
        {
            const auto s = observe(plugin);
            expect(s.requested == level && s.reportedActive == level && s.prepared, id + " factor " + std::to_string(level));
            expect(s.lastRestore.result == life::Restore::current && s.lastRestore.bytes == state.getSize(), id + " record");
        };
        auto early = create();
        apply(*early, state); // before layout and precision
        configure<float>(*early, 2);
        prepare(*early, 48000.);
        check(*early, "P2 before layout");
        auto between = create();
        configure<float>(*between, 2);
        prepare(*between, 48000.);
        between->releaseResources();
        apply(*between, state);
        expect(!observe(*between).lastRestore.prepared, "P2 restore while released");
        prepare(*between, 48000.);
        check(*between, "P2 between release and prepare");
        auto twice = create();
        configure<float>(*twice, 2);
        apply(*twice, stateBytes(tapes((level + 1) % 6)));
        apply(*twice, state);
        prepare(*twice, 48000.);
        check(*twice, "P2 last restore wins");
        const auto expected = freshRender<float>(state, 48000., 2, 73);
        expect(same(expected, render<float>(*early, 2, window(48000.), 73)), "P2 audio before layout");
        expect(same(expected, render<float>(*between, 2, window(48000.), 73)), "P2 audio between");
        expect(same(expected, render<float>(*twice, 2, window(48000.), 73)), "P2 audio twice");
    }
}

// P3: a restore while prepared stays pending until the next preparation.
void restoreWhilePrepared()
{
    const auto original = stateBytes(tapes(0)), changed = stateBytes(tapes(4));
    auto control = create(), plugin = create();
    for (auto* p : {control.get(), plugin.get()})
    {
        configure<float>(*p, 2);
        apply(*p, original);
        prepare(*p, 48000.);
    }
    apply(*plugin, changed);
    auto s = observe(*plugin);
    expect(s.requested == 4 && s.reportedActive == 0 && s.prepared && s.lastRestore.prepared, "P3 pending");
    expect(same(render<float>(*control, 2, 6000, 73), render<float>(*plugin, 2, 6000, 73)),
           "P3 a pending factor changed the audio");
    plugin->reset();
    expect(observe(*plugin).reportedActive == 0, "P3 reset activated a pending factor");
    plugin->releaseResources();
    expect(observe(*plugin).reportedActive == 0, "P3 release activated a pending factor");
    prepare(*plugin, 48000.);
    expect(observe(*plugin).reportedActive == 4, "P3 preparation did not activate");
    expect(same(freshRender<float>(changed, 48000., 2, 73), render<float>(*plugin, 2, window(48000.), 73)),
           "P3 activated audio differs from a fresh instance");
    apply(*plugin, stateBytes(tapes(1)));
    prepare(*plugin, 48000.); // without a release
    expect(observe(*plugin).reportedActive == 1 && observe(*plugin).releases == 1, "P3 prepare without release");
}

// P4: every restoration outcome; rejection leaves the saved state untouched.
void restoreOutcomes()
{
    auto plugin = create();
    const auto good = stateBytes(tapes(3), activeEq());
    apply(*plugin, good);
    const auto before = save(*plugin);
    std::uint64_t rejected{};
    const auto rejects = [&](const void* data, int size, life::Restore outcome, const std::string& id)
    {
        plugin->setStateInformation(data, size);
        const auto s = observe(*plugin);
        expect(s.lastRestore.result == outcome && s.restoresRejected == ++rejected, id + " outcome");
        expect(save(*plugin) == before, id + " changed the state");
    };
    rejects(nullptr, 0, life::Restore::rejectedEmpty, "P4 null");
    rejects(good.getData(), 0, life::Restore::rejectedEmpty, "P4 zero size");
    auto bad = good;
    static_cast<std::uint8_t*>(bad.getData())[eqBytes + tag.size()] = 255;
    rejects(bad.getData(), int(bad.getSize()), life::Restore::rejectedTrailer, "P4 trailer");
    bad = good;
    static_cast<std::uint8_t*>(bad.getData())[0] = 'X';
    rejects(bad.getData(), int(bad.getSize()), life::Restore::rejectedEq, "P4 EQ");
    rejects(good.getData(), int(good.getSize()) - 1, life::Restore::rejectedEq, "P4 truncated");
    bad = good;
    const std::uint8_t extra{};
    bad.append(&extra, 1);
    rejects(bad.getData(), int(bad.getSize()), life::Restore::rejectedEq, "P4 trailing byte");

    // Version 1 trailer, as built by the Phase 7A migration test.
    auto defaults = create();
    const auto initial = save(*defaults);
    const auto* current = static_cast<const std::uint8_t*>(initial.getData()) + eqBytes;
    juce::MemoryBlock legacy(initial.getData(), eqBytes);
    std::array<std::uint8_t, legacyTrailerSize> trailer{};
    std::copy_n(current, 8, trailer.begin());
    trailer[4] = 1;
    for (unsigned i = 0; i < wfaw::saturation::regionCount; ++i)
        std::copy_n(current + 8 + 21 * i, 19, trailer.begin() + 8 + 19 * i);
    legacy.append(trailer.data(), trailer.size());
    apply(*plugin, legacy);
    expect(observe(*plugin).lastRestore.result == life::Restore::legacyTrailer, "P4 legacy trailer");
    plugin->setStateInformation(good.getData(), int(eqBytes));
    expect(observe(*plugin).lastRestore.result == life::Restore::eqOnlyDefaults, "P4 EQ only");
    apply(*plugin, good);
    const auto s = observe(*plugin);
    expect(s.lastRestore.result == life::Restore::current && s.restoresAccepted == 4, "P4 current");
}

// P5: precision changes through preparation, and the mid-stream switch.
template<class First, class Second>
void precisionThroughPrepare()
{
    const auto state = stateBytes(tapes(2), activeEq());
    auto plugin = create();
    configure<First>(*plugin, 2);
    apply(*plugin, state);
    prepare(*plugin, 48000.);
    render<First>(*plugin, 2, window(48000.), 73);
    plugin->releaseResources();
    configure<Second>(*plugin, 2);
    prepare(*plugin, 48000.);
    expect(observe(*plugin).lastSuccess.doublePrecision == std::is_same_v<Second, double>, "P5 recorded precision");
    expect(same(freshRender<Second>(state, 48000., 2, 73), render<Second>(*plugin, 2, window(48000.), 73)),
           "P5 re-prepared at " + std::to_string(sizeof(Second) * 8) + " bits");
}

void precisionMidStream()
{
    auto plugin = create();
    configure<float>(*plugin, 2);
    apply(*plugin, stateBytes(tapes(4)));
    prepare(*plugin, 48000.);
    render<float>(*plugin, 2, 4000, 73);
    render<double>(*plugin, 2, 4000, 73);
    const auto s = observe(*plugin);
    expect(s.precisionSwitches == 1 && s.reportedActive == 4 && s.prepareAttempts == 1, "P5 mid-stream switch");
}

// P6: the full chain re-prepared on one instance equals a fresh instance.
template<class T>
void fullChain()
{
    for (int channels : {1, 2})
        for (unsigned level : {0u, 2u, 5u})
        {
            const auto state = stateBytes(tapes(level), activeEq());
            auto plugin = create();
            configure<T>(*plugin, channels);
            apply(*plugin, state);
            for (double rate : {48000., 96000., 48000., 44100., 48000.})
            {
                plugin->releaseResources();
                prepare(*plugin, rate);
                fixedLatency(*plugin, rate, "P6");
                expect(same(freshRender<T>(state, rate, channels, 73), render<T>(*plugin, channels, window(rate), 73)),
                       "P6 factor " + std::to_string(1u << level) + " rate " + std::to_string(rate)
                       + " channels " + std::to_string(channels) + " bits " + std::to_string(sizeof(T) * 8));
            }
        }
    // Saturation with a flat EQ is independent of callback partitions.
    const auto flat = stateBytes(tapes(3));
    const auto full = freshRender<T>(flat, 48000., 2, 0);
    for (unsigned pattern : {1u, 73u, 211u})
        expect(same(full, freshRender<T>(flat, 48000., 2, pattern)), "P6 partition pattern " + std::to_string(pattern));
}

// Neutral, Mix zero, both bypass forms and held gain across preparations.
template<class T>
void transparency()
{
    for (unsigned level = 0; level < 6; ++level)
    {
        auto neutral = tapes(level);
        neutral.settings.neutral = true;
        auto dry = tapes(level);
        for (auto& region : dry.settings.regions) region.mix = 0.f;
        wfaw::state::Targets bypassedEq = activeEq();
        bypassedEq.eq.bypass = true;
        const std::array states{stateBytes(neutral), stateBytes(dry), stateBytes(tapes(level), bypassedEq)};
        constexpr const char* names[]{"Neutral", "Mix zero", "bypass parameter"};
        auto plugin = create();
        configure<T>(*plugin, 2);
        for (unsigned i = 0; i < states.size(); ++i)
        {
            apply(*plugin, states[i]);
            for (unsigned cycle = 0; cycle < 2; ++cycle)
            {
                prepare(*plugin, 48000.);
                expect(delayedInput(render<T>(*plugin, 2, window(48000.), 73), 2),
                       std::string(names[i]) + " factor " + std::to_string(1u << level));
            }
        }
        apply(*plugin, stateBytes(tapes(level)));
        prepare(*plugin, 48000.);
        expect(delayedInput(render<T>(*plugin, 2, window(48000.), 73, Path::hostBypass), 2),
               "host bypass factor " + std::to_string(1u << level));
    }
}

template<class T>
bool nearlyDelayedAndScaled(const std::vector<T>& output, double db)
{
    const auto scale = std::pow(10., db / 20.);
    for (std::size_t i = 0; i < output.size(); ++i)
    {
        const auto n = unsigned(i / 2);
        const auto wanted = n >= latency ? double(source<T>(n - latency, int(i % 2))) * scale : 0.;
        if (!std::isfinite(output[i]) ||
            std::abs(double(output[i]) - wanted) > 4. * std::numeric_limits<T>::epsilon() * std::abs(wanted)) return false;
    }
    return true;
}

// P7: held corrections survive re-preparation.
void restoredHeldGain()
{
    auto prefs = tapes(2);
    for (auto& region : prefs.settings.regions) region.mix = 0.f;
    prefs.settings.compensation = true;
    prefs.held = 6.f;
    auto plugin = create();
    configure<double>(*plugin, 2);
    apply(*plugin, stateBytes(prefs));
    for (double rate : {48000., 96000., 48000.})
    {
        plugin->releaseResources();
        prepare(*plugin, rate);
        expect(nearlyDelayedAndScaled(render<double>(*plugin, 2, window(rate), 73), 6.), "P7 saturation held audio");
        const auto saved = savedPreferences(*plugin);
        expect(saved && saved->held == 6.f, "P7 saturation held state");
    }

    auto targets = activeEq();
    targets.eq.bands[0].placement = Placement::stereo; // a routed hold is tied to a channel count
    targets.outputGainDb = 0.;
    targets.autoGain = true;
    targets.held.db = -3.5;
    targets.held.valid = true;
    const auto state = stateBytes(tapes(1), targets);
    auto automatic = create();
    configure<float>(*automatic, 2);
    apply(*automatic, state);
    for (double rate : {48000., 96000., 48000.})
    {
        automatic->releaseResources();
        prepare(*automatic, rate);
        expect(same(freshRender<float>(state, rate, 2, 73), render<float>(*automatic, 2, window(rate), 73)),
               "P7 EQ Auto Gain audio");
        const auto bytes = save(*automatic);
        const auto restored = wfaw::state8::decode({static_cast<const std::uint8_t*>(bytes.getData()), eqBytes});
        expect(restored && restored->held.valid && restored->held.db == -3.5, "P7 EQ Auto Gain held state");
    }
}

// P7: a correction measured on the audio thread is retained by re-preparation.
void measuredHeldGain()
{
    auto prefs = tapes(0);
    prefs.settings.compensation = true;
    auto plugin = create();
    configure<float>(*plugin, 2);
    plugin->setNonRealtime(false); // Match is cancelled offline
    apply(*plugin, stateBytes(prefs));
    prepare(*plugin, 48000.);
    render<float>(*plugin, 2, 4000, 0);
    std::unique_ptr<juce::AudioProcessorEditor> editor(plugin->createEditorAndMakeActive());
    if (!editor) { expect(false, "P7 Match editor creation"); return; }
    bool pressed{};
    for (auto* child : editor->getChildren())
        if (auto* button = dynamic_cast<juce::TextButton*>(child))
            if (button->getButtonText() == "Match" && button->onClick)
            {
                button->onClick();
                pressed = true;
            }
    expect(pressed, "P7 Match control missing");
    render<float>(*plugin, 2, 150000, 0);
    editor.reset();
    const auto measured = savedPreferences(*plugin);
    expect(measured && measured->held != 0.f, "P7 Match produced no correction");
    if (!measured) return;
    plugin->releaseResources();
    prepare(*plugin, 48000.);
    const auto retained = savedPreferences(*plugin);
    expect(retained && retained->held == measured->held, "P7 measured correction lost by preparation");
    const auto state = save(*plugin);
    auto reference = create();
    configure<float>(*reference, 2);
    reference->setNonRealtime(false);
    apply(*reference, state);
    prepare(*reference, 48000.);
    expect(same(render<float>(*reference, 2, 6000, 73), render<float>(*plugin, 2, 6000, 73)),
           "P7 re-prepared measured correction differs from a recalled one");
}

const std::array<double, 7> unsupportedRates{0., -48000., std::numeric_limits<double>::quiet_NaN(),
    std::numeric_limits<double>::infinity(), 7999., 384001., 768000.};

// P8: telemetry, latency reporting and recovery around unsupported rates.
void unsupported()
{
    const auto state = stateBytes(tapes(3));
    const auto expected = freshRender<float>(state, 48000., 2, 73);
    for (auto rate : unsupportedRates)
    {
        auto plugin = create();
        configure<float>(*plugin, 2);
        apply(*plugin, state);
        prepare(*plugin, 48000.);
        prepare(*plugin, rate);
        auto s = observe(*plugin);
        const auto id = "P8 rate " + std::to_string(rate);
        expect(!s.prepared && s.prepareAttempts == 2 && s.prepareCompletions == 2 && s.prepareSuccesses == 1
               && s.lastSuccess.sampleRate == 48000., id + " record");
        expect(s.history[s.historyCount - 1].event == life::Event::prepareRejected, id + " history");
        fixedLatency(*plugin, 0, id);
        render<float>(*plugin, 2, maximumBlock, 0);
        expect(observe(*plugin).unpreparedBlocks == 1, id + " unprepared block count");
        prepare(*plugin, 48000.);
        expect(observe(*plugin).prepared, id + " recovery");
        expect(same(expected, render<float>(*plugin, 2, window(48000.), 73)), id + " recovered audio");
    }
    for (double rate : {8000., 384000.})
    {
        auto plugin = create();
        configure<float>(*plugin, 2);
        prepare(*plugin, rate);
        expect(observe(*plugin).prepared, "P8 boundary " + std::to_string(rate));
        fixedLatency(*plugin, rate, "P8 boundary");
    }
}

// P10: no C++ allocation in processing, host bypass or reset.
void allocationFree()
{
    auto plugin = create();
    configure<float>(*plugin, 2);
    apply(*plugin, stateBytes(tapes(5), activeEq()));
    prepare(*plugin, 48000.);
    allocations = 0;
    render<float>(*plugin, 2, 4000, 73);
    render<float>(*plugin, 2, 2000, 73, Path::hostBypass);
    render<double>(*plugin, 2, 2000, 73);
    watching = true;
    plugin->reset();
    watching = false;
    plugin->releaseResources();
    render<float>(*plugin, 2, 64, 0);
    expect(allocations == 0, "P10 allocations: " + std::to_string(allocations));
}

// P11: offline blocks with a pending factor are counted, never switched.
void offlinePending()
{
    auto plugin = create();
    configure<float>(*plugin, 2);
    apply(*plugin, stateBytes(tapes(0)));
    prepare(*plugin, 48000.);
    apply(*plugin, stateBytes(tapes(3)));
    render<float>(*plugin, 2, 5 * maximumBlock, 0);
    auto s = observe(*plugin);
    expect(s.offlinePendingBlocks == 5 && s.reportedActive == 0 && s.requested == 3, "P11 offline pending");
    plugin->setNonRealtime(false);
    render<float>(*plugin, 2, maximumBlock, 0);
    plugin->setNonRealtime(true);
    expect(observe(*plugin).offlinePendingBlocks == 5, "P11 realtime blocks were counted");
    prepare(*plugin, 48000.);
    render<float>(*plugin, 2, maximumBlock, 0);
    s = observe(*plugin);
    expect(s.offlinePendingBlocks == 5 && s.reportedActive == 3, "P11 after preparation");
}

// P12: the editor line, and an editor kept open across release and preparation.
void editorLine()
{
    auto plugin = create();
    configure<float>(*plugin, 2);
    prepare(*plugin, 48000.);
    const auto line = [](juce::AudioProcessorEditor& editor) -> juce::Label*
    {
        for (auto* child : editor.getChildren())
            if (child->getName() == "Lifecycle status") return dynamic_cast<juce::Label*>(child);
        return nullptr;
    };
    std::unique_ptr<juce::AudioProcessorEditor> editor(plugin->createEditorAndMakeActive());
    if (!editor) { expect(false, "P12 editor creation"); return; }
    auto* label = line(*editor);
    expect(label != nullptr, "P12 label");
    if (!label) return;
    expect(label->getText() == "Ready 48000 Hz | prep 1/1 | state none", "P12 text " + label->getText().toStdString());
    for (auto size : {juce::Point<int>{800, 574}, juce::Point<int>{1500, 1034}})
    {
        editor->setSize(size.x, size.y);
        expect(label->isVisible() && !label->getBounds().isEmpty() && editor->getLocalBounds().contains(label->getBounds()),
               "P12 bounds");
        juce::GlyphArrangement glyphs;
        glyphs.addLineOfText(label->getFont(), "Rejected 768000 Hz | prep 1234/12345 | state legacyTrailer", 0.f, 0.f);
        const auto textArea = label->getBorderSize().subtractedFrom(label->getLocalBounds());
        expect(glyphs.getBoundingBox(0, -1, true).getWidth() <= float(textArea.getWidth())
               && label->getFont().getHeight() <= float(textArea.getHeight()), "P12 legible at resize limits");
    }
    plugin->releaseResources();
    prepare(*plugin, 96000.);
    plugin->editorBeingDeleted(editor.get());
    editor.reset();
    editor.reset(plugin->createEditorAndMakeActive());
    if (!editor) { expect(false, "P12 editor reopen"); return; }
    label = line(*editor);
    expect(label && label->getText() == "Ready 96000 Hz | prep 2/2 | state none", "P12 after re-preparation");
}

// F1 to F5 and full-chain partition dependence: reported, never asserted.
void characterize()
{
    {
        const auto state = stateBytes(tapes(3), activeEq());
        std::cout << "OBSERVE full chain with irregular partitions "
                  << (same(freshRender<double>(state, 48000., 2, 0), freshRender<double>(state, 48000., 2, 73))
                          ? "equals" : "differs from")
                  << " full blocks\n";
    }
    for (auto rate : unsupportedRates)
    {
        auto plugin = create();
        configure<float>(*plugin, 2);
        apply(*plugin, stateBytes(tapes(3)));
        prepare(*plugin, rate);
        const auto output = render<float>(*plugin, 2, 1000, 0);
        bool undelayed = true;
        for (std::size_t i = 0; i < output.size(); ++i)
            undelayed = undelayed && output[i] == source<float>(unsigned(i / 2), int(i % 2));
        const auto s = observe(*plugin);
        std::cout << "OBSERVE F1 rate " << rate << ": output " << (undelayed ? "is the undelayed input" : "differs from the input")
                  << " while latency reports " << plugin->getLatencySamples() << '\n';
        std::cout << "OBSERVE F2 rate " << rate << ": prepared=" << s.prepared << " reportedActive=" << s.reportedActive
                  << " requested=" << s.requested << '\n';
    }
    {
        auto plugin = create();
        const auto good = stateBytes(tapes(3));
        plugin->setStateInformation(good.getData(), int(good.getSize()) - 1);
        std::cout << "OBSERVE F3 truncated state: setStateInformation returns no status; telemetry says "
                  << life::name(observe(*plugin).lastRestore.result) << '\n';
        apply(*plugin, good);
        plugin->setStateInformation(good.getData(), int(eqBytes));
        std::cout << "OBSERVE F4 EQ-only state after requesting 8x: requested level is now " << observe(*plugin).requested << '\n';
    }
    {
        auto plugin = create();
        configure<float>(*plugin, 2);
        auto prefs = tapes(4);
        prefs.settings.neutral = true;
        apply(*plugin, stateBytes(prefs));
        prepare(*plugin, 48000.);
        render<float>(*plugin, 2, 2000, 0);
        const auto switched = render<double>(*plugin, 2, 1000, 0);
        unsigned zeros{};
        while (zeros < 1000 && switched[std::size_t(zeros) * 2] == 0.) ++zeros;
        std::cout << "OBSERVE F5 float to double without preparation: " << zeros << " leading zero samples\n";
    }
}
}

int main(int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI gui;
    if (argc == 2 && std::string_view(argv[1]) == "--characterize")
    {
        characterize();
        return 0;
    }
    const auto run = [&](const char* name, auto test)
    {
        if (argc == 3 && std::string_view(argv[1]) == "--case" && std::string_view(argv[2]) != name) return;
        std::cout << "linked,begin," << name << std::endl;
        test();
        std::cout << "linked,end," << name << std::endl;
    };
    run("counts", countsAndOrder);
    run("restoreBefore", restoreThenPrepare);
    run("restoreWhilePrepared", restoreWhilePrepared);
    run("restoreOutcomes", restoreOutcomes);
    run("floatToDouble", precisionThroughPrepare<float, double>);
    run("doubleToFloat", precisionThroughPrepare<double, float>);
    run("midstreamPrecision", precisionMidStream);
    run("floatFullChain", fullChain<float>);
    run("doubleFullChain", fullChain<double>);
    run("floatTransparency", transparency<float>);
    run("doubleTransparency", transparency<double>);
    run("restoredHeldGain", restoredHeldGain);
    run("measuredHeldGain", measuredHeldGain);
    run("unsupported", unsupported);
    run("allocation", allocationFree);
    run("offlinePending", offlinePending);
    run("editorLine", editorLine);
    if (failures)
    {
        std::cerr << failures << " lifecycle assertions failed\n";
        return 1;
    }
    std::cout << "Processor lifecycle telemetry, restore order, precision, re-preparation and transparency assertions passed\n";
}
