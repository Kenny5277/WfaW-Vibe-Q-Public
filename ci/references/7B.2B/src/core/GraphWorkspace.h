#pragma once
#include "ResponsePlot.h"
#include "RoutedGraph.h"
#include <array>
#include <limits>
#include <span>
#include <cstdint>

// UI-only helpers. Consume a detached coherent target snapshot on the message
// thread. Never access a live EqEngine or write a host parameter here.
namespace wfaw::ui::graph {
inline constexpr std::uint32_t background=0xff000000, combined=0xfff1c751;
inline constexpr float bandFillOpacity=.25f;
// Slot-based identity, including after reload. Numbers supplement color.
inline constexpr std::array<std::uint32_t,24> bandColors{
    0xffff5a5f,0xfff3a43b,0xffefd84c,0xff79d84a,0xff39c7a6,0xff40a5ff,
    0xff6f76ff,0xffba63ff,0xffff6ad5,0xffff7f99,0xffff8860,0xff8ecf44,
    0xffe44545,0xffdb7938,0xffb3bf36,0xff38aa46,0xff31b7bb,0xff3679d6,
    0xff775ac6,0xffad4eb8,0xffd24b84,0xffb95c70,0xffcb7144,0xff649d43};
struct Point { double x{},y{}; };
struct Rect { double x{},y{},w{},h{}; double right() const {return x+w;} double bottom() const {return y+h;} };
inline bool usable(Rect r) noexcept {return std::isfinite(r.x)&&std::isfinite(r.y)&&std::isfinite(r.w)&&std::isfinite(r.h)&&r.w>0&&r.h>0;}
inline bool finite(Point p) noexcept {return std::isfinite(p.x)&&std::isfinite(p.y);}
inline bool contains(Rect r,Point p) noexcept {return p.x>=r.x&&p.x<=r.right()&&p.y>=r.y&&p.y<=r.bottom();}
inline bool cut(dsp::FilterShape s) noexcept {return s==dsp::FilterShape::lowCut||s==dsp::FilterShape::highCut;}
inline double nodeGain(const dsp::BandSpec& b) noexcept {
    return cut(b.shape)?-3.010299956639812:b.gainDb;
}
inline constexpr double offScaleInset = 23.0;
inline std::optional<Point> nodePosition(Rect r,const dsp::BandSpec& b,GainRange range=fullGainRange) noexcept {
    if(!usable(r)||!dsp::validSpec(b))return std::nullopt;
    const auto db = nodeGain(b);
    const auto inset = std::min(offScaleInset, r.h * 0.5);
    const auto y = std::clamp(r.y + r.h * yNormalized(db, range), r.y + inset, r.bottom() - inset);
    return Point{r.x+r.w*xNormalized(b.frequencyHz),y};
}
inline std::optional<dsp::BandSpec> newBell(Rect r,Point p,GainRange range=fullGainRange) noexcept {
    if(!usable(r)||!finite(p)||!contains(r,p))return std::nullopt;
    return dsp::BandSpec{dsp::FilterShape::bell,frequencyAt((p.x-r.x)/r.w),
        gainAtY((p.y-r.y)/r.h,range),1.};
}
// Relative travel follows the selected display scale in range. Beyond the
// visible range, retain the established full-domain sensitivity while pinned.
inline double gainDragFrom(double gain, double motion, GainRange range) noexcept
{
    if (motion == 0) return 0;
    const double edge = gainLimit(range);
    const double fullSpan = 2.0 * gainLimit(fullGainRange);
    const double centerSpan = 2.0 * edge;
    const double clipped = std::clamp(gain, -edge, edge);
    const double position = clipped / centerSpan + (gain - clipped) / fullSpan - motion;
    const double center = std::clamp(position, -.5, .5);
    return center * centerSpan + (position - center) * fullSpan - gain;
}

// Incremental movement; caller advances last pointer position on every event.
// Shift toggling does not jump back to the original gesture anchor.
inline std::optional<dsp::BandSpec> dragBy(Rect r,dsp::BandSpec b,Point delta,bool fine, GainRange range=fullGainRange) noexcept {
    if(!usable(r)||!finite(delta)||!dsp::validSpec(b))return std::nullopt;
    const double scale=fine?.1:1.;
    const double x=std::clamp(xNormalized(b.frequencyHz)+delta.x/r.w*scale,0.,1.);
    b.frequencyHz=std::clamp(frequencyAt(x),plotMinHz,plotMaxHz);
    if(!cut(b.shape))b.gainDb+=constrainGainDrag(gainDragFrom(b.gainDb,delta.y/r.h*scale,range),b.gainDb);
    return b;
}
inline std::optional<double> wheelQ(const dsp::BandSpec& b,double steps,bool fine) noexcept {
    if(!dsp::validSpec(b)||b.shape!=dsp::FilterShape::bell||!std::isfinite(steps))return std::nullopt;
    return std::clamp(std::exp(std::clamp(std::log(b.q)+steps*(fine?.025:.12),std::log(.1),std::log(24.))),.1,24.);
}
// Returns a valid panel rectangle or nullopt if no panel of this size fits.
// Prefer no overlap with selected handle, then avoid other handles, then proximity.
// UI supplies *measured* panel size and uses an inspector fallback if no space.
inline std::optional<Rect> placePanel(Rect area,Point selected,Point size,std::span<const Point> others={},double gap=16.,double handleRadius=12.) noexcept {
    if(!usable(area)||!finite(selected)||!finite(size)||size.x<=0||size.y<=0||size.x>area.w||size.y>area.h||!std::isfinite(gap)||!std::isfinite(handleRadius)||gap<0||handleRadius<0)return std::nullopt;
    const std::array<Point,8> candidates{{{selected.x+gap,selected.y+gap},{selected.x-size.x-gap,selected.y+gap},
        {selected.x+gap,selected.y-size.y-gap},{selected.x-size.x-gap,selected.y-size.y-gap},
        {selected.x-size.x*.5,selected.y+gap},{selected.x-size.x*.5,selected.y-size.y-gap},
        {selected.x+gap,selected.y-size.y*.5},{selected.x-size.x-gap,selected.y-size.y*.5}}};
    auto intersects=[&](Rect r,Point p){const auto dx=p.x-std::clamp(p.x,r.x,r.right()),dy=p.y-std::clamp(p.y,r.y,r.bottom());return dx*dx+dy*dy<handleRadius*handleRadius;};
    double best=std::numeric_limits<double>::infinity();std::optional<Rect> result;
    for(auto c:candidates){Rect r{std::clamp(c.x,area.x,area.right()-size.x),std::clamp(c.y,area.y,area.bottom()-size.y),size.x,size.y};
        if(intersects(r,selected))continue;
        double score=0.;for(auto p:others)if(finite(p)&&intersects(r,p))score+=1000000.;
        score+=std::hypot(r.x+r.w*.5-selected.x,r.y+r.h*.5-selected.y);
        if(score<best){best=score;result=r;}
    }return result;
}
inline constexpr std::size_t sampleCount=769+dsp::bandCount;
enum class GridLevel { major, secondary, minor };
struct GridLine { int hz; GridLevel level; };
inline auto frequencyGrid(double width, double minimumGap=11.0) noexcept
{
    std::array<GridLine,31> lines{};
    std::size_t count=0;
    for(int decade : {10,100,1000,10000})
        for(int digit=1; digit<=9 && digit*decade<=plotMaxHz; ++digit)
        {
            const int hz=digit*decade;
            const auto level=digit==1?GridLevel::major:digit==2||digit==5?GridLevel::secondary:GridLevel::minor;
            if(level==GridLevel::minor)
            {
                if(hz==plotMaxHz) continue;
                if(width*(xNormalized((digit+1)*decade)-xNormalized(hz))<minimumGap) continue;
            }
            lines[count++]={hz,level};
        }
    return std::pair{lines,count};
}
struct CurvePoint {double hz{},totalDb{};routing::ResponseViews views;std::array<double,dsp::bandCount> bandDb{};};
struct Curves {std::array<CurvePoint,sampleCount> points{};std::size_t count{};double maxHz{},peakAbsDb{};bool bypass{};};

// Compare only the applied transfer. Detector levels and sample timestamps
// can change without moving either combined curve.
inline bool sameAppliedResponse(const dsp::ResponseFrame& a, const dsp::ResponseFrame& b) noexcept
{
    if (a.fs != b.fs || a.channels != b.channels || a.wet != b.wet) return false;
    auto samePath = [](const dsp::FrozenPath& x, const dsp::FrozenPath& y)
    {
        if (x.dry || y.dry) return x.dry == y.dry;
        return x.raw.g == y.raw.g && x.raw.k == y.raw.k && x.raw.hp == y.raw.hp
            && x.raw.bp == y.raw.bp && x.raw.lp == y.raw.lp;
    };
    for (std::size_t i = 0; i < dsp::bandCount; ++i)
    {
        const auto& x = a.slots[i];
        const auto& y = b.slots[i];
        if (x.fading != y.fading || x.projection.ll != y.projection.ll
            || x.projection.lr != y.projection.lr || x.projection.rr != y.projection.rr
            || !samePath(x.a, y.a) || (x.fading && (x.mix != y.mix || !samePath(x.b, y.b))))
            return false;
    }
    return true;
}

inline std::optional<routing::ResponseViews> appliedViews(const dsp::ResponseFrame& frame, double hz) noexcept
{
    if (frame.channels == 1)
    {
        if (const auto h = frame.mono(hz))
        {
            const auto db = magnitudeDb(*h);
            return routing::ResponseViews{db, db, db, db, db};
        }
    }
    else if (const auto matrix = frame.matrix(hz))
        return routing::responseViews(*matrix);
    return std::nullopt;
}
// Each present slot has a solo target (disabled slots remain useful as dashed
// previews). Combined target excludes disabled slots, unity under global bypass.
// Design coefficients once per slot, never once per pixel. Exact center samples
// plus logarithmic grid; clip only when mapping to y, not in this data model.
inline std::optional<Curves> makeCurves(const dsp::EqTargets& t,double fs,unsigned channels=2) noexcept {
    if(!dsp::supportedSampleRate(fs)||(channels!=1&&channels!=2))return std::nullopt;
    std::array<std::optional<dsp::DesignedFilter>,dsp::bandCount> designs{};
    std::array<double,sampleCount> grid{};std::size_t n=0;
    Curves result;result.maxHz=std::min(plotMaxHz,fs*.5);result.bypass=t.bypass;
    constexpr std::size_t base=sampleCount-dsp::bandCount;
    for(std::size_t i=0;i<base;++i)grid[n++]=i==base-1?result.maxHz:plotMinHz*std::exp(std::log(result.maxHz/plotMinHz)*double(i)/double(base-1));
    const bool mixed = channels==2 && !t.bypass && std::any_of(t.bands.begin(),t.bands.end(),[](const auto& b){
        return dsp::active(b) && b.placement!=routing::Placement::stereo
            && (b.spec.gainDb!=0. || cut(b.spec.shape));
    });
    for(std::size_t i=0;i<t.bands.size();++i){const auto& b=t.bands[i];if(!dsp::validSpec(b.spec)||!routing::valid(b.placement))return std::nullopt;if(!b.present)continue;
        designs[i]=dsp::design(b.spec,fs);if(!designs[i])return std::nullopt;grid[n++]=designs[i]->effectiveFrequencyHz;}
    std::sort(grid.begin(),grid.begin()+n);n=std::size_t(std::unique(grid.begin(),grid.begin()+n)-grid.begin());
    for(std::size_t j=0;j<n;++j){auto& p=result.points[j];p.hz=grid[j];double sum=0.;bool zero=false;
        routing::Matrix cascade;
        for(std::size_t i=0;i<t.bands.size();++i){if(!designs[i])continue;auto h=dsp::response(designs[i]->coefficients,p.hz,fs);if(!h)return std::nullopt;
            const double mag=std::abs(*h);p.bandDb[i]=magnitudeDb(*h);
            const auto placement=t.bands[i].placement;
            if(!t.bypass&&t.bands[i].enabled&&(channels==2||routing::monoActive(placement))){
                if(mixed){
                    const auto stage=routing::matrix(placement,*h);if(!stage)return std::nullopt;
                    cascade=routing::multiply(*stage,cascade);
                }
                else if(mag==0.)zero=true;else sum+=20.*std::log10(mag);
            }}
        if(mixed){
            const auto views=routing::responseViews(cascade);if(!views)return std::nullopt;
            p.views=*views;p.totalDb=views->allDb;
        }else{
            p.totalDb=zero?-800.:std::max(-800.,sum);
            p.views={p.totalDb,p.totalDb,p.totalDb,p.totalDb,p.totalDb};
        }
        result.peakAbsDb=std::max(result.peakAbsDb,std::abs(p.totalDb));}
    result.count=n;return result;
}
} // namespace wfaw::ui::graph
