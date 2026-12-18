#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <optional>

#ifndef WFAW_DESIGN_LAB
 #define WFAW_DESIGN_LAB 0
#endif

namespace wfaw::ui
{
enum class VisualKey
{
    face, weight, typeScale, headerType, toolbarType, contextType, panelType, valueType, axisType, headerHeight, toolbarHeight, panelHeight, padding, lineSpacing, controlSpacing, globalWidth, graphGap, dot, checkbox, swatch, slider, caret, background, separator, highlight, grid, node, ring, ringGap, ringInk, cloud, ribbon, globalGap, palette, dockHeight, responseFill, falloff, emphasis, count
};

struct VisualField
{
    const char* group;
    const char* key;
    const char* label;
    int minimum, maximum, initial;
    const char* unit;
};

inline constexpr std::array visualFields{
    VisualField{"Typography", "face", "Typeface", 0, 2, 0, "typeface"},
    VisualField{"Typography", "weight", "Weight", 0, 2, 0, "weight"},
    VisualField{"Typography", "typeScale", "Typography", 90, 130, 100, "%"},
    VisualField{"Typography", "headerType", "Header text", -2, 5, 0, " px"},
    VisualField{"Typography", "toolbarType", "Toolbar text", -2, 5, 0, " px"},
    VisualField{"Typography", "contextType", "Context text", -2, 5, 0, " px"},
    VisualField{"Typography", "panelType", "Panel identifiers", -2, 5, 0, " px"},
    VisualField{"Typography", "valueType", "Parameter values", -2, 5, 0, " px"},
    VisualField{"Typography", "axisType", "Graph labels", -2, 4, 0, " px"},
    VisualField{"Layout", "headerHeight", "Header height", 40, 62, 44, " px"},
    VisualField{"Layout", "toolbarHeight", "Toolbar height", 28, 46, 31, " px"},
    VisualField{"Layout", "panelHeight", "Panel height", 0, 32, 0, " px extra"},
    VisualField{"Layout", "padding", "Panel padding", 0, 7, 0, " px extra"},
    VisualField{"Layout", "lineSpacing", "Panel row spacing", 0, 7, 0, " px extra"},
    VisualField{"Layout", "controlSpacing", "Control spacing", 0, 6, 0, " px extra"},
    VisualField{"Layout", "globalWidth", "Global width", 16, 29, 20, "%"},
    VisualField{"Layout", "graphGap", "Gap above panels", 0, 16, 0, " px"},
    VisualField{"Controls", "dot", "Activation indicators", 80, 145, 100, "%"},
    VisualField{"Controls", "checkbox", "Checkboxes", 13, 23, 17, " px"},
    VisualField{"Controls", "swatch", "Pigment diameter", 8, 19, 11, " px"},
    VisualField{"Controls", "slider", "Mix and Amount bars", 2, 9, 4, " px"},
    VisualField{"Controls", "caret", "Disclosure carets", 65, 180, 100, "%"},
    VisualField{"Appearance", "background", "Background shade", -8, 35, 0, " level"},
    VisualField{"Appearance", "separator", "Separator contrast", 35, 210, 100, "%"},
    VisualField{"Appearance", "highlight", "Panel highlight", 0, 180, 100, "%"},
    VisualField{"Appearance", "grid", "Graph grid contrast", 40, 175, 100, "%"},
    VisualField{"Appearance", "node", "Nodes", 65, 135, 100, "%"},
    VisualField{"Appearance", "ring", "Ring thickness", 60, 200, 100, "%"},
    VisualField{"Appearance", "ringGap", "Selection ring gap", 1, 5, 3, " px"},
    VisualField{"Appearance", "ringInk", "Ring color", 0, 2, 0, "ring"},
    VisualField{"Saturation", "cloud", "Cloud opacity", 0, 100, 56, "%"},
    VisualField{"Saturation", "ribbon", "Ribbon intensity", 0, 130, 100, "%"},
    VisualField{"Saturation", "globalGap", "Global padding", 0, 20, 0, " px extra"},
    VisualField{"Saturation", "palette", "Algorithm palette", 0, 6, 0, "palette"},
    VisualField{"Renaissance", "dockHeight", "Dynamics height", 52, 94, 64, " px"},
    VisualField{"Renaissance", "responseFill", "Band fill opacity", 0, 35, 11, "%"},
    VisualField{"Renaissance", "falloff", "Cloud falloff", 70, 180, 100, "%"},
    VisualField{"Renaissance", "emphasis", "Selected node size", 100, 130, 115, "%"}
};
static_assert(visualFields.size() == static_cast<std::size_t>(VisualKey::count));

struct VisualDesign
{
    std::array<int, visualFields.size()> values{};
    constexpr VisualDesign()
    {
        for (std::size_t i = 0; i < values.size(); ++i)
            values[i] = visualFields[i].initial;
    }
    int get(VisualKey key) const { return values[static_cast<std::size_t>(key)]; }
    float ratio(VisualKey key) const { return static_cast<float>(get(key)) * .01f; }
    bool operator==(const VisualDesign&) const = default;
};

inline constexpr VisualDesign baselineDesign{};
#if WFAW_SLOT_A
inline constexpr char developmentSlot[] = "A";
#elif WFAW_SLOT_B
inline constexpr char developmentSlot[] = "B";
#else
inline constexpr char developmentSlot[] = "";
#endif

inline constexpr VisualDesign renaissanceDesign = []
{
    VisualDesign result;
    const auto set = [&](VisualKey key, int value) { result.values[static_cast<std::size_t>(key)] = value; };
    set(VisualKey::headerHeight, 58);
    set(VisualKey::toolbarHeight, 36);
    set(VisualKey::panelHeight, 10);
    set(VisualKey::lineSpacing, 2);
    set(VisualKey::globalWidth, 16);
    set(VisualKey::palette, 6);
    set(VisualKey::swatch, 13);
    set(VisualKey::grid, 82);
    set(VisualKey::cloud, 54);
    set(VisualKey::ringInk, 0);
    set(VisualKey::axisType, -1);
    set(VisualKey::toolbarType, 1);
    return result;
}();

inline constexpr VisualDesign profile03 = []
{
    VisualDesign result;
    // Version 1 field order. The linked test independently imports the named JSON values.
    result.values = {0, 1, 130, 2, 2, 3, -2, 1, -2,
                     57, 38, 16, 0, 2, 3, 16, 0,
                     93, 17, 15, 6, 129,
                     -8, 158, 60, 88, 83, 190, 3, 2, 61, 130, 7, 1,
                     64, 11, 100, 115};
    return result;
}();
#if WFAW_DESIGN_LAB
struct VisualDesignHost
{
    virtual const VisualDesign& currentVisualDesign() const = 0;
protected:
    ~VisualDesignHost() = default;
};
#endif

inline const VisualDesign& visualDesign(const juce::Component& component)
{
#if WFAW_DESIGN_LAB
    for (auto* parent = &component; parent != nullptr; parent = parent->getParentComponent())
        if (const auto* host = dynamic_cast<const VisualDesignHost*>(parent))
            return host->currentVisualDesign();
#else
    (void)component;
#endif
   #if WFAW_SATURATION_CANDIDATES
    return renaissanceDesign;
   #else
    return baselineDesign;
   #endif
}

inline juce::String visualSans()
{
#if JUCE_WINDOWS
    return "Segoe UI";
#else
    return juce::Font::getDefaultSansSerifFontName();
#endif
}

inline juce::Font visualFont(const juce::Component& component, float size, VisualKey role,
                            int style = juce::Font::bold, float available = 100.f)
{
    const auto& design = visualDesign(component);
   #if !WFAW_SATURATION_CANDIDATES
    if (design.get(role)==0 && design.get(VisualKey::face)==0 && design.get(VisualKey::weight)==0 &&
        design.get(VisualKey::typeScale)==100)
        return juce::Font(juce::FontOptions(visualSans(),size,style));
   #endif
    const auto face = design.get(VisualKey::face);
    const auto weight = design.get(VisualKey::weight);
    auto family = face == 1 ? juce::String("Arial") : face == 2 ? juce::String("Verdana") : visualSans();
    const auto pixels = (size + float(design.get(role))) * design.ratio(VisualKey::typeScale);
    return juce::Font(juce::FontOptions(family, std::clamp(pixels, 8.f, std::max(8.f, available)),
                                      weight == 1 ? juce::Font::plain : weight == 2 ? juce::Font::bold : style));
}

// Measure the actual face and weight, including when Windows substitutes a font.
inline juce::Font fitVisualText(juce::Font font, const juce::String& text, int width)
{
    juce::GlyphArrangement glyphs;
    glyphs.addLineOfText(font,text,0.f,0.f);
    const auto measured = glyphs.getBoundingBox(0,-1,true).getWidth();
    if (width > 0 && measured > float(width))
        font.setHorizontalScale(float(width)/measured);
    return font;
}

inline juce::Colour visualShade(juce::Colour base, int offset)
{
    const auto shift = [offset](int channel) { return std::uint8_t(std::clamp(channel + offset, 0, 255)); };
    return juce::Colour(shift(base.getRed()), shift(base.getGreen()), shift(base.getBlue()), base.getAlpha());
}

inline juce::Colour visualContrast(juce::Colour base, float contrast)
{
    const auto multiply = [contrast](int channel) { return std::uint8_t(std::clamp(juce::roundToInt(float(channel)*contrast), 0, 255)); };
    return juce::Colour(multiply(base.getRed()), multiply(base.getGreen()), multiply(base.getBlue()), base.getAlpha());
}

// Text luminance is independent of graph, swatch and fill colours.
inline double visualLuminance(juce::Colour ink)
{
    const auto linear = [](int channel)
    {
        const double s = double(channel) / 255.0;
        return s <= 0.04045 ? s / 12.92 : std::pow((s + 0.055) / 1.055, 2.4);
    };
    return 0.2126 * linear(ink.getRed()) + 0.7152 * linear(ink.getGreen())
         + 0.0722 * linear(ink.getBlue());
}

inline double visualTextContrast(juce::Colour a, juce::Colour b)
{
    const auto la = visualLuminance(a), lb = visualLuminance(b);
    return (std::max(la, lb) + 0.05) / (std::min(la, lb) + 0.05);
}

inline juce::Colour visualTextInk(juce::Colour ink, double minimum = 4.5)
{
    const auto background = juce::Colour(0xff303034);
    ink = ink.withAlpha(1.f);
    if (visualLuminance(ink) >= visualLuminance(background)
        && visualTextContrast(ink, background) >= minimum) return ink;
    float low = 0.f, high = 1.f;
    for (int i = 0; i < 10; ++i)
    {
        const auto middle = (low + high) * .5f;
        const auto candidate = ink.interpolatedWith(juce::Colours::white, middle);
        if (visualLuminance(candidate) >= visualLuminance(background)
            && visualTextContrast(candidate, background) >= minimum) high = middle;
        else low = middle;
    }
    return ink.interpolatedWith(juce::Colours::white, high);
}

inline juce::Colour visualRing(const VisualDesign& style, juce::Colour ink)
{
    const auto option = style.get(VisualKey::ringInk);
    return option == 1 ? ink.brighter(.52f) : option == 2 ? juce::Colour(0xffb4b4bb) : juce::Colours::white;
}

inline int visualPanelRow(const VisualDesign& style)
{
    // At default zoom this preserves the native 19 px row. Large fonts gain space before clipping.
    const auto size = (17.f + float(style.get(VisualKey::valueType))) * style.ratio(VisualKey::typeScale);
    return std::max(19, juce::roundToInt(std::min(25.f, size) + 2.f)) + style.get(VisualKey::lineSpacing);
}

// The tile is smaller than the hit rectangle. Activation never depends on panel focus.
inline void paintActivation(juce::Graphics& g, const juce::Button& button, juce::Colour ink, bool hover)
{
    const auto& style = visualDesign(button);
    const auto box = button.getLocalBounds().toFloat().reduced(1.f);
    const auto scale = style.ratio(VisualKey::dot);
    const auto tile = box.withSizeKeepingCentre(std::min(box.getWidth(), (button.getButtonText().length()>2 ? 76.f : 36.f)*scale),
                                               std::min(box.getHeight(), 26.f*scale));
    const auto on = button.getToggleState();
    g.setColour(on ? ink : juce::Colour(0xff30363b));
    g.fillRoundedRectangle(tile, 4.f);
    if (hover || button.hasKeyboardFocus(false))
    {
        g.setColour(juce::Colour(0xfff9efce));
        g.drawRoundedRectangle(tile, 4.f, 1.3f);
    }
    g.setColour(on ? juce::Colour(0xff090b0c) : juce::Colour(0xffbec6cb));
    g.setFont(fitVisualText(visualFont(button, 17.f, VisualKey::panelType, juce::Font::bold, tile.getHeight()-2.f),
                            button.getButtonText(), int(tile.getWidth())-5));
    g.drawText(button.getButtonText(), tile, juce::Justification::centred, false);
}

inline void paintPanel(juce::Graphics& g, juce::Rectangle<int> bounds, const VisualDesign& style,
                       juce::Colour ink, bool active, bool selected)
{
    const auto card = bounds.toFloat().reduced(1.5f, 1.f);
    const auto base = visualShade(juce::Colour(0xff111416), style.get(VisualKey::background));
    g.setColour(selected ? base.interpolatedWith(ink, (active ? .13f : .07f)*style.ratio(VisualKey::highlight)) : base);
    g.fillRoundedRectangle(card, 6.f);
    if (selected)
    {
        g.setColour(ink.withAlpha(active ? .59f : .38f));
        g.drawRoundedRectangle(card, 6.f, 1.f);
    }
}

inline float nodeDiameter(const VisualDesign& style, bool selected)
{
    return std::clamp(19.f*style.ratio(VisualKey::node)*(selected ? style.ratio(VisualKey::emphasis) : 1.f), 15.f, 26.f);
}

class VisualToggle : public juce::ToggleButton
{
public:
    using juce::ToggleButton::ToggleButton;
    void paintButton(juce::Graphics& g, bool hover, bool pressed) override
    {
        const auto& design = visualDesign(*this);
        if (design.get(VisualKey::checkbox) == 17 && design.get(VisualKey::face) == 0 &&
            design.get(VisualKey::typeScale) == 100 && design.get(VisualKey::toolbarType) == 0 &&
            design.get(VisualKey::weight) == 0)
        {
            juce::ToggleButton::paintButton(g, hover, pressed);
            return;
        }

        auto bounds = getLocalBounds().toFloat();
        const auto size = std::min(float(design.get(VisualKey::checkbox)), bounds.getHeight() - 3.f);
        if (size <= 0.f) return;
        const auto box = bounds.removeFromLeft(size + 5.f).withSizeKeepingCentre(size, size);
        g.setColour(juce::Colour(isEnabled() ? 0xff929298 : 0xff4c4c51));
        g.drawRoundedRectangle(box.reduced(.6f), 3.f, 1.f);
        if (getToggleState())
        {
            juce::Path tick;
            tick.startNewSubPath(box.getX()+size*.23f, box.getY()+size*.52f);
            tick.lineTo(box.getX()+size*.43f, box.getY()+size*.71f);
            tick.lineTo(box.getX()+size*.77f, box.getY()+size*.28f);
            g.setColour(juce::Colours::white);
            g.strokePath(tick, juce::PathStrokeType(1.35f));
        }
        g.setColour(juce::Colour(isEnabled() ? 0xffefeff1 : 0xff78787f));
        g.setFont(visualFont(*this, 15.f, VisualKey::toolbarType, juce::Font::plain, getHeight()-2.f));
       #if WFAW_SATURATION_CANDIDATES
        g.setFont(fitVisualText(g.getCurrentFont(),getButtonText(),int(bounds.getWidth())-3));
       #endif
        g.drawFittedText(getButtonText(), bounds.reduced(1.f, 0.f).toNearestInt(), juce::Justification::centredLeft, 1, .6f);
    }
};
}
