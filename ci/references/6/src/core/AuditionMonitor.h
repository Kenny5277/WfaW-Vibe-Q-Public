#pragma once
#include "Audition.h"
#include "DetectorSource.h"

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
    enum class Result : std::uint8_t { normal, audition, oversized, invalid };
    bool prepare(double rate,unsigned ch) noexcept {return filter.prepare(rate,ch);}
    bool setTarget(bool on,double hz=1000,double q=1,
                   routing::Placement placement=routing::Placement::stereo) noexcept {
        if(on) externalChannels=0;
        return filter.setTarget(on,hz,q,placement);
    }
    bool setExternalTarget(unsigned inputChannels,unsigned outputChannels,double hz,double q,routing::Placement placement) noexcept {
        if((inputChannels!=1&&inputChannels!=2)||!routing::valid(placement)
            ||(inputChannels==1&&placement==routing::Placement::side))return false;
        if(!filter.setTarget(true,hz,q,outputChannels==1?routing::Placement::stereo:placement))return false;
        externalChannels=inputChannels;
        externalPlacement=placement;
        return true;
    }
    bool external() const noexcept {return externalChannels!=0;}
    void forceDry() noexcept {filter.forceDry();externalChannels=0;}
    bool active() const noexcept {return filter.active();}
    template<class NormalPath, class Align = std::nullptr_t>
    Result run(T* const* data,unsigned ch,std::size_t frames,NormalPath&& normalPath,
               dsp::SidechainInput<T> auxiliary={}, Align align=nullptr) noexcept {
        if(!active() || frames==0){normalPath();return Result::normal;}
        if(frames>Capacity){forceDry();normalPath();return Result::oversized;}
        if((ch!=1&&ch!=2)||!data||!data[0]||(ch==2&&(!data[1]||data[0]==data[1]))){forceDry();normalPath();return Result::invalid;}
        if(externalChannels!=0&&externalChannels!=auxiliary.channels()){forceDry();normalPath();return Result::invalid;}
        const T* listen[]{scratch[0].data(),scratch[1].data()};
        if(!external()){
            for(unsigned c=0;c<ch;++c)std::copy_n(data[c],frames,scratch[c].data());
        }else if(ch==2||externalChannels==1){
            listen[0]=auxiliary.left;
            listen[1]=auxiliary.right?auxiliary.right:auxiliary.left;
        }else if(externalPlacement==routing::Placement::left||externalPlacement==routing::Placement::right){
            listen[0]=externalPlacement==routing::Placement::left?auxiliary.left:auxiliary.right;
        }else{
            const auto sign=externalPlacement==routing::Placement::side?-0.5:0.5;
            for(std::size_t i=0;i<frames;++i){
                const double left=safeAuxiliarySample(auxiliary.left[i]);
                const double right=safeAuxiliarySample(auxiliary.right[i]);
                scratch[0][i]=static_cast<T>(0.5*left+sign*right);
            }
        }
        normalPath(); // capture post-EQ before monitoring alters the output
        if(filter.process(data,listen,ch,frames,external(),align)) return Result::audition;
        forceDry();
        return Result::invalid;
    }
private:
    Filter filter;
    std::array<std::array<T,Capacity>,2> scratch{};
    unsigned externalChannels=0;
    routing::Placement externalPlacement=routing::Placement::stereo;
};
}
