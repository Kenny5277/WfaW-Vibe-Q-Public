#include "ThresholdLearn.h"
#include "ThresholdState.h"

#include <iostream>
#include <stdexcept>
#include <vector>

namespace {
using namespace wfaw;
using dsp::ThresholdDirection;

void require(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

void law()
{
    using dsp::dynamic_detail::kneeOver;
    require(kneeOver(-3.001) == 0. && kneeOver(-3.) == 0. && kneeOver(3.) == 3.
        && kneeOver(3.001) == 3.001 && kneeOver(0.) == .75, "six-decibel knee boundaries");
    for (const auto direction : {ThresholdDirection::above, ThresholdDirection::below})
        for (const double sign : {-1., 1.})
        {
            dsp::dynamic_detail::Controller control;
            control.set({true, sign * 9., -30., 5., 25., direction}, 48000., 480);
            for (const double x : {-20., -2., 0., 2., 20.})
            {
                const double level = -30. + (direction == ThresholdDirection::below ? -x : x);
                const double amplitude = std::sqrt(2.) * std::pow(10., level / 20.);
                for (unsigned i = 0; i < 48000; ++i)
                    control.tick({amplitude * std::sin(i * std::numbers::pi_v<double> / 24.), 0.}, {1., 0., 0.},
                        1, dsp::FilterShape::bell, 1000., 1., 0., 48000.);
                require(std::abs(control.modulation() - sign * std::min(9., kneeOver(x))) < .04, "one of four dynamic laws");
            }
        }
}

void ballistics()
{
    dsp::dynamic_detail::Controller control;
    dsp::DynamicSettings settings{true, 6., -24., 10., 100.};
    control.set(settings, 48000., 480);
    const auto tick = [&](unsigned count, bool available)
    {
        for (unsigned i = 0; i < count; ++i)
            control.tick({}, {1., 0., 0.}, 1, dsp::FilterShape::bell, 1000., 1., 0., 48000., available);
        return control.modulation();
    };
    require(tick(24000, true) == 0., "Above silence activated");
    settings.direction = ThresholdDirection::below;
    control.set(settings, 48000., 480);
    const auto afterAttack = tick(480, true);
    require(std::abs(afterAttack - 6. * -std::expm1(-1.)) < 1e-10, "Below 10 ms attack");
    const auto afterRelease = tick(4800, false);
    require(std::abs(afterRelease - afterAttack * std::exp(-1.)) < 1e-10, "Below 100 ms unavailable release");
}

template<class Sample>
void availability(double rate, unsigned channels, unsigned auxiliary)
{
    dsp::EqTargets targets;
    for (auto& band : targets.bands) band.present = false;
    auto& band = targets.bands[0];
    band = {true, true, {dsp::FilterShape::bell, 40., 25., 24.}, routing::Placement::stereo,
            {true, 18., -35., 5., 40., ThresholdDirection::below}, dsp::DetectorSource::external};
    dsp::EqEngine engine;
    require(engine.prepare(rate, channels, targets), "Below engine prepare");
    std::array<Sample, 257> left{}, right{}, scL{}, scR{};
    Sample* data[]{left.data(), right.data()};
    const auto run = [&](unsigned frames, bool connected, Sample value)
    {
        scL.fill(value);
        scR.fill(value);
        unsigned block = 1;
        while (frames)
        {
            const auto count = std::min(frames, block);
            left.fill(Sample(.02));
            right.fill(Sample(-.04));
            require(engine.process(data, channels, count, nullptr, nullptr,
                {connected ? scL.data() : nullptr, connected && auxiliary == 2 ? scR.data() : nullptr}), "Below process");
            frames -= count;
            block = 1 + (block + 128) % (unsigned)left.size();
        }
    };
    const auto rateFrames = static_cast<unsigned>(rate);
    run(rateFrames, false, 0);
    require(engine.dynamicDb(0) == 0., "unavailable auxiliary triggered Below");
    run(rateFrames / 100, true, 0);
    require(engine.dynamicDb(0) == 0., "startup Below engaged before narrow detector settled");
    run(rateFrames, true, 0);
    require(std::abs(engine.dynamicDb(0) - 5.) < 1e-6, "silence did not legitimately reach total gain limit");
    run(1, false, 0);
    require(engine.dynamicDb(0) > 4.9 && engine.dynamicDb(0) < 5., "bus removal did not start a smooth release");
    run(rateFrames, false, 0);
    require(std::abs(engine.dynamicDb(0)) < 1e-8, "Below failed to release when unavailable");
    run(rateFrames, true, Sample(1e-10));
    require(std::abs(engine.dynamicDb(0) - 5.) < 1e-6, "legitimate quiet input did not trigger");
    run(rateFrames, true, std::numeric_limits<Sample>::quiet_NaN());
    require(std::abs(engine.dynamicDb(0)) < 1e-8 && engine.stats().invalidSidechain == rateFrames, "invalid samples triggered Below");
    run(rateFrames, true, 0);
    const auto before = engine.dynamicDb(0);
    band.dynamics.rangeDb = -18.;
    require(engine.setTargets(targets), "Below range automation");
    run(1, true, 0);
    require(std::abs(engine.dynamicDb(0) - before) < .02, "range reversal discontinuity");
    run(rateFrames, true, 0);
    require(std::abs(engine.dynamicDb(0) + 18.) < 1e-6, "Below negative range");
    band.dynamics.direction = ThresholdDirection::above;
    require(engine.setTargets(targets), "direction automation");
    run(1, true, 0);
    require(engine.dynamicDb(0) < -17.9 && engine.dynamicDb(0) > -18., "direction switch discontinuity");
    run(rateFrames, true, 0);
    require(std::abs(engine.dynamicDb(0)) < 1e-8, "switch to Above did not approach static response");
}

void placements()
{
    for (const auto shape : {dsp::FilterShape::bell, dsp::FilterShape::lowShelf, dsp::FilterShape::highShelf})
        for (unsigned channels : {1u, 2u})
            for (unsigned auxiliary : {0u, 1u, 2u})
                for (const auto p : {routing::Placement::stereo, routing::Placement::left, routing::Placement::right,
                                    routing::Placement::mid, routing::Placement::side})
                {
                    dsp::EqTargets targets;
                    auto& band = targets.bands[0];
                    band = {true, true, {shape, 1000., 0., 1.}, p, {true, -4., -24., 1., 30., ThresholdDirection::below},
                            auxiliary ? dsp::DetectorSource::external : dsp::DetectorSource::internal};
                    dsp::EqEngine engine;
                    require(engine.prepare(44100., channels, targets), "placement prepare");
                    std::array<float, 512> mainL{}, mainR{}, silence{};
                    float* data[]{mainL.data(), mainR.data()};
                    for (unsigned i = 0; i < 24; ++i)
                        require(engine.process(data, channels, mainL.size(), nullptr, nullptr,
                                    {auxiliary ? silence.data() : nullptr, auxiliary == 2 ? silence.data() : nullptr}), "placement processing");
                    const bool active = (channels == 2 || routing::monoActive(p)) && !(auxiliary == 1 && p == routing::Placement::side);
                    require(std::abs(engine.dynamicDb(0) - (active ? -4. : 0.)) < 1e-7, "Below layout and placement availability");
                }
}

void migration()
{
    state::Targets target;
    target.eq.bands[1].detectorSource = dsp::DetectorSource::external;
    target.eq.bands[1].dynamics.thresholdDb = -32.4;
    target.eq.bands[1].dynamics.direction = ThresholdDirection::below;
    target.outputGainDb = -3.;
    target.autoGain = true;
    target.held = {1.25, true, false, 0};
    const auto bytes = state8::encode(target);
    require(bytes && bytes->at(4) == 8, "schema 8 encode");
    const auto recalled = state8::decode(*bytes);
    require(recalled && dsp::sameTarget(recalled->eq.bands[1], target.eq.bands[1]), "schema 8 dormant direction recall");
    const auto old = state7::encode(target);
    const auto migrated = old ? state8::decode(*old) : std::nullopt;
    require(migrated && migrated->eq.bands[1].detectorSource == dsp::DetectorSource::external
        && migrated->eq.bands[1].dynamics.thresholdDb == -32.4
        && migrated->outputGainDb == -3. && migrated->autoGain && migrated->held.valid && migrated->held.db == 1.25
        && migrated->eq.bands[1].dynamics.direction == ThresholdDirection::above, "schema 7 direction migration");
    auto corrupt = *bytes;
    corrupt[state7::size + 1] = 2;
    require(!state8::decode(corrupt), "invalid direction byte accepted");
}

void learning()
{
    // Two seconds of readings at four calibrated levels, with transients and silence.
    // Include a sustained control, a strongly bimodal source and a quieter active passage.
    const auto test = [](const char* name, const std::array<int, 200>& levels)
    {
        learn::Statistics stats;
        std::vector<int> active;
        for (const auto level : levels)
        {
            stats.add(std::pow(10., level / 10.), true);
            if (level >= -80) active.push_back(level);
        }
        const auto above = learn::threshold(stats.mean());
        const auto below = learn::threshold(stats.mean(), ThresholdDirection::below);
        require(above && below && std::abs(*above - *below - 6.) < 1e-10, "direction-aware estimator");
        std::sort(active.begin(), active.end());
        const auto quantile = [&](double q) { return active[static_cast<std::size_t>(q * (active.size() - 1))]; };
        const auto saturated = [&](double threshold)
        {
            return std::count_if(active.begin(), active.end(), [&](int level) { return threshold - level >= 6.; });
        };
        const auto learned = stats.belowThreshold();
        require(std::isfinite(learned) && learned <= *below + .00001 && saturated(learned) == 0,
            "Learn placed steady, quiet or transient passages at full range");
        std::cout << name << " active=" << active.size() << " mean-3=" << *below << " median=" << quantile(.5)
            << " p35=" << quantile(.35) << " selected=" << learned << " active at -/+6dB cap="
            << saturated(*below) << '/' << saturated(quantile(.5)) << '/' << saturated(quantile(.35))
            << '/' << saturated(learned) << '\n';
    };
    std::array<int, 200> levels{};
    levels.fill(-24);
    test("sustained", levels);
    std::fill_n(levels.begin(), 80, -42);
    std::fill_n(levels.begin() + 180, 15, -100);
    std::fill_n(levels.begin() + 195, 5, -12);
    test("quiet loud transient silence", levels);
    levels.fill(-50);
    std::fill_n(levels.begin(), 35, -18);
    std::fill_n(levels.begin() + 195, 5, -8);
    test("mostly quiet with accent", levels);
    require(!learn::threshold(0., ThresholdDirection::below), "insufficient Below signal replaced previous threshold");
}
}

int main()
{
    try
    {
        law();
        ballistics();
        for (const auto rate : {44100., 48000., 96000.})
            for (unsigned channels : {1u, 2u})
            {
                availability<float>(rate, channels, 1);
                availability<double>(rate, channels, 2);
            }
        placements();
        migration();
        learning();
        std::cout << "Phase 5F dynamics checks passed\n";
    }
    catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
