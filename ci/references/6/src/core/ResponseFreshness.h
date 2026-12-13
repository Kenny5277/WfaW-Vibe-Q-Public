#pragma once
#include "EqEngine.h"
namespace wfaw::telemetry {
// UI-owner only. `nowMs` is monotonic UI time, never read by the audio callback.
// A new editor/restore/transport session must get a NEW epoch from the adapter.
// The producer tags frames with that epoch only after it applies the event.
class ResponseFreshness {
    dsp::ResponseFrame current{};
    std::uint64_t epoch=0,lastSample=0,receivedMs=0;
    bool seen=false,usable=false;
public:
    void reset(std::uint64_t expectedEpoch) noexcept {
        epoch=expectedEpoch;lastSample=receivedMs=0;seen=usable=false;
    }
    bool accept(const dsp::ResponseFrame& f,std::uint64_t nowMs) noexcept {
        if(f.generation!=epoch||(seen&&f.sample<=lastSample))return false;
        current=f;lastSample=f.sample;receivedMs=nowMs;seen=true;usable=f.valid;return usable;
    }
    const dsp::ResponseFrame* get(std::uint64_t nowMs,std::uint64_t maxAgeMs=100) const noexcept {
        return usable&&nowMs>=receivedMs&&nowMs-receivedMs<=maxAgeMs?&current:nullptr;
    }
};
}
