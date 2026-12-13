#pragma once
#include "EqEngine.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <optional>

// UI-only mathematical target response. Never reads the audio-owned EqEngine.
namespace wfaw::ui {
inline constexpr double plotMinHz=10., plotMaxHz=30000., plotMinDb=-30., plotMaxDb=30.;
enum class GainRange { db3 = 3, db6 = 6, db12 = 12, db18 = 18, db30 = 30 };
inline constexpr auto defaultGainRange = GainRange::db12;
inline constexpr auto fullGainRange = GainRange::db30;
inline constexpr std::array gainRanges{GainRange::db3, GainRange::db6, GainRange::db12,
                                        GainRange::db18, GainRange::db30};

constexpr int gainLimit(GainRange range) noexcept { return static_cast<int>(range); }

constexpr std::array<int, 7> gainTicks(GainRange range) noexcept
{
    const auto edge = gainLimit(range);
    const auto step = edge / 3;
    return {-edge, -2 * step, -step, 0, step, 2 * step, edge};
}

// Ignore the last few float bits introduced by host normalized/physical conversion.
constexpr int offScaleDirection(double db, GainRange range) noexcept
{
    const auto edge = gainLimit(range) + 1.0e-5;
    return db > edge ? 1 : db < -edge ? -1 : 0;
}

constexpr double constrainGainDrag(double delta, double db) noexcept
{
    return std::clamp(delta, std::min(0.0, plotMinDb - db), std::max(0.0, plotMaxDb - db));
}
inline constexpr std::size_t basePoints=385;
struct PlotPoint { double hz{}, combinedDb{}, selectedDb{}; };
struct PlotData {
    std::array<PlotPoint,basePoints+dsp::bandCount> points{};
    std::size_t count=0;
    double sampleRate=0, maxHz=0, selectedEffectiveHz=0;
    bool selectedPresent=false, selectedEnabled=false, bypass=false;
};
inline double xNormalized(double hz) noexcept {
    return std::log(std::clamp(hz,plotMinHz,plotMaxHz)/plotMinHz)/std::log(plotMaxHz/plotMinHz);
}
inline double frequencyAt(double x) noexcept {
    return plotMinHz*std::exp(std::clamp(x,0.,1.)*std::log(plotMaxHz/plotMinHz));
}
inline double gainYUnclipped(double db, GainRange range) noexcept
{
    const double edge = gainLimit(range);
    return (edge - db) / (2 * edge);
}
inline double yNormalized(double db, GainRange range = fullGainRange) noexcept
{
    return std::clamp(gainYUnclipped(db, range), 0.0, 1.0);
}
inline double gainAtY(double y, GainRange range) noexcept
{
    const double edge = gainLimit(range);
    return edge - std::clamp(y, 0.0, 1.0) * (2 * edge);
}
inline double gainDragDelta(double normalisedMotion, GainRange range) noexcept
{
    return -normalisedMotion * (2 * gainLimit(range));
}
inline double magnitudeDb(std::complex<double> z) noexcept {
    // Bound display values only, never the actual audio or filter gains.
    return 20*std::log10(std::max(1e-40,std::abs(z)));
}
inline bool sameTargets(const dsp::EqTargets& a,const dsp::EqTargets& b) noexcept {
    return a.bypass==b.bypass && std::equal(a.bands.begin(),a.bands.end(),b.bands.begin(),dsp::sameTarget);
}
inline bool sameStaticTargets(const dsp::EqTargets& a,const dsp::EqTargets& b) noexcept {
    return a.bypass==b.bypass && std::equal(a.bands.begin(),a.bands.end(),b.bands.begin(),dsp::sameStaticBand);
}
inline std::optional<PlotData> makePlot(const dsp::EqTargets& t,double fs,std::size_t selected) noexcept {
    if(!dsp::supportedSampleRate(fs)||selected>=dsp::bandCount)return std::nullopt;
    for(const auto& b:t.bands) if(!dsp::validSpec(b.spec))return std::nullopt;
    PlotData p; p.sampleRate=fs;p.maxHz=std::min(plotMaxHz,fs*.5);p.bypass=t.bypass;
    const auto& chosen=t.bands[selected];p.selectedPresent=chosen.present;p.selectedEnabled=chosen.enabled;
    p.selectedEffectiveHz=std::min(chosen.spec.frequencyHz,.49*fs);
    // Include the exact band centers so even a very narrow bell is sampled at its peak.
    std::array<double,basePoints+dsp::bandCount> grid{};std::size_t n=0;
    for(std::size_t i=0;i<basePoints;++i)
        grid[n++]=i==basePoints-1?p.maxHz:plotMinHz*std::exp(std::log(p.maxHz/plotMinHz)*double(i)/double(basePoints-1));
    for(const auto& b:t.bands) if(b.present)grid[n++]=std::min(b.spec.frequencyHz,.49*fs);
    std::sort(grid.begin(),grid.begin()+n);n=std::size_t(std::unique(grid.begin(),grid.begin()+n)-grid.begin());
    dsp::EqTargets solo{}; solo.bands[selected]=chosen;
    // A disabled band's curve is a selected-band preview, not part of the combined response.
    solo.bands[selected].enabled=true;
    for(std::size_t i=0;i<n;++i){
        const auto total=dsp::EqEngine::targetResponse(t,grid[i],fs);
        const auto single=dsp::EqEngine::targetResponse(solo,grid[i],fs);
        if(!total||!single)return std::nullopt;
        p.points[i]={grid[i],magnitudeDb(*total),magnitudeDb(*single)};
    }
    p.count=n;return p;
}
} // namespace wfaw::ui
