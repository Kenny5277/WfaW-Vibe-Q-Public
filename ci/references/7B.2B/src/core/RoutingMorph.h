#pragma once
#include "StereoRouting.h"
namespace wfaw::routing {
// P is a real symmetric channel projection. Interpolation remains convex.
struct Projection { double ll=1,lr=0,rr=1; };
constexpr Projection projection(Placement p) noexcept {
    switch(p){case Placement::stereo:return {1,0,1};case Placement::left:return {1,0,0};
    case Placement::right:return {0,0,1};case Placement::mid:return {.5,.5,.5};case Placement::side:return {.5,-.5,.5};}
    return {1,0,1};
}
inline Pair applyProjection(Projection p,Pair dry,Pair wet) noexcept {
    // Exact direct endpoints; preserve unchanged samples and signed zero.
    if(p.lr==0&&p.ll==1&&p.rr==1)return wet;
    if(p.lr==0&&p.ll==1&&p.rr==0)return {wet.l,dry.r};
    if(p.lr==0&&p.ll==0&&p.rr==1)return {dry.l,wet.r};
    const double dl=wet.l-dry.l,dr=wet.r-dry.r;
    const double l=p.ll*dl+p.lr*dr,r=p.lr*dl+p.rr*dr;
    return {l==0?dry.l:dry.l+l,r==0?dry.r:dry.r+r};
}
// All methods single audio owner. Retarget from last applied projection; next
// sample repeats it, then advances. No new filter histories and no allocation.
class RoutingMorph {
    Projection current{},from{},to{};Placement target=Placement::stereo;
    unsigned length=0,pos=0;bool running=false;
public:
    bool prepare(double fs,Placement p=Placement::stereo,double ms=20.) noexcept {
        if(!valid(p)||!std::isfinite(fs)||fs<8000||fs>384000||!std::isfinite(ms)||ms<1||ms>200)return false;
        length=std::max(2u,unsigned(std::round(fs*ms*.001))+1u);target=p;current=from=to=projection(p);pos=0;running=false;return true;
    }
    bool setTarget(Placement p) noexcept {if(!length||!valid(p))return false;if(p==target)return true;target=p;from=current;to=projection(p);pos=0;running=true;return true;}
    Projection next() noexcept {if(running){const double t=double(pos)/(length-1);current={std::lerp(from.ll,to.ll,t),std::lerp(from.lr,to.lr,t),std::lerp(from.rr,to.rr,t)};if(++pos==length){current=to;running=false;}}return current;}
    bool settled()const noexcept{return !running;}
    Projection last()const noexcept{return current;}
};
inline Matrix matrix(Projection p,Complex h) noexcept {auto d=h-1.;return {1.+p.ll*d,p.lr*d,p.lr*d,1.+p.rr*d};}
} // namespace
