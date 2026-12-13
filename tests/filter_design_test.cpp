#include "FilterDesign.h"
#include <array>
#include <bit>
#include <complex>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <limits>
#include <string_view>
using namespace wfaw::dsp;
using C=std::complex<long double>;
static void check(bool yes, std::string_view message) {
    if (!yes) { std::cerr<<"FAIL: "<<message<<'\n'; std::exit(1); }
}
static long double db(long double a) { return 20*std::log10(a); }
// Independent oracle: evaluate analog response at the prewarped probe,
// without computing or using any digital coefficients. Use reciprocal
// frequency for high ratios to avoid large powers; exact DC/Nyquist limits.
static C oracle(BandSpec b,double fs,double f) {
    const long double A=std::pow(10.L,static_cast<long double>(b.gainDb)/40.L);
    const auto g=A*A;
    if (f==0) {
        if (b.shape==FilterShape::lowShelf) return g;
        if (b.shape==FilterShape::lowCut) return 0.L;
        return 1.L;
    }
    if (f==fs/2) {
        if (b.shape==FilterShape::highShelf) return g;
        if (b.shape==FilterShape::highCut) return 0.L;
        return 1.L;
    }
    const auto pi=std::numbers::pi_v<long double>;
    const long double fc=std::min(static_cast<long double>(b.frequencyHz),0.49L*fs);
    const long double u=std::tan(pi*f/fs)/std::tan(pi*fc/fs);
    const C j{0,u};
    const long double v=1-u*u, beta=std::sqrt(2*A);
    switch(b.shape) {
        case FilterShape::bell: return (v+j*(A/b.q))/(v+j/(A*b.q));
        case FilterShape::lowShelf: return A*(C{A-u*u,0}+beta*j)/(C{1-A*u*u,0}+beta*j);
        case FilterShape::highShelf: return A*(C{1-A*u*u,0}+beta*j)/(C{A-u*u,0}+beta*j);
        case FilterShape::lowCut: return -u*u/(v+std::numbers::sqrt2_v<long double>*j);
        case FilterShape::highCut: return 1.L/(v+std::numbers::sqrt2_v<long double>*j);
    }
    std::abort();
}
struct Metrics {long double mag=0,phase=0,complexError=0,anchor=0,reciprocal=0,qError=0,pole=0,streamMag=0,streamPhase=0,floatMag=0,floatPhase=0; std::size_t designs=0, probes=0, streams=0,floatStreams=0,qEdges=0;};
static void compare(C actual,C expected,Metrics& m,bool stream=false) {
    const auto err=std::abs(actual-expected); m.complexError=std::max(m.complexError,err);
    if (std::abs(expected)>=0.001L) {
        const auto mag=std::abs(db(std::abs(actual)/std::abs(expected)));
        const auto phase=std::abs(std::arg(actual/expected))*180/std::numbers::pi_v<long double>;
        if(stream){m.streamMag=std::max(m.streamMag,mag);m.streamPhase=std::max(m.streamPhase,phase);}
        else {m.mag=std::max(m.mag,mag);m.phase=std::max(m.phase,phase);}
        check(mag<=0.02L && phase<=0.2L,"magnitude/phase budget");
    } else check(err<=1e-7L,"deep-null absolute error");
}
static C actual(BiquadCoefficients c,double f,double fs) {
    auto h=response(c,f,fs); check(h.has_value(),"valid response"); return {h->real(),h->imag()};
}
static void streamTest(BiquadCoefficients c,BandSpec spec,double fs,double f,Metrics& m) {
    // Test-only transposed direct-form II. Measure steady-state output via
    // two independent quadrature drives, avoiding FFT-bin/phase ambiguity.
    const double w=2*std::numbers::pi_v<double>*f/fs;
    const C disc=std::sqrt(C{c.a1*c.a1-4*c.a2,0});
    const auto r=std::max(std::abs((-static_cast<long double>(c.a1)+disc)/2.L),std::abs((-static_cast<long double>(c.a1)-disc)/2.L));
    // 10^-18 pole decay; extra 1024 samples. This is a conservative heuristic
    // for the selected fixtures, not a proof for arbitrary repeated poles.
    const int settle=static_cast<int>(std::ceil(std::log(1e-18L)/std::log(std::max(r,0.00001L))))+1024;
    const auto process=[&](bool imag,bool floatHost){double s1=0,s2=0,y=0;for(int i=0;i<=settle;++i){
        const double a=w*(i-settle); const double source=imag?std::sin(a):std::cos(a); const double x=floatHost?static_cast<double>(static_cast<float>(source)):source;
        y=c.b0*x+s1; s1=c.b1*x-c.a1*y+s2; s2=c.b2*x-c.a2*y;
        check(std::isfinite(y),"finite streamed output");
    }return floatHost?static_cast<double>(static_cast<float>(y)):y;};
    const auto ref=oracle(spec,fs,f);
    compare(C{process(false,false),process(true,false)},ref,m,true); ++m.streams;
    Metrics fm; compare(C{process(false,true),process(true,true)},ref,fm,true);
    m.floatMag=std::max(m.floatMag,fm.streamMag);m.floatPhase=std::max(m.floatPhase,fm.streamPhase);++m.floatStreams;
}
int main(){
    Metrics m;
    constexpr std::array rates{8000.,44100.,48000.,88200.,96000.,176400.,192000.,384000.};
    constexpr std::array freqs{10.,20.,80.,100.,350.,1000.,3000.,8000.,16000.,22000.,30000.};
    constexpr std::array gains{-30.,-18.,-6.,-0.1,0.,0.1,6.,18.,30.};
    constexpr std::array qs{0.1,0.25,0.7071067811865476,1.,2.,8.,24.};
    for(double fs:rates) for(int shape=0;shape<5;++shape) for(double f:freqs) for(double g:gains) for(double q:qs){
        BandSpec b{static_cast<FilterShape>(shape),f,g,q}; auto d=design(b,fs); check(d.has_value(),"valid design"); ++m.designs;
        check(d->effectiveFrequencyHz==std::min(f,0.49*fs),"effective frequency");
        auto c=d->coefficients;
        const C disc=std::sqrt(C{static_cast<long double>(c.a1)*c.a1-4.L*c.a2,0});
        auto r=std::max(std::abs((-static_cast<long double>(c.a1)+disc)/2.L),std::abs((-static_cast<long double>(c.a1)-disc)/2.L));
        check(r<1,"pole radius"); m.pole=std::max(m.pole,r);
        check(c.isIdentity()==(shape<=2 && g==0),"canonical identity");
        const auto fc=d->effectiveFrequencyHz;
        const auto expectedAnchor=shape==0?g:shape<=2?g/2:-10*std::log10(2.0);
        const auto ae=std::abs(db(std::abs(actual(c,fc,fs)))-expectedAnchor); m.anchor=std::max(m.anchor,ae); check(ae<=0.01,"center/cutoff anchor");
        for(double probe:{0.,1.,10.,20.,100.,1000.,fc*0.5,fc, std::min(fc*2,fs*0.5),fs*0.1,fs*0.25,fs*0.49,fs*0.499999,fs*0.5}){
            compare(actual(c,probe,fs),oracle(b,fs,probe),m); ++m.probes;
        }
        if(shape<=2){auto inv=b;inv.gainDb=-g; auto e=design(inv,fs); check(e.has_value(),"reciprocal design"); for(double p:{0.,fc*0.5,fc,fs*0.49,fs*0.5}) {auto er=std::abs(actual(c,p,fs)*actual(e->coefficients,p,fs)-1.L);m.reciprocal=std::max(m.reciprocal,er);check(er<1e-6,"reciprocal boost/cut");}}
        if(shape==0 && std::abs(g)>=0.1){
            // Half-dB-gain edges solve |1-u^2|=u/Q. Stable positive roots.
            const long double t=1/(2*static_cast<long double>(q)), hi=std::sqrt(1+t*t)+t, lo=1/hi;
            const auto pi=std::numbers::pi_v<long double>, k=std::tan(pi*fc/fs);
            for(int edge=0;edge<2;++edge){
                const double ref=static_cast<double>(fs/pi*std::atan(k*(edge?hi:lo)));
                double l=edge?fc:0.,h=edge?fs/2:fc;
                for(int i=0;i<60;++i){const double mid=(l+h)/2;const auto v=db(std::abs(actual(c,mid,fs)))/g; if(edge?(v>0.5L):(v<0.5L))l=mid;else h=mid;}
                const auto err=std::abs((l+h)/2-ref)/ref; m.qError=std::max(m.qError,static_cast<long double>(err));check(err<=0.001,"Q edge");++m.qEdges;
            }
        }
    }
    for(double fs: {44100.,48000.,192000.}) for(int s=0;s<5;++s) for(double fc:{100.,1000.,16000.}) for(double g:{-18.,18.}) {
        BandSpec b{static_cast<FilterShape>(s),fc,g,2.};auto c=design(b,fs)->coefficients;
        for(double p:{fc/2,fc,std::min(fc*2,fs*0.49)})streamTest(c,b,fs,p,m);
    }
    for(double g:{-30.,30.}) { BandSpec b{FilterShape::bell,10.,g,24.}; auto c=design(b,44100)->coefficients; streamTest(c,b,44100,10.,m); }
    for(auto shape:{FilterShape::lowShelf,FilterShape::highShelf,FilterShape::lowCut,FilterShape::highCut}) {
        BandSpec b{shape,10.,30.,1.};streamTest(design(b,192000)->coefficients,b,192000,10.,m);
        b.frequencyHz=30000.;streamTest(design(b,44100)->coefficients,b,44100,0.49*44100,m);
    }
    for(double f:{-1.,9.99,30001.,std::numeric_limits<double>::infinity(),std::numeric_limits<double>::quiet_NaN()}){BandSpec b; b.frequencyHz=f;check(!design(b,48000),"invalid frequency");}
    for(double fs:{0.,7999.,384001.,std::numeric_limits<double>::quiet_NaN()})check(!design({},fs),"invalid rate");
    for(double g:{-31.,31.,std::numeric_limits<double>::infinity()}){BandSpec b;b.gainDb=g;check(!design(b,48000),"invalid gain");}
    for(double q:{0.,24.1,std::numeric_limits<double>::quiet_NaN()}){BandSpec b;b.q=q;check(!design(b,48000),"invalid Q");}
    BandSpec b;b.shape=static_cast<FilterShape>(255);check(!design(b,48000),"invalid shape");
    check(!response({},24001,48000),"invalid probe");check(!response({1,0,0,-2,1},100,48000),"unstable coefficient rejection");
    std::cout<<std::setprecision(12)<<"designs="<<m.designs<<"\nprobes="<<m.probes<<"\nQ_edges="<<m.qEdges<<"\nstream_tests="<<m.streams<<"\nmax_magnitude_dB="<<m.mag<<"\nmax_phase_deg="<<m.phase<<"\nmax_abs_complex_error="<<m.complexError<<"\nmax_anchor_dB="<<m.anchor<<"\nmax_reciprocal_complex_error="<<m.reciprocal<<"\nmax_Q_relative_error="<<m.qError<<"\nmax_pole_radius="<<m.pole<<"\nmax_stream_magnitude_dB="<<m.streamMag<<"\nmax_stream_phase_deg="<<m.streamPhase<<"\nfloat_stream_tests="<<m.floatStreams<<"\nmax_float_stream_magnitude_dB="<<m.floatMag<<"\nmax_float_stream_phase_deg="<<m.floatPhase<<"\nPASS\n";
}
