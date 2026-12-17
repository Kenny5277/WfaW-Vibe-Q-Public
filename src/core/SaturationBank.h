#pragma once

#include "AirwindowsTape.h"
#include "KWeighting.h"
#include "OutputGain.h"
#include "Oversampling.h"
#include "SaturationModels.h"
#include "StereoRouting.h"

namespace wfaw::saturation {

inline constexpr unsigned regionCount = 9;
inline constexpr unsigned latency = oversampling::sessionLatency;

struct ControlPoint
{
    unsigned age{};
    double fraction{};
};

inline constexpr auto controlPoints = []
{
    std::array<std::array<ControlPoint, 32>, oversampling::levels> result{};
    for (unsigned level = 0; level < result.size(); ++level)
    {
        const auto time = oversampling::timing[level];
        for (unsigned point = 0; point < time.factor; ++point)
        {
            const auto offset = time.upDelay - point;
            result[level][point] = {offset / time.factor, double(offset % time.factor) / time.factor};
        }
    }
    return result;
}();

struct Region
{
    float frequency{100}, q{2}, driveDb{12}, mix{1};
    Model model{Model::symmetric};
    routing::Placement placement{routing::Placement::stereo};
    bool enabled{};
    tape::Options tapeOptions;
    bool operator==(const Region&) const = default;

    bool valid() const noexcept
    {
        return frequency >= 20 && frequency <= 20000 && q >= .25f && q <= 16
            && driveDb >= -36 && driveDb <= 30 && mix >= 0 && mix <= 1
            && static_cast<unsigned>(model) < modelCount && routing::valid(placement) && tapeOptions.valid();
    }
};

struct Settings
{
    std::array<Region, regionCount> regions{};
    unsigned level{};
    bool neutral{}, compensation{};
    unsigned masterMix{1000}; // permille, full wet for historical settings
    double wet() const noexcept { return double(masterMix) / 1000.; }
    bool canMatch() const noexcept { return masterMix>=10; }
    double appliedDb(double held) const noexcept { return compensation && !neutral ? wet()*held : 0.; }
    bool operator==(const Settings&) const = default;

    bool valid() const noexcept
    {
        return masterMix<=1000 && level < oversampling::levels
            && regions[0].placement == routing::Placement::stereo
            && std::all_of(regions.begin(), regions.end(), [](const Region& region) { return region.valid(); });
    }
};

template<class Value>
class Timeline
{
public:
    void push(Value value) noexcept
    {
        head = head == 0 ? latency : head - 1;
        history[head] = value;
    }

    const Value& at(unsigned offset) const noexcept
    {
        auto index = head + offset;
        if (index > latency) index -= latency + 1;
        return history[index];
    }

    void fill(Value value) noexcept { history.fill(value); }

private:
    std::array<Value, latency + 1> history{};
    unsigned head{};
};

template<class T, bool usePristineShortcut, bool useSettledGains, bool cacheTanh>
class Branch
{
    struct Control { T drive{1}; double power{}; tape::Stages stages; };
    struct Lane
    {
        oversampling::Path<T> path;
        oversampling::Delay<T, latency, 1> pad;
        Timeline<Control> control;
        Shaper<T> shape;
        Distortion distortion;
        unsigned stableDrive{};
        FirstOrder detector;
        double energy{};
        Extraction filter;
        DcBlock dc;
        tape::Lane tapeLane;
        T previousExcitation{};
        double previousGain{1.};
        unsigned stableGains{latency + 1};
        bool unexcited{true};

        void reset(unsigned level, T drive, tape::Stages gains, bool clipped) noexcept
        {
            path = oversampling::Path<T>(level, clipped);
            pad = {};
            control.fill({drive, 0., gains});
            shape = {};
            stableDrive = latency + 1;
            detector = {};
            energy = 0.;
            filter = {};
            dc = {};
            previousExcitation = {};
            previousGain = gains.input * gains.clip;
            stableGains = latency + 1;
            unexcited = true;
        }
    };

public:
    void park() noexcept { state = State::parked; presence = 0; waiting = false; }
    static constexpr unsigned warmFrames = 512;
    bool rateIndependent() const noexcept
    {
        return state == State::parked || (airwindows(model) && tapeOptions.architecture == tape::Architecture::native);
    }
    bool settled() const noexcept { return (state == State::playing || state == State::parked) && !waiting; }

    void set(Region next) noexcept
    {
        if (requested == next) return;
        if (requested.frequency != next.frequency || requested.q != next.q)
        {
            targetFrequency = std::log(next.frequency);
            targetQ = std::log(next.q);
        }
        if (requested.driveDb != next.driveDb) targetDrive = T(std::pow(10., next.driveDb / 20.));
        if (airwindows(next.model) && (requested.driveDb != next.driveDb
            || requested.tapeOptions != next.tapeOptions || requested.model != next.model))
            targetStages = tape::gains(next.driveDb, next.tapeOptions.mapping);
        if (next.model == Model::rect) targetAmount = Distortion::amount(next.driveDb);
        requested = next;
    }

    routing::Pair tick(routing::Pair input, unsigned channels, bool global, bool& resetBudget,
                       double fs, unsigned quality, const Rate& native, const Rate& high,
                       const Curves<T>& curves, double smooth, double dcPole, bool hidden = false) noexcept
    {
        const auto desired = requested.enabled && requested.model != Model::neutral
            && (channels == 2 || routing::monoActive(requested.placement));
        const auto changing = !desired || requested.model != model || requested.placement != placement
            || (airwindows(model) && requested.tapeOptions != tapeOptions);
        const auto fadeDown = 1. / (.005 * fs);
        const auto fadeUp = 1. / (.020 * fs);
        if (state == State::parked)
        {
            waiting = desired;
            if (!desired || !resetBudget) return {};
            resetBudget = false;
            waiting = false;
            start(quality, fs, global);
        }
        else if (changing)
        {
            if (presence == 0)
            {
                park();
                waiting = desired;
                return {};
            }
            state = State::retiring;
        }

        if (state == State::retiring)
        {
            presence = std::max(0., presence - fadeDown);
            if (presence == 0)
            {
                park();
                waiting = desired;
                return {};
            }
        }
        else if (state == State::warming)
        {
            if (--warm == 0)
            {
                // A fully hidden replacement has its own output crossfade.
                state = hidden ? State::playing : State::rising;
                if (hidden) presence = 1.;
            }
        }
        else if (state == State::rising)
        {
            presence = std::min(1., presence + fadeUp);
            if (presence == 1) state = State::playing;
        }

        drive += T(smooth) * (targetDrive - drive);
        if (model == Model::rect) amount = converge(amount, targetAmount, smooth);
        if (airwindows(model) && !changing)
        {
            stages.input = converge(stages.input, targetStages.input, smooth);
            stages.clip = converge(stages.clip, targetStages.clip, smooth);
        }
        mix += std::clamp(requested.mix - mix, -fadeDown, fadeDown);
        blend.push(mix);
        if (!global && (frequency != targetFrequency || q != targetQ))
        {
            frequency = converge(frequency, targetFrequency, smooth);
            q = converge(q, targetQ, smooth);
            // Both channels use the same coefficient law and maintain their own state.
            if (coefficientCountdown == 0 || (frequency == targetFrequency && q == targetQ))
            {
                for (auto& lane : lanes) lane.filter.set(std::exp(frequency), std::exp(q), fs);
                if (aggressive(model))
                    hpTarget = Distortion::cutoff(.5 * std::min(std::exp(frequency), .45*fs), coreRate);
                coefficientCountdown = 4;
            }
            --coefficientCountdown;
        }

        // Non-dynamic models have no detector. Reuse its timeline field for
        // the smoothed TPT coefficient, aligned to the interpolator delay.
        if (aggressive(model)) hpG = converge(hpG, hpTarget, smooth);
        const auto& points = controlPoints[processingLevel];
        const auto isTape = airwindows(model);
        const auto cacheGains = useSettledGains && isTape && tapeOptions.architecture == tape::Architecture::optimized;
        const auto process = [&](double value, unsigned channel)
        {
            auto& lane = lanes[channel];
            const auto excitation = global ? value : lane.filter.tick(value);
            if (model == Model::dynamicTape)
                lane.energy = envelope(lane.energy, drive * lane.detector.tick(excitation, native.emphasis), native);
            if (cacheGains)
            {
                const auto previous = lane.control.at(0).stages;
                if (previous.input != stages.input || previous.clip != stages.clip)
                    lane.stableGains = 0;
            }
            // The settled Tanh shortcut is instantiated only by the paired
            // qualification fixture until Windows parity and timing are reviewed.
            bool settledTanh = false;
            if constexpr (cacheTanh)
                if (model == Model::symmetric)
                {
                    if (lane.control.at(0).drive != drive) lane.stableDrive = 0;
                    settledTanh = lane.stableDrive == latency + 1;
                    if (!settledTanh) ++lane.stableDrive;
                }
            if (!settledTanh && (!cacheGains || lane.stableGains < latency + 1))
            {
                lane.control.push({model == Model::rect ? T(amount) : drive,
                                   aggressive(model) ? hpG : lane.energy, stages});
                if (cacheGains) ++lane.stableGains;
            }
            const auto tapeControl = [&](unsigned point) noexcept
            {
                if (cacheGains && lane.stableGains == latency + 1) return stages;
                const auto [age, fraction] = points[point];
                auto g = lane.control.at(age).stages;
                if (fraction != 0.)
                {
                    const auto b = lane.control.at(age + 1).stages;
                    if (g.input != b.input) g.input = std::lerp(g.input, b.input, fraction);
                    if (g.clip != b.clip) g.clip = std::lerp(g.clip, b.clip, fraction);
                }
                return g;
            };
            // Until the first nonzero excitation, the FIR, alignment delay and
            // DC histories contain only zeros. Keep their clocks implicit and
            // advance the clip RNG and delayed gain before returning silence.
            if (usePristineShortcut && isTape && lane.unexcited)
            {
                lane.unexcited = T(excitation) == T{};
                if (lane.unexcited)
                {
                    const auto factor = oversampling::timing[processingLevel].factor;
                    lane.tapeLane.skipPristineZeros(factor);
                    if (clipped)
                    {
                        const auto g = tapeControl(factor - 1);
                        lane.previousGain = g.input * g.clip;
                    }
                    return 0.;
                }
            }
            const auto residual = isTape ? lane.path.tick(T(excitation), [&](T sample, unsigned point) noexcept
            {
                const auto g = tapeControl(point);
                const auto output = lane.tapeLane.tick(sample, g, clipped);
                if (!clipped) return T(output / g.input - sample);
                const auto delta = T(output / lane.previousGain - lane.previousExcitation);
                lane.previousExcitation = sample;
                lane.previousGain = g.input * g.clip;
                return delta;
            }) : lane.path.tick(T(excitation), [&](T sample, unsigned point) noexcept
            {
                const auto [age, fraction] = points[point];
                if constexpr (cacheTanh)
                    if (settledTanh) return lane.shape.residual(model, sample, drive, 0., high, curves);
                const auto& a = lane.control.at(age);
                auto d = a.drive;
                auto e = a.power;
                if (fraction != 0.)
                {
                    const auto& b = lane.control.at(age + 1);
                    d = std::lerp(d, b.drive, T(fraction));
                    e = std::lerp(e, b.power, fraction);
                }
                if (model == Model::rect) return T(lane.distortion.rect(sample, d, e));
                if (model == Model::fuzz) return T(lane.distortion.fuzz(sample, d, e));
                return lane.shape.residual(model, sample, d, e, high, curves);
            });
            const auto aligned = lane.pad.tick({residual}, padding)[0];
            const auto post = asymmetric(model) ? lane.dc.tick(aligned, dcPole) : double(aligned);
            return post * blend.at(latency) * presence;
        };

        if (channels == 1) return {process(input.l, 0), 0.};
        switch (placement)
        {
            case routing::Placement::stereo: return {process(input.l, 0), process(input.r, 1)};
            case routing::Placement::left: return {process(input.l, 0), 0.};
            case routing::Placement::right: return {0., process(input.r, 1)};
            case routing::Placement::mid:
            {
                const auto residual = process((input.l + input.r) * .5, 0);
                return {residual, residual};
            }
            case routing::Placement::side:
            {
                const auto residual = process((input.l - input.r) * .5, 0);
                return {residual, -residual};
            }
        }
        return {};
    }

private:
    enum class State { parked, warming, rising, playing, retiring };

    static double converge(double value, double target, double smooth) noexcept
    {
        return std::abs(target - value) < 1e-8 ? target : std::lerp(value, target, smooth);
    }

    void start(unsigned quality, double fs, bool global) noexcept
    {
        model = requested.model;
        placement = requested.placement;
        tapeOptions = requested.tapeOptions;
        stages = targetStages;
        const auto isTape = airwindows(model);
        const auto nativeReference = isTape && tapeOptions.architecture == tape::Architecture::native;
        processingLevel = nativeReference ? 0u : quality;
        clipped = isTape && tape::clips(tapeOptions.mapping);
        padding = latency - oversampling::timing[processingLevel].latency
            - oversampling::Path<T>::baseDelayReduction(processingLevel, clipped);
        drive = targetDrive;
        amount = targetAmount;
        coreRate = fs * oversampling::timing[processingLevel].factor;
        if (aggressive(model))
            hpG = hpTarget = Distortion::cutoff(global ? (model == Model::rect ? 60. : 35.)
                : .5 * std::min(double(requested.frequency), .45*fs), coreRate);
        mix = requested.mix;
        blend.fill(mix);
        frequency = targetFrequency;
        q = targetQ;
        coefficientCountdown = 0;
        for (unsigned index = 0; index < lanes.size(); ++index)
        {
            auto& lane = lanes[index];
            lane.reset(processingLevel, drive, stages, clipped);
            lane.filter.set(requested.frequency, requested.q, fs);
            if (aggressive(model))
            {
                lane.distortion.reset(coreRate);
                lane.control.fill({model == Model::rect ? T(amount) : drive, hpG, stages});
            }
            if (isTape)
                lane.tapeLane.prepare(model == Model::tape8 ? 8 : 9, fs, oversampling::timing[processingLevel].factor,
                    tapeOptions.architecture, nativeReference ? .5 : 0., 0., tape::seeds[index]);
        }
        warm = warmFrames;
        state = State::warming;
    }

    Region requested;
    std::array<Lane, 2> lanes;
    Timeline<double> blend;
    T drive{1}, targetDrive{T(3.9810717055349722)};
    double frequency{std::log(100.)}, q{std::log(2.)};
    double targetFrequency{std::log(100.)}, targetQ{std::log(2.)};
    double mix{1}, presence{};
    double amount{}, targetAmount{}, hpG{}, hpTarget{}, coreRate{};
    Model model{};
    tape::Options tapeOptions;
    tape::Stages stages, targetStages;
    routing::Placement placement{};
    State state{State::parked};
    unsigned warm{}, coefficientCountdown{}, processingLevel{}, padding{};
    bool waiting{}, clipped{};
};

inline constexpr double matchLimitDb = 30.;
enum class MatchStatus : unsigned
{
    idle, waiting, capturing, matched, insufficient, canceled, limited,
    neutral, qualityPending, transport, saturationChanged, eqChanged, bypass,
    audition, missingDetector, offline, invalidData
};

class Match
{
public:
    void prepare(double rate) noexcept
    {
        weight.prepare(rate);
        hop = static_cast<unsigned>(std::lround(rate / 20.));
        cancel();
        meters = {};
    }

    void start() noexcept
    {
        remaining = hop * 40;
        eligible = position = 0;
        pair = total = {};
        status = MatchStatus::capturing;
    }

    void arm() noexcept
    {
        cancel();
        meters = {};
        status = MatchStatus::waiting;
    }

    void cancel(MatchStatus reason = MatchStatus::canceled) noexcept
    {
        if (status == MatchStatus::capturing || status == MatchStatus::waiting) status = reason;
        remaining = 0;
    }

    void restore(double newValue) noexcept
    {
        cancel();
        held = newValue;
        status = MatchStatus::idle;
    }

    // Both meter inputs are on the compensated output timeline.
    bool tick(routing::Pair input, routing::Pair output, unsigned channels, double wet=1.) noexcept
    {
        if (status != MatchStatus::waiting && status != MatchStatus::capturing) return false;
        const auto power = [&](routing::Pair x, unsigned lane)
        {
            const auto left = meters[lane][0].tick(x.l, weight);
            if (channels == 1) return left * left;
            const auto right = meters[lane][1].tick(x.r, weight);
            return .5 * (left * left + right * right);
        };
        const std::array energy{power(input, 0), power(output, 1)};
        if (remaining == 0) return false;
        if (!std::isfinite(energy[0]) || !std::isfinite(energy[1]))
        {
            cancel(MatchStatus::invalidData);
            meters = {};
            return false;
        }
        for (unsigned i = 0; i < 2; ++i) pair[i] += energy[i];
        if (++position == hop)
        {
            if (pair[0] >= 1e-6 * hop)
            {
                for (unsigned i = 0; i < 2; ++i) total[i] += pair[i];
                eligible += hop;
            }
            pair = {};
            position = 0;
        }
        if (--remaining != 0) return false;
        if (eligible < hop * 10 || total[1] < eligible * 1e-12)
        {
            status = MatchStatus::insufficient;
            return false;
        }
        if (!std::isfinite(total[0]) || !std::isfinite(total[1]))
        {
            status = MatchStatus::invalidData;
            return false;
        }
        // Store a full-wet equivalent. Undo the proportional dB law only
        // after metering the actual uncompensated blended output.
        if (!(wet>=.01 && wet<=1.)) { status=MatchStatus::insufficient; return false; }
        const auto requested = 10. * (std::log10(total[0]) - std::log10(total[1])) / wet;
        held = std::clamp(requested, -matchLimitDb, matchLimitDb);
        status = std::abs(requested) >= matchLimitDb ? MatchStatus::limited : MatchStatus::matched;
        return true;
    }

    MatchStatus status{};
    double held{};

private:
    perceptual::Weight weight;
    std::array<std::array<perceptual::Meter, 2>, 2> meters;
    std::array<double, 2> pair{}, total{};
    unsigned hop{2400}, remaining{}, eligible{}, position{};
};

template<class T, bool usePristineShortcut = true, bool useSettledGains = true, bool cacheTanh = false,
         bool liveQuality = false>
class Bank
{
public:
    using Frame = std::array<T, 2>;
    Bank() noexcept : curves(transferCurves())
    {
        for (unsigned i = 0; i < regionCount; ++i) slot[i] = i;
    }

    void prepare(double rate, const Settings& initial) noexcept
    {
        fs = rate;
        active = initial.level;
        for (unsigned i = 0; i < rates.size(); ++i)
            rates[i] = Rate(rate * oversampling::timing[i].factor);
        fadeFrames = std::max(1u, unsigned(std::lround(.005 * rate)));
        smooth = -std::expm1(-1. / (rate * .005));
        dcPole = std::exp(-2. * std::numbers::pi * 5. / rate);
        match.prepare(rate);
        gain.prepare(rate, initial.wet()*match.held);
        rampLength=std::max(1u,unsigned(std::lround(.020*rate)));
        select(initial);
        reset();
    }

    void reset() noexcept
    {
        parkBranches();
        dry = {};
        blend=settings.wet();
        rampLeft=0;
        neutralBlend = settings.neutral ? 0. : 1.;
        compensation = settings.compensation && !settings.neutral ? 1. : 0.;
        neutral = {};
        cancel();
    }

    void select(const Settings& next) noexcept
    {
        if (next == settings) return;
        cancel(next.neutral ? MatchStatus::neutral : next.level != active
              ? MatchStatus::qualityPending : MatchStatus::saturationChanged);
        if (next.masterMix!=settings.masterMix)
        {
            rampLeft=rampLength;
            step=(next.wet()-blend)/rampLength;
            gain.setTarget(next.wet()*match.held);
        }
        settings = next;
        for (unsigned i = 0; i < regionCount; ++i) branches[slot[i]].set(settings.regions[i]);
        if constexpr (liveQuality)
            if (elapsed) branches[spare].set(settings.regions[cursor]);
    }

    void restoreGain(double value) noexcept
    {
        cancel();
        match.restore(value);
        gain.setTarget(settings.wet()*value);
    }

    void requestMatch() noexcept
    {
        match.arm();
        matchWait = unsigned(std::lround(fs * .075)) + latency;
        if (settings.neutral) cancel(MatchStatus::neutral);
        else if (qualityPending()) cancel(MatchStatus::qualityPending);
        else if (!settings.canMatch()) cancel(MatchStatus::insufficient);
    }

    void cancel(MatchStatus reason = MatchStatus::canceled) noexcept
    {
        matchWait = 0;
        match.cancel(reason);
    }

    // Raw host bypass owns a separate continuous dry delay. No wet history
    // survives that boundary, so an inaudible sweep is unnecessary.
    void parkBranches() noexcept
    {
        for (auto& branch : branches) branch.park();
        if constexpr (liveQuality)
        {
            cursor = regionCount;
            elapsed = 0;
            active = settings.level;
            clearPending();
        }
    }

    bool switching() const noexcept { return liveQuality && cursor < regionCount; }
    bool qualityPending() const noexcept { return switching() || settings.level != active; }
    unsigned activeLevel() const noexcept { return active; }
    double held() const noexcept { return match.held; }
    MatchStatus matchStatus() const noexcept { return match.status; }

    Frame tick(Frame input, unsigned channels, bool measurementAllowed) noexcept
    {
        for (auto& sample : input)
            if (!std::isfinite(sample)) { sample = T(0); measurementAllowed = false; }
        const auto aligned = dry.tick(input, latency);
        // Bound diagnostic excitation and detector energy while retaining dry headroom.
        const auto excitation = [](T x) { return double(std::clamp(x, T(-16), T(16))); };
        const routing::Pair source{excitation(input[0]), channels == 2 ? excitation(input[1]) : 0.};
        routing::Pair residual{};
        bool resetBudget = true, settled = true;
        if constexpr (liveQuality)
        {
            // Finish a sweep before consuming the latest request. No queue,
            // no restart starvation and no moving large filter histories.
            if (!switching() && settings.level != active)
            {
                destination = settings.level;
                cursor = 0;
            }
            if (switching() && !elapsed) skipUnaffected();
            clearPending();
        }
        // Snapshot the index so completing one fade cannot start another
        // replacement later in this same frame.
        [[maybe_unused]] const auto transitioning = cursor;
        for (unsigned i = 0; i < regionCount; ++i)
        {
            auto& branch = branches[slot[i]];
            const auto level = liveQuality && switching() && i < cursor ? destination : active;
            auto sample = branch.tick(source, channels, i == 0, resetBudget, fs, level, rates[0], rates[level], curves, smooth, dcPole);
            if constexpr (liveQuality)
                if (i == transitioning && (elapsed || resetBudget))
                {
                    auto& replacement = branches[spare];
                    if (!elapsed) replacement.set(settings.regions[i]);
                    const auto next = replacement.tick(source, channels, i == 0, resetBudget, fs,
                        destination, rates[0], rates[destination], curves, smooth, dcPole, elapsed < Voice::warmFrames);
                    if (++elapsed > Voice::warmFrames)
                    {
                        const double t = double(elapsed - Voice::warmFrames) / fadeFrames;
                        const double weight = t * t * (3. - 2. * t);
                        sample.l = std::lerp(sample.l, next.l, weight);
                        sample.r = std::lerp(sample.r, next.r, weight);
                        if (elapsed == Voice::warmFrames + fadeFrames)
                        {
                            branch.park();
                            std::swap(slot[i], spare);
                            elapsed = 0;
                            ++cursor;
                        }
                    }
                }
            residual.l += sample.l;
            residual.r += sample.r;
            settled &= branch.settled();
        }
        if constexpr (liveQuality)
            if (transitioning != cursor)
            {
                skipUnaffected();
                clearPending();
            }

        neutralBlend = std::clamp(neutralBlend + (settings.neutral ? -1. : 1.) / (.005 * fs), 0., 1.);
        // The entire summed residual is already on the delayed dry timeline.
        if (rampLeft) blend=--rampLeft ? blend+step : settings.wet();
        const auto nonlinearWeight = neutral.tick({neutralBlend}, latency)[0]*blend;
        Frame combined = aligned;
        if (nonlinearWeight != 0)
        {
            if (residual.l != 0.) combined[0] = safe(double(aligned[0]) + nonlinearWeight * residual.l);
            if (channels == 2 && residual.r != 0.) combined[1] = safe(double(aligned[1]) + nonlinearWeight * residual.r);
        }
        if (!measurementAllowed) cancel(MatchStatus::invalidData);
        else if (settings.neutral) cancel(MatchStatus::neutral);
        else if (qualityPending()) cancel(MatchStatus::qualityPending);
        else if (matchWait && settled && --matchWait == 0)
            match.start();
        if (match.tick({aligned[0], aligned[1]}, {combined[0], combined[1]}, channels, settings.wet()))
            gain.setTarget(settings.wet()*match.held);

        const auto correction = gain.nextScale();
        const auto compensationTarget = settings.compensation && !settings.neutral ? 1. : 0.;
        compensation = std::lerp(compensation, compensationTarget, smooth);
        if (std::abs(compensation - compensationTarget) < 1e-8) compensation = compensationTarget;
        const auto scale = blend==0. ? 1. : std::lerp(1., correction, compensation);
        if (scale != 1.)
            for (unsigned channel = 0; channel < channels; ++channel) combined[channel] = safe(combined[channel] * scale);
        return combined;
    }

private:
    void skipUnaffected() noexcept
    {
        while (switching() && branches[slot[cursor]].rateIndependent()) ++cursor;
        if (!switching()) active = destination;
    }

    void clearPending() noexcept
    {
        if (!qualityPending() && match.status == MatchStatus::qualityPending)
            match.status = MatchStatus::idle;
    }

    static T safe(double sample) noexcept
    {
        return std::isfinite(sample) && std::abs(sample) <= std::numeric_limits<T>::max()
            ? oversampling::detail::finiteAudio(T(sample)) : T(0);
    }

    static const Curves<T>& transferCurves() noexcept
    {
        static const Curves<T> curves;
        return curves;
    }

    const Curves<T>& curves;
    using Voice = Branch<T, usePristineShortcut, useSettledGains, cacheTanh>;
    std::array<Voice, regionCount + unsigned(liveQuality)> branches;
    std::array<unsigned, regionCount> slot{};
    unsigned spare{regionCount}, cursor{regionCount}, elapsed{}, destination{}, fadeFrames{1};
    oversampling::Delay<T, latency> dry;
    oversampling::Delay<double, latency, 1> neutral;
    Match match;
    gain::OutputGain gain;
    Settings settings;
    std::array<Rate, oversampling::levels> rates{Rate(48000.), Rate(48000.), Rate(48000.),
                                                 Rate(48000.), Rate(48000.), Rate(48000.)};
    double blend{1.}, step{};
    unsigned rampLength{1}, rampLeft{};
    double fs{48000.}, smooth{.004}, dcPole{}, neutralBlend{1.}, compensation{};
    unsigned active{}, matchWait{};
};

// Keep the Tanh cache disabled and the preparation-only laboratory reproducible.
template<class T> using LiveBank = Bank<T, true, true, false, true>;

} // namespace wfaw::saturation
