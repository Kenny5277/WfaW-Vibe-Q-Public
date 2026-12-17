// Engineering 02A, M-A. Hosted VST3 lifecycle qualification.
//
//   lifecycle_vst3 <baseline diagnostic.vst3> <instrumented diagnostic.vst3>
//
// The baseline is the saturation diagnostic built without lifecycle telemetry.
// Plug-in telemetry cannot be read across the VST3 boundary, so the program
// keeps its own journal of the calls it makes and identifies the factor that
// is audibly active by matching audio against freshly prepared instances.
// Nothing is written to files by the plug-in; redirect stdout to keep the log.
#include "SaturationClipboard.h"
#include "TapePerformanceFixtures.h"
#include <algorithm>
#include <array>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace wfaw::saturation_diagnostic;
using wfaw::saturation::Model;
using wfaw::routing::Placement;
constexpr int hostedBlock = 127;

bool failed(const std::string& what)
{
    std::cerr << "FAIL " << what << '\n';
    return false;
}

// Flushed line by line so the last call survives if the process terminates.
void journal(const std::string& call) { std::cout << "host," << call << std::endl; }
void invoke(const std::string& call, auto&& action)
{
    journal("begin," + call);
    action();
    journal("end," + call);
}

struct Host
{
    Host() { formats.addFormat(std::make_unique<juce::VST3PluginFormat>()); }

    std::unique_ptr<juce::AudioPluginInstance> open(const char* path)
    {
        juce::OwnedArray<juce::PluginDescription> types;
        formats.getFormat(0)->findAllTypesForFile(
            types, juce::File::getCurrentWorkingDirectory().getChildFile(path).getFullPathName());
        if (types.size() != 1)
        {
            std::cerr << "Could not scan one VST3 class at " << path << '\n';
            return {};
        }
        juce::String error;
        std::unique_ptr<juce::AudioPluginInstance> instance;
        // JUCE initializes and prepares hosted instances on creation.
        invoke(std::string("open (JUCE initialization and activation),") + path,
               [&] { instance = formats.createPluginInstance(*types[0], 48000, hostedBlock, error); });
        if (!instance) std::cerr << error << '\n';
        return instance;
    }

    juce::AudioPluginFormatManager formats;
};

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

// Replace the saturation trailer inside the wrapper's component state.
std::optional<juce::MemoryBlock> hostedState(juce::AudioPluginInstance& plugin, const Preferences* prefs,
                                           Preferences* saved = nullptr)
{
    juce::MemoryBlock state, binary;
    plugin.getStateInformation(state);
    auto xml = juce::AudioProcessor::getXmlFromBinary(state.getData(), int(state.getSize()));
    auto* component = xml ? xml->getChildByName("IComponent") : nullptr;
    if (!component || !binary.fromBase64Encoding(component->getAllSubText())) return {};
    auto* begin = static_cast<std::uint8_t*>(binary.getData());
    auto* end = begin + binary.getSize();
    auto* at = std::search(begin, end, tag.begin(), tag.end());
    if (std::size_t(end - at) < trailerSize) return {};
    const auto original = decode({at, trailerSize});
    if (!original) return {};
    if (saved) *saved = *original;
    if (!prefs) return state;
    const auto trailer = encode(*prefs);
    std::copy(trailer.begin(), trailer.end(), at);
    component->deleteAllChildElements();
    component->addTextElement(binary.toBase64Encoding());
    juce::AudioProcessor::copyXmlToBinary(*xml, state);
    return state;
}

bool restore(juce::AudioPluginInstance& plugin, const Preferences& prefs)
{
    const auto state = hostedState(plugin, &prefs);
    if (!state) return failed("could not build a hosted state");
    invoke("setState level " + std::to_string(prefs.settings.level),
           [&] { plugin.setStateInformation(state->getData(), int(state->getSize())); });
    Preferences readback;
    if (!hostedState(plugin, nullptr, &readback) || readback.settings != prefs.settings || readback.held != prefs.held)
        return failed("state restoration readback differs");
    journal("verified,restore readback");
    return true;
}

template<class T>
bool prepare(juce::AudioPluginInstance& plugin, double rate, int channels)
{
    constexpr bool useDouble = std::is_same_v<T, double>;
    auto layout = plugin.getBusesLayout();
    if (layout.inputBuses.size() != 2 || layout.outputBuses.size() != 1
        || (useDouble && !plugin.supportsDoublePrecisionProcessing()))
        return failed("unexpected bus count or precision support");
    layout.inputBuses.set(0, channels == 1 ? juce::AudioChannelSet::mono() : juce::AudioChannelSet::stereo());
    layout.inputBuses.set(1, juce::AudioChannelSet::disabled());
    layout.outputBuses.set(0, layout.inputBuses[0]);
    bool layoutAccepted{};
    invoke("setBusesLayout", [&] { layoutAccepted = plugin.setBusesLayout(layout); });
    if (!layoutAccepted) return failed("bus layout rejected");
    invoke("setProcessingPrecision", [&] {
        plugin.setProcessingPrecision(useDouble ? juce::AudioProcessor::doublePrecision : juce::AudioProcessor::singlePrecision);
    });
    plugin.setNonRealtime(true);
    plugin.setRateAndBufferSizeDetails(rate, hostedBlock);
    invoke("prepare / activate rate " + std::to_string(int(rate)) + " channels " + std::to_string(channels)
            + " bits " + std::to_string(sizeof(T) * 8), [&] { plugin.prepareToPlay(rate, hostedBlock); });
    if (plugin.getLatencySamples() != int(latency))
        return failed("reported latency " + std::to_string(plugin.getLatencySamples()));
    return true;
}

void release(juce::AudioPluginInstance& plugin)
{
    invoke("release / deactivate", [&] { plugin.releaseResources(); });
}

template<class T>
std::vector<T> render(juce::AudioPluginInstance& plugin, int channels)
{
    const unsigned frames = unsigned(plugin.getSampleRate() * .03) + 1600;
    journal("begin,render " + std::to_string(frames) + " frames");
    std::vector<T> result;
    juce::MidiBuffer midi;
    for (unsigned position = 0, block = 0; position < frames; ++block)
    {
        const auto count = std::min(frames - position, 1u + (block * 73u) % unsigned(hostedBlock));
        juce::AudioBuffer<T> audio(channels, int(count));
        for (int c = 0; c < channels; ++c)
            for (unsigned i = 0; i < count; ++i)
                audio.setSample(c, int(i), T(1.6 * wfaw::tape_performance::signal(position + i, unsigned(c))
                                             + (c == 0 ? .17 : -.11)));
        plugin.processBlock(audio, midi);
        for (unsigned i = 0; i < count; ++i)
            for (int c = 0; c < channels; ++c) result.push_back(audio.getSample(c, int(i)));
        position += count;
    }
    journal("end,render " + std::to_string(frames) + " frames");
    if (!std::all_of(result.begin(), result.end(), [](T value) { return std::isfinite(value); }))
        throw std::runtime_error("nonfinite hosted render");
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

// A newly opened host instance, released after JUCE's initial preparation.
template<class T>
std::optional<std::vector<T>> fresh(Host& host, const char* path, const Preferences& prefs, double rate, int channels)
{
    const auto plugin = host.open(path);
    if (!plugin) return {};
    release(*plugin);
    if (!restore(*plugin, prefs) || !prepare<T>(*plugin, rate, channels)) return {};
    return render<T>(*plugin, channels);
}

// H1: one lifecycle script, performed identically on both builds.
template<class T>
bool script(juce::AudioPluginInstance& plugin, int channels, std::vector<std::vector<T>>& output)
{
    const auto capture = [&] { output.push_back(render<T>(plugin, channels)); };
    release(plugin);
    if (!restore(plugin, tapes(0)) || !prepare<T>(plugin, 48000., channels)) return false;
    capture();
#if WFAW_TEST_LIVE_QUALITY
    // Keep H1 on the same effective factor in both versions. H3 exercises the changed boundary.
    if (!restore(plugin, tapes(0))) return false;
#else
    if (!restore(plugin, tapes(3))) return false; // pending while prepared
#endif
    capture();
    invoke("reset", [&] { plugin.reset(); });
    capture();
    release(plugin);
#if WFAW_TEST_LIVE_QUALITY
    if (!restore(plugin, tapes(3))) return false;
#endif
    if (!prepare<T>(plugin, 48000., channels)) return false;
    capture();
    // Every hosted preparation follows a release. JUCE's VST3 host may ignore
    // prepareToPlay on an active instance, so lifecycle_processor covers
    // preparation without a release.
    release(plugin);
    if (!prepare<T>(plugin, 96000., channels)) return false;
    capture();
    release(plugin);
    if (!restore(plugin, tapes(5)) || !prepare<T>(plugin, 44100., channels)) return false;
    capture();
    release(plugin);
    if (!prepare<T>(plugin, 48000., channels)) return false;
    capture();
    invoke("reset", [&] { plugin.reset(); });
    capture();
    return true;
}

template<class T>
bool matchesBaseline(Host& host, const char* baseline, const char* candidate, int channels)
{
    const auto a = host.open(baseline), b = host.open(candidate);
    if (!a || !b) return false;
    std::vector<std::vector<T>> expected, actual;
    if (!script<T>(*a, channels, expected) || !script<T>(*b, channels, actual)) return false;
    for (std::size_t i = 0; i < expected.size(); ++i)
        if (!same(expected[i], actual[i]))
            return failed("H1 segment " + std::to_string(i) + " differs from the baseline, channels "
                          + std::to_string(channels) + " bits " + std::to_string(sizeof(T) * 8));
    return true;
}

// H2 and H4: repeated preparation and a rate cycle against fresh instances.
template<class T>
bool repeatedPreparation(Host& host, const char* path, int channels)
{
    const auto plugin = host.open(path);
    if (!plugin) return false;
    const auto prefs = tapes(5);
    release(*plugin);
    if (!restore(*plugin, prefs)) return false;
    for (double rate : {48000., 48000., 96000., 192000., 48000., 44100., 48000.})
    {
        release(*plugin);
        if (!prepare<T>(*plugin, rate, channels)) return false;
        const auto expected = fresh<T>(host, path, prefs, rate, channels);
        if (!expected) return false;
        if (!same(*expected, render<T>(*plugin, channels)))
            return failed("H2 reused instance differs from fresh at " + std::to_string(int(rate)));
        invoke("reset", [&] { plugin->reset(); });
        if (plugin->getLatencySamples() != int(latency)) return failed("H4 latency after reset");
        render<T>(*plugin, channels);
    }
    return true;
}

// H3: which factor is audibly active after each order of restore and prepare.
bool activation(Host& host, const char* path)
{
    std::vector<std::vector<float>> references;
    for (unsigned level = 0; level < 6; ++level)
    {
        auto output = fresh<float>(host, path, tapes(level), 48000., 2);
        if (!output) return false;
        for (const auto& earlier : references)
            if (same(earlier, *output)) return failed("H3 two factors are indistinguishable by this fixture");
        references.push_back(std::move(*output));
    }
    const auto inferred = [&](const std::vector<float>& output)
    {
        for (int level = 0; level < 6; ++level)
            if (same(references[std::size_t(level)], output)) return level;
        return -1;
    };
    const auto plugin = host.open(path);
    if (!plugin) return false;
    const auto expectLevel = [&](int expected, const char* step)
    {
        const auto level = inferred(render<float>(*plugin, 2));
        journal(std::string("inferred level ") + std::to_string(level) + " at " + step);
        return level == expected || failed(std::string("H3 ") + step);
    };

    release(*plugin);
    if (!restore(*plugin, tapes(2)) || !prepare<float>(*plugin, 48000., 2)
        || !expectLevel(2, "state before activation")) return false;

    // Compare active restoration with the unchanged source factor.
    const auto reference = host.open(path);
    if (!reference) return false;
    release(*reference);
    if (!restore(*reference, tapes(2)) || !prepare<float>(*reference, 48000., 2)) return false;
    release(*plugin);
    if (!prepare<float>(*plugin, 48000., 2)) return false;
    render<float>(*reference, 2);
    render<float>(*plugin, 2);
    if (!restore(*reference, tapes(2)) || !restore(*plugin, tapes(4))) return false;
#if WFAW_TEST_LIVE_QUALITY
    const auto source = render<float>(*reference, 2);
    const auto switched = render<float>(*plugin, 2);
    if (!std::equal(source.begin(), source.begin() + 512 * 2, switched.begin())
        || same(source, switched) || plugin->getLatencySamples() != int(latency))
        return failed("H3 live switch, warm-up or latency");
#else
    if (!same(render<float>(*reference, 2), render<float>(*plugin, 2)))
        return failed("H3 a pending factor changed the audio");

#endif
    invoke("reset after restore", [&] { plugin->reset(); });
    journal("observe,hosted reset inferred level " + std::to_string(inferred(render<float>(*plugin, 2))));
    release(*plugin);
    if (!prepare<float>(*plugin, 48000., 2) || !expectLevel(4, "state while active")) return false;
    release(*plugin);
    if (!restore(*plugin, tapes(1)) || !prepare<float>(*plugin, 48000., 2)
        || !expectLevel(1, "state between activations")) return false;
    return true;
}
}

int main(int argc, char** argv)
{
    if (argc != 3)
    {
        std::cerr << "Usage: lifecycle_vst3 <baseline.vst3> <candidate.vst3>\n";
        return 1;
    }
    juce::ScopedJuceInitialiser_GUI gui;
    Host host;
    for (int channels : {1, 2})
        if (!matchesBaseline<float>(host, argv[1], argv[2], channels)
            || !matchesBaseline<double>(host, argv[1], argv[2], channels)) return 2;
    std::cout << "H1 candidate VST3 matched the baseline VST3 bit for bit across the lifecycle script\n";
    for (int channels : {1, 2})
        if (!repeatedPreparation<float>(host, argv[2], channels)
            || !repeatedPreparation<double>(host, argv[2], channels)) return 3;
    std::cout << "H2/H4 repeated preparation and rate cycling matched fresh VST3 instances at 138 samples\n";
    if (!activation(host, argv[2])) return 4;
    std::cout << "H3 activation and active restoration verified\n";
}
