#pragma once
// Nasdaq TotalView-ITCH 5.0: decoding and encoding of the order-book messages.
// Layout: byte 0 type, 1-2 stock locate, 3-4 tracking, 5-10 timestamp, then
// the body. All integers are big-endian.
#include <bit>
#include <cstring>

#include "le/common/types.hpp"
#include "le/common/platform.hpp"

namespace le::itch {

static_assert(std::endian::native == std::endian::little);

// memcpy + bswap compiles to a single `movbe`/`rev`. Casting the pointer to
// uint32_t* instead would be undefined behaviour (alignment and aliasing).
template <class T>
LE_INLINE T load_be(const std::uint8_t* p) noexcept {
    T v;
    std::memcpy(&v, p, sizeof v);
    if constexpr (sizeof(T) == 2) return static_cast<T>(__builtin_bswap16(v));
    else if constexpr (sizeof(T) == 4) return static_cast<T>(__builtin_bswap32(v));
    else return static_cast<T>(__builtin_bswap64(v));
}
template <class T>
LE_INLINE void store_be(std::uint8_t* p, T v) noexcept {
    if constexpr (sizeof(T) == 2) v = static_cast<T>(__builtin_bswap16(v));
    else if constexpr (sizeof(T) == 4) v = static_cast<T>(__builtin_bswap32(v));
    else v = static_cast<T>(__builtin_bswap64(v));
    std::memcpy(p, &v, sizeof v);
}
LE_INLINE std::uint64_t load_be48(const std::uint8_t* p) noexcept {
    return (static_cast<std::uint64_t>(load_be<std::uint16_t>(p)) << 32) |
           load_be<std::uint32_t>(p + 2);
}
LE_INLINE void store_be48(std::uint8_t* p, std::uint64_t v) noexcept {
    store_be<std::uint16_t>(p, static_cast<std::uint16_t>(v >> 32));
    store_be<std::uint32_t>(p + 2, static_cast<std::uint32_t>(v));
}

inline constexpr std::size_t kMaxMessage = 50;

// Exact wire size per message type, 0 = unknown type.
constexpr std::size_t message_size(std::uint8_t type) noexcept {
    switch (type) {
        case 'S': return 12;  // system event
        case 'R': return 39;  // stock directory
        case 'H': return 25;  // trading action
        case 'Y': return 20;  // Reg SHO
        case 'L': return 26;  // market participant position
        case 'V': return 35;  // MWCB decline level
        case 'W': return 12;  // MWCB status
        case 'K': return 28;  // IPO quoting
        case 'J': return 35;  // LULD auction collar
        case 'h': return 21;  // operational halt
        case 'A': return 36;  // add order
        case 'F': return 40;  // add order with participant id
        case 'E': return 31;  // order executed
        case 'C': return 36;  // order executed with price
        case 'X': return 23;  // order cancel (partial)
        case 'D': return 19;  // order delete
        case 'U': return 35;  // order replace
        case 'P': return 44;  // trade (hidden order)
        case 'Q': return 40;  // cross trade
        case 'B': return 19;  // broken trade
        case 'I': return 50;  // net order imbalance
        case 'N': return 20;  // retail price improvement
        case 'O': return 48;  // direct listing price discovery
        default: return 0;
    }
}

enum class ParseResult : std::uint8_t { Ok, UnknownType, BadLength, BadField };

// Handler must provide:
//   on_system(char event_code, u64 ts)
//   on_trading_action(SymbolId, char state, u64 ts)     // 'T' trading, 'Q' quotes only,
//                                                       // 'H' halted, 'P' paused
//   on_directory(SymbolId, const char* stock8)          // space padded, 8 bytes
//   on_add(SymbolId, OrderId, Side, Qty, Price, u64 ts)
//   on_execute(OrderId, Qty, u64 ts)                    // 'E', and 'C' (see below)
//   on_cancel(OrderId, Qty, u64 ts)                     // 'X'
//   on_delete(OrderId, u64 ts)
//   on_replace(OrderId old_id, OrderId new_id, Qty, Price, u64 ts)
// Handler may also provide any of these. Without them nothing changes and
// nothing is paid: the check happens while compiling.
//   on_execute_at(OrderId, Qty, Price, bool printable, u64 match_no, u64 ts)
//       'C': traded at another price than the order's own. Called INSTEAD of
//       on_execute. printable false: a cross message already counts these shares.
//   on_trade(SymbolId, Side, Qty, Price, u64 match_no, u64 ts)
//       'P': traded against a hidden order. The visible book does not change.
//   on_cross(SymbolId, u64 qty, Price, char cross_type, u64 match_no, u64 ts)
//       'Q': total of one auction. qty may be 0. cross_type 'O' opening,
//       'C' closing, 'H' reopening after a halt.
// Other valid types are checked for length and skipped.
template <class H>
concept WantsExecuteAt = requires(H& h, OrderId id, Qty q, Price p, bool b, std::uint64_t u) {
    h.on_execute_at(id, q, p, b, u, u);
};
template <class H>
concept WantsTrade = requires(H& h, SymbolId s, Side side, Qty q, Price p, std::uint64_t u) {
    h.on_trade(s, side, q, p, u, u);
};
template <class H>
concept WantsCross = requires(H& h, SymbolId s, std::uint64_t u, Price p, char c) {
    h.on_cross(s, u, p, c, u, u);
};

template <class Handler>
LE_INLINE ParseResult parse(const std::uint8_t* p, std::size_t len, Handler& h) {
    if (LE_UNLIKELY(len == 0)) return ParseResult::BadLength;
    const std::size_t want = message_size(p[0]);
    if (LE_UNLIKELY(want == 0)) return ParseResult::UnknownType;
    if (LE_UNLIKELY(len != want)) return ParseResult::BadLength;
    const auto locate = load_be<std::uint16_t>(p + 1);
    const std::uint64_t ts = load_be48(p + 5);
    switch (p[0]) {
        case 'A':
        case 'F': {
            const std::uint8_t s = p[19];
            const auto price = load_be<std::uint32_t>(p + 32);
            const auto qty = load_be<std::uint32_t>(p + 20);
            if (LE_UNLIKELY((s != 'B' && s != 'S') || price == 0 ||
                            price > static_cast<std::uint32_t>(kMaxPrice) || qty == 0))
                return ParseResult::BadField;
            h.on_add(locate, load_be<std::uint64_t>(p + 11), s == 'B' ? Side::Buy : Side::Sell,
                     qty, static_cast<Price>(price), ts);
            break;
        }
        case 'C':
            if constexpr (WantsExecuteAt<Handler>) {
                const auto price = load_be<std::uint32_t>(p + 32);
                if (LE_UNLIKELY(price > static_cast<std::uint32_t>(kMaxPrice)))
                    return ParseResult::BadField;
                h.on_execute_at(load_be<std::uint64_t>(p + 11), load_be<std::uint32_t>(p + 19),
                                static_cast<Price>(price), p[31] != 'N',
                                load_be<std::uint64_t>(p + 23), ts);
                break;
            }
            [[fallthrough]];
        case 'E':
            h.on_execute(load_be<std::uint64_t>(p + 11), load_be<std::uint32_t>(p + 19), ts);
            break;
        case 'P':
            if constexpr (WantsTrade<Handler>) {
                const std::uint8_t s = p[19];
                const auto price = load_be<std::uint32_t>(p + 32);
                if (LE_UNLIKELY((s != 'B' && s != 'S') ||
                                price > static_cast<std::uint32_t>(kMaxPrice)))
                    return ParseResult::BadField;
                h.on_trade(locate, s == 'B' ? Side::Buy : Side::Sell,
                           load_be<std::uint32_t>(p + 20), static_cast<Price>(price),
                           load_be<std::uint64_t>(p + 36), ts);
            }
            break;
        case 'Q':
            if constexpr (WantsCross<Handler>) {
                const auto price = load_be<std::uint32_t>(p + 27);
                if (LE_UNLIKELY(price > static_cast<std::uint32_t>(kMaxPrice)))
                    return ParseResult::BadField;
                h.on_cross(locate, load_be<std::uint64_t>(p + 11), static_cast<Price>(price),
                           static_cast<char>(p[39]), load_be<std::uint64_t>(p + 31), ts);
            }
            break;
        case 'X':
            h.on_cancel(load_be<std::uint64_t>(p + 11), load_be<std::uint32_t>(p + 19), ts);
            break;
        case 'D': h.on_delete(load_be<std::uint64_t>(p + 11), ts); break;
        case 'U': {
            const auto qty = load_be<std::uint32_t>(p + 27);
            const auto price = load_be<std::uint32_t>(p + 31);
            if (LE_UNLIKELY(price == 0 || price > static_cast<std::uint32_t>(kMaxPrice) ||
                            qty == 0))
                return ParseResult::BadField;
            h.on_replace(load_be<std::uint64_t>(p + 11), load_be<std::uint64_t>(p + 19), qty,
                         static_cast<Price>(price), ts);
            break;
        }
        case 'R': h.on_directory(locate, reinterpret_cast<const char*>(p + 11)); break;
        case 'S': h.on_system(static_cast<char>(p[11]), ts); break;
        case 'H': h.on_trading_action(locate, static_cast<char>(p[19]), ts); break;
        default: break;
    }
    return ParseResult::Ok;
}

// The order id a message refers to, or 0. Used to prefetch ahead of parsing.
LE_INLINE OrderId peek_order_id(const std::uint8_t* p, std::size_t len) noexcept {
    if (len < 19) return 0;
    switch (p[0]) {
        case 'A': case 'F': case 'E': case 'C': case 'X': case 'D': case 'U':
            return load_be<std::uint64_t>(p + 11);
        default: return 0;
    }
}

// --- encoders: write one message to `p` (>= kMaxMessage bytes), return size ---

LE_INLINE void put_header(std::uint8_t* p, char type, SymbolId locate, std::uint64_t ts) noexcept {
    p[0] = static_cast<std::uint8_t>(type);
    store_be<std::uint16_t>(p + 1, locate);
    store_be<std::uint16_t>(p + 3, 0);
    store_be48(p + 5, ts);
}
inline std::size_t encode_system(std::uint8_t* p, char code, std::uint64_t ts) noexcept {
    put_header(p, 'S', 0, ts);
    p[11] = static_cast<std::uint8_t>(code);
    return 12;
}
inline std::size_t encode_directory(std::uint8_t* p, SymbolId loc, const char* stock8,
                                    std::uint64_t ts) noexcept {
    std::memset(p, ' ', 39);
    put_header(p, 'R', loc, ts);
    std::memcpy(p + 11, stock8, 8);
    store_be<std::uint32_t>(p + 21, 100);  // round lot size
    store_be<std::uint32_t>(p + 34, 0);    // ETP leverage factor
    return 39;
}
LE_INLINE std::size_t encode_add(std::uint8_t* p, SymbolId loc, OrderId id, Side side, Qty qty,
                                 const char* stock8, Price price, std::uint64_t ts) noexcept {
    put_header(p, 'A', loc, ts);
    store_be<std::uint64_t>(p + 11, id);
    p[19] = side == Side::Buy ? 'B' : 'S';
    store_be<std::uint32_t>(p + 20, qty);
    std::memcpy(p + 24, stock8, 8);
    store_be<std::uint32_t>(p + 32, static_cast<std::uint32_t>(price));
    return 36;
}
LE_INLINE std::size_t encode_execute(std::uint8_t* p, SymbolId loc, OrderId id, Qty qty,
                                     std::uint64_t match_no, std::uint64_t ts) noexcept {
    put_header(p, 'E', loc, ts);
    store_be<std::uint64_t>(p + 11, id);
    store_be<std::uint32_t>(p + 19, qty);
    store_be<std::uint64_t>(p + 23, match_no);
    return 31;
}
// Traded at another price than the order's own, as in an auction. Not
// "printable": the volume is counted once, by the cross message.
inline std::size_t encode_execute_with_price(std::uint8_t* p, SymbolId loc, OrderId id, Qty qty,
                                             std::uint64_t match_no, Price price,
                                             std::uint64_t ts) noexcept {
    encode_execute(p, loc, id, qty, match_no, ts);
    p[0] = 'C';
    p[31] = 'N';
    store_be<std::uint32_t>(p + 32, static_cast<std::uint32_t>(price));
    return 36;
}
LE_INLINE std::size_t encode_cancel(std::uint8_t* p, SymbolId loc, OrderId id, Qty qty,
                                    std::uint64_t ts) noexcept {
    put_header(p, 'X', loc, ts);
    store_be<std::uint64_t>(p + 11, id);
    store_be<std::uint32_t>(p + 19, qty);
    return 23;
}
LE_INLINE std::size_t encode_delete(std::uint8_t* p, SymbolId loc, OrderId id,
                                    std::uint64_t ts) noexcept {
    put_header(p, 'D', loc, ts);
    store_be<std::uint64_t>(p + 11, id);
    return 19;
}
LE_INLINE std::size_t encode_replace(std::uint8_t* p, SymbolId loc, OrderId old_id, OrderId new_id,
                                     Qty qty, Price price, std::uint64_t ts) noexcept {
    put_header(p, 'U', loc, ts);
    store_be<std::uint64_t>(p + 11, old_id);
    store_be<std::uint64_t>(p + 19, new_id);
    store_be<std::uint32_t>(p + 27, qty);
    store_be<std::uint32_t>(p + 31, static_cast<std::uint32_t>(price));
    return 35;
}

inline std::size_t encode_trading_action(std::uint8_t* p, SymbolId loc, const char* stock8,
                                         char state, std::uint64_t ts) noexcept {
    std::memset(p, ' ', 25);  // reserved byte and reason stay blank
    put_header(p, 'H', loc, ts);
    std::memcpy(p + 11, stock8, 8);
    p[19] = static_cast<std::uint8_t>(state);
    return 25;
}
// Total of one auction. Type 'H' = the cross that reopens a halted or paused stock.
inline std::size_t encode_cross(std::uint8_t* p, SymbolId loc, const char* stock8,
                                std::uint64_t qty, Price price, std::uint64_t match_no,
                                std::uint64_t ts) noexcept {
    put_header(p, 'Q', loc, ts);
    store_be<std::uint64_t>(p + 11, qty);
    std::memcpy(p + 19, stock8, 8);
    store_be<std::uint32_t>(p + 27, static_cast<std::uint32_t>(price));
    store_be<std::uint64_t>(p + 31, match_no);
    p[39] = 'H';
    return 40;
}

}  // namespace le::itch
