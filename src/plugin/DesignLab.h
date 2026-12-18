#pragma once

#include "VisualDesign.h"

#if WFAW_DESIGN_LAB
namespace wfaw::ui
{
inline juce::String exportVisualDesign(const VisualDesign& design)
{
    juce::var fields(new juce::DynamicObject());
    for (std::size_t i = 0; i < visualFields.size(); ++i)
        fields.getDynamicObject()->setProperty(visualFields[i].key, design.values[i]);
    juce::var profile(new juce::DynamicObject());
    profile.getDynamicObject()->setProperty("format", "wfaw-vibe-q-design");
    profile.getDynamicObject()->setProperty("version", 2);
    profile.getDynamicObject()->setProperty("visual", fields);
    return juce::JSON::toString(profile);
}

inline std::optional<VisualDesign> importVisualDesign(const juce::String& text)
{
    if (text.isEmpty() || text.length() > 8192) return {};
    juce::var profile;
    if (juce::JSON::parse(text, profile).failed()) return {};
    const auto* object = profile.getDynamicObject();
    if (!object || object->getProperty("format").toString() != "wfaw-vibe-q-design") return {};
    const auto version = object->getProperty("version");
    if (!version.isInt() || (int(version) != 1 && int(version) != 2)) return {};
    const auto fieldsValue = object->getProperty("visual");
    const auto* fields = fieldsValue.getDynamicObject();
    const auto count = int(version) == 1 ? static_cast<std::size_t>(VisualKey::dockHeight) : visualFields.size();
    if (!fields || fields->getProperties().size() != int(count)) return {};
    VisualDesign result;
    for (std::size_t i = 0; i < count; ++i)
    {
        const auto& field = visualFields[i];
        const auto value = fields->getProperty(field.key);
        if (!value.isInt() || int(value) < field.minimum || int(value) > field.maximum) return {};
        result.values[i] = int(value);
    }
    return result;
}

// The linked editor test can inject a temporary file before creating its editors.
inline juce::File& visualPreferenceOverride()
{
    static juce::File file;
    return file;
}

inline juce::File designPreferenceFile()
{
    if (visualPreferenceOverride() != juce::File{}) return visualPreferenceOverride();
    return juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
        .getChildFile("WfaW/Vibe Q/Design Lab").getChildFile(developmentSlot).getChildFile("visual-v2.json");
}

inline std::optional<VisualDesign> readVisualPreference(const juce::File& file)
{
    if (!file.existsAsFile() || file.getSize() > 32768) return {};
    return importVisualDesign(file.loadFileAsString());
}

inline bool writeVisualPreference(const juce::File& file, const VisualDesign& design)
{
    return file.getParentDirectory().createDirectory().wasOk()
        && file.replaceWithText(exportVisualDesign(design));
}

class DesignLab final : public juce::Component
{
public:
    static constexpr int width = 300;
    std::function<void(const VisualDesign&)> apply;
    std::function<void()> dismiss;

    DesignLab()
    {
        setName("Native Design Lab");
        title.setText("Design Lab", juce::dontSendNotification);
        title.setFont(juce::Font(juce::FontOptions(20.f, juce::Font::bold)));
        addAndMakeVisible(title);
        close.setTitle("Close Design Lab");
        close.onClick = [this]{ if (dismiss) dismiss(); };
        copy.onClick = [this]
        {
            juce::SystemClipboard::copyTextToClipboard(exportVisualDesign(current));
            report("Design copied as JSON");
        };
        paste.onClick = [this]
        {
            if (const auto next = importVisualDesign(juce::SystemClipboard::getTextFromClipboard()))
            {
                if (apply) apply(*next);
                report("Design imported");
            }
            else report("Clipboard profile is invalid or unsupported");
        };
        reset.onClick = [this]
        {
            if (apply) apply(renaissanceDesign);
            report("Restored Renaissance visual defaults");
        };
        addAndMakeVisible(close);
        for (auto* button : {&copy, &paste, &reset}) addAndMakeVisible(*button);
        status.setFont(juce::Font(juce::FontOptions(14.f)));
        status.setColour(juce::Label::textColourId, juce::Colour(0xffbebec8));
        addAndMakeVisible(status);
        viewport.setViewedComponent(&rows, false);
        viewport.setScrollBarsShown(true, false);
        addAndMakeVisible(viewport);

        const char* group = nullptr;
        for (std::size_t i = 0; i < visualFields.size(); ++i)
        {
            const auto& field = visualFields[i];
            auto& row = controls[i];
            if (!group || juce::String(group) != field.group)
            {
                group = field.group;
                row.heading.setText(group, juce::dontSendNotification);
                row.heading.setFont(juce::Font(juce::FontOptions(16.f, juce::Font::bold)));
                rows.addAndMakeVisible(row.heading);
            }
            row.label.setText(field.label, juce::dontSendNotification);
            row.label.setFont(juce::Font(juce::FontOptions(14.f)));
            rows.addAndMakeVisible(row.label);
            const auto key = static_cast<VisualKey>(i);
            if (key == VisualKey::face || key == VisualKey::weight || key == VisualKey::ringInk || key == VisualKey::palette)
            {
                const auto names = key == VisualKey::face ? juce::StringArray{"System sans", "Arial", "Verdana"}
                    : key == VisualKey::weight ? juce::StringArray{"Renaissance mix", "Regular", "Bold"}
                    : key == VisualKey::ringInk ? juce::StringArray{"White", "Model / band", "Soft gray"}
                    : juce::StringArray{"Classic Primary", "Artist's Pigments", "Sunset", "Modern Spectral",
                                        "Primary Paintbox", "Expressionist", "Analog Pigments"};
                row.choice.setName(field.label);
                row.choice.addItemList(names, 1);
                row.choice.onChange = [this, i]
                {
                    if (const auto id = controls[i].choice.getSelectedId()) change(i, id - 1);
                };
                rows.addAndMakeVisible(row.choice);
            }
            else
            {
                row.slider.setName(field.label);
                row.slider.setRange(field.minimum, field.maximum, 1);
                row.slider.setSliderStyle(juce::Slider::LinearHorizontal);
                row.slider.setTextBoxStyle(juce::Slider::TextBoxRight, true, 66, 22);
                row.slider.textFromValueFunction = [unit = field.unit](double value)
                {
                    return juce::String(juce::roundToInt(value)) + unit;
                };
                row.slider.onValueChange = [this, i]{ change(i, juce::roundToInt(controls[i].slider.getValue())); };
                rows.addAndMakeVisible(row.slider);
            }
        }
        showDesign(renaissanceDesign);
    }

    void showDesign(const VisualDesign& design)
    {
        current = design;
        for (std::size_t i = 0; i < controls.size(); ++i)
        {
            auto& row = controls[i];
            if (row.slider.getParentComponent()) row.slider.setValue(design.values[i], juce::dontSendNotification);
            if (row.choice.getParentComponent()) row.choice.setSelectedId(design.values[i] + 1, juce::dontSendNotification);
        }
    }

    void report(const juce::String& text) { status.setText(text, juce::dontSendNotification); }

    void resized() override
    {
        auto body = getLocalBounds().reduced(9);
        auto header = body.removeFromTop(31);
        close.setBounds(header.removeFromRight(33));
        title.setBounds(header);
        auto actions = body.removeFromTop(29);
        copy.setBounds(actions.removeFromLeft(actions.getWidth()/2).reduced(1, 0));
        paste.setBounds(actions.reduced(1, 0));
        reset.setBounds(body.removeFromTop(27).reduced(1, 1));
        status.setBounds(body.removeFromTop(25));
        viewport.setBounds(body);

        const auto rowWidth = std::max(120, body.getWidth() - viewport.getScrollBarThickness());
        int y = 0;
        for (auto& row : controls)
        {
            if (row.heading.getParentComponent())
            {
                row.heading.setBounds(0, y, rowWidth, 30);
                y += 30;
            }
            auto rowBounds = juce::Rectangle<int>(0, y, rowWidth, 27);
            row.label.setBounds(rowBounds.removeFromLeft(130));
            if (row.choice.getParentComponent()) row.choice.setBounds(rowBounds.reduced(0, 2));
            if (row.slider.getParentComponent()) row.slider.setBounds(rowBounds);
            y += 27;
        }
        rows.setSize(rowWidth, y + 6);
    }

    void paint(juce::Graphics& g) override
    {
        g.fillAll(juce::Colour(0xff19191e));
        g.setColour(juce::Colour(0xff48484f));
        g.drawVerticalLine(0, 0.f, float(getHeight()));
    }

private:
    struct Row
    {
        juce::Label heading, label;
        juce::Slider slider;
        juce::ComboBox choice;
    };

    void change(std::size_t index, int value)
    {
        auto next = current;
        next.values[index] = value;
        if (next != current && apply) apply(next);
    }

    VisualDesign current;
    juce::Component rows;
    juce::Viewport viewport;
    std::array<Row, visualFields.size()> controls;
    juce::Label title, status;
    class CloseButton final : public juce::TextButton
    {
    public:
        CloseButton() : juce::TextButton("Close") {}
        void paintButton(juce::Graphics& g, bool hover, bool pressed) override
        {
            if (hover || pressed || hasKeyboardFocus(false))
            {
                g.setColour(juce::Colour(pressed ? 0xff404045 : 0xff303036));
                g.fillRoundedRectangle(getLocalBounds().toFloat().reduced(2.f), 4.f);
            }
            const auto c = getLocalBounds().toFloat().getCentre();
            g.setColour(juce::Colours::white);
            g.drawLine(c.x-4.f,c.y-4.f,c.x+4.f,c.y+4.f,1.5f);
            g.drawLine(c.x+4.f,c.y-4.f,c.x-4.f,c.y+4.f,1.5f);
        }
    };
    CloseButton close;
    juce::TextButton copy{"Copy Design Settings"}, paste{"Import Design Settings"},
                     reset{"Reset to Renaissance Defaults"};
};
}
#endif
