#pragma once

#include "SaturationDiagnostic.h"
#include "ThresholdState.h"
#include <cstring>
#include <vector>

namespace wfaw::saturation_diagnostic::clipboard {

inline constexpr char format[] = "WfaW Vibe Q Settings";
inline constexpr std::array modelNames{"neutral", "symmetricTanh", "biasedTanh", "loadedPlate",
    "frequencyTape", "dynamicNative", "dynamicHighRate", "tape8", "tape9", "rect", "fuzz"};
static_assert(modelNames.size() == saturation::modelCount);
inline constexpr std::array placementNames{"stereo", "left", "right", "mid", "side"};
inline constexpr std::array architectureNames{"native", "rateAware", "guarded", "quadratic", "optimized"};
inline constexpr std::array mappingNames{"tapeOnly", "unityClip", "proportional", "tapeFirst", "anchorA", "anchorB", "anchorC"};

inline juce::var object() { return juce::var(new juce::DynamicObject); }

inline juce::String encodeText(const juce::MemoryBlock& state)
{
    const auto bytes = std::span{static_cast<const std::uint8_t*>(state.getData()), state.getSize()};
    if (bytes.size() != state8::size + trailerSize) return {};
    const auto prefs = decode(bytes.last(trailerSize));
    if (!prefs || !state8::decode(bytes.first(state8::size))) return {};
    auto root = object();
    auto& header = *root.getDynamicObject();
    header.setProperty("format", format);
    header.setProperty("version", 1);
    header.setProperty("eqSchema", 8);
    header.setProperty("eqState", juce::Base64::toBase64(bytes.data(), state8::size));
    auto section = object();
    auto& sat = *section.getDynamicObject();
    sat.setProperty("requestedFactor", int(1u << prefs->settings.level));
#if WFAW_SATURATION_CANDIDATES
    if (prefs->settings.masterMix!=1000) sat.setProperty("masterMixPermille",int(prefs->settings.masterMix));
    if (prefs->eqBypass) sat.setProperty("eqBypass",true);
#endif
    sat.setProperty("neutral", prefs->settings.neutral);
    sat.setProperty("autoGain", prefs->settings.compensation);
    sat.setProperty("heldDb", double(prefs->held));
    juce::Array<juce::var> regions;
    unsigned slot{};
    for (const auto& region : prefs->settings.regions)
    {
        auto value = object();
        auto& row = *value.getDynamicObject();
        row.setProperty("slot", int(slot++));
        row.setProperty("enabled", region.enabled);
        row.setProperty("model", modelNames[unsigned(region.model)]);
        row.setProperty("frequencyHz", double(region.frequency));
        row.setProperty("q", double(region.q));
        row.setProperty("placement", placementNames[unsigned(region.placement)]);
        row.setProperty("driveDb", double(region.driveDb));
        row.setProperty("mix", double(region.mix));
        row.setProperty("architecture", architectureNames[unsigned(region.tapeOptions.architecture)]);
        row.setProperty("driveMapping", mappingNames[unsigned(region.tapeOptions.mapping)]);
        regions.add(value);
    }
    sat.setProperty("regions", juce::var(regions));
    header.setProperty("saturation", section);
    return juce::JSON::toString(root, false, 17);
}

template<class Enum, std::size_t N>
bool field(const juce::var& value, const std::array<const char*, N>& names, Enum& result)
{
    if (!value.isString()) return false;
    const auto name = value.toString();
    for (unsigned i = 0; i < names.size(); ++i)
        if (name == names[i])
        {
            result = Enum(i);
            return true;
        }
    return false;
}

inline bool field(const juce::var& value, float& result, double minimum, double maximum)
{
    if (!value.isInt() && !value.isInt64() && !value.isDouble()) return false;
    const auto number = double(value);
    if (!std::isfinite(number) || number < minimum || number > maximum) return false;
    result = float(number);
    return true;
}

inline bool field(const juce::var& value, bool& result)
{
    if (!value.isBool()) return false;
    result = bool(value);
    return true;
}

inline bool exact(const juce::var& value, int expected)
{
    return value.isInt() && int(value) == expected;
}

// JUCE's object parser replaces duplicate properties. Count the raw property
// separators outside strings before accepting the fully checked object shape.
inline bool hasValidStructure(const juce::String& source, bool checkCount = true, unsigned extra = 0)
{
    bool quoted{}, escaped{};
    unsigned count{}, depth{};
    bool started{};
    auto character = source.getCharPointer();
    while (!character.isEmpty())
    {
        const auto ch = character.getAndAdvance();
        if (!quoted && depth == 0)
        {
            if (ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r') continue;
            if (started || ch != '{') return false;
            started = true;
        }
        if (escaped) escaped = false;
        else if (quoted && ch == '\\') escaped = true;
        else if (ch == '"') quoted = !quoted;
        else if (!quoted && ch == ':') ++count;
        else if (!quoted && (ch == '{' || ch == '['))
        {
            if (++depth > 4) return false;
        }
        else if (!quoted && (ch == '}' || ch == ']'))
        {
            if (depth == 0) return false;
            --depth;
        }
    }
    return depth == 0 && !quoted && (!checkCount || count == extra + 10 + 10 * saturation::regionCount);
}

inline std::optional<juce::MemoryBlock> decodeText(const juce::String& text, juce::String* error = nullptr)
{
    if (error) error->clear();
    const auto reject = [error](juce::String message) -> std::optional<juce::MemoryBlock>
    {
        if (error) *error = std::move(message);
        return {};
    };
    if (text.isEmpty()) return reject("Clipboard is empty");
    if (text.length() > 32768) return reject("Settings exceed the size limit");
    juce::var parsed;
    if (!hasValidStructure(text, false) || juce::JSON::parse(text, parsed).failed())
        return reject("Invalid settings JSON");
    const auto* root = parsed.getDynamicObject();
    const auto has = [](const juce::DynamicObject& object, std::initializer_list<const char*> names)
    {
        return std::all_of(names.begin(), names.end(), [&](const char* name) { return object.hasProperty(name); });
    };
    if (!root || !has(*root, {"format","version","eqSchema","eqState","saturation"}))
        return reject("Missing settings header fields");
    if (root->getProperty("format").toString() != format
        || !exact(root->getProperty("version"), 1) || !exact(root->getProperty("eqSchema"), 8))
        return reject("Unsupported settings format or schema");

    const auto binary = root->getProperty("eqState");
    juce::MemoryOutputStream body;
    if (!binary.isString() || !juce::Base64::convertFromBase64(body, binary.toString()) || body.getDataSize() != state8::size
        || juce::Base64::toBase64(body.getData(), body.getDataSize()) != binary.toString())
        return reject("Malformed EQ state payload");
    const auto eq = state8::decode({static_cast<const std::uint8_t*>(body.getData()), body.getDataSize()});
    if (!eq) return reject("Malformed EQ state payload");
    const auto canonical = state8::encode(*eq);
    if (!canonical || std::memcmp(canonical->data(), body.getData(), canonical->size()))
        return reject("Malformed EQ state payload");

    const auto section = root->getProperty("saturation");
    const auto* sat = section.getDynamicObject();
    if (!sat || !has(*sat, {"requestedFactor","neutral","autoGain","heldDb","regions"}))
        return reject("Missing saturation fields");
    Preferences prefs;
    auto& settings = prefs.settings;
    const auto quality = sat->getProperty("requestedFactor");
    while (settings.level < oversampling::levels && !exact(quality, int(1u << settings.level))) ++settings.level;
    if (settings.level == oversampling::levels) return reject("Invalid requested oversampling factor");
    if (!field(sat->getProperty("neutral"), settings.neutral) || !field(sat->getProperty("autoGain"), settings.compensation)
        || !field(sat->getProperty("heldDb"), prefs.held, -saturation::matchLimitDb, saturation::matchLimitDb))
        return reject("Invalid saturation session values");
    const auto entries = sat->getProperty("regions");
    const auto* regions = entries.getArray();
    if (!regions || regions->size() != int(saturation::regionCount)) return reject("Expected Global and eight regions");
    for (unsigned i = 0; i < saturation::regionCount; ++i)
    {
        const auto label = i == 0 ? juce::String("Global") : "Region " + juce::String(i);
        const auto* row = regions->getReference(int(i)).getDynamicObject();
        auto& region = settings.regions[i];
        if (!row || !has(*row, {"slot","enabled","model","frequencyHz","q","placement","driveDb","mix","architecture","driveMapping"}))
            return reject(label + " · missing required fields");
        if (!exact(row->getProperty("slot"), int(i))) return reject(label + " · invalid slot identifier");
        if (!field(row->getProperty("model"), modelNames, region.model)
            || !field(row->getProperty("architecture"), architectureNames, region.tapeOptions.architecture)
            || !field(row->getProperty("driveMapping"), mappingNames, region.tapeOptions.mapping))
            return reject(label + " · unsupported model, architecture or mapping");
        if (!field(row->getProperty("enabled"), region.enabled)
            || !field(row->getProperty("frequencyHz"), region.frequency, 20., 20000.)
            || !field(row->getProperty("q"), region.q, .25, 16.)
            || !field(row->getProperty("placement"), placementNames, region.placement)
            || !field(row->getProperty("driveDb"), region.driveDb, -36., 30.)
            || !field(row->getProperty("mix"), region.mix, 0., 1.) || !region.valid())
            return reject(label + " · invalid parameter value");
#if !WFAW_SATURATION_CANDIDATES
        if (saturation::aggressive(region.model)) return reject("Unsupported diagnostic model");
#endif
        if (row->getProperties().size() != 10) return reject(label + " · unexpected fields");
    }
    if (!settings.valid()) return reject("Global placement must be stereo");
    int extra=0;
#if WFAW_SATURATION_CANDIDATES
    if (sat->hasProperty("eqBypass"))
    {
        if (!field(sat->getProperty("eqBypass"),prefs.eqBypass)) return reject("Invalid EQ bypass");
        ++extra;
    }
    if (sat->hasProperty("masterMixPermille"))
    {
        const auto v=sat->getProperty("masterMixPermille");
        if (!v.isInt() || int(v)<0 || int(v)>1000) return reject("Invalid Master Mix");
        settings.masterMix=unsigned(int(v));
        ++extra;
    }
#endif
    if (root->getProperties().size() != 5 || sat->getProperties().size() != 5+extra || !hasValidStructure(text,true,unsigned(extra)))
        return reject("Unexpected or duplicate settings fields");

    const auto tail = encode(prefs);
    juce::MemoryBlock state(body.getData(), body.getDataSize());
    state.append(tail.data(), tail.size());
    return state;
}

class PasteAction final : public juce::UndoableAction
{
public:
    PasteAction(juce::AudioProcessor& owner, juce::MemoryBlock oldState, juce::MemoryBlock newState, bool retainQuality)
        : processor(owner), before(std::move(oldState)), after(std::move(newState)), keepQuality(retainQuality) {}

    bool perform() override { apply(after); return true; }
    bool undo() override { apply(before); return true; }
    int getSizeInUnits() override { return int(before.getSize() + after.getSize()); }

private:
    void apply(const juce::MemoryBlock& state)
    {
        const auto& parameters = processor.getParameters();
        std::vector<float> prior;
        prior.reserve(std::size_t(parameters.size()));
        for (auto* parameter : parameters) prior.push_back(parameter->getValue());
        if (keepQuality)
        {
            juce::MemoryBlock current, merged = state;
            processor.getStateInformation(current);
            const auto trailer = [](const juce::MemoryBlock& block) -> std::optional<Preferences>
            {
                if (block.getSize() != state8::size + trailerSize) return {};
                const auto* bytes = static_cast<const std::uint8_t*>(block.getData());
                return decode({bytes + state8::size, trailerSize});
            };
            const auto live = trailer(current);
            if (auto desired = trailer(merged); live && desired)
            {
                desired->settings.level = live->settings.level;
                const auto encoded = encode(*desired);
                std::memcpy(static_cast<std::uint8_t*>(merged.getData()) + state8::size, encoded.data(), encoded.size());
            }
            processor.setStateInformation(merged.getData(), int(merged.getSize()));
        }
        else processor.setStateInformation(state.getData(), int(state.getSize()));
        for (int i = 0; i < parameters.size(); ++i)
        {
            auto* parameter = parameters[i];
            const auto value = parameter->getValue();
            if (value != prior[std::size_t(i)]) parameter->sendValueChangedMessageToListeners(value);
        }
        processor.updateHostDisplay(juce::AudioProcessorListener::ChangeDetails{}.withNonParameterStateChanged(true));
    }

    juce::AudioProcessor& processor;
    juce::MemoryBlock before, after;
    bool keepQuality{};
};

inline bool apply(juce::AudioProcessor& processor, juce::UndoManager& undo, juce::MemoryBlock next,
                  const juce::String& label, bool keepQuality = false)
{
    juce::MemoryBlock before;
    processor.getStateInformation(before);
    if (before == next) return true;
    undo.beginNewTransaction(label);
    return undo.perform(new PasteAction(processor, std::move(before), std::move(next), keepQuality));
}

inline bool paste(juce::AudioProcessor& processor, juce::UndoManager& undo, const juce::String& text,
                  juce::String* error = nullptr)
{
    auto next = decodeText(text, error);
    return next && apply(processor, undo, std::move(*next), "Paste diagnostic settings");
}

} // namespace wfaw::saturation_diagnostic::clipboard
