#pragma once
// Our own binary order protocol, spoken over TCP. Fixed-size little-endian
// structs, so encoding is a memcpy (every CPU we target is little-endian).
// Each message starts with its type and its size.
//
// TCP is a stream of bytes, not of messages: one recv() may return half a
// message or five and a half. next_frame() below deals with that.
#include <type_traits>

#include "le/match/messages.hpp"
#include "le/net/socket.hpp"

namespace le::net {

enum class MsgType : std::uint8_t { New = 'N', Cancel = 'X', Replace = 'R', Exec = 'E' };

// --- client -> exchange. There is no owner field: the gateway fills it in from
// the connection, so a client cannot pretend to be somebody else. ---
struct NewMsg {
    MsgType type = MsgType::New;
    std::uint8_t len = 24;
    SymbolId symbol = 0;  // 0-based index = ITCH stock locate - 1
    Side side = Side::Buy;
    OrdType ord = OrdType::Limit;
    std::uint8_t reserved[2] = {};
    std::uint64_t token = 0;  // anything; comes back on the replies
    Qty qty = 0;
    Price price = 0;
};
struct CancelMsg {
    MsgType type = MsgType::Cancel;
    std::uint8_t len = 24;
    std::uint8_t reserved[6] = {};
    std::uint64_t token = 0;
    OrderId order_id = 0;
};
struct ReplaceMsg {
    MsgType type = MsgType::Replace;
    std::uint8_t len = 32;
    std::uint8_t reserved[6] = {};
    std::uint64_t token = 0;
    OrderId order_id = 0;
    Qty qty = 0;  // new REMAINING size
    Price price = 0;
};

// --- exchange -> client ---
enum class ExecKind : std::uint8_t { Accepted = 1, Rejected, Fill, Canceled, Replaced };

struct ExecReport {
    MsgType type = MsgType::Exec;
    std::uint8_t len = 48;
    ExecKind kind = ExecKind::Accepted;
    Reason reason = Reason::None;
    Side side = Side::Buy;
    std::uint8_t reserved = 0;
    SymbolId symbol = 0;
    std::uint64_t token = 0;  // 0 on a fill of a resting order: nobody asked for it just now
    OrderId order_id = 0;
    OrderId new_order_id = 0;  // Replaced only; same as order_id if priority was kept
    Price price = 0;           // Fill: trade price
    Qty last_qty = 0;          // Fill: traded. Canceled: removed. Accepted/Replaced: size
    Qty leaves = 0;            // still open
    std::uint32_t reserved2 = 0;
};
// The fields are ordered so that the compiler adds no hidden padding.
static_assert(sizeof(NewMsg) == 24 && sizeof(CancelMsg) == 24);
static_assert(sizeof(ReplaceMsg) == 32 && sizeof(ExecReport) == 48);
static_assert(std::is_trivially_copyable_v<ExecReport>);

// Refusals made by the exchange process rather than by the matching engine.
inline constexpr Reason kTooManyOrders{100};  // per-session open order limit
inline constexpr Reason kJournalFull{101};    // cannot record it, so will not do it

inline const char* reason_name(Reason r) noexcept {
    if (r == kTooManyOrders) return "TooManyOrders";
    if (r == kJournalFull) return "JournalFull";
    static constexpr const char* names[] = {
        "None",       "BadSymbol",   "BadQty",    "BadPrice", "BadType",     "UnknownOrder",
        "WouldCross", "NoLiquidity", "SelfTrade", "BookFull", "UserRequest", "IocRemainder",
        "BadDisplay", "AuctionOnly", "NotAllowed"};
    const auto i = static_cast<std::size_t>(r);
    return i < std::size(names) ? names[i] : "?";
}

constexpr std::size_t wire_size(std::uint8_t type) noexcept {
    switch (static_cast<MsgType>(type)) {
        case MsgType::New: return sizeof(NewMsg);
        case MsgType::Cancel: return sizeof(CancelMsg);
        case MsgType::Replace: return sizeof(ReplaceMsg);
        case MsgType::Exec: return sizeof(ExecReport);
    }
    return 0;
}

enum class Frame : std::uint8_t { Ready, NeedMore, Garbage };

// Is there a complete message at the front of `in`? After Garbage there is no
// way to find the next message start, so the only safe answer is to hang up.
LE_INLINE Frame next_frame(const ByteBuffer& in) noexcept {
    if (in.size() < 2) return Frame::NeedMore;
    const std::size_t want = wire_size(in.data()[0]);
    if (LE_UNLIKELY(want == 0 || in.data()[1] != want)) return Frame::Garbage;
    return in.size() < want ? Frame::NeedMore : Frame::Ready;
}

template <class T>
LE_INLINE T take_message(ByteBuffer& in) noexcept {
    T m;
    std::memcpy(&m, in.data(), sizeof m);
    in.consume(sizeof m);
    return m;
}

// Gateway side: wire message -> Command. Call only when next_frame() said Ready.
// False for a message a client has no business sending. Field values (side, qty,
// price...) are not checked here: the engine validates them and says why.
LE_INLINE bool take_command(ByteBuffer& in, Command& c) noexcept {
    c = Command{};
    switch (static_cast<MsgType>(in.data()[0])) {
        case MsgType::New: {
            const auto m = take_message<NewMsg>(in);
            c.type = CmdType::New;
            c.token = m.token;
            c.symbol = m.symbol;
            c.side = m.side;
            c.ord = m.ord;
            c.qty = m.qty;
            c.price = m.price;
            return true;
        }
        case MsgType::Cancel: {
            const auto m = take_message<CancelMsg>(in);
            c.type = CmdType::Cancel;
            c.token = m.token;
            c.order_id = m.order_id;
            return true;
        }
        case MsgType::Replace: {
            const auto m = take_message<ReplaceMsg>(in);
            c.type = CmdType::Replace;
            c.token = m.token;
            c.order_id = m.order_id;
            c.qty = m.qty;
            c.price = m.price;
            return true;
        }
        default: return false;
    }
}

// Client side of the protocol. Used by the trader, the load generator and tests.
class OrderClient {
public:
    OrderClient() = default;  // not connected
    explicit OrderClient(const Endpoint& exchange) : fd_(tcp_connect(exchange)) {}

    bool connected() const noexcept { return static_cast<bool>(fd_); }
    void close() noexcept { fd_.reset(); }

    bool send_new(std::uint64_t token, SymbolId symbol, Side side, OrdType ord, Qty qty,
                  Price price) noexcept {
        NewMsg m;
        m.token = token;
        m.symbol = symbol;
        m.side = side;
        m.ord = ord;
        m.qty = qty;
        m.price = price;
        return send(m);
    }
    bool send_cancel(std::uint64_t token, OrderId id) noexcept {
        CancelMsg m;
        m.token = token;
        m.order_id = id;
        return send(m);
    }
    bool send_replace(std::uint64_t token, OrderId id, Qty qty, Price price) noexcept {
        ReplaceMsg m;
        m.token = token;
        m.order_id = id;
        m.qty = qty;
        m.price = price;
        return send(m);
    }

    // Reads what has arrived and calls on_report(const ExecReport&) for each.
    // Returns true if anything came in. Check connected() afterwards.
    template <class F>
    bool poll(F&& on_report) {
        if (LE_UNLIKELY(!fd_)) return false;
        if (LE_UNLIKELY(out_.size() != 0) && !out_.drain_to(fd_)) return hang_up();
        std::size_t got = 0;
        const bool alive = in_.fill_from(fd_, got);
        if (got != 0) {
            Frame f;
            while ((f = next_frame(in_)) == Frame::Ready) {
                if (static_cast<MsgType>(in_.data()[0]) != MsgType::Exec) return hang_up();
                const auto r = take_message<ExecReport>(in_);
                on_report(r);
            }
            if (f == Frame::Garbage) return hang_up();
        }
        if (!alive) return hang_up();
        return got != 0;
    }

private:
    template <class T>
    LE_INLINE bool send(const T& m) noexcept {
        if (LE_UNLIKELY(!fd_)) return false;
        // Normally the queue is empty and the kernel takes the message at once.
        // If it does not, the rest waits here and poll() sends it later.
        if (LE_UNLIKELY(!out_.append(&m, sizeof m) || !out_.drain_to(fd_))) return hang_up();
        return true;
    }
    bool hang_up() noexcept {
        fd_.reset();
        return false;
    }

    Fd fd_;
    ByteBuffer in_{1 << 16};
    ByteBuffer out_{1 << 16};
};

}  // namespace le::net
