#pragma once

// Laboratory-only lifecycle observation (WFAW_LIFECYCLE_TELEMETRY). Nothing
// here reads or writes audio, parameters or serialized state.
//
// Lifecycle call sites can be timing-sensitive. Event writers and readers
// attempt the gate once. Independent realtime counters never use the gate.

// Records live in memory only. They are lost if the host process terminates.

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>

namespace wfaw::lifecycle {

enum class Restore : std::uint8_t
{
    none, current, legacyTrailer, eqOnlyDefaults, rejectedEmpty, rejectedTrailer, rejectedEq
};

enum class Event : std::uint8_t { none, prepareBegin, prepareAccepted, prepareRejected, release, restore };

inline const char* name(Restore result) noexcept
{
    switch (result)
    {
        case Restore::none: return "none";
        case Restore::current: return "current";
        case Restore::legacyTrailer: return "legacyTrailer";
        case Restore::eqOnlyDefaults: return "eqOnlyDefaults";
        case Restore::rejectedEmpty: return "rejectedEmpty";
        case Restore::rejectedTrailer: return "rejectedTrailer";
        case Restore::rejectedEq: return "rejectedEq";
    }
    return "unknown";
}

inline const char* name(Event event) noexcept
{
    switch (event)
    {
        case Event::none: return "none";
        case Event::prepareBegin: return "prepareBegin";
        case Event::prepareAccepted: return "prepareAccepted";
        case Event::prepareRejected: return "prepareRejected";
        case Event::release: return "release";
        case Event::restore: return "restore";
    }
    return "unknown";
}

inline bool accepted(Restore result) noexcept
{
    return result == Restore::current || result == Restore::legacyTrailer || result == Restore::eqOnlyDefaults;
}

// One preparation call. "requested" and "active" are oversampling levels (0..5).
struct Preparation
{
    double sampleRate{};
    int maximumBlock{};
    unsigned channels{}, requested{}, active{};
    bool doublePrecision{}, offline{};
    bool requestedKnown{true};
};

// One state restoration. "prepared" is filled in by the recorder.
struct Restoration
{
    Restore result{Restore::none};
    std::size_t bytes{};
    unsigned requested{}, active{};
    bool prepared{};
    bool requestedKnown{true};
};

struct Entry
{
    std::uint64_t sequence{};
    std::uint64_t resets{}; // reset() calls counted before this entry
    Event event{Event::none};
    Restore restore{Restore::none};
    double sampleRate{};
    std::size_t bytes{};
    unsigned requested{}, active{};
    bool requestedKnown{true};
};

inline constexpr std::size_t historySize = 32;

struct Snapshot
{
    // Consistent with each other.
    std::uint64_t events{}; // total, including entries that left the history
    std::array<Entry, historySize> history{}; // oldest first
    std::size_t historyCount{};
    std::uint64_t prepareAttempts{}, prepareCompletions{}, prepareSuccesses{};
    std::uint64_t releases{}, restoresAccepted{}, restoresRejected{};
    Preparation lastAttempt, lastSuccess;
    Restoration lastRestore;
    bool released{};
    // True only after a successful preparation with no later release or attempt.
    bool prepared{};

    // Independent monotonic counters written by realtime callers.
    std::uint64_t resets{}, precisionSwitches{}, unpreparedBlocks{}, offlinePendingBlocks{};

    // Live processor values at the time of reading. reportedActive is what the
    // diagnostic displays; it describes processing only while prepared is true.
    unsigned requested{}, reportedActive{};
    bool requestedKnown{}, available{true}, lifecycleCertain{true};
    std::uint64_t droppedEvents{};
};

class Source
{
public:
    virtual ~Source() = default;
    // Editor or test observer only.
    virtual Snapshot lifecycleSnapshot() const = 0;
};

class Recorder
{
    static_assert(std::atomic<std::uint64_t>::is_always_lock_free,
                  "Realtime lifecycle counters must be lock-free");

public:
    std::uint64_t prepareStarted(const Preparation& attempt)
    {
        Attempt access(gate);
        if (!access) { add(droppedEvents); return 0; }
        ++state.prepareAttempts;
        state.lastAttempt = attempt;
        state.prepared = state.released = false;
        append(Event::prepareBegin, attempt);
        return currentPreparation = state.events;
    }

    void prepareFinished(std::uint64_t token, const Preparation& result, bool wasAccepted)
    {
        Attempt access(gate);
        if (!access) { add(droppedEvents); return; }
        ++state.prepareCompletions;
        if (token != 0 && token == currentPreparation)
        {
            state.lastAttempt = result;
            state.prepared = wasAccepted;
            currentPreparation = 0;
        }
        if (wasAccepted)
        {
            ++state.prepareSuccesses;
            if (token != 0 && token > lastSuccessToken)
            {
                lastSuccessToken = token;
                state.lastSuccess = result;
            }
        }
        append(wasAccepted ? Event::prepareAccepted : Event::prepareRejected, result);
    }

    void releaseFinished()
    {
        Attempt access(gate);
        if (!access) { add(droppedEvents); return; }
        currentPreparation = 0;
        ++state.releases;
        state.prepared = false;
        state.released = true;
        Entry entry;
        entry.event = Event::release;
        append(entry);
    }

    void restored(Restoration restoration)
    {
        Attempt access(gate);
        if (!access) { add(droppedEvents); return; }
        ++(accepted(restoration.result) ? state.restoresAccepted : state.restoresRejected);
        restoration.prepared = state.prepared && get(droppedEvents) == 0;
        state.lastRestore = restoration;
        Entry entry;
        entry.event = Event::restore;
        entry.restore = restoration.result;
        entry.bytes = restoration.bytes;
        entry.requested = restoration.requested;
        entry.requestedKnown = restoration.requestedKnown;
        entry.active = restoration.active;
        append(entry);
    }

    // Realtime safe.
    void hostReset() noexcept { add(resets); }
    void precisionSwitched() noexcept { add(precisionSwitches); }
    void unpreparedBlock() noexcept { add(unpreparedBlocks); }
    void offlinePendingBlock() noexcept { add(offlinePendingBlocks); }

    Snapshot read() const
    {
        Attempt access(gate);
        if (!access) { Snapshot unavailable; unavailable.available = false; return unavailable; }
        auto result = state;
        result.droppedEvents = get(droppedEvents);
        result.lifecycleCertain = result.droppedEvents == 0;
        result.historyCount = static_cast<std::size_t>(std::min<std::uint64_t>(state.events, historySize));
        for (std::size_t i = 0; i < result.historyCount; ++i)
            result.history[i] = ring[static_cast<std::size_t>((state.events - result.historyCount + i) % historySize)];
        result.resets = get(resets);
        result.precisionSwitches = get(precisionSwitches);
        result.unpreparedBlocks = get(unpreparedBlocks);
        result.offlinePendingBlocks = get(offlinePendingBlocks);
        return result;
    }

private:
    class Attempt
    {
    public:
        explicit Attempt(std::atomic_flag& target) noexcept
            : flag(target), acquired(!flag.test_and_set(std::memory_order_acquire)) {}
        ~Attempt() { if (acquired) flag.clear(std::memory_order_release); }
        explicit operator bool() const noexcept { return acquired; }
        Attempt(const Attempt&) = delete;
        Attempt& operator=(const Attempt&) = delete;
    private:
        std::atomic_flag& flag;
        bool acquired;
    };

    using Counter = std::atomic<std::uint64_t>;
    static void add(Counter& counter) noexcept { counter.fetch_add(1, std::memory_order_relaxed); }
    static std::uint64_t get(const Counter& counter) noexcept { return counter.load(std::memory_order_relaxed); }

    // The calling writer acquired the gate.
    void append(Event event, const Preparation& preparation)
    {
        Entry entry;
        entry.event = event;
        entry.sampleRate = preparation.sampleRate;
        entry.requested = preparation.requested;
        entry.requestedKnown = preparation.requestedKnown;
        entry.active = preparation.active;
        append(entry);
    }

    void append(Entry entry)
    {
        entry.sequence = ++state.events;
        entry.resets = get(resets);
        ring[static_cast<std::size_t>((entry.sequence - 1) % historySize)] = entry;
    }

    mutable std::atomic_flag gate{};
    std::uint64_t currentPreparation{}, lastSuccessToken{};
    Snapshot state; // its history and realtime counters are filled only by read()
    std::array<Entry, historySize> ring{};
    Counter resets{}, precisionSwitches{}, unpreparedBlocks{}, offlinePendingBlocks{}, droppedEvents{};
};

// The diagnostic editor's single line.
inline std::string summary(const Snapshot& snapshot)
{
    if (!snapshot.available) return "Lifecycle snapshot busy";
    if (!snapshot.lifecycleCertain) return "Lifecycle history incomplete | dropped " + std::to_string(snapshot.droppedEvents);
    const auto rate = [](double value)
    {
        return std::isfinite(value) && std::abs(value) < 1e9 ? std::to_string(std::llround(value)) + " Hz"
                                                              : std::string("invalid rate");
    };
    std::string text;
    if (snapshot.prepared) text = "Ready " + rate(snapshot.lastSuccess.sampleRate);
    else if (snapshot.released) text = "Released";
    else if (snapshot.prepareAttempts == 0) text = "Never prepared";
    else if (snapshot.prepareAttempts > snapshot.prepareCompletions) text = "Preparing";
    else text = "Rejected " + rate(snapshot.lastAttempt.sampleRate);
    text += " | prep " + std::to_string(snapshot.prepareSuccesses) + "/" + std::to_string(snapshot.prepareAttempts);
    text += std::string(" | state ") + name(snapshot.lastRestore.result);
    return text;
}

} // namespace wfaw::lifecycle
