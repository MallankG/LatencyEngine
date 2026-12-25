#pragma once
// Rate limit: on average one message per `interval`, but up to `burst` of them
// back to back after a quiet time.
//
// A token bucket without a bucket: remember the time at which it would be full
// again. Each message pushes that time one interval further. If it is more than
// a burst ahead of now, the bucket is empty. One number, no refill timer.
#include <cstdint>

#include "le/common/platform.hpp"

namespace le {

class TokenBucket {
public:
    TokenBucket() = default;  // no limit
    TokenBucket(double per_second, std::uint32_t burst, double ticks_per_second)
        : interval_(per_second > 0 ? static_cast<std::uint64_t>(ticks_per_second / per_second) : 0),
          burst_ticks_(interval_ * (burst ? burst - 1 : 0)) {}

    LE_INLINE bool take(std::uint64_t now) noexcept {
        if (full_at_ > now + burst_ticks_) return false;
        full_at_ = (full_at_ > now ? full_at_ : now) + interval_;
        return true;
    }

private:
    std::uint64_t interval_ = 0, burst_ticks_ = 0;
    std::uint64_t full_at_ = 0;
};

}  // namespace le
