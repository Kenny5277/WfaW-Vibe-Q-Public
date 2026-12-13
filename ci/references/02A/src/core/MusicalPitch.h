#pragma once

#include <cmath>
#include <optional>

namespace wfaw::ui
{
struct MusicalPitch
{
    int midiNote = 0;
    int octave = 0;
    int cents = 0;
    const char* name = "";
};

inline std::optional<MusicalPitch> nearestPitch(double hz) noexcept
{
    if (!std::isfinite(hz) || hz <= 0)
        return std::nullopt;
    const auto semitones = 69.0 + 12.0 * std::log2(hz / 440.0);
    const auto midi = static_cast<int>(std::floor(semitones + 0.5));
    constexpr const char* names[]{"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    const auto note = (midi % 12 + 12) % 12;
    return MusicalPitch{midi, (midi - note) / 12 - 1,
                        static_cast<int>(std::lround((semitones - midi) * 100.0)), names[note]};
}
}
