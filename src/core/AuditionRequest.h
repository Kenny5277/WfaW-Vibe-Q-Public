#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace wfaw::audition {
// Single editor publisher, multiple invalidators, single audio consumer.
// Tokens belong to explicit arming actions; never refresh a stale token on a timer.
// The owner must enforce one publishing editor, and retire it before replacing it.
// Neither the audio thread nor invalidators write the request word.
class RequestMailbox {
public:
    using Token = std::uint64_t;
    struct Request { Token token; bool armed; std::optional<std::size_t> slot; };
    static constexpr std::size_t slots = 24;
    static_assert(std::atomic<Token>::is_always_lock_free);
    Token currentToken() const noexcept { return generation.load(std::memory_order_acquire); }
    Token invalidate() noexcept { return generation.fetch_add(1, std::memory_order_acq_rel)+1; }
    bool invalidateIfCurrent(Token t) noexcept {
        return generation.compare_exchange_strong(t, t+1, std::memory_order_acq_rel);
    }
    // Only the owning message-thread editor calls publish. Cached token is from
    // the last deliberate arm. An intervening invalidate makes this word stale.
    bool publish(Token t, bool armed, std::optional<std::size_t> slot = {}) noexcept {
        if(t!=currentToken() || (slot && *slot>=slots) || t>maxToken) return false;
        auto code=armed && slot ? Token(*slot+1) : 0;
        word.store((t<<6) | (armed?Token(32):Token(0)) | code, std::memory_order_release);
        return t==currentToken();
    }
    std::optional<Request> read() const noexcept {
        auto a=currentToken(); auto w=word.load(std::memory_order_acquire); auto b=currentToken();
        if(a!=b || (w>>6)!=a) return {};
        bool armed=(w&32)!=0; auto code=w&31;
        if(code>slots || (!armed&&code)) return {};
        return Request{a,armed,code?std::optional<std::size_t>(code-1):std::nullopt};
    }
private:
    static constexpr Token maxToken=(Token(1)<<58)-1;
    std::atomic<Token> generation{1},word{0};
};
}
