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

// Calls put(message, length) for every public message this event causes. Most
// events cause one or none; auction events cause two.
// The public feed shows only changes to RESTING orders, and only their visible
// shares. A Replaced becomes a delete here, and the new order appears with its
// own Rested event.
template <class Put>
LE_INLINE void encode_event(const Event& e, const std::vector<Stock8>& names,
                            std::uint64_t& match_no, Put&& put) {
    std::uint8_t m[itch::kMaxMessage];
    std::size_t len = 0;
    const SymbolId loc = locate_of(e.symbol);
    switch (e.type) {
        case EventType::Rested:
            len = itch::encode_add(m, loc, e.order_id, e.side, e.qty, names[e.symbol].data(),
                                   e.price, e.ts);
            break;
        case EventType::Replenished:  // a new order to everyone else: do not reveal the link
            len = itch::encode_add(m, loc, e.other_id, e.side, e.qty, names[e.symbol].data(),
                                   e.price, e.ts);
            break;
        case EventType::Trade:
            ++match_no;
            if (LE_LIKELY(!e.auction)) {  // only the maker was on the book
                len = itch::encode_execute(m, loc, e.order_id, e.qty, match_no, e.ts);
                break;
            }
            // Both orders were on the book. The same match number ties them together.
            len = itch::encode_execute_with_price(m, loc, e.order_id, e.qty, match_no, e.price,
                                                  e.ts);
            put(m, len);
            len = itch::encode_execute_with_price(m, loc, e.other_id, e.qty, match_no, e.price,
                                                  e.ts);
            break;
        case EventType::Canceled:
            if (e.on_book) len = itch::encode_delete(m, loc, e.order_id, e.ts);
            break;
        case EventType::Reduced:
            if (e.qty) len = itch::encode_cancel(m, loc, e.order_id, e.qty, e.ts);
            break;
        case EventType::Replaced: len = itch::encode_delete(m, loc, e.order_id, e.ts); break;
        case EventType::AuctionStarted:
            len = itch::encode_trading_action(m, loc, names[e.symbol].data(), 'Q', e.ts);
            break;
        case EventType::Uncrossed:  // sent even when nothing traded: it says the auction is over
            len = itch::encode_cross(m, loc, names[e.symbol].data(), e.qty, e.price, ++match_no,
                                     e.ts);
            put(m, len);
            len = itch::encode_trading_action(m, loc, names[e.symbol].data(), 'T', e.ts);
            break;
        default: break;
    }
    if (len) put(m, len);
}

}  // namespace le
