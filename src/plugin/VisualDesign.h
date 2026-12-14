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
    face, weight, typeScale, headerType, toolbarType, contextType, panelType, valueType, axisType, headerHeight, toolbarHeight, panelHeight, padding, lineSpacing, controlSpacing, globalWidth, graphGap, dot, checkbox, swatch, slider, caret, background, separator, highlight, grid, node, ring, ringGap, ringInk, cloud, ribbon, globalGap, palette, count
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
    VisualField{"Controls", "swatch", "Algorithm swatches", 8, 19, 11, " px"},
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
    VisualField{"Saturation", "palette", "Algorithm palette", 0, 5, 0, "palette"}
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
    return baselineDesign;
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
    if (design.get(role)==0 && design.get(VisualKey::face)==0 && design.get(VisualKey::weight)==0 &&
        design.get(VisualKey::typeScale)==100)
        return juce::Font(juce::FontOptions(visualSans(),size,style));
    const auto face = design.get(VisualKey::face);
    const auto weight = design.get(VisualKey::weight);
    auto family = face == 1 ? juce::String("Arial") : face == 2 ? juce::String("Verdana") : visualSans();
    const auto pixels = (size + float(design.get(role))) * design.ratio(VisualKey::typeScale);
    return juce::Font(juce::FontOptions(family, std::clamp(pixels, 8.f, std::max(8.f, available)),
                                      weight == 1 ? juce::Font::plain : weight == 2 ? juce::Font::bold : style));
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
        g.drawFittedText(getButtonText(), bounds.reduced(1.f, 0.f).toNearestInt(), juce::Justification::centredLeft, 1, .6f);
    }
};
}
