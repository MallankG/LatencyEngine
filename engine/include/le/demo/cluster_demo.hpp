#pragma once
// Three exchanges for the web page. The visitor switches one off, and the market goes on.
//
// The exchanges run the real code: ClusterNode with Raft, the shared state and the
// numbered requests. Made up are the network between them, their disks, the clock and the
// other traders. le/cluster/sim.hpp has a world like this one too, but a nasty one, made
// for finding bugs. This one is friendly, and slow enough to watch: messages need 0.2
// seconds instead of some microseconds.
#include <algorithm>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <queue>
#include <random>
#include <vector>

#include "le/cluster/client_session.hpp"
#include "le/cluster/cluster_node.hpp"
#include "le/demo/feed_view.hpp"
#include "le/raft/sim_disk.hpp"

namespace le::demo {

class ClusterDemo {
public:
    static constexpr std::size_t kMachines = 3;
    static constexpr std::uint64_t kTrip = 180 * kMs;  // from one exchange to another
    static constexpr std::uint64_t kElectionMin = 1'500 * kMs, kElectionMax = 3'000 * kMs;

    struct Moving {  // a message on its way, to be drawn
        std::uint32_t from = 0, to = 0;
        std::uint64_t start = 0, end = 0;
        int kind = 0;  // 0 orders, 1 "I have it" and heartbeats, 2 election
    };
    struct MyOrder {
        std::uint64_t token = 0;
        Side side = Side::Buy;
        Price price = 0;
        Qty qty = 0, filled = 0;
        int answers = 0;    // must become 1, and never 2
        int state = 0;      // 0 waits for an answer, 1 in the book, 2 done, 3 refused
        OrderId id = 0;
    };
    struct News {
        std::uint64_t no = 0, at = 0;
        int what = 0;  // 0 switched off, 1 switched on, 2 leads, 3 no majority
        std::uint32_t machine = 0;
        raft::Term term = 0;
    };

    explicit ClusterDemo(std::uint64_t seed) : rng_(seed), view_(4096, kSecond) {
        shared_.symbols = {"AAPL"};
        for (OwnerId i = 1; i <= kTraders + 1; ++i)
            shared_.accounts.push_back({i, "c" + std::to_string(i), net::kDemoSecret, false});
        shared_.max_orders = 4096;
        shared_.max_open_per_account = 400;
        shared_.journal_capacity = 1 << 22;
        shared_.report_history = 1 << 12;
        shared_.history_messages = 1 << 14;
        for (std::uint32_t i = 0; i < kMachines; ++i)
            machines_.push_back(std::make_unique<Machine>(*this, static_cast<raft::NodeId>(i)));
        for (const AccountConfig& a : shared_.accounts) {
            clients_.push_back(std::make_unique<Client>());
            clients_.back()->who = {a.id, a.secret, true};
        }
        for (auto& m : machines_) start(*m);
        for (std::size_t i = 0; i < clients_.size(); ++i) {
            look_for_exchange(*clients_[i]);
            if (i < kTraders) after(below(kSecond), [this, i] { trade(*clients_[i]); });
        }
    }

    void step(std::uint64_t ns) {
        const std::uint64_t end = now_ + ns;
        while (!events_.empty() && events_.top().at <= end) {
            Event e = std::move(const_cast<Event&>(events_.top()));
            events_.pop();
            now_ = e.at;
            e.what();
        }
        now_ = end;
        std::erase_if(moving_, [this](const Moving& m) { return m.end <= now_; });
    }

    // Pulls the plug, or puts it back in.
    void power(std::size_t i, bool on) {
        if (i >= kMachines || on == (machines_[i]->node != nullptr)) return;
        Machine& m = *machines_[i];
        if (on) {
            tell(1, m.id, 0);
            return start(m);
        }
        ++m.life;
        m.node.reset();
        m.inbox.clear();
        m.led = 0;
        m.disk.lose_power(rng_());  // it waits for its disk, so it never told anybody about what is lost
        std::erase_if(moving_, [&](const Moving& x) { return x.from == m.id; });
        tell(0, m.id, 0);
        // The kernel of a dead machine says no goodbye. Clients notice by the silence.
        m.connections.clear();
        if (up() == kMachines / 2) tell(3, m.id, 0);
    }

    bool order(Side side, Qty qty, Price price) {
        Client& c = *clients_[kTraders];
        if (my_orders_.size() >= 200 && my_orders_.front().state < 2) return false;
        MyOrder o;
        o.token = ++c.token;
        o.side = side;
        o.price = price;
        o.qty = qty;
        if (!submit(c, side, OrdType::Limit, qty, price)) return false;
        my_orders_.push_back(o);
        if (my_orders_.size() > 200) my_orders_.pop_front();
        return true;
    }

    std::uint64_t now() const noexcept { return now_; }
    std::size_t up() const noexcept {
        std::size_t n = 0;
        for (const auto& m : machines_) n += m->node != nullptr;
        return n;
    }
    bool is_up(std::size_t i) const noexcept { return machines_[i]->node != nullptr; }
    // The one that leads and is ready, or -1.
    int leader() const noexcept {
        int best = -1;
        for (const auto& m : machines_)
            if (m->node && m->node->ready() &&
                (best < 0 || m->node->raft().term() > machines_[static_cast<std::size_t>(best)]->node->raft().term()))
                best = static_cast<int>(m->id);
        return best;
    }
    const auto* node(std::size_t i) const noexcept { return machines_[i]->node.get(); }
    const raft::SimDisk& disk(std::size_t i) const noexcept { return machines_[i]->disk; }
    // The newest state that two running machines have both been in: 1 equal, 0 different,
    // -1 nothing to compare.
    int same_books(std::size_t a, std::size_t b) const {
        const auto &x = machines_[a]->states, &y = machines_[b]->states;
        for (auto i = x.rbegin(); i != x.rend(); ++i)
            if (const auto j = y.find(i->first); j != y.end()) return i->second == j->second;
        return -1;
    }
    const FeedView& view() const noexcept { return view_; }
    std::uint64_t feed_messages() const noexcept { return feed_expected_ - 1; }
    std::uint64_t feed_asked() const noexcept { return feed_asked_; }
    // How long the market data has been silent.
    std::uint64_t silence() const noexcept { return now_ - last_news_; }
    const std::vector<Moving>& moving() const noexcept { return moving_; }
    const std::deque<MyOrder>& my_orders() const noexcept { return my_orders_; }
    const std::deque<News>& news() const noexcept { return news_; }
    std::uint64_t sent_again() const noexcept { return sent_again_; }

private:
    static constexpr std::size_t kTraders = 5;
    static constexpr std::uint64_t kClientTrip = 60 * kMs;

    struct Packet {
        raft::Message m;
        std::vector<raft::Entry> entries;
    };
    struct Connection {
        std::size_t client = 0;
        int seat = -1;
    };
    struct Machine {
        ClusterDemo& world;
        raft::NodeId id;
        raft::SimDisk disk{true};
        std::unique_ptr<cluster::ClusterNode<raft::SimDisk, Machine>> node;  // null = switched off
        std::vector<Packet> inbox;
        std::map<int, Connection> connections;
        std::map<raft::Index, std::uint64_t> states;  // fingerprint of the books after so many entries
        std::uint64_t life = 0;
        raft::Term led = 0;

        Machine(ClusterDemo& w, raft::NodeId i) : world(w), id(i) {}
        void send(const raft::Message& m, const raft::Entry* e) { world.send(m, e); }
        cluster::WallClock wall() const {
            return {1'700'000'000'000 + world.now_ / kMs, 36'000 * kSecond + world.now_};
        }
    };
    struct Client {
        net::Credentials who;
        cluster::ClientSession session;
        net::ByteBuffer in{1 << 20};
        int machine = -1, connection = -1;
        bool logged_in = false;
        std::size_t next = 0;
        std::uint64_t token = 0, heard = 0;
        std::vector<OrderId> resting;
    };

    // ---- time ----
    struct Event {
        std::uint64_t at, order;
        std::function<void()> what;
        bool operator<(const Event& o) const { return at != o.at ? at > o.at : order > o.order; }
    };
    void after(std::uint64_t delay, std::function<void()> what) {
        events_.push({now_ + delay, ++planned_, std::move(what)});
    }
    std::uint64_t below(std::uint64_t n) { return rng_() % n; }
    void tell(int what, std::uint32_t machine, raft::Term term) {
        news_.push_back({++news_count_, now_, what, machine, term});
        if (news_.size() > 30) news_.pop_front();
    }

    // ---- machines ----
    void start(Machine& m) {
        ++m.life;
        m.states.clear();
        cluster::NodeConfig c;
        c.raft.id = m.id;
        c.raft.nodes = kMachines;
        c.raft.election_min = kElectionMin;
        c.raft.election_max = kElectionMax;
        c.raft.heartbeat = 400 * kMs;
        c.raft.seed = rng_();
        c.shared = shared_;
        c.session_timeout_ms = 3'000;
        c.return_ms = 5'000;
        m.node = std::make_unique<cluster::ClusterNode<raft::SimDisk, Machine>>(c, m.disk, m, now_);
        turns(m, m.life);
    }
    void turns(Machine& m, std::uint64_t life) {
        if (m.life != life || !m.node) return;
        turn(m);
        after(10 * kMs, [this, &m, life] { turns(m, life); });
    }
    void turn(Machine& m) {
        for (const Packet& p : std::exchange(m.inbox, {})) (void)m.node->on_peer(p.m, p.entries.data(), now_);
        const raft::Index before = m.node->replica().applied();
        m.node->step(now_);
        if (m.node->replica().applied() != before) {
            m.states[m.node->replica().applied()] = m.node->replica().engine().state_hash();
            if (m.states.size() > 200) m.states.erase(m.states.begin());
        }
        m.node->take_feed([&](std::uint64_t no, const std::uint8_t* b, std::size_t n) {
            after(kClientTrip, [this, no, message = std::vector<std::uint8_t>(b, b + n)] { on_feed(no, message); });
        });
        if (m.node->ready() && m.led != m.node->raft().term()) {
            m.led = m.node->raft().term();
            tell(2, m.id, m.led);
        }
        for (auto it = m.connections.begin(); it != m.connections.end();) {
            net::ByteBuffer& out = m.node->output(it->second.seat);
            const bool close = m.node->wants_close(it->second.seat);
            if (out.size() != 0 || close) {
                std::vector<std::uint8_t> data(out.data(), out.data() + out.size());
                out.consume(out.size());
                after(kClientTrip, [this, id = it->first, who = it->second.client, data = std::move(data), close] {
                    from_exchange(*clients_[who], id, data, close);
                });
            }
            if (!close) { ++it; continue; }
            m.node->disconnected(it->second.seat);
            it = m.connections.erase(it);
        }
    }
    void send(const raft::Message& m, const raft::Entry* entries) {
        Packet p{m, {}};
        if (entries != nullptr) p.entries.assign(entries, entries + m.count);
        const std::uint64_t trip = kTrip + below(40 * kMs);
        const bool election = m.kind == raft::Kind::Vote || m.kind == raft::Kind::VoteReply ||
                              m.kind == raft::Kind::PreVote || m.kind == raft::Kind::PreVoteReply;
        if (moving_.size() < 400) moving_.push_back({m.from, m.to, now_, now_ + trip, election ? 2 : m.count != 0 ? 0 : 1});
        after(trip, [this, p = std::move(p)]() mutable {
            Machine& to = *machines_[p.m.to];
            if (to.node) to.inbox.push_back(std::move(p));
        });
    }

    // ---- market data ----
    void on_feed(std::uint64_t no, const std::vector<std::uint8_t>& m) {
        if (no < feed_expected_) return;  // we have it already
        if (no > feed_expected_) {        // a hole: every exchange can fill it
            ++feed_asked_;
            for (const auto& x : machines_) {
                if (!x->node) continue;
                const net::MoldHistory& h = x->node->replica().history();
                while (feed_expected_ < no && feed_expected_ >= h.oldest() && feed_expected_ < h.next()) {
                    const auto& s = h[feed_expected_++];
                    view_.apply(s.data, s.len);
                }
            }
            if (feed_expected_ != no) return;
        }
        ++feed_expected_;
        last_news_ = now_;
        view_.apply(m.data(), m.size());
    }

    // ---- clients ----
    void look_for_exchange(Client& c) {
        if (c.connection >= 0) return;
        Machine& m = *machines_[c.next];
        c.next = (c.next + 1) % kMachines;
        const int seat = m.node ? m.node->connect() : -1;
        if (seat < 0) return after(100 * kMs + below(100 * kMs), [this, &c] { look_for_exchange(c); });
        c.machine = m.id;
        c.connection = ++connections_;
        c.logged_in = false;
        c.heard = now_;
        c.in.clear();
        m.connections[c.connection] = {index_of(c), seat};
        const net::ClusterLoginMsg hello = c.session.login(c.who);
        to_exchange(c, &hello, sizeof hello);
        watch(c, c.connection);
    }
    std::size_t index_of(const Client& c) const {
        return static_cast<std::size_t>(
            std::find_if(clients_.begin(), clients_.end(), [&](const auto& x) { return x.get() == &c; }) - clients_.begin());
    }
    // The heartbeats of both sides. Silence: this exchange is dead, look for another one.
    void watch(Client& c, int connection) {
        after(300 * kMs, [this, &c, connection] {
            if (c.connection != connection) return;
            if (now_ - c.heard > 1'200 * kMs) return drop(c);
            const net::HeartbeatMsg m;
            if (c.logged_in) to_exchange(c, &m, sizeof m);
            watch(c, connection);
        });
    }
    void to_exchange(Client& c, const void* bytes, std::size_t n) {
        const auto* b = static_cast<const std::uint8_t*>(bytes);
        after(kClientTrip, [&m = *machines_[static_cast<std::size_t>(c.machine)], id = c.connection,
                            data = std::vector<std::uint8_t>(b, b + n)] {
            const auto it = m.connections.find(id);
            if (it == m.connections.end()) return;
            (void)m.node->input(it->second.seat).append(data.data(), data.size());
            m.node->heard(it->second.seat);
        });
    }
    void from_exchange(Client& c, int id, const std::vector<std::uint8_t>& data, bool close) {
        if (c.connection != id) return;
        c.heard = now_;
        if (!data.empty() && (!c.in.append(data.data(), data.size()) || !c.session.read(c.in, Reports{*this, c})))
            return drop(c);
        if (close) drop(c);
    }
    void drop(Client& c) {
        if (c.connection >= 0) {
            Machine& m = *machines_[static_cast<std::size_t>(c.machine)];
            const auto it = m.connections.find(c.connection);
            if (it != m.connections.end()) {
                m.node->disconnected(it->second.seat);
                m.connections.erase(it);
            }
        }
        c.connection = c.machine = -1;
        c.logged_in = false;
        after(50 * kMs + below(50 * kMs), [this, &c] { look_for_exchange(c); });
    }
    struct Reports {
        ClusterDemo& world;
        Client& c;
        void send_again(const cluster::ClientSession::Request& r) {
            world.sent_again_ += &c == world.clients_[kTraders].get();
            world.to_exchange(c, r.bytes, r.len);
        }
        void on_login(const net::ClusterLoginReply&) { c.logged_in = true; }
        void on_refused(const net::ClusterLoginReply& r) {
            if (r.leader < kMachines) c.next = r.leader;
        }
        void on_report(const net::ExecReport& r) {
            if (r.number == 0) return;
            if (r.kind == net::ExecKind::Accepted) c.resting.push_back(r.order_id);
            const bool done = r.kind == net::ExecKind::Canceled || (r.kind == net::ExecKind::Fill && r.leaves == 0);
            if (done) std::erase(c.resting, r.order_id);
            if (&c == world.clients_[kTraders].get()) world.on_my_report(r, done);
        }
    };
    void on_my_report(const net::ExecReport& r, bool done) {
        for (MyOrder& o : my_orders_) {
            const bool answer = r.kind == net::ExecKind::Accepted || r.kind == net::ExecKind::Rejected;
            if (answer ? o.token != r.token : o.id == 0 || o.id != r.order_id) continue;
            if (answer) {
                ++o.answers;
                o.id = r.order_id;
                o.state = r.kind == net::ExecKind::Accepted ? 1 : 3;
            }
            if (r.kind == net::ExecKind::Fill) o.filled += r.last_qty;
            if (done) o.state = 2;
        }
    }
    bool submit(Client& c, Side side, OrdType type, Qty qty, Price price) {
        net::NewMsg m;
        m.token = c.token;
        m.side = side;
        m.ord = type;
        m.qty = qty;
        m.price = price;
        return submit(c, m);
    }
    template <class T>
    bool submit(Client& c, const T& m) {
        const cluster::ClientSession::Request* r = c.session.add(m);
        if (r != nullptr && c.logged_in) to_exchange(c, r->bytes, r->len);
        return r != nullptr;
    }
    // The other traders: they place orders around a price that wanders about.
    void trade(Client& c) {
        after(100 * kMs + below(900 * kMs), [this, &c] { trade(c); });
        if (c.session.waiting() > 8) return;  // nobody answers: do not pile up more
        fair_ = std::clamp<std::int64_t>(fair_ + static_cast<std::int64_t>(below(41)) - 20, 140'000, 160'000);
        ++c.token;
        if (c.resting.size() > 14 || (c.resting.size() > 6 && below(10) < 4)) {
            net::CancelMsg m;
            m.token = c.token;
            m.order_id = c.resting[below(c.resting.size())];
            (void)submit(c, m);
            return;
        }
        const Side side = below(2) ? Side::Buy : Side::Sell;
        const bool take = below(4) == 0;
        const std::int64_t away = take ? -6 : 1 + static_cast<std::int64_t>(below(10));  // cents from the middle
        const std::int64_t cents = side == Side::Buy ? fair_ / 10 - away : fair_ / 10 + away;
        (void)submit(c, side, take ? OrdType::Ioc : OrdType::Limit, static_cast<Qty>(100 * (1 + below(5))),
                     static_cast<Price>(cents * kPennyTick));
    }

    std::mt19937_64 rng_;
    cluster::ReplicaConfig shared_;
    std::uint64_t now_ = 0, planned_ = 0;
    std::priority_queue<Event> events_;
    std::vector<std::unique_ptr<Machine>> machines_;
    std::vector<std::unique_ptr<Client>> clients_;
    int connections_ = 0;
    std::int64_t fair_ = 150'000;  // in tenths of a cent
    FeedView view_;
    std::uint64_t feed_expected_ = 1, feed_asked_ = 0, last_news_ = 0;
    std::vector<Moving> moving_;
    std::deque<MyOrder> my_orders_;
    std::deque<News> news_;
    std::uint64_t news_count_ = 0, sent_again_ = 0;
};

}  // namespace le::demo
