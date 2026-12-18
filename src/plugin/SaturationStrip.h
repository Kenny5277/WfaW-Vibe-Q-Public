#pragma once
#include "Paint.h"
#include "EqControls.h"

namespace wfaw::saturation_diagnostic {

using Model=saturation::Model;
using Region=saturation::Region;
using Mutation=std::function<void(Region&)>;

class Quiet : public juce::TextButton
{
public:
    using TextButton::TextButton;
    juce::Colour accent{0xffffffff};
    bool caption{};
    bool underline{}, dot{}, activation{}, pigment{}, algorithm{}, flat{}, framed{}, muted{};
    int caret{};
    ui::VisualKey fontRole{ui::VisualKey::toolbarType};
    void paintButton(juce::Graphics& g,bool over,bool pressed) override
    {
        const auto rect=getLocalBounds().toFloat();
        const auto& style = ui::visualDesign(*this);
        using Key = ui::VisualKey;
        const bool active=getToggleState();
        if (caption && getWidth()<40)
        {
            g.setColour(accent.withAlpha(over || active ? 1.f : .45f));
            g.fillEllipse(rect.withSizeKeepingCentre(5.f,5.f));
            return;
        }
        if (activation)
        {
            ui::paintActivation(g,*this,accent,over || pressed);
            return;
        }
        if (pigment)
        {
            const auto diameter=std::max(5.f,std::min(float(style.get(Key::swatch)),std::min(rect.getWidth(),rect.getHeight())-6.f));
            const auto disc=rect.withSizeKeepingCentre(diameter,diameter);
            const auto hover=over || pressed || hasKeyboardFocus(false);
            g.setColour(accent.withAlpha(hover ? 1.f : muted ? .42f : active ? 1.f : .75f));
            g.fillEllipse(disc);
            if (active || hover)
            {
                g.setColour(active ? juce::Colour(0xffffefcb) : accent.brighter(.3f));
                g.drawEllipse(disc.expanded(2.f),active ? 1.4f : 1.f);
            }
            return;
        }
        if (framed && !over && !pressed && !active)
        {
            g.setColour(juce::Colour(0xff202024));
            g.fillRoundedRectangle(rect.reduced(1),5);
            g.setColour(juce::Colour(0xff45454b));
            g.drawRoundedRectangle(rect.reduced(1),5,1.f);
        }
        if ((!flat && (over || pressed)) || hasKeyboardFocus(false) || (algorithm && active)
            || (framed && active))
        {
            g.setColour(algorithm && active ? accent.withAlpha(.14f) : juce::Colour(pressed ? 0xff404045 : 0xff252529));
            g.fillRoundedRectangle(rect.reduced(1),5);
        }
        g.setColour(isEnabled() ? (active || over ? accent : juce::Colour(0xffacacb4)) : juce::Colour(0xff55555c));
        if (dot)
        {
            const auto radius=std::min(7.f*style.ratio(Key::dot),.42f*std::min(rect.getWidth(),rect.getHeight()));
            const auto centre=rect.getCentre();
            juce::Path power;
            power.addCentredArc(centre.x,centre.y,radius,radius,0.f,.65f,juce::MathConstants<float>::twoPi-.65f,true);
            power.startNewSubPath(centre.x,centre.y-radius-1.f);
            power.lineTo(centre.x,centre.y);
            g.setColour(over ? juce::Colours::white : accent);
            g.strokePath(power,juce::PathStrokeType(1.6f));
            return;
        }
        if (caret)
        {
            auto centre=rect.getCentre();
            const auto scale=style.ratio(Key::caret);
            juce::Path path;
            if (std::abs(caret)==1)
            {
                path.startNewSubPath(centre.x-(4)*scale,centre.y-(2*float(caret))*scale);
                path.lineTo(centre.x,centre.y+(2*float(caret))*scale);
                path.lineTo(centre.x+(4)*scale,centre.y-(2*float(caret))*scale);
            }
            else
            {
                const auto direction=float(caret)/2.f;
                path.startNewSubPath(centre.x-(2*direction)*scale,centre.y-(4)*scale);
                path.lineTo(centre.x+(2*direction)*scale,centre.y);
                path.lineTo(centre.x-(2*direction)*scale,centre.y+(4)*scale);
            }
            g.strokePath(path,juce::PathStrokeType(1.5f,juce::PathStrokeType::curved,juce::PathStrokeType::rounded));
            return;
        }
        if (algorithm)
            g.setColour(muted ? accent : ui::visualTextInk(
                active ? accent : accent.interpolatedWith(juce::Colour(0xff77777c),.25f), active ? 5.5 : 4.5));
        if (flat && !dot) g.setColour(accent);
        g.setFont(ui::visualFont(*this,15.5f,fontRole,juce::Font::bold,float(getHeight()-2)));
#if WFAW_DESIGN_LAB
        g.setFont(ui::fitVisualText(g.getCurrentFont(),getButtonText(),getWidth()-3));
        g.drawFittedText(getButtonText(),getLocalBounds().reduced(1,0),juce::Justification::centred,1,.55f);
#else
        g.drawText(getButtonText(),getLocalBounds(),juce::Justification::centred,true);
#endif
        if (active && underline)
            g.fillRoundedRectangle(rect.getX()+5,rect.getBottom()-2,rect.getWidth()-10,2,1);
    }
    void colour(juce::Colour next)
    {
        if (accent!=next) { accent=next; repaint(); }
    }
};

inline void models(juce::ComboBox& menu)
{
    const juce::StringArray labels{"Neutral","Tanh","Biased tanh","Loaded plate","Frequency tape",
                                   "Dynamic tape","High-rate tape","Tape 8","Tape 9","RECT","FUZZ"};
    for (auto id : {8,9,2,10,11,1,3,4,5,6,7})
    {
        if (id==1) menu.addSeparator();
        if (id==3) menu.addSectionHeading("Historical");
        menu.addItem(labels[id-1],id);
    }
    menu.setJustificationType(juce::Justification::centred);
    for (auto id : {juce::ComboBox::backgroundColourId,juce::ComboBox::outlineColourId,
                    juce::ComboBox::focusedOutlineColourId})
        menu.setColour(id,juce::Colours::transparentBlack);
}

inline constexpr std::array musicalModels{Model::tape8,Model::tape9,Model::symmetric,Model::rect,Model::fuzz};
inline constexpr std::array musicalNames{"Tape 8","Tape 9","Tanh","RECT","FUZZ"};
static_assert(musicalModels.size()==musicalNames.size());

class BarLook final : public juce::LookAndFeel_V4
{
    void drawLinearSlider(juce::Graphics& g,int x,int y,int width,int height,float position,
                          float,float,juce::Slider::SliderStyle,juce::Slider& slider) override
    {
        const auto thickness = float(ui::visualDesign(slider).get(ui::VisualKey::slider));
        const auto bar=juce::Rectangle<float>(float(x),float(y),float(width),float(height))
                           .withSizeKeepingCentre(float(width),std::min(thickness,float(height)));
        g.setColour(juce::Colour(0xff363638));
        g.fillRoundedRectangle(bar,2.f);
        g.setColour(slider.findColour(juce::Slider::trackColourId));
        g.fillRoundedRectangle(bar.withWidth(std::clamp(position-bar.getX(),0.f,bar.getWidth())),2.f);
    }
    int getSliderThumbRadius(juce::Slider&) override { return 0; }

    juce::Label* createSliderTextBox(juce::Slider& slider) override
    {
        auto* label = juce::LookAndFeel_V4::createSliderTextBox(slider);
        text = label;
        return label;
    }

public:
    void updateFont(const juce::Component& slider, ui::VisualKey role)
    {
        const auto& style=ui::visualDesign(slider);
        if (style.get(role)==0 && style.get(ui::VisualKey::face)==0 &&
            style.get(ui::VisualKey::typeScale)==100 && style.get(ui::VisualKey::weight)==0)
        {
            if (auto* label=text.getComponent())
                label->setFont(juce::Font(juce::FontOptions(15.f)));
        }
        else if (auto* label=text.getComponent())
            label->setFont(ui::fitVisualText(ui::visualFont(slider,15.f,role,juce::Font::plain,18.f),"100%",39));
    }

private:
    juce::Component::SafePointer<juce::Label> text;
};

class MixBar final : public juce::Slider
{
    BarLook look;
    bool inDrag{}, discarded{};
public:
    void startMixDrag() { inDrag=true; discarded=false; }
    void endMixDrag() { inDrag=discarded=false; }
    void cancelMixDrag() { discarded=inDrag; }
    bool acceptsMix() const { return !discarded; }
    ui::VisualKey fontRole{ui::VisualKey::valueType};
    void updateVisualFont() { look.updateFont(*this,fontRole); }
    explicit MixBar(bool inlineValue=false)
    {
        setLookAndFeel(&look);
        setSliderStyle(juce::Slider::LinearHorizontal);
        setTextBoxStyle(inlineValue ? juce::Slider::TextBoxRight : juce::Slider::NoTextBox,true,51,20);
        setColour(juce::Slider::textBoxOutlineColourId,juce::Colours::transparentBlack);
        setColour(juce::Slider::textBoxBackgroundColourId,juce::Colours::transparentBlack);
        textFromValueFunction=[](double value){return juce::String(juce::roundToInt(value))+"%";};
    }
    ~MixBar() override { setLookAndFeel(nullptr); }
};

class Strip final : public juce::Component
{
public:
    Quiet enable,number,route;
    std::array<Quiet,musicalModels.size()> swatches;
    juce::ComboBox compact;
    ui::NumericField hz{ui::NumericField::Kind::frequency},drive,q{ui::NumericField::Kind::q};
    MixBar mix;
    juce::Label percent;
    std::function<void(unsigned)> choose;
    std::function<void(unsigned,Mutation)> edit;
    std::function<void(bool)> gesture;
    unsigned index{};
    bool numericDrag{};
    void cancelEdits()
    {
        numericDrag=false;
        for (auto* field : {&hz,&drive,&q}) field->cancelGesture();
        mix.cancelMixDrag();
    }
    bool selected{},active{};
    juce::Colour accent{0xffffffff};

    Strip()
    {
        for (auto* c : std::initializer_list<juce::Component*>{&enable,&number,&route,&hz,&drive,&q,&mix,&percent})
            addAndMakeVisible(*c);
        models(compact);
        compact.setName("Global saturation model");
        compact.onChange=[this]
        {
            if (const int id=compact.getSelectedId())
            {
                choose(index);
                edit(index,[id](Region& r){r.model=Model(id-1);});
            }
        };
        addChildComponent(compact);
        enable.activation=true;
        number.fontRole=route.fontRole=ui::VisualKey::panelType;
        enable.setTooltip("Enable or disable processor");
        enable.onClick=[this]
        {
            edit(index,[](Region& r){r.enabled=!r.enabled;});
        };
        number.caption=true;
        number.setTooltip("Select this panel without enabling processing");
        number.onClick=[this]{choose(index);};
        route.setTooltip("Stereo / Left / Right / Mid / Side");
        route.onClick=[this]
        {
            choose(index);
            edit(index,[](Region& r){r.placement=routing::Placement((unsigned(r.placement)+1)%5);});
        };
        for (unsigned i=0;i<swatches.size();++i)
        {
            auto& button=swatches[i];
            button.algorithm=true;
            button.fontRole=ui::VisualKey::panelType;
            button.setButtonText(musicalNames[i]);
            button.setTooltip(musicalNames[i]);
            button.setName(musicalNames[i]);
            button.onClick=[this,i]
            {
                choose(index);
                edit(index,[i](Region& r){r.model=musicalModels[i];});
            };
            addAndMakeVisible(button);
        }
        drive.allowSaturationDrive();
        const auto bind=[this](ui::NumericField& field,float Region::*member,double lo,double hi,double home)
        {
            field.useInspectorStyle();
            field.onSelect=[this]{choose(index);};
            field.onBegin=[this]{numericDrag=true;gesture(true);};
            field.onEnd=field.onCancelDrag=[this]{numericDrag=false;gesture(false);};
            field.readDefault=[home]{return home;};
            field.onValue=[this,member,lo,hi](double value,bool continuous)
            {
                if (continuous && !numericDrag) return;
                edit(index,[=](Region& r){r.*member=float(std::clamp(value,lo,hi));});
            };
            field.makeTextCommit=[this,member,lo,hi]() -> std::function<void(double)>
            {
                const auto slot=index;
                return [this,slot,member,lo,hi](double value)
                {
                    edit(slot,[=](Region& r){r.*member=float(std::clamp(value,lo,hi));});
                };
            };
        };
        bind(hz,&Region::frequency,20,20000,100);
        bind(drive,&Region::driveDb,-36,30,12);
        bind(q,&Region::q,.25,16,2);
        hz.setName("Frequency"); drive.setName("Drive"); q.setName("Q"); mix.setName("Mix");
        mix.setRange(0,100,.1);
        mix.onDragStart=[this]{mix.startMixDrag(); choose(index); gesture(true);};
        mix.onDragEnd=[this]{mix.endMixDrag(); gesture(false);};
        mix.onValueChange=[this]{if (mix.acceptsMix()) edit(index,[this](Region& r){r.mix=float(mix.getValue()*.01);});};
        percent.setJustificationType(juce::Justification::centred);
        percent.setFont(juce::Font(ui::sansFont(15.f)));
        percent.setInterceptsMouseClicks(false,false);
    }

    void update(unsigned slot,const Region& r,const Palette& palette,bool focus)
    {
        const auto ink=palette.ink(r.model);
        compact.setSelectedId(int(r.model)+1,juce::dontSendNotification);
        compact.setColour(juce::ComboBox::textColourId,ui::visualTextInk(ink,5.5));
        if (index!=slot) { index=slot; resized(); }
        if (accent!=ink || active!=r.enabled || selected!=focus)
        {
            accent=ink; active=r.enabled; selected=focus;
            repaint();
        }
        const auto label=r.enabled ? ink : juce::Colour(0xff989fa5);
        const auto textInk=r.enabled ? ui::visualTextInk(ink,5.5) : label;
        enable.colour(ink);
        number.colour(textInk);
        route.colour(textInk);
        number.flat=route.flat=true;
        for (auto* field : {&hz,&drive,&q}) field->setAccent(textInk);
        mix.setColour(juce::Slider::trackColourId,label);
        percent.setColour(juce::Label::textColourId,textInk);
        for (unsigned i=0;i<swatches.size();++i)
        {
            swatches[i].pigment=true;
            swatches[i].muted=!r.enabled;
            swatches[i].colour(palette.ink(musicalModels[i]));
            swatches[i].setToggleState(r.model==musicalModels[i],juce::dontSendNotification);
        }
        enable.setToggleState(r.enabled,juce::dontSendNotification);
        enable.setButtonText(slot ? juce::String(slot).paddedLeft('0',2) : "GLOBAL");
        number.setButtonText(slot ? compact.getText() : juce::String("Full range"));
        number.setTitle("Select "+getName()+", "+compact.getText());
        number.setTooltip(number.getTitle());
        number.setToggleState(focus,juce::dontSendNotification);
        constexpr const char* labels[]{"ST","L","R","M","S"};
        route.setButtonText(labels[unsigned(r.placement)]);
        hz.setValue(r.frequency); drive.setValue(r.driveDb); q.setValue(r.q);
        drive.setEnabled(!saturation::airwindows(r.model) || r.tapeOptions.mapping<tape::Mapping::anchorA);
        if (!mix.isMouseButtonDown()) mix.setValue(100.*r.mix,juce::dontSendNotification);
        percent.setText(mix.getTextFromValue(mix.getValue()),juce::dontSendNotification);
    }

    void resized() override
    {
        using Key = ui::VisualKey;
        const auto& style = ui::visualDesign(*this);
        const auto padding = style.get(Key::padding);
        const int sidePadding=index ? std::min(3+padding,std::max(1,(getWidth()-78)/2)) : 3+padding;
        auto body=getLocalBounds().reduced(sidePadding,2+padding);
        if (!index) body=body.reduced(std::min(style.get(Key::globalGap),std::max(0,(body.getWidth()-150)/2)),0);
        auto head=body.removeFromTop(30);
        route.setVisible(index!=0);
        if (index) route.setBounds(head.removeFromRight(std::min(28,head.getWidth()/3)));
        enable.setBounds(head.removeFromLeft(index ? std::min(42,head.getWidth()-12) : 84));
        number.setBounds(head);
        auto modelRow=body.removeFromTop(24).withSizeKeepingCentre(std::min(body.getWidth(),125),24);
        int remaining=int(swatches.size());
        for (auto& swatch : swatches)
            swatch.setBounds(modelRow.removeFromLeft(modelRow.getWidth()/remaining--));
        compact.setVisible(!index);
        hz.setVisible(index!=0); q.setVisible(index!=0);
        const auto row = ui::visualPanelRow(style);
        const auto extra = style.get(Key::panelHeight);
        body.removeFromTop(extra/2);
        hz.setBounds(body.removeFromTop(row));
        compact.setBounds(hz.getBounds());
        drive.setBounds(body.removeFromTop(row));
        q.setBounds(body.removeFromTop(row));
        mix.setBounds(body.removeFromTop(14).withSizeKeepingCentre(std::max(0,std::min(body.getWidth()-8,index ? 135 : 200)),14));
        percent.setBounds(body.removeFromTop(18));
        percent.setFont(ui::visualFont(*this,15.f,Key::valueType,juce::Font::bold,17.f));
        for (auto* field : {&hz,&drive,&q}) field->updateVisualFont();
    }

    void paint(juce::Graphics& g) override
    {
        ui::paintPanel(g,getLocalBounds(),ui::visualDesign(*this),accent,active,selected);
    }
    void mouseDown(const juce::MouseEvent&) override { choose(index); }
};
}
