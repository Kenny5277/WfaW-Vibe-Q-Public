#include "AirwindowsTape.h"
#include "audioeffectx.h"
#include <iostream>
#include <type_traits>
#include <vector>

#define private public
#if WFAW_AIRWINDOWS_MODEL == 8
 #include "ToTape8.h"
 using Original = ToTape8;
#else
 #include "ToTape9.h"
 using Original = ToTape9;
#endif
#undef private

namespace {
using namespace wfaw::tape;
using Pair = std::array<double, 2>;

template<class T>
auto upstream(const std::array<std::vector<T>, 2>& source, double rate, float input, float output,
              float flutter, float head, float bias, bool partitioned)
{
    Original oracle(nullptr);
    oracle.fpdL = seeds[0];
    oracle.fpdR = seeds[1];
    oracle.setSampleRate(rate);
    oracle.setParameter(kParamA, input);
    oracle.setParameter(kParamD, flutter);
    oracle.setParameter(kParamF, bias);
    oracle.setParameter(kParamG, head);
    oracle.setParameter(kParamI, output);
    auto mutableSource = source;
    std::array<std::vector<T>, 2> result{std::vector<T>(source[0].size()), std::vector<T>(source[0].size())};
    for (std::size_t sample = 0; sample < source[0].size();)
    {
        const auto block = std::min(source[0].size() - sample, partitioned ? 1 + (sample * 31) % 147 : source[0].size());
        T* in[]{mutableSource[0].data() + sample, mutableSource[1].data() + sample};
        T* out[]{result[0].data() + sample, result[1].data() + sample};
        if constexpr (std::is_same_v<T, float>) oracle.processReplacing(in, out, VstInt32(block));
        else oracle.processDoubleReplacing(in, out, VstInt32(block));
        sample += block;
    }
    return result;
}

template<class T>
bool verify()
{
    constexpr std::size_t frames = 6013;
    std::array<std::vector<T>, 2> signal{std::vector<T>(frames), std::vector<T>(frames)};
    for (std::size_t i = 0; i < frames; ++i)
    {
        const auto n = double(i);
        const auto envelope = .5 + .45 * std::cos(n * .0009);
        signal[0][i] = T(.0001 + envelope * (.62 * std::sin(n * .071) + .21 * std::cos(n * .477)));
        signal[1][i] = T(.0002 + envelope * (.13 * std::sin(n * .015) - .31 * std::cos(n * .77)));
    }
    auto isolated = signal;
    std::fill(isolated[0].begin(), isolated[0].end(), T(0));
    double maxError{}, silentPeak{};
    unsigned cases{};
    for (double rate : {44100., 48000., 96000., 192000., 384000.})
    {
       #if WFAW_AIRWINDOWS_PADDED
        rate *= 2.;
       #endif
        for (auto head : {0.f, .5f})
            for (auto bias : {.5f, .65f})
                for (auto dial : {Pair{.5, .5}, Pair{1., .5}, Pair{.5, 1.}, Pair{1., 1.}})
                {
                    const auto a = float(dial[0]), o = float(dial[1]);
                    const auto original = upstream(signal, rate, a, o, 0.f, head, bias, false);
                    if (original != upstream(signal, rate, a, o, 0.f, head, bias, true))
                    {
                        std::cerr << "Original partition/reset mismatch\n";
                        return false;
                    }
                    std::array<Lane, 2> lanes;
                    for (unsigned c = 0; c < lanes.size(); ++c)
                        lanes[c].prepare(WFAW_AIRWINDOWS_MODEL, rate, 1, Architecture::native, head, double(bias) * 2. - 1., seeds[c]);
                    const auto inputGain = double(a) * a * 4.;
                    for (unsigned c = 0; c < lanes.size(); ++c)
                        for (std::size_t i = 0; i < frames; ++i)
                        {
                            const auto y = lanes[c].tick(signal[c][i], {inputGain, double(o) * 2.}, true);
                            maxError = std::max(maxError, std::abs(y - original[c][i]));
                        }
                    ++cases;
                }
        const auto defaults = upstream(signal, rate, .5f, .5f, .5f, .5f, .5f, false);
        if (defaults != upstream(signal, rate, .5f, .5f, .5f, .5f, .5f, true)) return false;
        const auto alone = upstream(isolated, rate, .5f, .5f, .5f, .5f, .5f, true);
        if (defaults[1] != alone[1]) return false;
        for (auto sample : alone[0]) silentPeak = std::max(silentPeak, std::abs(double(sample)));

        auto pulse = signal;
        for (auto& channel : pulse) std::fill(channel.begin(), channel.end(), T(.0001));
        const auto base = upstream(pulse, rate, .5f, .5f, 0.f, 0.f, .5f, true);
        pulse[0][1024] += T(.00001);
        const auto response = upstream(pulse, rate, .5f, .5f, 0.f, 0.f, .5f, true);
        if (std::abs(double(response[0][1024]) - base[0][1024]) > 1e-9 ||
            std::abs(double(response[0][1025]) - base[0][1025]) < 8e-6 ||
            response[1] != base[1]) return false;
    }
    std::cout << "ToTape" << WFAW_AIRWINDOWS_MODEL << ' ' << sizeof(T) * 8 << "-bit, "
              << cases << " controlled flutter-off cases, peak deviation " << maxError
              << ", upstream isolated noise peak " << silentPeak << ", clip onset +1 processing sample\n";
    return maxError < (std::is_same_v<T, float> ? 2e-7 : 2e-10) && silentPeak < 1e-6;
}
}

int main()
{
    return verify<double>() && verify<float>() ? 0 : 1;
}
