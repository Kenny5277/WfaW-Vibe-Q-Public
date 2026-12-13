#include "EqEngine.h"
#include <complex>
#include <fstream>
#include <iostream>
#include <iomanip>
#include <vector>
#include <cstdlib>
using namespace wfaw::dsp;
constexpr double pi=std::numbers::pi_v<double>,fs=48000.;
void check(bool x){if(!x)std::abort();}
std::vector<double> render(unsigned interval,int scenario){
    EqTargets t;t.bands[0]={true,true,{FilterShape::bell,500.,12.,4.}};EqEngine e;check(e.prepare(fs,1,t,{20,10,10,interval}));std::vector<double> y(96000);
    // Periodic scheduled parameter events every 48 samples (1 ms); repeatable clock.
    for(unsigned i=0;i<y.size();++i){if(i%48==0){double time=i/fs;t.bands[0].spec.frequencyHz=1000.*std::exp2(std::sin(2*pi*5*time));if(scenario==1)t.bands[0].spec.gainDb=12*std::cos(2*pi*5*time);check(e.setTargets(t));}y[i]=.1*std::cos(2*pi*1000*i/fs);double* p[]{&y[i]};check(e.process(p,1,1));}return y;
}
int main(int argc,char** argv){std::cout<<std::setprecision(10);std::ofstream out(argc>1?argv[1]:"modulation.csv");out<<"scenario,interval,residual_db,sideband_max_error_dbc,peak_difference\n";
    for(int scenario=0;scenario<2;++scenario){auto ref=render(1,scenario);for(unsigned interval:{1,2,4,8,16,32}){auto a=render(interval,scenario);double energy=0,err=0,peak=0,side=0;for(unsigned i=48000;i<a.size();++i){energy+=ref[i]*ref[i];double d=a[i]-ref[i];err+=d*d;peak=std::max(peak,std::abs(d));}
        // DFT at carrier and +/- 40 multiples of 5 Hz over last second. Compare complex lines,
        // normalize to reference carrier. Sidebands include intended modulation; errors only.
        auto line=[](const auto& v,int f){std::complex<double> s=0;for(unsigned i=48000;i<96000;++i)s+=v[i]*std::polar(1.,-2*pi*f*i/fs);return s;};double carrier=std::abs(line(ref,1000));for(int k=-40;k<=40;++k)if(k!=0)side=std::max(side,std::abs(line(a,1000+5*k)-line(ref,1000+5*k))/carrier);
        double residual=err?10*std::log10(err/energy):-300,sideDb=side?20*std::log10(side):-300;out<<scenario<<','<<interval<<','<<residual<<','<<sideDb<<','<<peak<<'\n';std::cout<<scenario<<" interval="<<interval<<" residual_dB="<<residual<<" max_sideband_error_dBc="<<sideDb<<" peak_difference="<<peak<<'\n';if(interval==4)check(residual< -45);}
    }
}
