#pragma once

#include "AutoGainRuntime.h"
#include "BuildInfo.h"
#include "SaturationBank.h"
#if WFAW_SATURATION_CANDIDATES
 #include "SpectrumTap.h"
#endif
#include <juce_audio_processors/juce_audio_processors.h>
#include <bit>
#include <mutex>

namespace wfaw::saturation_diagnostic {

using saturation::Settings;
using saturation::MatchStatus;
inline constexpr auto latency = saturation::latency;
#if WFAW_SLOT_A
inline constexpr char product[] = "WfaW Vibe Q A";
#elif WFAW_SLOT_B
inline constexpr char product[] = "WfaW Vibe Q B";
#elif WFAW_SATURATION_CANDIDATES
inline constexpr char product[] = "WfaW Vibe Q Saturation Candidates";
#elif WFAW_LIFECYCLE_TELEMETRY
inline constexpr char product[] = "WfaW Vibe Q Lifecycle Lab";
#else
inline constexpr char product[] = "WfaW Vibe Q Tape 7B.2B Diagnostic";
#endif

struct Preferences
{
    Settings settings;
    float held{};
#if WFAW_SATURATION_CANDIDATES
    bool eqBypass{};
#endif
};

inline constexpr std::array<std::uint8_t, 5> tag{'W', 'S', 'A', 'T', 2};
inline constexpr auto legacyTrailerSize = tag.size() + 3 + saturation::regionCount * 19 + 4;
inline constexpr auto trailerSize = legacyTrailerSize + saturation::regionCount * 2;

inline std::array<std::uint8_t, trailerSize> encode(const Preferences& preferences) noexcept
{
    std::array<std::uint8_t, trailerSize> bytes{};
    std::copy(tag.begin(), tag.end(), bytes.begin());
    auto i = tag.size();
    const auto put = [&](float value)
    {
        const auto bits = std::bit_cast<std::uint32_t>(value);
        for (unsigned j = 0; j < 4; ++j) bytes[i++] = std::uint8_t(bits >> (8 * j));
    };
    const auto& s = preferences.settings;
    bytes[i++] = std::uint8_t(s.level);
    bytes[i++] = s.neutral;
#if WFAW_SATURATION_CANDIDATES
    // Keep ordinary states byte-compatible with 7D. Only the new bypass
    // needs v3, distinguished by a required flag in the neutral byte.
    if (preferences.eqBypass) { bytes[tag.size()-1]=3; bytes[i-1]|=2; }
#endif
    bytes[i++] = s.compensation;
#if WFAW_SATURATION_CANDIDATES
    // v4 packs ten Mix bits into the spare high bits of the two flags.
    // The global/region payload, held gain and total size never move.
    const bool extended = std::any_of(s.regions.begin(), s.regions.end(),
        [](const auto& region) { return saturation::aggressive(region.model); });
    if (extended || s.masterMix!=1000)
    {
        bytes[tag.size()-1]=extended ? 5 : 4;
        bytes[i-2]|=std::uint8_t((s.masterMix & 63u)<<2);
        bytes[i-1]|=std::uint8_t((s.masterMix>>6)<<1);
    }
#endif
    for (const auto& region : s.regions)
    {
        bytes[i++] = region.enabled;
        bytes[i++] = std::uint8_t(region.model);
        bytes[i++] = std::uint8_t(region.placement);
        put(region.frequency);
        put(region.q);
        put(region.driveDb);
        put(region.mix);
        bytes[i++] = std::uint8_t(region.tapeOptions.architecture);
        bytes[i++] = std::uint8_t(region.tapeOptions.mapping);
    }
    put(preferences.held);
    return bytes;
}

inline std::optional<Preferences> decodePayload(std::span<const std::uint8_t> bytes, bool extended) noexcept
{
    const auto legacy = bytes.size() == legacyTrailerSize;
#if WFAW_SATURATION_CANDIDATES
    if (bytes.size()==trailerSize && (bytes[tag.size()-1]==4 || bytes[tag.size()-1]==5))
    {
        const auto flags=bytes[tag.size()+1], comp=bytes[tag.size()+2];
        const unsigned mix=(flags>>2) | ((comp>>1)<<6);
        extended = bytes[tag.size()-1]==5;
        if (mix>1000 || (!extended && mix==1000)) return {};
        std::array<std::uint8_t,trailerSize> copy{};
        std::copy(bytes.begin(),bytes.end(),copy.begin());
        copy[tag.size()-1]=(flags&2) ? 3 : 2;
        copy[tag.size()+1]&=3;
        copy[tag.size()+2]&=1;
        auto decoded=decodePayload(copy,extended);
        if (decoded) decoded->settings.masterMix=mix;
        return decoded;
    }
    if (bytes.size()==trailerSize && bytes[tag.size()-1]==3)
    {
        if ((bytes[tag.size()+1] & 2)==0) return {};
        std::array<std::uint8_t,trailerSize> copy{};
        std::copy(bytes.begin(),bytes.end(),copy.begin());
        copy[tag.size()-1]=2;
        copy[tag.size()+1]^=2;
        auto decoded=decodePayload(copy,extended);
        if (decoded) decoded->eqBypass=true;
        return decoded;
    }
#endif
    if ((!legacy && bytes.size() != trailerSize) ||
        !std::equal(tag.begin(), tag.end() - 1, bytes.begin()) || bytes[tag.size() - 1] != (legacy ? 1 : 2)) return {};
    auto i = tag.size();
    const auto get = [&]
    {
        std::uint32_t bits{};
        for (unsigned j = 0; j < 4; ++j) bits |= std::uint32_t(bytes[i++]) << (8 * j);
        return std::bit_cast<float>(bits);
    };
    Preferences result;
    auto& settings = result.settings;
    settings.level = bytes[i++];
    if (bytes[i] > 1 || bytes[i + 1] > 1) return {};
    settings.neutral = bytes[i++] != 0;
    settings.compensation = bytes[i++] != 0;
    for (auto& region : settings.regions)
    {
        if (bytes[i] > 1) return {};
        region.enabled = bytes[i++] != 0;
        region.model = saturation::Model(bytes[i++]);
        region.placement = routing::Placement(bytes[i++]);
        region.frequency = get();
        region.q = get();
        region.driveDb = get();
        region.mix = get();
        if (legacy)
        {
            if (static_cast<unsigned>(region.model) >= 7) return {};
        }
        else
        {
            region.tapeOptions.architecture = tape::Architecture(bytes[i++]);
            region.tapeOptions.mapping = tape::Mapping(bytes[i++]);
        }
    }
    result.held = get();
    const auto limit = legacy ? 12. : saturation::matchLimitDb;
    if (!settings.valid() || !(result.held >= -limit && result.held <= limit)) return {};
    const bool hasNewMode = std::any_of(settings.regions.begin(), settings.regions.end(),
        [](const auto& region) { return saturation::aggressive(region.model); });
    if (hasNewMode != extended) return {};
    return result;
}

inline std::optional<Preferences> decode(std::span<const std::uint8_t> bytes) noexcept
{
    return decodePayload(bytes, false);
}

struct Control
{
    Preferences preferences;
    std::uint64_t match{};
    std::uint32_t restore{};
    std::uint32_t ticket{};
};

class Port
{
    static std::uint64_t stamped(std::uint32_t revision, float db) noexcept
    {
        return (std::uint64_t(revision) << 32) | std::bit_cast<std::uint32_t>(db);
    }
public:
#if WFAW_SATURATION_CANDIDATES
    analysis::TapRing<> saturationTap;
    std::atomic<bool> workerClaim{};
    void bypassEq(bool value)
    {
        const std::lock_guard lock(writers);
        current.preferences.eqBypass=value;
        current.match=0;
        notify(MatchStatus::eqChanged);
        publication.write(current);
    }
#endif
    Port()
    {
#if WFAW_SLOT_A || WFAW_SLOT_B
        // Only a new instance. Restore and legacy decoding own their options.
        for (auto& region : current.preferences.settings.regions)
            region.tapeOptions.architecture = tape::Architecture::optimized;
#endif
        publication.write(current);
    }

    std::optional<Control> read() const noexcept { return publication.read(); }

    float heldFor(std::uint32_t revision, float fallback) const noexcept
    {
        const auto value = held.load(std::memory_order_relaxed);
        return (value >> 32) == revision ? std::bit_cast<float>(std::uint32_t(value)) : fallback;
    }

    Preferences saved() const
    {
        const std::lock_guard lock(writers);
        auto result = current.preferences;
        result.held = heldFor(current.restore, result.held);
        return result;
    }

    void restore(const Preferences& preferences)
    {
        const std::lock_guard lock(writers);
        current.preferences = preferences;
        ++current.restore;
        current.match = 0;
        held.store(stamped(current.restore, preferences.held));
        notify(MatchStatus::idle);
        publication.write(current);
    }

    template<class Edit>
    void edit(Edit&& editSettings)
    {
        const std::lock_guard lock(writers);
        auto next = current.preferences.settings;
        editSettings(next);
        if (!next.valid() || next == current.preferences.settings) return;
        current.preferences.settings = next;
        current.match = 0;
        notify(MatchStatus::idle);
        publication.write(current);
    }

    static_assert(std::atomic<bool>::is_always_lock_free);
    std::atomic<bool> switching{false};

    void match(unsigned active)
    {
        const std::lock_guard lock(writers);
        const auto& settings = current.preferences.settings;
        if (!settings.canMatch())
        {
            current.match=0;
            notify(MatchStatus::insufficient);
            publication.write(current);
            return;
        }
        if (settings.neutral || switching.load() || settings.level != active)
        {
            current.match = 0;
            notify(settings.neutral ? MatchStatus::neutral : MatchStatus::qualityPending);
            publication.write(current);
            return;
        }
        current.match = ++serial;
        notify(MatchStatus::waiting);
        publication.write(current);
    }

    void publish(std::uint32_t revision, std::uint32_t ticket, float db, MatchStatus next, bool over) noexcept
    {
        peakWarning.store(over, std::memory_order_relaxed);
        auto prior = message.load(std::memory_order_relaxed);
        if ((prior >> 32) != ticket) return;
        const auto prevStatus = MatchStatus(std::uint32_t(prior));
        if ((prevStatus == MatchStatus::neutral || prevStatus == MatchStatus::qualityPending)
            && currentRejection.load(std::memory_order_relaxed) == ticket) return;
        if (!message.compare_exchange_strong(prior, stampStatus(ticket, next), std::memory_order_relaxed)) return;
        auto before = held.load(std::memory_order_relaxed);
        if ((before >> 32) == revision)
            held.compare_exchange_strong(before, stamped(revision, db), std::memory_order_relaxed);
    }

    MatchStatus status() const noexcept { return MatchStatus(std::uint32_t(message.load(std::memory_order_relaxed))); }
    bool overload() const noexcept { return peakWarning.load(std::memory_order_relaxed); }

    void prepared(std::uint32_t ticket) noexcept
    {
        auto prior = stampStatus(ticket, MatchStatus::qualityPending);
        message.compare_exchange_strong(prior, stampStatus(ticket, MatchStatus::idle), std::memory_order_relaxed);
    }

private:
    static std::uint64_t stampStatus(std::uint32_t ticket, MatchStatus status) noexcept
    {
        return (std::uint64_t(ticket) << 32) | unsigned(status);
    }

    void notify(MatchStatus status) noexcept
    {
        ++current.ticket;
        currentRejection.store(status == MatchStatus::neutral || status == MatchStatus::qualityPending
            ? current.ticket : 0, std::memory_order_relaxed);
        message.store(stampStatus(current.ticket, status));
    }

    mutable std::mutex writers;
    Control current{};
    gain::GainPublication<Control> publication;
    std::atomic<std::uint64_t> held{};
    std::atomic<std::uint64_t> message{};
    std::atomic<std::uint32_t> currentRejection{};
    std::atomic<bool> peakWarning{};
    std::uint64_t serial{};
};

#if WFAW_SATURATION_CANDIDATES
// Pair the three physical signal boundaries for the existing SPSC analyzers.
// Fixed-size chunks also handle host blocks larger than the preparation hint.
struct SectionMeters
{
    using Stereo = std::array<std::array<float,128>,2>;
    Stereo raw{}, between{}, post{};
    analysis::TapRing<> *eq{}, *sat{};
    unsigned channels{}, used{};
    void begin(analysis::TapRing<>& a, analysis::TapRing<>& b, unsigned count, bool offline) noexcept
    {
        used=0;
        channels=count;
        eq=(!offline && (a.captureTicket()&1)) ? &a : nullptr;
        sat=(!offline && (b.captureTicket()&1)) ? &b : nullptr;
    }
    void flush() noexcept
    {
        if (!used) return;
        const float* middle[]{between[0].data(),between[1].data()};
        if (eq)
        {
            const float* before[]{raw[0].data(),raw[1].data()};
            eq->beginBlock(before,channels,used);
            eq->endBlock(middle,channels,used);
        }
        if (sat)
        {
            const float* after[]{post[0].data(),post[1].data()};
            sat->beginBlock(middle,channels,used);
            sat->endBlock(after,channels,used);
        }
        used=0;
    }
    template<class T>
    void push(routing::Pair input, routing::Pair middle, const std::array<T,2>& output) noexcept
    {
        if (!eq && !sat) return;
        const auto sample=[](double v){return float(std::clamp(v,-1.e12,1.e12));};
        raw[0][used]=sample(input.l); raw[1][used]=sample(input.r);
        between[0][used]=sample(middle.l); between[1][used]=sample(middle.r);
        post[0][used]=sample(output[0]); post[1][used]=sample(output[1]);
        if (++used==128) flush();
    }
};
#endif

template<class T>
class RenderPath
{
public:
#if WFAW_SATURATION_CANDIDATES
    SectionMeters meters;
#endif
    void prepare(double rate, const Control& controls) noexcept
    {
#if WFAW_SATURATION_CANDIDATES
        eqOff=controls.preferences.eqBypass;
        eqBlend=eqOff ? 0. : 1.;
#endif
        resumeStep = 1. / (rate * .01);
        peakHold = unsigned(std::lround(rate));
        bank.restoreGain(controls.preferences.held);
        bank.prepare(rate, controls.preferences.settings);
        restore = controls.restore;
        ticket = controls.ticket;
        match = controls.match;
        reset();
    }

    void reset() noexcept
    {
        bank.reset();
        dry = {};
        output = {};
        audition = {};
        hostWasBypassed = false;
        resumed = 1.;
        playing.reset();
        position.reset();
        haveAutoScale = false;
        peakSamples = 0;
    }

    void select(const Control& controls) noexcept
    {
        ticket = controls.ticket;
#if WFAW_SATURATION_CANDIDATES
        eqOff=controls.preferences.eqBypass;
#endif
        bank.select(controls.preferences.settings);
        if (restore != controls.restore)
        {
            restore = controls.restore;
            bank.restoreGain(controls.preferences.held);
        }
        if (match != controls.match)
        {
            match = controls.match;
            if (match) bank.requestMatch();
            else bank.cancel(MatchStatus::saturationChanged);
        }
    }

    void startBlock(bool offline, bool monitor, bool missingDetector, bool bypassed,
                    bool edited, juce::AudioPlayHead* playhead, std::size_t frames) noexcept
    {
        if (bypassed) bank.cancel(MatchStatus::bypass);
        else if (monitor) bank.cancel(MatchStatus::audition);
        else if (missingDetector) bank.cancel(MatchStatus::missingDetector);
        else if (offline) bank.cancel(MatchStatus::offline);
        else if (edited) bank.cancel(MatchStatus::eqChanged);
        allowCapture = !offline && !monitor && !missingDetector && !bypassed;
        peakSamples = frames >= peakSamples ? 0u : peakSamples - unsigned(frames);
        if (playhead)
            if (const auto now = playhead->getPosition())
            {
                const auto running = now->getIsPlaying();
                const auto sample = now->getTimeInSamples();
                if ((playing && *playing != running) || (running && sample && position && *sample != *position))
                    bank.cancel(MatchStatus::transport);
                playing = running;
                position.reset();
                if (running && sample && *sample <= std::numeric_limits<std::int64_t>::max() - std::int64_t(frames))
                    position = *sample + std::int64_t(frames);
            }
    }

    unsigned activeLevel() const noexcept { return bank.activeLevel(); }
    void restoreHeld(double db) noexcept { bank.restoreGain(db); }
    void publish(Port& port) const noexcept
    {
#if WFAW_SATURATION_CANDIDATES
        port.switching.store(bank.switching());
        if (!bank.qualityPending()) port.prepared(ticket);
#endif
        port.publish(restore, ticket, float(bank.held()), bank.matchStatus(), peakSamples != 0);
    }

    std::array<T, 2> process(routing::Pair raw, routing::Pair eq, unsigned channels,
                             double automatic, double manual, double wet, bool valid = true) noexcept
    {
        if (hostWasBypassed)
        {
            hostWasBypassed = false;
            bank.reset();
            output = {};
            resumed = 0.;
        }
        if (haveAutoScale && automatic != lastAutoScale) bank.cancel(MatchStatus::eqChanged);
        lastAutoScale = automatic;
        haveAutoScale = true;
        resumed = std::min(1., resumed + resumeStep);
        const auto dryFrame = dry.tick({clean(raw.l), clean(raw.r)}, latency);
        if (wet != 1. || resumed != 1.) bank.cancel(MatchStatus::bypass);
        std::array<T,2> excitation{clean(eq.l * automatic), clean(eq.r * automatic)};
#if WFAW_SATURATION_CANDIDATES
        eqBlend=std::clamp(eqBlend+(eqOff ? -resumeStep : resumeStep),0.,1.);
        if (eqBlend!=1.)
            excitation={clean(std::lerp(raw.l,double(excitation[0]),eqBlend)),clean(std::lerp(raw.r,double(excitation[1]),eqBlend))};
#endif
        const auto processed = bank.tick(excitation, channels,
            valid && allowCapture && wet == 1. && resumed == 1.);
#if WFAW_SATURATION_CANDIDATES
        meters.push(raw,{excitation[0],excitation[1]},processed);
#endif
        const auto aligned = output.tick({manual, wet * resumed}, latency);
        auto result = dryFrame;
        if (aligned[1] != 0.)
            for (unsigned channel = 0; channel < channels; ++channel)
                result[channel] = clean(std::lerp(double(dryFrame[channel]), double(processed[channel]) * aligned[0], aligned[1]));
        if (std::abs(result[0]) > 1 || (channels == 2 && std::abs(result[1]) > 1))
            peakSamples = peakHold;
        return result;
    }

    void bypass(T* const* data, unsigned channels, unsigned frames) noexcept
    {
#if WFAW_SATURATION_CANDIDATES
        if (!hostWasBypassed || bank.qualityPending()) bank.parkBranches();
#endif
        hostWasBypassed = true;
        bank.cancel(MatchStatus::bypass);
        peakSamples = 0;
        for (unsigned i = 0; i < frames; ++i)
        {
            const auto frame = dry.tick({clean(data[0][i]), channels == 2 ? clean(data[1][i]) : T(0)}, latency);
            data[0][i] = frame[0];
            if (channels == 2) data[1][i] = frame[1];
        }
    }

    std::array<T, 2> alignAudition(std::array<T, 2> frame) noexcept { return audition.tick(frame, latency); }
    void resetAudition() noexcept { audition = {}; }

private:
    static T clean(double value) noexcept
    {
        return std::isfinite(value) && std::abs(value) <= std::numeric_limits<T>::max()
            ? oversampling::detail::finiteAudio(static_cast<T>(value)) : T(0);
    }

#if WFAW_SATURATION_CANDIDATES
    bool eqOff{};
    double eqBlend{1.};
#endif
#if WFAW_SATURATION_CANDIDATES
    saturation::LiveBank<T> bank;
#else
    saturation::Bank<T> bank;
#endif
    oversampling::Delay<T, latency> dry, audition;
    oversampling::Delay<double, latency> output;
    std::optional<bool> playing;
    std::optional<std::int64_t> position;
    bool hostWasBypassed{}, haveAutoScale{}, allowCapture{};
    double resumed{1.}, resumeStep{1. / 480.}, lastAutoScale{};
    std::uint64_t match{};
    std::uint32_t restore{};
    std::uint32_t ticket{};
    unsigned peakSamples{}, peakHold{};
};

} // namespace wfaw::saturation_diagnostic
