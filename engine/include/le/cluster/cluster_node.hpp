#pragma once
// One copy of a cluster exchange, complete except for the outside world: Raft, the
// shared state, and the clients' sessions. Bytes come in and go out through
// buffers, time comes in as a parameter, messages leave through `Io`. The program
// (cluster_exchange.hpp) adds sockets. The simulation (sim.hpp) adds a fake network.
//
//   client request --> Raft list --> majority has it --> matched --> reply, feed
//
// Agree first, then match. The other order would be faster by one round trip, but
// if the leader died in between, trades that people saw would have to be undone.
//
//   Io   send(message, entries)   to another copy, may get lost
//        wall()                   this machine's clock: {ms since 1970, ns since midnight}
#include <array>

#include "le/cluster/replica.hpp"
#include "le/common/token_bucket.hpp"
#include "le/raft/node.hpp"

namespace le::cluster {

struct WallClock {
    std::uint64_t ms = 0, ns_of_day = 0;
};

struct NodeConfig {
    raft::Config raft;
    ReplicaConfig shared;
    double messages_per_second = 200'000;  // per connection; 0 = no limit
    std::uint32_t message_burst = 20'000;
    std::uint32_t session_timeout_ms = 5'000;
    std::size_t session_output_bytes = 1 << 20;
    // After a takeover everybody is disconnected at once, and that is not the
    // clients' fault. Whoever is not back after this loses its orders, unless it
    // asked to keep them.
    std::uint32_t return_ms = 5'000;
};

template <class Log, class Io, raft::Bug kBug = raft::Bug::None>
class ClusterNode {
public:
    static constexpr int kMaxSeats = 16;
    struct Stats {
        std::uint64_t requests = 0, repeated = 0, reports = 0, resent_reports = 0;
        std::uint64_t logins = 0, refused_logins = 0, timeouts = 0;
        std::uint64_t slow_consumers = 0, protocol_errors = 0;
        std::uint64_t times_leader = 0;
    };

    ClusterNode(const NodeConfig& cfg, Log& log, Io& io, raft::Time now)
        : cfg_(cfg), log_(log), io_(io), raft_(cfg.raft, log, *this, now), replica_(cfg.shared, *this) {
        cluster_ = cfg.shared.fingerprint(cfg.raft.nodes);
        beat_ns_ = std::uint64_t{cfg.session_timeout_ms} * 1'000'000 / net::kMissedBeats;
        next_beat_ = now + beat_ns_;
    }
    ClusterNode(const ClusterNode&) = delete;
    ClusterNode& operator=(const ClusterNode&) = delete;

    // ---------------- called by the program ----------------

    // False = from a cluster with other settings, or damaged.
    bool on_peer(const raft::Message& m, const raft::Entry* entries, raft::Time now) {
        if (LE_UNLIKELY(m.cluster != cluster_)) return false;
        for (std::uint32_t i = 0; i < m.count; ++i)
            if (LE_UNLIKELY(!entries[i].good(m.index + 1 + i))) return false;
        raft_.on_message(m, entries, now);
        return true;
    }

    // A new client. Returns its seat, or -1 if there is none.
    int connect() {
        for (int i = 0; i < kMaxSeats; ++i) {
            Seat& s = seats_[static_cast<std::size_t>(i)];
            if (s.state != State::Free) continue;
            s.in.clear();
            s.out = net::ByteBuffer(256);  // room for a refusal. More after the login
            s.missed_beats = 0;
            s.heard = s.sent = false;
            s.state = State::Login;
            return i;
        }
        return -1;
    }
    net::ByteBuffer& input(int seat) noexcept { return at(seat).in; }
    net::ByteBuffer& output(int seat) noexcept { return at(seat).out; }
    void heard(int seat) noexcept { at(seat).heard = true; }
    // The program should send what is in output() and then call disconnected().
    bool wants_close(int seat) const noexcept { return seats_[static_cast<std::size_t>(seat)].state == State::Closing; }
    // The connection is gone, whoever ended it.
    void disconnected(int seat) {
        Seat& s = at(seat);
        leave(s);
        s.state = State::Free;
        s.in.clear();
        s.out = net::ByteBuffer(0);
    }

    // One turn, after everything that has arrived was handed over.
    void step(raft::Time now) {
        raft_.tick(now);
        watch_leadership(now);
        for (Seat& s : seats_)
            if (s.state != State::Free && s.state != State::Closing) serve(s, now);
        raft_.flush();
        watch_leadership(now);
        apply_agreed();
        if (LE_UNLIKELY(leading_ && !return_checked_ && ready() && now >= return_until_)) cancel_absent();
        if (LE_UNLIKELY(now >= next_beat_)) beat(now);
    }

    // Leader: market data that nobody has sent yet. put(sequence, bytes, length)
    template <class F>
    void take_feed(F&& put) {
        if (!feed_open()) return;
        for (; feed_next_ < replica_.history().next(); ++feed_next_) {
            const auto& m = replica_.history()[feed_next_];
            put(feed_next_, m.data, std::size_t{m.len});
        }
    }
    bool feed_open() const noexcept { return leading_ && feed_open_; }
    bool feed_waiting() const noexcept { return feed_open() && feed_next_ != replica_.history().next(); }
    std::uint64_t feed_next() const noexcept { return feed_next_; }

    // Agreed entries that are still to be applied: do not sleep now.
    bool behind() const noexcept { return replica_.applied() < raft_.commit(); }
    bool leading() const noexcept { return leading_; }
    // Leading, and everything that earlier leaders agreed on is applied here.
    bool ready() const noexcept { return leading_ && replica_.applied() >= raft_.term_start(); }
    const raft::Node<Log, ClusterNode, kBug>& raft() const noexcept { return raft_; }
    const Replica<ClusterNode, kBug>& replica() const noexcept { return replica_; }
    Replica<ClusterNode, kBug>& replica() noexcept { return replica_; }
    const Stats& stats() const noexcept { return stats_; }
    std::uint64_t cluster() const noexcept { return cluster_; }

    // ---------------- called by Raft and Replica ----------------

    void send(raft::Message m, const raft::Entry* entries) {
        m.cluster = cluster_;
        io_.send(m, entries);
    }
    Command first_command() {
        const WallClock w = io_.wall();
        Command c;
        c.type = kNoteNewLeader;
        c.token = w.ms;
        c.ts = w.ns_of_day;
        return c;
    }
    LE_INLINE void on_report(Account& a, const net::ExecReport& r) {
        if (LE_LIKELY(a.seat >= 0)) send_report(at(a.seat), r);
    }

private:
    // Closing: nothing more is read, the program sends the rest and hangs up.
    enum class State : std::uint8_t { Free, Login, Waiting, Open, Closing };
    struct Seat {
        State state = State::Free;
        bool heard = false, sent = false;  // since the last beat
        std::uint32_t missed_beats = 0;
        Account* account = nullptr;
        net::ByteBuffer in{1 << 14};
        net::ByteBuffer out{0};
        TokenBucket rate;
        net::ClusterLoginMsg login;
    };
    static constexpr std::uint32_t kRequestsPerTurn = 256;
    static constexpr std::uint32_t kEntriesPerTurn = 4096;  // well below a millisecond
    static constexpr std::uint64_t kRepeatFeed = 256;

    Seat& at(int seat) noexcept { return seats_[static_cast<std::size_t>(seat)]; }

    void apply_agreed() {
        if (kBug == raft::Bug::LocalClock) replica_.set_wrong_clock(io_.wall().ms);
        const raft::Index end =
            kBug == raft::Bug::AnswerBeforeAgreed && leading_ ? log_.last() : raft_.commit();
        // A copy that comes back has a whole day to catch up with. In one go that takes
        // seconds, and a leader that is silent for so long gets replaced.
        for (std::uint32_t n = 0; n < kEntriesPerTurn && replica_.applied() < end; ++n)
            replica_.apply(log_.at(replica_.applied() + 1));
        if (LE_UNLIKELY(leading_ && !feed_open_ && ready())) open_feed();
    }
    // What was agreed under earlier leaders is applied now. They have sent most of it. We
    // repeat only the end. A receiver that misses more sees it in the numbers and asks.
    LE_COLD void open_feed() {
        feed_open_ = true;
        const std::uint64_t next = replica_.history().next();
        const std::uint64_t repeat = std::min<std::uint64_t>(next - replica_.history().oldest(), kRepeatFeed);
        feed_next_ = std::max(feed_next_, next - repeat);
    }

    LE_INLINE void watch_leadership(raft::Time now) {
        if (LE_LIKELY(raft_.leading() == leading_ && (!leading_ || raft_.term() == lead_term_))) return;
        change_leadership(now);
    }
    LE_COLD void change_leadership(raft::Time now) {
        leading_ = false;  // while seats close: this is a takeover, nobody hung up on us
        // What an earlier leadership of ours put into the list may never be agreed.
        creating_ = 0;
        for (const auto& a : replica_.accounts()) a->last_entry = 0;
        for (Seat& s : seats_)
            if (s.state == State::Waiting || s.state == State::Open) close(s);
        leading_ = raft_.leading();
        lead_term_ = raft_.term();
        if (!leading_) return;
        ++stats_.times_leader;
        return_checked_ = false;
        return_until_ = now + std::uint64_t{cfg_.return_ms} * 1'000'000;
        feed_open_ = false;
        feed_next_ = replica_.history().next();
    }

    // ---------------- clients ----------------

    // Tells the exchange that nobody is watching the account's orders any more.
    void leave(Seat& s) {
        Account* a = s.account;
        s.account = nullptr;
        if (a == nullptr) return;
        a->seat = -1;
        if (!leading_ || a->keep_orders) return;
        // Behind all its requests in the list, so it catches those on their way too.
        if (a->open.count != 0 || a->last_entry > replica_.applied()) add_note(*a, kNoteCancelAll, 0);
    }
    void close(Seat& s) {
        leave(s);
        s.state = State::Closing;
    }
    bool add_note(Account& a, CmdType type, Qty qty) {
        Command c;
        c.type = type;
        c.owner = a.owner;
        c.qty = qty;
        c.ts = io_.wall().ns_of_day;
        const raft::Index i = raft_.propose(c, 0);
        if (i != 0) a.last_entry = i;
        return i != 0;
    }
    LE_COLD void cancel_absent() {
        return_checked_ = true;
        for (const auto& a : replica_.accounts())
            if (a->seat < 0 && !a->keep_orders && a->open.count != 0) add_note(*a, kNoteCancelAll, 0);
    }

    LE_INLINE void serve(Seat& s, raft::Time now) {
        if (LE_UNLIKELY(s.state == State::Login)) read_login(s);
        if (LE_UNLIKELY(s.state == State::Waiting)) open_seat(s);
        if (LE_LIKELY(s.state == State::Open && s.in.size() != 0)) decode(s, now);
    }
    LE_COLD void refuse_login(Seat& s, net::LoginReject why) {
        ++stats_.refused_logins;
        net::ClusterLoginReply r;
        r.account = s.login.account;
        r.reason = why;
        if (raft_.leader() != raft::kNobody) r.leader = static_cast<std::uint8_t>(raft_.leader());
        (void)s.out.append(&r, sizeof r);
        close(s);
    }
    LE_COLD void read_login(Seat& s) {
        const net::Frame f = net::next_frame(s.in);
        if (f == net::Frame::NeedMore) return;
        if (f == net::Frame::Garbage) {
            ++stats_.protocol_errors;
            return close(s);
        }
        s.login = {};
        const auto type = static_cast<net::MsgType>(s.in.data()[0]);
        if (type == net::MsgType::Login) {  // an old client. Answer in its own words
            net::LoginReply r;
            r.type = net::MsgType::LoginRejected;
            r.reason = net::LoginReject::OtherLogin;
            (void)s.out.append(&r, sizeof r);
            ++stats_.refused_logins;
            return close(s);
        }
        if (type != net::MsgType::ClusterLogin) return refuse_login(s, net::LoginReject::LoginRequired);
        s.login = net::take_message<net::ClusterLoginMsg>(s.in);
        if (!leading_) return refuse_login(s, net::LoginReject::NotLeader);
        Account* a = s.login.account == 0 ? nullptr : replica_.find(s.login.account);
        if (replica_.open_house()) {
            if (s.login.account == 0) return refuse_login(s, net::LoginReject::BadCredentials);
        } else {
            static const std::string nobody(net::kMaxSecret, '?');  // see Exchange::login()
            const bool known = a != nullptr && a->secret != nullptr;
            const bool same = same_secret(known ? *a->secret : nobody, s.login.secret, s.login.secret_len);
            if (!known || !same) return refuse_login(s, net::LoginReject::BadCredentials);
        }
        s.state = State::Waiting;
    }
    LE_COLD void open_seat(Seat& s) {
        // Until our own first entry is agreed we do not know which of the old leader's
        // entries count. An answer now could tell a client that its order is missing
        // although it is not.
        if (!ready()) return;
        Account* a = replica_.find(s.login.account);
        if (a == nullptr) {  // open house: every copy must learn of the new account
            if (creating_ > replica_.applied()) return;
            if (creating_id_ == s.login.account && creating_ != 0)
                return refuse_login(s, net::LoginReject::Full);
            Command c;
            c.type = kNoteKeepOrders;
            c.owner = creating_id_ = s.login.account;
            c.qty = s.login.keep_orders;
            c.ts = io_.wall().ns_of_day;
            creating_ = raft_.propose(c, 0);
            return;
        }
        if (a->seat >= 0) return refuse_login(s, net::LoginReject::AlreadyLoggedIn);
        if (a->last_entry > replica_.applied()) return;  // its previous connection is not finished
        const bool resume = s.login.resume != 0;
        const std::uint32_t from = resume ? s.login.last_report : a->reports.last();
        if (from > a->reports.last() || from + 1 < a->reports.oldest())
            return refuse_login(s, net::LoginReject::TooFarBehind);
        if (a->keep_orders != (s.login.keep_orders != 0)) {
            if (add_note(*a, kNoteKeepOrders, s.login.keep_orders != 0)) return;  // comes back here
            return refuse_login(s, net::LoginReject::Full);
        }
        s.out = net::ByteBuffer(cfg_.session_output_bytes + sizeof(net::ClusterLoginReply) +
                                (a->open.count + (a->reports.last() - from) + std::size_t{1}) *
                                    sizeof(net::ExecReport));
        s.rate = TokenBucket(cfg_.messages_per_second, cfg_.message_burst, 1e9);
        s.missed_beats = 0;
        s.account = a;
        s.state = State::Open;
        a->seat = static_cast<int>(&s - seats_.data());
        a->proposed = a->last_request;
        ++stats_.logins;
        net::ClusterLoginReply hello;
        hello.account = a->id;
        hello.leader = cfg_.raft.id;
        hello.timeout_ms = cfg_.session_timeout_ms;
        hello.open_orders = resume ? 0 : a->open.count;
        hello.last_request = kBug == raft::Bug::NoRequestNumbers ? 0 : a->last_request;
        hello.last_report = from;
        (void)s.out.append(&hello, sizeof hello);
        net::ExecReport r;
        if (!resume) {
            r.kind = net::ExecKind::OrderStatus;
            replica_.open().for_each(a->open, [&](const OpenOrder& o) {
                r.side = o.side;
                r.symbol = o.symbol;
                r.order_id = o.id;
                r.price = o.price;
                r.last_qty = r.leaves = o.qty;
                send_report(s, r);
            });
        }
        r = {};
        r.kind = net::ExecKind::EndOfStatus;
        send_report(s, r);
        for (std::uint32_t n = from + 1; n <= a->reports.last(); ++n) {
            ++stats_.resent_reports;
            send_report(s, a->reports[n]);
        }
    }

    void decode(Seat& s, raft::Time now) {
        for (std::uint32_t n = 0; n < kRequestsPerTurn; ++n) {
            const net::Frame f = net::next_frame(s.in);
            if (f == net::Frame::NeedMore) return;
            if (LE_UNLIKELY(f == net::Frame::Garbage)) return protocol_error(s);
            if (static_cast<net::MsgType>(s.in.data()[0]) == net::MsgType::Heartbeat) {
                (void)net::take_message<net::HeartbeatMsg>(s.in);
                continue;
            }
            // A full log: leave the bytes where they are. TCP then slows the client down.
            if (LE_UNLIKELY(log_.last() >= cfg_.shared.journal_capacity)) return;
            if (LE_UNLIKELY(!s.rate.take(now))) return;
            const std::uint32_t request = net::request_number(s.in);
            Command c;
            if (LE_UNLIKELY(!net::take_command(s.in, c)) && !operator_command(s, c))
                return protocol_error(s);
            Account& a = *s.account;
            if (kBug != raft::Bug::NoRequestNumbers) {
                if (LE_UNLIKELY(request <= a.proposed && request != 0)) {
                    ++stats_.repeated;  // we have it already, and the reply is on its way
                    continue;
                }
                if (LE_UNLIKELY(request != a.proposed + 1)) return protocol_error(s);
            }
            c.owner = a.owner;  // from the login, never from the message
            c.ts = io_.wall().ns_of_day;
            const raft::Index i = raft_.propose(c, request);
            if (LE_UNLIKELY(i == 0)) return close(s);  // lost the lead a moment ago
            a.proposed = request;
            a.last_entry = i;
            ++stats_.requests;
        }
    }
    LE_COLD void protocol_error(Seat& s) {
        ++stats_.protocol_errors;
        close(s);
    }
    LE_COLD bool operator_command(Seat& s, Command& c) {
        const auto type = static_cast<net::MsgType>(s.in.data()[0]);
        if (type != net::MsgType::StartAuction && type != net::MsgType::Uncross) return false;
        const auto m = net::take_message<net::OperatorMsg>(s.in);
        c = Command{};
        c.type = type == net::MsgType::StartAuction ? CmdType::StartAuction : CmdType::Uncross;
        c.token = m.token;
        c.symbol = 0xFFFF;  // no such stock. The engine refuses it, on every copy alike
        const auto& names = replica_.names();
        for (std::size_t i = 0; i < names.size(); ++i)
            if (std::memcmp(names[i].data(), m.stock, 8) == 0) c.symbol = static_cast<SymbolId>(i);
        return true;
    }

    LE_INLINE void send_report(Seat& s, const net::ExecReport& r) {
        ++stats_.reports;
        s.sent = true;
        if (LE_UNLIKELY(!s.out.append(&r, sizeof r))) {
            ++stats_.slow_consumers;
            close(s);
        }
    }
    LE_COLD void beat(raft::Time now) {
        next_beat_ = now + beat_ns_;
        for (Seat& s : seats_) {
            if (s.state == State::Free || s.state == State::Closing) continue;
            const bool stranger = s.state == State::Login;
            const bool held_back = s.state == State::Open && net::next_frame(s.in) == net::Frame::Ready;
            s.missed_beats = !stranger && (s.heard || held_back) ? 0 : s.missed_beats + 1;
            s.heard = false;
            if (s.missed_beats >= net::kMissedBeats) {
                ++stats_.timeouts;
                close(s);
                continue;
            }
            if (s.state != State::Open) continue;
            // Always, not only in silence: it also says which requests are agreed, so
            // that the client may forget its copies.
            net::HeartbeatMsg m;
            m.request = s.account->last_request;
            (void)s.out.append(&m, sizeof m);
        }
    }

    const NodeConfig cfg_;
    Log& log_;
    Io& io_;
    raft::Node<Log, ClusterNode, kBug> raft_;
    Replica<ClusterNode, kBug> replica_;
    std::array<Seat, kMaxSeats> seats_;
    Stats stats_;
    std::uint64_t cluster_ = 0;

    bool leading_ = false;
    raft::Term lead_term_ = 0;
    bool return_checked_ = true;
    raft::Time return_until_ = 0;
    bool feed_open_ = false;
    std::uint64_t feed_next_ = 1;
    OwnerId creating_id_ = 0;    // open house: the account that is being introduced
    raft::Index creating_ = 0;   // in this entry
    raft::Time beat_ns_ = 0, next_beat_ = 0;
};

}  // namespace le::cluster
