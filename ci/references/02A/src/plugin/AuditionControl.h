#pragma once

#include "AuditionRequest.h"

namespace wfaw::audition
{
// Processor-owned bridge. Only the editor holding publisher may publish.
// The audio thread reads requests and reports the generation it is monitoring.
struct Control
{
    RequestMailbox requests;
    std::atomic_bool publisher{false};
    std::atomic_bool offline{false};
    std::atomic<RequestMailbox::Token> audibleToken{0};
    std::atomic<RequestMailbox::Token> externalToken{0};
    std::atomic<RequestMailbox::Token> bypassToken{0};
    void suspendForBypass() noexcept
    {
        bypassToken.store(requests.invalidate(), std::memory_order_release);
    }
};
}
