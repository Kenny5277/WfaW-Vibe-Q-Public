#pragma once
#include "OutputGain.h"
namespace wfaw::gain {
// Audio owner only. Reuses the exact Phase 3.4B ramp implementation.
// Keep separate from manual gain: call each nextScale once per sample.
class AutoGainStage {
 OutputGain ramp;
public:
 static constexpr bool validDb(double db) noexcept {return db>=-12.&&db<=12.;}
 bool prepare(double rate,double heldDb=0.) noexcept {return validDb(heldDb)&&ramp.prepare(rate,heldDb);}
 bool setTarget(double heldDb) noexcept {return validDb(heldDb)&&ramp.setTarget(heldDb);}
 double nextScale() noexcept {return ramp.nextScale();}
 bool settled()const noexcept{return ramp.settled();}
 double targetDb()const noexcept{return ramp.targetDb();}
};
}
