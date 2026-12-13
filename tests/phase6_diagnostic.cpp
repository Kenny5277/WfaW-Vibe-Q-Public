#include "OversamplingDiagnostic.h"
#include "ThresholdState.h"
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string_view>

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter();

namespace {
thread_local bool watching{};
thread_local unsigned allocations{};
}

void* operator new(std::size_t n)
{
    if (watching) ++allocations;
    if (auto* p = std::malloc(std::max(n, std::size_t(1)))) return p;
    throw std::bad_alloc{};
}
void* operator new[](std::size_t n) { return ::operator new(n); }
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }

namespace {
using namespace wfaw::diagnostic;
constexpr auto latency = wfaw::oversampling::sessionLatency;

bool configure(juce::AudioProcessor& plugin, Settings settings)
{
    juce::MemoryBlock state;
    plugin.getStateInformation(state);
    if (state.getSize() != wfaw::state8::size + trailerSize) return false;
    const auto trailer = encode(settings);
    std::memcpy(static_cast<std::uint8_t*>(state.getData()) + wfaw::state8::size,
                trailer.data(), trailer.size());
    plugin.setStateInformation(state.getData(), int(state.getSize()));
    return true;
}

bool fullDynamicLoad(juce::AudioProcessor& plugin)
{
    unsigned assigned{};
    for (auto* parameter : plugin.getParameters())
    {
        const auto* identified = dynamic_cast<const juce::AudioProcessorParameterWithID*>(parameter);
        if (!identified || !identified->paramID.startsWith("band.")) continue;
        const auto& id = identified->paramID;
        float target{};
        if (id.endsWith(".present") || id.endsWith(".dynamicEnabled")) target = 1.f;
        else if (id.endsWith(".gainDb")) target = .55f;
        else if (id.endsWith(".dynamicRangeDb")) target = .4f;
        else if (id.endsWith(".dynamicThresholdDb")) target = .75f;
        else if (id.endsWith(".detectorSource") && id.substring(5, 7).getIntValue() % 2 == 0) target = 1.f;
        else continue;
        parameter->setValueNotifyingHost(target);
        ++assigned;
    }
    return assigned == 24 * 5 + 12;
}

template<class T>
bool benchmarkLoad()
{
    constexpr double rate = 48000.;
    std::array<std::unique_ptr<juce::AudioProcessor>, 2> plugins{
        std::unique_ptr<juce::AudioProcessor>(createPluginFilter()),
        std::unique_ptr<juce::AudioProcessor>(createPluginFilter())};
    using Duration = std::chrono::duration<double, std::milli>;
    std::cout << "full_chain_path_bytes," << sizeof(RenderPath<T>) << ',' << sizeof(T) * 8 << "-bit\n";
    for (const int blockSize : {128, 512})
        for (const unsigned instances : {1u, 2u})
            for (const unsigned level : {0u, 5u})
            {
                constexpr unsigned warmBlocks = 8, measureBlocks = 70;
                std::array<juce::AudioBuffer<T>, 2> buffers{juce::AudioBuffer<T>(4, blockSize),
                                                           juce::AudioBuffer<T>(4, blockSize)};
                for (unsigned i = 0; i < instances; ++i)
                {
                    auto& plugin = *plugins[i];
                    plugin.releaseResources();
                    auto layout = plugin.getBusesLayout();
                    layout.inputBuses.set(1, juce::AudioChannelSet::stereo());
                    if (!plugin.setBusesLayout(layout)
                        || !configure(plugin, {level == 5 && i == 0 ? 4u : level, 8, 100, true})
                        || !fullDynamicLoad(plugin)) return false;
                    plugin.setNonRealtime(true);
                    plugin.setProcessingPrecision(std::is_same_v<T, double>
                        ? juce::AudioProcessor::doublePrecision : juce::AudioProcessor::singlePrecision);
                    plugin.setRateAndBufferSizeDetails(rate, blockSize);
                    plugin.prepareToPlay(rate, blockSize);
                }
                juce::MidiBuffer midi;
                std::array<double, measureBlocks> times{};
                for (unsigned block = 0; block < warmBlocks + measureBlocks; ++block)
                {
                    for (unsigned idx = 0; idx < instances; ++idx)
                        for (int c = 0; c < 4; ++c)
                            for (int n = 0; n < blockSize; ++n)
                                buffers[idx].setSample(c, n, T(.35 * std::sin((block * blockSize + n) * (.02 + .03 * c + .01 * idx))));
                    if (level == 5 && block == warmBlocks && !configure(*plugins[0], {5, 8, 100, true})) return false;
                    watching = true;
                    const auto start = std::chrono::steady_clock::now();
                    for (unsigned idx = 0; idx < instances; ++idx) plugins[idx]->processBlock(buffers[idx], midi);
                    const auto time = Duration(std::chrono::steady_clock::now() - start).count();
                    watching = false;
                    if (block >= warmBlocks) times[block - warmBlocks] = time;
                }
                auto total = 0.;
                for (auto sample : times) total += sample;
                const auto earlyPeak = *std::max_element(times.begin(), times.begin() + 10);
                std::ranges::sort(times);
                std::cout << "full_chain," << sizeof(T) * 8 << ',' << instances << ',' << blockSize << ','
                          << (1u << level) << ',' << total * rate / (blockSize * measureBlocks) << ','
                          << times.back() << ',' << earlyPeak << '\n';
                for (unsigned i = 0; i < instances; ++i) plugins[i]->releaseResources();
            }
    return allocations == 0;
}

template<class T>
bool exercise(unsigned level, int channels)
{
    std::unique_ptr<juce::AudioProcessor> plugin(createPluginFilter());
    if (!configure(*plugin, {level, 8, 100, true})) return false;
    auto layout = plugin->getBusesLayout();
    layout.inputBuses.set(0, channels == 1 ? juce::AudioChannelSet::mono() : juce::AudioChannelSet::stereo());
    layout.inputBuses.set(1, juce::AudioChannelSet::stereo());
    layout.outputBuses.set(0, layout.inputBuses[0]);
    if (!plugin->setBusesLayout(layout)) return false;
    plugin->setProcessingPrecision(std::is_same_v<T, double>
        ? juce::AudioProcessor::doublePrecision : juce::AudioProcessor::singlePrecision);
    const auto precision = sizeof(T) * 8;
    for (const auto rate : {44100., 48000., 96000., 192000., 384000.})
    {
        std::vector<T> reference(4096);
        for (const auto offline : {false, true})
        {
            plugin->setNonRealtime(offline);
            plugin->prepareToPlay(rate, 63);
            if (plugin->getLatencySamples() != int(latency)) return false;
            juce::MidiBuffer midi;
            juce::AudioBuffer<T> empty(channels + 2, 0), buffer(channels + 2, 4096);
            plugin->processBlock(empty, midi);
            unsigned position{};
            double elapsed{};
            while (position < reference.size())
            {
                const auto frames = int(std::min(reference.size() - position,
                    offline ? std::size_t(1 + position % 211) : std::size_t(1777)));
                buffer.setSize(channels + 2, frames, false, false, true);
                for (int n = 0; n < frames; ++n)
                {
                    buffer.setSample(0, n, T(.35 * std::sin((position + n) * .047)));
                    if (channels == 2) buffer.setSample(1, n, T(0));
                    for (int c = channels; c < channels + 2; ++c) buffer.setSample(c, n, T(.25));
                }
                watching = true;
                const auto start = std::chrono::steady_clock::now();
                plugin->processBlock(buffer, midi);
                elapsed += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
                watching = false;
                for (int n = 0; n < frames; ++n)
                {
                    const auto value = buffer.getSample(0, n);
                    if (!std::isfinite(value) || (channels == 2 && buffer.getSample(1, n) != 0)) return false;
                    if (offline && value != reference[position + n]) return false;
                    if (!offline) reference[position + n] = value;
                    for (int c = channels; c < channels + 2; ++c)
                        if (buffer.getSample(c, n) != T(.25)) return false;
                }
                position += frames;
            }
            if (std::abs(reference[3072]) < T(.5)) return false;
            if (!offline)
                std::cout << precision << ',' << rate << ',' << channels << ',' << (1u << level)
                          << ',' << elapsed * rate / reference.size() << '\n';
        }

        // Simulate the host invoking the bypass callback in the middle of an
        // active stream. The dry clock must remain continuous.
        juce::AudioBuffer<T> buffer(channels + 2, 321);
        juce::MidiBuffer midi;
        plugin->reset();
        buffer.clear();
        buffer.setSample(0, 300, T(.5));
        plugin->processBlock(buffer, midi);
        buffer.clear();
        buffer.setSample(channels, 0, T(.75));
        plugin->processBlockBypassed(buffer, midi);
        if (buffer.getSample(0, 300 + latency - 321) != T(.5)
            || buffer.getSample(channels, 0) != T(.75)) return false;
        plugin->releaseResources();
    }
    return allocations == 0;
}
}

int main()
{
    juce::ScopedJuceInitialiser_GUI gui;
    const Settings invalid{7, 0, 101, true};
    if (decode(encode(invalid))) return 1;
    std::cout << "precision,rate,channels,factor,callback_ms_per_second\n";
    for (unsigned level = 0; level < wfaw::oversampling::levels; ++level)
        for (auto channels : {1, 2})
            if (!exercise<float>(level, channels) || !exercise<double>(level, channels))
            {
                std::cerr << "Diagnostic callback qualification failed for level " << level
                          << ", channels " << channels << ", C++ allocations " << allocations << '\n';
                return 1;
            }
    std::cout << "full_chain,precision,instances,block,factor,ms_per_second,peak_ms,first_ten_peak_ms\n";
    if (!benchmarkLoad<float>() || !benchmarkLoad<double>()) return 1;
    if (const auto screenshot = juce::SystemStats::getEnvironmentVariable("WFAW_OVERSAMPLING_SCREENSHOT", {}); screenshot.isNotEmpty())
    {
        std::unique_ptr<juce::AudioProcessor> plugin(createPluginFilter());
        configure(*plugin, {5, 8, 100, true});
        plugin->prepareToPlay(48000., 127);
        std::unique_ptr<juce::AudioProcessorEditor> editor(plugin->createEditorAndMakeActive());
        const auto image = editor->createComponentSnapshot(editor->getLocalBounds());
        juce::FileOutputStream stream{juce::File(screenshot)};
        if (!stream.openedOk() || !juce::PNGImageFormat{}.writeImageToStream(image, stream)) return 1;
    }
    std::cout << "No C++ allocations observed. Verified offline/real-time partition equivalence and host bypass.\n";
}
