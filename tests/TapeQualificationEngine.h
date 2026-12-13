#pragma once

#include "TapeQualification.h"
#include "TapePerformanceFixtures.h"

namespace qualification {
template<class T, class Bank>
class Fixture final : public Engine<T>
{
public:
    void prepare(Session setup) override
    {
        config = setup;
        settings = wfaw::tape_performance::ownerThreeStage(config.level);
        for (unsigned i = 0; i < settings.regions.size(); ++i)
        {
            auto& stage = settings.regions[i];
            if (i > 2)
            {
                stage = settings.regions[i % 2 ? 1 : 2];
                stage.frequency = 260.f + 442.f * i;
                stage.driveDb = 18.f;
            }
            stage.enabled = i < config.count;
            if (config.optimized) stage.tapeOptions.architecture = wfaw::tape::Architecture::optimized;
        }
        bank.restoreGain(2.15);
        bank.prepare(48000., settings);
    }

    void event(unsigned block) override
    {
        if (block == 8 || block == 64)
        {
            for (unsigned i = 0; i < config.count; ++i) settings.regions[i].enabled = block == 64;
        }
        if (block >= 88 && block < 124)
        {
            for (unsigned i = 0; i < config.count; ++i)
            {
                auto& stage = settings.regions[i];
                stage.driveDb = float((block + i) % 2 ? -28 : 30);
                stage.frequency = 80.f + 63.f * block + 217.f * i;
                stage.q = 1.f + .2f * i;
                stage.mix = float((block + i) % 9) / 8;
            }
        }
        if (block == 127 || block == 149)
        {
            for (unsigned i = 0; i < config.count; ++i)
            {
                auto& stage = settings.regions[i];
                stage.tapeOptions.mapping = block == 127 ? wfaw::tape::Mapping::tapeOnly : wfaw::tape::Mapping::anchorC;
                if (i > 0) stage.placement = block == 127 ? wfaw::routing::Placement(i % 5) : wfaw::routing::Placement::stereo;
            }
        }
        if (block == 192) bank.prepare(48000., settings);
        bank.select(settings);
    }

    void render(const Block<T>& input, Block<T>& output) override
    {
        for (unsigned i = 0; i < config.frames; ++i) output[i] = bank.tick(input[i],config.channels,true);
    }
private:
    Session config;
    wfaw::saturation::Settings settings;
    Bank bank;
};
}
