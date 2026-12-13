#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>
#include <optional>
#include <span>

// UI-only peak suggestions. No DSP, host writes, allocation or mutable analyzer state.
namespace wfaw::analysis::grab {
struct Peak { double hz{}, dbfs{}, prominence{}; std::size_t bin{}; };
struct Peaks { std::array<Peak,32> items{}; std::size_t count{}; };
struct Settings { double minHz=10., maxHz=30000., minDb=-75., minProminence=8.; };
inline double db(double power) noexcept {
    return 10.*std::log10(std::max(std::isfinite(power)?power:0.,1e-14));
}
inline bool stronger(const Peak& a,const Peak& b) noexcept {
    // Prioritize conspicuous, audible peaks, not the deepest adjacent null.
    const double sa=a.dbfs+0.5*std::min(a.prominence,30.);
    const double sb=b.dbfs+0.5*std::min(b.prominence,30.);
    return sa>sb || (sa==sb && a.bin<b.bin);
}
inline Peaks find(std::span<const double> powers,double rate,Settings s={}) noexcept {
    Peaks out;
    if(powers.size()<9 || powers.size()>65537 || !std::isfinite(rate)||rate<=0 ||
       !std::isfinite(s.minHz)||!std::isfinite(s.maxHz)||s.minHz<=0||s.maxHz<=s.minHz||
       !std::isfinite(s.minDb)||!std::isfinite(s.minProminence)||s.minProminence<0) return out;
    const double spacing=rate*.5/double(powers.size()-1);
    if(!std::isfinite(spacing)||spacing<=0) return out;
    for(std::size_t k=4;k+4<powers.size();++k) {
        const auto p=powers[k],l=powers[k-1],r=powers[k+1];
        if(!std::isfinite(p)||!std::isfinite(l)||!std::isfinite(r)||l<0||r<0||p<=0||p<=l||p<r) continue;
        const double center=db(p);
        if(center<s.minDb) continue;
        const double left=db(l),right=db(r),den=left-2*center+right;
        const double offset=den < -1e-9 ? std::clamp(.5*(left-right)/den,-.5,.5):0.;
        const double hz=(double(k)+offset)*spacing;
        if(hz<s.minHz||hz>s.maxHz) continue;
        // Mean power on each shoulder, outside the Hann main lobe. Both sides
        // must be lower. Bounded neighborhoods; no bandwidth/Q inference.
        const auto radius=std::min({std::clamp<std::size_t>(k/12,4,64),k,powers.size()-1-k});
        double a=0,b=0; bool good=true;
        for(std::size_t j=3;j<=radius;++j){
            const double x=powers[k-j],y=powers[k+j];
            if(!std::isfinite(x)||!std::isfinite(y)||x<0||y<0){good=false;break;}
            // Divide before summing to avoid overflow on pathological inputs.
            a+=x/double(radius-2); b+=y/double(radius-2);
        }
        if(!good||!std::isfinite(a)||!std::isfinite(b))continue;
        const double prominence=center-db(std::max(a,b));
        if(prominence<s.minProminence) continue;
        Peak peak{hz,center-.25*(left-right)*offset,prominence,k};
        std::size_t pos=0;while(pos<out.count&&!stronger(peak,out.items[pos]))++pos;
        if(pos>=out.items.size())continue;
        if(out.count<out.items.size())++out.count;
        for(auto j=out.count-1;j>pos;--j)out.items[j]=out.items[j-1];
        out.items[pos]=peak;
    }
    return out;
}
struct Point {double x{},y{};};
struct Plot {double x{},y{},w{},h{},minHz=10.,maxHz=30000.,floor=-90.,ceiling=0.;};
inline bool valid(Plot p) noexcept {
    return std::isfinite(p.x)&&std::isfinite(p.y)&&std::isfinite(p.w)&&std::isfinite(p.h)&&p.w>0&&p.h>0&&
        std::isfinite(p.minHz)&&std::isfinite(p.maxHz)&&p.minHz>0&&p.maxHz>p.minHz&&
        std::isfinite(p.floor)&&std::isfinite(p.ceiling)&&p.ceiling>p.floor;
}
inline std::optional<Point> position(Plot p,Peak a) noexcept {
    if(!valid(p)||!std::isfinite(a.hz)||!std::isfinite(a.dbfs)||a.hz<p.minHz||a.hz>p.maxHz||a.dbfs<p.floor) return {};
    return Point{p.x+p.w*(std::log(a.hz)-std::log(p.minHz))/(std::log(p.maxHz)-std::log(p.minHz)),
        p.y+p.h*(1.-std::clamp((a.dbfs-p.floor)/(p.ceiling-p.floor),0.,1.))};
}
inline std::optional<Peak> nearest(const Peaks& peaks,Plot p,Point cursor,double radius=14.) noexcept {
    if(!valid(p)||!std::isfinite(cursor.x)||!std::isfinite(cursor.y)||!std::isfinite(radius)||radius<0||
       cursor.x<p.x||cursor.x>p.x+p.w||cursor.y<p.y||cursor.y>p.y+p.h)return {};
    std::optional<Peak> result;double best=radius;
    for(std::size_t i=0;i<std::min(peaks.count,peaks.items.size());++i) if(auto q=position(p,peaks.items[i])){
        const double dist=std::hypot(q->x-cursor.x,q->y-cursor.y);
        if(dist<=best&&(!result||dist<best)){best=dist;result=peaks.items[i];}
    }
    return result;
}
// Freeze only the chosen candidate, not the live analyzer. Incremental motion
// uses the EQ gain scale, NEVER spectrum dBFS. Preview only until real release.
struct Proposal {double hz{},gainDb{},q=4.;};
class Gesture {
public:
    bool begin(Peak p,Plot plot,Point origin) noexcept {
        cancel();if(!position(plot,p)||!std::isfinite(origin.x)||!std::isfinite(origin.y))return false;
        current={p.hz,0.,4.};last=anchor=origin;geometry=plot;active=true;return true;
    }
    bool move(Point p,bool fine=false,double gainSpanDb=60.) noexcept {
        if(!active||!std::isfinite(p.x)||!std::isfinite(p.y)||!std::isfinite(gainSpanDb)||gainSpanDb<=0.)return false;
        const double scale=fine?.1:1.;
        // Keep the grabbed frequency fixed for the initial version.
        if(!moved&&std::abs(p.y-anchor.y)<4.)return false;
        const double limit=std::min(gainSpanDb*.5,30.);
        moved=true;current.gainDb=std::clamp(current.gainDb-(p.y-last.y)*gainSpanDb/geometry.h*scale,-limit,limit);last=p;
        return true;
    }
    std::optional<Proposal> preview()const noexcept {return active&&moved?std::optional<Proposal>{current}:std::nullopt;}
    std::optional<Proposal> commit() noexcept {auto result=preview();cancel();if(result&&std::abs(result->gainDb)>=.1)return result;return {};}
    void cancel() noexcept {active=moved=false;}
    bool isActive()const noexcept{return active;}
private:
    bool active=false,moved=false;Point anchor{},last{};Plot geometry{};Proposal current{};
};
}
