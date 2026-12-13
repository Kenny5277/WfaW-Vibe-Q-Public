#pragma once

// Minimal test-only host for the unmodified Airwindows VST2 source.
// No Steinberg SDK is required to exercise its DSP.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <string>

using VstInt32 = std::int32_t;
using audioMasterCallback = void*;
enum VstPlugCategory { kPlugCategEffect };
inline constexpr int kVstMaxProgNameLen = 24, kVstMaxParamStrLen = 8;
inline constexpr int kVstMaxProductStrLen = 64, kVstMaxVendorStrLen = 64;

inline void vst_strncpy(char* dst, const char* text, int length) { std::memcpy(dst, text, std::min(int(std::strlen(text)) + 1, length)); }
inline void float2string(float value, char* dst, int length) { std::snprintf(dst, length, "%.4g", value); }

class AudioEffect
{
public:
    virtual ~AudioEffect() = default;
};

class AudioEffectX : public AudioEffect
{
public:
    AudioEffectX(audioMasterCallback, int, int) {}
    void setSampleRate(double rate) noexcept { sampleRate = rate; }
    double getSampleRate() const noexcept { return sampleRate; }
    void setNumInputs(int) noexcept {}
    void setNumOutputs(int) noexcept {}
    void setUniqueID(unsigned long) noexcept {}
    void canProcessReplacing() noexcept {}
    void canDoubleReplacing() noexcept {}
    void programsAreChunks(bool) noexcept {}
private:
    double sampleRate{44100.};
};
