#pragma once
#include <array>
#include <atomic>
#include <cstdint>
#include <type_traits>
namespace wfaw::telemetry {
// Single producer and single consumer for storage lifetime. No concurrent reset.
// Producer owns write slot until release; consumer owns read slot until release.
// Full queue drops NEW frames. Consumer drain is bounded even if producer refills.
template<class T, std::uint32_t N=4> class SpscQueue {
    static_assert(N>=2 && std::is_trivially_copyable_v<T>);
    static_assert(std::atomic<std::uint32_t>::is_always_lock_free);
    std::array<T,N> data{};
    alignas(64) std::atomic<std::uint32_t> write{0};
    alignas(64) std::atomic<std::uint32_t> read{0};
    static constexpr std::uint32_t next(std::uint32_t i) noexcept {return (i+1)%N;}
public:
    bool push(const T& frame) noexcept {
        const auto w=write.load(std::memory_order_relaxed),n=next(w);
        if(n==read.load(std::memory_order_acquire))return false;
        data[w]=frame;write.store(n,std::memory_order_release);return true;
    }
    bool pop(T& frame) noexcept {
        const auto r=read.load(std::memory_order_relaxed);
        if(r==write.load(std::memory_order_acquire))return false;
        frame=data[r];read.store(next(r),std::memory_order_release);return true;
    }
    bool latest(T& frame) noexcept {
        bool got=false;for(std::uint32_t i=0;i<N-1;++i){if(!pop(frame))break;got=true;}return got;
    }
};
} // namespace
