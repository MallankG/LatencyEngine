#pragma once
// A small market maker: always offer to buy a bit below and sell a bit above the
// fair price, and earn the difference. Integers only, no state, no clock, so
// every decision can be reproduced in a unit test.
#include <algorithm>

#include "le/common/types.hpp"

namespace le {

struct MakerParams {
    Qty quote_qty = 100;
    Price half_spread = 200;        // distance from the fair price; 200 = 2 cents
    Price skew_per_100 = 50;        // shift per 100 shares held; 50 = half a cent
    std::int64_t max_position = 1000;
};

struct Quotes {  // qty 0 = do not quote this side
    Price bid = 0, ask = 0;
    Qty bid_qty = 0, ask_qty = 0;
    bool operator==(const Quotes&) const = default;
};

// "Microprice": the mid price pulled towards the side with LESS size. With 900
// to buy and 100 to sell, the next trade most likely eats the 100, so the fair
// price is close to the ask.
//   (bid*ask_qty + ask*bid_qty) / (bid_qty+ask_qty), rewritten to avoid overflow.
// Precondition: two-sided and bid < ask.
constexpr std::int64_t microprice(const Bbo& b) noexcept {
    std::uint64_t bq = b.bid_qty, aq = b.ask_qty;
    while (((bq + aq) >> 32) != 0) {  // absurdly large sizes: only the ratio matters
        bq >>= 1;
        aq >>= 1;
    }
    const auto spread = static_cast<std::uint64_t>(static_cast<std::int64_t>(b.ask) - b.bid);
    return b.bid + static_cast<std::int64_t>(spread * bq / (bq + aq));
}

constexpr std::int64_t floor_to_penny(std::int64_t p) noexcept {
    const std::int64_t r = p % kPennyTick;
    return p - (r < 0 ? r + kPennyTick : r);
}
constexpr std::int64_t ceil_to_penny(std::int64_t p) noexcept { return -floor_to_penny(-p); }

// `position` = shares held, negative when short.
inline Quotes make_quotes(const Bbo& b, std::int64_t position, const MakerParams& p) noexcept {
    if (!b.two_sided() || b.bid >= b.ask) return {};
    // Inventory skew: when holding shares, move both quotes down, so that selling
    // gets more likely and buying less. This is what keeps the position near 0.
    const std::int64_t fair = microprice(b) - position * p.skew_per_100 / 100;
    // Round away from the fair price (never give up edge to rounding), then make
    // sure neither quote would trade immediately.
    const std::int64_t bid =
        std::min<std::int64_t>(floor_to_penny(fair - p.half_spread), floor_to_penny(b.ask - 1));
    const std::int64_t ask =
        std::max<std::int64_t>(ceil_to_penny(fair + p.half_spread), ceil_to_penny(b.bid + 1));

    Quotes q;
    const auto room = [&](std::int64_t shares) {
        return static_cast<Qty>(std::clamp<std::int64_t>(shares, 0, p.quote_qty));
    };
    if (bid > 0) {
        q.bid = static_cast<Price>(bid);
        q.bid_qty = room(p.max_position - position);
    }
    if (ask > 0 && ask <= kMaxPrice) {
        q.ask = static_cast<Price>(ask);
        q.ask_qty = room(p.max_position + position);
    }
    return q;
}

}  // namespace le
