#include "DynamicState.h"
#include "ResponseFreshness.h"
#include "ResponseQueue.h"
#include "fixtures/phase4e/LegacyRoutedEngine.h"
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace {
using namespace wfaw;
using namespace wfaw::dsp;
using routing::Placement;
constexpr double rate = 48000;
constexpr double tau = 2 * std::numbers::pi;

void check(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

double tone(double frequency, std::size_t sample, double phase = 0)
{
    return .25 * std::sin(tau * frequency * double(sample) / rate + phase);
}

template<class Sample>
void partitions(double fs, unsigned channels, bool dynamic)
{
    EqTargets targets;
    for (unsigned i = 0; i < bandCount; ++i)
        targets.bands[i] = {true, i % 4 != 0, {FilterShape(i % 5), 30. + i * 240., double(int(i % 7) - 3), 2.},
                            Placement(i % 5), {dynamic, i % 2 ? -10. : 10., -48., 1., 70.}};
    const auto staticTargets = [](const EqTargets& input)
    {
        baseline::EqTargets result;
        result.bypass = input.bypass;
        for (unsigned i = 0; i < bandCount; ++i)
        {
            const auto& b = input.bands[i];
            result.bands[i] = {b.present, b.enabled, b.spec, b.placement};
        }
        return result;
    };
    EqEngine engine, reference;
    baseline::EqEngine legacy;
    check(engine.prepare(fs, channels, targets) && reference.prepare(fs, channels, targets)
          && legacy.prepare(fs, channels, staticTargets(targets)), "partition prepare");
    constexpr unsigned frames = 517;
    for (unsigned event = 0; event < 36; ++event)
    {
        auto& b = targets.bands[event % bandCount];
        b.spec = {FilterShape((event + 1) % 5), 23. + event * 11., double(int(event % 15) - 7), 24.};
        b.enabled = !b.enabled;
        b.placement = Placement((event / 2 + 1) % 5);
        b.dynamics.rangeDb = event % 2 ? 6 : -12;
        b.dynamics.thresholdDb = -25. - event;
        targets.bypass = event % 9 == 5;
        check(engine.setTargets(targets) && reference.setTargets(targets) && legacy.setTargets(staticTargets(targets)),
              "partition target");
        std::array<std::array<Sample, frames>, 2> actual{};
        for (unsigned i = 0; i < frames; ++i)
        {
            const auto t = (event * frames + i) / fs;
            actual[0][i] = Sample(.07 * std::cos(tau * 1301 * t) + .21 * std::sin(tau * 57 * t));
            actual[1][i] = Sample(.11 * std::cos(tau * 67 * t) - .17 * std::sin(tau * 917 * t));
        }
        auto expected = actual;
        Sample* whole[]{actual[0].data(), actual[1].data()};
        check(engine.process(whole, channels, frames), "unpartitioned process");
        if (dynamic)
        {
            for (unsigned offset = 0; offset < frames;)
            {
                const auto count = std::min(frames - offset, 1 + (offset * 17) % 113);
                Sample* slice[]{expected[0].data() + offset, expected[1].data() + offset};
                check(reference.process(slice, channels, count), "partitioned process");
                offset += count;
            }
        }
        else
        {
            Sample* frozen[]{expected[0].data(), expected[1].data()};
            check(legacy.process(frozen, channels, frames), "legacy process");
        }
        for (unsigned i = 0; i < channels; ++i)
            check(std::memcmp(actual[i].data(), expected[i].data(), frames * sizeof(Sample)) == 0,
                  dynamic ? "dynamic partition changed bits" : "static processing changed Phase 4E bits");
    }
}

void crossfade()
{
    double worst = 0;
    for (bool changeShape : {false, true})
        for (unsigned route = 0; route < 5; ++route)
            for (double range : {-12., 12.})
                for (unsigned channels : {1u, 2u})
                {
                    EqTargets targets;
                    targets.bands[0] = {true, true, {FilterShape::bell, 1000, 0, 2},
                                        Placement(route), {true, range, -55, 1, 100}};
                    EqEngine underTest, wet, next;
                    check(underTest.prepare(rate, channels, targets) && wet.prepare(rate, channels, targets), "fade prepare");
                    targets.bands[0].enabled = changeShape;
                    if (changeShape) targets.bands[0].spec = {FilterShape::highCut, 1400, 0, 1};
                    check(next.prepare(rate, channels, targets), "second path prepare");
                    const auto input = [](unsigned sample) { return std::array{tone(1000, sample), .8 * tone(1000, sample, .7)}; };
                    const auto tick = [channels](EqEngine& engine, std::array<double, 2> in)
                    {
                        double* data[]{&in[0], &in[1]};
                        check(engine.process(data, channels, 1), "fade process");
                        return in;
                    };
                    for (unsigned sample = 0; sample < 12000; ++sample)
                    {
                        tick(underTest, input(sample));
                        tick(wet, input(sample));
                    }
                    check(underTest.setTargets(targets), "begin fade");
                    for (unsigned sample = 0; sample <= 480; ++sample)
                    {
                        const auto x = input(sample + 12000);
                        const auto actual = tick(underTest, x), a = tick(wet, x), b = tick(next, x);
                        for (unsigned channel = 0; channel < channels; ++channel)
                            worst = std::max(worst, std::abs(actual[channel] - std::lerp(a[channel], b[channel], sample / 480.)));
                    }
                }
    check(worst < 4e-15, "zero-static-gain topology fade differs from the two independent paths");
    std::cout << "40 zero-static-gain topology fades, max absolute error " << worst << '\n';
}

void detector()
{
    const auto settled = [](FilterShape shape, double center, double hz, double base = 0, double range = -12)
    {
        EqTargets targets;
        targets.bands[0] = {true, true, {shape, center, base, 24}, Placement::stereo, {true, range, -23, 10, 100}};
        EqEngine engine;
        check(engine.prepare(rate, 1, targets), "detector prepare");
        for (unsigned i = 0; i < unsigned(rate * 2); ++i)
        {
            double x = .8 * tone(hz, i);
            double* data[]{&x};
            check(engine.process(data, 1, 1) && std::isfinite(x), "detector output");
        }
        return engine.dynamicDb(0);
    };
    const auto bass = settled(FilterShape::bell, 30, 30);
    const auto outOfBand = settled(FilterShape::bell, 30, 60);
    check(bass < -5 && bass > -7 && std::abs(outOfBand) < .2, "adaptive bass isolation");
    check(settled(FilterShape::lowShelf, 1000, 30) < -4
          && settled(FilterShape::highShelf, 1000, 8000) < -4, "shelf detector activity");
    check(settled(FilterShape::lowCut, 1000, 30) == 0 && settled(FilterShape::highCut, 1000, 8000) == 0,
          "cut detector must be dormant");
    check(std::abs(settled(FilterShape::bell, 1000, 1000, 29, 12) - 1) < 1e-9
          && std::abs(settled(FilterShape::bell, 1000, 1000, -29) + 1) < 1e-9, "total gain clamp");

    // Low-shelf DC settles at a constant detector power. At the flat range cap
    // attack/release can be compared directly to the independent one-pole law.
    dynamic_detail::Controller controller;
    controller.set({true, -6, -60, 25, 100}, rate, 2);
    const routing::Projection stereo{1, 0, 1};
    const auto tick = [&](double input)
    {
        return controller.tick({input, 0}, stereo, 1, FilterShape::lowShelf, 1000, 1, 0, rate);
    };
    double first = 0;
    for (unsigned i = 0; i < 4800 && first == 0; ++i) first = tick(.25);
    check(first < 0, "DC did not trigger the low shelf detector");
    // Saturated DC will settle to exactly .25^2. Test the tail inside the
    // attack interval after the detector has already reached the gain cap.
    double at = first;
    for (unsigned i = 0; i < 200; ++i) at = tick(.25);
    const double start = at;
    for (unsigned i = 0; i < 1200; ++i) at = tick(.25);
    check(std::abs(at - (-6 + (start + 6) * std::exp(-1.0))) < 1e-9, "gain attack time constant");
    for (unsigned i = 0; i < 48000; ++i) tick(0);
    const auto releaseStart = controller.modulation();
    for (unsigned i = 0; i < 4800; ++i) at = tick(0);
    check(releaseStart < 0 && std::abs(at / releaseStart - std::exp(-1.0)) < 1e-9, "gain release time constant");
    check(tick(std::numeric_limits<double>::infinity()) == 0 && tick(0) == 0, "detector invalid input or silence");
    std::cout << "30 Hz narrow bell " << bass << " dB, 60 Hz rejection " << outOfBand
              << " dB. Shelf, dormant cuts, signed limits and ballistics passed.\n";
}

void routingAndFeedForward()
{
    for (unsigned i = 0; i < 5; ++i)
    {
        const auto placement = Placement(i);
        const bool rejectOpposed = placement == Placement::mid;
        const bool rejectIdentical = placement == Placement::side;
        for (bool opposed : {false, true})
        {
            EqTargets dynamicsOnly;
            dynamicsOnly.bands[1] = {true, true, {FilterShape::bell, 1000, 0, 2},
                                     placement, {true, -8, -55, 1, 100}};
            auto withUpstream = dynamicsOnly;
            withUpstream.bands[0] = {true, true, {FilterShape::bell, 1000, 15, 2}};
            EqEngine engine, reference;
            check(engine.prepare(rate, 2, dynamicsOnly) && reference.prepare(rate, 2, withUpstream),
                  "feed-forward prepare");
            for (unsigned sample = 0; sample < 10000; ++sample)
            {
                double left = tone(1000, sample), right = opposed ? -left : left;
                const auto dryLeft = left, dryRight = right;
                auto boostedLeft = left, boostedRight = right;
                double* a[]{&left, &right};
                double* b[]{&boostedLeft, &boostedRight};
                check(engine.process(a, 2, 1) && reference.process(b, 2, 1), "feed-forward process");
                check(engine.dynamicDb(1) == reference.dynamicDb(1), "upstream EQ contaminated detector input");
                check((placement != Placement::left || right == dryRight)
                      && (placement != Placement::right || left == dryLeft), "unselected channel changed");
            }
            const bool inactive = (opposed && rejectOpposed) || (!opposed && rejectIdentical);
            check(inactive ? engine.dynamicDb(1) == 0 : engine.dynamicDb(1) < -7.99, "stereo projection detection");
        }
    }
    std::cout << "Five placements and correlated/opposed fixtures passed raw feed-forward and isolation checks.\n";
}

void stateMigration()
{
    state::Targets targets;
    targets.eq.bands[1] = {true, true, {FilterShape::lowCut, 50, 0, .707}, Placement::mid};
    targets.autoGain = true;
    targets.held = {2.25, true, false, 2};
    targets.outputGainDb = 7;
    for (unsigned i = 0; i < bandCount; ++i)
        targets.eq.bands[i].dynamics = {i % 2 != 0, double(i) - 12, -20. - i, 1. + i, 50. + i};
    const auto legacy = state::encode(targets);
    const auto bytes = state6::encode(targets);
    check(legacy && bytes && bytes->size() == 1488 && (*bytes)[4] == 6, "schema 6 encode or wire size");
    auto prefix = *legacy;
    prefix[4] = 6;
    check(std::equal(prefix.begin(), prefix.end(), bytes->begin()), "schema 5 prefix changed");
    const auto decoded = state6::decode(*bytes), migrated = state6::decode(*legacy);
    check(decoded && migrated && state6::encode(*decoded) == bytes, "schema 6 byte round trip or schema 5 migration");
    check(migrated->held.db == 2.25 && migrated->held.channels == 2 && migrated->outputGainDb == 7, "lost held gain");
    for (unsigned i = 0; i < bandCount; ++i)
    {
        check(sameTarget(targets.eq.bands[i], decoded->eq.bands[i]), "lost dynamic target");
        check(migrated->eq.bands[i].dynamics == DynamicSettings{}, "legacy dynamic defaults");
        auto broken = *bytes;
        const auto offset = state::stateSize + state6::dynamicSlotSize * i;
        broken[offset] = 2;
        check(!state6::decode(broken), "invalid dynamics flag accepted");
        for (unsigned field = 0; field < 4; ++field)
            for (double value : {std::numeric_limits<double>::quiet_NaN(), 1.0e8})
            {
                broken = *bytes;
                state::putDouble(broken, offset + 1 + 8 * field, value);
                check(!state6::decode(broken), "invalid dynamics field accepted");
            }
    }
    for (std::size_t n = 0; n < bytes->size(); ++n)
        check(!state6::decode(std::span(*bytes).first(n)), "truncated schema 6 accepted");
    std::cout << "Schema 6 prefix, all-slot round trip, defaults, truncation and malformed fields passed.\n";
}

void queueAndFreshness()
{
    telemetry::SpscQueue<ResponseFrame> queue;
    std::atomic_bool done{false};
    unsigned sent = 0, consumed = 0;
    bool intact = true;
    std::thread producer([&]
    {
        for (std::uint64_t i = 1; i <= 500000; ++i)
        {
            ResponseFrame frame;
            frame.sample = i;
            frame.generation = i % 11;
            for (unsigned slot = 0; slot < bandCount; ++slot)
                frame.slots[slot].a.raw.g = double(i * 3 + slot);
            if (queue.push(frame)) ++sent;
        }
        done.store(true, std::memory_order_release);
    });
    std::thread consumer([&]
    {
        std::uint64_t last = 0;
        auto read = [&]
        {
            ResponseFrame frame;
            if (!queue.pop(frame)) return false;
            intact &= frame.sample > last && frame.generation == frame.sample % 11;
            for (unsigned slot = 0; slot < bandCount; ++slot)
                intact &= frame.slots[slot].a.raw.g == double(frame.sample * 3 + slot);
            last = frame.sample;
            ++consumed;
            return true;
        };
        while (!done.load(std::memory_order_acquire))
            if (!read()) std::this_thread::yield();
        while (read()) {}
    });
    producer.join();
    consumer.join();
    check(sent == consumed && consumed > 0 && intact, "torn or reordered SPSC snapshot");
    telemetry::ResponseFreshness freshness;
    freshness.reset(1);
    ResponseFrame frame;
    frame.valid = true;
    frame.generation = 1;
    frame.sample = 800;
    check(freshness.accept(frame, 1000) && freshness.get(1100) && !freshness.get(1101), "snapshot expiry");
    check(!freshness.accept(frame, 1200), "duplicate snapshot");
    freshness.reset(2);
    check(!freshness.accept(frame, 1220) && !freshness.get(1220), "stale epoch accepted");
    std::cout << consumed << " coherent telemetry frames in 500000 attempts, frame "
              << sizeof(ResponseFrame) << " bytes, queue " << sizeof(queue) << " bytes.\n";
}
}

int main()
{
    try
    {
        for (double fs : {8000., 44100., 48000., 96000., 192000., 384000.})
            for (unsigned channels : {1u, 2u})
                for (bool dynamic : {false, true})
                {
                    partitions<float>(fs, channels, dynamic);
                    partitions<double>(fs, channels, dynamic);
                }
        std::cout << "24 routed static legacy comparisons and 24 dynamic partition comparisons were bit-exact.\n";
        crossfade();
        detector();
        routingAndFeedForward();
        stateMigration();
        queueAndFreshness();
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
