#pragma once
#include "GraphWorkspace.h"
#include "Paint.h"
#include "EqControls.h"
#include "SpectrumWorker.h"
#include "SaturationDiagnostic.h"

namespace wfaw::saturation_diagnostic {

// Steady-state magnitude of Extraction's prewarped, unity-centre band pass.
// Its colour and horizontal extent encode input weighting. Only Drive uses Y.
inline double extractionWeight(double hz, const saturation::Region& region, double rate)
{
    if (hz <= 0 || hz >= rate * .5) return 0.;
    const auto k = std::numbers::pi / rate;
    const auto ratio = std::tan(k * hz) / std::tan(k * std::min(double(region.frequency), rate * .45));
    return 1. / std::hypot(1., region.q * (ratio - 1. / ratio));
}

// Visual salience only. Leave the measured -3 dB ribbon and spectrum tint alone.
// Apply extra contrast below Q=1 to the low-level skirts, retaining a power
// component so a very broad filter still looks broad. Unity stays unity.
inline float cloudWeight(float magnitude, float q, float falloff)
{
    const auto power=magnitude*magnitude;
    const auto broad=std::clamp((1.f-q)/.75f,0.f,1.f);
    const auto amount=std::clamp((.35f+.5f*broad)*falloff,0.f,1.f);
    const auto focus=power*power;
    return power*((1.f-amount)+amount*focus);
}

class RegionGraph final : public juce::Component
{
    using Point = juce::Point<float>;
    Settings state;
    unsigned current{1}, dragging{}, palette{};
    bool wide{};
    float span() const { return wide ? 66.f : 36.f; }
    double rate{48000.};
    Point last;
    std::optional<Point> hoverPoint;

    juce::Rectangle<float> plot() const
    {
        return getLocalBounds().withTrimmedTop(26).withTrimmedLeft(48).withTrimmedRight(46).withTrimmedBottom(28).toFloat();
    }
    float x(double hz) const { return plot().getX() + float(ui::xNormalized(hz)) * plot().getWidth(); }
    float y(double db) const { return plot().getY() + std::min(1.f,float(30. - db) / span()) * plot().getHeight(); }
    double hzAt(float px) const { return ui::frequencyAt((px - plot().getX()) / plot().getWidth()); }
    unsigned hit(Point p) const
    {
        unsigned best{};
        float distance = 16.f;
        for (unsigned i=1; i<state.regions.size(); ++i)
        {
            if (!state.regions[i].enabled && i != current) continue;
            const auto d = centre(i).getDistanceFrom(p);
            if (d < distance || (d == distance && i == current)) { distance = d; best = i; }
        }
        return best;
    }
    static bool locked(const saturation::Region& b)
    {
        return saturation::airwindows(b.model) && b.tapeOptions.mapping >= tape::Mapping::anchorA;
    }

public:
    std::function<void(bool)> gesture;
    std::function<void(unsigned)> select;
    std::function<void(unsigned, float, float, bool)> moveNode;
    std::function<void(unsigned, float)> setWidth;

    RegionGraph() { setName("Saturation regions"); }
    Point centre(unsigned i) const
    {
        const auto& b = state.regions.at(i);
        return {x(b.frequency), y(b.driveDb)};
    }
    void update(const Settings& s, unsigned index, double fs)
    {
        if (fs < 1000.) fs = 48000.;
        if (s == state && current == index && rate == fs) return;
        state = s;
        current = index;
        rate = fs;
        repaint();
    }

    // Each tap has a single reader. Only the visible section owns a worker.
    ~RegionGraph() override { listen(nullptr); }
    void listen(Port* port)
    {
        if (source==port) return;
        worker.reset();
        if (source) source->workerClaim.store(false);
        source=nullptr;
        display.valid=false;
        if (port && !port->workerClaim.exchange(true))
        {
            source=port;
            try { worker=std::make_unique<analysis::SpectrumWorker>(port->saturationTap); }
            catch (...) { source=nullptr; port->workerClaim.store(false); }
        }
        repaint();
    }
    void traces(bool input, bool output)
    {
        showPre=input;
        showPost=output;
        repaint();
    }
    bool pull()
    {
        if (!worker) return false;
        const auto serial=display.serial;
        const auto valid=display.valid;
        if (worker->readLatest(display) && (valid!=display.valid || serial!=display.serial)) repaint();
        return display.valid;
    }

    void appearance(unsigned colour,bool full)
    {
        if (palette==colour && wide==full) return;
        palette=colour;
        wide=full;
        repaint();
    }
    juce::Colour ink(saturation::Model m) const { return palettes[palette].ink(m); }
    // Line tint is a selection overlay, independent of spectral level.
    juce::Colour tint(double hz,juce::Colour base) const
    {
        if (state.neutral) return base;
        for (auto i : order())
        {
            const auto& b=state.regions[i];
            if (!b.enabled || b.model==saturation::Model::neutral || b.mix<=0) continue;
            const auto w=float(extractionWeight(hz,b,rate));
            base=base.interpolatedWith(ink(b.model),w*w*(i==current ? .87f : .63f)*std::sqrt(b.mix));
        }
        return base;
    }

    void paint(juce::Graphics& g) override
    {
        const auto area=plot();
        if (area.isEmpty()) return;
        using Key = ui::VisualKey;
        const auto& style=ui::visualDesign(*this);
        g.setColour(ui::visualShade(juce::Colour(0xff101315),style.get(Key::background)));
        g.fillRoundedRectangle(getLocalBounds().toFloat(),9);
        g.setColour(ui::visualContrast(juce::Colour(0xff303137),style.ratio(Key::separator)));
        g.drawRoundedRectangle(getLocalBounds().toFloat().reduced(.5f),9,1);
        g.setColour(juce::Colour(0xff080a0b));
        g.fillRect(area);
        for (const auto i : order())
        {
            const auto& region=state.regions[i];
            if (state.neutral || !region.enabled || region.model==saturation::Model::neutral || region.mix<=0) continue;
            const auto colour=ink(region.model);
            juce::ColourGradient cloud(colour.withAlpha(0.f),area.getX(),0,
                                      colour.withAlpha(0.f),area.getRight(),0,false);
            constexpr int points=192;
            for (int n=1;n<points;++n)
            {
                const auto t=float(n)/float(points);
                const auto weight=float(extractionWeight(hzAt(area.getX()+t*area.getWidth()),region,rate));
                cloud.addColour(t,colour.withAlpha(style.ratio(Key::cloud)*region.mix
                    *cloudWeight(weight,region.q,style.ratio(Key::falloff))*(i==current ? 1.f : .76f)));
            }
            g.setGradientFill(cloud);
            g.fillRect(area);
        }
        const auto [lines,count]=ui::graph::frequencyGrid(area.getWidth());
        constexpr std::array colours{0xff626262u,0xff424242u,0xff282828u};
        for (std::size_t n=0;n<count;++n)
        {
            const auto line=lines[n];
            g.setColour(ui::visualContrast(juce::Colour(colours[std::size_t(line.level)]),style.ratio(Key::grid)));
            g.drawVerticalLine(juce::roundToInt(x(line.hz)),area.getY(),area.getBottom());
        }
        g.setColour(juce::Colour(0xffd4d4d9));
        g.setFont(ui::visualFont(*this,18.5f,Key::axisType,juce::Font::bold,20.f));
        for (const int hz : {10,20,50,100,200,500,1000,2000,5000,10000,20000})
            g.drawText(hz>=1000 ? juce::String(hz/1000)+"k" : juce::String(hz),
                       juce::roundToInt(x(hz))-18,getHeight()-24,36,20,juce::Justification::centred);
        g.setFont(ui::fitVisualText(g.getCurrentFont(),"Drive dB",90));
        g.drawText("Drive dB",48,4,94,19,juce::Justification::centredLeft);
        for (int db : {-36,-24,-12,-6,0,6,12,18,24,30})
        {
            if (wide ? (db==-6 || db==6 || db==18) : db < -6) continue;
            if (area.getHeight()<135 && db!=0 && db!=30 && db!=(wide ? -36 : -6)) continue;
            const int py=juce::roundToInt(y(db));
            g.setColour(ui::visualContrast(juce::Colour(db==0 ? 0xff5c5e65 : 0xff232427),style.ratio(Key::grid)));
            g.drawHorizontalLine(py,area.getX(),area.getRight());
            g.setColour(juce::Colour(0xffd4d4d9));
            g.drawText(juce::String(db),4,py-9,37,18,juce::Justification::centredRight);
        }
        g.setFont(ui::visualFont(*this,14.f,Key::axisType,juce::Font::bold,16.f));
        g.setFont(ui::fitVisualText(g.getCurrentFont(),"dBFS",39));
        g.drawText("dBFS",getWidth()-88,4,40,18,juce::Justification::centredRight);
        for (int db : {0,-30,-60,-90})
            g.drawText(juce::String(db),getWidth()-39,juce::roundToInt(area.getY()-area.getHeight()*db/90.f)-8,
                       35,16,juce::Justification::centredLeft);

        for (const auto i : order())
        {
            const auto& b=state.regions[i];
            if (!b.enabled) continue;
            const auto c=ink(b.model);
            const float cy=centre(i).y;
            const float level=state.neutral || b.model==saturation::Model::neutral ? 0.f :
                std::min(1.f,b.mix * style.ratio(Key::ribbon));
            if (!level) continue;
            for (int px=int(area.getX());px<=int(area.getRight());++px)
            {
                const float w=float(extractionWeight(hzAt(float(px)),b,rate));
                if (w<.035f) continue;
                g.setColour(c.withAlpha(.48f*w*w*level));
                g.drawVerticalLine(px,cy-4*w,cy+4*w);
                if (w>=.70710678f)
                {
                    g.setColour(c.withAlpha(level));
                    g.drawVerticalLine(px,cy-.8f,cy+.8f);
                }
            }
        }
        if (display.valid && source && display.stream==source->saturationTap.currentStream()
            && display.ticket==source->saturationTap.captureTicket())
        {
            if (showPre) spectrum(g,display.pre,false);
            if (showPost) spectrum(g,display.post,true);
        }
        const auto hover=hoverNode();
        for (const auto i : order())
        {
            const auto& b=state.regions[i];
            if (!b.enabled && i!=current) continue;
            const auto diameter=ui::nodeDiameter(style,i==current);
            auto numberFont=ui::visualFont(*this,12.f,Key::axisType,juce::Font::bold,std::min(13.f,diameter-1.f));
            numberFont.setHeight(std::min(numberFont.getHeight(),diameter-1.f));
            g.setFont(numberFont);
            const auto circle=juce::Rectangle<float>(diameter,diameter).withCentre(centre(i));
            const bool on=b.enabled && !state.neutral;
            g.setColour(juce::Colour(0xff101012));
            g.fillEllipse(circle.expanded(2));
            if (i==current)
            {
                g.setColour(ui::visualRing(style,ink(b.model)));
                g.drawEllipse(circle.expanded(float(style.get(Key::ringGap))),1.3f*style.ratio(Key::ring));
            }
            else if (i==hover)
            {
                g.setColour(ui::visualTextInk(ink(b.model)).withAlpha(.72f));
                g.drawEllipse(circle.expanded(3.f),1.2f);
            }
            g.setColour(ink(b.model));
            if (on) g.fillEllipse(circle); else g.drawEllipse(circle,1.8f);
            if (on) g.setColour(juce::Colour(0xff07090a));
            g.drawText(juce::String(i),circle.toNearestInt(),juce::Justification::centred);
        }
    }

private:
    Port* source{};
    std::unique_ptr<analysis::SpectrumWorker> worker;
    analysis::SpectrumWorker::Display display;
    bool showPre{true},showPost{};
    std::array<unsigned,8> order() const
    {
        std::array<unsigned,8> result{};
        unsigned at=0;
        for (unsigned i=1;i<=8;++i) if (i!=current) result[at++]=i;
        if (current) result.back()=current;
        return result;
    }
    void spectrum(juce::Graphics& g,const auto& powers,bool post)
    {
        const auto r=plot();
        juce::Path line;
        const auto neutral=juce::Colour(post ? 0xffc7c7cc : 0xff8a8a91);
        juce::ColourGradient colour(tint(10.,neutral),r.getX(),0,tint(30000.,neutral),r.getRight(),0,false);
        for (int dx=0;dx<=int(r.getWidth());++dx)
        {
            const float px=r.getX()+dx;
            const auto hz=hzAt(px);
            if (hz>display.rate*.5) break;
            const auto power=analysis::displayPower(powers,display.rate,hzAt(px-.5f),hzAt(px+.5f));
            const auto db=std::clamp(analysis::powerDb(power),-90.,0.);
            const float py=r.getBottom()-float((db+90.)/90.)*r.getHeight();
            if (dx==0) line.startNewSubPath(px,py);
            else line.lineTo(px,py);
            if (post && dx%4==0 && dx && dx<r.getWidth()) colour.addColour(dx/r.getWidth(),tint(hz,neutral));
        }
        if (!post || !showPre)
        {
            auto fill=line;
            const auto end=line.getCurrentPosition();
            fill.lineTo(end.x,r.getBottom());
            fill.lineTo(r.getX(),r.getBottom());
            fill.closeSubPath();
            g.setColour(juce::Colour(0xff9aa9b0).withAlpha(.105f));
            g.fillPath(fill);
        }
        if (post) g.setGradientFill(colour);
        else g.setColour(neutral);
        g.strokePath(line,juce::PathStrokeType(post ? 1.65f : 1.15f));
    }

public:
    void cancelDrag() { dragging=0; }
    void begin(Point p)
    {
        last = p;
        dragging = hit(p);
        if (dragging) { select(dragging); if (gesture) gesture(true); }
    }
    void drag(Point p, bool fine)
    {
        if (!dragging || plot().isEmpty()) return;
        const auto delta = (p-last)*(fine ? .1f : 1.f);
        last = p;
        const auto& b = state.regions[dragging];
        const float hz = std::clamp(float(hzAt(x(b.frequency)+delta.x)),20.f,20000.f);
        const float db = locked(b) ? b.driveDb : std::clamp(b.driveDb-span()*delta.y/plot().getHeight(),-36.f,30.f);
        moveNode(dragging,hz,db,false);
    }
    void widthAt(Point p, float steps, bool fine)
    {
        if (auto i = hit(p))
        {
            select(i);
            setWidth(i,std::clamp(state.regions[i].q * std::exp(steps*(fine?.025f:.12f)),.25f,16.f));
        }
    }
    void place(Point p)
    {
        if (gesture) gesture(false);
        if (!plot().contains(p)) return;
        if (const auto i = hit(p))
        {
            select(i);
            const auto& b = state.regions[i];
            moveNode(i,b.frequency,b.driveDb,true);
            return;
        }
        unsigned i = current ? current : 1;
        if (state.regions[i].enabled)
            for (i=1; i<state.regions.size() && state.regions[i].enabled; ++i) {}
        if (i>=state.regions.size()) return;
        select(i);
        const auto& b = state.regions[i];
        moveNode(i,std::clamp(float(hzAt(p.x)),20.f,20000.f),
                 locked(b) ? b.driveDb : 30.f-span()*(p.y-plot().getY())/plot().getHeight(),true);
    }
    unsigned hoverNode() const { return hoverPoint && !dragging ? hit(*hoverPoint) : 0u; }
    void visibilityChanged() override { if (!isVisible()) hoverPoint.reset(); }
    void mouseMove(const juce::MouseEvent& e) override
    {
        const auto previous=hoverPoint ? hit(*hoverPoint) : 0u;
        hoverPoint=e.position;
        if (previous!=hit(e.position)) repaint();
    }
    void mouseEnter(const juce::MouseEvent& e) override { mouseMove(e); }
    void mouseExit(const juce::MouseEvent&) override { hoverPoint.reset(); repaint(); }
    void mouseDown(const juce::MouseEvent& e) override { begin(e.position); repaint(); }
    void mouseUp(const juce::MouseEvent& e) override
    {
        dragging=0;
        if (gesture) gesture(false);
        if (getLocalBounds().contains(e.getPosition())) hoverPoint=e.position;
        else hoverPoint.reset();
        repaint();
    }
    void mouseDrag(const juce::MouseEvent& e) override { drag(e.position,e.mods.isShiftDown()); }
    void mouseDoubleClick(const juce::MouseEvent& e) override { place(e.position); }
    void mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& w) override
    {
        widthAt(e.position,10.f*w.deltaY,e.mods.isShiftDown());
    }
};
}
