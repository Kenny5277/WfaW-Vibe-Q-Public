#include "SaturationBank.h"
#include <complex>
#include <fstream>
#include <iostream>
#include <memory>
#include <vector>

namespace {
using namespace wfaw::saturation;
constexpr unsigned N=4096;
constexpr double tau=2.*std::numbers::pi;
using Wave=std::vector<double>;
using Complex=std::complex<double>;
double db(double amplitude) { return 20.*std::log10(std::max(1.e-15,amplitude)); }

struct Spectrum
{
    double dc{}, sub{}, harmonic{}, off{}, nyquist{}, rms{}, peak{}, phase{};
};

Spectrum analyze(const Wave& data,unsigned tone,unsigned subLimit)
{
    std::vector<Complex> x(N);
    Spectrum result;
    for (unsigned i=0,j=0;i<N;++i)
    {
        x[j]=data[i]/N;
        result.peak=std::max(result.peak,std::abs(data[i]));
        result.rms+=data[i]*data[i]/N;
        unsigned bit=N/2;
        while (bit && (j&bit)) { j^=bit; bit>>=1; }
        j^=bit;
    }
    for (unsigned width=2;width<=N;width*=2)
        for (unsigned k=0;k<width/2;++k)
        {
            const auto rotation=std::polar(1.,-tau*k/width);
            for (unsigned i=k;i<N;i+=width)
            {
                const auto a=x[i], b=x[i+width/2]*rotation;
                x[i]=a+b; x[i+width/2]=a-b;
            }
        }
    result.dc=std::abs(x[0]);
    result.nyquist=std::abs(x[N/2]);
    result.phase=std::arg(x[tone]);
    for (unsigned i=1;i<N/2;++i)
    {
        const double power=2.*std::norm(x[i]);
        if (i<subLimit) result.sub+=power;
        if (i%tone==0) result.harmonic+=power;
        else result.off+=power;
    }
    result.rms=std::sqrt(result.rms);
    result.sub=std::sqrt(result.sub);
    result.harmonic=std::sqrt(result.harmonic);
    result.off=std::sqrt(result.off);
    return result;
}

enum class Input { tone, pair, chord, burst, pluck, envelope };
struct Case { double hz; float q,drive; double amplitude; Input kind; bool global; };
constexpr Case cases[]{
    {110,.71f,6,.25,Input::tone,false}, {110,12,30,1.,Input::tone,false},
    {1000,1,12,.5,Input::tone,false}, {1000,12,24,.75,Input::tone,false},
    {6400,.71f,12,.5,Input::tone,false}, {6400,10,30,1.,Input::tone,false},
    {16000,1,30,1.,Input::tone,false}, {6400,.71f,12,.5,Input::tone,true},
    {1000,12,24,.8,Input::pair,false}, {4000,.71f,18,.8,Input::chord,false},
    {90,1,30,1.,Input::burst,true}, {1100,2,12,.7,Input::pluck,true},
    {3200,10,24,.9,Input::envelope,false}, {250,1,24,.9,Input::envelope,true},
    {1000,1,6,.5,Input::tone,true}, {1000,1,12,.5,Input::tone,true},
    {1000,1,30,.5,Input::tone,true}
};
double sample(const Case& c,unsigned bin,unsigned n)
{
    const double t=tau*(n%N)/N;
    const auto primary=std::sin(bin*t);
    switch (c.kind)
    {
        case Input::tone: return primary;
        case Input::pair: return .5*(primary+std::sin((bin+5)*t));
        case Input::chord: return .4*primary+.35*std::sin((bin*5/4)*t)+.25*std::sin((bin*3/2)*t);
        case Input::burst: return (n>=2*N && n<2*N+N/4) ? primary : 0.;
        case Input::pluck: return (.6*primary+.26*std::sin(2*bin*t)+.14*std::sin(3*bin*t))*std::exp(-t);
        case Input::envelope: return primary*(.5+.5*std::sin(t));
    }
    return 0.;
}

bool measure(std::ostream& log,Model m,double fs,const Case& c)
{
    const auto bin=unsigned(std::round(c.hz*N/fs))|1u;
    const auto centre=c.global ? 100. : (bin*fs/N)*(c.q>2 ? 1.025 : .85);
    const auto sub=unsigned(std::ceil((c.global ? 30. : centre*.5)*N/fs));
    auto bank=std::make_unique<Bank<float>>();
    std::array<Wave,6> wave;
    double convergence{};
    for (int l=5;l>=0;--l)
    {
        const unsigned level=unsigned(l);
        Settings s;
        s.level=level;
        auto& r=s.regions[c.global ? 0 : 1];
        r={float(centre),c.q,c.drive,1,m,wfaw::routing::Placement::stereo,true};
        r.tapeOptions.architecture=wfaw::tape::Architecture::optimized;
        bank->prepare(fs,s);
        auto& y=wave[level];
        y.resize(N);
        Wave residual(N),diff(N);
        for (unsigned n=0;n<3*N+latency;++n)
        {
            const auto x=float(c.amplitude*sample(c,bin,n));
            const auto v=bank->tick({x,0.f},1,true)[0];
            if (!std::isfinite(v)) return false;
            if (n<2*N+latency) continue;
            const unsigned i=n-(2*N+latency);
            y[i]=v;
            residual[i]=v-double(float(c.amplitude*sample(c,bin,n-latency)));
            diff[i]=y[i]-wave.back()[i];
        }
        const auto all=analyze(y,bin,sub), delta=analyze(diff,bin,sub), colour=analyze(residual,bin,sub);
        if (level==4) convergence=delta.rms;
        const bool single=c.kind==Input::tone;
        log<<unsigned(m)<<','<<fs<<','<<(1u<<level)<<','<<c.global<<','<<centre<<','<<c.q<<','<<c.drive
           <<','<<c.amplitude<<','<<int(c.kind)<<','<<bin<<','<<db(all.peak)<<','<<db(all.dc)<<','
           <<db(colour.sub)<<','<<db(colour.rms)<<','<<db(delta.rms)<<',';
        if (single) log<<db(all.harmonic)<<','<<db(all.off)<<','<<db(delta.off)<<','<<all.phase;
        else log<<"NA,NA,NA,NA";
        log<<','<<db(all.nyquist)<<','<<(level==5 ? "design" : convergence>1.e-5 ? "unresolved" : "screened")<<'\n';
        if (aggressive(m))
        {
            if (c.kind==Input::tone && c.hz==1000 && c.global && colour.rms<1.e-5) return false;
            // Gate gross DC and subsonic faults. Musical suitability and
            // rows dominated by wanted modulation still require review.
            if (single && c.hz>=1000 && all.dc>.005) return false;
            if (c.kind==Input::envelope && colour.sub>(c.global ? .05 : .02)) return false;
            if (c.kind==Input::burst)
            {
                double tail{};
                for (unsigned i=0;i<unsigned(fs*.2);++i)
                {
                    const auto v=bank->tick({},1,true)[0];
                    if (!std::isfinite(v)) return false;
                    if (i>unsigned(fs*.18)) tail=std::max(tail,std::abs(double(v)));
                }
                if (tail>1.e-5) return false;
            }
        }
    }
    return bool(log);
}

// Direct control experiment at the processing rate. Compare the same
// nonlinear chain before/after even filtering, including its linear companion.
bool split(std::ostream& log)
{
    for (double rate : {44100.,48000.,96000.}) for (unsigned factor : {2u,4u,8u,16u})
    {
        const double fs=rate*factor;
        Distortion d;
        d.reset(fs);
        FuzzStage single;
        DcBlock reference;
        double previous{},prior{},plain{},filtered{};
        Complex low{},treated{};
        const unsigned period=unsigned(rate/10)*factor;
        const double g=Distortion::cutoff(1000.,fs);
        for (unsigned i=0;i<3*period;++i)
        {
            const double phase=tau*(i%period)/period;
            const double x=2.*std::sin(200.*phase)*(.55+.45*std::cos(3.*phase));
            const auto v=4.*reference.tick(.5*(previous+x),d.pole);
            plain=(single.tick(previous,x,d.pole)-.5*(prior+v))/8.;
            filtered=d.fuzz(x*.5,2.,g);
            prior=v; previous=x;
            if (i>=2*period)
            {
                const auto phasor=std::polar(2./period,-3.*phase);
                low+=phasor*plain;
                treated+=phasor*filtered;
            }
        }
        log<<rate<<','<<factor<<','<<db(std::abs(low))<<','<<db(std::abs(treated))<<'\n';
        if (!(std::abs(treated)<.1*std::abs(low))) return false;
    }
    return true;
}
}

int main()
{
    std::ofstream log("quality.csv"), ab("even-split.csv");
    ab<<"rate,factor,plain_30Hz_dBFS,filtered_30Hz_dBFS\n";
    if (!split(ab) || !ab.flush()) return 1;
    log<<"model,rate,factor,global,centre,q,drive,peak_in,signal,bin,peak_db,dc_db,sub_residual_db,colour_rms_db,"
          "error32_db,harmonics_db,off_db,off_error32_db,phase_rad,nyquist_db,reference\n";
    for (auto m : {Model::tape8,Model::tape9,Model::symmetric,Model::rect,Model::fuzz})
        for (double fs : {44100.,48000.,96000.}) for (const auto& c : cases)
            if (!measure(log,m,fs,c))
            {
                std::cerr<<"Quality failure "<<int(m)<<' '<<fs<<' '<<c.hz<<' '<<int(c.kind)<<'\n';
                return 2;
            }
    std::cout<<"1530 complete bank screens and 12 paired sub-band tests\n";
    return log.flush() ? 0 : 3;
}
