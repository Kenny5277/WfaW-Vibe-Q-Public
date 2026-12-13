// Standalone measurement host. Share the C3A state and activation checks.
#include "ScreenHost.h"
#include <chrono>
#include <complex>
#include <fstream>
#include <iomanip>

namespace {
constexpr int N = 2048;
constexpr double tau = 6.283185307179586;
constexpr Model models[]{Model::tape8, Model::tape9, Model::symmetric};
const char* names[]{"T8","T9","tanh","mixed","dry"};

void measure(Host& host, const char* path, std::ofstream& out, int mode, int count,
             unsigned level, int rate, int bin, int driveDb, int rep)
{
    Preferences prefs;
    prefs.settings.level = level;
    for (int j=0; j<count; ++j)
        prefs.settings.regions.at(j) = {float(180 << (j%7)), 1.2f, float(driveDb), 1.f,
            models[mode==3 ? j%3 : mode], j==2 ? Placement::mid : Placement::stereo, true};
    auto p = host.open(path);
    if (!p) throw std::runtime_error("scan");
    release(*p);
    if (!restore(*p,prefs) || !prepare<float>(*p,rate,2)) throw std::runtime_error("setup");
    const int frames = rate==48000 ? 128 : 64;
    juce::AudioBuffer<float> audio(2,frames);
    juce::MidiBuffer midi;
    std::vector<double> times;
    times.reserve(1000);
    std::array<double,N> y{};
    int misses=0;
    const int warm=N*12/frames;
    using Clock=std::chrono::steady_clock;
    for (int b=-warm; b<(bin ? N/frames : 1000); ++b)
    {
        for (int i=0;i<frames;++i)
        {
            const double t=tau*(((b+warm)*frames+i)%N)/N;
            for (int c=0;c<2;++c)
                audio.setSample(c,i,float(bin ? .4*std::sin(bin*t) :
                    .18*std::sin(5*t)+.12*std::sin(16*t+c)+.08*std::sin(77*t)
                    +.06*std::sin(187*t+c)+.04*std::sin(517*t)));
        }
        auto start=Clock::now();
        p->processBlock(audio,midi);
        const double us=std::chrono::duration<double,std::micro>(Clock::now()-start).count();
        if (b>=0 && !bin) { times.push_back(us); misses+=us>1e6*frames/rate; }
        for (int i=0;i<frames;++i)
        {
            for (int c=0;c<2;++c)
                if (!std::isfinite(audio.getSample(c,i))) throw std::runtime_error("nonfinite");
            if (bin && b>=0) y[b*frames+i]=audio.getSample(0,i);
        }
    }
    release(*p);
    out<<names[mode]<<','<<count<<','<<(1u<<level)<<','<<rate<<','<<bin<<','<<driveDb<<','<<rep;
    if (bin)
    {
        for (int h : {0,1,3,5,7,9,11,13,23,25})
        {
            std::complex<double> z{};
            for(int i=0;i<N;++i) z+=y[i]*std::polar(1.,-tau*bin*h*(i-138)/N);
            z*= (h ? 2. : 1.)/N;
            out<<','<<std::abs(z)<<','<<std::arg(z);
        }
    }
    else
    {
        std::sort(times.begin(),times.end());
        for(int i : {499,949,989,999}) out<<','<<times[i];
        out<<','<<misses;
    }
    out<<std::endl;
}
}
int main(int argc,char** argv)
{
    if(argc!=2) return 1;
    juce::ScopedJuceInitialiser_GUI gui;
    Host host;
    std::ofstream s("out/spectrum.csv"), t("out/time.csv");
    s<<std::setprecision(10)<<"mode,n,x,rate,k,dB,rep,dc,p0,h1,p1,h3,p3,h5,p5,h7,p7,h9,p9,h11,p11,h13,p13,h23,p23,h25,p25\n";
    t<<"mode,n,x,rate,k,dB,rep,median_us,p95,p99,max,miss\n";
    for(unsigned l : {1u,2u,3u})
        for(int m : {0,1,2})
            for(int d : {12,24})
                for(int k : {701}) measure(host,argv[1],s,m,1,l,48000,k,d,0);
    for(int r : {1,2,3})
        for(unsigned l : {3u,2u,1u})
        {
            for(int m : {4,3}) measure(host,argv[1],t,m,m==4?0:m==3?3:1,l,48000,0,12,r);
            if(l==2) for(int m : {2,1,0}) measure(host,argv[1],t,m,1,l,48000,0,12,r);
        }
    return s && t ? 0 : 2;
}
