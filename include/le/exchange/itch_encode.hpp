#pragma once
// Engine Event -> public ITCH message. Shared by the live exchange and the
// ITCH file generator.
#include <array>
#include <stdexcept>
#include <string>
#include <vector>

#include "le/itch/codec.hpp"
#include "le/match/messages.hpp"

namespace le {

using Stock8 = std::array<char, 8>;  // ticker, padded with spaces

inline Stock8 pad_ticker(const std::string& name) {
    if (name.empty() || name.size() > 8)
        throw std::invalid_argument("ticker must have 1 to 8 letters: '" + name + "'");
    Stock8 s;
    s.fill(' ');
    std::memcpy(s.data(), name.data(), name.size());
    return s;
}

// ITCH calls the stock number "locate". 0 means "no stock", so shift by one.
constexpr SymbolId locate_of(SymbolId symbol) noexcept { return static_cast<SymbolId>(symbol + 1); }

// Writes at most one message and returns its size, 0 if the event is private.
// The public feed shows only changes to RESTING orders. A Replaced becomes a
// delete here, and the new order appears with its own Rested event.
LE_INLINE std::size_t encode_event(std::uint8_t* out, const Event& e,
                                   const std::vector<Stock8>& names,
                                   std::uint64_t& match_no) noexcept {
    const SymbolId loc = locate_of(e.symbol);
    switch (e.type) {
        case EventType::Rested:
            return itch::encode_add(out, loc, e.order_id, e.side, e.qty, names[e.symbol].data(),
                                    e.price, e.ts);
        case EventType::Trade:
            return itch::encode_execute(out, loc, e.order_id, e.qty, ++match_no, e.ts);
        case EventType::Canceled:
            return e.on_book ? itch::encode_delete(out, loc, e.order_id, e.ts) : 0;
        case EventType::Reduced:
            return e.qty ? itch::encode_cancel(out, loc, e.order_id, e.qty, e.ts) : 0;
        case EventType::Replaced: return itch::encode_delete(out, loc, e.order_id, e.ts);
        default: return 0;
    }
}

}  // namespace le
