#pragma once
#include "ResponseSource.h"
#include "BuildInfo.h"

#include "EditorEdits.h"
#include "EqControls.h"
#include "AutoGainRuntime.h"
#include "GraphWorkspace.h"
#include "MusicalPitch.h"
#include "SpectrumWorker.h"
#include "SpectrumGrab.h"
#include "AuditionControl.h"
#include <atomic>
#include <bitset>
#include <memory>
#include <stdexcept>
#include <tuple>
#include <utility>
#if JUCE_WINDOWS
 #ifndef NOMINMAX
  #define NOMINMAX
 #endif
 #include <windows.h>
 #include <commctrl.h>
#endif

namespace wfaw::ui
{
namespace grab = analysis::grab;

struct EditorSnapshot
{
    dsp::EqTargets targets;
    double sampleRate = 0;
    std::uint64_t revision = 0;
    double outputGainDb = 0;
    bool autoGain = false;
    gain::GainView gainView;
    unsigned channels = 2;
    unsigned auxChannels = 0;
};

class EqEditor final : public juce::AudioProcessorEditor, private juce::Timer
{
    using Read = std::function<std::optional<EditorSnapshot>()>;
    using Changes = EditorEdits::Changes;
    using Point = juce::Point<float>;
    static constexpr auto slotCount = dsp::bandCount;
    static constexpr auto gold = graph::combined;

    class LearnButton final : public juce::TextButton
    {
    public:
        enum class Face { ready, capturing, success, insufficient };
        bool hitTest(int x, int y) override
        {
           #if WFAW_SATURATION_CANDIDATES
            return juce::TextButton::hitTest(x,y);
           #else
            return juce::TextButton::hitTest(x, y)
                && getLocalBounds().toFloat().getCentre().getDistanceFrom({x + .5f, y + .5f}) <= 9.5f;
           #endif
        }
        void setFace(Face next, juce::Colour bandColour, float fraction)
        {
            if (face == next && accent == bandColour && progress == fraction) return;
            face = next;
            accent = bandColour;
            progress = fraction;
            if (face == Face::capturing)
                setDescription("Capture progress " + juce::String(juce::roundToInt(progress * 100.f)) + "%");
            else if (face == Face::success)
                setDescription("Threshold learned");
            else if (face == Face::insufficient)
                setDescription("Not enough signal");
            else
                setDescription({});
            repaint();
        }
        void paintButton(juce::Graphics& g, bool hovered, bool down) override
        {
            const auto center = getLocalBounds().toFloat().getCentre();
            const auto disc = juce::Rectangle<float>(18, 18).withCentre(center);
            g.setColour(juce::Colour(down ? 0xff404045 : hovered || hasKeyboardFocus(false) ? 0xff36363b : 0xff28282d));
            g.fillEllipse(disc);
            const auto ink = juce::Colour(isEnabled() ? 0xffe6e6e9 : 0xff777780);
            g.setColour(ink);
            juce::Path glyph;
            const auto y = center.y;
            const auto x = center.x;
            switch (face)
            {
                case Face::capturing:
                {
                    g.fillRect(juce::Rectangle<float>(5.f, 5.f).withCentre(center));
                    juce::Path ring;
                    ring.addCentredArc(x, y, 8.f, 8.f, 0.f, 0.f, juce::MathConstants<float>::twoPi * progress, true);
                    g.setColour(accent);
                    g.strokePath(ring, juce::PathStrokeType(1.3f));
                    return;
                }
                case Face::success:
                    g.setColour(accent);
                    glyph.startNewSubPath(x - 4, y);
                    glyph.lineTo(x - 1, y + 3);
                    glyph.lineTo(x + 4, y - 3);
                    break;
                case Face::insufficient:
                    glyph.startNewSubPath(x - 4, y);
                    glyph.lineTo(x + 4, y);
                    break;
                case Face::ready:
                {
                    constexpr float dashes[]{1.5f, 1.4f};
                    const auto ready = isEnabled() ? accent.brighter(hovered || down ? .2f : 0.f) : ink;
                    g.setColour(ready.withAlpha(isEnabled() ? .9f : .45f));
                    g.drawEllipse(disc.reduced(.5f), 1.f);
                    g.setColour(ready.withAlpha(.72f));
                    g.drawDashedLine({x - 6, y, x + 6, y}, dashes, 2, .8f);
                    g.setColour(ready);
                    glyph.startNewSubPath(x - 6, y + 3);
                    glyph.lineTo(x - 3, y + 1);
                    glyph.lineTo(x - 1, y + 3);
                    glyph.lineTo(x + 1, y - 5);
                    glyph.lineTo(x + 3, y + 3);
                    glyph.lineTo(x + 6, y + 1);
                    break;
                }
            }
            g.strokePath(glyph, juce::PathStrokeType(1.2f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        }
    private:
        Face face = Face::ready;
        juce::Colour accent;
        float progress = 0.f;
    };

    class SlotButton final : public juce::TextButton
    {
    public:
        std::function<bool(const juce::KeyPress&)> handleKey;
        void setAccent(juce::Colour next) { if (accent != next) { accent = next; repaint(); } }
        void setCaptionSize(float next) noexcept { captionSize = next; }
        void paintButton(juce::Graphics& g, bool highlighted, bool pressed) override
        {
           #if WFAW_SATURATION_CANDIDATES
            if (getButtonText().isEmpty())
            {
                if (highlighted || pressed || hasKeyboardFocus(false))
                {
                    g.setColour(accent.withAlpha(.7f));
                    g.fillRoundedRectangle(getLocalBounds().toFloat().withSizeKeepingCentre(24.f,2.f),1.f);
                }
                return;
            }
           #endif
            if (getToggleState() || highlighted || pressed || hasKeyboardFocus(false))
            {
                g.setColour(accent.withAlpha(getToggleState() ? 0.14f : 0.10f));
                g.fillRoundedRectangle(getLocalBounds().toFloat().reduced(1), 5.0f);
            }
           #if WFAW_SATURATION_CANDIDATES
            g.setColour(visualTextInk(accent));
            g.setFont(visualFont(*this,captionSize,VisualKey::panelType,juce::Font::bold,float(getHeight()-2)));
            g.setFont(fitVisualText(g.getCurrentFont(),getButtonText(),getWidth()-5));
            g.drawFittedText(getButtonText(), getLocalBounds().reduced(2, 0), juce::Justification::centred, 1, .7f);
           #else
            g.setColour(accent);
            g.setFont(visualFont(*this,captionSize,VisualKey::panelType,juce::Font::bold,float(getHeight()-2)));
            g.drawText(getButtonText(), getLocalBounds().reduced(2, 0), juce::Justification::centred);
           #endif
        }
        bool keyPressed(const juce::KeyPress& key) override
        {
            return (handleKey && handleKey(key)) || TextButton::keyPressed(key);
        }
    private:
        juce::Colour accent{juce::Colours::white};
        float captionSize = 17.0f;
    };

    class RangeButton final : public juce::TextButton
    {
    public:
        void useRangeFocus() noexcept { rangeFocus = true; }
        void paintButton(juce::Graphics& g, bool highlighted, bool pressed) override
        {
            const auto bounds = getLocalBounds();
            if (getToggleState() || (!rangeFocus && hasKeyboardFocus(false)))
            {
                g.setColour(juce::Colour(getToggleState() ? (hasKeyboardFocus(false) ? 0xff333336 : 0xff262629)
                                                        : 0xff19191c));
                g.fillRoundedRectangle(bounds.toFloat().reduced(2, 2), 11.0f);
            }
            g.setColour(getToggleState() || highlighted || pressed || hasKeyboardFocus(false)
                            ? juce::Colours::white : juce::Colour(0xffacacb2));
           #if WFAW_SATURATION_CANDIDATES
            g.setFont(visualFont(*this,rangeFocus ? 14.5f : 17.5f,
                                 rangeFocus ? VisualKey::axisType : VisualKey::toolbarType,
                                 juce::Font::bold,float(getHeight()-2)));
            g.setFont(fitVisualText(g.getCurrentFont(),getButtonText(),getWidth()-3));
           #else
            g.setFont(visualFont(*this,17.5f,VisualKey::toolbarType,juce::Font::bold,float(getHeight()-2)));
           #endif
            g.drawText(getButtonText(), bounds, juce::Justification::centred);
        }
    private:
        bool rangeFocus = false;
    };

    class QuietButton final : public juce::TextButton
    {
    public:
        using TextButton::TextButton;
        void paintButton(juce::Graphics& g, bool hovered, bool pressed) override
        {
            const auto focused = hasKeyboardFocus(false);
            g.setColour(juce::Colour(focused || pressed ? 0xff38383c : hovered ? 0xff2b2b2e : 0xff202024));
            g.fillRoundedRectangle(getLocalBounds().toFloat().reduced(1), 6.0f);
            g.setColour(isEnabled() ? juce::Colours::white : juce::Colour(0xff89898d));
            g.setFont(visualFont(*this,16.f,VisualKey::toolbarType,juce::Font::bold,float(getHeight()-2)));
           #if WFAW_SATURATION_CANDIDATES
            g.setFont(fitVisualText(g.getCurrentFont(),getButtonText(),getWidth()-3));
           #endif
            g.drawText(getButtonText(), getLocalBounds(), juce::Justification::centred);
        }
    };

    class SubtleToggle final : public VisualToggle
    {
    public:
        using VisualToggle::VisualToggle;
        void paintButton(juce::Graphics& g, bool hovered, bool pressed) override
        {
            if (hasKeyboardFocus(false))
            {
                g.setColour(juce::Colour(0xff202023));
                g.fillRoundedRectangle(getLocalBounds().toFloat().reduced(1), 5.0f);
            }
            VisualToggle::paintButton(g, hovered, pressed);
        }
    };

    class NumericLook final : public juce::LookAndFeel_V4
    {
    public:
        void drawRotarySlider(juce::Graphics& g, int x, int y, int width, int height,
                              float, float, float, juce::Slider& slider) override
        {
            const auto tint = slider.isEnabled() ? juce::Colour(0xff88888e) : juce::Colour(0xff444449);
            g.setColour(tint);
            const auto cx = x + width * 0.5f;
            const auto cy = y + height * 0.5f;
            for (int offset : {-5, 0, 5})
                g.fillEllipse(cx - 1.4f, cy + offset - 1.4f, 2.8f, 2.8f);
        }
    };

    class EnableDot final : public juce::ToggleButton
    {
    public:
        void setAccent(juce::Colour value) { accent = value; repaint(); }
        void paintButton(juce::Graphics& g, bool highlighted, bool pressed) override
        {
           #if WFAW_SATURATION_CANDIDATES
            paintActivation(g,*this,accent,highlighted || pressed);
            return;
           #endif
            auto circle = getLocalBounds().toFloat().withSizeKeepingCentre(14.f*visualDesign(*this).ratio(VisualKey::dot),
                                                                     14.f*visualDesign(*this).ratio(VisualKey::dot));
            if (hasKeyboardFocus(false))
            {
                g.setColour(accent.withAlpha(0.15f));
                g.fillEllipse(circle.expanded(3));
            }
            g.setColour(accent.withMultipliedAlpha(isEnabled() ? 1.0f : 0.4f));
            if (getToggleState()) g.fillEllipse(circle);
            else g.drawEllipse(circle, 1.6f);
            if (highlighted || pressed)
            {
                g.setColour(juce::Colours::white.withAlpha(0.7f));
                g.drawEllipse(circle.expanded(2), 1.0f);
            }
        }
    private:
        juce::Colour accent{juce::Colours::white};
    };

    class AuditionButton final : public juce::ToggleButton
    {
    public:
        AuditionButton() : ToggleButton("Audition") {}

        void paintButton(juce::Graphics& g, bool hovered, bool down) override
        {
            const auto box = getLocalBounds().toFloat().reduced(3, 6);
            const auto tint = getToggleState() ? juce::Colour(gold) : juce::Colour(0xffc9c9d0);
            if (getToggleState() || hovered || down || hasKeyboardFocus(false))
            {
                g.setColour(tint.withAlpha(getToggleState() ? 0.16f : 0.09f));
                g.fillRoundedRectangle(box, 5.0f);
            }
            g.setColour(tint);
            const auto center = box.getCentre();
            juce::Path arc;
            arc.startNewSubPath(center.x - 7, center.y + 4);
            arc.lineTo(center.x - 7, center.y - 1);
            arc.cubicTo(center.x - 7, center.y - 11, center.x + 7, center.y - 11, center.x + 7, center.y - 1);
            arc.lineTo(center.x + 7, center.y + 4);
            g.strokePath(arc, juce::PathStrokeType(1.8f, juce::PathStrokeType::curved,
                                                  juce::PathStrokeType::rounded));
            g.fillRoundedRectangle(center.x - 9, center.y, 4, 7, 1.3f);
            g.fillRoundedRectangle(center.x + 5, center.y, 4, 7, 1.3f);
        }
    };

public:
    EqEditor(juce::AudioProcessor& processor, Read reader, EditorEdits::Apply apply, DragTrace& diagnosticTrace,
             analysis::TapRing<>& spectrumTap, std::atomic_bool& spectrumClaim,
             analysis::TapRing<>& auxiliaryTap, std::atomic_bool& auxiliaryClaim, std::atomic<unsigned>& preference,
             audition::Control& listening, GainRange& rangePreference, std::function<void()> matchGain,
             telemetry::ResponseStream& responseStream, learn::Capture& thresholdLearning)
        : AudioProcessorEditor(processor), owner(processor), read(std::move(reader)), trace(diagnosticTrace),
          edits(std::move(apply), trace), tap(spectrumTap), workerClaim(spectrumClaim),
          sidechainTap(auxiliaryTap), sidechainWorkerClaim(auxiliaryClaim), analyzerPreference(preference),
          auditionControl(listening), graphRangePreference(rangePreference), responseReader(responseStream), learning(thresholdLearning)
    {
        setTitle("WfaW Vibe Q equalizer graph");
        setDescription("Tab selects occupied bands. Enter edits values. F6 switches between band navigation and global controls.");
        setWantsKeyboardFocus(true);
        look.setColour(juce::ComboBox::backgroundColourId, juce::Colour(0xff19191c));
        look.setColour(juce::ComboBox::outlineColourId, juce::Colour(0xff55555c));
        look.setColour(juce::ComboBox::focusedOutlineColourId, juce::Colour(gold));
        look.setColour(juce::AlertWindow::backgroundColourId, juce::Colour(0xff19191c));
        look.setColour(juce::AlertWindow::outlineColourId, juce::Colour(0xff45454c));
        look.setDefaultSansSerifTypefaceName(sansFamily());
        setLookAndFeel(&look);

        initLabel(title, "WfaW Vibe Q", 30);
        initButton(buildBadge, "build-phase", 109);
        buildBadge.setCaptionSize(16.0f);
        buildBadge.setAccent(juce::Colour(0xffdedee4));
        buildBadge.setButtonText("Phase " + juce::String(build::phase));
        buildBadge.setTitle("Show build information");
        buildBadge.setWantsKeyboardFocus(true);
        buildBadge.onClick = [this]
        {
            juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::NoIcon,
                "WfaW Vibe Q build information", buildInformation(), "Close", this);
        };
        title.setFont(sansFont(30.0f));
        initLabel(info, {}, 13, "response-info");
        initLabel(selection, {}, 16);
        initLabel(help, {}, 13);
        const auto initialAnalyzer = analyzerPreference.load(std::memory_order_relaxed);
        auto setupAnalyzer = [this](juce::ToggleButton& button, const char* id, const char* label, int order, bool on)
        {
            initButton(button, id, order);
            button.setTitle(label);
            if (&button != &analyzerSidechain) button.setTooltip(label);
            button.setWantsKeyboardFocus(true);
            button.setToggleState(on, juce::dontSendNotification);
            button.onClick = [this, control = &button]
            {
                analyzerPreference.store((analyzerPre.getToggleState() ? 1u : 0u)
                                       | (analyzerPost.getToggleState() ? 2u : 0u)
                                       | (analyzerGrab.getToggleState() ? 4u : 0u)
                                       | (analyzerSidechain.getToggleState() ? 8u : 0u), std::memory_order_relaxed);
                if (control != &analyzerSidechain)
                {
                    resetGrab();
                    updateGrabPeaks();
                }
                if (control != &analyzerGrab) updateSpectrumWorker();
                repaint(graphBounds);
            };
        };
        setupAnalyzer(analyzerPre, "analyzer-pre", "Show pre-EQ spectrum", 18, (initialAnalyzer & 1u) != 0);
        setupAnalyzer(analyzerPost, "analyzer-post", "Show post-EQ spectrum", 19, (initialAnalyzer & 2u) != 0);
        setupAnalyzer(analyzerSidechain, "analyzer-sc", "Show raw sidechain spectrum", 20, (initialAnalyzer & 8u) != 0);
        setupAnalyzer(analyzerGrab, "analyzer-grab", "Enable experimental Spectrum Grab", 21, (initialAnalyzer & 4u) != 0);
        initButton(auditionButton, "audition-mode", 22);
        auditionButton.setWantsKeyboardFocus(true);
        auditionButton.setTitle("Frequency audition");
        auditionButton.setTooltip("Enable frequency audition. Hold an EQ node to listen to its range.");
        auditionButton.onClick = [this] { changeAuditionMode(); };
        for (std::size_t i = 0; i < gainRanges.size(); ++i)
        {
            auto& button = rangeButtons[i];
            button.useRangeFocus();
            const auto range = gainRanges[i];
            const auto text = juce::String::charToString(0x00b1) + juce::String(gainLimit(range));
            initButton(button, "graph-gain-range-" + juce::String(gainLimit(range)), 23 + static_cast<int>(i));
            button.setButtonText(text);
            button.setTitle("EQ graph range " + text + " dB");
            button.setTooltip("Set EQ graph range to " + text + " dB");
            button.setWantsKeyboardFocus(true);
            button.setClickingTogglesState(true);
            button.setRadioGroupId(1, juce::dontSendNotification);
            button.setToggleState(graphRangePreference == range, juce::dontSendNotification);
            button.onClick = [this, range, control = &button]
            {
                if (!control->getToggleState() || graphRangePreference == range) return;
                graphRangePreference = range;
                rebuildGrid();
                rebuildCurves();
                layoutInspector(true);
                repaint(graphBounds);
            };
        }
        for (std::size_t i = 0; i < responseButtons.size(); ++i)
        {
            auto& button = responseButtons[i];
            button.setButtonText(responseNames[i]);
            button.setTitle("Response view " + juce::String(responseNames[i]));
            button.setTooltip(i == 0 ? "Equal-power stereo reference response"
                : i == 1 ? "Total output energy from isolated Left and Right inputs"
                         : "Total output energy from isolated Mid and Side inputs");
            initButton(button, "response-view-" + juce::String(static_cast<int>(i)), 90 + static_cast<int>(i));
            button.setClickingTogglesState(true);
            button.setRadioGroupId(2, juce::dontSendNotification);
            button.setToggleState(i == 0, juce::dontSendNotification);
            button.onClick = [this, i]
            {
                if (!responseButtons[i].getToggleState()) return;
                responseView = i;
                rebuildCurves();
                repaint(graphBounds);
            };
        }
        initOutputGain();
        initButton(autoGainButton, "auto-gain", 29);
        autoGainButton.setTitle("Auto Gain");
        autoGainButton.setWantsKeyboardFocus(true);
        autoGainButton.setTooltip("Hold a learned K-weighted correction and update it after EQ edits.");
        autoGainButton.onClick = [this] { change(parameter("global.autoGain"), autoGainButton.getToggleState() ? 1.0f : 0.0f); };
        initButton(matchButton, "auto-gain-match", 30);
        matchButton.setButtonText("Match");
        matchButton.setTitle("Match Auto Gain");
        matchButton.setTooltip("Recalculate Auto Gain using the current input.");
        matchButton.setWantsKeyboardFocus(true);
        matchButton.onClick = std::move(matchGain);
        initLabel(autoGainStatus, {}, 16, "auto-gain-status");
        initLabel(analyzerStatus, "Analyzer unavailable", 12, "analyzer-status");
        analyzerStatus.setColour(juce::Label::textColourId, juce::Colour(0xffa7a7ad));
        analyzerStatus.setVisible(false);
        initLabel(frequencyLabel, "Frequency", 13);
        initLabel(gainLabel, "Gain", 13);
        initLabel(qLabel, "Q", 13);

        initButton(undoButton, "undo", 1);
        initButton(redoButton, "redo", 2);
        initButton(bypass, "global-bypass", 3);
        initButton(add, "band-add", 4);
        add.setVisible(false);
        initButton(enabled, "band-enabled", 7);
        initButton(remove, "band-remove", 11);
        initButton(deselect, "band-deselect", 12);

        shape.setComponentID("band-shape");
        shape.setExplicitFocusOrder(6);
        shape.addItemList({"Bell", "Low Shelf", "High Shelf", "Low Cut", "High Cut"}, 1);
        addAndMakeVisible(shape);
        initSlider(frequency, "band-frequency", "frequencyHz", 8, " Hz", 1);
        initSlider(gain, "band-gain", "gainDb", 9, " dB", 1);
        initSlider(q, "band-q", "q", 10, {}, 2);
        initLabel(contextPitch, {}, 13, "context-pitch");
        contextPitch.setColour(juce::Label::textColourId, juce::Colour(0xff65d88b));
        initButton(overviewToggle, "overview-toggle", 14);
        initButton(previousPage, "overview-previous", 15);
        initButton(nextPage, "overview-next", 16);
        overviewToggle.setTitle("Collapse band overview");
        overviewToggle.setTooltip("Collapse or expand the band overview");
        previousPage.setTitle("Scroll overview left");
        nextPage.setTitle("Scroll overview right");
        previousPage.setTooltip("Reveal earlier band slots");
        nextPage.setTooltip("Reveal later band slots");
        previousPage.setDescription("Reveal earlier band slots in the overview");
        nextPage.setDescription("Reveal later band slots in the overview");
        initButton(contextPlacement, "context-placement", 0);
        contextPlacement.setVisible(false);
        contextPlacement.onClick = [this]
        {
           #if WFAW_SATURATION_CANDIDATES
            if (inspectorSlot) showPlacementMenu(*inspectorSlot, contextPlacement, false);
           #else
            if (hoveredBand) showPlacementMenu(*hoveredBand, contextPlacement, false);
           #endif
        };
        initInspector();
        overviewToggle.onClick = [this] { overviewOpen = !overviewOpen; resized(); repaint(); };
        previousPage.onClick = [this] { setOverviewStart(overviewStart > 0 ? overviewStart - 1 : 0); };
        nextPage.onClick = [this] { setOverviewStart(overviewStart + 1); };

        for (std::size_t i = 0; i < slots.size(); ++i)
        {
            auto& slot = slots[i];
            initButton(slot, "slot-" + number(i), 5);
            slot.setAccent(colour(i));
            slot.setDescription("Tab selects occupied bands. Enter edits values. F6 switches to global controls. "
                                "Arrow keys adjust frequency and gain. Control Up or Down adjusts Q.");
            slot.setWantsKeyboardFocus(i == focusedSlot);
            slot.onClick = [this, i]
            {
                if (snapshot && !snapshot->targets.bands[i].present)
                {
                    createAt(i, {});
                }
                else
                    select(i, juce::ModifierKeys::getCurrentModifiers().isCtrlDown());
                if (slots[i].isShowing())
                    slots[i].grabKeyboardFocus();
            };
            slot.handleKey = [this, i](const juce::KeyPress& key) { return slotKey(i, key); };
            auto& toggle = overviewEnabled[i];
            initButton(toggle, "overview-enable-" + number(i), 30 + static_cast<int>(i) * 5);
            toggle.setTitle("Band " + number(i) + " enabled");
            toggle.setAccent(colour(i));
           #if WFAW_SATURATION_CANDIDATES
            toggle.setButtonText(number(i));
           #endif
            toggle.setTooltip("Enable or disable band " + number(i));
            toggle.onClick = [this, i]
            {
               #if WFAW_SATURATION_CANDIDATES
                if (!readCurrent() || !snapshot->targets.bands[i].present) return;
               #else
                selectBandControl(i);
               #endif
                change(field(i, "enabled"), toggleState(i) ? 0.0f : 1.0f);
            };
            auto& filter = overviewShape[i];
            filter.setComponentID("overview-shape-" + number(i));
            filter.setExplicitFocusOrder(31 + static_cast<int>(i) * 5);
            filter.setAccent(colour(i));
            filter.setTitle("Band " + number(i) + " filter shape");
            filter.setTooltip("Choose the filter shape for band " + number(i));
            filter.onShapeChosen = [this, i](dsp::FilterShape chosen)
                { change(field(i, "shape"), static_cast<float>(chosen)); };
            filter.makeMenuChoice = [this, i]
            {
                selectBandControl(i);
                return guardedOverviewEdit<dsp::FilterShape>(i, "shape");
            };
            addAndMakeVisible(filter);
            auto& placement = overviewPlacement[i];
            initButton(placement, "overview-placement-" + number(i), 32 + static_cast<int>(i) * 5);
            placement.setAccent(colour(i));
            placement.onClick = [this, i]
            {
                selectBandControl(i);
                showPlacementMenu(i, overviewPlacement[i], true);
            };
            initOverviewField(overviewFrequency[i], i, "frequencyHz", NumericField::Kind::frequency, 22);
            initOverviewField(overviewGain[i], i, "gainDb", NumericField::Kind::gain, 23);
            initOverviewField(overviewQ[i], i, "q", NumericField::Kind::q, 24);
            auto& dynamics = overviewDynamics[i];
            initButton(dynamics, "overview-dynamics-" + number(i), 0);
           #if WFAW_SATURATION_CANDIDATES
            dynamics.setCaptionSize(12.5f);
           #else
            dynamics.setCaptionSize(10.5f);
           #endif
            dynamics.setButtonText("DYN");
            dynamics.setWantsKeyboardFocus(true);
            dynamics.onClick = [this, i]
            {
               #if WFAW_SATURATION_CANDIDATES
                if (!readCurrent()) return;
                const auto& band = snapshot->targets.bands[i];
                if (band.present && (band.dynamics.enabled || dsp::dynamicShape(band.spec.shape)))
                    change(field(i,"dynamicEnabled"),band.dynamics.enabled ? 0.f : 1.f);
               #else
                select(i, false);
                inspectDynamics(i);
                if (detectorField.isEnabled()) detectorField.grabKeyboardFocus();
               #endif
            };
        }

        add.onClick = [this] { create({}); };
        remove.onClick = [this] { deleteSelection(); };
        initButton(resetBand, "band-reset", 17);
        resetBand.setTooltip("Reset all settings of the selected band.");
        resetBand.onClick = [this] { resetSelection(); };
        deselect.onClick = [this] { select(std::nullopt, false); };
        undoButton.onClick = [this] { stepHistory(false); };
        redoButton.onClick = [this] { stepHistory(true); };
        bypass.onClick = [this] { change(parameter("global.bypass"), bypass.getToggleState() ? 1.0f : 0.0f); };
        enabled.onClick = [this]
        {
            if (single()) change(field(*single(), "enabled"), enabled.getToggleState() ? 1.0f : 0.0f);
        };
        shape.onChange = [this]
        {
            if (single() && shape.getSelectedId() > 0)
                change(field(*single(), "shape"), static_cast<float>(shape.getSelectedId() - 1));
        };

       #if WFAW_DRAG_DIAGNOSTICS
        initLabel(diagnosticBadge, "DIAG 2.5 " WFAW_DIAGNOSTIC_BUILD_ID, 13, "drag-diagnostic-build");
        diagnosticBadge.setColour(juce::Label::textColourId, juce::Colour(gold));
        initButton(diagnosticButton, "drag-diagnostic", 13);
        diagnosticButton.onClick = [this] { toggleTrace(); };
        addMouseListener(&routedMouse, true);
       #endif

        setResizable(true, false);
        setResizeLimits(800, 490, 1500, 950);
        setSize(960, 575);
        setOverviewStart(0);
        refresh();
        updateSpectrumWorker();
        ownsAuditionPublisher = !auditionControl.publisher.exchange(true, std::memory_order_acq_rel);
        startTimerHz(30);
    }

    ~EqEditor() override
    {
        stopTimer();
        learning.cancel(learnTicket);
        retireAudition();
        if (ownsAuditionPublisher)
            auditionControl.publisher.store(false, std::memory_order_release);
        resetGrab();
        resetMarquee();
        cancelNumericGestures();
        stopSpectrumWorker();
        stopSidechainWorker();
        traceEnd("editor.destroy");
        edits.finish();
       #if WFAW_DRAG_DIAGNOSTICS
        removeMouseListener(&routedMouse);
        traceFile.stop();
       #endif
        setLookAndFeel(nullptr);
    }

    bool hasLiveSpectrum() const noexcept { return spectrum.valid; }
    bool hasLiveSidechainSpectrum() const noexcept
    {
        return sidechainSpectrum.valid && sidechainSpectrum.stream == sidechainTap.currentStream()
            && sidechainSpectrum.ticket == sidechainTap.captureTicket();
    }
    const dsp::ResponseFrame* liveResponse() const noexcept
    {
        return responseReader.get(juce::Time::getMillisecondCounterHiRes());
    }
    bool displaysLiveDynamics() const noexcept
    {
        if (!displayedFrame || liveCombined.isEmpty() || !snapshot || snapshot->targets.bypass) return false;
        const auto* frame = liveResponse();
        return frame && frame->generation == displayedFrame->generation;
    }
    juce::Rectangle<int> visibleInspectorBounds() const noexcept
    {
        return grabDrag || marquee ? juce::Rectangle<int>{} : panel;
    }
    juce::Rectangle<int> thresholdReadoutBounds() const noexcept { return detectorReadout; }
    void pollDynamics()
    {
        responseReader.poll(juce::Time::getMillisecondCounterHiRes());
        refreshLiveResponse();
    }
    bool hasArmedSpectrumPeak() const { return grabArmed(); }
    bool hasSpectrumGrabPreview() const { return grabGesture.preview().has_value() && grabDragIsCurrent(); }
    bool hasAudibleAudition() const noexcept
    {
        return auditionToken && *auditionToken == auditionControl.requests.currentToken()
            && auditionControl.audibleToken.load(std::memory_order_acquire) == *auditionToken;
    }

   #if WFAW_SATURATION_CANDIDATES
    Point nodeCentre(std::size_t index) const
    {
        return snapshot && index<slotCount && snapshot->targets.bands[index].present ? node(index) : Point{};
    }
    std::optional<std::size_t> hoverNode() const
    {
        if (cursor && !graphDragSource) return nodeHit(*cursor);
        return {};
    }
    juce::ToggleButton& sharedBypass() { return bypass; }
    NumericField& sharedOutput() { return outputGainField; }
    void attachHistory(juce::UndoManager* manager, std::function<void(bool)> navigate,
                       std::function<void()> restored = {})
    {
        edits.sharedHistory = manager;
        navigateHistory = std::move(navigate);
        historyRestored = std::move(restored);
    }
    std::optional<std::uint64_t> syncHistory()
    {
        if (!readCurrent()) return {};
        return snapshot->revision;
    }
    void finishPendingWheel()
    {
        if (wheelSlot) finishInteraction("shared wheel boundary");
    }
    bool prepareHistory()
    {
        if (!readCurrent()) return false;
        finishInteraction("shared history");
        return true;
    }
    void refreshHistoryView() { refresh(); }
    // The native diagnostic runs synchronously on the message thread, without timer dispatch.
    std::uint64_t pollMainSpectrum()
    {
        refreshSpectrum();
        if (!worker || !spectrum.valid || spectrum.stream != tap.currentStream()
            || spectrum.ticket != tap.captureTicket() || spectrum.rate != sampleRate()
            || !analyzerPost.getToggleState()
            || !(*std::max_element(spectrum.post.begin(), spectrum.post.end()) > 1.e-9))
            return 0;
        return spectrum.serial;
    }
    std::uint64_t paintedSpectrum() const { return paintedSerial; }
   #endif
    void resized() override
    {
        resetGrab();
        resetMarquee();
        auto area = getLocalBounds().reduced(12);
        const auto& style = visualDesign(*this);
       #if WFAW_SATURATION_CANDIDATES
        auto header=area.removeFromTop(style.get(VisualKey::toolbarHeight));
        analyzerGrab.setVisible(true);
        bypass.setVisible(true);
        title.setVisible(false);
        buildBadge.setVisible(false);
        undoButton.setVisible(false);
        redoButton.setVisible(false);
       #else
        auto header = area.removeFromTop(42);
        title.setBounds(header.removeFromLeft(149));
        buildBadge.setBounds(header.removeFromLeft(81).reduced(3, 8));
       #endif
        #if WFAW_SATURATION_CANDIDATES
        analyzerPre.setBounds(header.removeFromLeft(66).reduced(2, 3));
        analyzerPost.setBounds(header.removeFromLeft(74).reduced(2, 3));
        analyzerSidechain.setBounds(header.removeFromLeft(58).reduced(2, 3));
        analyzerGrab.setBounds(header.removeFromLeft(74).reduced(2,3));
        #else
        analyzerPre.setBounds(header.removeFromLeft(56).reduced(2, 3));
        analyzerPost.setBounds(header.removeFromLeft(62).reduced(2, 3));
        analyzerSidechain.setBounds(header.removeFromLeft(46).reduced(2, 3));
        #endif
       #if !WFAW_SATURATION_CANDIDATES
        bypass.setBounds(header.removeFromRight(79).reduced(3));
        redoButton.setBounds(header.removeFromRight(49).reduced(3));
        undoButton.setBounds(header.removeFromRight(49).reduced(3));
        analyzerGrab.setBounds(header.removeFromLeft(63).reduced(2, 3));
       #endif
        auditionButton.setBounds(header.removeFromLeft(40));
        #if WFAW_SATURATION_CANDIDATES
        for (auto& button : responseButtons)
            button.setBounds(header.removeFromLeft(50).reduced(1, 5));
        #else
        for (auto& button : responseButtons)
            button.setBounds(header.removeFromLeft(34).reduced(0, 5));
        #endif
        analyzerStatus.setBounds(header);
        info.setBounds({});
        info.setVisible(false);
       #if WFAW_DRAG_DIAGNOSTICS
        diagnosticButton.setBounds({});
        diagnosticBadge.setBounds({});
        diagnosticButton.setVisible(false);
        diagnosticBadge.setVisible(false);
        trace.record({"editor.resize", "resized", -1, getWidth(), getHeight()});
       #endif
        help.setBounds({});
        const auto gap = style.get(VisualKey::graphGap);
        const auto panelExtra = style.get(VisualKey::panelHeight) + 2*style.get(VisualKey::padding)
                              + 2*style.get(VisualKey::lineSpacing) + 3*(visualPanelRow(style)-19);
        overviewBounds = area.removeFromBottom((overviewOpen ? 130+panelExtra : 18) + gap);
        auto overview = overviewBounds;
        overviewToggle.setBounds(overview.removeFromBottom(18).withSizeKeepingCentre(36, 18));
        overviewToggle.setDirection(overviewOpen ? VectorArrowButton::Direction::down
                                                  : VectorArrowButton::Direction::up);
        overviewToggle.setTitle(overviewOpen ? "Collapse band overview" : "Expand band overview");
        overviewToggle.setVisible(true);
        if (overviewOpen)
        {
            auto nav = overview.removeFromTop(17);
            previousPage.setBounds(nav.removeFromLeft(36));
            nextPage.setBounds(nav.removeFromRight(36));
            overviewColumns = overview.withTrimmedTop(gap);
        }
        else
            overviewColumns = {};
        previousPage.setVisible(overviewOpen);
        nextPage.setVisible(overviewOpen);
       #if WFAW_SATURATION_CANDIDATES
        // Reuse the overview navigation rail even with the band cards hidden.
        const auto rail = overviewOpen ? previousPage.getBounds() : overviewToggle.getBounds();
        dynamicExpand.setBounds(area.getCentreX() - 24, rail.getY(), 48, rail.getHeight());
        if (!overviewOpen) overviewToggle.setBounds(overviewBounds.getRight()-40,rail.getY(),36,18);
        dockBounds = dockOpen ? area.removeFromBottom(style.get(VisualKey::dockHeight)) : juce::Rectangle<int>{};
       #endif
        graphBounds = area;
        const auto controls = area.removeFromTop(26);
        plotBounds = area.withTrimmedLeft(48).withTrimmedRight(46).withTrimmedBottom(28);
       #if WFAW_SATURATION_CANDIDATES
        auto ranges = controls.withLeft(plotBounds.getX() + 72);
        for (auto& button : rangeButtons)
            button.setBounds(ranges.removeFromLeft(42));
        outputLabel.setVisible(false);
        // Output is in the shared header, so reclaim its former graph space.
        auto automatic = controls.withRight(plotBounds.getRight() - 46).removeFromRight(300);
        autoGainButton.setBounds(automatic.removeFromLeft(75).reduced(1, 2));
        matchButton.setBounds(automatic.removeFromRight(67));
        autoGainStatus.setBounds(automatic.reduced(3, 0));
        fitAutoGainStatus();
       #else
        auto ranges = controls.withLeft(plotBounds.getX() + 44);
        for (auto& button : rangeButtons)
            button.setBounds(ranges.removeFromLeft(46));
        auto trimBounds = controls.withRight(plotBounds.getRight() - 46).removeFromRight(138);
        outputGainField.setBounds(trimBounds.removeFromRight(80).reduced(1, 1));
        outputLabel.setBounds(trimBounds);
        auto automatic = controls.withRight(trimBounds.getX() - 10).removeFromRight(196);
        autoGainButton.setBounds(automatic.removeFromLeft(58).reduced(1, 2));
        matchButton.setBounds(automatic.removeFromRight(53));
        autoGainStatus.setBounds(automatic.reduced(3, 0));
       #endif
        layoutOverview();
        rebuildGrid();
        rebuildCurves();
        layoutInspector(true);
    }

    void paint(juce::Graphics& g) override
    {
        const auto& style = visualDesign(*this);
       #if WFAW_SATURATION_CANDIDATES
        g.fillAll(visualShade(juce::Colour(0xff171a1d),style.get(VisualKey::background)));
        g.setColour(visualShade(juce::Colour(0xff101315),style.get(VisualKey::background)));
        g.fillRoundedRectangle(graphBounds.toFloat(),9.f);
        g.setColour(juce::Colour(0xff080a0b));
        g.fillRect(plotBounds);
        if (snapshot && overviewOpen)
            for (std::size_t i=overviewStart;i<overviewStart+8;++i)
                paintPanel(g,columnRects[i],style,colour(i),snapshot->targets.bands[i].enabled,selected.test(i));
        const auto rail=dynamicExpand.getBounds();
        g.setColour(visualContrast(juce::Colour(0xff343b40),style.ratio(VisualKey::separator)));
        g.drawHorizontalLine(rail.getCentreY(),58.f,float(rail.getX()));
        g.drawHorizontalLine(rail.getCentreY(),float(rail.getRight()),float(getWidth()-58));
        if (overviewOpen)
        {
            g.setColour(juce::Colour(0xffa1aaaf));
            g.setFont(sansFont(13.f));
            g.drawText("Bands "+number(overviewStart)+" - "+number(overviewStart+7)+" / 24",
                       overviewToggle.getRight()+6,overviewToggle.getY(),150,18,juce::Justification::centredLeft);
        }
       #else
        g.fillAll(visualShade(juce::Colours::black, style.get(VisualKey::background)));
        if (snapshot && overviewOpen)
            for (std::size_t i = overviewStart; i < overviewStart + 8; ++i)
                if (selected.test(i) && !columnRects[i].isEmpty())
                {
                    g.setColour(colour(i).withAlpha(.22f * style.ratio(VisualKey::highlight)));
                    g.fillRoundedRectangle(columnRects[i].toFloat().reduced(1), 7.0f);
                }
       #endif
        g.setColour(visualContrast(juce::Colour(0xff303137),style.ratio(VisualKey::separator)));
        g.drawRoundedRectangle(graphBounds.toFloat(), 9.0f, 1.0f);
        if (curves && curves->maxHz < plotMaxHz)
        {
            const auto start = screen(curves->maxHz, 0).x;
            g.setColour(juce::Colour(0xff18181b));
            g.fillRect(plotBounds.toFloat().withLeft(start));
        }
        g.setColour(visualContrast(juce::Colour(0xff232427),style.ratio(VisualKey::grid)));
        g.strokePath(grid, juce::PathStrokeType(1.0f));
        constexpr std::array gridColours{0xff626262u, 0xff424242u, 0xff282828u};
        for (std::size_t i = 0; i < frequencyLines.size(); ++i)
        {
            g.setColour(visualContrast(juce::Colour(gridColours[i]),style.ratio(VisualKey::grid)));
            g.strokePath(frequencyLines[i], juce::PathStrokeType(i == 0 ? 1.2f : 1.0f));
        }
        g.setColour(visualContrast(juce::Colour(0xff5c5e65),style.ratio(VisualKey::grid)));
        g.drawHorizontalLine(juce::roundToInt(screen(1000, 0).y), static_cast<float>(plotBounds.getX()),
                             static_cast<float>(plotBounds.getRight()));
        paintSpectrum(g);
        paintAxes(g);
        paintGrab(g);
        paintResponse(g);
        paintCursor(g);
        if (sliderDrag) paintNodeReadout(g);
        paintNodes(g);
        if (!sliderDrag) paintNodeReadout(g);
        if (marquee && marquee->dragged)
        {
            const auto bounds = marqueeBounds();
            g.setColour(juce::Colour(0x225e86b6));
            g.fillRect(bounds);
            g.setColour(juce::Colour(0xff9eaec6));
            g.drawRect(bounds, 1.0f);
        }
    }

    void paintOverChildren(juce::Graphics& g) override
    {
        if (!detectorReadout.isEmpty() && inspectorSlot)
        {
            g.setColour(juce::Colour(0xf2111114));
            g.fillRoundedRectangle(detectorReadout.toFloat(), 4.0f);
            g.setColour(colour(*inspectorSlot));
            g.setFont(sansFont(14.0f));
            g.drawFittedText(detectorReadoutText, detectorReadout.reduced(3, 0), juce::Justification::centred, 1);
        }
        auto* focused = juce::Component::getCurrentlyFocusedComponent();
        if (focused == nullptr)
            return;
        const auto numericFields = inspectorFields();
        if (focused == this || focused == &analyzerPre || focused == &analyzerPost || focused == &analyzerGrab
            || focused == &analyzerSidechain
            || focused == &autoGainButton || focused == &matchButton || focused == &bypass
            || focused == &auditionButton || focused == &enabled || focused == &undoButton || focused == &redoButton
            || focused == &contextPlacement || focused == &contextBand || focused == &buildBadge
            || focused == &learnButton || focused == &internalSource || focused == &externalSource
            || focused == &thresholdAbove || focused == &thresholdBelow
            || std::any_of(numericFields.begin(), numericFields.end(), [focused](auto* field)
                { return focused == field || field->isParentOf(focused); })
            || focused == &outputGainField || outputGainField.isParentOf(focused)
            || std::any_of(responseButtons.begin(), responseButtons.end(), [focused](const auto& button) { return focused == &button; })
            || std::any_of(rangeButtons.begin(), rangeButtons.end(), [focused](const auto& button) { return focused == &button; }))
            return;
        for (std::size_t i = 0; i < slots.size(); ++i)
            for (auto* control : overviewComponents(i))
                if (focused == control || control->isParentOf(focused))
                    return;
        if (isParentOf(focused))
        {
            const auto bounds = getLocalArea(focused, focused->getLocalBounds()).toFloat().expanded(1);
            g.setColour(juce::Colour(0xfff9e397));
            g.drawRoundedRectangle(bounds, 5.0f, 2.5f);
        }
    }

    void focusGained(FocusChangeType cause) override { traceFocus("focusGained", cause); repaint(); }
    void focusLost(FocusChangeType cause) override
    {
        endAuditionHold();
        resetMarquee();
        resetGrab();
        traceFocus("focusLost", cause);
        repaint();
    }
    void focusOfChildComponentChanged(FocusChangeType cause) override { traceFocus("focusChild", cause); repaint(); }

    void visibilityChanged() override
    {
       #if WFAW_SATURATION_CANDIDATES
        if (!isVisible()) cursor.reset();
        updateSpectrumWorker();
       #endif
        if (!isVisible())
        {
            retireAudition();
            resetGrab();
            resetMarquee();
            cancelNumericGestures();
            if (graphDragSource || sliderDrag || wheelSlot)
                finishInteraction("visibilityChanged.hidden");
        }
    }

    void mouseDown(const juce::MouseEvent& event) override
    {
        traceMouse("mouse.down", "graph", event);
        if (!graphDragSource && panel.contains(event.getPosition())) return;
        if (event.mods.isLeftButtonDown() && overviewOpen && overviewColumns.contains(event.getPosition()) && readCurrent())
            for (std::size_t i = overviewStart; i < overviewStart + 8; ++i)
                if (columnRects[i].contains(event.getPosition()) && snapshot->targets.bands[i].present)
                {
                    select(i, event.mods.isCtrlDown());
                    if (slots[i].isShowing()) slots[i].grabKeyboardFocus();
                    return;
                }
        if (event.mods.isRightButtonDown() && inPlot(event.position))
        {
            resetGrab();
            if (const auto hit = hitBand(event.position))
            {
                select(*hit, false);
                showNodeMenu(*hit);
            }
            return;
        }
        if (!event.mods.isLeftButtonDown() || !inPlot(event.position)
            || (graphDragSource && *graphDragSource != event.source) || marquee)
        {
            trace.record({"drag.down-ignored", "mouseDown", sourceId(event.source),
                          inPlot(event.position), event.mods.isLeftButtonDown()});
            return;
        }
        grabKeyboardFocusIfShowing();
        const auto hit = hitBand(event.position);
        if (!hit)
        {
            if (beginGrab(event))
                return;
            finishInteraction("mouseDown.marquee");
            if (watchPointerRelease(event))
                marquee.emplace(Marquee{event.source, event.position, event.position, event.mods.isShiftDown()});
            return;
        }
        hoveredBand = *hit;
        hoverAt = juce::Time::getMillisecondCounter();

        finishInteraction("mouseDown.regrip");
        if (event.mods.isCtrlDown() || !selected.test(*hit))
            select(hit, event.mods.isCtrlDown());
        if (!selected.test(*hit) || !snapshot)
            return;
        graphDragSource = event.source;
        graphDragSlot = *hit;
        edits.beginGraphDrag();
        if (!event.mods.isCtrlDown() && single() == hit && nodeHit(event.position) == hit)
            beginAuditionHold(*hit);
        trace.record({"drag.begin", "mouseDown", sourceId(event.source),
                      static_cast<std::int64_t>(selected.to_ulong()), static_cast<std::int64_t>(*hit)});
        dragTargets = snapshot->targets.bands;
        lastPointer = dragInspectorPointer = event.position;
        layoutInspector(true);
    }

    void mouseDoubleClick(const juce::MouseEvent& event) override
    {
        if (!graphDragSource && panel.contains(event.getPosition())) return;
        traceMouse("mouse.double-click", "graph", event);
        if (!event.mods.isLeftButtonDown() || !inPlot(event.position))
            return;
        if (suppressGrabDoubleClick(event))
            return;
        finishInteraction("mouseDoubleClick.create");
        if (const auto hit = nodeHit(event.position))
        {
            hoveredBand = *hit;
            hoverAt = juce::Time::getMillisecondCounter();
            select(*hit, false);
            if (readCurrent() && !graph::cut(snapshot->targets.bands[*hit].spec.shape))
                change(field(*hit, "gainDb"), 0.f);
            return;
        }
        if (hitBand(event.position)) return;
        if (const auto spec = graph::newBell(geometry(), {event.position.x, event.position.y}, graphRangePreference))
            create(*spec);
    }

    void mouseDrag(const juce::MouseEvent& event) override
    {
        traceMouse("mouse.drag", "graph", event);
        updateCursor(event.position);
        if (ownsGraphDrag(event)) dragInspectorPointer = event.position;
        if (grabDrag)
        {
            moveGrab(event);
            return;
        }
        if (marquee)
        {
            if (marquee->source == event.source && event.mods.isLeftButtonDown())
            {
                marquee->current = event.position;
                marquee->dragged |= event.position.getDistanceFrom(marquee->start) >= 4.0f;
                repaint(graphBounds);
            }
            return;
        }
        if (!readCurrent())
        {
            trace.record({"drag.skipped", "mouseDrag.snapshot-unavailable"});
            if (ownsGraphDrag(event)) layoutInspector(false);
            return;
        }
        if (!ownsGraphDrag(event))
        {
            trace.record({"drag.skipped", "mouseDrag.source-not-owner", sourceId(event.source),
                          graphDragSource ? sourceId(*graphDragSource) : -1});
            return;
        }
        if (!matchesDragSelection())
        {
            finishInteraction("mouseDrag.selection-mismatch", false);
            return;
        }
        const auto delta = event.position - lastPointer;
        lastPointer = event.position;
        const double fine = event.mods.isShiftDown() ? 0.1 : 1.0;
        const auto& anchor = snapshot->targets.bands[graphDragSlot].spec;
        moveSelection(delta.x / plotBounds.getWidth() * std::log(plotMaxHz / plotMinHz) * fine,
                      graph::gainDragFrom(anchor.gainDb, delta.y / plotBounds.getHeight() * fine, graphRangePreference));
    }

    void mouseUp(const juce::MouseEvent& event) override
    {
        traceMouse("mouse.up", "graph", event);
        if (grabDrag)
        {
            releaseGrab(event);
            return;
        }
        if (marquee)
        {
            releaseMarquee(event);
            return;
        }
        // The peer delivers this for both release and native capture loss.
        if (ownsGraphDrag(event))
        {
            hoverAt = juce::Time::getMillisecondCounter();
            finishInteraction("mouseUp.release-or-peer-capture-loss");
        }
    }

    void mouseMove(const juce::MouseEvent& event) override
    {
        traceMouse("mouse.move", "graph", event);
        updateCursor(event.position);
        if (grabDrag && !event.mods.isLeftButtonDown())
            resetGrab();
        if (!event.mods.isAnyMouseButtonDown())
            grabPointer = event.position;
        else
            grabPointer.reset();
        refreshGrabHover();
        if (!graphDragSource && !panel.isEmpty()
            && (inspectorControlsFocused() || panel.expanded(12).contains(event.getPosition())))
        {
            hoverAt = juce::Time::getMillisecondCounter();
            return;
        }
        if (inPlot(event.position))
        {
            if (const auto hit = hitBand(event.position))
            {
                hoveredBand = *hit;
                hoverAt = juce::Time::getMillisecondCounter();
                layoutInspector(false);
            }
            else if (hoveredBand && juce::Time::getMillisecondCounter() - hoverAt >= 350)
            {
                hoveredBand.reset();
                layoutInspector(false);
            }
        }
        if (ownsGraphDrag(event) && !event.mods.isLeftButtonDown())
            finishInteraction("mouseMove.button-up");
        setMouseCursor((inPlot(event.position) && hitBand(event.position)) || grabArmed() ? juce::MouseCursor::DraggingHandCursor
                                                                       : juce::MouseCursor::NormalCursor);
    }

    void mouseEnter(const juce::MouseEvent& event) override { traceMouse("mouse.enter", "graph", event); updateCursor(event.position); }
    void mouseExit(const juce::MouseEvent& event) override
    {
        traceMouse("mouse.exit", "graph", event);
        grabPointer.reset();
        clearGrabHover();
        cursor.reset();
        hoverAt = juce::Time::getMillisecondCounter();
        repaint(graphBounds);
    }

    void mouseWheelMove(const juce::MouseEvent& event, const juce::MouseWheelDetails& wheel) override
    {
        resetGrab();
        if (!graphDragSource && panel.contains(event.getPosition())) return;
        if (overviewOpen && event.position.y > graphBounds.getBottom())
        {
            if (wheel.deltaX > 0 || wheel.deltaY < 0) setOverviewStart(std::min<std::size_t>(16, overviewStart + 1));
            else if (wheel.deltaX < 0 || wheel.deltaY > 0) setOverviewStart(overviewStart > 0 ? overviewStart - 1 : 0);
            return;
        }
        if (!inPlot(event.position) || graphDragSource || sliderDrag || !readCurrent())
            return;
        const auto index = hitBand(event.position).value_or(single().value_or(slotCount));
        if (index == slotCount || wheel.deltaY == 0)
            return;
        const auto& band = snapshot->targets.bands[index];
        if (!band.present)
            return;
        const auto value = graph::wheelQ(band.spec, wheel.deltaY * 10.0, event.mods.isShiftDown());
        if (!value)
            return;
        if (wheelSlot && *wheelSlot != index)
            finishInteraction("mouseWheelMove.changed-slot");
        wheelSlot = index;
        wheelAt = juce::Time::getMillisecondCounter();
        Changes changes;
        append(changes, field(index, "q"), static_cast<float>(*value));
        edits.update(std::move(changes));
        refresh();
    }

    bool keyPressed(const juce::KeyPress& key) override
    {
        if (auto* focused = juce::Component::getCurrentlyFocusedComponent();
            dynamic_cast<juce::TextEditor*>(focused) != nullptr)
            return false;
        const bool command = key.getModifiers().isCommandDown() || key.getModifiers().isCtrlDown();
        const int code = key.getKeyCode();
        if (code == juce::KeyPress::F6Key && !command && !key.getModifiers().isAltDown())
        {
            if (hasKeyboardFocus(false)) bypass.grabKeyboardFocus();
            else grabKeyboardFocusIfShowing();
            return true;
        }
        if (code == juce::KeyPress::F10Key && key.getModifiers().isShiftDown() && single())
        {
            showNodeMenu(*single());
            return true;
        }
        if (command && (code == 'Z' || code == 'z' || code == 'Y' || code == 'y'))
        {
            stepHistory(code == 'Y' || code == 'y' || key.getModifiers().isShiftDown());
            return true;
        }
        if (code == juce::KeyPress::escapeKey)
        {
            if (inspectorControlsFocused())
            {
                const bool wasDragging = sliderDrag;
                for (auto* field : inspectorFields()) field->cancelGesture();
                sliderDrag = false;
                if (wasDragging) edits.cancel();
                grabKeyboardFocusIfShowing();
                refresh();
                return true;
            }
            if (auditionButton.getToggleState())
            {
                auditionButton.setToggleState(false, juce::dontSendNotification);
                changeAuditionMode();
            }
            if (grabDrag)
            {
                resetGrab();
                return true;
            }
            if (marquee)
            {
                resetMarquee();
                return true;
            }
            if (graphDragSource || sliderDrag || wheelSlot)
            {
                sliderCanceled = sliderDrag;
                traceEnd("keyPressed.escape");
                edits.cancel();
                graphDragSource.reset();
                sliderDrag = false;
                wheelSlot.reset();
                refresh();
            }
            else
                select(std::nullopt, false);
            return true;
        }
        if (hasKeyboardFocus(false))
            return navigateBands(key) || editSelectionKey(key);
        return false;
    }

private:
    static int sourceId(const juce::MouseInputSource& source)
    {
        return static_cast<int>(source.getType()) * 65536 + source.getIndex();
    }

    void traceMouse(const char* name, const char* path, const juce::MouseEvent& event)
    {
        if (!trace.isRecording())
            return;
        const auto start = event.getMouseDownPosition();
        trace.record({name, path, sourceId(event.source), event.mods.getRawFlags(),
                      event.eventTime.toMilliseconds(), event.position.x, event.position.y,
                      static_cast<double>(start.x), static_cast<double>(start.y)});
        if (graphDragSource)
            trace.record({"mouse.capture-state", path, sourceId(event.source), sourceId(*graphDragSource),
                          event.source.isDragging()});
    }

    void traceEnd(const char* path)
    {
        if (graphDragSource)
            trace.record({"drag.end", path, sourceId(*graphDragSource),
                          static_cast<std::int64_t>(selected.to_ulong())});
        if (sliderDrag || wheelSlot)
            trace.record({"control-gesture.end", path, -1, sliderDrag,
                          wheelSlot ? static_cast<std::int64_t>(*wheelSlot) : -1});
    }

    const char* componentRole(const juce::Component* component) const
    {
        if (component == this)
            return "graph";
        if (component == nullptr || !isParentOf(component))
            return "outside";
        for (auto* current = component; current && current != this; current = current->getParentComponent())
        {
            if (current == &frequency) return "inspector.frequency";
            if (current == &gain) return "inspector.gain";
            if (current == &q) return "inspector.q";
            if (current == &shape) return "inspector.shape";
            if (current == &enabled) return "inspector.enable";
            if (current == &remove || current == &deselect) return "inspector.action";
            if (current->getParentComponent() == this
                && current->getComponentID().startsWith("slot-")) return "navigator";
        }
        return "other-editor-control";
    }

    void traceFocus(const char* path, FocusChangeType cause)
    {
        if (trace.isRecording())
            trace.record({path, componentRole(juce::Component::getCurrentlyFocusedComponent()), -1,
                          static_cast<std::int64_t>(cause), graphDragSource.has_value()});
    }

    void tracePanel(juce::Rectangle<int> previousPanel, const char* path)
    {
        if (previousPanel != panel)
            trace.record({"inspector.bounds", path, -1, panel.getWidth(), panel.getHeight(),
                          static_cast<double>(panel.getX()), static_cast<double>(panel.getY())});
    }

   #if WFAW_DRAG_DIAGNOSTICS
    class RoutedMouse final : public juce::MouseListener
    {
    public:
        explicit RoutedMouse(EqEditor& target) : editor(target) {}
        void mouseDown(const juce::MouseEvent& e) override { forward("mouse.down", e); }
        void mouseDrag(const juce::MouseEvent& e) override { forward("mouse.drag", e); }
        void mouseMove(const juce::MouseEvent& e) override { forward("mouse.move", e); }
        void mouseUp(const juce::MouseEvent& e) override { forward("mouse.up", e); }
        void mouseEnter(const juce::MouseEvent& e) override { forward("mouse.enter", e); }
        void mouseExit(const juce::MouseEvent& e) override { forward("mouse.exit", e); }

    private:
        void forward(const char* name, const juce::MouseEvent& e)
        {
            if (editor.trace.isRecording() && e.eventComponent != &editor)
                editor.traceMouse(name, editor.componentRole(e.eventComponent), e.getEventRelativeTo(&editor));
        }
        EqEditor& editor;
    };

    void toggleTrace()
    {
        if (traceFile.active())
        {
            stopTrace();
            return;
        }
        const auto result = traceFile.start(DragTraceFile::location(), owner);
        if (result.failed())
        {
            diagnosticButton.setButtonText(result.getErrorMessage());
            return;
        }
        trace.record({"plot.bounds", "trace.start", -1, plotBounds.getWidth(), plotBounds.getHeight(),
                      static_cast<double>(plotBounds.getX()), static_cast<double>(plotBounds.getY())});
        tracePanel({}, "trace.start");
        trace.record({"selection.initial", "trace.start", -1, static_cast<std::int64_t>(selected.to_ulong())});
        diagnosticButton.setButtonText("Stop and save");
    }

    void stopTrace()
    {
        traceFile.stop();
        diagnosticButton.setButtonText(traceFile.failed() ? "Trace write error" : "Trace saved");
        diagnosticButton.setEnabled(false);
    }
   #endif

    static juce::String number(std::size_t i) { return juce::String(static_cast<int>(i + 1)).paddedLeft('0', 2); }
    static juce::Colour colour(std::size_t i) { return juce::Colour(graph::bandColors[i]); }

    std::array<juce::Component*, 8> overviewComponents(std::size_t i)
    {
        return {&slots[i], &overviewEnabled[i], &overviewShape[i], &overviewFrequency[i],
                &overviewGain[i], &overviewQ[i], &overviewPlacement[i], &overviewDynamics[i]};
    }

    bool toggleState(std::size_t i) const
    {
        return snapshot && snapshot->targets.bands[i].enabled;
    }

    void setOverviewStart(std::size_t start)
    {
        overviewStart = std::min<std::size_t>(16, start);
        previousPage.setEnabled(overviewStart != 0);
        nextPage.setEnabled(overviewStart != 16);
        resized();
    }

    void layoutOverview()
    {
        for (auto& bounds : columnRects) bounds = {};
        if (!overviewOpen || overviewColumns.isEmpty())
        {
            for (std::size_t i = 0; i < slotCount; ++i)
                for (auto* component : overviewComponents(i)) component->setVisible(false);
            return;
        }
        const auto& style = visualDesign(*this);
        const auto line = 19 + style.get(VisualKey::lineSpacing);
        const auto parameterRow = visualPanelRow(style);
        const auto padding = style.get(VisualKey::padding);
        auto columns = overviewColumns;
        for (std::size_t i = 0; i < slotCount; ++i)
        {
            const bool inView = i >= overviewStart && i < overviewStart + 8;
            if (!inView)
            {
                for (auto* component : overviewComponents(i)) component->setVisible(false);
                continue;
            }
            auto column = columns.removeFromLeft(columns.getWidth() / static_cast<int>(8 - (i - overviewStart)));
            columnRects[i] = column;
            column = column.reduced(2+padding, padding);
            column.removeFromTop(style.get(VisualKey::panelHeight)/2);
            const bool occupied = snapshot && snapshot->targets.bands[i].present;
            slots[i].setVisible(true);
           #if WFAW_SATURATION_CANDIDATES
            overviewDynamics[i].setVisible(occupied);
           #else
            overviewDynamics[i].setVisible(occupied && snapshot->targets.bands[i].dynamics.enabled);
           #endif
            if (occupied)
            {
               #if WFAW_SATURATION_CANDIDATES
                auto heading=column.removeFromTop(2*line);
                const auto side=std::clamp(heading.getWidth()/3,30,44);
                auto right=heading.removeFromRight(side);
                overviewPlacement[i].setBounds(right.removeFromTop(line));
                overviewDynamics[i].setBounds(right);
                slots[i].setBounds(heading.removeFromBottom(std::max(11,line-7)));
                overviewEnabled[i].setBounds(heading.removeFromLeft(side));
                overviewShape[i].setBounds(heading.withSizeKeepingCentre(std::min(48,heading.getWidth()),heading.getHeight()));
               #else
                const auto headingRow = column.removeFromTop(line);
                overviewDynamics[i].setBounds(headingRow.withWidth(25));
                auto heading = headingRow.withSizeKeepingCentre(47, line);
                overviewEnabled[i].setBounds(heading.removeFromLeft(21));
                slots[i].setBounds(heading);
                const auto filterRow = column.removeFromTop(line);
                overviewPlacement[i].setBounds(filterRow.withLeft(filterRow.getRight() - 22));
                overviewShape[i].setBounds(filterRow.withSizeKeepingCentre(46, line));
               #endif
               #if WFAW_SATURATION_CANDIDATES
                const int valueWidth=std::min(column.getWidth(),128);
                for (auto* field : {&overviewFrequency[i],&overviewGain[i],&overviewQ[i]})
                    field->setBounds(column.removeFromTop(parameterRow).withSizeKeepingCentre(valueWidth,parameterRow));
               #else
                overviewFrequency[i].setBounds(column.removeFromTop(parameterRow).withSizeKeepingCentre(std::min(column.getWidth(),80),parameterRow));
                overviewGain[i].setBounds(column.removeFromTop(parameterRow).withSizeKeepingCentre(std::min(column.getWidth(),80),parameterRow));
                overviewQ[i].setBounds(column.removeFromTop(parameterRow).withSizeKeepingCentre(std::min(column.getWidth(),80),parameterRow));
               #endif
            }
            else
                slots[i].setBounds(column);
            for (auto* field : {&overviewFrequency[i], &overviewGain[i], &overviewQ[i]}) field->updateVisualFont();
            for (auto* component : std::array<juce::Component*, 6>{&overviewEnabled[i], &overviewShape[i],
                    &overviewFrequency[i], &overviewGain[i], &overviewQ[i], &overviewPlacement[i]})
                component->setVisible(occupied);
        }
    }

    juce::RangedAudioParameter& parameter(const juce::String& id)
    {
        for (auto* param : owner.getParameters())
            if (auto* ranged = dynamic_cast<juce::RangedAudioParameter*>(param);
                ranged && ranged->getParameterID() == id)
                return *ranged;
        throw std::logic_error("Missing editor parameter: " + id.toStdString());
    }

    juce::RangedAudioParameter& field(std::size_t index, const char* name)
    {
        return parameter("band." + number(index) + "." + name);
    }

    void initButton(juce::Button& button, const juce::String& id, int order)
    {
        button.setComponentID(id);
        button.setExplicitFocusOrder(order);
        if (auto* text = dynamic_cast<juce::TextButton*>(&button))
        {
            text->setColour(juce::TextButton::buttonColourId, juce::Colour(0xff202024));
            text->setColour(juce::TextButton::buttonOnColourId, juce::Colour(0xff36363b));
            text->setColour(juce::TextButton::textColourOffId, juce::Colours::white);
        }
        else if (auto* toggle = dynamic_cast<juce::ToggleButton*>(&button))
        {
            toggle->setColour(juce::ToggleButton::textColourId, juce::Colours::white);
            #if WFAW_SATURATION_CANDIDATES
            const bool neutralTick=toggle==&analyzerPre || toggle==&analyzerPost
                                   || toggle==&analyzerSidechain || toggle==&autoGainButton;
            toggle->setColour(juce::ToggleButton::tickColourId,neutralTick ? juce::Colours::white : juce::Colour(gold));
            #else
            toggle->setColour(juce::ToggleButton::tickColourId, juce::Colour(gold));
            #endif
        }
        addAndMakeVisible(button);
    }

    void initLabel(juce::Label& label, const juce::String& text, float size, const char* id = "")
    {
        label.setComponentID(id);
        label.setFont(sansFont(size));
        label.setText(text, juce::dontSendNotification);
        label.setColour(juce::Label::textColourId, juce::Colour(0xffeeeeef));
        label.setInterceptsMouseClicks(false, false);
        addAndMakeVisible(label);
    }

    void initSlider(juce::Slider& slider, const char* id, const char* name, int order,
                    const juce::String& units, int decimals)
    {
        slider.setComponentID(id);
        slider.setExplicitFocusOrder(order);
        slider.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
        slider.setTextBoxStyle(juce::Slider::TextBoxLeft, false,
                               juce::String(name) == "frequencyHz" ? 95 : 72, 23);
        slider.setMouseDragSensitivity(300);
        slider.setVelocityModeParameters(0.3, 1, 0.0, true, juce::ModifierKeys::shiftModifier);
        slider.setColour(juce::Slider::trackColourId, juce::Colour(gold));
        slider.setColour(juce::Slider::thumbColourId, juce::Colour(gold));
        slider.setColour(juce::Slider::textBoxTextColourId, juce::Colours::white);
        slider.setColour(juce::Slider::textBoxBackgroundColourId, juce::Colour(0xff202024));
        slider.setColour(juce::Slider::textBoxOutlineColourId, juce::Colour(0xff55555c));
        slider.setScrollWheelEnabled(false);
        slider.textFromValueFunction = [units, decimals](double x) { return juce::String(x, decimals) + units; };
        slider.valueFromTextFunction = [this, name](const juce::String& value)
        {
            if (const auto index = single())
            {
                if (juce::String(name) == "frequencyHz" && value.containsIgnoreCase("kHz"))
                    return value.getDoubleValue() * 1000.0;
                auto& p = field(*index, name);
                return static_cast<double>(p.convertFrom0to1(p.getValueForText(value)));
            }
            return 0.0;
        };
        slider.onDragStart = [this]
        {
            finishInteraction("slider.drag-start");
            sliderDrag = true;
            sliderCanceled = false;
        };
        slider.onDragEnd = [this] { finishInteraction("slider.drag-end"); sliderCanceled = false; };
        slider.onValueChange = [this, &slider, name]
        {
            if (!sliderCanceled && single())
                change(field(*single(), name), static_cast<float>(slider.getValue()), sliderDrag);
        };
        addAndMakeVisible(slider);
    }

    void initOverviewField(NumericField& control, std::size_t index, const char* name,
                           NumericField::Kind kind, int offset)
    {
        control.setComponentID("overview-" + juce::String(name) + "-" + number(index));
        control.setTitle("Band " + number(index) + " " + name);
        control.setDescription("Click to type. Double-click to reset this value. Drag vertically or use the wheel. Hold Shift for finer changes.");
        control.setTooltip("Click to type, double-click to reset, drag or wheel to adjust. Shift makes finer changes.");
        control.setExplicitFocusOrder(10 + offset + static_cast<int>(index) * 5);
        control.setKind(kind);
        control.setAccent(colour(index));
        control.setSubtleFocus();
        control.onSelect = [this, index] { selectBandControl(index); };
        control.onTextKey = [this, index, kind](const juce::KeyPress& key)
        {
            return handleBandTextKey(index, kind, key);
        };
        control.readDefault = [this, index, name]
        {
            auto& p = field(index, name);
            return p.convertFrom0to1(p.getDefaultValue());
        };
        control.makeTextCommit = [this, index, name]
        {
            return guardedOverviewEdit<double>(index, name);
        };
        bindNumericGestures(control, [this, index, name]() -> juce::RangedAudioParameter& { return field(index, name); });
    }

    void initOutputGain()
    {
        initLabel(outputLabel, "Output", 15);
        outputLabel.setFont(sansFont(15.0f));
        outputLabel.setJustificationType(juce::Justification::centredRight);
        outputGainField.setComponentID("output-gain");
        outputGainField.setTitle("Output Gain");
        outputGainField.setExplicitFocusOrder(28);
        outputGainField.setAccent(juce::Colours::white);
        outputGainField.setSubtleFocus();
        outputGainField.setTooltip("Click to type, double-click for 0 dB, or drag or use the wheel. Hold Shift for finer changes.");
        auto getParameter = [this]() -> juce::RangedAudioParameter& { return parameter("global.outputGainDb"); };
        outputGainField.readDefault = [getParameter]
        {
            auto& p = getParameter();
            return p.convertFrom0to1(p.getDefaultValue());
        };
        outputGainField.makeTextCommit = [this, getParameter]() -> std::function<void(double)>
        {
            if (!readCurrent()) return {};
            const auto revision = snapshot->revision;
            const auto before = getParameter().getValue();
            return [this, getParameter, revision, before](double next)
            {
                change(getParameter(), static_cast<float>(next), false, before, revision);
            };
        };
        bindNumericGestures(outputGainField, getParameter);
    }

    static juce::String buildInformation()
    {
        return "Phase " + juce::String(build::phase) + "  " + juce::String(build::milestone)
            + "\nCommit " + build::revision + "  |  " + build::date + " UTC\n\n" + build::features;
    }

    std::array<NumericField*, 8> inspectorFields()
    {
        return {&inspectorFrequency, &inspectorGain, &inspectorQ, &dynamicRangeField,
                &detectorField, &thresholdField, &attackField, &releaseField};
    }

    auto inspectorButtons() noexcept -> std::array<juce::Component*, 8>
    {
        return {&contextBand, &contextPlacement, &dynamicExpand, &learnButton,
                &internalSource, &externalSource, &thresholdAbove, &thresholdBelow};
    }

    bool handleInspectorTextKey(NumericField& current, const juce::KeyPress& key)
    {
        const auto mods = key.getModifiers();
        if (mods.isCtrlDown() || mods.isCommandDown() || mods.isAltDown()) return false;
        const auto code = key.getKeyCode();
        if (code != juce::KeyPress::tabKey && code != juce::KeyPress::F6Key) return false;
        current.endKeyboardText(true, true);
        if (code == juce::KeyPress::F6Key)
        {
            grabKeyboardFocusIfShowing();
            return true;
        }
        const auto fields = inspectorFields();
        const auto found = std::find(fields.begin(), fields.end(), &current);
        const int start = static_cast<int>(found - fields.begin());
        const int step = mods.isShiftDown() ? -1 : 1;
        for (int i = start + step; i >= 0 && i < static_cast<int>(fields.size()); i += step)
        {
            auto* next = fields[static_cast<std::size_t>(i)];
            if (next->isShowing() && next->isEnabled() && !(dynamicsExpanded && next == &detectorField))
            {
                next->grabKeyboardFocus();
                return true;
            }
        }
        if (dynamicExpand.isShowing() && !mods.isShiftDown()) dynamicExpand.grabKeyboardFocus();
        else grabKeyboardFocusIfShowing();
        return true;
    }

    void initInspector()
    {
        using Kind = NumericField::Kind;
        auto configure = [this](NumericField& control, const char* id, const char* title,
                                const char* parameterName, Kind kind, int order)
        {
            control.setComponentID(id);
            control.setTitle(title);
            control.setTooltip("Click or press Enter to type. Drag or use the arrow keys. Hold Shift to adjust finely.");
            control.setExplicitFocusOrder(order);
            control.setKind(kind);
            control.useInspectorStyle(order < 101);
            control.onTextKey = [this, target = &control](const juce::KeyPress& key)
            {
                return handleInspectorTextKey(*target, key);
            };
            auto resolve = [this, parameterName]() -> juce::RangedAudioParameter&
            {
                return field(*inspectorSlot, parameterName);
            };
            control.readDefault = [resolve]
            {
                auto& parameter = resolve();
                return parameter.convertFrom0to1(parameter.getDefaultValue());
            };
            control.makeTextCommit = [this, parameterName, kind]() -> std::function<void(double)>
            {
                if (!inspectorSlot) return {};
                if (learnTicket && learnBand == *inspectorSlot && kind == Kind::threshold)
                    learning.cancel(learnTicket);
                return guardedOverviewEdit<double>(*inspectorSlot, parameterName);
            };
            bindNumericGestures(control, resolve);
            control.setVisible(false);
        };
        configure(inspectorFrequency, "inspector-frequency", "Frequency", "frequencyHz", Kind::frequency, 97);
        configure(inspectorGain, "inspector-gain", "Static gain", "gainDb", Kind::gain, 98);
        configure(inspectorQ, "inspector-q", "Q", "q", Kind::q, 99);
        inspectorGain.setUnavailableText("Gain n/a");
        inspectorQ.setUnavailableText("Q n/a");
        initButton(contextBand, "inspector-band-enable", 100);
        contextBand.setClickingTogglesState(true);
        contextBand.setWantsKeyboardFocus(true);
        contextBand.setVisible(false);
        contextBand.onClick = [this]
        {
            if (inspectorSlot) change(field(*inspectorSlot, "enabled"), contextBand.getToggleState() ? 1.f : 0.f);
        };
        configure(dynamicRangeField, "dynamic-range", "Dynamic range", "dynamicRangeDb", Kind::gain, 101);
        detectorField.useDetectorMeter();
        configure(detectorField, "dynamic-detector", "Detector threshold", "dynamicThresholdDb", Kind::threshold, 102);
        detectorField.setTooltip({});
        detectorField.setDescription("Drag to adjust the threshold. In the compact inspector, double-click or press Enter to type a value.");
        detectorField.onMeterInteraction = [this] { updateDetectorReadout(); };
        configure(thresholdField, "dynamic-threshold", "Threshold", "dynamicThresholdDb", Kind::threshold, 104);
        configure(attackField, "dynamic-attack", "Attack", "dynamicAttackMs", Kind::attack, 105);
        configure(releaseField, "dynamic-release", "Release", "dynamicReleaseMs", Kind::release, 106);
        initButton(learnButton, "dynamic-learn", 107);
        learnButton.setWantsKeyboardFocus(true);
        learnButton.setVisible(false);
        learnButton.onClick = [this] { if (inspectorSlot) toggleLearn(*inspectorSlot); };
        for (auto* button : {&internalSource, &externalSource})
        {
            const bool external = button == &externalSource;
            initButton(*button, external ? "dynamic-source-external" : "dynamic-source-internal", external ? 112 : 111);
            button->setButtonText(external ? "EXT" : "INT");
            button->setTitle(external ? "Use external detector source" : "Use internal detector source");
            button->setCaptionSize(15.f);
            button->setWantsKeyboardFocus(true);
            button->setVisible(false);
            button->onClick = [this, external]
            {
                if (inspectorSlot) change(field(*inspectorSlot, "detectorSource"), external ? 1.f : 0.f);
            };
        }
        for (auto* button : {&thresholdAbove, &thresholdBelow})
        {
            const bool below = button == &thresholdBelow;
            initButton(*button, below ? "dynamic-direction-below" : "dynamic-direction-above", below ? 114 : 113);
            button->setButtonText(below ? "Below" : "Above");
            button->setTitle(below ? "Trigger below threshold" : "Trigger above threshold");
            button->setCaptionSize(14.f);
            button->setWantsKeyboardFocus(true);
            button->setVisible(false);
            button->onClick = [this, below]
            {
                if (inspectorSlot) change(field(*inspectorSlot, "thresholdDirection"), below ? 1.f : 0.f);
            };
        }
        initButton(dynamicExpand, "dynamic-expand", 103);
        dynamicExpand.useHorizontalChevron();
        dynamicExpand.setWantsKeyboardFocus(true);
        dynamicExpand.setVisible(false);
        dynamicExpand.onClick = [this]
        {
           #if WFAW_SATURATION_CANDIDATES
            dockOpen = !dockOpen;
            resized();
            repaint();
           #else
            const auto focused = inspectorControlsFocused();
            if (inspectorSlot) expandedSlots.flip(*inspectorSlot);
            layoutInspector(true);
            if (focused) dynamicExpand.grabKeyboardFocus();
           #endif
        };
    }

    bool canLearn(std::size_t slot) const
    {
        return snapshot && snapshot->sampleRate > 0. && !snapshot->targets.bypass && !owner.isNonRealtime()
            && learn::eligible(snapshot->targets.bands[slot], snapshot->channels, snapshot->auxChannels);
    }

    void toggleLearn(std::size_t slot)
    {
        if (learnTicket && learn::Capture::slot(learnTicket) == slot)
        {
            endLearn(LearnButton::Face::ready);
            return;
        }
        if (!readCurrent() || !canLearn(slot)) return;
        learnBand = slot;
        learnRevision = snapshot->revision;
        learnBefore = field(slot, "dynamicThresholdDb").getValue();
        learnDirection = snapshot->targets.bands[slot].dynamics.direction;
        learnAt = juce::Time::getMillisecondCounter();
        learnStatus = LearnButton::Face::capturing;
        learnTicket = learning.start(static_cast<unsigned>(slot), learnDirection);
        layoutInspector(false);
        repaint(graphBounds);
    }

    void endLearn(LearnButton::Face status)
    {
        learning.cancel(learnTicket);
        learnTicket = 0;
        learnAt = juce::Time::getMillisecondCounter();
        learnStatus = status;
        layoutInspector(false);
        repaint(graphBounds);
    }

    void pollThresholdLearning()
    {
        const auto elapsed = juce::Time::getMillisecondCounter() - learnAt;
        if (!learnTicket)
        {
            if (learnStatus != LearnButton::Face::ready && elapsed >= 1000)
            {
                learnStatus = LearnButton::Face::ready;
                updateLearnFace();
                repaint(graphBounds);
            }
            return;
        }
        if (learning.current() != learnTicket || !canLearn(learnBand) || snapshot->revision != learnRevision
            || snapshot->targets.bands[learnBand].dynamics.direction != learnDirection)
        {
            endLearn(LearnButton::Face::ready);
            return;
        }
        if (elapsed >= 4000)
        {
            endLearn(LearnButton::Face::insufficient);
            return;
        }
        if (graphDragSource || sliderDrag || wheelSlot) return;
        if (const auto result = learning.result(learnTicket))
        {
            const auto next = learn::Capture::estimate(learnTicket, *result);
            if (!learning.claim(learnTicket)) { endLearn(LearnButton::Face::ready); return; }
            if (!next) { endLearn(LearnButton::Face::insufficient); return; }
            if (static_cast<int>(field(learnBand, "thresholdDirection").convertFrom0to1(
                field(learnBand, "thresholdDirection").getValue())) != static_cast<int>(learnDirection))
            {
                endLearn(LearnButton::Face::ready);
                return;
            }
            auto& target = field(learnBand, "dynamicThresholdDb");
            const auto value = static_cast<float>(*next);
            change(target, value, false, learnBefore, learnRevision);
            endLearn(matchesParameterValue(target, target.convertTo0to1(value), target.getValue())
                ? LearnButton::Face::success : LearnButton::Face::ready);
        }
        updateLearnFace();
    }

    void updateLearnFace()
    {
        if (!inspectorSlot) return;
        const auto face = learnBand == *inspectorSlot ? learnStatus : LearnButton::Face::ready;
        learnButton.setFace(face, colour(*inspectorSlot), learning.progress(learnTicket));
    }

    void inspectDynamics(std::size_t slot)
    {
        hoveredBand = slot;
        hoverAt = juce::Time::getMillisecondCounter();
        layoutInspector(true);
    }

    template <typename Resolve>
    void bindNumericGestures(NumericField& control, Resolve getParameter)
    {
        control.onBegin = [this]
        {
            finishInteraction("overview.value-drag-start");
            sliderDrag = true;
            sliderCanceled = false;
        };
        control.onEnd = [this]
        {
            finishInteraction("overview.value-drag-end");
            sliderCanceled = false;
            refresh();
        };
        control.onCancelDrag = [this]
        {
            sliderDrag = false;
            sliderCanceled = false;
            edits.cancel();
            refresh();
        };
        control.onValue = [this, getParameter](double value, bool continuous)
        {
           #if WFAW_SATURATION_CANDIDATES
            if (continuous && !sliderDrag) { refresh(); return; }
           #endif
            if (!continuous) sliderCanceled = false;
            if (!sliderCanceled) change(getParameter(), static_cast<float>(value), continuous);
            else refresh(); // a late mouse event must not reseed the next wheel/edit value
        };
        addAndMakeVisible(control);
    }

    void bindSlider(juce::Slider& slider, juce::RangedAudioParameter& parameter)
    {
        auto* p = &parameter;
        const auto& range = p->getNormalisableRange();
        slider.setNormalisableRange(juce::NormalisableRange<double>(
            range.start, range.end,
            [p](double, double, double n) { return p->convertFrom0to1(static_cast<float>(n)); },
            [p](double, double, double x) { return p->convertTo0to1(static_cast<float>(x)); }));
    }

    std::optional<std::size_t> single() const
    {
        if (selected.count() != 1)
            return std::nullopt;
        for (std::size_t i = 0; i < slots.size(); ++i)
            if (selected.test(i))
                return i;
        return std::nullopt;
    }

    bool hasSelectedBand() const
    {
        if (snapshot)
            for (std::size_t i = 0; i < slots.size(); ++i)
                if (selected.test(i) && snapshot->targets.bands[i].present)
                    return true;
        return false;
    }

    void select(std::optional<std::size_t> index, bool toggle)
    {
        if (sliderDrag || !readCurrent())
            return;
        finishInteraction("select");
        frequency.hideTextBox(false);
        gain.hideTextBox(false);
        q.hideTextBox(false);
        if (!toggle)
            selected.reset();
        if (index)
        {
            setFocusedSlot(*index);
            if (toggle)
                selected.flip(*index);
            else
                selected.set(*index);
            if (overviewOpen && *index < overviewStart)
                setOverviewStart(*index);
            else if (overviewOpen && *index >= overviewStart + 8)
                setOverviewStart(*index - 7);
        }
        trace.record({"selection.changed", "select", -1, static_cast<std::int64_t>(selected.to_ulong()),
                      index ? static_cast<std::int64_t>(*index) : -1, toggle ? 1.0 : 0.0});
        syncControls();
        layoutInspector(true);
        repaint();
    }

    void setFocusedSlot(std::size_t index)
    {
        slots[focusedSlot].setWantsKeyboardFocus(false);
        focusedSlot = index;
        slots[index].setWantsKeyboardFocus(true);
    }

    void selectBandControl(std::size_t index)
    {
        const bool additive = juce::ModifierKeys::getCurrentModifiers().isCtrlDown();
        if (!additive || !selected.test(index))
            select(index, additive);
    }

    void append(Changes& changes, juce::RangedAudioParameter& p, float value)
    {
        const auto before = edits.graphValue(p).value_or(p.getValue());
        const auto after = p.convertTo0to1(value);
        trace.record({"parameter.proposed", "editor.append", p.getParameterIndex(), before != after, 0,
                      before, after, value});
        if (before != after)
            changes.push_back({ &p, before, after });
    }

    template <typename Value>
    std::function<void(Value)> guardedOverviewEdit(std::size_t index, const char* name)
    {
        if (!readCurrent() || !snapshot->targets.bands[index].present)
            return {};
        const auto expected = snapshot->targets.bands[index];
        const auto revision = snapshot->revision;
        const auto before = field(index, name).getValue();
        return [this, index, name, expected, revision, before](Value next)
        {
            if (!readCurrent() || snapshot->revision != revision
                || !dsp::sameStaticBand(snapshot->targets.bands[index], expected))
                return;
            change(field(index, name), static_cast<float>(next), false, before, revision);
        };
    }

    void change(juce::RangedAudioParameter& p, float value, bool continuous = false,
                std::optional<float> expected = {}, std::optional<std::uint64_t> expectedRevision = {})
    {
        if (!readCurrent() || sliderCanceled || (expectedRevision && snapshot->revision != *expectedRevision))
            return;
        if (!continuous)
            finishInteraction("change.single");
        Changes changes;
        if (expected)
        {
            const auto after = p.convertTo0to1(value);
            if (after != *expected) changes.push_back({&p, *expected, after});
        }
        else
            append(changes, p, value);
        edits.update(std::move(changes));
        if (!continuous)
            edits.finish();
        refresh();
    }

    void appendDynamicDefaults(Changes& changes, std::size_t index)
    {
        for (const auto* name : {"dynamicEnabled", "dynamicRangeDb", "dynamicThresholdDb",
                                 "dynamicAttackMs", "dynamicReleaseMs", "detectorSource", "thresholdDirection"})
        {
            auto& control = field(index, name);
            append(changes, control, control.convertFrom0to1(control.getDefaultValue()));
        }
    }

    void create(dsp::BandSpec spec)
    {
        if (!readCurrent())
            return;
        const auto& bands = snapshot->targets.bands;
        const auto absent = std::find_if(bands.begin(), bands.end(), [](const auto& band) { return !band.present; });
        if (absent == bands.end())
            return;
        createAt(static_cast<std::size_t>(absent - bands.begin()), spec);
    }

    bool createAt(std::size_t index, dsp::BandSpec spec, const EditorSnapshot* expected = nullptr)
    {
        if (sliderDrag || !readCurrent() || index >= slotCount || snapshot->targets.bands[index].present)
            return false;
        if (expected && !matchesGrabSnapshot(*snapshot, *expected))
            return false;
        finishInteraction("create");
        Changes changes;
        append(changes, field(index, "enabled"), 1);
        append(changes, field(index, "shape"), static_cast<float>(spec.shape));
        append(changes, field(index, "frequencyHz"), static_cast<float>(spec.frequencyHz));
        append(changes, field(index, "gainDb"), static_cast<float>(spec.gainDb));
        append(changes, field(index, "q"), static_cast<float>(spec.q));
        append(changes, field(index, "placement"), 0);
        appendDynamicDefaults(changes, index);
        if (expected)
            changes.push_back({&field(index, "present"), 0.0f, 1.0f});
        else
            append(changes, field(index, "present"), 1);
        const bool added = edits.update(std::move(changes));
        edits.finish();
        if (added) select(index, false);
        refresh();
        return added;
    }

    void resetSelection()
    {
        if (!readCurrent() || !hasSelectedBand())
            return;
        finishInteraction("resetSelection");
        Changes changes;
        for (std::size_t index = 0; index < slotCount; ++index)
            if (selected.test(index) && snapshot->targets.bands[index].present)
            {
                append(changes, field(index, "enabled"), 1);
                append(changes, field(index, "shape"), 0);
                append(changes, field(index, "frequencyHz"), 1000);
                append(changes, field(index, "gainDb"), 0);
                append(changes, field(index, "q"), 1);
                append(changes, field(index, "placement"), 0);
                appendDynamicDefaults(changes, index);
            }
        edits.update(std::move(changes));
        edits.finish();
        refresh();
    }

    void deleteSelection()
    {
        if (sliderDrag || !readCurrent())
            return;
        finishInteraction("deleteSelection");
        Changes changes;
        for (std::size_t i = 0; i < slots.size(); ++i)
            if (selected.test(i) && snapshot->targets.bands[i].present)
                append(changes, field(i, "present"), 0);
        edits.update(std::move(changes));
        edits.finish();
        refresh();
    }

    void stepHistory(bool forward)
    {
       #if WFAW_SATURATION_CANDIDATES
        if (navigateHistory) return navigateHistory(forward);
       #endif
        if (!readCurrent())
            return;
        finishInteraction("stepHistory");
        edits.step(forward);
        refresh();
    }

    void finishInteraction(const char* path, bool record = true)
    {
        endAuditionHold();
        resetGrab();
        resetMarquee();
        traceEnd(path);
        graphDragSource.reset();
        sliderDrag = false;
        wheelSlot.reset();
        edits.finish(record);
        updateHistoryButtons();
        syncControls();
        layoutInspector(false);
    }

    void showNodeMenu(std::size_t index)
    {
        if (index >= slotCount || !readCurrent() || !snapshot->targets.bands[index].present) return;
        juce::PopupMenu menu, shapes, placements;
        const auto band = snapshot->targets.bands[index];
        const auto revision = snapshot->revision;
        auto palette = std::make_shared<BandMenuLook>(colour(index));
        shapes.setLookAndFeel(palette.get());
        placements.setLookAndFeel(palette.get());
        ShapeIconButton::addShapeItems(shapes, band.spec.shape, colour(index), 100);
        menu.addSubMenu("Filter shape", shapes);
        addPlacementItems(placements, band.placement, colour(index), 200);
        menu.addSubMenu("Placement", placements);
        menu.addItem(1, "Enabled", true, band.enabled);
        const bool supported = dsp::dynamicShape(band.spec.shape);
        menu.addItem(6, supported ? "Dynamic EQ" : band.dynamics.enabled ? "Dynamic EQ (dormant)" : "Dynamic EQ (Bell and shelves)",
                     supported || band.dynamics.enabled, band.dynamics.enabled);
        if (band.dynamics.enabled)
        {
            const bool capturing = learnTicket && learn::Capture::slot(learnTicket) == index;
            menu.addItem(7, capturing ? "Cancel Threshold Learn" : "Learn Threshold", capturing || canLearn(index));
            juce::PopupMenu sources;
            sources.setLookAndFeel(palette.get());
            sources.addItem(8, "Internal", true, band.detectorSource == dsp::DetectorSource::internal);
            sources.addItem(9, "External", true, band.detectorSource == dsp::DetectorSource::external);
            menu.addSubMenu("Detector Source", sources);
        }
        menu.addItem(2, "Edit band values in overview");
        menu.addSeparator();
        menu.addItem(3, "Reset entire band to defaults");
        menu.addItem(4, "Remove band");
       #if WFAW_DRAG_DIAGNOSTICS
        menu.addSeparator();
        menu.addItem(5, traceFile.active() ? "Stop and save diagnostic trace" : "Start diagnostic trace",
                     !traceFile.failed());
       #endif
        juce::Component::SafePointer<EqEditor> safe(this);
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(this), [safe, index, band, revision, palette](int choice)
        {
            if (safe == nullptr || choice == 0 || !safe->readCurrent() || safe->snapshot->revision != revision
                || !dsp::sameStaticBand(safe->snapshot->targets.bands[index], band)) return;
            if (choice == 7)
            {
                if (!safe->learnTicket || learn::Capture::slot(safe->learnTicket) != index)
                    safe->expandedSlots.set(index);
               #if WFAW_SATURATION_CANDIDATES
                safe->dockOpen=true;
                safe->resized();
                safe->repaint();
               #else
                safe->inspectDynamics(index);
               #endif
                safe->toggleLearn(index);
                return;
            }
            if (choice == 8 || choice == 9)
            {
                safe->change(safe->field(index, "detectorSource"), choice == 9 ? 1.f : 0.f);
                return;
            }
            safe->select(index, false);
            if (choice >= 100 && choice < 105)
                safe->change(safe->field(index, "shape"), static_cast<float>(choice - 100));
            else if (choice >= 200 && choice < 205)
                safe->change(safe->field(index, "placement"), static_cast<float>(choice - 200));
            else if (choice == 1)
                safe->change(safe->field(index, "enabled"), safe->toggleState(index) ? 0.0f : 1.0f);
            else if (choice == 2)
            {
                safe->overviewOpen = true;
                safe->setOverviewStart(index > 7 ? std::min<std::size_t>(index, 16) : 0);
                safe->overviewFrequency[index].beginText();
            }
            else if (choice == 3) safe->resetSelection();
            else if (choice == 4) safe->deleteSelection();
            else if (choice == 6)
            {
                const auto& current = safe->snapshot->targets.bands[index];
                if (current.dynamics.enabled == band.dynamics.enabled
                    && (current.dynamics.enabled || dsp::dynamicShape(current.spec.shape)))
                {
                    safe->change(safe->field(index, "dynamicEnabled"), current.dynamics.enabled ? 0.0f : 1.0f);
                    safe->inspectDynamics(index);
                }
            }
           #if WFAW_DRAG_DIAGNOSTICS
            else if (choice == 5) safe->toggleTrace();
           #endif
        });
    }

    static void addPlacementItems(juce::PopupMenu& menu, routing::Placement current, juce::Colour tint, int firstId)
    {
        for (std::size_t i = 0; i < placementNames.size(); ++i)
        {
            const auto placement = static_cast<routing::Placement>(i);
            // Render the same 21 logical-pixel glyph at 3x for native DPI scaling.
            juce::Image image(juce::Image::ARGB, 63, 63, true);
            {
                juce::Graphics g(image);
                g.addTransform(juce::AffineTransform::scale(3.0f));
                paintBandNode(g, {0, 0, 21, 21}, tint, placement, true);
            }
            auto glyph = std::make_unique<juce::DrawableImage>();
            glyph->setImage(image);
            glyph->setBoundingBox(juce::Parallelogram<float>(juce::Rectangle<float>(0, 0, 21, 21)));
            menu.addItem(juce::PopupMenu::Item(placementNames[i]).setID(firstId + static_cast<int>(i))
                             .setColour(tint).setTicked(placement == current).setImage(std::move(glyph)));
        }
    }

    void setPlacementButton(SlotButton& button, std::size_t index)
    {
        const auto route = snapshot->targets.bands[index].placement;
        const auto ordinal = static_cast<std::size_t>(route);
        const auto label = "Band " + number(index) + " placement " + juce::String(placementNames[ordinal]);
        button.setButtonText(ordinal == 0 ? "ST" : placementLetters[ordinal]);
        button.setTitle(label);
        button.setTooltip(snapshot->channels == 1 && !routing::monoActive(route) ? label + " (dry in mono)" : label);
    }

    void showPlacementMenu(std::size_t index, juce::Component& anchor, bool useSelection)
    {
        if (!readCurrent() || !snapshot->targets.bands[index].present) return;
        auto affected = useSelection ? selected : std::bitset<slotCount>{};
        affected.set(index);
        const auto expected = *snapshot;
        juce::PopupMenu menu;
        addPlacementItems(menu, expected.targets.bands[index].placement, colour(index), 1);
        auto palette = std::make_shared<BandMenuLook>(colour(index));
        menu.setLookAndFeel(palette.get());
        const juce::Component::SafePointer<EqEditor> safe(this);
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&anchor)
                               .withStandardItemHeight(BandMenuLook::rowHeight)
                               .withInitiallySelectedItem(1 + static_cast<int>(expected.targets.bands[index].placement)),
            [safe, affected, expected, palette](int choice)
            {
                if (safe == nullptr || choice < 1 || choice > 5 || !safe->readCurrent()
                    || safe->snapshot->revision != expected.revision) return;
                for (std::size_t i = 0; i < slotCount; ++i)
                    if (affected.test(i) && !dsp::sameStaticBand(expected.targets.bands[i], safe->snapshot->targets.bands[i]))
                        return;
                safe->finishInteraction("placement");
                Changes changes;
                for (std::size_t i = 0; i < slotCount; ++i)
                    if (affected.test(i) && expected.targets.bands[i].present)
                        safe->append(changes, safe->field(i, "placement"), static_cast<float>(choice - 1));
                safe->edits.update(std::move(changes));
                safe->edits.finish();
                safe->refresh();
            });
    }

    std::array<juce::Component*, 10> contextualComponents()
    {
        return {&selection, &frequency, &gain, &q, &contextPitch, &shape, &enabled, &resetBand,
                &remove, &deselect};
    }

    void updateCursor(Point position)
    {
        const auto next = inPlot(position) ? std::optional<Point>(position) : std::nullopt;
        if (next != cursor) { cursor = next; repaint(graphBounds); }
    }

    juce::Rectangle<int> cursorReadoutBounds() const
    {
        const juce::Rectangle<int> origin{plotBounds.getX() + 8, plotBounds.getY() + 6, 112, 69};
        if (!snapshot) return origin;
        for (const auto dx : {0, 120})
            for (const auto dy : {0, 46, 92})
            {
                const auto candidate = origin.translated(dx, dy);
                bool occupied = false;
                for (std::size_t i = 0; i < slots.size() && !occupied; ++i)
                    if (snapshot->targets.bands[i].present)
                        occupied = candidate.expanded(18).contains(node(i).roundToInt());
                if (!occupied) return candidate;
            }
        return origin;
    }

    void paintCursor(juce::Graphics& g)
    {
        if (!cursor || !plotBounds.contains(cursor->toInt())) return;
        const auto hz = frequencyAt(std::clamp((cursor->x - plotBounds.getX()) / plotBounds.getWidth(), 0.0f, 1.0f));
        const auto db = gainAtY((cursor->y - plotBounds.getY()) / plotBounds.getHeight(), graphRangePreference);
        const auto pitch = nearestPitch(hz);
        if (!pitch) return;
        const auto frequencyText = hz < 1000 ? juce::String(hz, 1) + " Hz" : juce::String(hz / 1000, 2) + " kHz";
        const auto noteText = juce::String(pitch->name) + juce::String(pitch->octave)
            + " " + (pitch->cents >= 0 ? "+" : "") + juce::String(pitch->cents) + juce::String::fromUTF8("¢");
        const auto gainText = (db >= 0 ? "+" : "") + juce::String(db, 1) + " dB";
        auto box = cursorReadoutBounds();
       #if WFAW_SATURATION_CANDIDATES
        g.setColour(juce::Colour(0xed171b1e));
        g.fillRoundedRectangle(box.toFloat().expanded(5.f,3.f),5.f);
       #endif
        g.setFont(sansFont(19.0f));
        g.setColour(juce::Colours::white);
        g.drawText(frequencyText, box.removeFromTop(23), juce::Justification::centredLeft);
        g.setColour(juce::Colour(0xff50ed45));
        g.drawText(noteText, box.removeFromTop(23), juce::Justification::centredLeft);
        g.setColour(juce::Colours::white);
        g.drawText(gainText, box, juce::Justification::centredLeft);
    }

    bool ownsGraphDrag(const juce::MouseEvent& event) const
    {
        return graphDragSource && *graphDragSource == event.source;
    }

    bool slotKey(std::size_t index, const juce::KeyPress& key)
    {
        const auto code = key.getKeyCode();
        if (code == juce::KeyPress::pageUpKey || code == juce::KeyPress::pageDownKey)
        {
            const auto next = (index + (code == juce::KeyPress::pageUpKey ? slotCount - 1 : 1)) % slotCount;
            setFocusedSlot(next);
            if (overviewOpen && (next < overviewStart || next >= overviewStart + 8))
                setOverviewStart((next / 8) * 8);
            slots[next].grabKeyboardFocus();
            return true;
        }
        if (code == juce::KeyPress::F6Key && !key.getModifiers().isAnyModifierKeyDown())
        {
            bypass.grabKeyboardFocus();
            return true;
        }
        if (code == juce::KeyPress::spaceKey || code == juce::KeyPress::returnKey)
        {
            if (snapshot && !snapshot->targets.bands[index].present)
                createAt(index, {});
            else if (code == juce::KeyPress::spaceKey)
                select(index, key.getModifiers().isCtrlDown());
            else if (!key.getModifiers().isAnyModifierKeyDown())
                beginBandText(index);
            else return false;
            return true;
        }
        if (navigateBands(key)) return true;
        if ((selected.test(index) || code == juce::KeyPress::backspaceKey) && editSelectionKey(key))
            return true;
        return keyPressed(key);
    }

    bool navigateBands(const juce::KeyPress& key)
    {
        const auto modifiers = key.getModifiers();
        if (modifiers.isCtrlDown() || modifiers.isCommandDown() || modifiers.isAltDown()) return false;
        const int code = key.getKeyCode();
        if (code != juce::KeyPress::tabKey && code != juce::KeyPress::returnKey) return false;
        if (!readCurrent()) return false;
        if (code == juce::KeyPress::returnKey)
        {
            if (const auto index = single()) { beginBandText(*index); return true; }
            if (selected.test(focusedSlot)) { beginBandText(focusedSlot); return true; }
            return false;
        }
        const auto step = modifiers.isShiftDown() ? slotCount - 1 : 1;
        auto next = hasSelectedBand() ? focusedSlot : modifiers.isShiftDown() ? 0 : slotCount - 1;
        for (std::size_t n = 0; n < slotCount; ++n)
        {
            next = (next + step) % slotCount;
            if (!snapshot->targets.bands[next].present) continue;
            const bool slotHadFocus = slots[focusedSlot].hasKeyboardFocus(false);
            if (overviewOpen && (next < overviewStart || next >= overviewStart + 8))
                setOverviewStart((next / 8) * 8);
            select(next, false);
            if (slotHadFocus && slots[next].isShowing()) slots[next].grabKeyboardFocus();
            return true;
        }
        return false;
    }

    void beginBandText(std::size_t index)
    {
        if (!readCurrent() || !snapshot->targets.bands[index].present) return;
        if (!overviewOpen || index < overviewStart || index >= overviewStart + 8)
        {
            overviewOpen = true;
            setOverviewStart((index / 8) * 8);
        }
        select(index, false);
        overviewFrequency[index].beginText(true);
    }

    bool handleBandTextKey(std::size_t index, NumericField::Kind kind, const juce::KeyPress& key)
    {
        const auto modifiers = key.getModifiers();
        if (modifiers.isCtrlDown() || modifiers.isCommandDown() || modifiers.isAltDown()) return false;
        const int code = key.getKeyCode();
        if (code != juce::KeyPress::tabKey && code != juce::KeyPress::returnKey
            && code != juce::KeyPress::escapeKey && code != juce::KeyPress::F6Key) return false;
        std::array fields{&overviewFrequency[index], &overviewGain[index], &overviewQ[index]};
        auto current = static_cast<std::size_t>(kind);
        fields[current]->endKeyboardText(code != juce::KeyPress::escapeKey);
        if (code == juce::KeyPress::tabKey)
        {
            const auto step = modifiers.isShiftDown() ? fields.size() - 1 : 1;
            for (std::size_t n = 0; n < fields.size(); ++n)
            {
                current = (current + step) % fields.size();
                if (fields[current]->isShowing() && fields[current]->isEnabled())
                {
                    fields[current]->beginText(true);
                    return true;
                }
            }
        }
        if (code == juce::KeyPress::F6Key) bypass.grabKeyboardFocus();
        else if (slots[index].isShowing()) slots[index].grabKeyboardFocus();
        else grabKeyboardFocusIfShowing();
        return true;
    }

    bool editSelectionKey(const juce::KeyPress& key)
    {
        const int code = key.getKeyCode();
        if (code == juce::KeyPress::backspaceKey && !key.getModifiers().isAnyModifierKeyDown())
        {
            resetSelection();
            return true;
        }
        if (!hasSelectedBand())
            return false;
        if (code == juce::KeyPress::deleteKey)
        {
            deleteSelection();
            return true;
        }
        const double fine = key.getModifiers().isShiftDown() ? 0.1 : 1.0;
        const auto frequencyStep = std::log(2.0) / 12.0 * fine;
        const bool control = key.getModifiers().isCtrlDown();
        if (key.getModifiers().isAltDown() || (control && code != juce::KeyPress::upKey && code != juce::KeyPress::downKey))
            return false;
        double dx = 0, dy = 0, dq = 0;
        if (code == juce::KeyPress::leftKey) dx = -frequencyStep;
        else if (code == juce::KeyPress::rightKey) dx = frequencyStep;
        else if (code == juce::KeyPress::upKey || code == juce::KeyPress::downKey)
        {
            const double signedStep = code == juce::KeyPress::upKey ? fine : -fine;
            if (control) dq = std::log(1.1) * signedStep;
            else dy = signedStep;
        }
        else return false;
        if (readCurrent())
        {
            finishInteraction("editSelectionKey.begin");
            moveSelection(dx, dy, dq);
            finishInteraction("editSelectionKey.end");
        }
        return true;
    }

    bool matchesDragSelection()
    {
        for (std::size_t i = 0; i < slots.size(); ++i)
            if (selected.test(i) && (snapshot->targets.bands[i].present != dragTargets[i].present
                || snapshot->targets.bands[i].spec.shape != dragTargets[i].spec.shape))
            {
                trace.record({"drag.selection-mismatch", "matchesDragSelection", -1,
                              static_cast<std::int64_t>(i), 0, dragTargets[i].present ? 1.0 : 0.0,
                              snapshot->targets.bands[i].present ? 1.0 : 0.0, static_cast<double>(dragTargets[i].spec.shape),
                              static_cast<double>(snapshot->targets.bands[i].spec.shape)});
                return false;
            }
        return true;
    }

    void moveSelection(double logDelta, double gainDelta, double qDelta = 0)
    {
        const auto& bands = snapshot->targets.bands;
        // Clip the common deltas to the first bound. A group's ratios and gain offsets stay intact.
        for (std::size_t i = 0; i < slots.size(); ++i)
        {
            if (!selected.test(i) || !bands[i].present)
                continue;
            const auto& spec = bands[i].spec;
            logDelta = std::clamp(logDelta, std::log(plotMinHz / spec.frequencyHz),
                                           std::log(plotMaxHz / spec.frequencyHz));
            if (!graph::cut(spec.shape))
                gainDelta = constrainGainDrag(gainDelta, spec.gainDb);
            if (spec.shape == dsp::FilterShape::bell && qDelta != 0)
                qDelta = std::clamp(qDelta, std::min(0., std::log(.1 / spec.q)), std::max(0., std::log(24. / spec.q)));
        }
        Changes changes;
        for (std::size_t i = 0; i < slots.size(); ++i)
        {
            if (!selected.test(i) || !bands[i].present)
                continue;
            const auto& spec = bands[i].spec;
            if (logDelta != 0)
                append(changes, field(i, "frequencyHz"),
                       static_cast<float>(std::clamp(spec.frequencyHz * std::exp(logDelta), plotMinHz, plotMaxHz)));
            if (gainDelta != 0 && !graph::cut(spec.shape))
                append(changes, field(i, "gainDb"), static_cast<float>(spec.gainDb + gainDelta));
            if (qDelta != 0 && spec.shape == dsp::FilterShape::bell)
                append(changes, field(i, "q"), static_cast<float>(std::clamp(spec.q * std::exp(qDelta), .1, 24.)));
        }
        trace.record({"drag.delta", "moveSelection", -1, static_cast<std::int64_t>(changes.size()),
                      static_cast<std::int64_t>(selected.to_ulong()), logDelta, gainDelta});
        if (!edits.update(std::move(changes)))
            finishInteraction("moveSelection.edits-rejected");
        refresh();
    }

    double sampleRate() const { return snapshot && snapshot->sampleRate > 0 ? snapshot->sampleRate : 48000.0; }

    void cancelNumericGestures()
    {
        outputGainField.cancelGesture();
        for (auto* field : inspectorFields()) field->cancelGesture();
        for (auto* row : {&overviewFrequency, &overviewGain, &overviewQ})
            for (auto& field : *row) field.cancelGesture();
    }

    bool readCurrent()
    {
        const auto next = read();
        if (!next)
        {
            resetGrab();
            trace.record({"editor.snapshot-unavailable", "readCurrent"});
            return false;
        }
        if (grabDrag && !matchesGrabSnapshot(*next, grabDrag->expected))
            resetGrab();
        if (snapshot && next->revision != snapshot->revision)
        {
            retireAudition();
            resetMarquee();
            trace.record({"editor.snapshot-revision", "readCurrent", -1,
                          static_cast<std::int64_t>(snapshot->revision), static_cast<std::int64_t>(next->revision)});
            traceEnd("readCurrent.restore-revision");
            sliderCanceled = sliderDrag;
            graphDragSource.reset();
            sliderDrag = false;
            wheelSlot.reset();
            cancelNumericGestures();
            frequency.hideTextBox(true);
            gain.hideTextBox(true);
            q.hideTextBox(true);
        }
       #if WFAW_SATURATION_CANDIDATES
        const bool restored = snapshot && next->revision != snapshot->revision;
       #endif
        edits.synchronize(next->revision);
        snapshot = next;
       #if WFAW_SATURATION_CANDIDATES
        if (restored && historyRestored) historyRestored();
       #endif
        if (graphDragSource)
            for (std::size_t i = 0; i < slots.size(); ++i)
                if (selected.test(i) && snapshot->targets.bands[i].present)
                {
                    auto& spec = snapshot->targets.bands[i].spec;
                    if (auto& frequencyParam = field(i, "frequencyHz"); const auto value = edits.graphValue(frequencyParam))
                        spec.frequencyHz = frequencyParam.convertFrom0to1(*value);
                    if (auto& gainParam = field(i, "gainDb"); const auto value = edits.graphValue(gainParam))
                        spec.gainDb = gainParam.convertFrom0to1(*value);
                }
        return true;
    }

   #if WFAW_SATURATION_CANDIDATES
    void fitAutoGainStatus()
    {
        autoGainStatus.setFont(fitVisualText(visualFont(*this,14.f,VisualKey::toolbarType,juce::Font::bold,18.f),
                                            autoGainStatus.getText(),autoGainStatus.getWidth()-12));
    }
   #endif
    void refresh()
    {
        if (!readCurrent())
            return;
        outputGainField.setValue(snapshot->outputGainDb);
        autoGainButton.setToggleState(snapshot->autoGain, juce::dontSendNotification);
        matchButton.setEnabled(snapshot->autoGain && snapshot->gainView.canMatch);
        const auto view = snapshot->gainView;
        const auto value = (view.held.db > 0 ? "+" : "") + juce::String(view.held.db, 1) + " dB";
        const auto statusText = snapshot->autoGain ? (view.waiting || !view.held.valid ? (view.held.valid ? value + " · …" : juce::String("Waiting"))
                                                                  : view.held.limited ? value + " max" : value)
                                                 : juce::String{};
       #if WFAW_SATURATION_CANDIDATES
        if (autoGainStatus.getText()!=statusText)
        {
            autoGainStatus.setText(statusText, juce::dontSendNotification);
            fitAutoGainStatus();
        }
       #else
        autoGainStatus.setText(statusText, juce::dontSendNotification);
       #endif
        const bool targetsChanged = !painted || !sameStaticTargets(snapshot->targets, painted->targets)
                                   || snapshot->sampleRate != painted->sampleRate || snapshot->channels != painted->channels;
        if (!targetsChanged && painted->revision == snapshot->revision && painted->auxChannels == snapshot->auxChannels
            && sameTargets(snapshot->targets, painted->targets))
        {
            if (graphDragSource) layoutInspector(false);
            return;
        }
        if (targetsChanged)
        {
            if (auto calculated = graph::makeCurves(snapshot->targets, sampleRate(), snapshot->channels))
                curves = std::make_unique<graph::Curves>(std::move(*calculated));
            else
                curves.reset();
            rebuildCurves();
        }
        painted = snapshot;
        syncControls();
        layoutInspector(false);
        repaint();
    }

    void updateHistoryButtons()
    {
        undoButton.setEnabled(edits.canUndo());
        redoButton.setEnabled(edits.canRedo());
    }

    void syncControls()
    {
        if (!snapshot)
            return;
        const auto& targets = snapshot->targets;
        bypass.setToggleState(targets.bypass, juce::dontSendNotification);
        const auto count = std::count_if(targets.bands.begin(), targets.bands.end(), [](const auto& band) { return band.present; });
        info.setText(juce::String(snapshot->sampleRate > 0 ? juce::String(sampleRate() / 1000, 1) + " kHz" : "48 kHz preview")
                     + (targets.bypass ? "  |  Bypassed" : "  |  Target response")
                     + "  |  " + juce::String(static_cast<int>(count)) + "/24", juce::dontSendNotification);
        for (std::size_t i = 0; i < slots.size(); ++i)
        {
            const auto& band = targets.bands[i];
            if (!band.present) expandedSlots.reset(i);
            const auto status = band.present ? (band.enabled ? "On" : "Off") : "Empty";
           #if WFAW_SATURATION_CANDIDATES
            slots[i].setButtonText(band.present ? juce::String{} : "+ " + number(i));
           #else
            slots[i].setButtonText(band.present ? number(i) : "+ " + number(i));
           #endif
            slots[i].setTooltip(band.present
                ? "Select band " + number(i) + ". Ctrl-click to add to the selection."
                : "Create band " + number(i) + ".");
            slots[i].setTitle("Band " + number(i) + " " + status
                              + (band.present ? " " + shape.getItemText(static_cast<int>(band.spec.shape)) : "")
                              + (selected.test(i) ? ", selected" : ""));
            slots[i].setToggleState(selected.test(i), juce::dontSendNotification);
            slots[i].setAccent(band.present ? colour(i) : juce::Colour(0xff9b9ca2));
            overviewEnabled[i].setEnabled(band.present);
            overviewEnabled[i].setToggleState(band.enabled, juce::dontSendNotification);
            overviewShape[i].setEnabled(band.present);
            overviewShape[i].setShape(band.spec.shape);
            overviewShape[i].setTitle("Band " + number(i) + " " + ShapeIconButton::shapeName(band.spec.shape));
            overviewPlacement[i].setEnabled(band.present);
            setPlacementButton(overviewPlacement[i], i);
            auto& dynamics = overviewDynamics[i];
            const bool dormant = band.dynamics.enabled && !dsp::dynamicShape(band.spec.shape);
           #if WFAW_SATURATION_CANDIDATES
            const bool supported=dsp::dynamicShape(band.spec.shape);
            dynamics.setToggleState(band.dynamics.enabled,juce::dontSendNotification);
            dynamics.setAccent(band.dynamics.enabled && supported ? colour(i) : juce::Colour(0xff9aa3aa));
            dynamics.setTitle("Band "+number(i)+" dynamics");
            dynamics.setTooltip(dormant ? "Turn off stored dynamics. Cuts cannot process dynamics."
                : !supported ? "Choose Bell or a shelf to enable dynamics."
                : band.dynamics.enabled ? "Disable dynamics for band "+number(i) : "Enable dynamics for band "+number(i));
           #else
            dynamics.setAccent(dormant ? juce::Colour(0xffaaaab2) : colour(i));
            dynamics.setTitle("Band " + number(i) + (dormant ? " Dynamic EQ dormant" : " Dynamic EQ controls"));
            dynamics.setTooltip(dormant ? "Stored settings. Choose Bell or a shelf to use Dynamic EQ."
                                        : "Open this band's Dynamic EQ controls.");
           #endif
            for (auto* control : {&overviewFrequency[i], &overviewGain[i], &overviewQ[i]})
                control->setEnabled(band.present);
            overviewGain[i].setEnabled(band.present && !graph::cut(band.spec.shape));
            overviewQ[i].setEnabled(band.present && band.spec.shape == dsp::FilterShape::bell);
            overviewFrequency[i].setValue(band.spec.frequencyHz);
            overviewGain[i].setValue(band.spec.gainDb);
            overviewQ[i].setValue(band.spec.q);
            const auto opacity = band.present && band.enabled ? 1.0f : 0.45f;
            for (auto* component : overviewComponents(i)) component->setAlpha(band.present ? opacity : 0.75f);
           #if WFAW_SATURATION_CANDIDATES
            if (band.present)
            {
                overviewEnabled[i].setAlpha(1.f);
                dynamics.setAlpha(1.f);
                for (auto* field : {&overviewFrequency[i],&overviewGain[i],&overviewQ[i]})
                {
                    field->setAlpha(1.f);
                    field->setAccent(band.enabled ? colour(i) : juce::Colour(0xff9ca5aa));
                }
            }
           #endif
        }
        layoutOverview();
        updateHistoryButtons();

        const auto index = single();
        const bool editable = index && targets.bands[*index].present;
        const bool any = hasSelectedBand();
        for (auto* component : contextualComponents()) component->setVisible(false);
        for (auto* component : std::array<juce::Component*, 3>{&frequencyLabel, &gainLabel, &qLabel})
            component->setVisible(false);
        remove.setEnabled(any);
        if (!editable)
        {
            shape.setEnabled(false);
            frequency.setEnabled(false);
            gain.setEnabled(false);
            q.setEnabled(false);
            if (any)
                selection.setText(juce::String(static_cast<int>(selected.count())) + " slots selected",
                                  juce::dontSendNotification);
            boundSlot.reset();
            return;
        }

        const auto& band = targets.bands[*index];
        if (boundSlot != index)
        {
            bindSlider(frequency, field(*index, "frequencyHz"));
            bindSlider(gain, field(*index, "gainDb"));
            bindSlider(q, field(*index, "q"));
            const auto prefix = "Band " + number(*index) + " ";
            shape.setTitle(prefix + "shape");
            frequency.setTitle(prefix + "frequency in Hz");
            gain.setTitle(prefix + "gain in dB");
            q.setTitle(prefix + "Q");
            enabled.setTitle(prefix + "enabled");
            boundSlot = index;
        }
        shape.setEnabled(true);
        frequency.setEnabled(true);
        gain.setEnabled(!graph::cut(band.spec.shape));
        q.setEnabled(band.spec.shape == dsp::FilterShape::bell);
        enabled.setToggleState(band.enabled, juce::dontSendNotification);
        shape.setSelectedId(static_cast<int>(band.spec.shape) + 1, juce::dontSendNotification);
        syncSlider(frequency, band.spec.frequencyHz);
        syncSlider(gain, band.spec.gainDb);
        syncSlider(q, band.spec.q);
        if (const auto pitch = nearestPitch(band.spec.frequencyHz))
            contextPitch.setText(juce::String(pitch->name) + juce::String(pitch->octave)
                                 + " " + (pitch->cents >= 0 ? "+" : "")
                                 + juce::String(pitch->cents) + juce::String::fromUTF8("¢"),
                                 juce::dontSendNotification);

        auto description = "Band " + number(*index) + (band.enabled ? "  |  On" : "  |  Off");
        if (band.spec.frequencyHz > .49 * sampleRate())
            description += "  |  Effective " + juce::String(.49 * sampleRate(), 0) + " Hz";
        selection.setText(description, juce::dontSendNotification);
    }

    static void syncSlider(juce::Slider& slider, double x)
    {
        if (!slider.isMouseButtonDown(true) && slider.getValue() != x)
            slider.setValue(x, juce::dontSendNotification);
    }

    graph::Rect geometry() const
    {
        return {static_cast<double>(plotBounds.getX()), static_cast<double>(plotBounds.getY()),
                static_cast<double>(plotBounds.getWidth()), static_cast<double>(plotBounds.getHeight())};
    }

    Point screen(double hz, double db, bool clampGain = true) const
    {
        const auto y = clampGain ? yNormalized(db, graphRangePreference) : gainYUnclipped(db, graphRangePreference);
        return { plotBounds.getX() + static_cast<float>(xNormalized(hz)) * plotBounds.getWidth(),
                 plotBounds.getY() + static_cast<float>(y) * plotBounds.getHeight() };
    }

    bool inPlot(Point p) const { return plotBounds.toFloat().expanded(1).contains(p); }

    Point node(std::size_t index) const
    {
        auto spec = snapshot->targets.bands[index].spec;
        spec.frequencyHz = std::min(spec.frequencyHz, .49 * sampleRate());
        if (const auto result = graph::nodePosition(geometry(), spec, graphRangePreference))
            return {static_cast<float>(result->x), static_cast<float>(result->y)};
        return {};
    }

    std::optional<std::size_t> nodeHit(Point p) const
    {
        std::optional<std::size_t> hit;
        auto nearest = 13.0f;
        if (snapshot)
            for (std::size_t i = 0; i < slots.size(); ++i)
            {
                if (!snapshot->targets.bands[i].present)
                    continue;
                const auto distance = node(i).getDistanceFrom(p);
                if (distance < nearest)
                {
                    nearest = distance;
                    hit = i;
                }
            }
        return hit;
    }

    std::optional<std::size_t> hitBand(Point p) const
    {
        if (auto hit = nodeHit(p))
            return hit;
        std::optional<std::size_t> hit;
        float nearest = 6.0f;
        if (snapshot)
            for (std::size_t i = 0; i < slots.size(); ++i)
            {
                if (!snapshot->targets.bands[i].present || outlines[i].isEmpty())
                    continue;
                juce::Point<float> closest;
                outlines[i].getNearestPoint(p, closest, juce::AffineTransform(), 0.75f);
                const auto distance = closest.getDistanceFrom(p);
                // A flat zero-gain outline would intercept the entire empty workspace.
                if (distance < nearest && std::abs(closest.y - screen(1000, 0).y) > 2.0f)
                {
                    nearest = distance;
                    hit = i;
                }
            }
        return hit;
    }

    bool inspectorControlsFocused()
    {
        const auto fields = inspectorFields();
        return dynamicExpand.hasKeyboardFocus(true) || learnButton.hasKeyboardFocus(true)
            || internalSource.hasKeyboardFocus(true) || externalSource.hasKeyboardFocus(true)
            || thresholdAbove.hasKeyboardFocus(true) || thresholdBelow.hasKeyboardFocus(true)
            || contextBand.hasKeyboardFocus(true) || contextPlacement.hasKeyboardFocus(true)
            || std::any_of(fields.begin(), fields.end(), [](auto* field) { return field->hasKeyboardFocus(true); });
    }

    void updateDetectorReadout()
    {
        auto next = juce::Rectangle<int>{};
        if (!graphDragSource && dynamicPanel && !dynamicsExpanded && detectorField.showsThresholdValue() && !panel.isEmpty())
        {
            const auto handle = detectorField.getY() + detectorField.thresholdHandle().y;
            const auto y = std::clamp(handle - 10, plotBounds.getY(), plotBounds.getBottom() - 21);
            constexpr int width = 91;
            const auto clearance = juce::Rectangle<int>(30, 30).withCentre(inspectorAnchor.roundToInt());
            const juce::Rectangle<int> right{panel.getRight() + 5, y, width, 21};
            const auto left = right.withX(panel.getX() - width - 5);
            if (plotBounds.contains(right) && !right.intersects(clearance)) next = right;
            else if (plotBounds.contains(left) && !left.intersects(clearance)) next = left;
            else
            {
                const auto below = right.withPosition(detectorField.getX(), panel.getBottom() + 4)
                                        .constrainedWithin(plotBounds);
                const auto above = below.withY(panel.getY() - below.getHeight() - 4);
                if (!below.intersects(panel) && !below.intersects(clearance)) next = below;
                else if (plotBounds.contains(above) && !above.intersects(clearance)) next = above;
            }
        }
        const auto text = next.isEmpty() ? juce::String{} : detectorField.displayText();
        if (detectorReadout != next || detectorReadoutText != text)
        {
            if (!detectorReadout.isEmpty()) repaint(detectorReadout.expanded(1));
            detectorReadout = next;
            detectorReadoutText = text;
            if (!next.isEmpty()) repaint(next.expanded(1));
        }
    }

    void hideInspectorControls()
    {
        detectorField.setDetectorLevel({});
        for (auto* control : inspectorFields())
        {
            control->cancelGesture();
            control->setVisible(false);
        }
        for (auto* control : inspectorButtons()) control->setVisible(false);
        updateDetectorReadout();
    }

   #if WFAW_SATURATION_CANDIDATES
    void positionDock()
    {
        auto body=panel.reduced(7,2);
        // Keep the original three editable static values, including when the overview is hidden.
        auto band=body.removeFromLeft(40);
        contextBand.setBounds(band.removeFromTop(band.getHeight()/2));
        contextPlacement.setBounds(band);
        auto values=body.removeFromLeft(std::clamp(body.getWidth()/8,94,134));
        int left=3;
        for (auto* field : {&inspectorFrequency,&inspectorGain,&inspectorQ})
            field->setBounds(values.removeFromTop(values.getHeight()/left--));
        const int unit=(body.getWidth()-94)/6;
        const auto row=[](juce::Rectangle<int> bounds)
        {
            return bounds.withTrimmedTop(bounds.getHeight()*2/5).reduced(1,1);
        };
        dynamicRangeField.setBounds(row(body.removeFromLeft(unit)));
        thresholdField.setBounds(row(body.removeFromLeft(unit+14)));
        detectorField.setBounds(body.removeFromLeft(56));
        learnButton.setBounds(row(body.removeFromLeft(42)));
        attackField.setBounds(row(body.removeFromLeft(unit-10)));
        releaseField.setBounds(row(body.removeFromLeft(unit-10)));
        auto source=row(body.removeFromLeft(unit-4));
        internalSource.setBounds(source.removeFromLeft(source.getWidth()/2));
        externalSource.setBounds(source);
        auto trigger=row(body);
        thresholdAbove.setBounds(trigger.removeFromLeft(trigger.getWidth()/2));
        thresholdBelow.setBounds(trigger);
        for (auto* field : inspectorFields()) field->updateVisualFont();
    }

    void paintDock(juce::Graphics& g)
    {
        if (!dockOpen || dockBounds.isEmpty()) return;
        g.setColour(juce::Colour(0xff1d2124));
        g.fillRoundedRectangle(dockBounds.toFloat(),6.f);
        g.setColour(juce::Colour(0xffbdc4c8));
        g.setFont(visualFont(*this,14.f,VisualKey::contextType,juce::Font::bold,17.f));
        if (!inspectorSlot || !snapshot)
        {
            g.drawText("Select one band to edit dynamics",dockBounds,juce::Justification::centred);
            return;
        }
        const auto index=*inspectorSlot;
        const auto& band=snapshot->targets.bands[index];
        const auto label=[&](juce::Rectangle<int> field,const juce::String& text)
        {
            const auto title=field.withTop(dockBounds.getY()+3).withBottom(field.getY());
            g.setColour(juce::Colour(0xffbdc4c8));
            g.drawFittedText(text,title,juce::Justification::centred,1);
        };
        label(dynamicRangeField.getBounds(),!dsp::dynamicShape(band.spec.shape) ? "Dormant" :
            !band.dynamics.enabled ? "Range (off)" : !band.enabled ? "Band off" : "Range");
        label(thresholdField.getBounds(),"Threshold");
        label(learnButton.getBounds(),learnButton.getButtonText());
        label(attackField.getBounds(),"Attack");
        label(releaseField.getBounds(),"Release");
        label(internalSource.getBounds().getUnion(externalSource.getBounds()),
              band.detectorSource==dsp::DetectorSource::external && !snapshot->auxChannels ? "No aux" : "Source");
        label(thresholdAbove.getBounds().getUnion(thresholdBelow.getBounds()),"Trigger");
        g.setColour(colour(index));
        g.fillRoundedRectangle(dockBounds.toFloat().withWidth(4.f),2.f);
        g.setColour(juce::Colour(0xff343b40));
        for (int x : {dynamicRangeField.getX(), attackField.getX(),internalSource.getX(),thresholdAbove.getX()})
            g.drawVerticalLine(x-1,float(panel.getY()+7),float(panel.getBottom()-7));
    }
   #endif

    void layoutInspectorControls()
    {
        const auto index = *inspectorSlot;
        const auto& band = snapshot->targets.bands[index];
        const auto& dynamics = band.dynamics;
        const bool supported = dsp::dynamicShape(band.spec.shape);
        const bool external = band.detectorSource == dsp::DetectorSource::external;
        if (!dynamicPanel || !supported || !band.enabled || snapshot->targets.bypass || band.dynamics.rangeDb == 0
            || (external && !snapshot->auxChannels))
            detectorField.setDetectorLevel({});
        const std::array values{band.spec.frequencyHz, band.spec.gainDb, band.spec.q, dynamics.rangeDb,
                                dynamics.thresholdDb, dynamics.thresholdDb, dynamics.attackMs, dynamics.releaseMs};
        const std::array available{true, supported, band.spec.shape == dsp::FilterShape::bell,
                                   supported, supported, supported, supported, supported};
        const auto fields = inspectorFields();
        const bool interactive = !graphDragSource;
        for (auto* button : inspectorButtons()) button->setInterceptsMouseClicks(interactive, interactive);
        const auto accent = colour(index);
        const float opacity = band.enabled ? 1.f : .55f;
        const bool focusMeter = !dynamicsExpanded
            && (thresholdField.hasKeyboardFocus(true) || attackField.hasKeyboardFocus(true) || releaseField.hasKeyboardFocus(true));
        detectorField.setMeterTextAvailable(!dynamicsExpanded);
        for (std::size_t i = 0; i < fields.size(); ++i)
        {
            fields[i]->setAccent(accent);
            fields[i]->setInterceptsMouseClicks(interactive, interactive);
            fields[i]->setAlpha(opacity);
            fields[i]->setEnabled(available[i]);
            fields[i]->setValue(values[i]);
            fields[i]->setVisible(i < 3 || (dynamicPanel && (i < 5 || dynamicsExpanded)));
        }
       #if WFAW_SATURATION_CANDIDATES
        if (!dynamics.enabled) detectorField.setDetectorLevel({});
        positionDock();
       #else
        for (std::size_t i = 0; i < 3; ++i)
            fields[i]->setBounds(panel.getX() + 4, panel.getY() + 3 + static_cast<int>(i) * 20, 84, 20);
       #endif
        contextBand.setButtonText(number(index));
        contextBand.setTitle("Band " + number(index) + (band.enabled ? " enabled" : " disabled"));
        contextBand.setTooltip(band.enabled ? "Disable this band and keep its settings." : "Enable this band.");
        contextBand.setToggleState(band.enabled, juce::dontSendNotification);
        contextBand.setAccent(accent.withMultipliedAlpha(opacity));
       #if !WFAW_SATURATION_CANDIDATES
        contextBand.setBounds(panel.getX() + 88, panel.getY() + 4, 27, 21);
       #endif
        contextBand.setVisible(true);
        setPlacementButton(contextPlacement, index);
        contextPlacement.setAccent(accent.withMultipliedAlpha(opacity));
       #if !WFAW_SATURATION_CANDIDATES
        contextPlacement.setBounds(panel.getX() + 88, panel.getY() + 43, 26, 21);
       #endif
        contextPlacement.setVisible(true);
       #if !WFAW_SATURATION_CANDIDATES
        dynamicRangeField.setBounds(panel.getX() + 6, panel.getY() + 79, 106, 22);
        detectorField.setBounds(panel.getX() + 119, panel.getY() + 22, 62, 76);
        dynamicExpand.setBounds(panel.getRight() - 23, panel.getY() + 2, 22, 19);
        dynamicExpand.setDirection(dynamicsExpanded ? VectorArrowButton::Direction::left : VectorArrowButton::Direction::right);
        dynamicExpand.setTitle(dynamicsExpanded ? "Hide advanced dynamics" : "Show advanced dynamics");
        dynamicExpand.setTooltip(dynamicExpand.getTitle());
        dynamicExpand.setVisible(dynamicPanel);
       #endif
        const bool capturing = learnTicket && learnBand == index;
       #if !WFAW_SATURATION_CANDIDATES
        learnButton.setBounds(panel.getX() + 231, panel.getY() + 2, 22, 19);
       #endif
        learnButton.setButtonText(capturing ? "Stop" : "Learn");
        learnButton.setTitle(capturing ? "Cancel Threshold Learn" : "Learn Threshold");
        const bool learnAvailable = capturing || canLearn(index);
        learnButton.setEnabled(learnAvailable);
        learnButton.setVisible(dynamicPanel && dynamicsExpanded);
        updateLearnFace();
        for (auto* button : {&internalSource, &externalSource})
        {
            const bool selectsExternal = button == &externalSource;
       #if !WFAW_SATURATION_CANDIDATES
            button->setBounds(panel.getX() + 285, panel.getY() + (selectsExternal ? 49 : 28), 36, 20);
       #endif
            button->setToggleState(external == selectsExternal, juce::dontSendNotification);
            button->setAccent(external == selectsExternal ? accent : juce::Colour(0xffaaaab2));
            button->setVisible(dynamicPanel && dynamicsExpanded);
        }
        for (auto* button : {&thresholdAbove, &thresholdBelow})
        {
            const bool selectsBelow = button == &thresholdBelow;
            const bool below = dynamics.direction == dsp::ThresholdDirection::below;
       #if !WFAW_SATURATION_CANDIDATES
            button->setBounds(panel.getX() + 329, panel.getY() + (selectsBelow ? 49 : 28), 49, 20);
       #endif
            button->setToggleState(below == selectsBelow, juce::dontSendNotification);
            button->setAccent(below == selectsBelow ? accent : juce::Colour(0xffaaaab2));
            button->setVisible(dynamicPanel && dynamicsExpanded);
        }
       #if !WFAW_SATURATION_CANDIDATES
        const std::array advanced{&thresholdField, &attackField, &releaseField};
        for (std::size_t i = 0; i < advanced.size(); ++i)
            advanced[i]->setBounds(panel.getX() + 182, panel.getY() + 18 + static_cast<int>(i) * 31, 98, 21);
       #endif
        if (interactive && focusMeter && detectorField.isShowing() && detectorField.isEnabled()) detectorField.grabKeyboardFocus();
        updateDetectorReadout();
    }

    void layoutInspector(bool force)
    {
       #if WFAW_SATURATION_CANDIDATES
        auto target=single();
        if (!dockOpen || !snapshot || (target && !snapshot->targets.bands[*target].present))
            target.reset();
        if (inspectorSlot!=target || !dynamicExpand.isVisible())
        {
            hideInspectorControls();
            inspectorSlot=target;
            detectorField.setDetectorLevel({});
            repaint(dockBounds);
        }
        panel=dockBounds;
        dynamicPanel=dynamicsExpanded=target.has_value();
        if (target) layoutInspectorControls();
        if (force && dockOpen) repaint(dockBounds);
        dynamicExpand.setVisible(true);
        dynamicExpand.setDirection(dockOpen ? VectorArrowButton::Direction::up : VectorArrowButton::Direction::down);
        dynamicExpand.setTitle(dockOpen ? "Hide dynamics" : "Show dynamics");
        dynamicExpand.setTooltip(dynamicExpand.getTitle());
       #else
        const auto previousPanel = panel;
        if (!snapshot || !hoveredBand || !snapshot->targets.bands[*hoveredBand].present || graphBounds.isEmpty())
        {
            panel = {};
            dynamicPanel = false;
            inspectorSlot.reset();
            hideInspectorControls();
            repaint(previousPanel.expanded(2));
            tracePanel(previousPanel, "layoutReadout.hidden");
            return;
        }
        const auto anchor = node(*hoveredBand);
        const auto& band = snapshot->targets.bands[*hoveredBand];
        const bool dynamics = band.dynamics.enabled;
        const bool sameSlot = inspectorSlot == hoveredBand;
        if (!sameSlot) hideInspectorControls();
        inspectorSlot = hoveredBand;
        dynamicsExpanded = dynamics && expandedSlots.test(*hoveredBand);
        dynamicPanel = dynamics;
        std::array<graph::Point, slotCount + 2> others{};
        std::size_t count = 0;
        for (std::size_t i = 0; i < slots.size(); ++i)
            if (i != *hoveredBand && snapshot->targets.bands[i].present)
            {
                const auto position = node(i);
                others[count++] = {position.x, position.y};
            }
        if (cursor)
        {
            others[count++] = {cursor->x, cursor->y};
            const auto readout = cursorReadoutBounds().getCentre();
            others[count++] = {static_cast<double>(readout.x), static_cast<double>(readout.y)};
        }

        const auto interior = dynamics ? (graphDragSource ? plotBounds : plotBounds.reduced(4)) : graphBounds.reduced(5);
        const int width = dynamics ? (dynamicsExpanded ? 384 : 184) : 119;
        const int height = dynamics ? 104 : 68;
        const auto anchorPixel = anchor.roundToInt();
        if (graphDragSource)
        {
            const auto pointer = dragInspectorPointer.roundToInt();
            const auto safe = [&](juce::Rectangle<int> candidate)
            {
                return interior.contains(candidate) && !candidate.expanded(24).contains(anchorPixel)
                    && !candidate.expanded(24).contains(pointer);
            };
            const bool retained = sameSlot && previousPanel.getWidth() == width
                && previousPanel.getHeight() == height && safe(previousPanel);
            if (!retained)
            {
                panel = {};
                if (width <= interior.getWidth() && height <= interior.getHeight())
                {
                    constexpr int gap = 34;
                    double best = std::numeric_limits<double>::infinity();
                    const auto consider = [&](Point origin)
                    {
                        const std::array candidates{
                            origin.translated(width * -.5f, -height - gap),
                            origin.translated(width * -.5f, gap),
                            origin.translated(-width - gap, height * -.5f),
                            origin.translated(gap, height * -.5f),
                            origin.translated(-width - gap, -height - gap),
                            origin.translated(gap, -height - gap),
                            origin.translated(-width - gap, gap),
                            origin.translated(gap, gap)};
                        for (const auto& candidate : candidates)
                        {
                            const auto p = candidate.roundToInt();
                            const auto bounds = juce::Rectangle<int>{p.x, p.y, width, height}.constrainedWithin(interior);
                            if (!safe(bounds)) continue;
                            const auto center = bounds.getCentre().toFloat();
                            double score = center.getDistanceFrom(anchor);
                            if (!previousPanel.isEmpty()) score += center.getDistanceFrom(previousPanel.getCentre().toFloat()) * .5;
                            for (std::size_t i = 0; i < slots.size(); ++i)
                                if (i != graphDragSlot && selected.test(i) && snapshot->targets.bands[i].present
                                    && bounds.expanded(18).contains(node(i).roundToInt()))
                                    score += 1'000.;
                            if (score < best) { best = score; panel = bounds; }
                        }
                    };
                    consider(anchor);
                    consider(dragInspectorPointer);
                }
            }
            inspectorAnchor = anchor;
            inspectorInterior = interior;
            if (panel.isEmpty()) hideInspectorControls();
            else layoutInspectorControls();
            if (previousPanel != panel)
            {
                if (!previousPanel.isEmpty()) repaint(previousPanel.expanded(2));
                if (!panel.isEmpty()) repaint(panel.expanded(2));
                tracePanel(previousPanel, "layoutReadout.drag");
            }
            return;
        }
        const auto isClear = [anchorPixel](juce::Rectangle<int> bounds)
        {
            return !bounds.expanded(14).contains(anchorPixel);
        };
        const auto placed = graph::placePanel(
            {static_cast<double>(interior.getX()), static_cast<double>(interior.getY()),
             static_cast<double>(interior.getWidth()), static_cast<double>(interior.getHeight())},
            {anchor.x, anchor.y}, {static_cast<double>(width), static_cast<double>(height)},
            {others.data(), count}, 30.0, 14.0);
        // Hold the panel during a captured edit. Reposition after an edit only
        // when the new node position needs clearance.
        const bool editingControls = sameSlot && previousPanel.getWidth() == width
            && inspectorInterior == interior && !force
            && (sliderDrag || (inspectorControlsFocused() && isClear(previousPanel)));
        if (editingControls)
            panel = previousPanel;
        else if (sameSlot && !previousPanel.isEmpty() && inspectorAnchor == anchor && inspectorInterior == interior)
        {
            // Preserve the compact panel's position while typing, moving the meter
            // or receiving automation. Grow to the right if the node stays clear.
            auto next = previousPanel.withSize(width, height);
            if (next.getRight() > interior.getRight() || !isClear(next))
                next.setX(previousPanel.getRight() - width);
            if (interior.contains(next) && isClear(next))
                panel = next;
            else if (placed)
                panel = {juce::roundToInt(placed->x), juce::roundToInt(placed->y), width, height};
            else
                panel = {anchor.x < interior.getCentreX() ? interior.getRight() - width : interior.getX(),
                         interior.getY(), width, height};
        }
        else if (placed)
            panel = {juce::roundToInt(placed->x), juce::roundToInt(placed->y), width, height};
        else
            panel = {anchor.x < interior.getCentreX() ? interior.getRight() - width : interior.getX(),
                     interior.getY(), width, height};
        if (!editingControls) inspectorAnchor = anchor;
        inspectorInterior = interior;
        if (grabDrag || marquee) hideInspectorControls();
        else layoutInspectorControls();
        if (force || previousPanel != panel)
        {
            tracePanel(previousPanel, placed ? "layoutReadout.anchor" : "layoutReadout.fallback");
            repaint(previousPanel.expanded(2));
            repaint(panel.expanded(2));
        }
       #endif
    }

    void paintNodeReadout(juce::Graphics& g)
    {
       #if WFAW_SATURATION_CANDIDATES
        paintDock(g);
       #else
        if (grabDrag || marquee || panel.isEmpty() || !hoveredBand || !snapshot) return;
        const auto& band = snapshot->targets.bands[*hoveredBand];
        if (!band.present) return;
        g.setColour(juce::Colour(0xdc08080a));
        g.fillRoundedRectangle(panel.toFloat(), 5.0f);
        const auto& spec = band.spec;
        if (dynamicPanel)
        {
            g.setFont(sansFont(12.0f));
            g.setColour(juce::Colour(0xffc1c1c6));
            const auto label = dsp::dynamicShape(spec.shape) ? (band.enabled ? "Dynamic range" : "Band disabled")
                                                           : "Dynamics dormant";
            const bool external = band.detectorSource == dsp::DetectorSource::external;
            g.drawText(label, panel.getX() + 6, panel.getY() + 64, 106, 16, juce::Justification::centred);
            if (external && !dynamicsExpanded)
                g.drawText(snapshot->auxChannels ? "EXT" : "EXT off", panel.getX() + 115, panel.getY() + 3,
                           42, 17, juce::Justification::centred);
            if (dynamicsExpanded)
            {
                g.setColour(juce::Colour(0xff303035));
                g.drawVerticalLine(panel.getX() + 181, float(panel.getY() + 7), float(panel.getBottom() - 7));
                g.setColour(juce::Colour(0xffc1c1c6));
                for (const auto& [text, i] : {std::pair{"Threshold", 0}, std::pair{"Attack", 1}, std::pair{"Release", 2}})
                    g.drawText(text, panel.getX() + 183, panel.getY() + 5 + i * 31, i == 0 ? 45 : 95, 14,
                               i == 0 ? juce::Justification::centredLeft : juce::Justification::centred);
                g.drawText("Source", panel.getX() + 281, panel.getY() + 14, 43, 13, juce::Justification::centred);
                g.drawText("Trigger", panel.getX() + 329, panel.getY() + 14, 49, 13, juce::Justification::centred);
                if (external && !snapshot->auxChannels)
                    g.drawText("No aux", panel.getX() + 281, panel.getY() + 73, 43, 14, juce::Justification::centred);
            }
        }
       #endif
    }

    void rebuildGrid()
    {
        grid.clear();
        for (auto& path : frequencyLines) path.clear();
        for (const int db : gainTicks(graphRangePreference))
        {
            if (db == 0) continue;
            grid.startNewSubPath(screen(10, db));
            grid.lineTo(screen(30000, db));
        }
        const auto edge = gainLimit(graphRangePreference);
        const auto [lines, count] = graph::frequencyGrid(plotBounds.getWidth());
        for (std::size_t i = 0; i < count; ++i)
        {
            auto& line = frequencyLines[static_cast<std::size_t>(lines[i].level)];
            line.startNewSubPath(screen(lines[i].hz, edge));
            line.lineTo(screen(lines[i].hz, -edge));
        }
    }

    void rebuildCurves()
    {
        combined.clear();
        secondary.clear();
        hasDistinctResponse = false;
        for (auto& path : outlines) path.clear();
        for (auto& path : fills) path.clear();
        if (!curves || !snapshot || plotBounds.isEmpty())
            return;
        const auto& bands = snapshot->targets.bands;
        for (std::size_t j = 0; j < curves->count; ++j)
        {
            const auto& point = curves->points[j];
            const auto primaryDb = responseView == 0 ? point.totalDb : responseView == 1 ? point.views.leftDb : point.views.midDb;
            const auto secondaryDb = responseView == 1 ? point.views.rightDb : point.views.sideDb;
            const auto total = screen(point.hz, primaryDb, false);
            if (responseView != 0)
            {
                const auto position = screen(point.hz, secondaryDb, false);
                if (j == 0) secondary.startNewSubPath(position);
                else secondary.lineTo(position);
                hasDistinctResponse |= std::abs(primaryDb - secondaryDb) > 0.001;
            }
            if (j == 0) combined.startNewSubPath(total);
            else combined.lineTo(total);
            for (std::size_t i = 0; i < slots.size(); ++i)
            {
                if (!bands[i].present)
                    continue;
                const auto position = screen(point.hz, point.bandDb[i], false);
                if (j == 0) outlines[i].startNewSubPath(position);
                else outlines[i].lineTo(position);
            }
        }
        for (std::size_t i = 0; i < slots.size(); ++i)
            if (bands[i].present && bands[i].enabled)
            {
                fills[i] = outlines[i];
                fills[i].lineTo(screen(curves->points[curves->count - 1].hz, 0));
                fills[i].lineTo(screen(curves->points[0].hz, 0));
                fills[i].closeSubPath();
            }
        rebuildLiveResponse();
    }

    void rebuildLiveResponse()
    {
        liveCombined.clear();
        liveSecondary.clear();
        liveDistinct = false;
        if (!displayedFrame || !curves || plotBounds.isEmpty()) return;
        for (std::size_t j = 0; j < curves->count; ++j)
        {
            const auto hz = curves->points[j].hz;
            const auto views = graph::appliedViews(*displayedFrame, hz);
            if (!views)
            {
                liveCombined.clear();
                liveSecondary.clear();
                return;
            }
            const auto primary = responseView == 0 ? views->allDb : responseView == 1 ? views->leftDb : views->midDb;
            const auto second = responseView == 1 ? views->rightDb : views->sideDb;
            const auto point = screen(hz, primary, false);
            if (j == 0) liveCombined.startNewSubPath(point);
            else liveCombined.lineTo(point);
            if (responseView != 0)
            {
                const auto side = screen(hz, second, false);
                if (j == 0) liveSecondary.startNewSubPath(side);
                else liveSecondary.lineTo(side);
                liveDistinct |= std::abs(primary - second) > .001;
            }
        }
    }

    void refreshLiveResponse()
    {
        const auto* frame = liveResponse();
        if (!snapshot || snapshot->targets.bypass || !frame
            || frame->fs != snapshot->sampleRate || frame->channels != snapshot->channels)
            frame = nullptr;
        const auto meterSlot = inspectorSlot;
        std::optional<double> detector;
        if (frame && meterSlot && detectorField.isVisible())
        {
            const auto& band = snapshot->targets.bands[*meterSlot];
            const auto& meter = frame->slots[*meterSlot];
            if (dsp::active(band) && band.dynamics.enabled && dsp::dynamicShape(band.spec.shape) && meter.meterValid)
                detector = meter.detector;
        }
        detectorField.setDetectorLevel(detector);

        const bool active = frame && std::any_of(snapshot->targets.bands.begin(), snapshot->targets.bands.end(),
            [this](const auto& band)
            {
                return dsp::active(band) && dsp::dynamicShape(band.spec.shape) && band.dynamics.enabled
                    && band.dynamics.rangeDb != 0.0
                    && (snapshot->channels == 2 || routing::monoActive(band.placement));
            });
        if (active)
        {
            if (displayedFrame && displayedFrame->generation == frame->generation
                && graph::sameAppliedResponse(*displayedFrame, *frame)) return;
            displayedFrame = *frame;
        }
        else
        {
            if (!displayedFrame) return;
            displayedFrame.reset();
        }
        rebuildLiveResponse();
        repaint(plotBounds.expanded(2));
    }

    void paintAxes(juce::Graphics& g) const
    {
        g.setFont(visualFont(*this,18.5f,VisualKey::axisType,juce::Font::bold,22.f));
        g.setColour(juce::Colour(0xffd4d4d9));
       #if WFAW_SATURATION_CANDIDATES
        constexpr int captionWidth = 68;
        g.setFont(fitVisualText(visualFont(*this,16.f,VisualKey::axisType,juce::Font::bold,18.f),"EQ dB",captionWidth));
       #else
        constexpr int captionWidth = 43;
       #endif
        g.drawText("EQ dB", plotBounds.getX() + 3, plotBounds.getY() - 22, captionWidth, 18,
                   juce::Justification::centredLeft);
        for (const auto db : gainTicks(graphRangePreference))
           #if WFAW_SATURATION_CANDIDATES
            if (plotBounds.getHeight()>=135 || db==0 || std::abs(db)==gainLimit(graphRangePreference))
           #endif
            g.drawText(juce::String(db), plotBounds.getX() - 41, juce::roundToInt(screen(10, db).y) - 9,
                       34, 18, juce::Justification::centredRight);
        g.setFont(visualFont(*this,14.f,VisualKey::axisType,juce::Font::bold,19.f));
       #if WFAW_SATURATION_CANDIDATES
        g.setFont(fitVisualText(g.getCurrentFont(),"dBFS",35));
       #endif
        g.drawText("dBFS", plotBounds.getRight() - 40, plotBounds.getY() - 22, 36, 18,
                   juce::Justification::centredRight);
        for (int db : {0, -30, -60, -90})
        {
            const auto y = plotBounds.getBottom() - (db + 90.0) / 90.0 * plotBounds.getHeight();
            g.drawText(juce::String(db), plotBounds.getRight() + 4, juce::roundToInt(y) - 8,
                       38, 16, juce::Justification::centredLeft);
        }
        g.setFont(visualFont(*this,18.5f,VisualKey::axisType,juce::Font::bold,22.f));
        for (const int hz : ticks)
            g.drawText(hz >= 1000 ? juce::String(hz / 1000) + "k" : juce::String(hz),
                       juce::roundToInt(screen(hz, 0).x) - 18, plotBounds.getBottom() + 4,
                       36, 20, juce::Justification::centred);
    }

    void paintSpectrum(juce::Graphics& g)
    {
        if (plotBounds.isEmpty()) return;
        const bool mainValid = spectrum.valid && spectrum.stream == tap.currentStream() && spectrum.ticket == tap.captureTicket();
        const bool sidechainValid = analyzerSidechain.getToggleState() && hasLiveSidechainSpectrum();
        if (!mainValid && !sidechainValid) return;
        juce::Graphics::ScopedSaveState clip(g);
        g.reduceClipRegion(plotBounds);
        const auto width = plotBounds.getWidth();
        const auto bottom = static_cast<float>(plotBounds.getBottom());
        const auto draw = [&](const auto& powers, double rate, bool dashedTrace, juce::Colour line, juce::Colour fillColour)
        {
            juce::Path outline;
            int last = -1;
            for (int x = 0; x <= width; ++x)
            {
                const auto normalized = static_cast<double>(x) / width;
                const auto hz = frequencyAt(normalized);
                if (hz > rate * 0.5)
                    break;
                const auto lo = frequencyAt(std::max(0.0, (x - 0.5) / width));
                const auto hi = frequencyAt(std::min(1.0, (x + 0.5) / width));
                const auto power = analysis::displayPower(powers, rate, lo, hi);
                const auto db = std::clamp(analysis::powerDb(power), -90.0, 0.0);
                const auto y = bottom - static_cast<float>((db + 90.0) / 90.0 * plotBounds.getHeight());
                const auto screenX = static_cast<float>(plotBounds.getX() + x);
                if (last < 0) outline.startNewSubPath(screenX, y);
                else outline.lineTo(screenX, y);
                last = x;
            }
            if (last < 0) return;
            if (!dashedTrace)
            {
                juce::Path fill(outline);
                fill.lineTo(static_cast<float>(plotBounds.getX() + last), bottom);
                fill.lineTo(static_cast<float>(plotBounds.getX()), bottom);
                fill.closeSubPath();
                g.setColour(fillColour);
                g.fillPath(fill);
                g.setColour(line);
                g.strokePath(outline, juce::PathStrokeType(1.25f));
            }
            else
            {
                constexpr float dashes[]{3.0f, 3.0f};
                juce::Path dashed;
                juce::PathStrokeType(1.0f).createDashedStroke(dashed, outline, dashes, 2);
                g.setColour(line);
                g.fillPath(dashed);
            }
        };
        if (mainValid && analyzerPre.getToggleState())
            draw(spectrum.pre, spectrum.rate, true, juce::Colour(0xff818188).withAlpha(.78f), {});
        if (mainValid && analyzerPost.getToggleState())
        {
            draw(spectrum.post, spectrum.rate, false, juce::Colour(0xffaaaaaf).withAlpha(.72f),
                 juce::Colour(0xff77777e).withAlpha(.20f));
           #if WFAW_SATURATION_CANDIDATES
            paintedSerial = spectrum.serial;
           #endif
        }
        if (sidechainValid)
            draw(sidechainSpectrum.pre, sidechainSpectrum.rate, false, juce::Colour(0xffaa95cf).withAlpha(.8f),
                 juce::Colour(0xff8f72af).withAlpha(.14f));
        if (mainValid && analyzerPre.getToggleState() && analyzerPost.getToggleState())
        {
            g.setFont(sansFont(11.0f));
            g.setColour(juce::Colour(0xffb0b0b4));
            g.drawText("Pre  - -    Post  ____", plotBounds.reduced(8).withHeight(16),
                       juce::Justification::centredRight);
        }
    }

    void stopSpectrumWorker()
    {
        worker.reset();
        if (ownsWorkerClaim)
        {
            workerClaim.store(false, std::memory_order_release);
            ownsWorkerClaim = false;
        }
        spectrum.valid = false;
    }

    void updateSpectrumWorker()
    {
       #if WFAW_SATURATION_CANDIDATES
        if (!isVisible()) { stopSpectrumWorker(); stopSidechainWorker(); return; }
       #endif
        const bool showMain = analyzerPre.getToggleState() || analyzerPost.getToggleState();
        if (!showMain) stopSpectrumWorker();
        else if (!worker)
        {
            bool expected = false;
            if (workerClaim.compare_exchange_strong(expected, true, std::memory_order_acq_rel))
            {
                ownsWorkerClaim = true;
                try { worker = std::make_unique<analysis::SpectrumWorker>(tap); }
                catch (...) { stopSpectrumWorker(); }
            }
        }
        if (!analyzerSidechain.getToggleState()) stopSidechainWorker();
        else if (!sidechainWorker)
        {
            bool expected = false;
            if (sidechainWorkerClaim.compare_exchange_strong(expected, true, std::memory_order_acq_rel))
            {
                ownsSidechainWorkerClaim = true;
                try { sidechainWorker = std::make_unique<analysis::SpectrumWorker>(sidechainTap, false); }
                catch (...) { stopSidechainWorker(); }
            }
        }
        analyzerStatus.setVisible((showMain && !worker) || (analyzerSidechain.getToggleState() && !sidechainWorker));
        repaint(graphBounds);
    }

    void stopSidechainWorker()
    {
        sidechainWorker.reset();
        if (ownsSidechainWorkerClaim)
        {
            sidechainWorkerClaim.store(false, std::memory_order_release);
            ownsSidechainWorkerClaim = false;
        }
        sidechainSpectrum.valid = false;
    }

    void refreshSpectrum()
    {
        const auto refresh = [&](const auto& source, const auto& ring, auto& frame)
        {
            if (!source) return;
            const auto wasValid = frame.valid;
            const auto serial = frame.serial;
            const auto stream = frame.stream;
            if (!source->readLatest(frame) && frame.valid
                && (frame.ticket != ring.captureTicket() || frame.stream != ring.currentStream()))
                frame.valid = false;
            if (frame.valid != wasValid || (frame.valid && (frame.serial != serial || frame.stream != stream)))
                repaint(graphBounds);
        };
        refresh(worker, tap, spectrum);
        refresh(sidechainWorker, sidechainTap, sidechainSpectrum);
    }

    struct GrabDrag
    {
        juce::MouseInputSource source;
        EditorSnapshot expected;
        std::uint64_t ticket, stream;
        std::size_t slot;
        Point origin;
        bool startedShowing;
    };

    grab::Plot grabPlot() const noexcept
    {
        const auto rect = geometry();
        return {rect.x, rect.y, rect.w, rect.h, plotMinHz, plotMaxHz, -90., 0.};
    }

    static bool matchesGrabSnapshot(const EditorSnapshot& a, const EditorSnapshot& b) noexcept
    {
        return a.revision == b.revision && a.sampleRate == b.sampleRate && sameStaticTargets(a.targets, b.targets);
    }

    std::optional<std::size_t> emptyGrabSlot() const
    {
        if (snapshot)
            for (std::size_t i = 0; i < slotCount; ++i)
                if (!snapshot->targets.bands[i].present)
                    return i;
        return {};
    }

    bool grabFrameLive() const
    {
        return analyzerGrab.getToggleState() && worker && spectrum.valid && spectrum.stream == tap.currentStream()
            && spectrum.ticket == tap.captureTicket() && snapshot && spectrum.rate == snapshot->sampleRate;
    }

    void updateGrabPeaks()
    {
        if (!grabFrameLive())
        {
            peakFrame.reset();
            grabPeaks.count = 0;
            return;
        }
        const auto key = std::tuple{spectrum.ticket, spectrum.stream, spectrum.serial, analyzerPost.getToggleState()};
        if (peakFrame == key)
            return;
        peakFrame = key;
        const auto& powers = analyzerPost.getToggleState() ? spectrum.post : spectrum.pre;
        grabPeaks = grab::find(powers, spectrum.rate, {plotMinHz, std::min(plotMaxHz, spectrum.rate * 0.5)});
    }

    void clearGrabHover()
    {
        if (hoverPeak)
        {
            hoverPeak.reset();
            repaint(graphBounds);
        }
    }

    void resetGrab()
    {
        const bool wasDragging = grabDrag.has_value();
        if (wasDragging) stopWatchingPointer();
        grabDrag.reset();
        grabGesture.cancel();
        grabPointer.reset();
        clearGrabHover();
        if (wasDragging)
            repaint(graphBounds);
    }

    bool grabArmed() const
    {
        return hoverPeak && grabFrameLive()
            && juce::Time::getMillisecondCounter() - peakHoverAt >= 250u;
    }

    std::optional<grab::Peak> peakNear(Point p) const
    {
        if (!grabFrameLive() || !emptyGrabSlot() || graphDragSource || sliderDrag || wheelSlot || hitBand(p))
            return {};
        return grab::nearest(grabPeaks, grabPlot(), {p.x, p.y});
    }

    static bool samePeak(const grab::Peak& a, const grab::Peak& b)
    {
        return a.bin <= b.bin + 1 && b.bin <= a.bin + 1;
    }

    void refreshGrabHover()
    {
        if (grabDrag)
            return;
        // Polling the OS here would overwrite JUCE's active event modifiers
        // during the move that precedes a native mouse-down (including Ctrl selection).
        const auto peak = grabPointer && !juce::ModifierKeys::getCurrentModifiers().isAnyMouseButtonDown()
                        ? peakNear(*grabPointer) : std::nullopt;
        if (!peak)
        {
            clearGrabHover();
            return;
        }
        if (!hoverPeak || !samePeak(*hoverPeak, *peak))
            peakHoverAt = juce::Time::getMillisecondCounter();
        hoverPeak = peak;
        repaint(graphBounds);
    }

    bool beginGrab(const juce::MouseEvent& event)
    {
        if (grabDrag || !grabArmed() || event.mods.isCtrlDown() || !readCurrent())
            return false;
        refreshSpectrum();
        updateGrabPeaks();
        const auto peak = peakNear(event.position);
        const auto slot = emptyGrabSlot();
        if (!peak || !slot || !hoverPeak || !samePeak(*hoverPeak, *peak)
            || !grabGesture.begin(*peak, grabPlot(), {event.position.x, event.position.y}))
            return false;
        if (!watchPointerRelease(event))
        {
            resetGrab();
            return false;
        }
        grabDrag.emplace(GrabDrag{event.source, *snapshot, spectrum.ticket, spectrum.stream, *slot,
                                  event.position, isShowing()});
        grabPointer.reset();
        clearGrabHover();
        return true;
    }

    bool grabDragIsCurrent() const
    {
        return grabDrag && grabFrameLive() && (!grabDrag->startedShowing || isShowing())
            && spectrum.ticket == grabDrag->ticket && spectrum.stream == grabDrag->stream
            && matchesGrabSnapshot(*snapshot, grabDrag->expected);
    }

    void moveGrab(const juce::MouseEvent& event)
    {
        if (event.source != grabDrag->source)
            return;
        if (!event.mods.isLeftButtonDown() || !readCurrent() || !grabDragIsCurrent())
        {
            resetGrab();
            return;
        }
        if (grabGesture.move({event.position.x, event.position.y}, event.mods.isShiftDown(),
                             2.0 * gainLimit(graphRangePreference)))
            repaint(graphBounds);
    }

    void releaseGrab(const juce::MouseEvent& event)
    {
        if (event.source != grabDrag->source)
            return;
        refreshSpectrum();
        // JUCE reports the pre-release modifiers in mouseUp. On Windows a
        // capture-loss mouseUp looks identical unless the HWND sees the real release.
        if (!pointerWasReleased() || !event.mods.isLeftButtonDown()
            || !getLocalBounds().toFloat().contains(event.position) || !readCurrent() || !grabDragIsCurrent())
        {
            resetGrab();
            return;
        }
        const auto completed = *grabDrag;
        const auto proposal = grabGesture.commit();
        resetGrab();
        if (proposal && createAt(completed.slot, {dsp::FilterShape::bell, proposal->hz, proposal->gainDb, proposal->q},
                                 &completed.expected))
        {
            lastGrabRelease = completed.origin;
            lastGrabReleaseAt = juce::Time::getMillisecondCounter();
        }
    }

    bool watchPointerRelease(const juce::MouseEvent& event)
    {
       #if JUCE_WINDOWS
        auto* peer = getPeer();
        const auto window = peer ? static_cast<HWND>(peer->getNativeHandle()) : nullptr;
        if (!window || !event.source.isMouse()
            || !SetWindowSubclass(window, pointerWindowProc, reinterpret_cast<UINT_PTR>(this), reinterpret_cast<DWORD_PTR>(this)))
            return false;
        pointerWindow = window;
       #else
        juce::ignoreUnused(event);
       #endif
        return true;
    }

    bool pointerWasReleased() const
    {
       #if JUCE_WINDOWS
        return nativePointerRelease;
       #else
        return !juce::ModifierKeys::getCurrentModifiersRealtime().isLeftButtonDown();
       #endif
    }

    void stopWatchingPointer()
    {
       #if JUCE_WINDOWS
        if (const auto window = std::exchange(pointerWindow, nullptr))
            RemoveWindowSubclass(window, pointerWindowProc, reinterpret_cast<UINT_PTR>(this));
        nativePointerRelease = false;
       #endif
    }

    juce::Rectangle<float> marqueeBounds() const
    {
        return juce::Rectangle<float>(marquee->start, marquee->current).getIntersection(plotBounds.toFloat());
    }

    void resetMarquee()
    {
        if (!marquee) return;
        marquee.reset();
        stopWatchingPointer();
        repaint(graphBounds);
    }

    void releaseMarquee(const juce::MouseEvent& event)
    {
        if (event.source != marquee->source) return;
        if (!pointerWasReleased() || !event.mods.isLeftButtonDown() || !readCurrent() || !marquee)
        {
            resetMarquee();
            return;
        }
        marquee->current = event.position;
        const auto bounds = marqueeBounds();
        const bool dragged = marquee->dragged;
        const bool additive = marquee->additive;
        resetMarquee();
        if (!dragged)
        {
            if (!additive) select(std::nullopt, false);
            return;
        }
        if (!additive) selected.reset();
        for (std::size_t i = 0; i < slots.size(); ++i)
            if (snapshot->targets.bands[i].present && bounds.contains(node(i)))
                selected.set(i);
        if (const auto slot = single()) setFocusedSlot(*slot);
        hoveredBand.reset();
        syncControls();
        layoutInspector(true);
        repaint();
    }

#if JUCE_WINDOWS
    static LRESULT CALLBACK pointerWindowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam,
                                           UINT_PTR, DWORD_PTR data)
    {
        auto& editor = *reinterpret_cast<EqEditor*>(data);
        if (message == WM_LBUTTONUP)
        {
            const juce::Component::SafePointer<EqEditor> lifetime(&editor);
            editor.nativePointerRelease = true;
            const auto result = DefSubclassProc(window, message, wParam, lParam);
            if (auto* current = lifetime.getComponent())
                current->nativePointerRelease = false;
            return result;
        }
        if ((message == WM_CAPTURECHANGED && !editor.nativePointerRelease)
            || message == WM_CANCELMODE || message == WM_NCDESTROY)
        {
            editor.resetMarquee();
            editor.resetGrab();
        }
        return DefSubclassProc(window, message, wParam, lParam);
    }
#endif

    bool suppressGrabDoubleClick(const juce::MouseEvent& event)
    {
        const auto last = std::exchange(lastGrabRelease, std::nullopt);
        return last && event.position.getDistanceFrom(*last) <= 14.0f
            && juce::Time::getMillisecondCounter() - lastGrabReleaseAt
                <= static_cast<unsigned>(juce::MouseEvent::getDoubleClickTimeout());
    }

    void paintGrab(juce::Graphics& g)
    {
        juce::Graphics::ScopedSaveState clip(g);
        g.reduceClipRegion(plotBounds);
        auto label = [&](Point at, const juce::String& text, juce::Colour tint, int width)
        {
            const juce::Rectangle<int> box(
                std::clamp(juce::roundToInt(at.x) + 9, plotBounds.getX(), plotBounds.getRight() - width),
                std::clamp(juce::roundToInt(at.y) - 24, plotBounds.getY(), plotBounds.getBottom() - 19), width, 19);
            g.setColour(juce::Colour(0xee151519));
            g.fillRoundedRectangle(box.toFloat(), 4.0f);
            g.setColour(tint);
            g.setFont(sansFont(11.0f));
            g.drawText(text, box.reduced(5, 0), juce::Justification::centredLeft);
        };
        if (const auto proposal = grabGesture.preview(); proposal && grabDragIsCurrent())
        {
            const auto designed = dsp::design({dsp::FilterShape::bell, proposal->hz, proposal->gainDb, proposal->q}, spectrum.rate);
            if (!designed)
                return;
            juce::Path preview;
            bool started = false;
            auto append = [&](double hz)
            {
                if (const auto h = dsp::response(designed->coefficients, hz, spectrum.rate))
                {
                    const auto point = screen(hz, magnitudeDb(*h), false);
                    if (started) preview.lineTo(point);
                    else { preview.startNewSubPath(point); started = true; }
                }
            };
            bool centerAdded = false;
            for (int i = 0; i <= 320; ++i)
            {
                const auto hz = frequencyAt(i / 320.0);
                if (!centerAdded && hz > designed->effectiveFrequencyHz)
                {
                    append(designed->effectiveFrequencyHz);
                    centerAdded = true;
                }
                if (hz > spectrum.rate * 0.5)
                    break;
                append(hz);
            }
            const auto tint = colour(grabDrag->slot).withAlpha(0.8f);
            const float dash[]{5.f, 4.f};
            juce::Path dashed;
            juce::PathStrokeType(1.6f).createDashedStroke(dashed, preview, dash, 2);
            g.setColour(tint);
            g.fillPath(dashed);
            const auto center = screen(designed->effectiveFrequencyHz, proposal->gainDb);
            g.drawEllipse(juce::Rectangle<float>(12, 12).withCentre(center), 1.5f);
            label(center, juce::String(proposal->hz, 1) + " Hz   "
                  + juce::String(proposal->gainDb, 1) + " dB   Q 4", tint, 155);
        }
        else if (grabArmed())
        {
            if (const auto marker = grab::position(grabPlot(), *hoverPeak))
            {
                const Point center{static_cast<float>(marker->x), static_cast<float>(marker->y)};
                const auto tint = juce::Colour(0xffc5c5cb);
                g.setColour(tint);
                g.drawEllipse(juce::Rectangle<float>(11, 11).withCentre(center), 1.4f);
                const bool both = analyzerPre.getToggleState() && analyzerPost.getToggleState();
                label(center, (both ? juce::String("Post  ") : juce::String()) + juce::String(hoverPeak->hz, 1)
                      + " Hz   " + juce::String(hoverPeak->dbfs, 1) + " dBFS", tint, both ? 155 : 128);
            }
        }
    }

    void paintResponse(juce::Graphics& g)
    {
        if (!curves || !snapshot)
            return;
        const bool showLive = displaysLiveDynamics();
        const bool distinct = showLive ? liveDistinct : hasDistinctResponse;
        {
            juce::Graphics::ScopedSaveState clip(g);
            g.reduceClipRegion(plotBounds.expanded(1));
            constexpr float dashes[]{4.0f, 4.0f};
            for (std::size_t i = 0; i < slots.size(); ++i)
            {
                const auto& band = snapshot->targets.bands[i];
                if (!band.present)
                    continue;
               #if WFAW_SATURATION_CANDIDATES
                const bool focus=selected.test(i);
                const auto fill=visualDesign(*this).ratio(VisualKey::responseFill);
                g.setColour(colour(i).withAlpha(fill*(band.enabled ? (focus ? 1.65f : 1.f) : .22f)));
                g.fillPath(fills[i]);
                g.setColour(colour(i).withAlpha(!band.enabled ? .45f : focus ? 1.f : .78f));
                const juce::PathStrokeType stroke(focus ? 1.8f : 1.f);
               #else
                g.setColour(colour(i).withAlpha(graph::bandFillOpacity));
                g.fillPath(fills[i]);
                g.setColour(colour(i));
                const juce::PathStrokeType stroke(selected.test(i) ? 2.0f : 1.25f);
               #endif
                if (band.enabled)
                    g.strokePath(outlines[i], stroke);
                else
                {
                    juce::Path dashed;
                    stroke.createDashedStroke(dashed, outlines[i], dashes, 2);
                    g.fillPath(dashed);
                }
            }
            if (distinct)
            {
                juce::Path dashed;
                constexpr float responseDashes[]{7.0f, 5.0f};
                juce::PathStrokeType(2.0f).createDashedStroke(dashed, showLive ? liveSecondary : secondary, responseDashes, 2);
                g.setColour(juce::Colour(0xffd4d4d9));
                g.fillPath(dashed);
            }
           #if WFAW_SATURATION_CANDIDATES
            g.setColour(juce::Colour(0xffffefc8));
            g.strokePath(showLive ? liveCombined : combined,juce::PathStrokeType(2.4f,juce::PathStrokeType::curved));
           #else
            g.setColour(juce::Colour(gold));
            g.strokePath(showLive ? liveCombined : combined, juce::PathStrokeType(3.2f, juce::PathStrokeType::curved));
           #endif
        }
        if (responseView != 0)
        {
            auto legend = plotBounds.reduced(10).removeFromTop(19).removeFromRight(104);
            g.setFont(sansFont(14.0f));
            if (distinct)
            {
               #if WFAW_SATURATION_CANDIDATES
                g.setColour(juce::Colour(0xffffefc8));
               #else
                g.setColour(juce::Colour(gold));
               #endif
                g.drawText(responseView == 1 ? "Left" : "Mid", legend.removeFromLeft(49), juce::Justification::centredRight);
                g.setColour(juce::Colour(0xffd4d4d9));
                g.drawText(responseView == 1 ? "Right" : "Side", legend, juce::Justification::centredRight);
            }
            else if (snapshot->channels == 1)
                g.drawText("Mono response", legend, juce::Justification::centredRight);
            else
                g.drawText(responseView == 1 ? "Left = Right" : "Mid = Side", legend, juce::Justification::centredRight);
        }
        if (showLive)
        {
            auto label = plotBounds.reduced(10).removeFromTop(19)
                                   .removeFromRight(responseView == 0 ? 107 : 222).withWidth(103);
            for (std::size_t i = 0; i < slots.size(); ++i)
                if (snapshot->targets.bands[i].present && label.expanded(11).contains(node(i).roundToInt()))
                {
                    label.translate(-110, 0);
                    break;
                }
            g.setColour(juce::Colour(0xffaaaab2));
            g.setFont(sansFont(12.0f));
            g.drawText("Frozen response", label, juce::Justification::centredRight);
        }
    }

    void paintNodes(juce::Graphics& g)
    {
        if (!curves || !snapshot)
            return;
        g.setFont(sansFont(12.0f));
        const auto& style = visualDesign(*this);
       #if WFAW_SATURATION_CANDIDATES
        const auto hover = hoverNode();
       #endif
        // Selected handles are painted last. Hit-test ties still use the stable slot index.
        for (const bool selectedPass : {false, true})
            for (std::size_t i = 0; i < slots.size(); ++i)
            {
                const auto& band = snapshot->targets.bands[i];
                if (!band.present || selected.test(i) != selectedPass)
                    continue;
                const auto position = node(i);
               #if WFAW_SATURATION_CANDIDATES
                const auto diameter = nodeDiameter(style,selectedPass);
               #else
                const auto diameter = 21.f*style.ratio(VisualKey::node);
               #endif
                const auto bounds = juce::Rectangle<float>(diameter, diameter).withCentre(position);
                if (selectedPass)
                {
                    g.setColour(visualRing(style,colour(i)));
                    g.drawEllipse(bounds.expanded(float(style.get(VisualKey::ringGap))), 1.5f*style.ratio(VisualKey::ring));
                }
               #if WFAW_SATURATION_CANDIDATES
                else if (hover && *hover == i)
                {
                    g.setColour(visualTextInk(colour(i)).withAlpha(.72f));
                    g.drawEllipse(bounds.expanded(3.f), 1.2f);
                }
               #endif
                if (auditionSlot == i && hasAudibleAudition())
                {
                    g.setColour(juce::Colour(gold));
                    g.drawEllipse(bounds.expanded(6.0f), 1.5f);
                }
               #if WFAW_SATURATION_CANDIDATES
                g.setColour(juce::Colour(0xff080a0b));
                g.fillEllipse(bounds.expanded(1.3f));
                g.setColour(colour(i));
                if (band.enabled) g.fillEllipse(bounds);
                else g.drawEllipse(bounds,1.35f);
                const auto digits=juce::String(int(i+1));
                g.setFont(fitVisualText(visualFont(*this,13.f,VisualKey::axisType,juce::Font::bold,diameter-1.f),
                                        digits,int(diameter)-3));
                if (band.enabled) g.setColour(juce::Colour(0xff070809));
                g.drawText(digits,bounds,juce::Justification::centred,false);
                if (band.placement!=routing::Placement::stereo)
                {
                    const auto badge=bounds.withSizeKeepingCentre(14.f,14.f).translated(.68f*diameter,0.f);
                    g.setColour(juce::Colour(0xff141719));
                    g.fillRoundedRectangle(badge,3.f);
                    g.setColour(colour(i));
                    g.drawText(placementLetters[std::size_t(band.placement)],badge,juce::Justification::centred,false);
                }
               #else
                paintBandNode(g, bounds, colour(i), band.placement, band.enabled);
               #endif
                if (const auto direction = offScaleDirection(graph::nodeGain(band.spec), graphRangePreference))
                {
                    const auto base = position.y - 17.5f * direction;
                    juce::Path arrow;
                    arrow.addTriangle(position.x - 4.0f, base, position.x + 4.0f, base,
                                      position.x, position.y - 22.5f * direction);
                    g.setColour(colour(i));
                    g.fillPath(arrow);
                }
            }
    }

    void grabKeyboardFocusIfShowing()
    {
        if (isShowing())
            grabKeyboardFocus();
    }

    void changeAuditionMode()
    {
        endAuditionHold();
        if (auditionButton.getToggleState())
        {
            if (ownsAuditionPublisher && isShowing() && readCurrent() && snapshot->sampleRate > 0
                && !auditionControl.offline.load(std::memory_order_acquire))
            {
                if (!snapshot->targets.bypass)
                {
                    auditionToken = auditionControl.requests.currentToken();
                    if (!auditionControl.requests.publish(*auditionToken, true))
                        refreshAudition();
                }
            }
            else
                retireAudition();
        }
        else
        {
            retireAudition();
        }
        refreshAudition();
    }

    void beginAuditionHold(std::size_t slot)
    {
        refreshAudition();
        if (!auditionButton.getToggleState() || !ownsAuditionPublisher || !snapshot
            || snapshot->targets.bypass || auditionControl.offline.load(std::memory_order_acquire))
            return;
        auditionToken = auditionControl.requests.currentToken();
        if (!auditionControl.requests.publish(*auditionToken, true, slot))
        {
            refreshAudition();
            return;
        }
        auditionSlot = slot;
        refreshAudition();
    }

    void endAuditionHold()
    {
        if (!auditionSlot)
            return;
        auditionSlot.reset();
        if (auditionToken)
            auditionControl.requests.publish(*auditionToken, auditionButton.getToggleState());
        repaint(graphBounds);
    }

    void retireAudition()
    {
        if (auditionToken) auditionControl.requests.invalidateIfCurrent(*auditionToken);
        auditionToken.reset();
        auditionSlot.reset();
        auditionButton.setToggleState(false, juce::dontSendNotification);
    }

    void refreshAudition()
    {
        if (auditionToken && (!isShowing() || *auditionToken != auditionControl.requests.currentToken()))
        {
            if (isShowing() && auditionControl.requests.currentToken()
                    == auditionControl.bypassToken.load(std::memory_order_acquire))
            {
                auditionToken.reset();
                auditionSlot.reset();
            }
            else retireAudition();
        }
        const bool audible = hasAudibleAudition();
        if (audible != auditionWasAudible)
        {
            auditionWasAudible = audible;
            repaint(graphBounds);
        }
        auditionButton.setDescription(audible ? "Audition monitoring active" : "Audition monitoring inactive");
    }

    void timerCallback() override
    {
        trace.record({"editor.timer", "timerCallback", -1, graphDragSource.has_value()});
        if (wheelSlot && juce::Time::getMillisecondCounter() - wheelAt >= 220)
            finishInteraction("timerCallback.wheel-timeout");
        refresh();
        pollThresholdLearning();
        pollDynamics();
        updateDetectorReadout();
        refreshAudition();
        refreshSpectrum();
        updateGrabPeaks();
        if (grabDrag && !grabDragIsCurrent())
            resetGrab();
        refreshGrabHover();
        if (hoveredBand && !graphDragSource &&
            juce::Time::getMillisecondCounter() - hoverAt >= 350 &&
            !contextPlacement.isMouseOverOrDragging() && !contextPlacement.hasKeyboardFocus(true)
            && !(inspectorControlsFocused() || sliderDrag || panel.expanded(12).contains(getMouseXYRelative())) &&
            (!isShowing() || hitBand(getMouseXYRelative().toFloat()) != hoveredBand))
        {
            hoveredBand.reset();
            layoutInspector(true);
        }
       #if WFAW_DRAG_DIAGNOSTICS
        if (traceFile.active() && (trace.full() || traceFile.failed()))
            stopTrace();
       #endif
    }

    juce::AudioProcessor& owner;
    Read read;
    DragTrace& trace;
    EditorEdits edits;
   #if WFAW_SATURATION_CANDIDATES
    std::function<void(bool)> navigateHistory;
    std::function<void()> historyRestored;
    std::uint64_t paintedSerial{};
   #endif
    analysis::TapRing<>& tap;
    std::atomic_bool& workerClaim;
    analysis::TapRing<>& sidechainTap;
    std::atomic_bool& sidechainWorkerClaim;
    std::atomic<unsigned>& analyzerPreference;
    audition::Control& auditionControl;
    GainRange& graphRangePreference;
    telemetry::ResponseStream::Reader responseReader;
    learn::Capture& learning;
    learn::Capture::Ticket learnTicket = 0;
    std::uint64_t learnRevision = 0;
    std::size_t learnBand = 0;
    float learnBefore = 0.f;
    dsp::ThresholdDirection learnDirection = dsp::ThresholdDirection::above;
    juce::uint32 learnAt = 0;
    LearnButton::Face learnStatus = LearnButton::Face::ready;
    LearnButton learnButton;
    SlotButton internalSource, externalSource, thresholdAbove, thresholdBelow;
    std::array<RangeButton, gainRanges.size()> rangeButtons;
    juce::Label outputLabel;
    NumericField outputGainField;
    AuditionButton auditionButton;
    std::optional<audition::RequestMailbox::Token> auditionToken;
    std::optional<std::size_t> auditionSlot;
    bool ownsAuditionPublisher = false, auditionWasAudible = false;
    std::unique_ptr<analysis::SpectrumWorker> worker;
    analysis::SpectrumWorker::Display spectrum;
    bool ownsWorkerClaim = false;
    std::unique_ptr<analysis::SpectrumWorker> sidechainWorker;
    analysis::SpectrumWorker::Display sidechainSpectrum;
    bool ownsSidechainWorkerClaim = false;
    SubtleToggle analyzerPre{"Pre"}, analyzerPost{"Post"}, analyzerSidechain{"SC"}, analyzerGrab{"Grab"}, autoGainButton{"Auto"};
    RangeButton matchButton;
    juce::Label autoGainStatus;
    juce::Label analyzerStatus;
    grab::Peaks grabPeaks;
    std::optional<std::tuple<std::uint64_t, std::uint64_t, std::uint64_t, bool>> peakFrame;
    grab::Gesture grabGesture;
    std::optional<GrabDrag> grabDrag;
    std::optional<grab::Peak> hoverPeak;
    std::optional<Point> grabPointer, lastGrabRelease;
    std::uint32_t peakHoverAt = 0, lastGrabReleaseAt = 0;
#if JUCE_WINDOWS
    HWND pointerWindow = nullptr;
    bool nativePointerRelease = false;
#endif
   #if WFAW_DRAG_DIAGNOSTICS
    DragTraceFile traceFile{trace};
    RoutedMouse routedMouse{*this};
    juce::Label diagnosticBadge;
    juce::TextButton diagnosticButton{"Start trace"};
   #endif
    NumericLook look;
    std::optional<EditorSnapshot> snapshot, painted;
    std::unique_ptr<graph::Curves> curves;
    std::bitset<slotCount> selected;
    std::size_t focusedSlot = 0;
    std::optional<std::size_t> boundSlot, wheelSlot;
    std::uint32_t wheelAt = 0;
    std::optional<juce::MouseInputSource> graphDragSource;
    std::size_t graphDragSlot{};
    struct Marquee
    {
        juce::MouseInputSource source;
        Point start, current;
        bool additive, dragged = false;
    };
    std::optional<Marquee> marquee;
    bool sliderDrag = false, sliderCanceled = false;
   #if WFAW_SATURATION_CANDIDATES
    bool dockOpen = false;
    juce::Rectangle<int> dockBounds;
   #endif
    bool overviewOpen = true;
    std::size_t overviewStart = 0;
    std::optional<Point> cursor;
    std::optional<std::size_t> hoveredBand;
    std::optional<std::size_t> inspectorSlot;
    bool dynamicPanel = false, dynamicsExpanded = false;
    std::bitset<slotCount> expandedSlots;
    Point inspectorAnchor;
    juce::Rectangle<int> inspectorInterior;
    std::uint32_t hoverAt = 0;
    Point lastPointer, dragInspectorPointer;
    std::array<dsp::BandTarget, slotCount> dragTargets{};

    juce::Rectangle<int> graphBounds, plotBounds, panel, detectorReadout, overviewBounds, overviewColumns;
    juce::String detectorReadoutText;
    std::array<juce::Rectangle<int>, slotCount> columnRects{};
    juce::Path grid, combined, secondary;
    juce::Path liveCombined, liveSecondary;
    std::optional<dsp::ResponseFrame> displayedFrame;
    std::array<juce::Path,3> frequencyLines;
    bool hasDistinctResponse = false, liveDistinct = false;
    std::size_t responseView = 0;
    std::array<RangeButton,3> responseButtons;
    static constexpr std::array responseNames{"All","L/R","M/S"};
    static constexpr std::array placementNames{"Stereo","Left","Right","Mid","Side"};
    static constexpr std::array placementLetters{"","L","R","M","S"};
    std::array<juce::Path, slotCount> outlines, fills;
    static constexpr std::array ticks{10, 20, 50, 100, 200, 500, 1000, 2000, 5000, 10000, 20000};
    juce::Label title, info, selection, help, frequencyLabel, gainLabel, qLabel, contextPitch;
   #if WFAW_SATURATION_CANDIDATES
    SubtleToggle bypass{"Bypass"}, enabled{"Band enabled"};
   #else
    SubtleToggle bypass{"Bypass"}, enabled{"Band enabled"};
   #endif
    juce::TextButton add{"+ Add Band"}, remove{"Remove"}, deselect{"Close"}, resetBand{"Reset all"};
    VectorArrowButton overviewToggle{VectorArrowButton::Direction::down};
    VectorArrowButton previousPage{VectorArrowButton::Direction::left};
    VectorArrowButton nextPage{VectorArrowButton::Direction::right};
    QuietButton undoButton{"Undo"}, redoButton{"Redo"};
    std::array<SlotButton, slotCount> slots;
    std::array<SlotButton, slotCount> overviewPlacement;
    std::array<SlotButton, slotCount> overviewDynamics;
    SlotButton contextPlacement, contextBand, buildBadge;
    NumericField inspectorFrequency, inspectorGain, inspectorQ;
    NumericField dynamicRangeField, detectorField, thresholdField, attackField, releaseField;
    VectorArrowButton dynamicExpand{VectorArrowButton::Direction::right};
    std::array<EnableDot, slotCount> overviewEnabled;
    std::array<ShapeIconButton, slotCount> overviewShape;
    std::array<NumericField, slotCount> overviewFrequency, overviewGain, overviewQ;
    juce::ComboBox shape;
    juce::Slider frequency, gain, q;
};
} // namespace wfaw::ui
