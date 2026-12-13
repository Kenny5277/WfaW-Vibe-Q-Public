#pragma once

#include "SaturationPresets.h"
#if WFAW_SATURATION_CANDIDATES
 #include "RegionGraph.h"
#endif
#if WFAW_LIFECYCLE_TELEMETRY
 #include "LifecycleTelemetry.h"
#endif

namespace wfaw::saturation_diagnostic {

class Editor final : public juce::AudioProcessorEditor, private juce::Timer
{
public:
    Editor(juce::AudioProcessor& owner, std::unique_ptr<juce::AudioProcessorEditor> eqEditor,
#if WFAW_LIFECYCLE_TELEMETRY
           Port& controls, std::atomic<unsigned>& activeQuality, const lifecycle::Source& lifecycleSource)
        : AudioProcessorEditor(owner), processor(owner), eq(std::move(eqEditor)), controls(controls), activeQuality(activeQuality),
          lifecycleSource(lifecycleSource)
#else
           Port& controls, std::atomic<unsigned>& activeQuality)
        : AudioProcessorEditor(owner), processor(owner), eq(std::move(eqEditor)), controls(controls), activeQuality(activeQuality)
#endif
    {
#if WFAW_LIFECYCLE_TELEMETRY
        lifecycleStatus.setName("Lifecycle status");
        addAndMakeVisible(lifecycleStatus);
#endif
        addAndMakeVisible(*eq);
        for (auto* component : std::initializer_list<juce::Component*>{
                 &title, &eqButton, &satButton, &status, &quality, &neutral, &compensation, &match,
                 &held, &slot, &enabled, &model, &placement, &frequency, &q, &drive, &mix,
                 &frequencyLabel, &qLabel, &driveLabel, &mixLabel, &architecture, &mapping, &stageGains,
                 &credits, &copy, &paste, &undoEdit, &redoEdit, &clipboardStatus, &overload, &preset, &bulk})
            addAndMakeVisible(*component);
#if WFAW_SATURATION_CANDIDATES
        title.setText(juce::String("Phase 7D.1 Saturation  |  ") + build::revision + "  |  "
#elif WFAW_LIFECYCLE_TELEMETRY
        title.setText(juce::String("M-A Lifecycle Lab  |  ") + build::revision + "  |  "
#else
        title.setText(juce::String("Phase 7B.2B Tape Diagnostic  |  ") + build::revision + "  |  "
#endif
                      + build::date + " UTC", juce::dontSendNotification);
        quality.setName("Requested oversampling quality");
        quality.addItem("Off", 1);
        for (unsigned i = 1; i < oversampling::levels; ++i)
            quality.addItem(juce::String(1u << i) + juce::String::charToString(0x00d7), int(i + 1));
        slot.setName("Saturation processor");
        slot.addItem("Global", 1);
        for (unsigned i = 1; i < saturation::regionCount; ++i) slot.addItem("Region " + juce::String(i), int(i + 1));
        slot.setSelectedId(1, juce::dontSendNotification);
        model.setName("Listening model");
        const juce::StringArray modelLabels{"Neutral", "Symmetric tanh", "Biased tanh", "Loaded plate (historical)",
                                            "Frequency-dependent tape", "Dynamic tape (native, historical)",
                                            "Dynamic tape (high-rate, historical)", "Tape 8", "Tape 9"};
#if WFAW_SATURATION_CANDIDATES
        using saturation::Model;
        const auto addModel = [&](Model choice)
        {
            const auto index = int(choice);
            model.addItem(modelLabels[index], index + 1);
        };
        model.addSectionHeading("Candidates");
        for (auto choice : {Model::tape8, Model::tape9, Model::symmetric}) addModel(choice);
        model.addSeparator();
        addModel(Model::neutral);
        model.addSectionHeading("Historical");
        for (auto choice : {Model::biased, Model::plate, Model::tape, Model::dynamicTape, Model::highRateTape})
            addModel(choice);
#else
        model.addItemList(modelLabels, 1);
#endif
        architecture.setName("Tape processing architecture");
        architecture.addItemList({"Native reference", "Adapted rate-aware", "Adapted guarded", "Adapted quadratic",
                                  "Optimized (experimental)"}, 1);
        mapping.setName("Tape Drive mapping");
        mapping.addItemList({"Tape only", "Unity clipper", "Proportional", "Tape first",
                             "A | Input 1, Output 0.5", "B | Input 0.5, Output 1", "C | Input 1, Output 1"}, 1);
        credits.setText("Tape DSP by Chris Johnson / Airwindows | MIT license | Vibe Q adaptations",
                        juce::dontSendNotification);
        placement.setName("Stereo placement");
        placement.addItemList({"Stereo", "Left", "Right", "Mid", "Side"}, 1);
        setup(frequency, frequencyLabel, "Frequency", 20, 20000, 1, " Hz");
        setup(q, qLabel, "Q", .25, 16, .01, {});
        setup(drive, driveLabel, "Drive", -36, 30, .1, " dB");
        setup(mix, mixLabel, "Mix", 0, 100, .1, "%");
        frequency.setSkewFactorFromMidPoint(1000);
        q.setSkewFactorFromMidPoint(2);
        quality.onChange = [this] { this->controls.edit([&](auto& s) { s.level = unsigned(quality.getSelectedId() - 1); }); refresh(); };
        slot.onChange = [this] { selected = unsigned(slot.getSelectedId() - 1); refreshRegion(); };
        neutral.onClick = [this] { this->controls.edit([&](auto& s) { s.neutral = neutral.getToggleState(); }); };
        compensation.onClick = [this] { this->controls.edit([&](auto& s) { s.compensation = compensation.getToggleState(); }); };
        match.onClick = [this] { this->controls.match(this->activeQuality.load()); refresh(); };
        enabled.onClick = [this] { edit([&](auto& b) { b.enabled = enabled.getToggleState(); }); };
        model.onChange = [this] { edit([&](auto& b) { b.model = saturation::Model(model.getSelectedId() - 1); }); };
        architecture.onChange = [this] { this->controls.edit([&](auto& s)
            { s.regions[detailIndex()].tapeOptions.architecture = tape::Architecture(architecture.getSelectedId() - 1); }); };
        mapping.onChange = [this] { this->controls.edit([&](auto& s)
            { s.regions[detailIndex()].tapeOptions.mapping = tape::Mapping(mapping.getSelectedId() - 1); }); };
        placement.onChange = [this] { edit([&](auto& b) { b.placement = routing::Placement(placement.getSelectedId() - 1); }); };
        frequency.onValueChange = [this] { edit([&](auto& b) { b.frequency = float(frequency.getValue()); }); };
        q.onValueChange = [this] { edit([&](auto& b) { b.q = float(q.getValue()); }); };
        drive.onValueChange = [this] { edit([&](auto& b) { b.driveDb = float(drive.getValue()); }); };
        mix.onValueChange = [this] { edit([&](auto& b) { b.mix = float(mix.getValue() / 100.); }); };
        preset.setName("Diagnostic presets");
        preset.setTextWhenNothingSelected("Diagnostic presets");
        juce::String group;
        for (unsigned i = 0; i < presets::library.size(); ++i)
        {
            const auto& entry = presets::library[i];
            if (group != entry.group) { group = entry.group; preset.addSectionHeading(group); }
            preset.addItem(entry.label, int(i + 1));
        }
        preset.onChange = [this]
        {
            const auto id = preset.getSelectedId();
            if (id == 0) return;
            const auto& entry = presets::library[std::size_t(id - 1)];
            const auto applied = presets::load(processor, this->controls, history, entry);
            clipboardStatus.setText(applied ? (entry.flatEq ? "EQ and saturation preset loaded" : "Saturation and held gain loaded")
                                            : "Preset unavailable", juce::dontSendNotification);
            preset.setSelectedId(0, juce::dontSendNotification);
            refresh();
        };
        bulk.setName("Copy selected stage setting to all enabled stages, including Global");
        bulk.setTextWhenNothingSelected("Apply selected value to enabled stages");
        bulk.addSectionHeading("Enabled stages, including Global");
        bulk.addItemList({"Architecture", "Model", "Drive", "Mix"}, 1);
        bulk.onChange = [this]
        {
            const auto id = bulk.getSelectedId();
            if (id == 0) return;
            const auto applied = presets::bulk(processor, this->controls, history, detailIndex(), presets::Field(id - 1));
            clipboardStatus.setText(applied ? "Applied to enabled stages" : "No enabled stages", juce::dontSendNotification);
            bulk.setSelectedId(0, juce::dontSendNotification);
            refresh();
        };
        eqButton.onClick = [this] { showEq(true); };
        satButton.onClick = [this] { showEq(false); };
        copy.onClick = [this]
        {
            juce::MemoryBlock state;
            processor.getStateInformation(state);
            const auto payload = clipboard::encodeText(state);
            if (payload.isNotEmpty()) juce::SystemClipboard::copyTextToClipboard(payload);
            clipboardStatus.setText(payload.isEmpty() ? "Settings unavailable" : "Settings copied", juce::dontSendNotification);
        };
        paste.onClick = [this]
        {
            juce::String error;
            const auto applied = clipboard::paste(processor, history, juce::SystemClipboard::getTextFromClipboard(), &error);
            clipboardStatus.setText(applied ? juce::String("Settings pasted") : error, juce::dontSendNotification);
            refresh();
        };
        undoEdit.onClick = [this] { if (history.undo()) clipboardStatus.setText("Action undone", juce::dontSendNotification); refresh(); };
        redoEdit.onClick = [this] { if (history.redo()) clipboardStatus.setText("Action redone", juce::dontSendNotification); refresh(); };
#if WFAW_SATURATION_CANDIDATES
        initGraph(modelLabels);
#endif
        const auto initialWidth = eq->getWidth(), initialHeight = eq->getHeight();
        setResizable(true, true);
        setResizeLimits(800, 574, 1500, 1034);
        setSize(initialWidth, initialHeight + 88);
        showEq(false);
        refresh();
#if WFAW_SATURATION_CANDIDATES
        startTimerHz(30);
#else
        startTimerHz(12);
#endif
    }

    void paint(juce::Graphics& graphics) override
    {
#if WFAW_SATURATION_CANDIDATES
        graphics.fillAll(juce::Colour(0xff141416));
        graphics.setColour(juce::Colour(0xff303034));
        graphics.drawHorizontalLine(51,12.f,float(getWidth()-12));
#else
        graphics.fillAll(juce::Colours::black);
#endif
    }

    void resized() override
    {
        auto area = getLocalBounds();
#if WFAW_SATURATION_CANDIDATES
        layoutGraph(area);
#else
        auto top = area.removeFromTop(50).reduced(12, 6);
        eqButton.setBounds(top.removeFromRight(75).reduced(2));
        satButton.setBounds(top.removeFromRight(105).reduced(2));
        title.setBounds(top);
        auto transfer = area.removeFromTop(34).reduced(14, 2);
        copy.setBounds(transfer.removeFromLeft(97).reduced(2));
        paste.setBounds(transfer.removeFromLeft(97).reduced(2));
        undoEdit.setBounds(transfer.removeFromLeft(56).reduced(2));
        redoEdit.setBounds(transfer.removeFromLeft(56).reduced(2));
        preset.setBounds(transfer.removeFromLeft(145).reduced(2));
        clipboardStatus.setBounds(transfer);
        eq->setBounds(area);
        auto panel = area.reduced(16);
        auto summary = panel.removeFromTop(33);
        overload.setBounds(summary.removeFromRight(190));
        status.setBounds(summary);
        auto session = panel.removeFromTop(37);
        quality.setBounds(session.removeFromLeft(100).reduced(2));
        neutral.setBounds(session.removeFromLeft(104));
        compensation.setBounds(session.removeFromLeft(164));
        match.setBounds(session.removeFromLeft(80).reduced(2));
        held.setBounds(session);
        panel.removeFromTop(16);
        auto selection = panel.removeFromTop(38);
        slot.setBounds(selection.removeFromLeft(111).reduced(2));
        enabled.setBounds(selection.removeFromLeft(88));
        model.setBounds(selection.removeFromLeft(295).reduced(2));
        placement.setBounds(selection.removeFromLeft(120).reduced(2));
        auto tapeRow = panel.removeFromTop(38);
        architecture.setBounds(tapeRow.removeFromLeft(181).reduced(2));
        mapping.setBounds(tapeRow.removeFromLeft(213).reduced(2));
        stageGains.setBounds(tapeRow);
        panel.removeFromTop(12);
        const std::array<std::pair<juce::Label*, juce::Slider*>, 4> sliders{{
            {&frequencyLabel, &frequency}, {&qLabel, &q}, {&driveLabel, &drive}, {&mixLabel, &mix}}};
        for (auto [label, slider] : sliders)
        {
            auto row = panel.removeFromTop(36);
            label->setBounds(row.removeFromLeft(95));
            slider->setBounds(row.removeFromLeft(375));
        }
#if WFAW_LIFECYCLE_TELEMETRY
        auto bulkRow = panel.removeFromTop(34);
        bulk.setBounds(bulkRow.removeFromLeft(315).reduced(2));
        lifecycleStatus.setBounds(panel.removeFromTop(30));
#else
        bulk.setBounds(panel.removeFromTop(34).removeFromLeft(315).reduced(2));
#endif
        credits.setBounds(panel.removeFromBottom(30));
#endif
    }

private:
#if WFAW_SATURATION_CANDIDATES
    RegionGraph graph;
    class Chip final : public juce::TextButton
    {
    public:
        void style(juce::Colour colour,bool on,bool focus=false)
        {
            if (accent==colour && lit==on && border==focus) return;
            accent=colour; lit=on; border=focus;
            repaint();
        }
        void paintButton(juce::Graphics& g,bool over,bool down) override
        {
            const auto r=getLocalBounds().toFloat().reduced(1);
            g.setColour(juce::Colour(over || down ? 0xff38383c : 0xff212124));
            g.fillRoundedRectangle(r,5);
            if (lit)
            {
                g.setColour(accent.withAlpha(.19f));
                g.fillRoundedRectangle(r,5);
            }
            if (border || hasKeyboardFocus(false))
            {
                g.setColour(border ? accent : juce::Colours::white);
                g.drawRoundedRectangle(r,5,1.3f);
            }
            g.setColour(lit || border ? accent : juce::Colour(0xffc7c7cd));
            g.setFont(ui::sansFont(15.f));
            g.drawText(getButtonText(),getLocalBounds(),juce::Justification::centred);
        }
    private:
        juce::Colour accent{0xffeeeeee};
        bool lit{}, border{};
    };
    class Switch final : public juce::TextButton
    {
    public:
        void paintButton(juce::Graphics& g,bool over,bool) override
        {
            const auto r=juce::Rectangle<float>(11,11).withCentre(getLocalBounds().toFloat().getCentre());
            g.setColour(over || hasKeyboardFocus(false) ? juce::Colours::white :
                        getToggleState() ? findColour(juce::TextButton::buttonOnColourId) : juce::Colour(0xff85858c));
            if (getToggleState()) g.fillEllipse(r);
            else g.drawEllipse(r,1.5f);
        }
    };
    std::array<Chip,8> nodes;
    std::array<Switch,8> power;
    std::array<Chip,3> regional, broad;
    std::array<Chip,6> factors;
    juce::Label brand,pending;
    juce::TextButton pre{"Pre"},post{"Post"},eqOff{"Bypass EQ"},satOff{"Bypass Sat"};
    static constexpr std::array choices{saturation::Model::tape8,saturation::Model::tape9,saturation::Model::symmetric};

    void changed()
    {
        processor.updateHostDisplay(juce::AudioProcessorListener::ChangeDetails{}.withNonParameterStateChanged(true));
        refresh();
    }
    void analyzer()
    {
        graph.traces(pre.getToggleState(),post.getToggleState());
        graph.listen(!showingEq && (pre.getToggleState() || post.getToggleState()) ? &controls : nullptr);
    }
    void initStrips()
    {
        brand.setText("Vibe Q",juce::dontSendNotification);
        brand.setFont(juce::Font(ui::sansFont(26.f)));
        pending.setColour(juce::Label::textColourId,juce::Colour(ui::graph::combined));
        for (auto* l : {&frequencyLabel,&driveLabel,&mixLabel,&qLabel,&globalDriveLabel,&globalMixLabel,&held,&pending})
            l->setFont(juce::Font(ui::sansFont(14.f)));
        for (auto* b : {&pre,&post,&eqOff,&satOff})
        {
            b->setClickingTogglesState(true);
            b->setName(b->getButtonText());
            b->setColour(juce::TextButton::buttonColourId,juce::Colour(0xff242428));
            b->setColour(juce::TextButton::buttonOnColourId,juce::Colour(b==&pre || b==&post ? 0xff525259 : 0xff914a33));
            addAndMakeVisible(*b);
        }
        pre.setToggleState(true,juce::dontSendNotification);
        pre.onClick=post.onClick=[this]{ analyzer(); };
        eqOff.onClick=[this]{ controls.bypassEq(eqOff.getToggleState()); changed(); };
        satOff.onClick=[this]{ controls.edit([&](auto& s){ s.neutral=satOff.getToggleState(); }); changed(); };
        compensation.setButtonText("Auto Gain");
        copy.setButtonText("Copy");
        paste.setButtonText("Paste");
        addAndMakeVisible(brand);
        addAndMakeVisible(pending);
        for (unsigned j=0;j<3;++j)
        {
            for (auto* b : {&regional[j],&broad[j]})
            {
                b->setButtonText(j==0 ? "Tape 8" : j==1 ? "Tape 9" : "tanh");
                b->setName((b==&regional[j] ? juce::String("Region ") : juce::String("Global "))+b->getButtonText());
                addAndMakeVisible(*b);
            }
            regional[j].onClick=[this,j]{ edit([&](auto& b){ b.model=choices[j]; }); changed(); };
            broad[j].onClick=[this,j]{ controls.edit([&](auto& s){ s.regions[0].model=choices[j]; }); changed(); };
        }
        for (unsigned j=0;j<factors.size();++j)
        {
            auto& b=factors[j];
            b.setButtonText(juce::String(1u<<j)+juce::String::charToString(0xd7));
            b.setName("Quality "+juce::String(1u<<j));
            b.onClick=[this,j]{ controls.edit([&](auto& s){s.level=j;}); changed(); };
            addAndMakeVisible(b);
        }
        for (unsigned j=0;j<8;++j)
        {
            auto& b=power[j];
            b.setName("Toggle region "+juce::String(j+1));
            b.setTooltip("Enable or disable region "+juce::String(j+1));
            b.onClick=[this,j]
            {
                controls.edit([&](auto& s){ auto& r=s.regions[j+1]; r.enabled=!r.enabled; });
                changed();
            };
            addAndMakeVisible(b);
        }
    }

    juce::ToggleButton globalOn{"Global"};
    juce::ComboBox globalModel;
    juce::Slider globalDrive, globalMix;
    juce::Label globalDriveLabel, globalMixLabel, hint;
    juce::TextButton more{"Advanced"};
    unsigned detailIndex() const { return slot.getSelectedId()==1 ? 0u : selected; }

    void choose(unsigned index)
    {
        selected = index;
        slot.setSelectedId(int(index+1),juce::dontSendNotification);
        refreshRegion();
    }

    void initGraph(const juce::StringArray& labels)
    {
        initStrips();
        selected=1;
        slot.clear(juce::dontSendNotification);
        slot.addItem("Global",1);
        for (unsigned i=1;i<=8;++i)
        {
            auto& button = nodes[i-1];
            button.setButtonText(juce::String(i));
            button.setName("Region "+juce::String(i));
            button.onClick = [this,i]{ choose(i); };
            slot.addItem("Region "+juce::String(i),int(i+1));
        }
        slot.setSelectedId(2,juce::dontSendNotification);
        slot.onChange = [this]
        {
            if (slot.getSelectedId()>1) choose(unsigned(slot.getSelectedId()-1));
            else refreshRegion();
        };
        more.setClickingTogglesState(true);
        more.onClick = [this]{ resized(); refreshRegion(); };
        globalModel.setName("Global model");
        globalModel.addSectionHeading("Candidates");
        for (int id : {8,9,2}) globalModel.addItem(labels[id-1],id);
        globalModel.addSeparator();
        for (int id : {1,3,4,5,6,7}) globalModel.addItem(labels[id-1],id);
        globalOn.setName("Global enabled");
        globalOn.onClick = [this]{ controls.edit([&](auto& s){ s.regions[0].enabled=globalOn.getToggleState(); }); refreshRegion(); };
        globalModel.onChange = [this]{ controls.edit([&](auto& s){ s.regions[0].model=saturation::Model(globalModel.getSelectedId()-1); }); refreshRegion(); };
        setup(globalDrive,globalDriveLabel,"Drive",-36,30,.1," dB");
        setup(globalMix,globalMixLabel,"Mix",0,100,.1,"%");
        globalDrive.setName("Global drive");
        globalMix.setName("Global mix");
        globalDrive.onValueChange = [this]{ controls.edit([&](auto& s){ s.regions[0].driveDb=float(globalDrive.getValue()); }); };
        globalMix.onValueChange = [this]{ controls.edit([&](auto& s){ s.regions[0].mix=float(globalMix.getValue()/100.); }); };
        graph.select = [this](unsigned i){ choose(i); };
        graph.moveNode = [this](unsigned i,float hz,float db,bool toggle)
        {
            controls.edit([&](auto& s)
            {
                auto& b = s.regions[i];
                b.frequency=hz;
                b.driveDb=db;
                if (toggle) b.enabled=!b.enabled;
            });
            refreshRegion();
        };
        graph.setWidth = [this](unsigned i,float value)
        {
            controls.edit([&](auto& s){ s.regions[i].q=value; });
            refreshRegion();
        };
        for (auto* slider : {&frequency,&drive,&q,&mix,&globalDrive,&globalMix})
        {
            slider->setTextBoxStyle(juce::Slider::TextBoxRight,false,76,25);
            slider->setColour(juce::Slider::textBoxOutlineColourId,juce::Colour(0xff39393e));
            slider->setColour(juce::Slider::trackColourId,juce::Colour(ui::graph::combined));
            slider->setColour(juce::Slider::thumbColourId,juce::Colour(ui::graph::combined));
        }
        for (auto* combo : {&globalModel,&quality,&slot,&model,&placement,&architecture,&mapping,&bulk,&preset})
        {
            combo->setColour(juce::ComboBox::backgroundColourId,juce::Colour(0xff19191c));
            combo->setColour(juce::ComboBox::outlineColourId,juce::Colour(0xff45454c));
        }
        for (auto* button : {&eqButton,&satButton,&copy,&paste,&undoEdit,&redoEdit,&match,&more})
        {
            button->setColour(juce::TextButton::buttonColourId,juce::Colour(0xff242428));
            button->setColour(juce::TextButton::buttonOnColourId,juce::Colour(0xff51452b));
        }
        frequencyLabel.setText("Freq",juce::dontSendNotification);
        hint.setColour(juce::Label::textColourId,juce::Colour(0xffc5c5ce));
        credits.setColour(juce::Label::textColourId,juce::Colour(0xff98989f));
        credits.setFont(juce::Font(juce::FontOptions(12.f)));
        for (auto* c : std::initializer_list<juce::Component*>{&graph,&globalOn,&globalModel,&globalDrive,
             &globalMix,&globalDriveLabel,&globalMixLabel,&hint,&more}) addAndMakeVisible(*c);
        for (auto& b : nodes) addAndMakeVisible(b);
    }

    void layoutGraph(juce::Rectangle<int> area)
    {
        auto top=area.removeFromTop(49).reduced(12,6);
        brand.setBounds(top.removeFromLeft(93));
        eqButton.setBounds(top.removeFromLeft(53).reduced(2));
        satButton.setBounds(top.removeFromLeft(100).reduced(2));
        top.removeFromLeft(10);
        eqOff.setBounds(top.removeFromLeft(94).reduced(2));
        satOff.setBounds(top.removeFromLeft(98).reduced(2));
        more.setBounds(top.removeFromRight(89).reduced(2));
        for (auto* b : {&redoEdit,&undoEdit,&paste,&copy})
            b->setBounds(top.removeFromRight(56).reduced(2));
        auto message=area.removeFromTop(19).reduced(14,0);
        overload.setBounds(message.removeFromRight(194));
        clipboardStatus.setBounds(message);
        eq->setBounds(area);
        auto panel=area.reduced(12,2);
        auto bar=panel.removeFromTop(35);
        pre.setBounds(bar.removeFromLeft(48).reduced(1,2));
        post.setBounds(bar.removeFromLeft(51).reduced(1,2));
        bar.removeFromLeft(12);
        for (auto& b : factors) b.setBounds(bar.removeFromLeft(41).reduced(1));
        pending.setBounds(bar.removeFromLeft(94));
        compensation.setBounds(bar.removeFromLeft(104));
        match.setBounds(bar.removeFromLeft(63).reduced(2));
        held.setBounds(bar);
        auto global=panel.removeFromTop(38);
        globalOn.setBounds(global.removeFromLeft(83));
        for (auto& b : broad) b.setBounds(global.removeFromLeft(70).reduced(1,2));
        global.removeFromLeft(14);
        const auto field = [](juce::Rectangle<int> r,juce::Label& l,juce::Slider& s,int width)
        {
            l.setBounds(r.removeFromLeft(width));
            s.setBounds(r.reduced(3,2));
        };
        field(global.removeFromLeft(global.getWidth()/2),globalDriveLabel,globalDrive,50);
        field(global,globalMixLabel,globalMix,39);
        panel.removeFromTop(5);
        if (more.getToggleState())
        {
            auto info=panel.removeFromBottom(21);
            title.setBounds(info.removeFromLeft(370));
            credits.setBounds(info);
            auto settings=panel.removeFromBottom(31);
            preset.setBounds(settings.removeFromLeft(176).reduced(2));
            bulk.setBounds(settings.removeFromLeft(290).reduced(2));
            status.setBounds(settings);
            auto detail=panel.removeFromBottom(31);
            slot.setBounds(detail.removeFromLeft(107).reduced(2));
            architecture.setBounds(detail.removeFromLeft(177).reduced(2));
            mapping.setBounds(detail.removeFromLeft(194).reduced(2));
            stageGains.setBounds(detail);
            auto models=panel.removeFromBottom(31);
            globalModel.setBounds(models.removeFromLeft(182).reduced(2));
            model.setBounds(models.removeFromLeft(196).reduced(2));
            hint.setBounds(models);
        }
        auto values=panel.removeFromBottom(43);
        const auto w=values.getWidth()/4;
        field(values.removeFromLeft(w),frequencyLabel,frequency,44);
        field(values.removeFromLeft(w),driveLabel,drive,50);
        field(values.removeFromLeft(w),qLabel,q,23);
        field(values,mixLabel,mix,39);
        auto row=panel.removeFromBottom(39);
        const int nodeWidth=std::min(62,(row.getWidth()-335)/8);
        for (unsigned j=0;j<8;++j)
        {
            auto cell=row.removeFromLeft(nodeWidth).reduced(1,2);
            power[j].setBounds(cell.removeFromLeft(21));
            nodes[j].setBounds(cell);
        }
        placement.setBounds(row.removeFromRight(106).reduced(2));
        for (auto& b : regional) b.setBounds(row.removeFromLeft(70).reduced(1,3));
        graph.setBounds(panel.withTrimmedBottom(6));
    }
    void refreshGraph(const Settings& s)
    {
        const auto& global = s.regions[0];
        globalOn.setToggleState(global.enabled,juce::dontSendNotification);
        globalModel.setSelectedId(int(global.model)+1,juce::dontSendNotification);
        globalDrive.setEnabled(!saturation::airwindows(global.model) || global.tapeOptions.mapping<tape::Mapping::anchorA);
        if (!globalDrive.isMouseButtonDown()) globalDrive.setValue(global.driveDb,juce::dontSendNotification);
        if (!globalMix.isMouseButtonDown()) globalMix.setValue(100.*global.mix,juce::dontSendNotification);
        const auto c=RegionGraph::ink(s.regions[selected].model);
        const auto activeFactor=activeQuality.load();
        const auto gold=juce::Colour(ui::graph::combined);
        for (unsigned j=0;j<factors.size();++j)
            factors[j].style(gold,j==activeFactor,j==s.level && activeFactor!=s.level);
        pending.setText(activeFactor==s.level ? juce::String{} : factors[s.level].getButtonText()+" pending",juce::dontSendNotification);
        for (unsigned j=0;j<choices.size();++j)
        {
            const auto ink=RegionGraph::ink(choices[j]);
            regional[j].style(ink,s.regions[selected].model==choices[j]);
            broad[j].style(ink,global.model==choices[j]);
        }
        for (auto* slider : {&globalDrive,&globalMix})
            if (const auto ink=RegionGraph::ink(global.model); slider->findColour(juce::Slider::thumbColourId)!=ink)
            {
                slider->setColour(juce::Slider::trackColourId,ink);
                slider->setColour(juce::Slider::thumbColourId,ink);
            }
        for (unsigned i=1;i<=8;++i)
        {
            auto& button=nodes[i-1];
            const bool active=s.regions[i].enabled && !s.neutral;
            const auto ink=RegionGraph::ink(s.regions[i].model);
            button.style(ink,active,i==selected);
            auto& sw=power[i-1];
            if (sw.findColour(juce::TextButton::buttonOnColourId)!=ink)
                sw.setColour(juce::TextButton::buttonOnColourId,ink);
            sw.setToggleState(s.regions[i].enabled,juce::dontSendNotification);
        }
        for (auto* slider : {&frequency,&drive,&q,&mix})
            if (slider->findColour(juce::Slider::thumbColourId)!=c)
            {
                slider->setColour(juce::Slider::trackColourId,c);
                slider->setColour(juce::Slider::thumbColourId,c);
            }
        const bool details=!showingEq && more.getToggleState();
        for (auto* comp : std::initializer_list<juce::Component*>{&slot,&bulk,&credits,&preset,&title,&status,&model,&globalModel,&hint})
            comp->setVisible(details);
        enabled.setVisible(false);
        neutral.setVisible(false);
        quality.setVisible(false);
        const auto& r=s.regions[selected];
        const auto rate=processor.getSampleRate();
        const auto centre=std::min(double(r.frequency),.45*(rate>0 ? rate : 48000.));
        hint.setText("Global and region "+juce::String(selected)+" models   |   Centre "+juce::String(centre,0)+" Hz",juce::dontSendNotification);
        graph.update(s,selected,rate);
    }
#endif
    static void setup(juce::Slider& slider, juce::Label& label, const juce::String& name,
                      double min, double max, double step, const juce::String& suffix)
    {
        label.setText(name, juce::dontSendNotification);
        slider.setName(name);
        slider.setRange(min, max, step);
        slider.setSliderStyle(juce::Slider::LinearHorizontal);
        slider.setTextValueSuffix(suffix);
    }

    template<class Edit>
    void edit(Edit&& update) { controls.edit([&](auto& s) { update(s.regions[selected]); });
#if WFAW_SATURATION_CANDIDATES
        refreshRegion();
#endif
    }

#if !WFAW_SATURATION_CANDIDATES
    unsigned detailIndex() const { return selected; }
#endif

    void showEq(bool visible)
    {
        eq->setVisible(visible);
        for (auto* component : std::initializer_list<juce::Component*>{
                 &status, &quality, &neutral, &compensation, &match, &held, &slot, &enabled, &model,
                 &placement, &frequency, &q, &drive, &mix, &frequencyLabel, &qLabel, &driveLabel, &mixLabel,
                 &architecture, &mapping, &stageGains, &credits, &overload, &bulk})
            component->setVisible(!visible);
#if WFAW_LIFECYCLE_TELEMETRY
        lifecycleStatus.setVisible(!visible);
#endif
#if WFAW_SATURATION_CANDIDATES
        for (auto* c : std::initializer_list<juce::Component*>{&graph,&globalOn,&globalModel,&globalDrive,
             &globalMix,&globalDriveLabel,&globalMixLabel,&hint,&more}) c->setVisible(!visible);
        for (auto& b : nodes) b.setVisible(!visible);
        satButton.setToggleState(!visible,juce::dontSendNotification);
        eqButton.setToggleState(visible,juce::dontSendNotification);
#endif
        showingEq = visible;
#if WFAW_SATURATION_CANDIDATES
        for (auto& b : power) b.setVisible(!visible);
        for (auto& b : regional) b.setVisible(!visible);
        for (auto& b : broad) b.setVisible(!visible);
        for (auto& b : factors) b.setVisible(!visible);
        for (auto* b : {&pre,&post}) b->setVisible(!visible);
        pending.setVisible(!visible);
        analyzer();
        refreshGraph(controls.saved().settings);
#endif
        if (!visible) refreshRegion();
    }

    void refreshRegion()
    {
        const auto settings = controls.saved().settings;
#if WFAW_SATURATION_CANDIDATES
        refreshGraph(settings);
#endif
        const auto& band = settings.regions[selected];
        model.setSelectedId(int(band.model) + 1, juce::dontSendNotification);
        placement.setSelectedId(int(band.placement) + 1, juce::dontSendNotification);
        enabled.setToggleState(band.enabled, juce::dontSendNotification);
        placement.setEnabled(selected != 0);
        frequency.setEnabled(selected != 0);
        q.setEnabled(selected != 0);
        if (!frequency.isMouseButtonDown()) frequency.setValue(band.frequency, juce::dontSendNotification);
        if (!q.isMouseButtonDown()) q.setValue(band.q, juce::dontSendNotification);
        if (!drive.isMouseButtonDown()) drive.setValue(band.driveDb, juce::dontSendNotification);
        if (!mix.isMouseButtonDown()) mix.setValue(100. * band.mix, juce::dontSendNotification);
        drive.setEnabled(!saturation::airwindows(band.model) || band.tapeOptions.mapping < tape::Mapping::anchorA);
        const auto& detail=settings.regions[detailIndex()];
        const bool tapeSelected=saturation::airwindows(detail.model)
#if WFAW_SATURATION_CANDIDATES
            && more.getToggleState()
#endif
            ;
        architecture.setVisible(!showingEq && tapeSelected);
        mapping.setVisible(!showingEq && tapeSelected);
        stageGains.setVisible(!showingEq && tapeSelected);
        architecture.setItemEnabled(3, detail.model == saturation::Model::tape9);
        architecture.setItemEnabled(4, detail.model == saturation::Model::tape9);
        architecture.setSelectedId(int(detail.tapeOptions.architecture) + 1, juce::dontSendNotification);
        mapping.setSelectedId(int(detail.tapeOptions.mapping) + 1, juce::dontSendNotification);
        if (tapeSelected)
        {
            const auto gains = tape::gains(detail.driveDb, detail.tapeOptions.mapping);
            const auto native = detail.tapeOptions.architecture == tape::Architecture::native;
            const auto active = activeQuality.load();
            const auto actual = native ? juce::String("Native 1x") : active == 0 ? juce::String("Adapted 1x")
                : "Full " + quality.getItemText(int(active));
            stageGains.setText(actual + "  |  Tape x" + juce::String(gains.input, 2) + "  |  Clip "
                + (tape::clips(detail.tapeOptions.mapping) ? "x" + juce::String(gains.clip, 2) : juce::String("off")),
                juce::dontSendNotification);
        }
    }

    void refresh()
    {
        const auto state = controls.saved();
        const auto active = activeQuality.load();
        quality.setSelectedId(int(state.settings.level) + 1, juce::dontSendNotification);
#if WFAW_SATURATION_CANDIDATES
        eqOff.setToggleState(state.eqBypass,juce::dontSendNotification);
        satOff.setToggleState(state.settings.neutral,juce::dontSendNotification);
#endif
        const auto pendingChange = active != state.settings.level;
        status.setText("138 samples  |  Active " + quality.getItemText(int(active))
            + "  |  Requested " + quality.getText() + (pendingChange ? "  |  Pending reprepare" : ""), juce::dontSendNotification);
        neutral.setToggleState(state.settings.neutral, juce::dontSendNotification);
        compensation.setToggleState(state.settings.compensation, juce::dontSendNotification);
        constexpr const char* labels[]{"", "Preparing capture", "Capturing", "Matched", "Insufficient signal", "Canceled",
            "Match limit reached", "Neutral is enabled", "Quality pending", "Transport interrupted", "Saturation edited",
            "EQ or static gain edited", "Bypass active", "Audition active", "External detector missing",
            "Offline processing", "Invalid signal"};
        const auto matchState = unsigned(controls.status());
        const auto capped = std::abs(state.held) >= saturation::matchLimitDb ? " (limit)  " : "  ";
        held.setText("Held " + juce::String(state.held, 2) + " dB" + capped + labels[matchState], juce::dontSendNotification);
        overload.setText(controls.overload() ? "Output peak above 0 dBFS" : "", juce::dontSendNotification);
#if WFAW_LIFECYCLE_TELEMETRY
        lifecycleStatus.setText(juce::String(lifecycle::summary(lifecycleSource.lifecycleSnapshot()).c_str()),
                                juce::dontSendNotification);
#endif
        undoEdit.setEnabled(history.canUndo());
        redoEdit.setEnabled(history.canRedo());
        refreshRegion();
    }

    void timerCallback() override
    {
        if (!isShowing()) return;
#if WFAW_SATURATION_CANDIDATES
        if (!showingEq) graph.pull();
        if (++refreshTick%3) return;
#endif
        refresh();
    }
    unsigned refreshTick{};

    juce::AudioProcessor& processor;
    std::unique_ptr<juce::AudioProcessorEditor> eq;
    Port& controls;
    std::atomic<unsigned>& activeQuality;
#if WFAW_LIFECYCLE_TELEMETRY
    const lifecycle::Source& lifecycleSource;
    juce::Label lifecycleStatus;
#endif
    unsigned selected{};
    bool showingEq{};
    juce::UndoManager history;
    juce::Label title, status, held, frequencyLabel, qLabel, driveLabel, mixLabel;
    juce::Label stageGains, credits, clipboardStatus, overload;
    juce::TextButton eqButton{"EQ"}, satButton{"Saturation"}, match{"Match"};
    juce::ToggleButton neutral{"Neutral"}, compensation{"Saturation Auto Gain"}, enabled{"Enable"};
    juce::TextButton copy{"Copy Settings"}, paste{"Paste Settings"}, undoEdit{"Undo"}, redoEdit{"Redo"};
    juce::ComboBox quality, slot, model, placement, architecture, mapping, preset, bulk;
    juce::Slider frequency, q, drive, mix;
};

} // namespace wfaw::saturation_diagnostic
