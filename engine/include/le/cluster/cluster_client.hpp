#pragma once
// A client of a cluster exchange. It has the same functions as net::OrderClient, but it
// knows the addresses of all copies and finds the one that leads. When that one dies, it
// goes to the next leader, sends again what may not have arrived, and gets the reports it
// missed. The program above it sees only a short silence.
#include <algorithm>
#include <vector>

#include "le/cluster/client_session.hpp"
#include "le/common/clock.hpp"
#include "le/net/socket.hpp"

namespace le::cluster {

struct ClusterClientConfig {
    std::vector<net::Endpoint> copies;  // in the order of the member list
    net::Credentials who;
    std::uint64_t answer_ns = 300'000'000;      // no answer to a login: ask somebody else
    std::uint64_t retry_ns = 2'000'000;         // pause after everybody was asked once
    std::uint64_t give_up_ns = 30'000'000'000;  // nobody leads for so long: tell the program
};

class ClusterClient {
public:
    using Address = std::vector<net::Endpoint>;

    ClusterClient() = default;  // given up from the start
    ClusterClient(const Address& copies, const net::Credentials& who) : ClusterClient(ClusterClientConfig{copies, who}) {}
    explicit ClusterClient(ClusterClientConfig cfg) : cfg_(std::move(cfg)), given_up_(false) {
        if (cfg_.copies.empty()) throw std::invalid_argument("a cluster client needs the addresses of the copies");
        for (const net::Endpoint& e : cfg_.copies) addresses_.push_back(net::to_sockaddr(e));
        (void)session_.login(cfg_.who);  // complains about a bad secret now, not later
        lost_at_ = ticks();
        beat_ticks_ = to_ticks(1e9);
        dial();
    }

    // False only once it is hopeless. While it changes to another copy this stays true.
    bool connected() const noexcept { return !given_up_; }
    // Logged in to the leader. Requests are also taken while this is false: they wait.
    bool ready() const noexcept { return ready_; }
    net::LoginReject login_reject() const noexcept { return reject_; }
    const char* why_disconnected() const noexcept {
        return reject_ != net::LoginReject::None ? net::login_reject_name(reject_) : "no copy of the cluster leads";
    }
    void close() noexcept {
        fd_.reset();
        ready_ = logged_in_ = false;
        given_up_ = true;
    }
    int copy() const noexcept { return logged_in_ ? static_cast<int>(at_) : -1; }
    std::uint64_t switches() const noexcept { return logins_ == 0 ? 0 : logins_ - 1; }
    std::uint64_t sent_again() const noexcept { return sent_again_; }
    const ClientSession& session() const noexcept { return session_; }

    bool send_new(std::uint64_t token, SymbolId symbol, Side side, OrdType ord, Qty qty, Price price,
                  Qty display = 0) {
        net::NewMsg m;
        m.token = token;
        m.symbol = symbol;
        m.side = side;
        m.ord = ord;
        m.qty = qty;
        m.price = price;
        m.display = display;
        return send(m);
    }
    bool send_cancel(std::uint64_t token, OrderId id) {
        net::CancelMsg m;
        m.token = token;
        m.order_id = id;
        return send(m);
    }
    bool send_replace(std::uint64_t token, OrderId id, Qty qty, Price price) {
        net::ReplaceMsg m;
        m.token = token;
        m.order_id = id;
        m.qty = qty;
        m.price = price;
        return send(m);
    }
    bool send_operator(net::MsgType what, std::uint64_t token, const std::array<char, 8>& stock) {
        net::OperatorMsg m;
        m.type = what;
        m.token = token;
        std::memcpy(m.stock, stock.data(), 8);
        return send(m);
    }

    // As in OrderClient: call it often. Returns true if anything came in.
    template <class F>
    bool poll(F&& on_report) {
        if (LE_UNLIKELY(given_up_)) return false;
        if (LE_UNLIKELY(!fd_)) {
            look_around();
            return false;
        }
        if (LE_UNLIKELY(broken_)) return lose();
        if (LE_UNLIKELY(ticks() - beat_at_ > beat_ticks_)) beat();
        if (LE_UNLIKELY(!logged_in_ && ticks() - dialed_at_ > to_ticks(static_cast<double>(cfg_.answer_ns))))
            lose();
        if (LE_UNLIKELY(!fd_)) return false;
        if (LE_UNLIKELY(out_.size() != 0) && !out_.drain_to(fd_)) return lose();
        std::size_t got = 0;
        const bool alive = in_.fill_from(fd_, got);
        if (got != 0) {
            heard_ = true;
            Events<F> events{*this, on_report};
            if (!session_.read(in_, events)) return lose();
        }
        if (LE_UNLIKELY(!alive)) return lose();
        return got != 0;
    }

private:
    template <class F>
    struct Events {
        ClusterClient& c;
        F& program;
        void send_again(const ClientSession::Request& r) {
            ++c.sent_again_;
            c.put(r.bytes, r.len);
        }
        void on_login(const net::ClusterLoginReply& r) {
            c.logged_in_ = true;
            ++c.logins_;
            c.asked_ = 0;
            // Everything that still waits goes out in one piece.
            c.out_ = net::ByteBuffer((1 << 16) + c.session_.waiting() * sizeof(ClientSession::Request));
            if (r.timeout_ms != 0) c.beat_ticks_ = to_ticks(r.timeout_ms * 1e6 / net::kMissedBeats);
        }
        void on_refused(const net::ClusterLoginReply& r) { c.refused(r); }
        void on_report(const net::ExecReport& r) {
            if (LE_UNLIKELY(r.kind == net::ExecKind::EndOfStatus)) c.ready_ = true;
            program(r);
        }
    };

    static std::uint64_t to_ticks(double ns) { return static_cast<std::uint64_t>(ns / ns_per_tick()); }

    template <class T>
    LE_INLINE bool send(const T& m) {
        if (LE_UNLIKELY(given_up_)) return false;
        const ClientSession::Request* r = session_.add(m);
        if (LE_UNLIKELY(r == nullptr)) return false;
        // Not logged in at the moment: on_login() will send it.
        if (LE_LIKELY(logged_in_)) put(r->bytes, r->len);
        return true;
    }
    LE_INLINE void put(const void* bytes, std::size_t n) {
        // If this fails, the next poll() notices and changes to another copy.
        if (LE_LIKELY(out_.append(bytes, n))) {
            if (LE_UNLIKELY(!out_.drain_to(fd_))) broken_ = true;
        } else {
            broken_ = true;
        }
        sent_ = true;
    }

    LE_COLD void dial() {
        dialed_at_ = beat_at_ = ticks();
        in_.clear();
        out_.clear();
        missed_ = 0;
        sent_ = heard_ = broken_ = false;
        fd_ = net::make_socket(SOCK_STREAM);
        net::set_nodelay(fd_);
        net::hint_busy_poll(fd_);
        net::detect_dead_peer(fd_);
        // Does not wait. The login leaves as soon as the connection stands.
        const sockaddr_in& a = addresses_[at_];
        if (::connect(fd_.get(), net::as_sockaddr(a), sizeof a) != 0 && errno != EINPROGRESS) {
            lose();
            return;
        }
        const net::ClusterLoginMsg hello = session_.login(cfg_.who);
        (void)out_.append(&hello, sizeof hello);
    }
    // The connection is gone. Ask the next copy, or the one that was named as leader.
    LE_COLD bool lose() {
        fd_.reset();
        if (logged_in_) lost_at_ = ticks();
        logged_in_ = ready_ = false;
        at_ = next_ >= 0 ? static_cast<std::size_t>(next_) : (at_ + 1) % addresses_.size();
        next_ = -1;
        ++asked_;
        return false;
    }
    LE_COLD void look_around() {
        const std::uint64_t now = ticks();
        if (now - lost_at_ > to_ticks(static_cast<double>(cfg_.give_up_ns))) return close();
        const bool pause = asked_ >= addresses_.size();
        if (pause && now - dialed_at_ < to_ticks(static_cast<double>(cfg_.retry_ns))) return;
        if (pause) asked_ = 0;
        dial();
    }
    LE_COLD void refused(const net::ClusterLoginReply& r) {
        if (r.reason == net::LoginReject::NotLeader) {
            if (r.leader < addresses_.size() && r.leader != at_) next_ = r.leader;
            return;
        }
        // The leader may not have noticed yet that our last connection is dead.
        if (r.reason == net::LoginReject::AlreadyLoggedIn && session_.started()) return;
        reject_ = r.reason;
        given_up_ = true;
    }
    LE_COLD void beat() {
        beat_at_ = ticks();
        if (!logged_in_) return;
        if (!sent_) {
            const net::HeartbeatMsg m;
            put(&m, sizeof m);
        }
        sent_ = false;
        missed_ = heard_ ? 0 : missed_ + 1;
        heard_ = false;
        if (missed_ >= net::kMissedBeats) lose();
    }

    ClusterClientConfig cfg_;
    std::vector<sockaddr_in> addresses_;
    ClientSession session_;
    net::Fd fd_;
    net::ByteBuffer in_{1 << 16};
    net::ByteBuffer out_{1 << 16};
    std::size_t at_ = 0;      // the copy we talk to
    int next_ = -1;           // the copy that somebody named as leader
    std::size_t asked_ = 0;   // copies asked without success since the last pause
    bool given_up_ = true, logged_in_ = false, ready_ = false;
    bool sent_ = false, heard_ = false, broken_ = false;
    std::uint32_t missed_ = 0;
    std::uint64_t beat_ticks_ = 0, beat_at_ = 0, dialed_at_ = 0, lost_at_ = 0;
    std::uint64_t logins_ = 0, sent_again_ = 0;
    net::LoginReject reject_ = net::LoginReject::None;
};

}  // namespace le::cluster
