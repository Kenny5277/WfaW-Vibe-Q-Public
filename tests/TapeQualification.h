#pragma once

#include <array>
#include <cstddef>

namespace qualification {
constexpr unsigned blockCapacity = 256;
template<class T> using Block = std::array<std::array<T,2>,blockCapacity>;

struct Session {
    unsigned level{}, count{}, frames{}, channels{2};
    bool optimized{true};
};

template<class T> struct Engine {
    virtual ~Engine() = default;
    virtual void prepare(Session) = 0;
    virtual void event(unsigned block) = 0;
    virtual void render(const Block<T>&, Block<T>&) = 0;
};
template<class T> Engine<T>* protectedEngine();
}
