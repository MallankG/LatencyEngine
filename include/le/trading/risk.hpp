#pragma once
// Pre-trade risk checks: the last thing between a buggy strategy and the market.
// They run on the hot path for every order, so: plain integer compares, no
// locks, no allocation.
#include <atomic>
#include <cstdlib>

#include "le/common/platform.hpp"
#include "le/common/types.hpp"

namespace le {

enum class RiskResult : std::uint8_t { Ok, KillSwitch, OrderQty, Position, PriceCollar, RateLimit };
inline constexpr std::size_t kRiskResults = 6;
inline const char* risk_name(RiskResult r) noexcept {
    static constexpr const char* names[kRiskResults] = {"ok",       "kill switch",  "order qty",
                                                        "position", "price collar", "rate limit"};
    return names[static_cast<std::size_t>(r)];
}

struct RiskLimits {
    Qty max_order_qty = 1'000;
    std::int64_t max_position = 2'000;  // shares, long or short
    Price collar = 20'000;              // max distance from the reference price; $2
    double messages_per_second = 10'000;
    std::uint32_t burst = 100;          // messages that may go out back to back
};

class RiskGate {
public:
    RiskGate(const RiskLimits& l, double ticks_per_second)
        : limits_(l),
          interval_(static_cast<std::uint64_t>(ticks_per_second / l.messages_per_second)),
          burst_ticks_(interval_ * (l.burst ? l.burst - 1 : 0)) {}

    // Asks permission for a new order, or for the new size of a replaced one.
    // On Ok the shares count as open until release() or on_fill(). A replace
    // reserves its full size ON TOP of the old order, because the old one can
    // still trade before the exchange sees the replace.
    LE_INLINE RiskResult approve(Side side, Qty qty, Price price, Price reference,
                                 std::uint64_t now) noexcept {
        if (LE_UNLIKELY(killed_.load(std::memory_order_relaxed))) return RiskResult::KillSwitch;
        if (LE_UNLIKELY(qty == 0 || qty > limits_.max_order_qty)) return RiskResult::OrderQty;
        // Worst case: everything open on this side fills and nothing on the other.
        const std::int64_t held = side == Side::Buy ? position_ : -position_;
        if (LE_UNLIKELY(held + open_[index_of(side)] + qty > limits_.max_position))
            return RiskResult::Position;
        const std::int64_t away = static_cast<std::int64_t>(price) - reference;
        if (LE_UNLIKELY(reference <= 0 || std::llabs(away) > limits_.collar))
            return RiskResult::PriceCollar;
        if (LE_UNLIKELY(!take_token(now))) return RiskResult::RateLimit;
        open_[index_of(side)] += qty;
        return RiskResult::Ok;
    }
    // Cancels only ever reduce risk, so they are counted but never refused.
    LE_INLINE void on_cancel_sent(std::uint64_t now) noexcept { (void)take_token(now); }

    // Shares that are no longer open: rejected, cancelled or replaced.
    LE_INLINE void release(Side side, Qty qty) noexcept { open_[index_of(side)] -= qty; }
    LE_INLINE void on_fill(Side side, Qty qty) noexcept {
        open_[index_of(side)] -= qty;
        position_ += side == Side::Buy ? static_cast<std::int64_t>(qty)
                                       : -static_cast<std::int64_t>(qty);
    }

    // May be called from any thread or from a signal handler. One way.
    void kill() noexcept { killed_.store(true, std::memory_order_relaxed); }
    bool killed() const noexcept { return killed_.load(std::memory_order_relaxed); }

    std::int64_t position() const noexcept { return position_; }
    std::int64_t open(Side s) const noexcept { return open_[index_of(s)]; }

private:
    // Token bucket without a bucket: remember the time at which it would be full
    // again. Each message pushes that time one interval further. If it is more
    // than a burst ahead of now, the bucket is empty. One number, no refill timer.
    LE_INLINE bool take_token(std::uint64_t now) noexcept {
        if (full_at_ > now + burst_ticks_) return false;
        full_at_ = (full_at_ > now ? full_at_ : now) + interval_;
        return true;
    }

    RiskLimits limits_;
    std::uint64_t interval_, burst_ticks_;
    std::uint64_t full_at_ = 0;
    std::int64_t position_ = 0;
    std::int64_t open_[2] = {0, 0};
    std::atomic<bool> killed_{false};
    static_assert(std::atomic<bool>::is_always_lock_free);
};

}  // namespace le
