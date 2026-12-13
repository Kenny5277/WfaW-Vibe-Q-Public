#pragma once

#include "SpectrumTap.h"

namespace wfaw::analysis
{
// Integration seam for native processor capture tests and future analyzer sources.
class SpectrumSource
{
public:
    virtual ~SpectrumSource() = default;
    virtual TapRing<>& spectrumTap() noexcept = 0;
    virtual TapRing<>& sidechainSpectrumTap() noexcept = 0;
};
}
