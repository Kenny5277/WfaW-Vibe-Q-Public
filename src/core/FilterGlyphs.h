#pragma once
#include <array>
#include <algorithm>
#include <cstddef>
#include <cmath>

// UI geometry only. No JUCE dependency, DSP, state or host parameters.
namespace wfaw::ui::glyph {
struct Point { double x{}, y{}; };
struct Rect { double x{}, y{}, w{}, h{}; };
enum class Shape : unsigned { bell, lowShelf, highShelf, lowCut, highCut };
enum class Op { move, line, cubic };
struct Segment { Op op{}; Point a{}, b{}, c{}; };
struct Path { std::array<Segment, 5> segments{}; std::size_t count{}; };
constexpr Segment move(double x,double y) { return {Op::move,{x,y},{},{}}; }
constexpr Segment line(double x,double y) { return {Op::line,{x,y},{},{}}; }
constexpr Segment cubic(double x1,double y1,double x2,double y2,double x3,double y3) { return {Op::cubic,{x1,y1},{x2,y2},{x3,y3}}; }
// Original abstract symbols on a fixed 36 x 18 logical-pixel canvas.
// A low/high cut is steeper than a shelf and has no low-side horizontal shelf.
inline constexpr std::array<Path,5> paths{{
    {{{move(1,14),line(8,14),cubic(13,14,12,3,18,3),cubic(24,3,23,14,28,14),line(35,14)}},5},
    {{{move(1,4),line(9,4),cubic(17,4,19,14,27,14),line(35,14),{}}},4},
    {{{move(1,14),line(9,14),cubic(17,14,19,4,27,4),line(35,4),{}}},4},
    {{{move(5,17),cubic(9,12,12,4,22,4),line(35,4),{}, {}}},3},
    {{{move(1,4),line(14,4),cubic(24,4,27,12,31,17),{}, {}}},3}
}};
inline constexpr const Path* get(Shape s) noexcept { auto i=static_cast<unsigned>(s); return i<paths.size()?&paths[i]:nullptr; }
// Fixed logical dimensions at normal/expanded editor sizes; shrink only to fit.
// Let the native host apply OS DPI scaling, not editor window width.
inline Rect fit(Rect r,double maxW=36,double maxH=18) noexcept {
    if (!std::isfinite(r.x)||!std::isfinite(r.y)||!std::isfinite(r.w)||!std::isfinite(r.h)||
        !std::isfinite(maxW)||!std::isfinite(maxH)||r.w<=0||r.h<=0||maxW<=0||maxH<=0) return {};
    const auto scale=std::min({1.,r.w/36.,r.h/18.,maxW/36.,maxH/18.});
    return {r.x+(r.w-36*scale)/2,r.y+(r.h-18*scale)/2,36*scale,18*scale};
}
inline Point map(Point p,Rect r) noexcept {return {r.x+p.x*r.w/36.,r.y+p.y*r.h/18.};}
}
