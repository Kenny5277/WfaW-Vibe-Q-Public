#pragma once
#include "EqEngine.h"
#include "ShellState.h"
#include <bit>
#include <span>

// Fixed-size, portable byte encoding of physical target values.
// Does not serialize engine histories, smoothing state, or host normalization.
namespace wfaw::state {
inline constexpr std::size_t headerSize=6, slotSize=27;
inline constexpr std::size_t schema2Size=headerSize+dsp::bandCount*slotSize;
inline constexpr std::size_t schema3Size=schema2Size+sizeof(double);
inline constexpr std::size_t schema4Size=schema3Size+1+sizeof(double);
inline constexpr std::size_t heldLayoutOffset=schema4Size+dsp::bandCount;
inline constexpr std::size_t stateSize=heldLayoutOffset+1;
using Bytes=std::array<std::uint8_t,stateSize>;
struct HeldCorrection {
    double db{};
    bool valid{}, limited{};
    unsigned channels{}; // zero for scalar and migrated responses, 1/2 for routed corrections
};
inline bool hasRoutedResponse(const dsp::EqTargets& eq) noexcept {
    return std::any_of(eq.bands.begin(), eq.bands.end(), [](const auto& b) {
        using Shape = dsp::FilterShape;
        return dsp::active(b) && b.placement != routing::Placement::stereo
            && (b.spec.gainDb != 0.0 || b.spec.shape == Shape::lowCut || b.spec.shape == Shape::highCut);
    });
}
struct Targets {
    dsp::EqTargets eq;
    double outputGainDb{};
    bool autoGain{};
    HeldCorrection held{};
};
inline bool validHeld(bool enabled, HeldCorrection held) noexcept {
    return gain::AutoGainStage::validDb(held.db) && held.channels <= 2
        && (held.valid ? enabled && (!held.limited || std::abs(held.db)==12.)
                       : held.db==0. && !held.limited && held.channels==0);
}
inline bool validHeldLayout(const Targets& t) noexcept {
    return !t.held.valid || (hasRoutedResponse(t.eq) == (t.held.channels != 0));
}
static_assert(sizeof(double)==8 && std::numeric_limits<double>::is_iec559);
inline void putDouble(std::span<std::uint8_t> b,std::size_t pos,double value) noexcept {
    auto u=std::bit_cast<std::uint64_t>(value);
    for(unsigned i=0;i<8;++i)b[pos+i]=static_cast<std::uint8_t>(u>>(8*i));
}
inline double getDouble(std::span<const std::uint8_t> b,std::size_t pos) noexcept {
    std::uint64_t u=0;
    for(unsigned i=0;i<8;++i)u|=std::uint64_t(b[pos+i])<<(8*i);
    return std::bit_cast<double>(u);
}
inline std::optional<Bytes> encode(const Targets& t) noexcept {
    if(!gain::OutputGain::validDb(t.outputGainDb)||!validHeld(t.autoGain,t.held)||!validHeldLayout(t))return std::nullopt;
    for(const auto& b:t.eq.bands)
        if(!dsp::validSpec(b.spec)||!routing::valid(b.placement))return std::nullopt;
    Bytes result{};
    result[0]='W';result[1]='V';result[2]='Q';result[3]='S';result[4]=5;result[5]=t.eq.bypass?1:0;
    for(std::size_t i=0;i<dsp::bandCount;++i){
        const auto& b=t.eq.bands[i];const auto p=headerSize+i*slotSize;
        result[p]=b.present?1:0;result[p+1]=b.enabled?1:0;result[p+2]=static_cast<std::uint8_t>(b.spec.shape);
        putDouble(result,p+3,b.spec.frequencyHz);putDouble(result,p+11,b.spec.gainDb);putDouble(result,p+19,b.spec.q);
        result[schema4Size+i]=static_cast<std::uint8_t>(b.placement);
    }
    putDouble(result,schema2Size,t.outputGainDb);
    result[schema3Size]=(t.autoGain?1:0)|(t.held.valid?2:0)|(t.held.limited?4:0);
    putDouble(result,schema3Size+1,t.held.db);
    result[heldLayoutOffset]=static_cast<std::uint8_t>(t.held.channels);
    return result;
}
inline std::optional<Targets> decode(std::span<const std::uint8_t> bytes) noexcept {
    if(bytes.size()==wfaw::StateBytes{}.size()){
        const auto old=wfaw::decodeBypass(bytes);if(!old)return std::nullopt;
        Targets t{};t.eq.bypass=*old;return t;
    }
    const bool current=bytes.size()==stateSize&&bytes[4]==5;
    const bool automatic=bytes.size()==schema4Size&&bytes[4]==4;
    const bool manual=bytes.size()==schema3Size&&bytes[4]==3;
    const bool previous=bytes.size()==schema2Size&&bytes[4]==2;
    if((!current&&!automatic&&!manual&&!previous)||bytes[0]!='W'||bytes[1]!='V'||bytes[2]!='Q'||bytes[3]!='S'||bytes[5]>1)return std::nullopt;
    Targets t{};
    t.eq.bypass=bytes[5]!=0;
    if(current||automatic||manual)t.outputGainDb=getDouble(bytes,schema2Size);
    if(current||automatic) {
        const auto flags=bytes[schema3Size];
        if(flags>7)return std::nullopt;
        t.autoGain=(flags&1)!=0;
        t.held={getDouble(bytes,schema3Size+1),(flags&2)!=0,(flags&4)!=0,current?unsigned(bytes[heldLayoutOffset]):0u};
        if(!validHeld(t.autoGain,t.held))return std::nullopt;
    }
    if(!gain::OutputGain::validDb(t.outputGainDb))return std::nullopt;
    for(std::size_t i=0;i<dsp::bandCount;++i){
        auto& b=t.eq.bands[i];const auto p=headerSize+i*slotSize;
        if(bytes[p]>1||bytes[p+1]>1||bytes[p+2]>4)return std::nullopt;
        b.present=bytes[p]!=0;b.enabled=bytes[p+1]!=0;
        b.spec={static_cast<dsp::FilterShape>(bytes[p+2]),getDouble(bytes,p+3),getDouble(bytes,p+11),getDouble(bytes,p+19)};
        if(current)b.placement=static_cast<routing::Placement>(bytes[schema4Size+i]);
        if(!dsp::validSpec(b.spec)||!routing::valid(b.placement))return std::nullopt;
    }
    if(!validHeldLayout(t))return std::nullopt;
    return t;
}
} // namespace wfaw::state
