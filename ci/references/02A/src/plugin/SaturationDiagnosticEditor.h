#pragma once

#include "SaturationPresets.h"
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
#if WFAW_LIFECYCLE_TELEMETRY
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
        model.addItemList({"Neutral", "Symmetric tanh", "Biased tanh", "Loaded plate (historical)",
                           "Frequency-dependent tape", "Dynamic tape (native, historical)",
                           "Dynamic tape (high-rate, historical)", "Tape 8", "Tape 9"}, 1);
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
        architecture.onChange = [this] { edit([&](auto& b)
            { b.tapeOptions.architecture = tape::Architecture(architecture.getSelectedId() - 1); }); };
        mapping.onChange = [this] { edit([&](auto& b)
            { b.tapeOptions.mapping = tape::Mapping(mapping.getSelectedId() - 1); }); };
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
            const auto applied = presets::bulk(processor, this->controls, history, selected, presets::Field(id - 1));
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
        const auto initialWidth = eq->getWidth(), initialHeight = eq->getHeight();
        setResizable(true, true);
        setResizeLimits(800, 574, 1500, 1034);
        setSize(initialWidth, initialHeight + 88);
        showEq(false);
        refresh();
        startTimerHz(12);
    }

    void paint(juce::Graphics& graphics) override { graphics.fillAll(juce::Colours::black); }

    void resized() override
    {
        auto area = getLocalBounds();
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
    }

private:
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
    void edit(Edit&& update) { controls.edit([&](auto& s) { update(s.regions[selected]); }); }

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
        showingEq = visible;
        if (!visible) refreshRegion();
    }

    void refreshRegion()
    {
        const auto band = controls.saved().settings.regions[selected];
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
        const auto tapeSelected = saturation::airwindows(band.model);
        architecture.setVisible(!showingEq && tapeSelected);
        mapping.setVisible(!showingEq && tapeSelected);
        stageGains.setVisible(!showingEq && tapeSelected);
        drive.setEnabled(!tapeSelected || band.tapeOptions.mapping < tape::Mapping::anchorA);
        architecture.setItemEnabled(3, band.model == saturation::Model::tape9);
        architecture.setItemEnabled(4, band.model == saturation::Model::tape9);
        architecture.setSelectedId(int(band.tapeOptions.architecture) + 1, juce::dontSendNotification);
        mapping.setSelectedId(int(band.tapeOptions.mapping) + 1, juce::dontSendNotification);
        if (tapeSelected)
        {
            const auto gains = tape::gains(band.driveDb, band.tapeOptions.mapping);
            const auto native = band.tapeOptions.architecture == tape::Architecture::native;
            const auto active = activeQuality.load();
            const auto actual = native ? juce::String("Native 1x") : active == 0 ? juce::String("Adapted 1x")
                : "Full " + quality.getItemText(int(active));
            stageGains.setText(actual + "  |  Tape x" + juce::String(gains.input, 2) + "  |  Clip "
                + (tape::clips(band.tapeOptions.mapping) ? "x" + juce::String(gains.clip, 2) : juce::String("off")),
                juce::dontSendNotification);
        }
    }

    void refresh()
    {
        const auto state = controls.saved();
        const auto active = activeQuality.load();
        quality.setSelectedId(int(state.settings.level) + 1, juce::dontSendNotification);
        const auto pending = active != state.settings.level;
        status.setText("138 samples  |  Active " + quality.getItemText(int(active))
            + "  |  Requested " + quality.getText() + (pending ? "  |  Pending reprepare" : ""), juce::dontSendNotification);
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

    void timerCallback() override { if (isShowing()) refresh(); }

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
