#pragma once

#include "Oversampling.h"
#include "StereoRouting.h"
#include "BuildInfo.h"
#include <juce_audio_processors/juce_audio_processors.h>
#include <atomic>
#include <optional>
#include <span>

namespace wfaw::diagnostic {

struct Settings
{
    unsigned level{}, drive{4}, mix{100};
    bool nonlinear{};

    unsigned packed() const noexcept { return level | (unsigned(nonlinear) << 3) | (drive << 4) | (mix << 10); }
    static Settings unpack(unsigned value) noexcept
    {
        return {value & 7, (value >> 4) & 63, (value >> 10) & 127, (value & 8) != 0};
    }

    bool valid() const noexcept
    {
        return level < oversampling::levels && drive >= 1 && drive <= 32 && mix <= 100;
    }
};

inline constexpr std::array<std::uint8_t, 5> stateTag{'W', 'O', 'S', '6', 1};
inline constexpr auto trailerSize = stateTag.size() + 4;

inline std::array<std::uint8_t, trailerSize> encode(Settings settings) noexcept
{
    std::array<std::uint8_t, trailerSize> bytes{};
    std::copy(stateTag.begin(), stateTag.end(), bytes.begin());
    const auto value = settings.packed();
    for (unsigned index = 0; index < 4; ++index)
        bytes[stateTag.size() + index] = static_cast<std::uint8_t>(value >> (index * 8));
    return bytes;
}

inline std::optional<Settings> decode(std::span<const std::uint8_t> trailer) noexcept
{
    if (trailer.size() != trailerSize || !std::equal(stateTag.begin(), stateTag.end(), trailer.begin()))
        return {};
    unsigned value = 0;
    for (unsigned index = 0; index < 4; ++index)
        value |= unsigned(trailer[stateTag.size() + index]) << (index * 8);
    const auto settings = Settings::unpack(value);
    return settings.valid() && settings.packed() == value ? std::optional{settings} : std::nullopt;
}

template<class T>
class RenderPath
{
    static constexpr auto latency = oversampling::sessionLatency;
public:
    void prepare(double rate, Settings settings) noexcept
    {
        session.prepare(rate, settings.level);
        dry = {};
        outputControls = {};
        audition = {};
        hostWasBypassed = false;
        resumed = 1.;
        resumeStep = 1. / std::max(1., rate * .01);
    }

    void select(Settings next) noexcept
    {
        settings = next;
        session.request(settings.level);
    }

    unsigned activeLevel() const noexcept { return session.activeLevel(); }

    std::array<T, 2> process(routing::Pair raw, routing::Pair eq, unsigned channels,
                             double automatic, double manual, double wet) noexcept
    {
        if (hostWasBypassed)
        {
            hostWasBypassed = false;
            session.reset(settings.level);
            outputControls = {};
            resumed = 0.;
        }
        resumed = std::min(1., resumed + resumeStep);
        const auto dryFrame = dry.tick({clean(raw.l), clean(raw.r)}, latency);
        const auto processed = session.tick({clean(eq.l * automatic), clean(eq.r * automatic)}, channels,
            T(settings.drive), T(settings.mix) / T(100), [this](T value, T drive, unsigned, unsigned) noexcept
            {
                return settings.nonlinear ? std::tanh(value * drive) : value;
            });
        const auto aligned = outputControls.tick({manual, wet * resumed}, latency);
        auto output = dryFrame;
        if (aligned[1] != 0.)
            for (unsigned channel = 0; channel < channels; ++channel)
                output[channel] = clean(std::lerp(double(dryFrame[channel]), double(processed[channel]) * aligned[0], aligned[1]));
        return output;
    }

    void bypass(T* const* data, unsigned channels, unsigned frames) noexcept
    {
        hostWasBypassed = true;
        for (unsigned i = 0; i < frames; ++i)
        {
            const auto frame = dry.tick({clean(data[0][i]), channels == 2 ? clean(data[1][i]) : T(0)}, latency);
            data[0][i] = frame[0];
            if (channels == 2) data[1][i] = frame[1];
        }
    }

    std::array<T, 2> alignAudition(std::array<T, 2> frame) noexcept { return audition.tick(frame, latency); }
    void resetAudition() noexcept { audition = {}; }

private:
    static T clean(double value) noexcept
    {
        return std::isfinite(value) && std::abs(value) <= std::numeric_limits<T>::max()
            ? oversampling::detail::finiteAudio(static_cast<T>(value)) : T(0);
    }

    Settings settings;
    oversampling::Session<T> session;
    oversampling::Delay<T, latency> dry, audition;
    oversampling::Delay<double, latency> outputControls;
    bool hostWasBypassed{};
    double resumed{1.}, resumeStep{1. / 480.};
};

// Keep the ordinary EQ editor available for combined processing checks.
class Editor final : public juce::AudioProcessorEditor, private juce::Timer
{
public:
    Editor(juce::AudioProcessor& owner, std::unique_ptr<juce::AudioProcessorEditor> eqEditor,
           std::atomic<unsigned>& controls, std::atomic<unsigned>& activeLevel)
        : AudioProcessorEditor(owner), eq(std::move(eqEditor)), controls(controls), activeLevel(activeLevel)
    {
        addAndMakeVisible(*eq);
        addAndMakeVisible(status);
        addAndMakeVisible(quality);
        addAndMakeVisible(shaper);
        addAndMakeVisible(drive);
        addAndMakeVisible(blend);
        addAndMakeVisible(driveLabel);
        addAndMakeVisible(blendLabel);
        quality.setName("Oversampling quality");
        quality.addItem("Off", 1);
        for (unsigned level = 1; level < oversampling::levels; ++level)
            quality.addItem(juce::String(1u << level) + juce::String::charToString(0x00d7), int(level) + 1);
        shaper.setName("Qualification function");
        shaper.addItemList({"Neutral", "Test tanh"}, 1);
        drive.setName("Test drive multiplier");
        drive.setRange(1, 32, 1);
        drive.setSliderStyle(juce::Slider::LinearHorizontal);
        drive.setTextValueSuffix("x");
        driveLabel.setText("Drive", juce::dontSendNotification);
        blend.setName("Residual mix");
        blend.setRange(0, 100, 1);
        blend.setSliderStyle(juce::Slider::LinearHorizontal);
        blend.setTextValueSuffix("%");
        blendLabel.setText("Mix", juce::dontSendNotification);
        setSize(eq->getWidth(), eq->getHeight() + panelHeight);
        refresh();
        const auto publish = [this]
        {
            const Settings value{unsigned(quality.getSelectedId() - 1), unsigned(drive.getValue()),
                                 unsigned(blend.getValue()), shaper.getSelectedId() == 2};
            if (value.valid()) this->controls.store(value.packed(), std::memory_order_relaxed);
        };
        quality.onChange = shaper.onChange = drive.onValueChange = blend.onValueChange = publish;
        startTimerHz(20);
    }

    void resized() override
    {
        auto region = getLocalBounds();
        auto panel = region.removeFromTop(panelHeight).reduced(12, 4);
        status.setBounds(panel.removeFromTop(25));
        quality.setBounds(panel.removeFromLeft(100).reduced(2));
        shaper.setBounds(panel.removeFromLeft(128).reduced(2));
        driveLabel.setBounds(panel.removeFromLeft(42));
        drive.setBounds(panel.removeFromLeft(140));
        blendLabel.setBounds(panel.removeFromLeft(33));
        blend.setBounds(panel.removeFromLeft(140));
        eq->setBounds(region);
    }

    void paint(juce::Graphics& graphics) override { graphics.fillAll(juce::Colour(0xff242429)); }

private:
    void refresh()
    {
        const auto value = Settings::unpack(controls.load(std::memory_order_relaxed));
        quality.setSelectedId(int(value.level) + 1, juce::dontSendNotification);
        shaper.setSelectedId(value.nonlinear ? 2 : 1, juce::dontSendNotification);
        if (!drive.isMouseButtonDown()) drive.setValue(value.drive, juce::dontSendNotification);
        if (!blend.isMouseButtonDown()) blend.setValue(value.mix, juce::dontSendNotification);
        const auto level = std::min(activeLevel.load(std::memory_order_relaxed), oversampling::levels - 1);
        status.setText("Phase 6 diagnostic  |  138 samples  |  Active "
                       + quality.getItemText(int(level)) + "  |  Requested " + quality.getText(),
                       juce::dontSendNotification);
    }

    void timerCallback() override { refresh(); }

    static constexpr auto panelHeight = 65;
    std::unique_ptr<juce::AudioProcessorEditor> eq;
    std::atomic<unsigned>& controls;
    std::atomic<unsigned>& activeLevel;
    juce::Label status, driveLabel, blendLabel;
    juce::ComboBox quality, shaper;
    juce::Slider drive, blend;
};

} // namespace wfaw::diagnostic
