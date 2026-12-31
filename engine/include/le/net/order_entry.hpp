#pragma once
// Our own binary order protocol, spoken over TCP. Fixed-size little-endian
// structs, so encoding is a memcpy (every CPU we target is little-endian).
// Each message starts with its type and its size.
//
// A connection starts with Login. The exchange answers LoginAccepted, then one
// OrderStatus report per order the account still has in the book, then
// EndOfStatus. Orders may be sent right behind the Login without waiting: they
// are simply thrown away with the connection if the login is refused.
//
// Nothing here is encrypted. The secret crosses the network as clear text, so it
// only keeps honest programs apart. Anyone who can record the traffic can copy
// it. A real system would put TLS or a private line underneath.
//
// TCP is a stream of bytes, not of messages: one recv() may return half a
// message or five and a half. next_frame() below deals with that.
#include <array>
#include <cstddef>
#include <type_traits>

#include "le/common/clock.hpp"
#include "le/match/messages.hpp"
#include "le/net/socket.hpp"

namespace le::net {

enum class MsgType : std::uint8_t {
    Login = 'L', New = 'N', Cancel = 'X', Replace = 'R',
    StartAuction = 'B', Uncross = 'U',                     // market operator only
    LoginAccepted = 'A', LoginRejected = 'J', Exec = 'E',  // from the exchange
    Heartbeat = 'H',                                       // both directions
    ClusterLogin = 'C', ClusterLoginReply = 'c',           // instead of Login, see below
};

inline constexpr std::size_t kMinSecret = 16, kMaxSecret = 32;
// Used when an exchange without accounts file accepts everybody.
inline constexpr const char* kDemoSecret = "demo-secret-not-checked";
// A silent peer is hung up on after this many missed beats (exchange: timeout / 5).
inline constexpr std::uint32_t kMissedBeats = 5;

// --- client -> exchange. There is no owner field: the gateway fills it in from
// the login, so a client cannot pretend to be somebody else. ---
struct LoginMsg {
    MsgType type = MsgType::Login;
    std::uint8_t len = 40;
    std::uint8_t keep_orders = 0;  // 1 = my orders stay in the book when I disconnect
    std::uint8_t secret_len = 0;
    OwnerId account = 0;
    char secret[kMaxSecret] = {};  // unused bytes are 0
};
struct HeartbeatMsg {  // "still here", sent when there was nothing else to say
    MsgType type = MsgType::Heartbeat;
    std::uint8_t len = 8;
    std::uint8_t reserved[2] = {};
    std::uint32_t request = 0;  // cluster, to the client: agreed up to this request
};
// Cluster mode. The machine a client talks to can die at any moment, and then
// nobody knows which orders and which replies were lost on the way. So both
// directions are counted. The client numbers its requests 1, 2, 3... (`request` in
// the messages below), the exchange numbers its reports. After a reconnect each
// side says how far it got, and only the missing part is sent again. Without a
// cluster all these numbers are 0.
struct ClusterLoginMsg {
    MsgType type = MsgType::ClusterLogin;
    std::uint8_t len = 48;
    std::uint8_t keep_orders = 0;
    std::uint8_t secret_len = 0;
    OwnerId account = 0;
    char secret[kMaxSecret] = {};
    std::uint32_t last_report = 0;  // resume: the last report that arrived
    std::uint8_t resume = 0;  // 0 = a program that just started and knows nothing
    std::uint8_t reserved[3] = {};
};
struct OperatorMsg {
    MsgType type = MsgType::StartAuction;  // or Uncross
    std::uint8_t len = 24;
    std::uint8_t reserved[2] = {};
    std::uint32_t request = 0;
    std::uint64_t token = 0;
    char stock[8] = {};  // ticker padded with spaces: a person types this, not a program
};
struct NewMsg {
    MsgType type = MsgType::New;
    std::uint8_t len = 32;
    SymbolId symbol = 0;  // 0-based index = ITCH stock locate - 1
    Side side = Side::Buy;
    OrdType ord = OrdType::Limit;
    std::uint8_t reserved[2] = {};
    std::uint64_t token = 0;  // anything; comes back on the replies
    Qty qty = 0;
    Price price = 0;
    Qty display = 0;  // iceberg: show only this many shares at a time. 0 = show all
    std::uint32_t request = 0;
};
struct CancelMsg {
    MsgType type = MsgType::Cancel;
    std::uint8_t len = 24;
    std::uint8_t reserved[2] = {};
    std::uint32_t request = 0;
    std::uint64_t token = 0;
    OrderId order_id = 0;
};
struct ReplaceMsg {
    MsgType type = MsgType::Replace;
    std::uint8_t len = 32;
    std::uint8_t reserved[2] = {};
    std::uint32_t request = 0;
    std::uint64_t token = 0;
    OrderId order_id = 0;
    Qty qty = 0;  // new REMAINING size
    Price price = 0;
};

// --- exchange -> client ---
enum class LoginReject : std::uint8_t {
    None = 0,
    LoginRequired,   // the first message was something else
    BadCredentials,  // unknown account or wrong secret; we do not say which
    AlreadyLoggedIn, // one connection per account
    Full,            // no room for another account
    NotLeader,       // cluster: this copy only follows. `leader` says who leads, if known
    TooFarBehind,    // cluster: the missed reports are no longer kept. Log in afresh
    OtherLogin,      // Login sent to a cluster
};
inline const char* login_reject_name(LoginReject r) noexcept {
    static constexpr const char* names[] = {"none", "login required", "unknown account or wrong secret",
                                            "account is already logged in", "too many accounts",
                                            "this copy does not lead", "missed reports are gone",
                                            "this is a cluster, it needs a cluster login"};
    const auto i = static_cast<std::size_t>(r);
    return i < std::size(names) ? names[i] : "?";
}
struct LoginReply {
    MsgType type = MsgType::LoginAccepted;  // or LoginRejected, then the exchange hangs up
    std::uint8_t len = 16;
    LoginReject reason = LoginReject::None;
    std::uint8_t reserved = 0;
    OwnerId account = 0;
    std::uint32_t timeout_ms = 0;   // hear nothing for this long = the other side is dead
    std::uint32_t open_orders = 0;  // this many OrderStatus reports follow
};

inline constexpr std::uint8_t kUnknownLeader = 255;
struct ClusterLoginReply {
    MsgType type = MsgType::ClusterLoginReply;
    std::uint8_t len = 24;
    LoginReject reason = LoginReject::None;  // None = accepted
    std::uint8_t leader = kUnknownLeader;    // position in the member list
    OwnerId account = 0;
    std::uint32_t timeout_ms = 0;
    std::uint32_t open_orders = 0;   // after a fresh login this many OrderStatus reports follow
    std::uint32_t last_request = 0;  // agreed up to here: send again only what comes after
    std::uint32_t last_report = 0;   // the next numbered report is this one plus 1
};

enum class ExecKind : std::uint8_t {
    Accepted = 1, Rejected, Fill, Canceled, Replaced,
    OrderStatus,     // after login: an order you still have in the book
    EndOfStatus,     // that was all of them
    AuctionStarted,  // to the operator
    Uncrossed,       // to the operator: price and last_qty of the auction
};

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
    Qty leaves = 0;            // still open, including the hidden part of an iceberg
    std::uint32_t number = 0;  // cluster: n-th report of this account. 0 on order status
};
// The fields are ordered so that the compiler adds no hidden padding.
static_assert(sizeof(LoginMsg) == 40 && sizeof(LoginReply) == 16 && sizeof(HeartbeatMsg) == 8);
static_assert(sizeof(OperatorMsg) == 24 && sizeof(NewMsg) == 32 && sizeof(CancelMsg) == 24);
static_assert(sizeof(ReplaceMsg) == 32 && sizeof(ExecReport) == 48);
static_assert(sizeof(ClusterLoginMsg) == 48 && sizeof(ClusterLoginReply) == 24);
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
        case MsgType::Login: return sizeof(LoginMsg);
        case MsgType::LoginAccepted:
        case MsgType::LoginRejected: return sizeof(LoginReply);
        case MsgType::Heartbeat: return sizeof(HeartbeatMsg);
        case MsgType::StartAuction:
        case MsgType::Uncross: return sizeof(OperatorMsg);
        case MsgType::New: return sizeof(NewMsg);
        case MsgType::Cancel: return sizeof(CancelMsg);
        case MsgType::Replace: return sizeof(ReplaceMsg);
        case MsgType::Exec: return sizeof(ExecReport);
        case MsgType::ClusterLogin: return sizeof(ClusterLoginMsg);
        case MsgType::ClusterLoginReply: return sizeof(ClusterLoginReply);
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
// False for a message that is not an order. Field values (side, qty,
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
            c.display = m.display;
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

// The client's number of the complete request at the front of `in`. Cluster only.
inline std::uint32_t request_number(const ByteBuffer& in) noexcept {
    const bool is_new = static_cast<MsgType>(in.data()[0]) == MsgType::New;
    static_assert(offsetof(CancelMsg, request) == offsetof(ReplaceMsg, request) &&
                  offsetof(CancelMsg, request) == offsetof(OperatorMsg, request));
    std::uint32_t n;
    std::memcpy(&n, in.data() + (is_new ? offsetof(NewMsg, request) : offsetof(CancelMsg, request)),
                sizeof n);
    return n;
}

struct Credentials {
    OwnerId account = 0;
    std::string secret = kDemoSecret;
    bool keep_orders = false;
};

// Client side of the protocol. Used by the trader, the tools and tests.
class OrderClient {
public:
    using Address = Endpoint;
    OrderClient() = default;  // not connected
    // Connects and sends the login. The answer comes in through poll().
    OrderClient(const Endpoint& exchange, const Credentials& who)
        : fd_(tcp_connect(exchange)), beat_ticks_(to_ticks(1e9)), beat_at_(ticks()) {
        if (who.secret.size() < kMinSecret || who.secret.size() > kMaxSecret)
            throw std::invalid_argument("a secret must have 16 to 32 characters");
        LoginMsg m;
        m.account = who.account;
        m.keep_orders = who.keep_orders;
        m.secret_len = static_cast<std::uint8_t>(who.secret.size());
        std::memcpy(m.secret, who.secret.data(), who.secret.size());
        send(m);
    }

    bool connected() const noexcept { return static_cast<bool>(fd_); }
    bool logged_in() const noexcept { return logged_in_; }
    // Logged in and told about every order left from before.
    bool ready() const noexcept { return ready_ && connected(); }
    LoginReject login_reject() const noexcept { return reject_; }
    // For humans: why is this client not connected?
    const char* why_disconnected() const noexcept {
        return reject_ != LoginReject::None ? login_reject_name(reject_)
               : silent_                    ? "the exchange went silent"
                                            : "connection lost";
    }
    void close() noexcept { fd_.reset(); }

    // `display` below `qty` makes an iceberg.
    bool send_new(std::uint64_t token, SymbolId symbol, Side side, OrdType ord, Qty qty,
                  Price price, Qty display = 0) noexcept {
        NewMsg m;
        m.token = token;
        m.symbol = symbol;
        m.side = side;
        m.ord = ord;
        m.qty = qty;
        m.price = price;
        m.display = display;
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
    // `what` = StartAuction or Uncross. Only the operator account may do this.
    bool send_operator(MsgType what, std::uint64_t token, const std::array<char, 8>& stock) noexcept {
        OperatorMsg m;
        m.type = what;
        m.token = token;
        std::memcpy(m.stock, stock.data(), 8);
        return send(m);
    }

    // Reads what has arrived and calls on_report(const ExecReport&) for each.
    // Returns true if anything came in. Check connected() afterwards.
    // Must be called often: it also sends and checks the heartbeats.
    template <class F>
    bool poll(F&& on_report) {
        if (LE_UNLIKELY(!fd_)) return false;
        if (LE_UNLIKELY(ticks() - beat_at_ > beat_ticks_) && !beat()) return false;
        if (LE_UNLIKELY(out_.size() != 0) && !out_.drain_to(fd_)) return hang_up();
        std::size_t got = 0;
        const bool alive = in_.fill_from(fd_, got);
        if (got != 0) {
            heard_ = true;
            Frame f;
            while ((f = next_frame(in_)) == Frame::Ready) {
                if (LE_UNLIKELY(static_cast<MsgType>(in_.data()[0]) != MsgType::Exec)) {
                    if (!on_control()) return hang_up();
                    continue;
                }
                const auto r = take_message<ExecReport>(in_);
                if (LE_UNLIKELY(r.kind == ExecKind::EndOfStatus)) ready_ = true;
                on_report(r);
            }
            if (f == Frame::Garbage) return hang_up();
        }
        if (!alive) return hang_up();
        return got != 0;
    }

private:
    static std::uint64_t to_ticks(double ns) {
        return static_cast<std::uint64_t>(ns / ns_per_tick());
    }
    template <class T>
    LE_INLINE bool send(const T& m) noexcept {
        if (LE_UNLIKELY(!fd_)) return false;
        // Normally the queue is empty and the kernel takes the message at once.
        // If it does not, the rest waits here and poll() sends it later.
        if (LE_UNLIKELY(!out_.append(&m, sizeof m) || !out_.drain_to(fd_))) return hang_up();
        sent_ = true;
        return true;
    }
    // Once per beat. Counting beats instead of comparing times costs nothing on
    // the order path, and a client that was itself paused for a minute does not
    // wrongly blame the exchange: it wakes up to ONE missed beat, not to sixty.
    LE_COLD bool beat() noexcept {
        beat_at_ = ticks();
        if (!sent_ && !send(HeartbeatMsg{})) return false;
        sent_ = false;
        missed_ = heard_ ? 0 : missed_ + 1;
        heard_ = false;
        silent_ = missed_ >= kMissedBeats;
        return silent_ ? hang_up() : true;
    }
    LE_COLD bool on_control() {
        switch (static_cast<MsgType>(in_.data()[0])) {
            case MsgType::Heartbeat: (void)take_message<HeartbeatMsg>(in_); return true;
            case MsgType::LoginAccepted: {
                const auto r = take_message<LoginReply>(in_);
                logged_in_ = true;
                if (r.timeout_ms != 0) beat_ticks_ = to_ticks(r.timeout_ms * 1e6 / kMissedBeats);
                return true;
            }
            case MsgType::LoginRejected: reject_ = take_message<LoginReply>(in_).reason; return false;
            default: return false;
        }
    }
    bool hang_up() noexcept {
        fd_.reset();
        return false;
    }

    Fd fd_;
    ByteBuffer in_{1 << 16};
    ByteBuffer out_{1 << 16};
    std::uint64_t beat_ticks_ = 0, beat_at_ = 0;
    std::uint32_t missed_ = 0;
    bool sent_ = false, heard_ = false, silent_ = false;
    bool logged_in_ = false, ready_ = false;
    LoginReject reject_ = LoginReject::None;
};

}  // namespace le::net
