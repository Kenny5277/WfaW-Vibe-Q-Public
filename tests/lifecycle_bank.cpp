// Engineering 02A, M-A. Core lifecycle qualification of the saturation bank,
// the Airwindows tape lanes and the lifecycle recorder. No JUCE dependency.
//
//   lifecycle_bank                 mandatory assertions, non-zero exit on failure
//   lifecycle_bank --characterize  reports present behaviour and asserts none of it
#include "LifecycleTelemetry.h"
#include "SaturationBank.h"
#include "TapePerformanceFixtures.h"
#include <cstring>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {
using namespace wfaw::saturation;
using wfaw::routing::Placement;
namespace tape = wfaw::tape;
namespace life = wfaw::lifecycle;

unsigned failures{};

void expect(bool condition, const std::string& what)
{
    if (condition) return;
    if (++failures <= 60) std::cerr << "FAIL " << what << '\n';
}

enum class Setup { global8, global9, selective, multibranch };
constexpr std::array setups{Setup::global8, Setup::global9, Setup::selective, Setup::multibranch};
constexpr const char* setupNames[]{"global Tape 8", "global Tape 9", "selective", "multibranch"};

void stage(Settings& settings, unsigned index, Model model, Placement placement, float frequency,
           tape::Mapping mapping, tape::Architecture architecture = tape::Architecture::rateAware)
{
    auto& region = settings.regions[index];
    region = {frequency, 1.4f, 24.f, 1.f, model, placement, true};
    region.tapeOptions = {architecture, mapping};
}

Settings make(Setup setup, unsigned level)
{
    Settings s;
    s.level = level;
    switch (setup)
    {
        case Setup::global8:
            stage(s, 0, Model::tape8, Placement::stereo, 100, tape::Mapping::anchorC);
            break;
        case Setup::global9:
            stage(s, 0, Model::tape9, Placement::stereo, 100, tape::Mapping::anchorC);
            break;
        case Setup::selective:
            stage(s, 2, Model::tape8, Placement::left, 410, tape::Mapping::anchorB);
            stage(s, 4, Model::tape9, Placement::mid, 3390, tape::Mapping::tapeFirst);
            break;
        case Setup::multibranch:
            stage(s, 0, Model::tape9, Placement::stereo, 100, tape::Mapping::anchorC);
            stage(s, 1, Model::tape8, Placement::side, 220, tape::Mapping::tapeOnly);
            stage(s, 3, Model::tape9, Placement::right, 1081, tape::Mapping::anchorC, tape::Architecture::native);
            stage(s, 5, Model::tape9, Placement::stereo, 4500, tape::Mapping::proportional, tape::Architecture::optimized);
            stage(s, 8, Model::tape8, Placement::mid, 90, tape::Mapping::unityClip);
            break;
    }
    return s;
}

// Longer than latency, 512 warm-up samples and the 20 ms fade-in together.
unsigned window(double rate) { return unsigned(rate * .03) + 1600; }

template<class T> using Render = std::vector<std::array<T, 2>>;

// Hot and asymmetric, so the clip states and the Tape 9 generator are exercised.
template<class T>
std::array<T, 2> excite(unsigned n)
{
    return {T(2.5 * wfaw::tape_performance::signal(n, 0) + .27),
            T(2.5 * wfaw::tape_performance::signal(n, 1) - .18)};
}

template<class T>
Render<T> render(Bank<T>& bank, unsigned frames, unsigned channels)
{
    Render<T> output(frames);
    for (unsigned n = 0; n < frames; ++n) output[n] = bank.tick(excite<T>(n), channels, false);
    return output;
}

template<class T>
bool same(const Render<T>& a, const Render<T>& b)
{
    const auto finite = [](const auto& audio) {
        return std::all_of(audio.begin(), audio.end(), [](const auto& frame) {
            return std::isfinite(frame[0]) && std::isfinite(frame[1]);
        });
    };
    return a.size() == b.size() && finite(a) && finite(b)
        && std::memcmp(a.data(), b.data(), a.size() * sizeof(a[0])) == 0;
}

// The order used by the diagnostic's RenderPath::prepare.
template<class T>
void start(Bank<T>& bank, double rate, const Settings& settings, double held = 0.)
{
    bank.restoreGain(held);
    bank.prepare(rate, settings);
}

template<class T>
Render<T> fresh(double rate, const Settings& settings, unsigned channels, double held = 0.)
{
    auto bank = std::make_unique<Bank<T>>();
    start(*bank, rate, settings, held);
    return render(*bank, window(rate), channels);
}

template<class T>
std::string label(const char* id, Setup setup, unsigned level, unsigned channels)
{
    return std::string(id) + ' ' + setupNames[unsigned(setup)] + " factor " + std::to_string(1u << level)
        + " channels " + std::to_string(channels) + " bits " + std::to_string(sizeof(T) * 8);
}

// C1: repeated preparation, and two fresh instances agree.
template<class T>
void repeatedPrepare()
{
    auto bank = std::make_unique<Bank<T>>();
    for (auto setup : setups)
        for (unsigned level = 0; level < 6; ++level)
            for (unsigned channels : {1u, 2u})
            {
                const auto settings = make(setup, level);
                const auto expected = fresh<T>(48000., settings, channels);
                expect(same(expected, fresh<T>(48000., settings, channels)), label<T>("C1 determinism", setup, level, channels));
                for (unsigned cycle = 0; cycle < 3; ++cycle)
                {
                    start(*bank, 48000., settings);
                    expect(bank->activeLevel() == level, label<T>("C1 active factor", setup, level, channels));
                    expect(same(expected, render(*bank, window(48000.), channels)), label<T>("C1 repeat", setup, level, channels));
                }
            }
}

// C2: one instance across a sample-rate cycle.
template<class T>
void rateCycle()
{
    for (auto setup : {Setup::selective, Setup::multibranch})
        for (unsigned level : {0u, 2u, 5u})
        {
            const auto settings = make(setup, level);
            auto bank = std::make_unique<Bank<T>>();
            for (double rate : {44100., 48000., 88200., 96000., 192000., 384000., 44100.})
            {
                start(*bank, rate, settings);
                expect(same(fresh<T>(rate, settings, 2), render(*bank, window(rate), 2)),
                       label<T>("C2", setup, level, 2) + " rate " + std::to_string(rate));
            }
        }
}

// C3: re-preparation during warm-up, rise, playing and retirement.
template<class T>
void midTransition()
{
    for (unsigned level : {0u, 5u})
    {
        const auto settings = make(Setup::multibranch, level);
        const auto expected = fresh<T>(48000., settings, 2);
        auto bank = std::make_unique<Bank<T>>();
        for (unsigned interrupted : {1u, 100u, 700u, 2500u})
        {
            start(*bank, 48000., settings);
            render(*bank, interrupted, 2);
            start(*bank, 48000., settings);
            expect(same(expected, render(*bank, window(48000.), 2)),
                   label<T>("C3", Setup::multibranch, level, 2) + " after " + std::to_string(interrupted));
        }
        start(*bank, 48000., settings);
        render(*bank, window(48000.), 2);
        auto disabled = settings;
        for (auto& region : disabled.regions) region.enabled = false;
        bank->select(disabled);
        render(*bank, 100, 2); // inside the 5 ms retirement
        start(*bank, 48000., settings);
        expect(same(expected, render(*bank, window(48000.), 2)), label<T>("C3 retiring", Setup::multibranch, level, 2));
    }
}

// C4: tape lane state, including the Tape 9 generator, is fully reinitialized.
void tapeLaneState()
{
    for (int version : {8, 9})
        for (unsigned factor : {1u, 4u, 32u})
            for (auto architecture : {tape::Architecture::rateAware, tape::Architecture::optimized})
            {
                const auto prepare = [&](tape::Lane& lane, unsigned channel)
                {
                    lane.prepare(version, 48000., factor, architecture, 0., 0., tape::seeds[channel]);
                };
                const auto run = [](tape::Lane& lane)
                {
                    std::vector<double> output(4000);
                    for (unsigned n = 0; n < output.size(); ++n)
                    {
                        output[n] = lane.tick(1.7 * wfaw::tape_performance::signal(n, 0) + .3, {4., 2.}, true);
                        expect(std::isfinite(output[n]), "C4 nonfinite tape lane");
                    }
                    return output;
                };
                const auto id = "C4 tape " + std::to_string(version) + " factor " + std::to_string(factor)
                    + " architecture " + std::to_string(unsigned(architecture));
                for (unsigned channel : {0u, 1u})
                {
                    auto lane = std::make_unique<tape::Lane>(), other = std::make_unique<tape::Lane>();
                    prepare(*lane, channel);
                    prepare(*other, channel);
                    const auto first = run(*lane);
                    expect(first == run(*other), id + " two fresh lanes");
                    expect(first != run(*lane), id + " fixture is insensitive to retained state");
                    prepare(*lane, channel);
                    expect(first == run(*lane), id + " prepare did not restore the initial state");
                }
            }
}

// C5: settings edited between preparations leave no history behind.
template<class T>
void editedSettings()
{
    const auto check = [](const std::string& id, const Settings& before, const Settings& after)
    {
        auto bank = std::make_unique<Bank<T>>();
        start(*bank, 48000., before);
        render(*bank, window(48000.), 2);
        bank->select(after);
        render(*bank, 300, 2);
        bank->select(before);
        render(*bank, 300, 2);
        start(*bank, 48000., after);
        expect(same(fresh<T>(48000., after, 2), render(*bank, window(48000.), 2)),
               id + " bits " + std::to_string(sizeof(T) * 8));
    };
    const auto base = make(Setup::multibranch, 2);
    for (unsigned level : {0u, 5u})
    {
        auto other = base;
        other.level = level;
        check("C5 factor 4 to " + std::to_string(1u << level), base, other);
        check("C5 factor " + std::to_string(1u << level) + " to 4", other, base);
    }
    auto edited = base;
    edited.regions[0].model = Model::symmetric;
    check("C5 tape to non-tape", base, edited);
    check("C5 non-tape to tape", edited, base);
    edited = base;
    edited.regions[0].model = Model::tape8;
    edited.regions[1].placement = Placement::left;
    edited.regions[3].tapeOptions.architecture = tape::Architecture::optimized;
    edited.regions[5].tapeOptions.mapping = tape::Mapping::tapeFirst;
    edited.regions[5].driveDb = 9.f;
    edited.regions[8].frequency = 640.f;
    check("C5 several edits", base, edited);
    check("C5 several edits reversed", edited, base);

    // The branch's initial drive is a literal for 12 dB; an edited branch
    // computes it. A mismatch here would be history dependence, not noise.
    Settings plain;
    plain.regions[0] = {100, 2, 12, 1, Model::symmetric, Placement::stereo, true};
    auto louder = plain;
    louder.regions[0].driveDb = 18.f;
    check("C5 non-tape drive returned to its default", louder, plain);
}

// Neutral and Mix zero return the input, delayed, bit for bit; held gain stays.
template<class T>
void transparencyAndHeldGain()
{
    const auto expectDelayed = [](const Render<T>& output, double scale, const std::string& id)
    {
        for (unsigned n = 0; n < output.size(); ++n)
        {
            const auto source = n >= latency ? excite<T>(n - latency) : std::array<T, 2>{};
            for (unsigned c = 0; c < 2; ++c)
            {
                const auto wanted = double(source[c]) * scale;
                const auto exact = scale == 1.;
                if (!std::isfinite(output[n][c]) || (exact ? output[n][c] != source[c]
                          : std::abs(double(output[n][c]) - wanted) > 4. * std::numeric_limits<T>::epsilon() * std::abs(wanted)))
                {
                    expect(false, id + " sample " + std::to_string(n) + " channel " + std::to_string(c));
                    return;
                }
            }
        }
    };
    for (unsigned level = 0; level < 6; ++level)
    {
        auto neutral = make(Setup::multibranch, level);
        neutral.neutral = true;
        auto dry = make(Setup::multibranch, level);
        for (auto& region : dry.regions) region.mix = 0.f;
        auto held = dry;
        held.compensation = true;
        auto bank = std::make_unique<Bank<T>>();
        for (double rate : {48000., 96000., 48000.})
        {
            const auto id = " factor " + std::to_string(1u << level) + " rate " + std::to_string(rate);
            start(*bank, rate, neutral);
            expectDelayed(render(*bank, window(rate), 2), 1., "Neutral" + id);
            start(*bank, rate, dry);
            expectDelayed(render(*bank, window(rate), 2), 1., "Mix zero" + id);
            start(*bank, rate, held, 6.);
            expect(bank->held() == 6., "Held gain after preparation" + id);
            expectDelayed(render(*bank, window(rate), 2), std::pow(10., 6. / 20.), "Held gain" + id);
        }
    }
}

// The recorder: ordering, attempted against successful, history and wrapping.
void recorderSequence()
{
    life::Recorder recorder;
    auto s = recorder.read();
    expect(s.events == 0 && s.historyCount == 0 && !s.prepared && !s.released && s.prepareAttempts == 0, "R1 initial");
    expect(life::summary(s) == "Never prepared | prep 0/0 | state none", "R1 initial summary");

    life::Preparation preparation;
    preparation.sampleRate = 48000.;
    recorder.hostReset();
    const auto attempt = recorder.prepareStarted(preparation);
    s = recorder.read();
    expect(s.prepareAttempts == 1 && s.prepareCompletions == 0 && !s.prepared, "R1 attempt");
    expect(life::summary(s) == "Preparing | prep 0/1 | state none", "R1 attempt summary");
    recorder.prepareFinished(attempt, preparation, true);
    life::Restoration restoration;
    restoration.result = life::Restore::current;
    recorder.restored(restoration);
    s = recorder.read();
    expect(s.prepared && s.prepareSuccesses == 1 && s.lastRestore.prepared && s.restoresAccepted == 1, "R1 accepted");
    expect(life::summary(s) == "Ready 48000 Hz | prep 1/1 | state current", "R1 accepted summary");
    recorder.releaseFinished();
    s = recorder.read();
    expect(!s.prepared && s.released && s.releases == 1, "R1 release");

    auto rejected = preparation;
    rejected.sampleRate = 768000.;
    const auto badAttempt = recorder.prepareStarted(rejected);
    recorder.prepareFinished(badAttempt, rejected, false);
    s = recorder.read();
    expect(!s.prepared && !s.released && s.prepareAttempts == 2 && s.prepareCompletions == 2 && s.prepareSuccesses == 1
           && s.lastAttempt.sampleRate == 768000. && s.lastSuccess.sampleRate == 48000., "R1 rejected");
    expect(life::summary(s) == "Rejected 768000 Hz | prep 1/2 | state current", "R1 rejected summary");
    constexpr std::array order{life::Event::prepareBegin, life::Event::prepareAccepted, life::Event::restore,
                               life::Event::release, life::Event::prepareBegin, life::Event::prepareRejected};
    expect(s.historyCount == order.size(), "R1 history size");
    for (unsigned i = 0; i < order.size() && i < s.historyCount; ++i)
        expect(s.history[i].event == order[i] && s.history[i].sequence == i + 1 && s.history[i].resets == 1,
               "R1 history entry " + std::to_string(i));

    life::Recorder overlap;
    const auto pending = overlap.prepareStarted(preparation);
    overlap.releaseFinished();
    overlap.prepareFinished(pending, preparation, true);
    expect(overlap.read().released && !overlap.read().prepared, "R2 late completion after release");
    const auto older = overlap.prepareStarted(preparation);
    const auto newer = overlap.prepareStarted(rejected);
    overlap.prepareFinished(newer, rejected, false);
    overlap.prepareFinished(older, preparation, true);
    expect(!overlap.read().prepared && overlap.read().lastAttempt.sampleRate == rejected.sampleRate,
           "R2 older completion cannot replace newer preparation");

    for (unsigned i = 0; i < 40; ++i) recorder.releaseFinished();
    s = recorder.read();
    expect(s.events == 46 && s.historyCount == life::historySize, "R2 wrapped size");
    for (unsigned i = 0; i < s.historyCount; ++i)
        expect(s.history[i].sequence == s.events - life::historySize + 1 + i, "R2 wrapped order");
}

// Concurrent writers and a reader never observe a mixed or inconsistent record.
void recorderConcurrency()
{
    auto recorder = std::make_unique<life::Recorder>();
    constexpr unsigned count = 20000;
    const auto restore = [&](unsigned offset)
    {
        for (unsigned i = 0; i < count; ++i)
        {
            life::Restoration value;
            value.result = i % 2 ? life::Restore::current : life::Restore::rejectedEq;
            value.bytes = offset + i;
            value.requested = value.active = offset + i;
            recorder->restored(value);
        }
    };
    std::thread first(restore, 0u), second(restore, 1000000u);
    std::thread preparations([&]
    {
        for (unsigned i = 0; i < count; ++i)
        {
            life::Preparation value;
            value.sampleRate = double(i);
            value.requested = value.active = i;
            const auto token = recorder->prepareStarted(value);
            recorder->prepareFinished(token, value, i % 3 != 0);
        }
    });
    std::thread realtime([&]
    {
        for (unsigned i = 0; i < count; ++i)
        {
            recorder->hostReset();
            recorder->precisionSwitched();
            recorder->unpreparedBlock();
            recorder->offlinePendingBlock();
        }
    });
    for (unsigned i = 0; i < 4000; ++i)
    {
        const auto s = recorder->read();
        if (!s.available) continue;
        bool consistent = s.prepareCompletions >= s.prepareSuccesses
            && s.lifecycleCertain == (s.droppedEvents == 0)
            && s.events == s.prepareAttempts + s.prepareCompletions + s.releases + s.restoresAccepted + s.restoresRejected
            && s.lastRestore.bytes == s.lastRestore.requested && s.lastRestore.requested == s.lastRestore.active
            && s.lastAttempt.requested == s.lastAttempt.active
            && s.lastAttempt.sampleRate == double(s.lastAttempt.requested)
            && s.historyCount == std::min<std::uint64_t>(s.events, life::historySize);
        for (unsigned n = 1; n < s.historyCount; ++n)
            consistent = consistent && s.history[n].sequence == s.history[n - 1].sequence + 1;
        if (!consistent)
        {
            expect(false, "R3 inconsistent snapshot");
            break;
        }
    }
    first.join();
    second.join();
    preparations.join();
    realtime.join();
    const auto s = recorder->read();
    expect(s.available && s.events + s.droppedEvents == 4 * count
           && s.resets == count && s.precisionSwitches == count && s.unpreparedBlocks == count
           && s.offlinePendingBlocks == count, "R3 totals");
}

// F7 and C6: reported, never asserted.
void characterize()
{
    for (unsigned level : {0u, 5u})
    {
        auto settings = make(Setup::multibranch, level);
        settings.neutral = true;
        auto bank = std::make_unique<Bank<double>>();
        start(*bank, 48000., settings);
        render(*bank, 2000, 2);
        bank->reset();
        unsigned zeros{};
        while (zeros < 1000 && bank->tick(excite<double>(2000 + zeros), 2, false)[0] == 0.) ++zeros;
        std::cout << "OBSERVE F7 factor " << (1u << level) << ": after Bank::reset() the bank returned " << zeros
                  << " zero samples for a nonzero input\n";
    }
    for (unsigned level : {0u, 5u})
        for (double held : {0., 6.})
        {
            auto settings = make(Setup::multibranch, level);
            settings.compensation = held != 0.;
            auto bank = std::make_unique<Bank<double>>();
            start(*bank, 48000., settings, held);
            render(*bank, window(48000.), 2);
            bank->reset();
            std::cout << "OBSERVE C6 factor " << (1u << level) << " held " << held << " dB: settled reset() "
                      << (same(fresh<double>(48000., settings, 2, held), render(*bank, window(48000.), 2))
                              ? "equals" : "differs from") << " a fresh preparation\n";
        }
    auto settings = make(Setup::multibranch, 2);
    settings.compensation = true;
    auto bank = std::make_unique<Bank<double>>();
    start(*bank, 48000., settings);
    render(*bank, 2000, 2);
    bank->restoreGain(6.);
    bank->reset();
    std::cout << "OBSERVE C6 reset() during a held-gain ramp "
              << (same(fresh<double>(48000., settings, 2, 6.), render(*bank, window(48000.), 2)) ? "equals" : "differs from")
              << " a fresh preparation\n";
}
}

int main(int argc, char** argv)
{
    if (argc == 2 && std::string_view(argv[1]) == "--characterize")
    {
        characterize();
        return 0;
    }
    repeatedPrepare<float>();
    repeatedPrepare<double>();
    rateCycle<float>();
    rateCycle<double>();
    midTransition<float>();
    midTransition<double>();
    tapeLaneState();
    editedSettings<float>();
    editedSettings<double>();
    transparencyAndHeldGain<float>();
    transparencyAndHeldGain<double>();
    recorderSequence();
    recorderConcurrency();
    if (failures)
    {
        std::cerr << failures << " lifecycle assertions failed\n";
        return 1;
    }
    std::cout << "Bank re-preparation, tape state, transparency, held gain and recorder assertions passed\n";
}
