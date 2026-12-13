#include "ShellState.h"
#include <cstdio>

int main()
{
    using namespace wfaw;
    for (bool bypass : { false, true })
    {
        StateBytes golden { 0x57, 0x56, 0x51, 0x53, 0x01, static_cast<std::uint8_t>(bypass) };
        if (encodeBypass(bypass) != golden || decodeBypass(golden) != bypass)
            return 1;
        for (std::size_t size = 0; size < golden.size(); ++size)
            if (decodeBypass(std::span(golden).first(size)).has_value())
                return 2;
        for (auto& byte : golden)
        {
            byte ^= 0x80;
            if (decodeBypass(golden).has_value())
                return 3;
            byte ^= 0x80;
        }
    }
    if (decodeBypass(std::array<std::uint8_t, 7>{'W','V','Q','S',1,0,0}).has_value())
        return 4;
    std::puts("v1 golden bytes, round trips, truncation, invalid fields and trailing data passed");
}
