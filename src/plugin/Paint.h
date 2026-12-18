#pragma once
#include "SaturationDiagnostic.h"
#include "VisualDesign.h"

namespace wfaw::saturation_diagnostic {
struct Palette
{
    const char* name;
    juce::uint32 red, blue, third, rect{0xff21d6c1u}, fuzz{0xffff80b8u};
    juce::Colour ink(saturation::Model model) const
    {
        using saturation::Model;
        return juce::Colour(model==Model::tape8 ? red : model==Model::tape9 ? blue :
                            model==Model::symmetric ? third : model==Model::rect ? rect :
                            model==Model::fuzz ? fuzz : 0xffbcbcc3u);
    }
};
inline constexpr std::array palettes{
    Palette{"Classic Primary",0xffef4949,0xff387fef,0xff853dd5},
    Palette{"Artist's Pigments",0xffe34c38,0xff4567d9,0xff39a66b},
    Palette{"Sunset",0xfff06255,0xfff0be38,0xff8c4bcb},
    Palette{"Modern Spectral",0xffe34781,0xff428df5,0xff8dce45},
    Palette{"Primary Paintbox",0xffeb493d,0xff3879ed,0xfff1c83c},
    Palette{"Expressionist",0xfff28b32,0xff4976ed,0xffa547db},
    Palette{"Analog Pigments",0xffe47b42,0xff648acb,0xffc7ae66,0xff45b8a2,0xffba77c9}
};

// User-wide cosmetic defaults. Only explicit button clicks write a preference.
// Never load or save preferences from the processor or host state callbacks.
struct Appearance
{
    unsigned palette{};
    static juce::File& directoryOverride()
    {
        static juce::File directory;
        return directory;
    }
    static juce::File file(const char* key)
    {
        if (directoryOverride()!=juce::File{}) return directoryOverride().getChildFile(key);
        return juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
            .getChildFile("WfaW/Vibe Q/Saturation").getChildFile(ui::developmentSlot).getChildFile(key);
    }
    static int read(const char* key)
    {
        const auto f=file(key);
        return f.existsAsFile() && f.getSize()<16 ? f.loadFileAsString().getIntValue() : 0;
    }
    static bool save(const char* key,int value)
    {
        const auto f=file(key);
        return f.getParentDirectory().createDirectory().wasOk() && f.replaceWithText(juce::String(value));
    }
    Appearance()
    {
        if (!file("palette.txt").existsAsFile()) { palette=6; return; }
        const int index=read("palette.txt");
        if (index>=0 && index<int(palettes.size())) palette=unsigned(index);
    }
};
}
