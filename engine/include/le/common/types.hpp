#pragma once
#include <cstdint>

namespace le {

// Prices are integers in 1/10000 dollar, exactly as ITCH sends them.
// $150.25 == 1'502'500. Never floating point: 0.1 + 0.2 != 0.3 there.
using Price = std::int32_t;
using Qty = std::uint32_t;
using OrderId = std::uint64_t;
using SymbolId = std::uint16_t;
using OwnerId = std::uint32_t;

inline constexpr Price kPennyTick = 100;             // one cent in price units
inline constexpr Price kMaxPrice = 2'000'000'000;    // ITCH maximum, fits int32
inline constexpr Qty kMaxOrderQty = 1'000'000;

enum class Side : std::uint8_t { Buy = 0, Sell = 1 };

constexpr Side opposite(Side s) noexcept { return s == Side::Buy ? Side::Sell : Side::Buy; }
constexpr unsigned index_of(Side s) noexcept { return static_cast<unsigned>(s); }

// Maps a price to a key where BIGGER IS ALWAYS BETTER, for both sides.
// Bids: highest price wins. Asks: lowest price wins, so negate.
// One ladder implementation then serves both sides with no side branches.
constexpr std::int32_t price_to_key(Side s, Price p) noexcept { return s == Side::Buy ? p : -p; }
constexpr Price key_to_price(Side s, std::int32_t k) noexcept { return s == Side::Buy ? k : -k; }

struct Bbo {  // best bid and offer
    Price bid = 0, ask = 0;
    std::uint64_t bid_qty = 0, ask_qty = 0;
    bool two_sided() const noexcept { return bid_qty != 0 && ask_qty != 0; }
    bool operator==(const Bbo&) const = default;
};

}  // namespace le
