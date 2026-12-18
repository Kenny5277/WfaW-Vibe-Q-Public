#pragma once
#include "SaturationPresets.h"
#include "RegionGraph.h"
#include "SaturationStrip.h"
#include "DesignLab.h"

namespace wfaw::saturation_diagnostic {

class Editor final : public juce::AudioProcessorEditor, private juce::Timer
#if WFAW_DESIGN_LAB
    , public ui::VisualDesignHost
#endif
{
    using Key = ui::VisualKey;
    static constexpr auto silent=juce::dontSendNotification;
    static constexpr auto choices=musicalModels;
    juce::AudioProcessor& owner;
    std::unique_ptr<juce::AudioProcessorEditor> eq;
    ui::EqEditor& equalizer;
    Port& port;
    std::atomic<unsigned>& active;
    juce::UndoManager history;
    // At most one full-state action, isolated from edits tied to a specific restore revision.
    std::unique_ptr<juce::UndoManager> boundary;
    juce::MemoryBlock expectedState;
    bool restoring{};
    Appearance look;
    juce::TooltipWindow tips{this,500};
    RegionGraph graph;
    std::array<Strip,9> strips;
    juce::Label brand,buildLabel,version,masterLabel,held,outputLabel,pending,details,info,qualityLabel,regionLabel,mixLabel;
    Quiet eqTab{"EQ"},satTab{"SAT"},eqOff,satOff,copy{"Copy"},paste{"Paste"},undo{"Undo"},redo{"Redo"};
    Quiet advanced{"Advanced"},match{"Match"},range{"Full"},focused{"Focused"},fold,collapse;
    ui::VisualToggle pre{"Pre"},post{"Post"},comp{"Gain Compensation"};
    MixBar master{true},regionMix{true};
    std::array<Quiet,6> factors;
    std::array<Quiet,palettes.size()> swatches;
    std::array<Quiet,choices.size()> modelsRow;
    juce::ComboBox architecture,mapping,preset,bulk,model;
    unsigned selected{1},ticks{};
    bool onEq{},group{},first{},expanded{},folded=Appearance::read("folded.txt")==1,
         collapsed=Appearance::read("collapsed.txt")==1;
    int layoutMask{-1};
    int feedback{};
#if WFAW_DESIGN_LAB
    ui::VisualDesign design;
    Quiet labButton{"Design Lab"};
    ui::DesignLab lab;
    bool labOpen{}, designDirty{};
    int enlargedBy{}, storeTicks{};
#endif

    struct Edit final : juce::UndoableAction
    {
        Editor& editor;
        Port& target;
        Settings before,after;
        Edit(Editor& e,const Settings& a,const Settings& b):editor(e),target(e.port),before(a),after(b){}
        bool perform() override { return apply(before,after); }
        bool undo() override { return apply(after,before); }
        bool apply(const Settings& from,const Settings& to)
        {
            bool success=false;
            target.edit([&](auto& s)
            {
                if (s==from) { s=to; success=true; }
            });
            if (success) editor.notify();
            return success;
        }
        juce::UndoableAction* createCoalescedAction(juce::UndoableAction* other) override
        {
            auto* next=dynamic_cast<Edit*>(other);
            if (next && &next->target==&target && next->before==after)
                return new Edit(editor,before,next->after);
            return nullptr;
        }
    };
    void notify()
    {
        owner.updateHostDisplay(juce::AudioProcessorListener::ChangeDetails{}.withNonParameterStateChanged(true));
    }
    void gesture(bool start) { group=first=start; }
    void modify(auto action)
    {
        const bool dragging=group;
        if (restoring || !equalizer.syncHistory() || (dragging && !group)) return;
        const auto old=port.saved().settings;
        auto next=old;
        action(next);
        if (!next.valid() || next==old) return;
        if (!group || first)
        {
            equalizer.finishPendingWheel();
            history.beginNewTransaction("Saturation");
        }
        first=false;
        history.perform(new Edit(*this,old,next));
        refresh();
    }
    void region(unsigned i,const Mutation& action)
    {
        modify([&](auto& s){action(s.regions[i]);});
    }
    void choose(unsigned i)
    {
        selected=i;
        refresh();
    }
    void message(const juce::String& text)
    {
        feedback=35;
        version.setVisible(true);
        buildLabel.setVisible(false);
        version.setText(text,silent);
    }
    void restored()
    {
        // Called synchronously on the message thread for every observed revision change,
        // including a host recall with identical bytes. Never carry ordinary edits across it.
        history.clearUndoHistory();
        boundary.reset();
        expectedState.reset();
        gesture(false);
        graph.cancelDrag();
        master.cancelMixDrag();
        regionMix.cancelMixDrag();
        for (auto& strip : strips) strip.cancelEdits();
        undo.setEnabled(false);
        redo.setEnabled(false);
    }
    bool fullState(auto operation, bool replay=false)
    {
        if (restoring || !equalizer.prepareHistory()) return false;
        const auto revision=equalizer.syncHistory();
        if (!revision) return false;
        juce::ScopedValueSetter<bool> guard(restoring,true);
        // Keep the action alive locally while restored() invalidates both histories.
        auto action=replay ? std::move(boundary) : std::make_unique<juce::UndoManager>();
        if (!action) return false;
        if (replay)
        {
            juce::MemoryBlock live;
            owner.getStateInformation(live);
            if (live!=expectedState || equalizer.syncHistory()!=revision)
            {
                message("State changed");
                return false;
            }
        }
        if (!operation(*action)) return false;
        const auto after=equalizer.syncHistory();
        if (!after || *after!=*revision+1)
            return !replay && after==revision && !action->canUndo(); // identical settings
        juce::MemoryBlock applied;
        owner.getStateInformation(applied);
        if (!applied.getSize() || equalizer.syncHistory()!=after) return false;
        expectedState=std::move(applied);
        boundary=std::move(action);
        equalizer.refreshHistoryView();
        return true;
    }
    void pruneRedo()
    {
        // A new edit after undoing the full restore starts a different branch.
        if (boundary && boundary->canRedo() && (history.canUndo() || history.canRedo()))
            boundary.reset();
    }
    void navigation(bool forward)
    {
        if (restoring || !equalizer.prepareHistory()) return;
        gesture(false);
        pruneRedo();
        if (forward ? history.canRedo() : history.canUndo())
        {
            if (forward) history.redo();
            else history.undo();
        }
        else if (boundary && (forward ? boundary->canRedo() : boundary->canUndo()))
            fullState([forward](auto& step){ return forward ? step.redo() : step.undo(); },true);
        equalizer.refreshHistoryView();
        refresh();
    }
#if WFAW_DESIGN_LAB
    void applyVisualDesign(const ui::VisualDesign& next, bool persist)
    {
        design = next;
        look.palette = unsigned(design.get(Key::palette));
        lab.showDesign(design);
        layoutMask = -1;
        resized();
        equalizer.resized();
        for (auto& strip : strips) strip.resized();
        refresh();
        repaint();
        if (persist) { designDirty = true; storeTicks = 12; }
    }

    void saveVisualDesign()
    {
        if (!designDirty) return;
        designDirty = false;
        if (!ui::writeVisualPreference(ui::designPreferenceFile(), design))
            lab.report("Unable to save the visual preference");
    }

    void setLabOpen(bool show)
    {
        if (labOpen == show) return;
        labOpen = show;
        lab.setVisible(show);
        labButton.setToggleState(show, silent);
        if (show)
        {
            lab.toFront(false);
            if (const auto* display = juce::Desktop::getInstance().getDisplays().getDisplayForRect(getScreenBounds()))
            {
                const auto right = display->userBounds.getRight();
                if (right - float(getScreenBounds().getRight()) >= ui::DesignLab::width)
                {
                    const auto previousWidth = getWidth();
                    setSize(previousWidth + ui::DesignLab::width, getHeight());
                    enlargedBy = getWidth() - previousWidth;
                }
            }
        }
        else if (enlargedBy)
        {
            const auto restore = std::max(800, getWidth() - enlargedBy);
            enlargedBy = 0;
            setSize(restore, getHeight());
        }
        resized();
        repaint();
    }

public:
    const ui::VisualDesign& currentVisualDesign() const override { return design; }
private:
#endif
    void listen()
    {
        graph.traces(pre.getToggleState(),post.getToggleState());
        graph.listen(!onEq && (pre.getToggleState() || post.getToggleState()) ? &port : nullptr);
    }
    void page(bool showEq)
    {
        onEq=showEq;
        eq->setVisible(onEq);
        for (auto* child : std::initializer_list<juce::Component*>{&graph,&pre,&post,&advanced,&focused,&range,
             &comp,&match,&master,&masterLabel,&held,&regionLabel,&mixLabel,&regionMix,&collapse})
            child->setVisible(!onEq);
        for (auto& b : modelsRow) b.setVisible(!onEq);
        eqTab.setToggleState(onEq,silent);
        satTab.setToggleState(!onEq,silent);
        layoutMask=-1;
        listen();
        resized();
        refresh();
    }
public:
    Editor(juce::AudioProcessor& p,std::unique_ptr<juce::AudioProcessorEditor> child,Port& controls,
           std::atomic<unsigned>& quality)
        :AudioProcessorEditor(p),owner(p),eq(std::move(child)),equalizer(static_cast<ui::EqEditor&>(*eq)),
         port(controls),active(quality)
    {
        equalizer.sharedBypass().setWantsKeyboardFocus(true);
        equalizer.attachHistory(&history,[this](bool forward){ navigation(forward); },[this]{restored();});
        addAndMakeVisible(*eq);
        for (auto* c : std::initializer_list<juce::Component*>{&brand,&buildLabel,&version,&copy,&paste,&undo,&redo,
             &eqTab,&satTab,&eqOff,&satOff,&masterLabel,&master,&held,&comp,&match,&outputLabel,
             &equalizer.sharedOutput(),&equalizer.sharedBypass(),&advanced,&pre,&post,&pending,&range,&focused,&fold,&collapse,&graph,
             &regionLabel,&mixLabel,&regionMix,&qualityLabel,&model,
             &architecture,&mapping,&preset,&bulk,&details,&info}) addAndMakeVisible(*c);
        for (auto* l : {&brand,&version,&masterLabel,&held,&outputLabel,&pending,&details,&info,&qualityLabel,&regionLabel,&mixLabel})
        {
            l->setFont(juce::Font(ui::sansFont(14.f)));
            l->setColour(juce::Label::textColourId,juce::Colour(0xffcdccd1));
        }
        brand.setText("WfaW Vibe Q",silent);
        brand.setBorderSize(juce::BorderSize<int>(0));
        for (auto* b : {&copy,&paste,&undo,&redo,&match}) b->framed=true;
        eqOff.setTooltip("Enable or bypass EQ");
        satOff.setTooltip("Enable or bypass saturation");
        graph.setDescription("Clouds approximate the input band. Ribbons show filter width at -3 dB.");
        brand.setFont(juce::Font(ui::sansFont(28.f)));
        brand.setColour(juce::Label::textColourId,juce::Colours::white);
        version.setFont(juce::Font(ui::sansFont(13.f)));
        buildLabel.setComponentID("build-identifier");
        buildLabel.setText(juce::String(ui::developmentSlot)+" "+wfaw::build::phase+" / "+wfaw::build::revision,silent);
        buildLabel.setBorderSize(juce::BorderSize<int>(0));
        held.setComponentID("sat-held");
        version.setComponentID("header-feedback");
        buildLabel.setColour(juce::Label::textColourId,juce::Colour(0xfff0d998));
        buildLabel.setJustificationType(juce::Justification::centredLeft);
        buildLabel.setInterceptsMouseClicks(false,false);
        masterLabel.setText("Amount",silent);
        mixLabel.setText("Mix",silent);
        outputLabel.setText("Output",silent);
        for (auto* button : {&eqTab,&satTab,&copy,&paste,&undo,&redo}) button->fontRole=Key::headerType;
        for (auto& button : modelsRow) button.fontRole=Key::contextType;
        eqTab.setName("EQ page");
        satTab.setName("Saturation page");
        advanced.setName("Advanced");
        eqTab.onClick=[this]{page(true);};
        satTab.onClick=[this]{page(false);};
        eqOff.dot=satOff.dot=true;
        for (auto* button : {&eqOff,&satOff,&eqTab,&satTab})
        {
            button->flat=true;
            button->addMouseListener(this,false);
        }
        eqOff.setName("Bypass EQ"); satOff.setName("Bypass Sat");
        eqOff.onClick=[this]{port.bypassEq(!port.saved().eqBypass);notify();refresh();};
        satOff.onClick=[this]{modify([](auto& s){s.neutral=!s.neutral;});};
        comp.setClickingTogglesState(false);
        comp.onClick=[this]{modify([](auto& s){s.compensation=!s.compensation;});};
        match.onClick=[this]{port.match(active.load());refresh();};
        master.setName("Master Saturation Mix");
        master.fontRole=Key::toolbarType;
        master.setRange(0,100,.1);
        master.setColour(juce::Slider::trackColourId,juce::Colours::white);
        regionMix.setName("Selected region Mix");
        regionMix.fontRole=Key::contextType;
        regionMix.setRange(0,100,.1);
        regionMix.onDragStart=[this]{regionMix.startMixDrag(); gesture(true);};
        regionMix.onDragEnd=[this]{regionMix.endMixDrag(); gesture(false);};
        regionMix.onValueChange=[this]
        {
            if (regionMix.acceptsMix()) region(selected,[this](Region& r){r.mix=float(regionMix.getValue()*.01);});
        };
        master.setDoubleClickReturnValue(true,100);
        master.onDragStart=[this]{master.startMixDrag(); gesture(true);};
        master.onDragEnd=[this]{master.endMixDrag(); gesture(false);};
        master.onValueChange=[this]{if (master.acceptsMix()) modify([&](auto& s){s.masterMix=unsigned(std::lround(10*master.getValue()));});};
        undo.setComponentID("shared-undo");
        redo.setComponentID("shared-redo");
        undo.onClick=[this]{navigation(false);};
        redo.onClick=[this]{navigation(true);};
        copy.onClick=[this]
        {
            juce::MemoryBlock state;
            owner.getStateInformation(state);
            auto text=clipboard::encodeText(state);
            if (text.isNotEmpty()) juce::SystemClipboard::copyTextToClipboard(text);
            message(text.isEmpty() ? "Unavailable" : "Copied");
        };
        paste.onClick=[this]
        {
            const bool ok=pasteSettings(juce::SystemClipboard::getTextFromClipboard());
            message(ok ? "Pasted" : "Invalid paste");
            if (ok) selectEnabled();
            else refresh();
        };
        pre.setName("Pre"); post.setName("Post");
        pre.setToggleState(true,silent);
        pre.onClick=post.onClick=[this]{listen();};
        pending.setTooltip("Quality switches on audio callbacks. A paused host may suspend processing.");
        focused.setName("Focused Drive");
        range.setName("Full Drive");
        focused.onClick=[this]{expanded=false;refresh();};
        range.onClick=[this]{expanded=true;refresh();};
        fold.setName("Fold inactive regions");
        collapse.setName("Collapse saturation panels");
        fold.onClick=[this]
        {
            folded=!folded;
            if (!Appearance::save("folded.txt",int(folded))) message("Save failed");
            layoutMask=-1;
            refresh();
        };
        collapse.onClick=[this]
        {
            collapsed=!collapsed;
            if (!Appearance::save("collapsed.txt",int(collapsed))) message("Save failed");
            layoutMask=-1;
            refresh();
        };
        advanced.onClick=[this]{advanced.setToggleState(!advanced.getToggleState(),silent);resized();refresh();};
        for (unsigned i=0;i<6;++i)
        {
            auto& b=factors[i];
            b.setButtonText(juce::String(1u<<i)+juce::String::charToString(0xd7));
            b.setName("Quality "+juce::String(1u<<i));
            b.onClick=[this,i]{modify([i](auto& s){s.level=i;});};
            b.framed=true;
            b.setTooltip("Set oversampling to "+b.getButtonText());
            addAndMakeVisible(b);
        }
        for (unsigned i=0;i<swatches.size();++i)
        {
            auto& option=swatches[i];
            option.setButtonText(palettes[i].name);
            option.underline=true;
            option.onClick=[this,i]
            {
#if WFAW_DESIGN_LAB
                auto next = design;
                next.values[static_cast<std::size_t>(Key::palette)] = int(i);
                applyVisualDesign(next, true);
#else
                look.palette=i;
                if (!Appearance::save("palette.txt",int(i))) message("Save failed");
                refresh();
#endif
            };
            addChildComponent(option);
        }
        for (unsigned i=0;i<choices.size();++i)
        {
            auto& b=modelsRow[i];
            b.setButtonText(musicalNames[i]);
            b.setName("Region "+b.getButtonText());
            b.algorithm=b.pigment=true;
            b.setTooltip(musicalNames[i]);
            b.onClick=[this,i]{region(selected,[i](Region& r){r.model=choices[i];});};
            addAndMakeVisible(b);
        }
        const auto wire=[this](Strip& s)
        {
            s.choose=[this](unsigned i){choose(i);};
            s.edit=[this](unsigned i,Mutation op){region(i,op);};
            s.gesture=[this](bool start){gesture(start);};
            addAndMakeVisible(s);
        };
        for (unsigned i=0;i<9;++i)
        {
            auto& s=strips[i];
            s.setName(i ? "Region "+juce::String(i) : juce::String("Global"));
            s.number.setName(s.getName());
            s.enable.setName("Toggle region "+juce::String(i));
            wire(s);
        }
        graph.select=[this](unsigned i){choose(i);};
        graph.gesture=[this](bool start){gesture(start);};
        graph.moveNode=[this](unsigned i,float hz,float db,bool toggle)
        {
            region(i,[=](Region& r){r.frequency=hz;r.driveDb=db;if(toggle)r.enabled=!r.enabled;});
        };
        graph.setWidth=[this](unsigned i,float q){region(i,[q](Region& r){r.q=q;});};
        setupAdvanced();
        setResizable(true,true);
#if WFAW_DESIGN_LAB
        setResizeLimits(800,574,1800,1034);
        labButton.setName("Design Lab");
        labButton.fontRole=Key::headerType;
        labButton.framed=true;
        labButton.onClick = [this]{ setLabOpen(!labOpen); };
        addAndMakeVisible(labButton);
        addChildComponent(lab);
        lab.dismiss = [this]{ setLabOpen(false); };
        lab.apply = [this](const ui::VisualDesign& next){ applyVisualDesign(next, true); };
        design = ui::readVisualPreference(ui::designPreferenceFile()).value_or(ui::renaissanceDesign);
        look.palette = unsigned(design.get(Key::palette));
        lab.showDesign(design);
#else
        setResizeLimits(800,574,1500,1034);
#endif
        // Setting resize limits can already resize the embedded EQ.
        setSize(960,663);
        selectEnabled();
        page(false);
        startTimerHz(30);
    }

    bool pasteSettings(const juce::String& text)
    {
        auto next=clipboard::decodeText(text);
        return next && fullState([&](auto& step)
        {
            return clipboard::apply(owner,step,std::move(*next),"Paste diagnostic settings");
        });
    }
    bool loadPreset(const presets::Entry& entry)
    {
        const auto load=[&](auto& manager){return presets::load(owner,port,manager,entry);};
        if (entry.flatEq) return fullState(load);
        if (restoring || !equalizer.prepareHistory()) return false;
        gesture(false);
        return load(history);
    }
    ~Editor() override
    {
        stopTimer();
#if WFAW_DESIGN_LAB
        saveVisualDesign();
#endif
        graph.listen(nullptr);
        equalizer.attachHistory(nullptr,{});
        equalizer.sharedOutput().cancelGesture();
        removeChildComponent(&equalizer.sharedOutput());
        removeChildComponent(&equalizer.sharedBypass());
    }

    bool keyPressed(const juce::KeyPress& key) override
    {
        auto* focus=juce::Component::getCurrentlyFocusedComponent();
        if (dynamic_cast<juce::TextEditor*>(focus)) return false;
        const auto mods=key.getModifiers();
        const auto code=key.getKeyCode();
        if ((mods.isCommandDown() || mods.isCtrlDown()) &&
            (code=='Z' || code=='z' || code=='Y' || code=='y'))
        {
            navigation(code=='Y' || code=='y' || mods.isShiftDown());
            return true;
        }
        // Shared controls are siblings of the EQ editor, so their keys no longer bubble to it.
        if ((onEq && code==juce::KeyPress::F6Key) ||
            (code==juce::KeyPress::escapeKey && (onEq || equalizer.sharedOutput().hasKeyboardFocus(true))))
            return equalizer.keyPressed(key);
        return false;
    }

    void mouseEnter(const juce::MouseEvent&) override { repaint(); }
    void mouseExit(const juce::MouseEvent&) override { repaint(); }

    void paint(juce::Graphics& g) override
    {
        const auto& style = ui::visualDesign(*this);
        const auto frameRight = equalizer.getRight();
        g.fillAll(ui::visualShade(juce::Colour(0xff171a1d), style.get(Key::background)));
        g.setColour(ui::visualShade(juce::Colour(0xff1c2023),style.get(Key::background)));
        g.fillRect(0,0,frameRight,style.get(Key::headerHeight));
        const auto tab=[&](const Quiet& dot,const Quiet& letters,bool selectedPage)
        {
            const bool hover=dot.isMouseOver() || letters.isMouseOver();
            const auto tile=dot.getBounds().getUnion(letters.getBounds()).toFloat().reduced(1.f);
            g.setColour(juce::Colour(hover ? 0xff3a4247 : selectedPage ? 0xff30383c : 0xff1a1e21));
            g.fillRoundedRectangle(tile,5.f);
            g.setColour(juce::Colour(selectedPage ? 0xff526068 : 0xff373f43));
            g.drawRoundedRectangle(tile,5.f,1.f);
            if (selectedPage)
            {
                g.setColour(juce::Colour(0xffa7d978));
                g.fillRoundedRectangle(tile.reduced(7.f,0.f).removeFromBottom(2.f),1.f);
            }
        };
        tab(eqOff,eqTab,onEq);
        tab(satOff,satTab,!onEq);
        g.setColour(ui::visualContrast(juce::Colour(0xff2b2b2e), style.ratio(Key::separator)));
        g.drawHorizontalLine(style.get(Key::headerHeight)-1,12.f,float(frameRight-12));

        if (!onEq)
        {

            const auto bar=collapse.getBounds();
            g.drawHorizontalLine(bar.getCentreY(),12.f,float(bar.getX()-5));
            g.drawHorizontalLine(bar.getCentreY(),float(bar.getRight()+5),float(frameRight-12));
            if (!collapsed)
            {
                const auto global=strips[0].getBounds();
                g.drawVerticalLine(global.getX()-1,float(global.getY()),float(global.getBottom()));
            }
        }
    }

    void resized() override
    {
        const auto& style = ui::visualDesign(*this);
        auto body=getLocalBounds();
#if WFAW_DESIGN_LAB
        if (labOpen && getWidth() >= 800 + ui::DesignLab::width)
            lab.setBounds(body.removeFromRight(ui::DesignLab::width));
        else if (labOpen)
            lab.setBounds(body.withTrimmedLeft(body.getWidth() - ui::DesignLab::width)
                              .withTrimmedTop(style.get(Key::headerHeight)));
#endif
        const auto frameWidth = body.getWidth();
        const auto spacing = style.get(Key::controlSpacing);
        auto head=body.removeFromTop(style.get(Key::headerHeight)).reduced(12,3);
        // Allocate the minimum-width layout first, then share the surplus.
        const int extra=std::max(0,head.getWidth()-776);
        auto brandArea=head.removeFromLeft(108+std::min(104,extra/5));
        buildLabel.setBounds(brandArea.removeFromBottom(15));
        version.setBounds(buildLabel.getBounds());
        brand.setBounds(brandArea);
        const int tabWidth=60+std::min(34,extra/16);
        auto tab=[&](Quiet& power, Quiet& title)
        {
            auto tile=head.removeFromLeft(tabWidth).reduced(1,3);
            power.setBounds(tile.removeFromLeft(std::min(30,tabWidth*2/5)));
            title.setBounds(tile);
        };
        tab(eqOff,eqTab);
        tab(satOff,satTab);
        equalizer.sharedBypass().setBounds(head.removeFromRight(72+std::min(32,extra/14)));
#if WFAW_DESIGN_LAB
        labButton.setBounds(head.removeFromRight(78+std::min(38,extra/12)).reduced(1,5));
#endif
        auto output=head.removeFromRight(72+std::min(48,extra/12));
        outputLabel.setBounds(output.removeFromTop(output.getHeight()*2/5));
        outputLabel.setJustificationType(juce::Justification::centred);
        equalizer.sharedOutput().setBounds(output);
        auto actions=head.removeFromRight(160+std::min(140,extra/4));
        int left=4;
        for (auto* b : {&copy,&paste,&undo,&redo})
            b->setBounds(actions.removeFromLeft(actions.getWidth()/left--).reduced(std::min(extra/128,spacing),5));
        auto quality=head.withSizeKeepingCentre(std::min(head.getWidth(),310),head.getHeight());
        qualityLabel.setBounds(quality.removeFromTop(std::min(19,quality.getHeight()/2)));
        qualityLabel.setJustificationType(juce::Justification::centred);
        left=6;
        for (auto& b : factors) b.setBounds(quality.removeFromLeft(quality.getWidth()/left--));
        eq->setBounds(body);


        auto panel=body.reduced(12,8);
        auto toolbar=panel.removeFromTop(style.get(Key::toolbarHeight));
        pre.setBounds(toolbar.removeFromLeft(54));
        post.setBounds(toolbar.removeFromLeft(60));
        equalizer.sharedOutput().fontRole=Key::headerType;
        equalizer.sharedOutput().updateVisualFont();
        master.setBounds(toolbar.removeFromRight(std::clamp(frameWidth/6,133,197)));
        masterLabel.setBounds(toolbar.removeFromRight(67));
        toolbar.removeFromRight(10 + spacing);
        match.setBounds(toolbar.removeFromRight(54));
        comp.setBounds(toolbar.removeFromLeft(162 + spacing));
        held.setBounds(toolbar);
        held.setJustificationType(juce::Justification::centred);

        // When panels are hidden, retain model and mix access in the existing graph toolbar.
        const bool condensed=!onEq && collapsed;
        for (auto& button : modelsRow) button.setVisible(condensed);
        regionLabel.setVisible(condensed);
        regionMix.setVisible(condensed);
        mixLabel.setVisible(condensed);
        master.updateVisualFont();
        regionMix.updateVisualFont();

        if (advanced.getToggleState())
        {
            pending.setBounds(panel.removeFromTop(19));
            auto line=panel.removeFromTop(26);
            int options=int(swatches.size());
            for (auto& swatch : swatches) swatch.setBounds(line.removeFromLeft(line.getWidth()/options--));
            auto tools=panel.removeFromTop(28);
            model.setBounds(tools.removeFromLeft(121).reduced(2));
            architecture.setBounds(tools.removeFromLeft(179).reduced(2));
            mapping.setBounds(tools.removeFromLeft(142).reduced(2));
            preset.setBounds(tools.removeFromLeft(148).reduced(2));
            bulk.setBounds(tools.reduced(2));
            auto footer=panel.removeFromTop(18);
            details.setBounds(footer.removeFromLeft(footer.getWidth()/2));
            info.setBounds(footer);
        }
        const auto extras = style.get(Key::panelHeight) + 3*(ui::visualPanelRow(style)-19)
                           + 2*style.get(Key::padding);
        auto bottom=collapsed ? juce::Rectangle<int>{} : panel.removeFromBottom(148+extras);
        const auto dividerHeight = 19 + style.get(Key::graphGap);
        collapse.setBounds(panel.removeFromBottom(dividerHeight).withSizeKeepingCentre(40,dividerHeight));
        if (!collapsed)
        {
            unsigned count{};
            for (unsigned i=1;i<=8;++i) if (strips[i].isVisible()) ++count;
            const auto fraction = style.get(Key::globalWidth);
            const auto globalWeight = 8.f*float(fraction)/float(100-fraction);
            const auto requestedWidth = folded
                ? juce::roundToInt(float(bottom.getWidth())*globalWeight/(float(count)+globalWeight))
                : bottom.getWidth()*fraction/100;
            const auto minimumGlobal=style.get(Key::typeScale)>115 ? 188 : 170;
            const auto availableGlobal=std::max(0,bottom.getWidth()-22-int(count)*62);
            const auto globalWidth=std::min(std::max(minimumGlobal,requestedWidth),availableGlobal);
            strips[0].setBounds(bottom.removeFromRight(globalWidth).withTrimmedLeft(4));
            fold.setBounds(bottom.removeFromRight(22).removeFromTop(25));
            for (unsigned i=1;i<=8;++i)
                if (strips[i].isVisible())
                {
                    strips[i].setBounds(bottom.removeFromLeft(bottom.getWidth()/int(count)).reduced(1,0));
                    --count;
                }
        }
        graph.setBounds(panel);
        auto controls=panel.withTrimmedLeft(274).withTrimmedRight(94).removeFromTop(26);
        advanced.setBounds(controls.removeFromRight(84));
        advanced.toFront(false);
        if (condensed)
        {
            auto row=controls.withSizeKeepingCentre(std::min(440,controls.getWidth()),24);
            regionLabel.setBounds(row.removeFromLeft(50));
            for (auto& button : modelsRow)
            {
                button.setBounds(row.removeFromLeft(23));
                button.toFront(false);
            }
            mixLabel.setBounds(row.removeFromLeft(36));
            regionMix.setBounds(row);
            for (auto* c : std::initializer_list<juce::Component*>{&regionLabel,&regionMix,&mixLabel})
                c->toFront(false);
        }
        focused.setBounds(panel.getX()+146,panel.getY()+3,78,20);
        range.setBounds(panel.getX()+225,panel.getY()+3,45,20);
        focused.toFront(false);
        range.toFront(false);
#if WFAW_DESIGN_LAB
        if (labOpen) lab.toFront(false);
#endif
        auto brandFont=ui::visualFont(*this,28.f,Key::headerType,juce::Font::bold,float(brand.getHeight()-2));
        brandFont.setHeight(std::clamp(brandFont.getHeight(),8.f,float(std::max(8,brand.getHeight()-2))));
        brand.setFont(ui::fitVisualText(brandFont,brand.getText(),brand.getWidth()-12));
        buildLabel.setFont(ui::fitVisualText(juce::Font(ui::sansFont(13.f)),buildLabel.getText(),buildLabel.getWidth()-2));
        pending.setFont(ui::visualFont(*this,14.f,Key::toolbarType,juce::Font::bold,float(pending.getHeight()-2)));
        updateReadouts();
    }

private:
    void updateReadouts()
    {
        const auto font=ui::visualFont(*this,14.f,Key::toolbarType,juce::Font::bold,18.f);
        held.setFont(ui::fitVisualText(font,held.getText(),held.getWidth()-12));
        for (auto* label : {&outputLabel,&qualityLabel,&masterLabel,&mixLabel,&regionLabel})
        {
            const auto role=label==&outputLabel || label==&qualityLabel ? Key::headerType
                          : label==&masterLabel ? Key::toolbarType : Key::contextType;
            label->setFont(ui::fitVisualText(ui::visualFont(*this,14.f,role,juce::Font::bold,20.f),
                                            label->getText(),label->getWidth()-12));
        }
    }

    void setupAdvanced()
    {
        model.setName("Historical models");
        models(model);
        model.onChange=[this]
        {
            if (const auto id=model.getSelectedId()) region(selected,[id](Region& r){r.model=Model(id-1);});
        };
        architecture.setName("Tape processing architecture");
        architecture.setTooltip("Select Tape processing architecture");
        architecture.addItemList({"Native reference","Adapted rate-aware","Adapted guarded","Adapted quadratic","Optimized (default)"},1);
        mapping.addItemList({"Tape only","Unity clipper","Proportional","Tape first","Anchor A","Anchor B","Anchor C"},1);
        architecture.onChange=[this]{region(selected,[this](Region& b)
            {b.tapeOptions.architecture=tape::Architecture(architecture.getSelectedId()-1);});};
        mapping.onChange=[this]{region(selected,[this](Region& b)
            {b.tapeOptions.mapping=tape::Mapping(mapping.getSelectedId()-1);});};
        preset.setTextWhenNothingSelected("Diagnostic presets");
        for (unsigned i=0;i<presets::library.size();++i) preset.addItem(presets::library[i].label,int(i+1));
        preset.onChange=[this]
        {
            if (const auto id=preset.getSelectedId())
            {
                loadPreset(presets::library[std::size_t(id-1)]);
                preset.setSelectedId(0,silent);
                selectEnabled();
            }
        };
        bulk.addItemList({"Architecture","Model","Drive","Mix"},1);
        bulk.setTextWhenNothingSelected("Apply to enabled stages");
        bulk.onChange=[this]
        {
            if (const auto id=bulk.getSelectedId())
            {
                if (!restoring && equalizer.prepareHistory())
                    presets::bulk(owner,port,history,selected,presets::Field(id-1));
                bulk.setSelectedId(0,silent);
                refresh();
            }
        };
        details.setFont(juce::Font(ui::sansFont(12.f)));
        info.setFont(juce::Font(ui::sansFont(12.f)));
        info.setText("Tape DSP by Chris Johnson / Airwindows   |   MIT   |   Vibe Q adaptations",silent);
    }
    void selectEnabled()
    {
        const auto s=port.saved().settings;
        if (!s.regions[selected].enabled)
            for (unsigned n=1;n<=9;++n)
                if (s.regions[n%9].enabled) {selected=n%9;break;}
        refresh();
    }
    void refresh()
    {
        const auto prefs=port.saved();
        const auto& s=prefs.settings;
        const auto& r=s.regions[selected];
        const auto& palette=palettes[look.palette];
        version.setVisible(feedback>0);
        buildLabel.setVisible(feedback==0);
        if (!feedback) version.setText({},silent);
        pruneRedo();
        undo.setEnabled(history.canUndo() || (boundary && boundary->canUndo()));
        redo.setEnabled(history.canRedo() || (boundary && boundary->canRedo()));
        eqOff.setToggleState(!prefs.eqBypass,silent);
        satOff.setToggleState(!s.neutral,silent);
        const auto sectionColour=[](bool on){return juce::Colour(on ? 0xff9ad65d : 0xff77777c);};
        eqOff.colour(sectionColour(!prefs.eqBypass)); eqTab.colour(juce::Colour(onEq ? 0xfff5f4ed : 0xffb5bdc0));
        satOff.colour(sectionColour(!s.neutral)); satTab.colour(juce::Colour(!onEq ? 0xfff5f4ed : 0xffb5bdc0));
        const auto live=active.load();
        const bool changing=port.switching.load();
        const auto display="OVERSAMPLING   "+(changing ? juce::String("...") : factors[live].getButtonText());
        const bool qualityChanged=qualityLabel.getText()!=display;
        qualityLabel.setText(display,silent);
        comp.setToggleState(s.compensation,silent);
        if (!master.isMouseButtonDown()) master.setValue(s.masterMix*.1,silent);
        match.setEnabled(s.canMatch() && !s.neutral && !changing && s.level==live);
        constexpr const char* status[]{"","Waiting","Capturing","Matched","Low signal","Canceled","Limit",
            "Bypassed","Pending","Transport","Edited","EQ edited","Bypassed","Audition","No detector","Offline","Invalid"};
        const auto result=unsigned(port.status());
        juce::String gain="Held "+juce::String(prefs.held,2)+" dB";
        if (!s.canMatch()) gain+="   /   Match off";
        else if (result && result!=3) gain+="   /   "+juce::String(status[result]);
        else if (s.compensation && !s.neutral && s.masterMix<1000)
            gain+="   /   "+juce::String(s.appliedDb(prefs.held),2)+" dB applied";
        if (port.overload()) gain+="   Peak!";
        const bool gainChanged=held.getText()!=gain;
        held.setText(gain,silent);
        const bool open=!onEq && advanced.getToggleState();
        for (auto* c : std::initializer_list<juce::Component*>{&bulk,&preset,&details,&info,&architecture,&mapping,&pending,&model})
            c->setVisible(open);
        int visibility=0;
        for (unsigned i=0;i<9;++i)
        {
            const bool shown=!onEq && !collapsed && (!i || !folded || s.regions[i].enabled);
            strips[i].setVisible(shown);
            if (shown) visibility|=1<<i;
        }
        fold.setVisible(!onEq && !collapsed);
        fold.caret=folded ? 2 : -2;
        fold.setTooltip(folded ? "Restore inactive regions" : "Fold inactive regions");
        collapse.caret=collapsed ? -1 : 1;
        collapse.setTooltip(collapsed ? "Restore saturation panels" : "Collapse saturation panels");
        fold.repaint(); collapse.repaint();
        for (unsigned j=0;j<6;++j)
        {
            factors[j].setVisible(true);
            factors[j].setToggleState(j==s.level,silent);
            factors[j].underline=true;
            factors[j].colour(juce::Colour(!changing && j==live ? 0xffffffff : 0xfff1c751));
        }
        for (unsigned j=0;j<swatches.size();++j)
        {
            swatches[j].setVisible(open);
            swatches[j].setToggleState(j==look.palette,silent);
        }
        pending.setText(changing ? factors[s.level].getButtonText()+" requested  /  switching" : live==s.level ? "Oversampling" : factors[s.level].getButtonText()+" requested  /  "+factors[live].getButtonText()+" effective",silent);
        if (onEq)
        {
            if (qualityChanged || gainChanged) updateReadouts();
            return;
        }

        if (open)
        {
            model.setSelectedId(int(r.model)+1,silent);
            architecture.setEnabled(saturation::airwindows(r.model));
            mapping.setEnabled(saturation::airwindows(r.model));
            architecture.setItemEnabled(3,r.model==Model::tape9);
            architecture.setItemEnabled(4,r.model==Model::tape9);
            architecture.setSelectedId(int(r.tapeOptions.architecture)+1,silent);
            mapping.setSelectedId(int(r.tapeOptions.mapping)+1,silent);
            details.setText(juce::String(build::phase)+" / "+build::revision+"   |   138 samples   |   "+factors[live].getButtonText()
               +(port.overload() ? "   |   Peak above 0 dBFS" : "   |   "+juce::String(status[result])),silent);
        }
        for (unsigned i=0;i<choices.size();++i)
        {
            modelsRow[i].colour(palette.ink(choices[i]));
            modelsRow[i].setToggleState(r.model==choices[i],silent);
        }
        bool below=false;
        for (unsigned i=0;i<9;++i)
        {
            const auto& b=s.regions[i];
            below|=i && (b.enabled || i==selected) && b.driveDb < -6;
            strips[i].update(i,b,palette,i==selected);
        }
        const bool full=expanded || below;
        focused.setToggleState(!full,silent);
        focused.setEnabled(!below);
        range.setToggleState(full,silent);

        graph.appearance(look.palette,full);
        graph.update(s,selected,owner.getSampleRate());
        const auto colour=palette.ink(r.model);
        const auto name=selected ? juce::String(selected).paddedLeft('0',2) : juce::String("Global");
        const bool regionChanged=regionLabel.getText()!=name;
        regionLabel.setText(name,silent);
        if (qualityChanged || gainChanged || regionChanged) updateReadouts();
        const auto textInk=ui::visualTextInk(colour,5.5);
        for (auto* label : {&regionLabel,&mixLabel}) label->setColour(juce::Label::textColourId,textInk);
        regionMix.setColour(juce::Slider::trackColourId,colour);
        regionMix.setColour(juce::Slider::textBoxTextColourId,textInk);
        if (!regionMix.isMouseButtonDown()) regionMix.setValue(100.*r.mix,silent);
        if (layoutMask!=visibility)
        {
            layoutMask=visibility;
            resized();
            repaint();
        }
    }
    void timerCallback() override
    {
#if WFAW_DESIGN_LAB
        if (designDirty && --storeTicks <= 0) saveVisualDesign();
#endif
        if (!isShowing()) return;
        if (!onEq) graph.pull();
        if (++ticks%3==0)
        {
            if (feedback) --feedback;
            refresh();
        }
    }
};
}
