#include "AutoGainWorker.h"
#include <cstdlib>
#include <ctime>
#include <iostream>
#include <numbers>
#if defined(_WIN32)
 #define NOMINMAX
 #include <windows.h>
 #include <psapi.h>
#endif

using namespace wfaw;
using namespace std::chrono_literals;

static void check(bool condition, const char* reason)
{
    if (!condition) { std::cerr << reason << '\n'; std::exit(1); }
}

static void qualify(double rate)
{
    using Clock = std::chrono::steady_clock;
    const auto started = Clock::now();
    const auto cpuStarted = std::clock();
    std::atomic_bool offline{false};
    gain::AutoGainWorker first(rate, 2, offline), second(rate, 2, offline);
    dsp::EqTargets eq;
    eq.bands[0] = {true, true, {dsp::FilterShape::bell, 35, 9, 20}};
    eq.bands[1] = {true, true, {dsp::FilterShape::bell, 82, -6, 16}};
    const auto response = gain::audibleBands(eq, rate);
    const auto fftSize = rate <= 48000 ? 32768 : rate <= 96000 ? 65536 : 131072;
    check(gain::needsPrecisionReplay(response.specs(), rate, fftSize), "expected precision replay");
    auto reference = std::make_unique<gain::ReplayGain>();
    check(reference->configure(rate, 2, 1), "oracle configure");
    first.configure(1, 1, true);
    second.configure(1, 1, true);
    check(first.request({response, 1, 1}), "first worker request");
    auto flat = gain::ResponseBands{};
    check(second.request({flat, 1, 1}), "second worker request");
    constexpr unsigned block = 2048;
    std::array<float, block> left{}, right{};
    const float* data[]{left.data(), right.data()};
    std::size_t sample = 0;
    auto feed = [&](std::size_t frames)
    {
        for (std::size_t i = 0; i < frames; ++i)
        {
            const auto sec = static_cast<double>(sample) / rate;
            const auto envelope = sec < 5.5 ? .14 : .07;
            left[i] = static_cast<float>(envelope * std::sin(2 * std::numbers::pi * 35 * sec)
                                      + .043 * std::cos(2 * std::numbers::pi * 82 * sec));
            right[i] = -left[i];
            reference->feed({left[i], right[i], 1, sample++});
        }
        check(first.capture(data, 2, frames, 1) && second.capture(data, 2, frames, 1), "paired workers dropped paced input");
    };
    const auto all = static_cast<std::size_t>(rate * 8);
    while (sample < all)
    {
        feed(std::min<std::size_t>(block, all - sample));
        std::this_thread::sleep_for(3ms);
    }
    const auto startDrain = Clock::now();
    gain::AutoGainWorker::Reply actual{}, other{};
    bool received = false;
    while (Clock::now() - startDrain < 3s)
    {
        if (first.reply(actual) && first.isCurrent(actual)) { received = true; break; }
        // Keep feeding during precision replay. This verifies that its capture
        // consumer remains live rather than sitting inside the replay job.
        feed(block);
        std::this_thread::sleep_for(6ms);
    }
    check(received && actual.held.valid && actual.serial == 1, "precision replay did not publish");
    check(second.reply(other) && other.held.valid && other.held.db == 0, "other instance lost flat response");
    const auto predicted = reference->predict(response.specs());
    check(predicted.status == gain::ReplayGain::Status::ready
         && std::abs(predicted.db - actual.held.db) < .20, "mixed-signal replay error");
    offline.store(true);
    check(!first.isCurrent(actual), "offline must invalidate asynchronous replies immediately");
    first.configure(2, 2, false);
    check(!first.isCurrent(actual), "stale replay survived stream invalidation");
    const auto bytes = gain::AutoGainWorker::storageBytes(rate);
    check(bytes <= 64 * 1024 * 1024, "per-instance Auto Gain storage exceeded covariance bound");
    std::cout << rate << " Hz: two workers, estimated bytes/instance " << bytes
              << ", mixed replay error " << std::abs(predicted.db - actual.held.db)
              << " dB, wall " << std::chrono::duration<double>(Clock::now()-started).count()
              << " s, process clock " << double(std::clock()-cpuStarted)/CLOCKS_PER_SEC << " s";
   #if defined(_WIN32)
    FILETIME created{}, exited{}, kernel{}, user{};
    if (GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user))
    {
        const auto seconds = [](FILETIME value)
        {
            return double((std::uint64_t(value.dwHighDateTime) << 32) | value.dwLowDateTime) / 1.0e7;
        };
        std::cout << ", cumulative process CPU " << seconds(kernel) + seconds(user) << " s";
    }
    PROCESS_MEMORY_COUNTERS memory{};
    if (K32GetProcessMemoryInfo(GetCurrentProcess(), &memory, sizeof(memory)))
        std::cout << ", working set " << memory.WorkingSetSize << ", cumulative peak " << memory.PeakWorkingSetSize;
   #endif
    std::cout << '\n';
}

static void qualifyRouted()
{
    using routing::Placement;
    using Shape = dsp::FilterShape;
    constexpr double rate = 48000;
    constexpr std::size_t block = 1024;
    std::atomic_bool offline{false};
    auto correlated = std::make_unique<gain::AutoGainWorker>(rate, 2, offline);
    auto opposed = std::make_unique<gain::AutoGainWorker>(rate, 2, offline);
    dsp::EqTargets eq;
    eq.bands[0] = {true, true, {Shape::bell, 1500, 6, 1}, Placement::side};
    auto side = gain::audibleBands(eq, rate);
    check(side.mixed && !gain::needsPrecisionReplay(side.specs(), rate, 32768), "ordinary routed prediction");
    for (auto* worker : {correlated.get(), opposed.get()})
    {
        worker->configure(1, 1, true);
        check(worker->request({side, 1, 1}), "routed request");
    }
    std::array<float, block> left{}, right{};
    const float* same[]{left.data(), left.data()};
    const float* opposite[]{left.data(), right.data()};
    std::size_t sample = 0;
    auto feed = [&](bool extreme)
    {
        for (std::size_t i = 0; i < block; ++i, ++sample)
        {
            const auto seconds = sample / rate;
            left[i] = static_cast<float>(extreme ? .03 * std::sin(2 * std::numbers::pi * 35 * seconds)
                                                  + .1 * std::cos(2 * std::numbers::pi * 997 * seconds)
                                                : .1 * std::sin(2 * std::numbers::pi * 1500 * seconds));
            right[i] = extreme ? static_cast<float>(-.02 * std::cos(2 * std::numbers::pi * 35 * seconds)
                                                   + .05 * std::sin(2 * std::numbers::pi * 997 * seconds))
                               : -left[i];
        }
        check(correlated->capture(same, 2, block, 1) && opposed->capture(opposite, 2, block, 1),
              "routed workers dropped capture");
        std::this_thread::sleep_for(5ms);
    };
    gain::AutoGainWorker::Reply a{}, b{};
    bool gotA = false, gotB = false;
    for (unsigned i = 0; i < 400 && (!gotA || !gotB); ++i)
    {
        feed(false);
        if (!gotA && correlated->reply(a)) gotA = correlated->isCurrent(a);
        if (!gotB && opposed->reply(b)) gotB = opposed->isCurrent(b);
    }
    check(gotA && gotB && std::abs(a.held.db) < .03 && std::abs(b.held.db + 6) < .03,
          "routed covariance failed to distinguish phase-coherent stereo");
    for (std::size_t i = 1; i < eq.bands.size(); ++i)
        eq.bands[i] = {true, true, {Shape::bell, 100. + 260. * i, i % 2 ? 2. : -2., 1.}, Placement(i % 5)};
    eq.bands[0].spec = {Shape::bell, 35, 18, 24};
    auto precision = gain::audibleBands(eq, rate);
    check(precision.count == 24 && precision.mixed && gain::needsPrecisionReplay(precision.specs(), rate, 32768),
          "24-band precision routing fixture");
    opposed->configure(1, 2, true);
    check(!opposed->isCurrent(b) && opposed->request({precision, 1, 2}), "old covariance reply stayed current");
    auto reference = std::make_unique<gain::ReplayGain>();
    check(reference->configure(rate, 2, 1), "routed reference configure");
    std::size_t frames = 0;
    for (unsigned i = 0; i < 900; ++i)
    {
        feed(true);
        for (std::size_t j = 0; j < block; ++j) reference->feed({left[j],right[j],1,frames++});
        // Keep both capture consumers fed while invalidating the first replay.
        if (i == 399)
        {
            eq.bands[0].placement = Placement::mid;
            precision = gain::audibleBands(eq, rate);
            opposed->configure(1, 3, true);
            check(opposed->request({precision, 1, 3}), "rapid routed replay retarget");
        }
        if (i <= 399 || !opposed->reply(b) || !opposed->isCurrent(b) || b.serial != 3) continue;
        const auto ordered = precision.ordered();
        const auto oracle = reference->predictRouted(std::span(ordered.data(), precision.count));
        check(oracle.status == gain::ReplayGain::Status::ready && std::abs(oracle.db-b.held.db) < .20,
              "routed worker precision result differs from ordered oracle");
        std::cout << "Routed correlated Side correction " << a.held.db << " dB (0 expected), 24-band replay error "
                  << std::abs(oracle.db-b.held.db) << " dB, no paced capture drops\n";
        return;
    }
    check(false, "latest routed precision request did not publish");
}

int main()
{
    for (double rate : {8000., 48000., 96000., 192000., 384000.}) qualify(rate);
    qualifyRouted();
}
