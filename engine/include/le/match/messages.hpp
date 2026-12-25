#pragma once
// Input (Command) and output (Event) of the matching engine. Both are plain
// fixed-size structs, so they can go through queues and journals by memcpy.
#include <type_traits>

#include "le/common/types.hpp"

namespace le {

enum class CmdType : std::uint8_t {
    New = 1,
    Cancel = 2,
    Replace = 3,
    // Market operator only (owner must be kOperator). Both use only `symbol`.
    StartAuction = 4,  // stop matching this stock and only collect orders
    Uncross = 5,       // trade at one price, then go back to normal matching
};
// Owner id of the exchange itself. The gateway never gives it to a client.
inline constexpr OwnerId kOperator = 0;
enum class OrdType : std::uint8_t {
    Limit = 0,     // match what you can, rest the remainder
    Ioc = 1,       // immediate-or-cancel: match, cancel the remainder
    Fok = 2,       // fill-or-kill: fill completely or do nothing
    PostOnly = 3,  // reject if it would trade immediately
    Market = 4,    // any price, never rests
};

struct Command {
    std::uint64_t token = 0;     // chosen by the client, echoed back
    OrderId order_id = 0;        // Cancel / Replace: the target
    std::uint64_t ts = 0;        // ns since midnight, stamped at the gateway
    OwnerId owner = 0;
    Qty qty = 0;                 // New: size. Replace: new REMAINING size
    Price price = 0;
    SymbolId symbol = 0;         // New only
    CmdType type = CmdType::New;
    Side side = Side::Buy;       // New only
    OrdType ord = OrdType::Limit;
    std::uint8_t reserved[3] = {};
    // New limit order: 0 < display < qty makes an iceberg that shows at most
    // `display` shares at a time. 0, or display >= qty: a plain order.
    Qty display = 0;
};
static_assert(sizeof(Command) == 48 && std::is_trivially_copyable_v<Command>);

enum class EventType : std::uint8_t {
    Accepted = 1,  // new order is valid; id assigned
    Rejected = 2,  // command refused; nothing changed
    Trade = 3,     // maker (resting) and taker (incoming) traded
    Rested = 4,    // order joined the book with `qty`
    Canceled = 5,  // `qty` shares cancelled; on_book says if it was resting
    // In-place size cut, priority kept. qty = cut from the VISIBLE part (an
    // iceberg loses hidden shares first, so this may be 0), leaves = all that is left.
    Reduced = 6,
    Replaced = 7,  // order_id left the book, reborn as other_id at the back
    // An iceberg's visible part was used up (Trade with leaves 0 came before).
    // The next part joins the back of the queue as other_id. qty = now visible,
    // leaves = visible + hidden.
    Replenished = 8,
    AuctionStarted = 9,
    // End of an auction. price and qty of all its trades together; both 0 when
    // nothing could trade. qty stops counting at 2^32 - 1.
    Uncrossed = 10,
};
// How to know when a resting order is finished: a Trade that leaves it 0 shares
// and no Replenished for it follows. Or keep a total per order: start from
// Rested.leaves, subtract each trade, and it is finished at 0.
enum class Reason : std::uint8_t {
    None = 0,
    BadSymbol, BadQty, BadPrice, BadType, UnknownOrder, WouldCross, NoLiquidity,
    SelfTrade, BookFull, UserRequest, IocRemainder,
    BadDisplay, AuctionOnly, NotAllowed,
};

struct Event {
    // In an auction trade both orders are resting: order_id is always the SELL
    // order and other_id the BUY order (same for owner and leaves).
    OrderId order_id = 0;        // Trade: the MAKER order
    OrderId other_id = 0;        // Trade: the TAKER order. Replaced, Replenished: the new id
    std::uint64_t token = 0;     // from the command that caused this event
    std::uint64_t ts = 0;        // copied from the command
    OwnerId owner = 0;           // Trade: maker's owner
    OwnerId other_owner = 0;     // Trade: taker's owner
    Price price = 0;
    Qty qty = 0;                 // Trade: traded. Canceled: removed, with hidden. Rested: visible
    Qty leaves = 0;              // Trade: maker's VISIBLE rest. Rested: visible + hidden
    Qty other_leaves = 0;        // Trade: taker's rest. In an auction: buyer's VISIBLE rest
    SymbolId symbol = 0;
    EventType type = EventType::Accepted;
    Side side = Side::Buy;       // side of order_id
    Reason reason = Reason::None;
    std::uint8_t on_book = 0;    // Canceled: was it resting?
    std::uint8_t auction = 0;    // Trade: 1 = part of an uncross
    std::uint8_t reserved = 0;
};
static_assert(sizeof(Event) == 64 && std::is_trivially_copyable_v<Event>);

// One command must not cause endless work: without a limit, one order that hits
// an iceberg of 1,000,000 shares shown 1 by 1 would produce 2,000,000 events.
inline constexpr Qty kMaxIcebergTips = 1000;
constexpr bool tip_too_small(Qty total, Qty display) noexcept {
    return total > std::uint64_t{display} * kMaxIcebergTips;
}

// Shared by the engine and the reference engine so both reject identically.
constexpr Reason validate_new(const Command& c, std::size_t n_symbols) noexcept {
    if (c.symbol >= n_symbols) return Reason::BadSymbol;
    if (c.ord > OrdType::Market || c.side > Side::Sell) return Reason::BadType;
    if (c.qty == 0 || c.qty > kMaxOrderQty) return Reason::BadQty;
    if (c.ord != OrdType::Market &&
        (c.price <= 0 || c.price > kMaxPrice || c.price % kPennyTick != 0))
        return Reason::BadPrice;
    if (c.display != 0 && (c.ord != OrdType::Limit || tip_too_small(c.qty, c.display)))
        return Reason::BadDisplay;
    return Reason::None;
}

constexpr Reason validate_operator(const Command& c, std::size_t n_symbols) noexcept {
    if (c.owner != kOperator) return Reason::NotAllowed;
    return c.symbol < n_symbols ? Reason::None : Reason::BadSymbol;
}

}  // namespace le
