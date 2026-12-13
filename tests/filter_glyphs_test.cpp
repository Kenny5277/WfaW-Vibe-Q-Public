#include "FilterGlyphs.h"
#include <iostream>
#include <limits>
#include <cstdlib>
using namespace wfaw::ui::glyph;
void check(bool v,const char* s){if(!v){std::cerr<<s<<'\n';std::exit(1);}}
int main(){
 for(double w:{45.,80.,115.,240.,600.}) for(double h:{19.,30.,60.}){
  const auto r=fit({20,30,w,h});
  check(r.w==36&&r.h==18,"fixed size");
  check(r.x+r.w/2==20+w/2&&r.y+r.h/2==30+h/2,"centered");
 }
 for(double w:{1.,8.,12.,32.}) for(double h:{1.,5.,12.}){
  auto r=fit({0,0,w,h});check(r.w<=w+1e-10&&r.h<=h+1e-10&&r.w>0&&r.h>0,"small bounds");
  check(std::abs(r.w/r.h-2)<1e-12,"aspect ratio");
 }
 auto inside=[](Point p){return p.x>=0&&p.x<=36&&p.y>=0&&p.y<=18;};
 for(unsigned i=0;i<5;++i){auto p=get(static_cast<Shape>(i));check(p&&p->count>=3&&p->count<=5,"path count");check(p->segments[0].op==Op::move,"move first");
  for(std::size_t k=0;k<p->count;++k){const auto& s=p->segments[k];check(inside(s.a),"point inside");if(s.op==Op::cubic)check(inside(s.b)&&inside(s.c),"cubic inside");}
 }
 check(get(static_cast<Shape>(5))==nullptr,"invalid shape");
 check(fit({0,0,0,10}).w==0,"zero");check(fit({0,0,std::numeric_limits<double>::quiet_NaN(),10}).w==0,"nan");
 auto p=map({18,9},fit({0,0,80,40}));check(p.x==40&&p.y==20,"center mapped");
 std::cout<<"Filter glyph geometry: PASS (15 fixed-size, 12 small-bound cases, 5 paths, invalid input and mapping)\n";
}
