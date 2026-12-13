#pragma once
#include "Audition.h"

namespace wfaw::audition {
// Audio-owned, no allocations. Use one monitor for the active precision, or
// separate instances per precision prepared/reset together. Heap-own the containing
// processor (scratch is intentionally sizeable), never allocate in processBlock.
// The callback `normalPath` must perform the complete unchanged EQ and pre/post
// analyzer taps, on the full host block. Called exactly once, even when audition
// is off, or the block exceeds the monitoring scratch capacity.
// Hard suppression (offline, bypass, restore, etc.) is enforced by the caller
// before invoking run; call forceDry rather than requesting a fade in those cases.
template<class T, std::size_t Capacity=32768> class Monitor {
    static_assert(std::is_same_v<T,float>||std::is_same_v<T,double>);
    static_assert(Capacity>0);
public:
    enum class Result { normal, audition, oversized, invalid };
    bool prepare(double rate,unsigned ch) noexcept {return filter.prepare(rate,ch);}
    bool setTarget(bool on,double hz=1000,double q=1,
                   routing::Placement placement=routing::Placement::stereo) noexcept {return filter.setTarget(on,hz,q,placement);}
    void forceDry() noexcept {filter.forceDry();}
    bool active() const noexcept {return filter.active();}
    template<class NormalPath> Result run(T* const* data,unsigned ch,std::size_t frames,NormalPath&& normalPath) noexcept {
        if(!active() || frames==0){normalPath();return Result::normal;}
        if(frames>Capacity){forceDry();normalPath();return Result::oversized;}
        if((ch!=1&&ch!=2)||!data||!data[0]||(ch==2&&(!data[1]||data[0]==data[1]))){forceDry();normalPath();return Result::invalid;}
        for(unsigned c=0;c<ch;++c)std::copy_n(data[c],frames,scratch[c].data());
        normalPath(); // capture post-EQ before monitoring alters the output
        const T* listen[]{scratch[0].data(),scratch[1].data()};
        if(!filter.process(data,listen,ch,frames)){forceDry();return Result::invalid;}
        return Result::audition;
    }
private:
    Filter filter;
    std::array<std::array<T,Capacity>,2> scratch{};
};
}
