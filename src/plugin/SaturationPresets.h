#pragma once

#include "SaturationClipboard.h"

namespace wfaw::saturation_diagnostic::presets {

enum class Id { clean, empty, neutral, mixZero, global8, global9, gentle8, gentle9, selective,
    extreme, tapeOnly, anchorA, anchorB, anchorC, owner, three, five, nine, comparison3, comparison5,
    leftRight, midSide, overlap, bass, gainLimits, sweep
#if WFAW_SATURATION_CANDIDATES
    , globalSymmetric
#endif
};

struct Entry { Id id; const char* group; const char* label; bool flatEq{}; };
inline constexpr std::array library{
    Entry{Id::clean,"Technical","Clean flat EQ (EQ + saturation)",true},
    Entry{Id::empty,"Technical","No enabled stages"},
    Entry{Id::neutral,"Technical","Neutral null"},
    Entry{Id::mixZero,"Technical","Mix-zero null"},
    Entry{Id::global8,"Technical","Global Tape 8"},
    Entry{Id::global9,"Technical","Global Tape 9"},
#if WFAW_SATURATION_CANDIDATES
    Entry{Id::globalSymmetric,"Technical","Global symmetric tanh"},
#endif
    Entry{Id::gentle8,"Musical","Gentle broadband Tape 8"},
    Entry{Id::gentle9,"Musical","Gentle broadband Tape 9"},
    Entry{Id::selective,"Musical","Selective Tape 9 at 3390 Hz"},
    Entry{Id::extreme,"Musical","Extreme Drive"},
    Entry{Id::tapeOnly,"Musical","Tape only"},
    Entry{Id::anchorA,"Musical","Anchor A — tape"},
    Entry{Id::anchorB,"Musical","Anchor B — secondary clip"},
    Entry{Id::anchorC,"Musical","Anchor C — tape and clip"},
    Entry{Id::owner,"Performance","Owner three-stage (+2.15 dB held, flat EQ)",true},
    Entry{Id::three,"Performance","Three mixed stages"},
    Entry{Id::five,"Performance","Five mixed stages"},
    Entry{Id::nine,"Performance","Nine mixed stages"},
    Entry{Id::comparison3,"Performance","Three selective Tape 9 (comparison)"},
    Entry{Id::comparison5,"Performance","Five selective Tape 9 (comparison)"},
    Entry{Id::leftRight,"Stress and creative","Asymmetric left / right"},
    Entry{Id::midSide,"Stress and creative","Mid / Side"},
    Entry{Id::overlap,"Stress and creative","Overlapping regions"},
    Entry{Id::bass,"Stress and creative","Narrow low bass"},
    Entry{Id::gainLimits,"Stress and creative","Extreme Drive and +30 dB held"},
    Entry{Id::sweep,"Stress and creative","Tape 8 / Tape 9 sweep starting point"}
};

inline Preferences make(Id id, unsigned quality)
{
    using saturation::Model;
    using routing::Placement;
    using tape::Mapping;
    Preferences preset;
    auto& settings = preset.settings;
    settings.level = quality;
    const auto set = [&](unsigned slot, Model model, float drive = 12, float frequency = 100,
                         float q = 2, Placement placement = Placement::stereo, Mapping mapping = Mapping::tapeFirst)
    {
        settings.regions[slot] = {frequency, q, drive, 1, model, placement, true,
                                  {tape::Architecture::optimized, mapping}};
    };
    const auto owner = [&]
    {
        set(0, Model::tape8, 6);
        set(1, Model::tape9, 26.8f, 3390, 1);
        set(2, Model::tape8, 20.5f, 1081, .7f);
        settings.compensation = true;
        preset.held = 2.15f;
    };
    switch (id)
    {
        case Id::clean: case Id::empty: break;
        case Id::neutral: owner(); settings.neutral = true; break;
        case Id::mixZero:
            owner();
            settings.compensation = false;
            preset.held = 0;
            for (auto& region : settings.regions) if (region.enabled) region.mix = 0;
            break;
        case Id::global8: set(0, Model::tape8); break;
        case Id::global9: set(0, Model::tape9); break;
#if WFAW_SATURATION_CANDIDATES
        case Id::globalSymmetric: set(0, Model::symmetric); break;
#endif
        case Id::gentle8: set(0, Model::tape8, 6); break;
        case Id::gentle9: set(0, Model::tape9, 6); break;
        case Id::selective: set(1, Model::tape9, 26.8f, 3390, 1); break;
        case Id::extreme: set(0, Model::tape9, 30); break;
        case Id::tapeOnly: case Id::anchorA: case Id::anchorB: case Id::anchorC:
        {
            constexpr std::array mappings{Mapping::tapeOnly,Mapping::anchorA,Mapping::anchorB,Mapping::anchorC};
            set(0,Model::tape9,24,100,2,Placement::stereo,mappings[unsigned(id)-unsigned(Id::tapeOnly)]);
            break;
        }
        case Id::owner: owner(); break;
        case Id::three: case Id::five: case Id::nine:
            owner();
            settings.compensation = false;
            preset.held = 0;
            for (unsigned i = 3; i < (id == Id::three ? 3u : id == Id::five ? 5u : 9u); ++i)
                set(i,i % 2 ? Model::tape9 : Model::tape8,18,260.f + 442.f * i,1);
            break;
        case Id::comparison3: case Id::comparison5:
        {
            constexpr std::array<float,5> frequencies{68,150,700,2700,7180};
            const unsigned first = id == Id::comparison3 ? 1 : 0;
            const unsigned last = id == Id::comparison3 ? 4 : 5;
            for (unsigned i = first; i < last; ++i)
                set(i-first+1,Model::tape9,18,frequencies[i],.71f);
            break;
        }
        case Id::leftRight:
            set(1,Model::tape8,12,1081,.7f,Placement::left);
            set(2,Model::tape9,18,3390,1,Placement::right);
            break;
        case Id::midSide:
            set(1,Model::tape9,18,3390,1,Placement::mid);
            set(2,Model::tape8,12,1081,.7f,Placement::side);
            break;
        case Id::overlap:
            set(1,Model::tape8,18,2200,.7f);
            set(2,Model::tape9,24,2700,.7f);
            break;
        case Id::bass: set(1,Model::tape9,30,68,16); break;
        case Id::gainLimits:
            set(0,Model::tape9,30);
            settings.compensation = true;
            preset.held = 30;
            break;
        case Id::sweep:
            set(0,Model::tape8,6);
            set(1,Model::tape9,24,1200,1.5f);
            break;
    }
    return preset;
}

class SaturationAction final : public juce::UndoableAction
{
public:
    SaturationAction(juce::AudioProcessor& owner, Port& target, Preferences before, Preferences after)
        : processor(owner), port(target), oldState(before), newState(after) {}
    bool perform() override { apply(newState); return true; }
    bool undo() override { apply(oldState); return true; }
private:
    void apply(Preferences state)
    {
        state.settings.level = port.saved().settings.level;
        port.restore(state);
        processor.updateHostDisplay(juce::AudioProcessorListener::ChangeDetails{}.withNonParameterStateChanged(true));
    }
    juce::AudioProcessor& processor;
    Port& port;
    Preferences oldState, newState;
};

inline bool load(juce::AudioProcessor& processor, Port& port, juce::UndoManager& history, const Entry& entry)
{
    const auto previous = port.saved();
    auto preset = make(entry.id, previous.settings.level);
#if WFAW_SATURATION_CANDIDATES
    if (!entry.flatEq)
    {
        preset.eqBypass=previous.eqBypass;
        preset.settings.masterMix=previous.settings.masterMix;
    }
#endif
    if (entry.flatEq)
    {
        const auto body = state8::encode(state::Targets{});
        if (!body) return false;
        const auto trailer = encode(preset);
        juce::MemoryBlock state(body->data(),body->size());
        state.append(trailer.data(),trailer.size());
        return clipboard::apply(processor,history,std::move(state),entry.label,true);
    }
    history.beginNewTransaction(entry.label);
    return history.perform(new SaturationAction(processor,port,previous,preset));
}

enum class Field { architecture, model, drive, mix };

inline void copyField(saturation::Region& target, const saturation::Region& source, Field field)
{
    switch (field)
    {
        case Field::architecture: target.tapeOptions.architecture = source.tapeOptions.architecture; break;
        case Field::model: target.model = source.model; break;
        case Field::drive: target.driveDb = source.driveDb; break;
        case Field::mix: target.mix = source.mix; break;
    }
}

class BulkAction final : public juce::UndoableAction
{
public:
    BulkAction(juce::AudioProcessor& owner, Port& target, const Settings& initial, unsigned slot, Field property)
        : processor(owner), port(target), before(initial), after(initial), field(property)
    {
        for (auto& region : after.regions)
            if (region.enabled) copyField(region, initial.regions[slot], field);
    }
    bool perform() override { apply(after); return true; }
    bool undo() override { apply(before); return true; }
private:
    void apply(const Settings& from)
    {
        port.edit([&](auto& settings)
        {
            for (unsigned i = 0; i < settings.regions.size(); ++i)
                if (before.regions[i].enabled) copyField(settings.regions[i], from.regions[i], field);
        });
        processor.updateHostDisplay(juce::AudioProcessorListener::ChangeDetails{}.withNonParameterStateChanged(true));
    }
    juce::AudioProcessor& processor;
    Port& port;
    Settings before, after;
    Field field;
};

inline bool bulk(juce::AudioProcessor& processor, Port& port, juce::UndoManager& history, unsigned slot, Field field)
{
    const auto initial = port.saved().settings;
    if (slot >= initial.regions.size()
        || std::none_of(initial.regions.begin(), initial.regions.end(), [](const auto& region) { return region.enabled; }))
        return false;
    history.beginNewTransaction("Apply to enabled stages");
    return history.perform(new BulkAction(processor,port,initial,slot,field));
}

} // namespace wfaw::saturation_diagnostic::presets
