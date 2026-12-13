#pragma once

#include "SaturationBank.h"

namespace wfaw::tape_performance {

inline saturation::Settings ownerThreeStage(unsigned level = 2)
{
    using saturation::Model;
    constexpr auto stereo = routing::Placement::stereo;
    saturation::Settings settings;
    settings.level = level;
    settings.compensation = true;
    settings.regions[0] = {100, 2, 6, 1, Model::tape8, stereo, true};
    settings.regions[1] = {3390, 1, 26.8f, 1, Model::tape9, stereo, true};
    settings.regions[2] = {1081, .7f, 20.5f, 1, Model::tape8, stereo, true};
    return settings;
}

inline double signal(unsigned index, unsigned channel, unsigned source = 0)
{
    const auto t = double(index);
    const auto wave = .29 * std::sin(t * (.035 + channel * .004))
        + .16 * std::cos(t * (.143 + channel * .014)) + .07 * std::sin(t * .4117);
    switch (source)
    {
        case 1: return 0.;
        case 2: return wave * 1.e-27;
        case 3: return wave * std::exp(-std::fmod(t, 1379.) / 384.);
        case 4: return wave * 1.e-309;
        default: return wave;
    }
}

} // namespace wfaw::tape_performance
