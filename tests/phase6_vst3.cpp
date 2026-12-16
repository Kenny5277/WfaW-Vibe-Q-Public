#include <juce_audio_processors/juce_audio_processors.h>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <iostream>
#include <numbers>
#include <type_traits>
#if WFAW_SATURATION_HOST_TEST
 #include "SaturationClipboard.h"
 #include "TapePerformanceFixtures.h"
#endif

namespace {
constexpr int latency = 138;

struct Host
{
    Host() { formats.addFormat(std::make_unique<juce::VST3PluginFormat>()); }

    std::unique_ptr<juce::AudioPluginInstance> open(const char* path)
    {
        juce::OwnedArray<juce::PluginDescription> types;
        auto* format = formats.getFormat(0);
        format->findAllTypesForFile(types, juce::File::getCurrentWorkingDirectory().getChildFile(path).getFullPathName());
        if (types.size() != 1)
        {
            std::cerr << "Could not scan one VST3 class at " << path << '\n';
            return {};
        }
        juce::String error;
        auto instance = formats.createPluginInstance(*types[0], 48000, 127, error);
        if (!instance) std::cerr << error << '\n';
        return instance;
    }

    juce::AudioPluginFormatManager formats;
};

bool set(juce::AudioProcessor& plugin, const juce::String& name, float normalized)
{
    for (auto* parameter : plugin.getParameters())
        if (parameter->getName(64) == name)
        {
            parameter->setValueNotifyingHost(normalized);
            return true;
        }
    std::cerr << "Parameter missing: " << name << '\n';
    return false;
}

template<class T>
bool prepare(juce::AudioPluginInstance& plugin, double rate, int channels, bool external, int block = 127)
{
    constexpr bool useDouble = std::is_same_v<T, double>;
    if (useDouble && !plugin.supportsDoublePrecisionProcessing())
    {
        std::cerr << "64-bit processing unavailable in " << plugin.getName() << '\n';
        return false;
    }
    plugin.releaseResources();
    auto layout = plugin.getBusesLayout();
    if (layout.inputBuses.size() != 2 || layout.outputBuses.size() != 1)
    {
        std::cerr << "Unexpected VST3 bus count: " << layout.inputBuses.size() << " input, "
                  << layout.outputBuses.size() << " output\n";
        return false;
    }
    layout.inputBuses.set(0, channels == 1 ? juce::AudioChannelSet::mono() : juce::AudioChannelSet::stereo());
    layout.inputBuses.set(1, external ? juce::AudioChannelSet::stereo() : juce::AudioChannelSet::disabled());
    layout.outputBuses.set(0, layout.inputBuses[0]);
    if (!plugin.setBusesLayout(layout))
    {
        std::cerr << "Could not apply " << channels << " main channels, auxiliary " << external
                  << " in " << plugin.getName() << '\n';
        return false;
    }
    plugin.setProcessingPrecision(useDouble ? juce::AudioProcessor::doublePrecision : juce::AudioProcessor::singlePrecision);
    plugin.setRateAndBufferSizeDetails(rate, block);
    plugin.prepareToPlay(rate, block);
    return true;
}

template<class T>
bool compare(juce::AudioPluginInstance& phase5f, juce::AudioPluginInstance& candidate,
             double rate, int channels, bool dynamics, bool external)
{
    phase5f.setNonRealtime(true);
    if (!prepare<T>(phase5f, rate, channels, external)) return false;
    const auto inputs = channels + (external ? 2 : 0);
    if (!set(phase5f, "Band 1 Gain", .65f) || !set(phase5f, "Band 2 Gain", .36f)
        || !set(phase5f, "Band 2 Placement", .75f) || !set(phase5f, "Output Gain", .55f)
        || !set(phase5f, "Band 1 Dynamic Enabled", dynamics ? 1.f : 0.f)
        || !set(phase5f, "Band 1 Dynamic Range", .3f) || !set(phase5f, "Band 1 Dynamic Threshold", .7f)
        || !set(phase5f, "Band 1 Threshold Direction", dynamics && external ? 1.f : 0.f)
        || !set(phase5f, "Band 1 Detector Source", external ? 1.f : 0.f)
        || !set(phase5f, "Bypass", 0.f)) return false;

    // The hosting wrapper delivers controller changes via the next process
    // call. Commit them before capturing the component's state and reprepare
    // both plugins after loading that identical state.
    juce::MidiBuffer midi;
    juce::AudioBuffer<T> prime(inputs, 127);
    prime.clear();
    phase5f.processBlock(prime, midi);
    juce::MemoryBlock state;
    phase5f.getStateInformation(state);
    if (state.getSize() == 0) return false;
    for (auto* plugin : {&phase5f, &candidate})
    {
        plugin->releaseResources();
        plugin->setNonRealtime(true);
        plugin->setStateInformation(state.getData(), int(state.getSize()));
        if (!prepare<T>(*plugin, rate, channels, external) || plugin->getLatencySamples() != 0)
        {
            std::cerr << "Clean setup or reported latency failed after state restore: "
                      << plugin->getLatencySamples() << '\n';
            return false;
        }
    }
    unsigned position{};
    std::array<double, 2> callbackMs{};
    for (int block = 0; block < 48; ++block)
    {
        if (block == 21 || block == 29)
            for (auto* plugin : {&phase5f, &candidate})
                if (!set(*plugin, "Bypass", block == 21 ? 1.f : 0.f)) return false;
        const auto frames = 1 + (block * 73) % 127;
        juce::AudioBuffer<T> a(inputs, frames), b(inputs, frames);
        for (int channel = 0; channel < inputs; ++channel)
            for (int i = 0; i < frames; ++i)
                a.setSample(channel, i, T(.45 * std::sin((position + i) * (.02 + .03 * channel))));
        b.makeCopyOf(a);
        const auto timed = [&](auto& plugin, auto& buffer, unsigned index)
        {
            const auto start = std::chrono::steady_clock::now();
            plugin.processBlock(buffer, midi);
            callbackMs[index] += std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - start).count();
        };
        if (block % 2 == 0) { timed(phase5f, a, 0); timed(candidate, b, 1); }
        else { timed(candidate, b, 1); timed(phase5f, a, 0); }
        for (int channel = 0; channel < inputs; ++channel)
            if (std::memcmp(a.getReadPointer(channel), b.getReadPointer(channel), std::size_t(frames) * sizeof(T)))
            {
                for (int i = 0; i < frames; ++i)
                    if (std::memcmp(a.getReadPointer(channel) + i, b.getReadPointer(channel) + i, sizeof(T)))
                    {
                        std::cerr << "First different " << sizeof(T) * 8 << "-bit sample " << position + i
                                  << ", channel " << channel << ", reference " << a.getSample(channel, i)
                                  << ", candidate " << b.getSample(channel, i) << '\n';
                        break;
                    }
                return false;
            }
        position += frames;
    }
    if (rate == 48000. && channels == 2 && dynamics)
        std::cout << "clean_vst3," << sizeof(T) * 8 << ',' << (external ? "External" : "Internal") << ','
                  << callbackMs[0] * rate / position << ',' << callbackMs[1] * rate / position << '\n';
    return true;
}

template<class T>
bool impulse(juce::AudioPluginInstance& diagnostic, double rate, int channels, bool bypass, double scale = 1.)
{
    if (!prepare<T>(diagnostic, rate, channels, true)) return false;
    if (diagnostic.getLatencySamples() != latency || !set(diagnostic, "Bypass", bypass ? 1.f : 0.f)) return false;
    diagnostic.setNonRealtime(true);
    juce::MidiBuffer midi;
    for (int block = 0, position = 0; block < 40; ++block)
    {
        const auto frames = 1 + (block * 37) % 127;
        juce::AudioBuffer<T> audio(channels + 2, frames);
        audio.clear();
        for (int c = 0; c < channels; ++c)
            if (position <= 1024 + c && position + frames > 1024 + c)
                audio.setSample(c, 1024 + c - position, c == 0 ? T(.25) : T(-.5));
        for (int c = channels; c < channels + 2; ++c)
            for (int i = 0; i < frames; ++i) audio.setSample(c, i, T(.75));
        diagnostic.processBlock(audio, midi);
        for (int c = 0; c < channels; ++c)
            for (int i = 0; i < frames; ++i)
            {
                const auto expected = position + i == 1024 + c + latency ? T((c == 0 ? .25 : -.5) * scale) : T(0);
                if (audio.getSample(c, i) != expected) return false;
            }
        for (int c = channels; c < channels + 2; ++c)
            for (int i = 0; i < frames; ++i)
                if (audio.getSample(c, i) != T(.75)) return false;
        position += frames;
    }
    return true;
}

#if WFAW_SATURATION_HOST_TEST
bool configureTape(juce::AudioPluginInstance& diagnostic, const wfaw::saturation_diagnostic::Preferences& prefs)
{
    using wfaw::saturation_diagnostic::decode;
    using wfaw::saturation_diagnostic::encode;
    using wfaw::saturation_diagnostic::tag;
    using wfaw::saturation_diagnostic::trailerSize;
    juce::MemoryBlock state;
    diagnostic.getStateInformation(state);
    auto xml = juce::AudioProcessor::getXmlFromBinary(state.getData(), int(state.getSize()));
    if (!xml) return false;
    auto* component = xml->getChildByName("IComponent");
    juce::MemoryBlock binary;
    if (!component || !binary.fromBase64Encoding(component->getAllSubText())) return false;
    auto* bytes = static_cast<std::uint8_t*>(binary.getData());
    const auto* end = bytes + binary.getSize();
    const auto offset = std::search(bytes, bytes + binary.getSize(), tag.begin(), tag.end());
    if (std::size_t(end - offset) < trailerSize || !decode({offset, trailerSize})) return false;

    const auto versioned = encode(prefs);
    std::copy(versioned.begin(), versioned.end(), offset);
    component->deleteAllChildElements();
    component->addTextElement(binary.toBase64Encoding());
    juce::AudioProcessor::copyXmlToBinary(*xml, state);
    diagnostic.releaseResources();
    diagnostic.setStateInformation(state.getData(), int(state.getSize()));
    return true;
}

bool tapeTransfer(Host& host, const char* reference, const char* candidate)
{
    using namespace wfaw::saturation_diagnostic;
    constexpr auto stateSize = wfaw::state8::size + trailerSize;
    auto old = host.open(reference), updated = host.open(candidate);
    if (!old || !updated) return false;
    const auto visit = [](juce::AudioPluginInstance& plugin, const juce::MemoryBlock* replacement)
        -> std::optional<juce::MemoryBlock>
    {
        juce::MemoryBlock state, binary;
        plugin.getStateInformation(state);
        auto xml = juce::AudioProcessor::getXmlFromBinary(state.getData(), int(state.getSize()));
        auto* component = xml ? xml->getChildByName("IComponent") : nullptr;
        if (!component || !binary.fromBase64Encoding(component->getAllSubText()) || binary.getSize() < stateSize) return {};
        auto* begin = static_cast<std::uint8_t*>(binary.getData());
        const auto* end = begin + binary.getSize();
        const auto* at = std::search(begin + wfaw::state8::size, begin + binary.getSize(), tag.begin(), tag.end());
        if (std::size_t(end - at) < trailerSize || !decode({at, trailerSize})) return {};
        auto* payload = begin + (at - begin) - wfaw::state8::size;
        if (!replacement) return juce::MemoryBlock(payload, stateSize);
        if (replacement->getSize() != stateSize) return {};
        std::memcpy(payload, replacement->getData(), stateSize);
        component->deleteAllChildElements();
        component->addTextElement(binary.toBase64Encoding());
        juce::AudioProcessor::copyXmlToBinary(*xml, state);
        plugin.setStateInformation(state.getData(), int(state.getSize()));
        return *replacement;
    };
    Preferences prefs;
    prefs.settings = wfaw::tape_performance::ownerThreeStage();
    prefs.held = 2.15f;
    for (auto& stage : prefs.settings.regions) stage.tapeOptions.architecture = wfaw::tape::Architecture::optimized;
    if (!configureTape(*old, prefs)) { std::cerr << "Could not configure protected tape fixture\n"; return false; }
    for (auto [source, destination] : {std::pair{old.get(),updated.get()},std::pair{updated.get(),old.get()}})
    {
        const auto payload = visit(*source, nullptr);
        juce::String error;
        const auto parsed = payload ? clipboard::decodeText(clipboard::encodeText(*payload), &error) : std::nullopt;
        if (!parsed || !visit(*destination, &*parsed))
        {
            std::cerr << "Hosted settings transfer failed for " << source->getName() << ' ' << error << '\n';
            return false;
        }
        if (visit(*destination,nullptr) != parsed)
        {
            std::cerr << "Hosted settings recall differs after loading " << destination->getName() << '\n';
            return false;
        }
    }
    std::cout << "Native clipboard settings round-tripped between protected and candidate VST3 state payloads\n";
    return true;
}

bool saturationRecall(Host& host, juce::AudioPluginInstance& diagnostic, const char* path)
{
    wfaw::saturation_diagnostic::Preferences prefs;
    prefs.settings.level = 5;
    prefs.settings.regions[0].enabled = true;
    prefs.settings.regions[0].model = wfaw::saturation::Model::tape9;
    prefs.settings.regions[0].driveDb = 24;
    prefs.settings.regions[2].enabled = true;
    prefs.settings.regions[2].frequency = 410.f;
    prefs.settings.regions[2].placement = wfaw::routing::Placement::left;
    prefs.settings.regions[2].model = wfaw::saturation::Model::tape8;
    prefs.settings.regions[2].tapeOptions = {wfaw::tape::Architecture::native, wfaw::tape::Mapping::anchorB};
#if WFAW_SATURATION_CANDIDATES
    prefs.settings.regions[3] = {820.f, 1.4f, 18.f, .75f, wfaw::saturation::Model::symmetric,
                                wfaw::routing::Placement::mid, true};
#endif
    if (!configureTape(diagnostic, prefs)) return false;
    juce::MemoryBlock state;
    diagnostic.getStateInformation(state);
    const auto restored = host.open(path);
    if (!restored) return false;
    restored->releaseResources();
    restored->setStateInformation(state.getData(), int(state.getSize()));
    diagnostic.setNonRealtime(true);
    restored->setNonRealtime(true);
    if (!prepare<float>(diagnostic, 48000., 2, true) || !prepare<float>(*restored, 48000., 2, true)) return false;
    if (!set(diagnostic, "Bypass", 0.f) || !set(*restored, "Bypass", 0.f)) return false;
    float nonlinearity = 0.f;
    juce::MidiBuffer midi;
    unsigned position{};
    for (unsigned block = 0; block < 92; ++block)
    {
        const auto count = int(1 + (block * 73) % 127);
        juce::AudioBuffer<float> a(4, count), b(4, count);
        for (int i = 0; i < count; ++i)
        {
            a.setSample(0, i, float(.35 * std::sin((position + i) * .046)));
            a.setSample(1, i, 0.f);
            a.setSample(2, i, .75f);
            a.setSample(3, i, -.5f);
        }
        b.makeCopyOf(a);
        diagnostic.processBlock(a, midi);
        restored->processBlock(b, midi);
        for (int channel = 0; channel < 4; ++channel)
            if (std::memcmp(a.getReadPointer(channel), b.getReadPointer(channel), std::size_t(count) * sizeof(float))) return false;
        if (position > 3000)
            for (int i = 0; i < count; ++i)
                nonlinearity = std::max(nonlinearity,
                    std::abs(a.getSample(0, i) - float(.35 * std::sin((position + i - latency) * .046))));
        position += count;
    }
    if (nonlinearity < .02f) return false;
    std::cout << "Active 32x saturation recalled and rendered bit identically in two actual VST3 instances\n";
    for (unsigned level = 0; level < 6; ++level)
        for (bool neutral : {false, true})
        {
            prefs.settings.level = level;
            prefs.settings.neutral = neutral;
            prefs.settings.regions[0].mix = prefs.settings.regions[2].mix = neutral ? 1.f : 0.f;
#if WFAW_SATURATION_CANDIDATES
            prefs.settings.regions[3].mix = neutral ? .75f : 0.f;
#endif
            if (!configureTape(diagnostic, prefs) || !impulse<float>(diagnostic, 48000., 2, false)
                || !impulse<double>(diagnostic, 48000., 1, false)) return false;
        }
    std::cout << "24 VST3-hosted active saturation Neutral/Mix-zero cases preserved exact 138-sample dry\n";
#if WFAW_SATURATION_CANDIDATES
    prefs.settings.level = 2;
    prefs.settings.neutral = false;
    prefs.settings.compensation = true;
    prefs.held = 6.f;
    for (auto& region : prefs.settings.regions) region.mix = 0.f;
    const auto heldScale = std::pow(10., double(prefs.held) / 20.);
    for (bool bypass : {false, true})
    {
        const auto scale = bypass ? 1. : heldScale;
        if (!configureTape(diagnostic, prefs) || !impulse<float>(diagnostic, 96000., 2, bypass, scale)
            || !impulse<double>(diagnostic, 96000., 1, bypass, scale)) return false;
    }
    std::cout << "96 kHz VST3-hosted Mix-zero preserved held scaling and bypass retained raw dry\n";
#endif
    return true;
}

#if WFAW_SATURATION_CANDIDATES
template<class T>
bool isolatedSelective(Host& host, const char* path, wfaw::saturation::Model mode)
{
    using namespace wfaw::saturation_diagnostic;
    using wfaw::routing::Placement;
    using wfaw::saturation::Model;
    constexpr double rate = 48000.;
    constexpr unsigned period = 48;
    constexpr unsigned frames = 127;
    constexpr float driveDb = 18.f, mix = .75f;
    constexpr double tolerance = std::is_same_v<T, float> ? 2e-6 : 2e-9;
    constexpr double minimumPeak = .02;

    Preferences withMode;
    withMode.settings.level = 0;
    withMode.settings.regions[0] = {100.f, 2.f, 12.f, .65f, Model::tape9, Placement::stereo, true};
    withMode.settings.regions[1] = {520.f, 1.4f, 15.f, .6f, Model::tape8, Placement::left, true};
    withMode.settings.regions[3] = {1000.f, 1.f, driveDb, mix, mode, Placement::mid, true};
    auto withoutMode = withMode;
    withoutMode.settings.regions[3].enabled = false;

    auto enabled = host.open(path), disabled = host.open(path), restored = host.open(path);
    if (!enabled || !disabled || !restored
        || !configureTape(*enabled, withMode) || !configureTape(*disabled, withoutMode)) return false;
    juce::MemoryBlock saved;
    enabled->getStateInformation(saved);
    restored->releaseResources();
    restored->setStateInformation(saved.getData(), int(saved.getSize()));

    const auto hasPreferences = [](juce::AudioPluginInstance& plugin, const Preferences& expected)
    {
        juce::MemoryBlock state, binary;
        plugin.getStateInformation(state);
        const auto xml = juce::AudioProcessor::getXmlFromBinary(state.getData(), int(state.getSize()));
        const auto* component = xml ? xml->getChildByName("IComponent") : nullptr;
        if (!component || !binary.fromBase64Encoding(component->getAllSubText()) || binary.getSize() < trailerSize)
            return false;
        const auto* begin = static_cast<const std::uint8_t*>(binary.getData());
        const auto* end = begin + binary.getSize();
        const auto marker = encode(expected);
        const auto* trailer = std::search(begin, end, marker.begin(), marker.begin()+tag.size());
        if (std::size_t(end - trailer) < trailerSize) return false;
        const auto actual = decode({trailer, trailerSize});
        return actual && actual->settings == expected.settings && actual->held == expected.held;
    };
    if (!hasPreferences(*enabled, withMode) || !hasPreferences(*disabled, withoutMode)
        || !hasPreferences(*restored, withMode))
    {
        std::cerr << "Isolated model VST3 state readback failed\n";
        return false;
    }

    const std::array plugins{enabled.get(), disabled.get(), restored.get()};
    for (auto* plugin : plugins)
    {
        plugin->setNonRealtime(true);
        if (!set(*plugin, "Bypass", 0.f) || !prepare<T>(*plugin, rate, 2, false, frames)
            || plugin->getLatencySamples() != latency) return false;
    }

    // At its centre frequency the settled normalized band-pass has unity gain and zero phase.
    // At 1x the residual has only the fixed delay, so an exact tanh on the delayed input is the oracle.
    const auto input = [](unsigned index)
    {
        return T(.35 * std::sin(2. * std::numbers::pi * (index % period) / period));
    };
    const auto drive = double(T(std::pow(10., driveDb / 20.)));
    std::array<juce::AudioBuffer<T>, 3> audio{
        juce::AudioBuffer<T>(2, frames), juce::AudioBuffer<T>(2, frames), juce::AudioBuffer<T>(2, frames)};
    juce::MidiBuffer midi;
    double peak{}, peakError{};
    for (unsigned block = 0; block < 64; ++block)
    {
        for (auto& buffer : audio)
            for (int channel = 0; channel < 2; ++channel)
                for (unsigned i = 0; i < frames; ++i)
                    buffer.setSample(channel, int(i), input(block * frames + i));
        for (std::size_t i = 0; i < plugins.size(); ++i)
            plugins[i]->processBlock(audio[i], midi);
        for (int channel = 0; channel < 2; ++channel)
        {
            if (std::memcmp(audio[0].getReadPointer(channel), audio[2].getReadPointer(channel), frames * sizeof(T)))
            {
                std::cerr << "Isolated model restored VST3 render differs at block " << block << '\n';
                return false;
            }
            for (unsigned i = 0; i < frames; ++i)
            {
                const auto position = block * frames + i;
                if (position < 4096) continue;
                const auto isolated = double(audio[0].getSample(channel, int(i))) - audio[1].getSample(channel, int(i));
                if (!std::isfinite(isolated)) return false;
                const auto dry = double(input(position - latency));
                const auto expected = double(mix) * (std::tanh(dry * drive) / drive - dry);
                peak = std::max(peak, std::abs(isolated));
                if (mode == Model::symmetric) peakError = std::max(peakError, std::abs(isolated - expected));
            }
        }
    }
    if (mode != Model::symmetric)
    {
        std::cout << "Selective VST3 mode " << int(mode) << " bits " << sizeof(T)*8
                  << " restored byte-exact, isolated peak " << peak << '\n';
        return peak > minimumPeak;
    }
    std::cout << "Isolated selective tanh VST3 " << sizeof(T) * 8 << "-bit peak " << peak
              << ", exact residual error " << peakError << " (limit " << tolerance << "), state recall byte-exact\n";
    return peak > minimumPeak && peakError < tolerance;
}
#endif

template<class T>
bool tapeBenchmark(Host& host, const char* path)
{
    std::array instances{host.open(path), host.open(path)};
    if (!instances[0] || !instances[1]) return false;
    for (int count : {1, 2})
        for (int regions : {0, 1, 3, 5, 9})
            for (unsigned level = 0; level < 6; ++level)
                for (int frames : {128, 256})
                {
                    wfaw::saturation_diagnostic::Preferences prefs;
                    prefs.settings.level = level;
                    for (int index = 0; index < regions; ++index)
                    {
                        auto& branch = prefs.settings.regions[std::size_t(index)];
                        branch = {180.f + 530.f * index, 2, 18, .7f,
                            index % 2 == 0 ? wfaw::saturation::Model::tape9 : wfaw::saturation::Model::tape8,
                            wfaw::routing::Placement::stereo, true};
                    }
                    for (int i = 0; i < count; ++i)
                    {
                        auto& plugin = *instances[std::size_t(i)];
                        if (!configureTape(plugin, prefs) || !prepare<T>(plugin, 48000., 2, false, frames)
                            || !set(plugin, "Band 1 Gain", .59f) || !set(plugin, "Band 1 Dynamic Enabled", 1.f)
                            || !set(plugin, "Band 1 Dynamic Range", .3f) || !set(plugin, "Bypass", 0.f)) return false;
                    }
                    std::array<juce::AudioBuffer<T>, 2> audio{juce::AudioBuffer<T>(2, frames), juce::AudioBuffer<T>(2, frames)};
                    juce::MidiBuffer midi;
                    double total{};
                    unsigned misses{};
                    std::array<double, 24> times{};
                    const auto warm = (3000 + frames - 1) / frames;
                    for (int block = 0; block < warm + int(times.size()); ++block)
                    {
                        for (auto& buffer : audio)
                            for (int i = 0; i < frames; ++i)
                            {
                                buffer.setSample(0, i, T(.43 * std::sin((block * frames + i) * .065)));
                                buffer.setSample(1, i, T(.53 * std::cos((block * frames + i) * .117)));
                            }
                        const auto start = std::chrono::steady_clock::now();
                        for (int i = 0; i < count; ++i)
                            instances[std::size_t(i)]->processBlock(audio[std::size_t(i)], midi);
                        const auto elapsed = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count();
                        if (block < warm) continue;
                        if (!std::isfinite(audio[0].getSample(0, frames - 1))) return false;
                        times[std::size_t(block - warm)] = elapsed;
                        total += elapsed;
                        misses += elapsed > frames * 1e6 / 48000.;
                    }
                    std::ranges::sort(times);
                    std::cout << sizeof(T) * 8 << ',' << count << ',' << regions << ',' << (1u << level) << ',' << frames
                              << ',' << total / times.size() << ',' << times[22] << ',' << times.back() << ',' << misses << '\n';
                }
    return true;
}

template<class T>
bool tapePair(Host& host, const char* reference, const char* candidate, bool experimental, bool optimizedReference = false)
{
    using namespace wfaw::tape_performance;
    std::array plugins{host.open(reference), host.open(candidate)};
    if (!plugins[0] || !plugins[1] || plugins[0]->getName() == plugins[1]->getName()) return false;
    const auto row = [&](unsigned count, unsigned level, int channels, int frames, double rate, unsigned source)
    {
        wfaw::saturation_diagnostic::Preferences prefs;
        prefs.settings = ownerThreeStage(level);
        prefs.held = 2.15f;
        for (unsigned i = 0; i < prefs.settings.regions.size(); ++i)
        {
            auto& stage = prefs.settings.regions[i];
            stage.enabled = i < count;
            if (i > 2)
            {
                stage.frequency = 260.f + 442.f * i;
                stage.model = i % 2 ? wfaw::saturation::Model::tape9 : wfaw::saturation::Model::tape8;
            }
        }
        for (unsigned index = 0; index < plugins.size(); ++index)
        {
            const auto& plug = plugins[index];
            auto state = prefs;
            if ((experimental && index == 1) || optimizedReference)
                for (auto& stage : state.settings.regions) stage.tapeOptions.architecture = wfaw::tape::Architecture::optimized;
            if (!configureTape(*plug, state) || !prepare<T>(*plug, rate, channels, false, frames)
                || !set(*plug, "Band 1 Gain", .59f) || !set(*plug, "Band 1 Dynamic Enabled", 1.f)
                || !set(*plug, "Band 1 Dynamic Range", .3f) || !set(*plug, "Bypass", 0.f)) return false;
        }
        std::array audio{juce::AudioBuffer<T>(channels, frames), juce::AudioBuffer<T>(channels, frames)};
        juce::MidiBuffer midi;
        std::array<std::array<double, 40>, 2> times{};
        std::array<unsigned, 2> misses{};
        std::array<double, 2> means{};
        double peakError{};
        const auto warm = (4000 + frames - 1) / frames;
        for (int block = 0; block < warm + int(times[0].size()); ++block)
        {
            for (int c = 0; c < channels; ++c)
                for (int i = 0; i < frames; ++i)
                    audio[0].setSample(c, i, T(signal(unsigned(block * frames + i), unsigned(c), source)));
            audio[1].makeCopyOf(audio[0], true);
            for (unsigned order = 0; order < 2; ++order)
            {
                const auto index = (unsigned(block) + order) % 2;
                const auto start = std::chrono::steady_clock::now();
                plugins[index]->processBlock(audio[index], midi);
                const auto elapsed = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count();
                if (block < warm) continue;
                times[index][std::size_t(block - warm)] = elapsed;
                means[index] += elapsed / times[index].size();
                misses[index] += elapsed > frames * 1.e6 / rate;
            }
            for (int c = 0; c < channels; ++c)
            {
                const auto* a = audio[0].getReadPointer(c);
                const auto* b = audio[1].getReadPointer(c);
                if (std::memcmp(a, b, std::size_t(frames) * sizeof(T)) != 0)
                {
                    if (experimental && !optimizedReference)
                        for (int i = 0; i < frames; ++i)
                            peakError = std::max(peakError, std::isfinite(a[i]) && std::isfinite(b[i])
                                ? std::abs(double(a[i]) - b[i]) : std::numeric_limits<double>::infinity());
                    if (!experimental || optimizedReference || peakError > (sizeof(T) == 4 ? 2e-6 : 5e-10))
                    {
                        std::cerr << "Phase 7B VST3 comparison failed at " << rate << " Hz, " << count
                                  << " branches, factor " << (1u << level) << ", bits " << sizeof(T) * 8
                                  << ", block " << block << ", peak error " << peakError << '\n';
                        return false;
                    }
                }
            }
        }
        for (unsigned index = 0; index < 2; ++index)
        {
            std::ranges::sort(times[index]);
            std::cout << (index == 0 ? (optimizedReference ? "7B.1-optimized" : "7B") : experimental ? "7B.2B-optimized" : "7B.2B")
                      << ',' << sizeof(T) * 8 << ',' << channels << ',' << rate
                      << ',' << frames << ',' << count << ',' << (1u << level) << ',' << source << ','
                      << means[index] << ',' << (times[index][19] + times[index][20]) / 2. << ','
                      << times[index][37] << ',' << times[index].back() << ',' << misses[index] << ',' << peakError << '\n';
        }
        return true;
    };
    for (unsigned branches : {0, 1, 2, 3, 5, 9})
        for (unsigned level = 0; level < 6; ++level)
            for (int frames : {128, 256})
                if (!row(branches, level, 2, frames, 48000., 3)) return false;
    for (double rate : {44100., 96000.})
        for (int channels : {1, 2})
            if (!row(3, 2, channels, 128, rate, 0)) return false;
    for (unsigned source : {0u, 1u, 2u})
        for (unsigned count : {0u, 3u})
            if (!row(count, 2, 2, 128, 48000., source)) return false;
    return true;
}
#endif
}

int main(int argc, char** argv)
{
   #if WFAW_SATURATION_HOST_TEST
    const auto command = argc > 1 ? std::string_view(argv[1]) : std::string_view{};
    if (argc == 4 && command == "--tape-transfer")
    {
        juce::ScopedJuceInitialiser_GUI gui;
        Host host;
        return tapeTransfer(host, argv[2], argv[3]) ? 0 : 1;
    }
    if (argc == 4 && (command == "--tape-pair" || command == "--tape-pair-optimized" || command == "--tape-pair-7b1"))
    {
        juce::ScopedJuceInitialiser_GUI gui;
        Host host;
        const auto experimental = command != "--tape-pair";
        const auto optimizedReference = command == "--tape-pair-7b1";
        std::cout << "build,bits,channels,rate,frames,branches,factor,source,mean_us,median_us,p95_us,max_us,misses,peak_error\n";
        return tapePair<float>(host, argv[2], argv[3], experimental, optimizedReference) && tapePair<double>(host, argv[2], argv[3], experimental, optimizedReference) ? 0 : 1;
    }
    if (argc == 3 && std::string_view(argv[1]) == "--tape-benchmark")
    {
        juce::ScopedJuceInitialiser_GUI gui;
        Host host;
        std::cout << "bits,instances,branches,factor,frames,mean_us,p95_us,max_us,deadline_misses\n";
        return tapeBenchmark<float>(host, argv[2]) && tapeBenchmark<double>(host, argv[2]) ? 0 : 1;
    }
   #endif
    if (argc != 4 && argc != 5) return 1;
    const auto baseline = argc == 5 ? argv[4] : "Phase 5F";
    juce::ScopedJuceInitialiser_GUI gui;
    Host host;
    const auto accepted = host.open(argv[1]);
    const auto production = host.open(argv[2]);
    const auto diagnostic = host.open(argv[3]);
    if (!accepted || !production || !diagnostic || accepted->getName() != production->getName()
        || diagnostic->getName() == production->getName()) return 1;
   #if WFAW_SATURATION_HOST_TEST
    if (argc == 5 && diagnostic->getName() != wfaw::saturation_diagnostic::product) return 1;
   #endif

    for (const auto rate : {44100., 48000., 96000.})
        for (const auto channels : {1, 2})
            for (const auto external : {false, true})
                for (const auto dynamics : {false, true})
                    if (!compare<float>(*accepted, *production, rate, channels, dynamics, external)
                        || !compare<double>(*accepted, *production, rate, channels, dynamics, external))
                    {
                        std::cerr << baseline << " VST3 regression at " << rate << ", " << channels
                                  << " channels, dynamics " << dynamics << ", external " << external << '\n';
                        return 2;
                    }
    std::cout << "48 VST3-hosted Internal and External renders matched the accepted " << baseline << " VST3 bit for bit\n";

    for (auto rate : {44100., 48000., 384000.})
        for (auto channels : {1, 2})
            for (auto bypass : {false, true})
                if (!impulse<float>(*diagnostic, rate, channels, bypass)
                    || !impulse<double>(*diagnostic, rate, channels, bypass))
                {
                    std::cerr << "Diagnostic VST3 alignment at " << rate << ", " << channels << " channels, bypass " << bypass << '\n';
                    return 3;
                }
    std::cout << "24 VST3-hosted diagnostic impulse cases matched 138 reported samples with auxiliary isolation\n";
   #if WFAW_SATURATION_HOST_TEST
    if (argc == 5 && !saturationRecall(host, *diagnostic, argv[3]))
    {
        std::cerr << "Active saturation VST3 state or render comparison failed\n";
        return 4;
    }
   #if WFAW_SATURATION_CANDIDATES
    if (argc == 5)
        for (auto mode : {wfaw::saturation::Model::symmetric,wfaw::saturation::Model::rect,wfaw::saturation::Model::fuzz})
            if (!isolatedSelective<float>(host, argv[3],mode) || !isolatedSelective<double>(host, argv[3],mode))
            {
                std::cerr << "Isolated selective VST3 activity, reference or state gate failed\n";
                return 5;
            }
   #endif
   #endif
}
