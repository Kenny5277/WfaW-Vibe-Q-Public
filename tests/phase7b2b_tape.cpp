#include "TapeQualificationEngine.h"
#include <chrono>
#include <cstring>
#include <iostream>
#include <memory>
#if defined(_M_X64) || defined(__SSE2__)
#include <xmmintrin.h>
#endif

namespace {
using namespace qualification;
using wfaw::tape_performance::signal;

template<class T>
bool compare()
{
    auto continuous = std::make_unique<Fixture<T,wfaw::saturation::Bank<T,false,false>>>();
    auto guard = std::make_unique<Fixture<T,wfaw::saturation::Bank<T,true,false>>>();
    auto combined = std::make_unique<Fixture<T,wfaw::saturation::Bank<T,true,true>>>();
    Block<T> input{}, a{}, b{}, c{};
    for (unsigned level : {0u,2u,5u}) for (unsigned channels : {1u,2u}) for (bool optimized : {false,true})
    {
        const Session config{level,3,128,channels,optimized};
        for (auto* engine : std::array<Engine<T>*,3>{continuous.get(),guard.get(),combined.get()}) engine->prepare(config);
        for (unsigned block = 0; block < 270; ++block)
        {
            if (level == 2 && channels == 2 && optimized && block == 259)
            {
                input = {};
                // Keep the existing lane histories active through eight seconds of zeros.
                for (unsigned gap = 0; gap < 3000; ++gap)
                {
                    continuous->render(input,a);
                    guard->render(input,b);
                    combined->render(input,c);
                    if (std::memcmp(a.data(),b.data(),config.frames * sizeof(a[0]))
                        || std::memcmp(a.data(),c.data(),config.frames * sizeof(a[0]))) return false;
                }
            }
            for (unsigned n = 0; n < config.frames; ++n)
                for (unsigned ch = 0; ch < 2; ++ch)
                {
                    const unsigned t = block * config.frames + n;
                    const bool cut = block == 5 || block == 80 || (block >= 197 && block < 260);
                    const bool silent = ch >= channels || (ch == 1 && block < 4) || cut;
                    input[n][ch] = silent ? T{} : T((block >= 260 ? .015 : 2.) * signal(t,ch,3));
                }
            for (auto* engine : std::array<Engine<T>*,3>{continuous.get(),guard.get(),combined.get()}) engine->event(block);
            continuous->render(input,a);
            guard->render(input,b);
            combined->render(input,c);
            const auto bytes = config.frames * sizeof(a[0]);
            if (std::memcmp(a.data(),b.data(),bytes) || std::memcmp(a.data(),c.data(),bytes))
            {
                std::cerr << "Continuous mismatch " << sizeof(T)*8 << ' ' << level << ' ' << channels
                          << ' ' << optimized << ' ' << block << '\n';
                return false;
            }
        }
    }
    return true;
}

#ifdef WFAW_PAIRED_7B2B
template<class T>
bool benchmark()
{
    constexpr auto rate = 48000.;
    using Clock = std::chrono::steady_clock;
    for (unsigned frames : {128u,256u}) for (unsigned level = 0; level < 6; ++level)
    for (unsigned branches : {0u,1u,3u,5u,9u}) for (unsigned source : {0u,3u,4u,5u,6u})
    {
        if (frames == 256 && level != 2) continue;
        if (source >= 4 && level != 2) continue;
        if (source >= 5 && branches != 0 && branches != 3 && branches != 9) continue;
        if (source == 0 && level != 2) continue;
        const unsigned instances = source == 6 ? 2 : 1;
        const unsigned repeats = level == 2 || (level == 5 && branches == 3) ? 3 : 1;
        const unsigned blocks = source >= 5 ? 210 : 96;
        for (unsigned repeat = 0; repeat < repeats; ++repeat)
        {
            std::array<std::array<std::unique_ptr<Engine<T>>,2>,3> runners;
            for (unsigned i = 0; i < instances; ++i)
            {
                runners[0][i].reset(protectedEngine<T>());
                runners[1][i] = std::make_unique<Fixture<T,wfaw::saturation::Bank<T,true,false>>>();
                runners[2][i] = std::make_unique<Fixture<T,wfaw::saturation::Bank<T,true,true>>>();
                for (auto& engine : runners) engine[i]->prepare({level,branches,frames,2,true});
            }
            std::array<Block<T>,2> input{};
            std::array<std::array<Block<T>,2>,3> output{};
            for (unsigned block = 0; block < blocks; ++block)
            {
                for (unsigned i = 0; i < instances; ++i)
                    for (unsigned n = 0; n < frames; ++n)
                        for (unsigned ch = 0; ch < 2; ++ch)
                        {
                            const bool silent = source == 4 && (block < 40 || block >= 64);
                            input[i][n][ch] = silent ? T{} : T(signal(block * frames + n + 37*i,ch,source == 0 ? 0 : 3));
                        }
                std::array<double,3> times{};
                for (unsigned pass = 0; pass < 3; ++pass)
                {
                    const unsigned build = (block + repeat + pass) % 3;
                    const auto begin = Clock::now();
                    for (unsigned i = 0; i < instances; ++i)
                    {
                        if (source >= 5) runners[build][i]->event(block);
                        runners[build][i]->render(input[i],output[build][i]);
                    }
                    times[build] = std::chrono::duration<double,std::micro>(Clock::now()-begin).count();
                }
                for (unsigned i = 0; i < instances; ++i)
                    if (std::memcmp(output[1][i].data(),output[2][i].data(),frames * sizeof(input[i][0]))) return false;
                if (block < 32 && source < 4) continue;
                std::cout << sizeof(T)*8 << ',' << frames << ',' << (1u<<level) << ',' << branches << ','
                          << source << ',' << instances << ',' << repeat << ',' << block << ','
                          << frames*1e6/rate << ',' << times[0] << ',' << times[1] << ',' << times[2] << '\n';
            }
        }
    }
    return true;
}
#endif
}
int main(int argc, char**)
{
#if defined(_M_X64) || defined(__SSE2__)
    _mm_setcsr(_mm_getcsr() | 0x8040u);
#endif
#ifdef WFAW_PAIRED_7B2B
    if (argc == 2)
    {
        std::cout << "bits,frames,factor,branches,source,instances,repeat,block,deadline_us,protected_us,guard_us,combined_us\n";
        return benchmark<float>() && benchmark<double>() ? 0 : 2;
    }
#endif
    if (!compare<float>() || !compare<double>()) return 1;
    std::cout << "Continuous, corrected and combined output matched for silence, movement and reprepare\n";
}
