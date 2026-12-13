#pragma once
// Frozen Phase 3.4B test oracle, kept distinct from the live header.
#include <cmath>
#include <algorithm>
namespace wfaw::gain {
// Single audio owner. Manual trim only: no detector, buffers, locks, or host calls.
// A multiplicative ramp is linear in dB. pow is evaluated only on target changes.
class OutputGain {
    double scale_=1., target_=1., ratio_=1., targetDb_=0.;
    unsigned length_=0, remaining_=0;
public:
    static constexpr bool validDb(double db) noexcept {return db>=-30. && db<=30.;}
    bool prepare(double rate,double db=0.) noexcept {
        if(!std::isfinite(rate)||rate<8000.||rate>384000.||!validDb(db))return false;
        length_=std::max(1u,static_cast<unsigned>(std::round(rate*.020)));
        targetDb_=db;scale_=target_=db==0.?1.:std::pow(10.,db/20.);
        ratio_=1.;remaining_=0;return true;
    }
    bool setTarget(double db) noexcept {
        if(!length_||!validDb(db))return false;
        if(db==targetDb_)return true;
        targetDb_=db;target_=db==0.?1.:std::pow(10.,db/20.);
        remaining_=length_;ratio_=std::exp(std::log(target_/scale_)/double(length_));
        return true;
    }
    double nextScale() noexcept {
        if(remaining_){if(--remaining_==0)scale_=target_;else scale_*=ratio_;}
        return scale_;
    }
    double targetDb()const noexcept{return targetDb_;}
    bool settled()const noexcept{return remaining_==0;}
};
}
