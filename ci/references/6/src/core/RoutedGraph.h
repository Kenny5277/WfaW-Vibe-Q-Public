#pragma once
#include "StereoRouting.h"
namespace wfaw::routing {
// UI-side reference responses. NOT an input-dependent live measurement.
struct ResponseViews {double allDb{},leftDb{},rightDb{},midDb{},sideDb{};};
inline std::optional<ResponseViews> responseViews(const Matrix& t) noexcept {
    const Matrix u{rootHalf,rootHalf,rootHalf,-rootHalf};
    const auto m=multiply(multiply(u,t),u);
    const double l=std::norm(t.ll)+std::norm(t.rl),r=std::norm(t.lr)+std::norm(t.rr);
    const double mid=std::norm(m.ll)+std::norm(m.rl),side=std::norm(m.lr)+std::norm(m.rr);
    if(!std::isfinite(l+r)||!std::isfinite(mid+side))return std::nullopt;
    auto db=[](double p){return 10.*std::log10(std::max(p,1e-30));};
    return ResponseViews{db((l+r)*.5),db(l),db(r),db(mid),db(side)};
}
}
