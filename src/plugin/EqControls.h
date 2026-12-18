#pragma once

#include "EqEngine.h"
#include "FilterGlyphs.h"
#include "VisualDesign.h"
#include <juce_gui_basics/juce_gui_basics.h>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <functional>
#include <memory>
#include <optional>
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
inline juce::String sansFamily()
{
   #if JUCE_WINDOWS
    return "Segoe UI";
   #else
    return juce::Font::getDefaultSansSerifFontName();
   #endif
}

inline juce::FontOptions sansFont(float size, int style = juce::Font::bold)
{
    return juce::FontOptions(sansFamily(), size, style);
}

class NumericField final : public juce::Component, public juce::SettableTooltipClient
{
    class InlineEditor final : public juce::TextEditor
    {
    public:
        explicit InlineEditor(NumericField& field) : owner(field) {}

        void mouseDown(const juce::MouseEvent& e) override
        {
            routed = owner.routeChildDown(e);
            if (!routed) TextEditor::mouseDown(e);
        }
        void mouseDrag(const juce::MouseEvent& e) override
        {
            if (routed) owner.mouseDrag(e.getEventRelativeTo(&owner));
            else TextEditor::mouseDrag(e);
        }
        void mouseUp(const juce::MouseEvent& e) override
        {
            if (std::exchange(routed, false)) owner.mouseUp(e.getEventRelativeTo(&owner));
            else
            {
                TextEditor::mouseUp(e);
                owner.finishCaretPointer(e.getEventRelativeTo(&owner));
            }
        }
        void mouseDoubleClick(const juce::MouseEvent&) override {}
        void mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) override
        {
            owner.mouseWheelMove(e.getEventRelativeTo(&owner), wheel);
        }
        void focusLost(juce::Component::FocusChangeType cause) override
        {
            TextEditor::focusLost(cause);
            owner.inlineFocusLost();
        }
        bool keyPressed(const juce::KeyPress& key) override
        {
            if ((owner.keyboardText || owner.typeToEdit) && owner.onTextKey && owner.onTextKey(key))
                return true;
            if (owner.typeToEdit)
            {
                const auto code = key.getKeyCode();
                if (code == juce::KeyPress::returnKey)
                {
                    onReturnKey();
                    return true;
                }
                if (code == juce::KeyPress::escapeKey)
                {
                    onEscapeKey();
                    return true;
                }
            }
            return TextEditor::keyPressed(key);
        }

    private:
        NumericField& owner;
        bool routed = false;
    };

public:
    enum class Kind { frequency, gain, q, threshold, attack, release };

    explicit NumericField(Kind field = Kind::gain) : kind(field), editor(*this)
    {
        setWantsKeyboardFocus(true);
        editor.setMultiLine(false);
        editor.setReturnKeyStartsNewLine(false);
        editor.setColour(juce::TextEditor::backgroundColourId, juce::Colours::black);
        editor.setColour(juce::TextEditor::outlineColourId, juce::Colours::transparentBlack);
        editor.setColour(juce::TextEditor::focusedOutlineColourId, juce::Colours::transparentBlack);
        editor.setFont(juce::Font(sansFont(17.0f)));
        editor.setJustification(juce::Justification::centred);
        editor.setIndents(2, 0);
        editor.onReturnKey = [this] { commitText(true); };
        editor.onEscapeKey = [this]
        {
            const bool wasDragging = dragging;
            lastClick.reset();
            clearPointer();
            closeText(true);
            if (wasDragging && onCancelDrag) onCancelDrag();
        };
        addChildComponent(editor);
    }
    ~NumericField() override { cancelGesture(); }

    std::function<void()> onSelect, onBegin, onEnd, onCancelDrag, onMeterInteraction;
    std::function<void(double, bool)> onValue;
    std::function<bool(const juce::KeyPress&)> onTextKey;
    std::function<double()> readDefault;
    std::function<std::function<void(double)>()> makeTextCommit;

    void allowSaturationDrive() { gainFloor=-36.; }
    void setKind(Kind next) { kind = next; repaint(); }
    void useDetectorMeter() noexcept { detectorMeter = true; }
    void setMeterTextAvailable(bool available)
    {
        meterTextAvailable = available;
        if (!available) closeText(false);
    }
    void useInspectorStyle(bool leftAligned = false)
    {
        typeToEdit = true;
        setSubtleFocus();
        if (leftAligned)
        {
            alignment = juce::Justification::centredLeft;
            editor.setJustification(alignment);
        }
        editor.setColour(juce::TextEditor::backgroundColourId, juce::Colour(0xff28282b));
    }
    void setUnavailableText(juce::String next) { unavailableText = std::move(next); }
    void setDetectorLevel(std::optional<double> level)
    {
        if (level && !std::isfinite(*level)) level.reset();
        if (level == detectorLevel) return;
        detectorLevel = level;
        repaint();
    }
    juce::Point<int> thresholdHandle() const
    {
        const auto track = detectorTrack();
        return {juce::roundToInt(track.getCentreX()), juce::roundToInt(detectorY(value))};
    }
    bool showsThresholdValue() const
    {
        return detectorMeter && meterTextAvailable && isVisible() && isEnabled() && !editing
            && (dragging || meterHovered);
    }
    void setSubtleFocus() { subtleFocus = true; repaint(); }
    VisualKey fontRole{VisualKey::valueType};
    void updateVisualFont()
    {
#if WFAW_DESIGN_LAB
        editor.setFont(visualFont(*this,17.f,fontRole,juce::Font::bold,float(getHeight()-2)));
#endif
    }

    void setAccent(juce::Colour next)
    {
        if (accent == next) return;
        accent = next;
       #if WFAW_SATURATION_CANDIDATES
        const auto maximum=std::max({next.getRed(),next.getGreen(),next.getBlue()});
        const auto minimum=std::min({next.getRed(),next.getGreen(),next.getBlue()});
        textAccent=maximum-minimum>=32 ? visualTextInk(next) : next;
       #else
        textAccent=next;
       #endif
        editor.setColour(juce::TextEditor::textColourId, textAccent);
        repaint();
    }
    double getValue() const noexcept { return value; }
    void setValue(double next)
    {
        if (std::isfinite(next) && value != next)
        {
            if (editing && !dragging)
            {
                lastClick.reset();
                clearPointer();
                closeText(false);
            }
            value = next;
            repaint();
        }
    }
    std::optional<double> parseText(juce::String text) const
    {
        text = text.trim();
        double scale = 1.0;
        if (kind == Kind::frequency && text.endsWithIgnoreCase("kHz"))
        {
            scale = 1000.0;
            text = text.dropLastCharacters(3).trimEnd();
        }
        else if ((kind == Kind::frequency && text.endsWithIgnoreCase("Hz"))
              || (kind == Kind::gain && text.endsWithIgnoreCase("dB")))
            text = text.dropLastCharacters(2).trimEnd();
        else if (kind == Kind::threshold && text.endsWithIgnoreCase("dBFS"))
            text = text.dropLastCharacters(4).trimEnd();
        else if ((kind == Kind::attack || kind == Kind::release) && text.endsWithIgnoreCase("ms"))
            text = text.dropLastCharacters(2).trimEnd();
        else if (kind == Kind::q && text.startsWithIgnoreCase("Q"))
            text = text.substring(1).trimStart();
        else if (kind == Kind::q && text.endsWithIgnoreCase("Q"))
            text = text.dropLastCharacters(1).trimEnd();
        if (text.startsWithChar('+'))
        {
            text = text.substring(1);
            if (text.startsWithChar('-')) return {};
        }
        const auto utf8 = text.toStdString();
        const auto end = utf8.data() + utf8.size();
        double result = 0;
        const auto parsed = std::from_chars(utf8.data(), end, result);
        result *= scale;
        if (parsed.ec != std::errc{} || parsed.ptr != end || !std::isfinite(result)) return {};
        return result;
    }
    juce::String displayText() const
    {
        if (!isEnabled() && unavailableText.isNotEmpty()) return unavailableText;
        if (kind == Kind::frequency)
            return value >= 1000.0 ? numberText(value / 1000.0, 2) + " kHz"
                                   : numberText(value, 1) + " Hz";
        if (kind == Kind::gain)
            return (value > 0 ? "+" : "") + numberText(value, 1) + " dB";
        if (kind == Kind::threshold)
            return juce::String(value, 1) + " dBFS";
        if (kind == Kind::attack || kind == Kind::release)
            return numberText(value, 2) + " ms";
        return "Q " + numberText(value, 2);
    }
    void setValueFromUser(double next, bool continuous = false)
    {
        if (!isEnabled() || !std::isfinite(next)) return;
        const auto [lo, hi] = limits();
        next = std::clamp(next, lo, hi);
        value = next;
        repaint();
        if (onValue) onValue(next, continuous);
    }
    // Restore invalidates the edit transaction itself. Do not finish it here.
    void cancelGesture()
    {
        clearPointer();
        closeText(false);
        lastClick.reset();
    }

    void resized() override
    {
        if (detectorMeter)
            editor.setBounds(getLocalBounds().withTrimmedLeft(23).reduced(1, 0).withSizeKeepingCentre(getWidth() - 25, 22));
        else
            editor.setBounds(getLocalBounds().reduced(1));
    }
    void paint(juce::Graphics& g) override
    {
        if (detectorMeter)
        {
            paintDetector(g);
            return;
        }
        if (subtleFocus && (isMouseOverOrDragging() || hasKeyboardFocus(true)))
        {
            g.setColour(juce::Colour(hasKeyboardFocus(true) ? 0xff28282b : 0xff1b1b1d));
            g.fillRoundedRectangle(getLocalBounds().toFloat().reduced(1), 5.0f);
        }
        if (!isEnabled()) g.setOpacity(0.45f);
        g.setColour(textAccent);
       #if WFAW_SATURATION_CANDIDATES
        const auto size = kind == Kind::frequency ? 21.f : kind == Kind::q ? 16.f : 18.f;
        g.setFont(visualFont(*this,size,fontRole,kind == Kind::q ? juce::Font::plain : juce::Font::bold,float(getHeight()-1)));
       #else
        g.setFont(visualFont(*this,17.f,fontRole,juce::Font::bold,float(getHeight()-2)));
       #endif
#if WFAW_DESIGN_LAB
        g.setFont(fitVisualText(g.getCurrentFont(),displayText(),getWidth()-5));
        g.drawFittedText(displayText(), getLocalBounds().reduced(2, 0), alignment, 1, .5f);
#else
        g.drawText(displayText(), getLocalBounds().reduced(2, 0), alignment, true);
#endif
        if (!subtleFocus && (isMouseOverOrDragging() || hasKeyboardFocus(true)))
        {
            g.setColour(accent.withAlpha(0.7f));
            g.drawRoundedRectangle(getLocalBounds().toFloat().reduced(1), 4.0f, 1.2f);
        }
    }
    void mouseEnter(const juce::MouseEvent&) override { updatePointerHover(true); }
    void mouseExit(const juce::MouseEvent&) override { updatePointerHover(false); }
    void mouseDown(const juce::MouseEvent& e) override
    {
        if (startPointer(e, false)) grabKeyboardFocus();
    }
    void mouseDrag(const juce::MouseEvent& e) override
    {
        if (!source || *source != e.source || !isEnabled()) return;
        if (!dragging)
        {
            if (std::abs(e.position.y - lastY) < (detectorMeter ? 1.0f : 3.0f)) return;
            lastClick.reset();
            if (onSelect) onSelect();
            if (!source) return;
            discardTextCommit();
            dragging = true;
            if (onBegin) onBegin();
        }
        const auto delta = e.position.y - lastY;
        lastY = e.position.y;
        const double scale = e.mods.isShiftDown() ? 0.1 : 1.0;
        if (delta != 0)
            setValueFromUser(detectorMeter ? value - delta * scale * 100.0 / detectorTrack().getHeight()
                                           : adjust(-static_cast<double>(delta) * scale), true);
        if (editor.isVisible()) editor.setText(displayText(), false);
        if (onMeterInteraction) onMeterInteraction();
    }
    void mouseUp(const juce::MouseEvent& e) override
    {
        if (!source || *source != e.source) return;
        const bool wasDragging = dragging;
        const bool reset = resetOnRelease;
        auto applyReset = std::move(commitReset);
        const bool click = verifiedClick(e);
        clearPointer();
        if (wasDragging)
        {
            closeText(true);
            if (onEnd) onEnd();
            if (onMeterInteraction) onMeterInteraction();
            return;
        }
        if (!click)
        {
            closeText(false);
            return;
        }
        if (reset)
        {
            lastClick.reset();
            closeText(true);
            if (onSelect) onSelect();
            if (applyReset && readDefault) applyReset(readDefault());
            return;
        }
        const bool meterDoubleClick = detectorMeter && isDoubleClick(e);
        lastClick = Click{e.eventTime.toMilliseconds(), e.position};
        if (!detectorMeter || meterDoubleClick) beginText();
        if (onMeterInteraction) onMeterInteraction();
    }
    void mouseDoubleClick(const juce::MouseEvent&) override {}
    void beginText(bool fromKeyboardNavigation = false)
    {
        if (!isEnabled() || (detectorMeter && !meterTextAvailable)) return;
        if (onSelect) onSelect();
        if (!isEnabled() || !isVisible()) return;
        if (makeTextCommit) commitValue = makeTextCommit();
        if (makeTextCommit && !commitValue) return;
        editing = true;
        keyboardText = fromKeyboardNavigation;
        initialText = numberText(value, kind == Kind::q && !typeToEdit ? 2 : 3);
        editor.setText(initialText, false);
        editor.setVisible(true);
        editor.grabKeyboardFocus();
        editor.selectAll();
        if (onMeterInteraction) onMeterInteraction();
    }
    void endKeyboardText(bool commit, bool restoreFocus = false)
    {
        if (commit) commitText(restoreFocus);
        else closeText(false);
    }
    void mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) override
    {
        if (!isEnabled() || wheel.deltaY == 0 || dragging) return;
        cancelGesture();
        if (onSelect) onSelect();
        const double fine = e.mods.isShiftDown() ? 0.1 : 1.0;
        const double steps = std::clamp(static_cast<double>(wheel.deltaY) * 10.0, -10.0, 10.0);
        setValueFromUser(adjust(steps * 3.0 * fine));
    }
    bool keyPressed(const juce::KeyPress& key) override
    {
        if (typeToEdit && onTextKey && onTextKey(key)) return true;
        if (key.getKeyCode() == juce::KeyPress::returnKey)
        {
            beginText();
            return true;
        }
        const auto code = key.getKeyCode();
        if (code == juce::KeyPress::upKey || code == juce::KeyPress::downKey)
        {
            const double scale = key.getModifiers().isShiftDown() ? 0.1 : 1.0;
            if (onSelect) onSelect();
            setValueFromUser(adjust((code == juce::KeyPress::upKey ? 3.0 : -3.0) * scale));
            return true;
        }
        const auto mods = key.getModifiers();
        const auto c = key.getTextCharacter();
        if (typeToEdit && !mods.isCtrlDown() && !mods.isCommandDown() && !mods.isAltDown()
            && ((c >= '0' && c <= '9') || c == '.' || c == '-' || c == '+'))
        {
            beginText();
            if (!editing) return false;
            editor.setText(juce::String::charToString(c), false);
            editor.setCaretPosition(editor.getTotalNumChars());
            return true;
        }
        return false;
    }

    void visibilityChanged() override { if (!isVisible()) endForUnavailableField(); }
    void enablementChanged() override { if (!isEnabled()) endForUnavailableField(); }

private:
    bool subtleFocus = false;
    bool detectorMeter = false;
    bool meterHovered = false;
    bool meterTextAvailable = true, typeToEdit = false;
    juce::Justification alignment{juce::Justification::centred};
    juce::String unavailableText;
    std::optional<double> detectorLevel;

    void updatePointerHover(bool hovered)
    {
        repaint();
        if (detectorMeter)
        {
            meterHovered = hovered;
            if (onMeterInteraction) onMeterInteraction();
        }
    }

    juce::String numberText(double number, int places) const
    {
        auto text = juce::String(number, places);
        if ((typeToEdit || kind == Kind::threshold || kind == Kind::attack || kind == Kind::release) && text.containsChar('.'))
            return text.trimCharactersAtEnd("0").trimCharactersAtEnd(".");
        return text;
    }

    juce::Rectangle<float> detectorTrack() const
    {
        return {10.0f, 9.0f, 10.0f, std::max(1.0f, float(getHeight() - 18))};
    }
    float detectorY(double level) const
    {
        return detectorTrack().getY() - float(std::clamp(level, -100.0, 0.0) * .01) * detectorTrack().getHeight();
    }
    void paintDetector(juce::Graphics& g)
    {
        const auto track = detectorTrack();
        if (hasKeyboardFocus(true))
        {
            g.setColour(juce::Colour(0xff222226));
            g.fillRoundedRectangle(getLocalBounds().toFloat().reduced(1), 4.0f);
        }
        g.setFont(sansFont(11.5f));
        g.setColour(juce::Colour(0xffaaaab2));
        for (const int tick : {0, -50, -100})
        {
            const int y = juce::roundToInt(detectorY(tick));
            g.drawHorizontalLine(y, track.getRight() + 2, track.getRight() + 6);
            g.drawText(juce::String(tick), 28, y - 7, 35, 14, juce::Justification::centredLeft);
        }
       #if WFAW_SATURATION_CANDIDATES
        if (getHeight()>=74)
       #endif
            g.drawText("dBFS", 28, getHeight() / 2 + 6, 35, 14, juce::Justification::centredLeft);
        g.setColour(juce::Colour(0xff27272b));
        g.fillRect(track);
        if (detectorLevel)
        {
            g.setColour(accent.withAlpha(.85f));
            g.fillRect(track.withTop(detectorY(*detectorLevel)));
            if (*detectorLevel > 0)
            {
                g.setColour(accent);
                g.drawText("+", 2, 1, 12, 15, juce::Justification::centred);
            }
        }
        const auto point = thresholdHandle();
        g.setColour(juce::Colour(0xffd5d5db).withAlpha(isEnabled() ? 1.0f : .4f));
        g.drawHorizontalLine(point.y, 3, 25);
        const auto circle = juce::Rectangle<float>(9, 9).withCentre(point.toFloat());
        g.setColour(juce::Colours::black);
        g.fillEllipse(circle);
        g.setColour(juce::Colour(0xffdedee4).withAlpha(isEnabled() ? 1.0f : .4f));
        g.drawEllipse(circle, 1.2f);
    }
    std::pair<double, double> limits() const noexcept
    {
        if (kind == Kind::frequency) return {10.0, 30000.0};
        if (kind == Kind::q) return {0.1, 24.0};
        if (kind == Kind::threshold) return {-100.0, 0.0};
        if (kind == Kind::attack) return {0.1, 2000.0};
        if (kind == Kind::release) return {0.1, 5000.0};
        return {gainFloor, 30.0};
    }
    double adjust(double pixels) const noexcept
    {
        if (kind == Kind::frequency) return value * std::exp(pixels * std::log(3000.0) / 300.0);
        if (kind == Kind::q) return value * std::exp(pixels * std::log(240.0) / 300.0);
        if (kind == Kind::attack || kind == Kind::release)
            return value * std::exp(pixels * std::log(limits().second / 0.1) / 300.0);
        return value + pixels * 0.2;
    }
    bool routeChildDown(const juce::MouseEvent& e)
    {
        if (!editing || !e.mods.isLeftButtonDown()) return false;
        const auto event = e.getEventRelativeTo(this);
        if (editor.getText() != initialText && !isDoubleClick(event))
        {
            caretPointer = startPointer(event, true);
            return false;
        }
        return startPointer(event, true);
    }

    void finishCaretPointer(const juce::MouseEvent& e)
    {
        if (!caretPointer || !source || *source != e.source) return;
        if (verifiedClick(e) && !e.mouseWasDraggedSinceMouseDown())
            lastClick = Click{e.eventTime.toMilliseconds(), e.position};
        else
            lastClick.reset();
        clearPointer();
    }
    struct Click
    {
        juce::int64 milliseconds;
        juce::Point<float> position;
    };

    bool isDoubleClick(const juce::MouseEvent& e) const
    {
        if (!lastClick) return false;
        const auto elapsed = e.eventTime.toMilliseconds() - lastClick->milliseconds;
       #if JUCE_WINDOWS
        const auto timeout = GetDoubleClickTime();
       #else
        const auto timeout = juce::MouseEvent::getDoubleClickTimeout();
       #endif
        // The second click may hit a different component after opening text.
        return elapsed >= 0 && elapsed <= timeout
            && (e.getNumberOfClicks() == 2 || e.position.getDistanceFrom(lastClick->position) <= 4.0f);
    }

    bool startPointer(const juce::MouseEvent& e, bool inChild)
    {
        if (!isEnabled() || !e.mods.isLeftButtonDown() || source) return false;
        source = e.source;
        lastY = e.position.y;
        resetOnRelease = !detectorMeter && isDoubleClick(e);
        if (resetOnRelease && makeTextCommit)
        {
            commitReset = inChild ? commitValue : makeTextCommit();
            if (!source)
            {
                commitReset = {};
                return false;
            }
        }
        if (!inChild) closeText(false);
       #if JUCE_WINDOWS
        auto* peer = getPeer();
        const auto window = peer ? static_cast<HWND>(peer->getNativeHandle()) : nullptr;
        if (window && SetWindowSubclass(window, fieldWindowProc, reinterpret_cast<UINT_PTR>(this),
                                        reinterpret_cast<DWORD_PTR>(this)))
            activeWindow = window;
       #endif
        return true;
    }

    bool verifiedClick(const juce::MouseEvent& e) const
    {
        if (!e.mods.isLeftButtonDown() || e.mouseWasDraggedSinceMouseDown() || !isEnabled() || !isShowing()
            || !getLocalBounds().toFloat().contains(e.position)) return false;
       #if JUCE_WINDOWS
        return nativeRelease;
       #else
        return !juce::ModifierKeys::getCurrentModifiersRealtime().isLeftButtonDown();
       #endif
    }

    void clearPointer()
    {
       #if JUCE_WINDOWS
        if (const auto window = std::exchange(activeWindow, nullptr))
            RemoveWindowSubclass(window, fieldWindowProc, reinterpret_cast<UINT_PTR>(this));
        nativeRelease = false;
       #endif
        source.reset();
        commitReset = {};
        resetOnRelease = false;
        caretPointer = false;
        dragging = false;
    }

    void endForUnavailableField()
    {
        const auto wasDragging = dragging;
        meterHovered = false;
        cancelGesture();
        if (wasDragging && onEnd) onEnd();
    }

   #if JUCE_WINDOWS
    static LRESULT CALLBACK fieldWindowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam,
                                             UINT_PTR, DWORD_PTR data)
    {
        auto& field = *reinterpret_cast<NumericField*>(data);
        if (message == WM_LBUTTONUP)
        {
            const juce::Component::SafePointer<NumericField> lifetime(&field);
            field.nativeRelease = true;
            const auto result = DefSubclassProc(window, message, wParam, lParam);
            if (auto* current = lifetime.getComponent()) current->nativeRelease = false;
            return result;
        }
        if ((message == WM_CAPTURECHANGED && !field.nativeRelease)
            || message == WM_CANCELMODE || message == WM_NCDESTROY)
            field.endForUnavailableField();
        return DefSubclassProc(window, message, wParam, lParam);
    }
   #endif

    void discardTextCommit()
    {
        editing = false;
        keyboardText = false;
        commitValue = {};
    }

    void inlineFocusLost()
    {
        if (isShowing() && isEnabled()) commitText(false);
        else closeText(false);
    }

    void commitText(bool focusField)
    {
        if (!editing) return;
        const auto input = editor.getText();
        const auto edit = input != initialText ? parseText(input) : std::nullopt;
        auto apply = std::move(commitValue);
        lastClick.reset();
        closeText(focusField);
        if (edit)
        {
            const auto [lo, hi] = limits();
            if (apply) apply(std::clamp(*edit, lo, hi));
            else setValueFromUser(*edit);
        }
    }

    void closeText(bool focusField)
    {
        discardTextCommit();
        if (editor.isVisible())
        {
            editor.setVisible(false);
            if (focusField && isShowing() && isEnabled()) grabKeyboardFocus();
            repaint();
            if (onMeterInteraction) onMeterInteraction();
        }
    }
    double gainFloor{-30.};
    Kind kind;
    juce::Colour accent{juce::Colours::white};
    juce::Colour textAccent{juce::Colours::white};
    InlineEditor editor;
    std::optional<juce::MouseInputSource> source;
    std::optional<Click> lastClick;
    std::function<void(double)> commitValue, commitReset;
    juce::String initialText;
    double value = 0.0;
    float lastY = 0;
    bool dragging = false, editing = false, keyboardText = false, resetOnRelease = false, caretPointer = false;
   #if JUCE_WINDOWS
    HWND activeWindow = nullptr;
    bool nativeRelease = false;
   #endif
};

inline void paintBandNode(juce::Graphics& g, juce::Rectangle<float> bounds, juce::Colour colour,
                          routing::Placement placement, bool enabled)
{
    using routing::Placement;
    const bool split = placement == Placement::left || placement == Placement::right;
    const auto tint = enabled ? colour : colour.interpolatedWith(juce::Colours::black, 0.58f);
    juce::Path circle;
    circle.addEllipse(bounds);
    auto fill = bounds;
    if (placement == Placement::left) fill.setRight(bounds.getCentreX());
    if (placement == Placement::right) fill.setLeft(bounds.getCentreX());
    {
        juce::Graphics::ScopedSaveState clip(g);
        g.reduceClipRegion(circle);
        g.setColour(juce::Colours::black);
        g.fillRect(bounds);
        g.setColour(tint);
        g.fillRect(fill);
        if (placement != Placement::stereo)
        {
            static constexpr std::array letters{"", "L", "R", "M", "S"};
           #if WFAW_SATURATION_CANDIDATES
            const float scale = bounds.getWidth()/21.f;
           #else
            constexpr float scale = 1.f;
           #endif
            const float x = split ? bounds.getCentreX() + (placement == Placement::left ? -4.4f : 4.4f)*scale
                                  : bounds.getCentreX();
            g.setColour(juce::Colours::black);
            g.setFont(sansFont((split ? 12.5f : 15.0f)*scale));
            g.drawText(letters[static_cast<std::size_t>(placement)],
                       juce::Rectangle<float>((split ? 7.0f : 15.0f)*scale, 14.0f*scale).withCentre({x, bounds.getCentreY()}),
                       juce::Justification::centred, false);
        }
    }
    if (split || !enabled)
    {
        g.setColour(colour);
        g.drawEllipse(bounds.reduced(0.55f), 1.1f);
    }
}

class BandMenuLook final : public juce::LookAndFeel_V4
{
public:
    static constexpr int rowHeight = 28;
    explicit BandMenuLook(juce::Colour tint) : accent(tint)
    {
        setColour(juce::PopupMenu::backgroundColourId, juce::Colour(0xff161619));
    }
    void getIdealPopupMenuItemSize(const juce::String& text, bool, int, int& width, int& height) override
    {
        juce::GlyphArrangement glyphs;
        glyphs.addLineOfText(juce::Font(sansFont(15.0f)), text, 0.0f, 0.0f);
        constexpr int corners = 8, padding = 16, icon = 38, gap = 12, marker = 18;
        width = corners + padding + icon + gap + marker
            + juce::roundToInt(std::ceil(glyphs.getBoundingBox(0, -1, true).getWidth()));
        height = rowHeight;
    }
    void drawPopupMenuItem(juce::Graphics& g, const juce::Rectangle<int>& bounds,
                           bool, bool active, bool highlight, bool ticked, bool,
                           const juce::String& text, const juce::String&, const juce::Drawable* icon,
                           const juce::Colour*) override
    {
        auto row = bounds.reduced(4, 2);
        if (highlight || ticked)
        {
            g.setColour(accent.withAlpha(highlight ? 0.24f : 0.14f));
            g.fillRoundedRectangle(row.toFloat(), 4.0f);
        }
        row.reduce(8, 0);
        const auto iconBounds = row.removeFromLeft(38).toFloat().withSizeKeepingCentre(36, 21);
        if (icon)
            icon->drawWithin(g, iconBounds,
                             juce::RectanglePlacement::centred | juce::RectanglePlacement::onlyReduceInSize,
                             active ? 1.0f : 0.4f);
        row.removeFromLeft(12);
        g.setColour(accent.withMultipliedAlpha(active ? 1.0f : 0.4f));
        g.setFont(sansFont(15.0f));
        const auto marker = row.removeFromRight(18).getCentre().toFloat();
        g.drawText(text, row, juce::Justification::centredLeft);
        if (ticked)
        {
            juce::Path tick;
            tick.startNewSubPath(marker.x - 5, marker.y);
            tick.lineTo(marker.x - 1, marker.y + 4);
            tick.lineTo(marker.x + 6, marker.y - 4);
            g.strokePath(tick, juce::PathStrokeType(2.f, juce::PathStrokeType::curved,
                                                   juce::PathStrokeType::rounded));
        }
    }
private:
    juce::Colour accent;
};

class ShapeIconButton final : public juce::Button
{
public:
    ShapeIconButton() : juce::Button("Shape") {}
    std::function<void(dsp::FilterShape)> onShapeChosen;
    std::function<std::function<void(dsp::FilterShape)>()> makeMenuChoice;
    void setShape(dsp::FilterShape next) { shape = next; repaint(); }
    dsp::FilterShape getShape() const noexcept { return shape; }
    void setAccent(juce::Colour next) { accent = next; repaint(); }
    static const char* shapeName(dsp::FilterShape s)
    {
        switch (s)
        {
            case dsp::FilterShape::bell: return "Bell";
            case dsp::FilterShape::lowShelf: return "Low shelf";
            case dsp::FilterShape::highShelf: return "High shelf";
            case dsp::FilterShape::lowCut: return "Low cut";
            case dsp::FilterShape::highCut: return "High cut";
        }
        return "Filter";
    }
    void chooseShape(dsp::FilterShape next)
    {
        if (onShapeChosen) onShapeChosen(next);
    }
    static juce::Path glyphPath(dsp::FilterShape shape, juce::Rectangle<float> bounds)
    {
        static_assert(static_cast<unsigned>(dsp::FilterShape::bell) == static_cast<unsigned>(glyph::Shape::bell)
            && static_cast<unsigned>(dsp::FilterShape::lowShelf) == static_cast<unsigned>(glyph::Shape::lowShelf)
            && static_cast<unsigned>(dsp::FilterShape::highShelf) == static_cast<unsigned>(glyph::Shape::highShelf)
            && static_cast<unsigned>(dsp::FilterShape::lowCut) == static_cast<unsigned>(glyph::Shape::lowCut)
            && static_cast<unsigned>(dsp::FilterShape::highCut) == static_cast<unsigned>(glyph::Shape::highCut));
        const auto fitted = glyph::fit({bounds.getX(), bounds.getY(), bounds.getWidth(), bounds.getHeight()});
        const auto points = glyph::get(static_cast<glyph::Shape>(shape));
        juce::Path path;
        if (!points || fitted.w <= 0.0) return path;
        const auto point = [fitted](glyph::Point p)
        {
            const auto mapped = glyph::map(p, fitted);
            return juce::Point<float>{static_cast<float>(mapped.x), static_cast<float>(mapped.y)};
        };
        for (std::size_t i = 0; i < points->count; ++i)
        {
            const auto& segment = points->segments[i];
            switch (segment.op)
            {
                case glyph::Op::move: path.startNewSubPath(point(segment.a)); break;
                case glyph::Op::line: path.lineTo(point(segment.a)); break;
                case glyph::Op::cubic: path.cubicTo(point(segment.a), point(segment.b), point(segment.c)); break;
            }
        }
        return path;
    }

    static juce::PathStrokeType glyphStroke()
    {
        return juce::PathStrokeType(2.f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded);
    }

    static void addShapeItems(juce::PopupMenu& menu, dsp::FilterShape current, juce::Colour tint, int first)
    {
        for (int i = 0; i < 5; ++i)
        {
            const auto candidate = static_cast<dsp::FilterShape>(i);
            auto icon = std::make_unique<juce::DrawablePath>();
            icon->setPath(glyphPath(candidate, {0, 0, 36, 18}));
            icon->setFill(juce::Colours::transparentBlack);
            icon->setStrokeFill(tint);
            icon->setStrokeType(glyphStroke());
            menu.addItem(juce::PopupMenu::Item(shapeName(candidate)).setID(first + i)
                         .setColour(tint).setTicked(current == candidate).setImage(std::move(icon)));
        }
    }

    void paintButton(juce::Graphics& g, bool highlighted, bool pressed) override
    {
        if (highlighted || pressed || hasKeyboardFocus(false))
        {
            g.setColour(accent.withAlpha(0.12f));
            g.fillRoundedRectangle(getLocalBounds().toFloat().reduced(1), 4.0f);
        }
        g.setColour(accent.withMultipliedAlpha(isEnabled() ? 1.0f : 0.42f));
        g.strokePath(glyphPath(shape, getLocalBounds().toFloat().reduced(2.f, 0.f)), glyphStroke());
    }
    void clicked() override
    {
        auto apply = makeMenuChoice ? makeMenuChoice() : onShapeChosen;
        if (!apply) return;
        auto palette = std::make_shared<BandMenuLook>(accent);
        juce::PopupMenu menu;
        addShapeItems(menu, shape, accent, 1);
        menu.setLookAndFeel(palette.get());
        juce::Component::SafePointer<ShapeIconButton> safe(this);
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(this).withStandardItemHeight(BandMenuLook::rowHeight)
                               .withInitiallySelectedItem(1 + static_cast<int>(shape)),
                           [safe, palette, apply = std::move(apply)](int result)
        {
            if (safe != nullptr && safe->isShowing() && safe->isEnabled() && result >= 1 && result <= 5)
                apply(static_cast<dsp::FilterShape>(result - 1));
        });
    }
private:
    dsp::FilterShape shape{dsp::FilterShape::bell};
    juce::Colour accent{juce::Colours::white};
};

class VectorArrowButton final : public juce::Button
{
public:
    enum class Direction { left, right, up, down };
    explicit VectorArrowButton(Direction value = Direction::down) : juce::Button("Arrow"), direction(value) {}
    void setDirection(Direction next) { if (direction != next) { direction = next; repaint(); } }
    void useHorizontalChevron() noexcept { horizontalChevron = true; }
    void paintButton(juce::Graphics& g, bool highlighted, bool pressed) override
    {
        const auto center = getLocalBounds().toFloat().getCentre();
        const auto scale = visualDesign(*this).ratio(VisualKey::caret);
        const auto span = 6.f * scale;
        juce::Path arrow;
       #if WFAW_SATURATION_CANDIDATES
        const bool chevron = true;
       #else
        const bool chevron = horizontalChevron;
       #endif
        if (direction == Direction::down || direction == Direction::up)
        {
            const auto sign = direction == Direction::down ? 1.0f : -1.0f;
           #if WFAW_SATURATION_CANDIDATES
            {
                arrow.startNewSubPath(center.x - 4.f*scale, center.y - sign*2.f*scale);
                arrow.lineTo(center.x, center.y + sign*2.f*scale);
                arrow.lineTo(center.x + 4.f*scale, center.y - sign*2.f*scale);
            }
           #else
            arrow.addTriangle(center.x - span, center.y - (sign * 3)*scale,
                              center.x + span, center.y - (sign * 3)*scale, center.x, center.y + (sign * 4)*scale);
           #endif
        }
        else if (chevron)
        {
            const auto sign = direction == Direction::right ? 1.0f : -1.0f;
            arrow.startNewSubPath(center.x - (sign * 2.5f)*scale, center.y - (4.5f)*scale);
            arrow.lineTo(center.x + (sign * 2.5f)*scale, center.y);
            arrow.lineTo(center.x - (sign * 2.5f)*scale, center.y + (4.5f)*scale);
        }
        else
        {
            const auto sign = direction == Direction::right ? 1.0f : -1.0f;
            arrow.addTriangle(center.x - (sign * 3)*scale, center.y - span,
                              center.x - (sign * 3)*scale, center.y + span, center.x + (sign * 4)*scale, center.y);
        }
        g.setColour(isEnabled() ? juce::Colours::white : juce::Colour(0xff55555b));
        if (chevron)
            g.strokePath(arrow, juce::PathStrokeType(1.5f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        else
            g.fillPath(arrow);
        if (highlighted || pressed || hasKeyboardFocus(true))
        {
            g.setColour(juce::Colour(0xfff1c751));
            g.drawRoundedRectangle(getLocalBounds().toFloat().reduced(1), 3.0f, 1.0f);
        }
    }
private:
    Direction direction;
    bool horizontalChevron = false;
};
}
