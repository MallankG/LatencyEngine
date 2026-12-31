#pragma once
// A whole cluster in one thread and in made-up time: machines with disks, a network
// that loses, delays, doubles and reorders messages, clients that trade, and a
// villain who crashes machines, pulls plugs and cuts cables. The machines run the
// real code (ClusterNode). Only the world around them is fake.
//
// Everything random comes from one seed. The same seed gives the same run, down to
// the last message, so every failure can be looked at again and again:
//   le_cluster_sim --seed=1234 --trace=1
//
// After every step a referee compares what the machines say with what they said
// before. See check_machine() and check_end() for the rules.
#include <array>
#include <cstdarg>
#include <cstdio>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <queue>
#include <random>
#include <string>
#include <vector>

#include "le/baseline/reference_replies.hpp"
#include "le/cluster/client_session.hpp"
#include "le/cluster/cluster_node.hpp"
#include "le/raft/sim_disk.hpp"

namespace le::cluster {

using raft::Act;
using raft::SimCrash;
using raft::SimDisk;

inline constexpr raft::Time kUs = 1'000, kMs = 1'000'000;

struct SimConfig {
    std::uint64_t seed = 1;
    std::uint32_t nodes = 3;
    bool wait_for_disk = false;
    bool pre_vote = true;
    raft::Time length = 400 * kMs;  // of trouble. After it everything is repaired
    raft::Time election_min = 12 * kMs, election_max = 24 * kMs, heartbeat = 3 * kMs;
    raft::Time delay_min = 20 * kUs, delay_max = 300 * kUs;
    double lose = 0.02, twice = 0.02, late = 0.02;  // share of messages. Late = up to 300 times slower,
                                                // long enough to arrive after an election
    raft::Time crash_every = 60 * kMs;  // on average. 0 = never
    double power = 0.4;                 // share of crashes that are power failures
    double hunt = 0.3;                  // how often the villain strikes at the worst moment: a new
                                        // leader, a voter, the leader of a machine that just fell
    std::uint32_t max_entries = 4;      // per message. Small, so that long gaps need many
    raft::Time cut_every = 80 * kMs;    // network split in two
    raft::Time hang_up_every = 50 * kMs;  // a client's connection breaks
    std::uint32_t clients = 3;
    raft::Time order_every = 700 * kUs;  // per client
    bool trace = false;

    // Another kind of trouble for every seed.
    static SimConfig random(std::uint64_t seed) {
        std::mt19937_64 r(seed * 0x9E3779B97F4A7C15ULL);
        const auto pick = [&](auto... v) {
            const std::common_type_t<decltype(v)...> all[] = {v...};
            return all[r() % sizeof...(v)];
        };
        SimConfig c;
        c.seed = seed;
        c.nodes = pick(3U, 3U, 5U);
        c.wait_for_disk = r() % 2 == 0;
        c.pre_vote = r() % 2 != 0;
        c.election_max = pick(14 * kMs, 24 * kMs);  // close together = more split votes
        c.hunt = pick(0.0, 0.3, 0.8);
        c.max_entries = pick(1U, 4U);
        c.delay_max = pick(300 * kUs, 300 * kUs, 2 * kMs);
        c.lose = pick(0.0, 0.02, 0.1, 0.25);
        c.twice = pick(0.0, 0.05, 0.2);
        c.late = pick(0.0, 0.05, 0.2);
        c.crash_every = pick(15 * kMs, 40 * kMs, 100 * kMs);
        c.power = pick(0.0, 0.5, 1.0);
        c.cut_every = pick(raft::Time{0}, 30 * kMs, 100 * kMs);
        c.hang_up_every = pick(raft::Time{0}, 20 * kMs, 100 * kMs);
        c.order_every = pick(300 * kUs, 1000 * kUs, 4000 * kUs);
        return c;
    }
};

struct SimStats {
    std::uint64_t agreed = 0, elections = 0, crashes = 0, power_failures = 0, cuts = 0;
    std::uint64_t replies = 0, resent_requests = 0, messages = 0, lost = 0;
    void add(const SimStats& o) {
        agreed += o.agreed, elections += o.elections, crashes += o.crashes;
        power_failures += o.power_failures, cuts += o.cuts, replies += o.replies;
        resent_requests += o.resent_requests, messages += o.messages, lost += o.lost;
    }
};

template <raft::Bug kBug = raft::Bug::None>
class SimCluster {
public:
    explicit SimCluster(const SimConfig& cfg) : cfg_(cfg), rng_(cfg.seed) {
        shared_.symbols = {"AAPL", "MSFT"};
        for (std::uint32_t i = 0; i < cfg.clients; ++i)
            shared_.accounts.push_back({i + 1, "c" + std::to_string(i + 1), net::kDemoSecret, false});
        shared_.accounts.push_back({kFloor, "floor", net::kDemoSecret, true});
        shared_.max_orders = 4096;
        shared_.max_open_per_account = 40;
        shared_.journal_capacity = 1 << 20;
        shared_.report_history = 1 << 14;
        shared_.history_messages = 1 << 14;
        for (std::uint32_t i = 0; i < cfg.nodes; ++i) {
            machines_.push_back(std::make_unique<Machine>(*this, static_cast<raft::NodeId>(i)));
            machines_.back()->clock_error = below(20 * kMs);
        }
        for (const AccountConfig& a : shared_.accounts) {
            clients_.push_back(std::make_unique<Client>());
            clients_.back()->who = {a.id, a.secret, a.id % 2 == 1};
        }
    }

    // Returns what went wrong, or "" if nothing did.
    std::string run() {
        for (auto& m : machines_) start(*m);
        for (std::size_t i = 0; i < clients_.size(); ++i) {
            after(below(5 * kMs), [this, i] { look_for_exchange(*clients_[i]); });
            after(below(5 * kMs), [this, i] { trade(*clients_[i]); });
        }
        if (cfg_.crash_every) after(soon(cfg_.crash_every), [this] { crash_somebody(); });
        if (cfg_.cut_every) after(soon(cfg_.cut_every), [this] { cut_network(); });
        if (cfg_.hang_up_every) after(soon(cfg_.hang_up_every), [this] { break_connection(); });
        run_until(cfg_.length);
        peace_ = true;
        side_.fill(0);
        for (auto& m : machines_) m->disk.die_in(0);
        // With everything repaired the cluster must find a leader and finish the work.
        const raft::Time limit = now_ + 5'000 * kMs;
        while (failure_.empty() && !settled()) {
            if (now_ > limit) fail("the cluster did not settle");
            run_until(now_ + 10 * kMs);
        }
        if (failure_.empty()) check_end();
        stats_.agreed = agreed_.size();
        for (auto& c : clients_) stats_.replies += c->replies.size();
        return failure_;
    }

    const SimStats& stats() const noexcept { return stats_; }
    const std::vector<raft::Entry>& agreed() const noexcept { return agreed_; }
    // For tests with their own plot.
    raft::Time now() const noexcept { return now_; }

private:
    static constexpr OwnerId kFloor = 90;

    struct Packet {
        raft::Message m;
        std::vector<raft::Entry> entries;
    };
    struct Connection {  // like TCP: in order and complete, until it breaks
        int client = 0, seat = -1;
        std::vector<std::uint8_t> to_exchange;
        raft::Time last_up = 0, last_down = 0;
        bool open = true;
    };
    struct Machine {
        SimCluster& world;
        raft::NodeId id;
        SimDisk disk;
        std::unique_ptr<ClusterNode<SimDisk, Machine, kBug>> node;  // null = down
        std::vector<Packet> inbox;
        std::map<int, Connection> connections;
        std::uint64_t life = 0;  // counts restarts
        bool awake = false;      // a turn is planned
        bool no_power = false, power_next = false, quick_restart = false;
        raft::Time clock_error = 0;
        raft::Index checked = 0;
        raft::Term led = 0;

        Machine(SimCluster& w, raft::NodeId i) : world(w), id(i), disk(w.cfg_.wait_for_disk) {}
        void send(const raft::Message& m, const raft::Entry* entries) {
            world.send(m, entries);
            disk.danger(m.kind == raft::Kind::VoteReply ? Act::Vote : Act::Send);
            if (m.kind == raft::Kind::VoteReply && m.ok && !world.peace_ && world.chance(world.cfg_.hunt / 4)) {
                power_next = quick_restart = true;
                throw SimCrash{};
            }
        }
        WallClock wall() const {
            const raft::Time t = world.now_ + clock_error;
            return {1'700'000'000'000 + t / kMs, 34'200'000'000'000 + t};
        }
    };
    struct Client {
        net::Credentials who;
        ClientSession session;
        net::ByteBuffer in{1 << 20};
        int machine = -1, connection = -1;  // -1 = not connected
        bool logged_in = false;
        int next = 0;                       // machine to try next
        std::uint64_t attempt = 0;
        std::uint64_t token = 0;
        std::vector<net::ExecReport> replies;
        std::vector<OrderId> resting;
    };

    // ---------------- time ----------------

    struct Event {
        raft::Time at;
        std::uint64_t order;  // same time: first planned, first done. Keeps runs repeatable
        std::function<void()> what;
        bool operator<(const Event& o) const { return at != o.at ? at > o.at : order > o.order; }
    };
    void after(raft::Time delay, std::function<void()> what) {
        events_.push({now_ + delay, ++planned_, std::move(what)});
    }
    void run_until(raft::Time end) {
        while (failure_.empty() && !events_.empty() && events_.top().at <= end) {
            Event e = std::move(const_cast<Event&>(events_.top()));
            events_.pop();
            now_ = e.at;
            e.what();
        }
        now_ = std::max(now_, end);
    }
    std::uint64_t below(std::uint64_t n) { return rng_() % n; }
    bool chance(double p) { return static_cast<double>(rng_() >> 11) * 0x1.0p-53 < p; }
    raft::Time soon(raft::Time mean) { return 1 + below(2 * mean); }

    void say(const char* format, ...) __attribute__((format(printf, 2, 3))) {
        if (!cfg_.trace) return;
        std::printf("%9.3f ms  ", static_cast<double>(now_) / 1e6);
        va_list args;
        va_start(args, format);
        std::vprintf(format, args);
        va_end(args);
        std::printf("\n");
    }
    void fail(const std::string& why) {
        if (!failure_.empty()) return;
        failure_ = why;
        say("FAILED: %s", why.c_str());
    }

    // ---------------- machines ----------------

    void start(Machine& m) {
        ++m.life;
        m.no_power = false;
        m.checked = 0;
        NodeConfig c;
        c.raft.id = m.id;
        c.raft.nodes = cfg_.nodes;
        c.raft.election_min = cfg_.election_min;
        c.raft.election_max = cfg_.election_max;
        c.raft.heartbeat = cfg_.heartbeat;
        c.raft.pre_vote = cfg_.pre_vote;
        c.raft.max_entries = cfg_.max_entries;
        c.raft.window = 32;
        c.raft.seed = rng_();
        c.shared = shared_;
        c.session_timeout_ms = 100;
        c.return_ms = 40;
        m.node = std::make_unique<ClusterNode<SimDisk, Machine, kBug>>(c, m.disk, m, now_);
        say("machine %u starts with %llu entries%s", m.id, ull(m.disk.last()),
            m.disk.recovering() ? ", some may be missing" : "");
        idle(m, m.life);
    }
    void idle(Machine& m, std::uint64_t life) {  // a turn even when nothing arrives
        if (m.life != life || !m.node) return;
        wake(m, 0);
        after(500 * kUs, [this, &m, life] { idle(m, life); });
    }
    void wake(Machine& m, raft::Time delay) {
        if (m.awake || !m.node) return;
        m.awake = true;
        after(delay, [this, &m, life = m.life] {
            if (m.life != life || !m.node) return;
            m.awake = false;
            turn(m);
        });
    }
    void turn(Machine& m) {
        try {
            std::vector<Packet> packets = std::move(m.inbox);
            m.inbox.clear();
            for (const Packet& p : packets) (void)m.node->on_peer(p.m, p.entries.data(), now_);
            for (auto& [id, c] : m.connections) {
                net::ByteBuffer& in = m.node->input(c.seat);
                const std::size_t n = std::min(in.room(), c.to_exchange.size());
                if (n == 0) continue;
                (void)in.append(c.to_exchange.data(), n);
                c.to_exchange.erase(c.to_exchange.begin(), c.to_exchange.begin() + static_cast<std::ptrdiff_t>(n));
                m.node->heard(c.seat);
            }
            m.node->step(now_);
            for (auto it = m.connections.begin(); it != m.connections.end();) {
                net::ByteBuffer& out = m.node->output(it->second.seat);
                if (out.size() != 0) {
                    m.disk.danger(Act::Send);
                    down(it->first, it->second, {out.data(), out.data() + out.size()}, false);
                    out.consume(out.size());
                }
                if (!m.node->wants_close(it->second.seat)) { ++it; continue; }
                down(it->first, it->second, {}, true);
                m.node->disconnected(it->second.seat);
                it = m.connections.erase(it);
            }
        } catch (const SimCrash&) {
            return crash(m, m.power_next);
        }
        check_machine(m);
    }
    void crash(Machine& m, bool power) {
        // Without waiting for the disk the promise is: a minority may lose power. A
        // machine counts until it has everything again.
        if (power && !cfg_.wait_for_disk) {
            std::uint32_t weak = 0;
            for (const auto& o : machines_) weak += o.get() != &m && (o->no_power || o->disk.recovering());
            if (weak + 1 > (cfg_.nodes - 1) / 2) power = false;
        }
        ++(power ? stats_.power_failures : stats_.crashes);
        m.node.reset();
        m.awake = false;
        m.inbox.clear();
        m.disk.die_in(0);
        const raft::Index had = m.disk.last();
        if (power) {
            m.disk.lose_power(rng_());
            m.no_power = true;
        }
        say("machine %u %s, %llu of %llu entries left", m.id, power ? "LOSES POWER" : "CRASHES",
            ull(m.disk.last()), ull(had));
        for (auto& [id, c] : m.connections) down(id, c, {}, true);
        m.connections.clear();
        const raft::Time away[] = {300 * kUs, 5 * kMs, 60 * kMs};  // a quick restart is the nastiest
        after(below(away[m.quick_restart ? 0 : below(3)]), [this, &m] { if (!m.node) start(m); });
        m.quick_restart = false;
        // Now that one copy fell, the leader's is the one that matters.
        if (peace_ || !chance(cfg_.hunt / 2)) return;
        for (auto& o : machines_)
            if (o->node && o->node->leading())
                after(below(500 * kUs), [this, &l = *o] { if (l.node && !peace_) crash(l, false); });
    }

    // ---------------- network ----------------

    void send(const raft::Message& m, const raft::Entry* entries) {
        ++stats_.messages;
        if (side_[m.from] != side_[m.to] || (!peace_ && chance(cfg_.lose))) {
            ++stats_.lost;
            return;
        }
        const int copies = !peace_ && chance(cfg_.twice) ? 2 : 1;
        for (int i = 0; i < copies; ++i) {
            raft::Time delay = cfg_.delay_min + below(cfg_.delay_max - cfg_.delay_min + 1);
            if (!peace_ && chance(cfg_.late)) delay *= 1 + below(300);
            Packet p{m, {}};
            if (entries != nullptr) p.entries.assign(entries, entries + m.count);
            after(delay, [this, p = std::move(p)]() mutable {
                Machine& to = *machines_[p.m.to];
                if (!to.node) return;
                to.inbox.push_back(std::move(p));
                wake(to, below(30 * kUs));
            });
        }
    }
    void up(Client& c, const void* bytes, std::size_t n) {
        Machine& m = *machines_[static_cast<std::size_t>(c.machine)];
        const auto it = m.connections.find(c.connection);
        if (it == m.connections.end()) return;
        Connection& conn = it->second;
        conn.last_up = std::max(conn.last_up, now_ + cfg_.delay_min + below(cfg_.delay_max));
        const auto* b = static_cast<const std::uint8_t*>(bytes);
        after(conn.last_up - now_, [this, &m, id = c.connection, data = std::vector(b, b + n)] {
            const auto target = m.connections.find(id);
            if (target == m.connections.end()) return;
            auto& in = target->second.to_exchange;
            in.insert(in.end(), data.begin(), data.end());
            wake(m, below(30 * kUs));
        });
    }
    void down(int id, Connection& conn, std::vector<std::uint8_t> data, bool end) {
        conn.last_down = std::max(conn.last_down, now_ + cfg_.delay_min + below(cfg_.delay_max));
        after(conn.last_down - now_, [this, id, who = conn.client, data = std::move(data), end] {
            Client& c = *clients_[static_cast<std::size_t>(who)];
            if (c.connection != id) return;  // it has given up on this one already
            if (!data.empty() && (!c.in.append(data.data(), data.size()) || !read(c))) return drop(c);
            if (end) drop(c);
        });
    }

    // ---------------- clients ----------------

    void look_for_exchange(Client& c) {
        if (c.connection >= 0) return;
        Machine& m = *machines_[static_cast<std::size_t>(c.next)];
        c.next = (c.next + 1) % static_cast<int>(cfg_.nodes);
        const int seat = m.node ? m.node->connect() : -1;
        if (seat < 0) return after(500 * kUs + below(2 * kMs), [this, &c] { look_for_exchange(c); });
        c.machine = m.id;
        c.connection = ++connections_;
        c.logged_in = false;
        c.in.clear();
        Connection conn;
        conn.client = index_of_client(c);
        conn.seat = seat;
        m.connections[c.connection] = std::move(conn);
        const net::ClusterLoginMsg hello = c.session.login(c.who);
        up(c, &hello, sizeof hello);
        after(30 * kMs, [this, &c, id = c.connection] {  // no answer: try somebody else
            if (c.connection == id && !c.logged_in) hang_up(c);
        });
    }
    int index_of_client(const Client& c) const {
        for (std::size_t i = 0; i < clients_.size(); ++i)
            if (clients_[i].get() == &c) return static_cast<int>(i);
        return -1;
    }
    void hang_up(Client& c) {
        Machine& m = *machines_[static_cast<std::size_t>(c.machine)];
        const auto it = m.connections.find(c.connection);
        if (it != m.connections.end()) {
            const int seat = it->second.seat;
            m.connections.erase(it);
            try {
                m.node->disconnected(seat);
            } catch (const SimCrash&) {
                crash(m, m.power_next);
            }
        }
        drop(c);
    }
    void drop(Client& c) {
        c.connection = c.machine = -1;
        c.logged_in = false;
        after(below(2 * kMs), [this, &c] { look_for_exchange(c); });
    }
    struct ClientEvents {
        SimCluster& world;
        Client& c;
        void send_again(const ClientSession::Request& r) {
            ++world.stats_.resent_requests;
            world.up(c, r.bytes, r.len);
        }
        void on_login(const net::ClusterLoginReply&) { c.logged_in = true; }
        void on_refused(const net::ClusterLoginReply& r) {
            if (r.leader < world.cfg_.nodes) c.next = r.leader;
            if (r.reason == net::LoginReject::TooFarBehind)
                world.fail("client " + std::to_string(c.who.account) +
                           " has reports that the new leader does not know");
        }
        void on_report(const net::ExecReport& r) {
            if (r.number == 0) return;
            c.replies.push_back(r);
            const auto gone = [&](OrderId id) { std::erase(c.resting, id); };
            if (r.kind == net::ExecKind::Accepted) c.resting.push_back(r.order_id);
            if (r.kind == net::ExecKind::Canceled || (r.kind == net::ExecKind::Fill && r.leaves == 0))
                gone(r.order_id);
            if (r.kind == net::ExecKind::Replaced && r.new_order_id != r.order_id) {
                gone(r.order_id);
                c.resting.push_back(r.new_order_id);
            }
        }
    };
    bool read(Client& c) { return c.session.read(c.in, ClientEvents{*this, c}); }

    // Also trades while it is not connected: those requests wait for the next login.
    void trade(Client& c) {
        if (peace_) return;
        after(soon(cfg_.order_every), [this, &c] { trade(c); });
        const ClientSession::Request* r = nullptr;
        const std::uint64_t token = ++c.token;
        if (c.who.account == kFloor) {
            if (below(20) != 0) return;
            net::OperatorMsg m;
            const bool second = below(2) != 0;
            m.type = (auctions_[second] = !auctions_[second]) ? net::MsgType::StartAuction : net::MsgType::Uncross;
            m.token = token;
            std::memcpy(m.stock, second ? "MSFT    " : "AAPL    ", 8);
            r = c.session.add(m);
        } else if (!c.resting.empty() && below(10) < 4) {
            const OrderId id = c.resting[below(c.resting.size())];
            if (below(3) == 0) {
                net::ReplaceMsg m;
                m.token = token;
                m.order_id = id;
                m.qty = static_cast<Qty>(1 + below(300));
                m.price = price();
                r = c.session.add(m);
            } else {
                net::CancelMsg m;
                m.token = token;
                m.order_id = id;
                r = c.session.add(m);
            }
        } else {
            net::NewMsg m;
            m.token = token;
            m.symbol = static_cast<SymbolId>(below(2));
            m.side = below(2) ? Side::Buy : Side::Sell;
            m.ord = below(5) == 0 ? OrdType::Ioc : OrdType::Limit;
            m.qty = static_cast<Qty>(1 + below(300));
            m.price = price();
            if (m.ord == OrdType::Limit && below(6) == 0) m.display = 10;  // iceberg
            r = c.session.add(m);
        }
        if (r != nullptr && c.logged_in) up(c, r->bytes, r->len);
    }
    Price price() { return 1'500'000 + kPennyTick * static_cast<Price>(below(12)); }

    // ---------------- the villain ----------------

    void crash_somebody() {
        if (peace_) return;
        after(soon(cfg_.crash_every), [this] { crash_somebody(); });
        // Leaders are the more interesting victims, and two at once are worse than one.
        Machine* m = machines_[below(cfg_.nodes)].get();
        if (below(2) == 0)
            for (auto& o : machines_)
                if (o->node && o->node->leading()) m = o.get();
        doom(*m);
        if (below(3) == 0) doom(*machines_[below(cfg_.nodes)]);
        if (below(4) == 0) machines_[below(cfg_.nodes)]->disk.write_back();
    }
    // Somewhere in the middle of its work: between two messages, between writing and
    // syncing, or right after a vote.
    void doom(Machine& m) {
        if (!m.node) return;
        m.power_next = chance(cfg_.power);
        const Act kinds[] = {Act::Any, Act::Send, Act::Sync, Act::Vote};
        const Act kind = kinds[below(4)];
        m.disk.die_in(static_cast<int>(1 + below(kind == Act::Any || kind == Act::Send ? 25 : 3)), kind);
    }
    void cut_network() {
        if (peace_) return;
        after(soon(cfg_.cut_every), [this] { cut_network(); });
        ++stats_.cuts;
        for (std::uint32_t i = 0; i < cfg_.nodes; ++i) side_[i] = static_cast<int>(below(2));
        say("network cut: machine 0 on side %d, 1 on %d, 2 on %d", side_[0], side_[1], side_[2]);
        after(below(80 * kMs), [this] {
            side_.fill(0);
            say("network whole again");
        });
    }
    void break_connection() {
        if (peace_) return;
        after(soon(cfg_.hang_up_every), [this] { break_connection(); });
        Client& c = *clients_[below(clients_.size())];
        if (c.connection >= 0) hang_up(c);
    }

    // ---------------- the referee ----------------

    void check_machine(Machine& m) {
        const auto& r = m.node->raft();
        if (r.leading() && m.led != r.term()) {
            m.led = r.term();
            ++stats_.elections;
            say("machine %u leads term %u", m.id, r.term());
            if (!peace_ && chance(cfg_.hunt)) doom(m);
            // Rule 1: never two leaders in one term.
            const auto [it, first] = leaders_.emplace(r.term(), m.id);
            if (!first && it->second != m.id) return fail("two leaders in term " + std::to_string(r.term()));
            // Rule 2: a new leader has every entry that was agreed in an earlier term.
            for (std::size_t i = 0; i < agreed_.size(); ++i)
                if (r.term() <= agreed_in_[i]) continue;
                else if (m.disk.last() <= i || std::memcmp(&m.disk.at(i + 1), &agreed_[i], sizeof(raft::Entry)) != 0)
                    return fail("the new leader lacks agreed entry " + std::to_string(i + 1));
        }
        // Rule 3: what one machine once called agreed never changes, on no machine.
        if (r.commit() > m.disk.last()) return fail("agreed on entries that are not there");
        for (raft::Index i = m.checked + 1; i <= r.commit(); ++i) {
            if (i > agreed_.size()) agreed_.push_back(m.disk.at(i)), agreed_in_.push_back(r.term());
            else if (std::memcmp(&agreed_[i - 1], &m.disk.at(i), sizeof(raft::Entry)) != 0)
                return fail("machines disagree about entry " + std::to_string(i));
        }
        m.checked = std::max(m.checked, r.commit());
    }

    bool settled() {
        const Machine* leader = nullptr;
        for (auto& m : machines_) {
            if (!m->node) return false;
            if (m->node->leading()) leader = m.get();
        }
        if (leader == nullptr || !leader->node->ready()) return false;
        for (auto& m : machines_)
            if (m->node->replica().applied() != agreed_.size() || m->disk.last() != agreed_.size() ||
                m->disk.recovering())
                return false;
        for (auto& c : clients_) {
            Account* a = leader->node->replica().find(c->who.account);
            if (!c->logged_in || c->machine != leader->id || c->session.waiting() != 0 ||
                c->session.last_report() != a->reports.last())
                return false;
        }
        return true;
    }
    void check_end() {
        // Rule 4: equal books, accounts, replies and market data on every machine.
        for (auto& m : machines_)
            if (m->node->replica().hash() != machines_[0]->node->replica().hash())
                return fail("machine " + std::to_string(m->id) + " has other books, replies or market data");
        // Rule 5: the simple second engine gives exactly the replies the clients got.
        ReferenceReplies expected(shared_);
        for (const raft::Entry& e : agreed_) expected.apply(e);
        for (auto& c : clients_) {
            const std::string name = "client " + std::to_string(c->who.account);
            const auto& want = expected.replies(c->who.account);
            if (want.size() != c->replies.size())
                return fail(name + " got " + std::to_string(c->replies.size()) + " replies, not " +
                            std::to_string(want.size()));
            for (std::size_t i = 0; i < want.size(); ++i)
                if (std::memcmp(&want[i], &c->replies[i], sizeof want[i]) != 0)
                    return fail(name + ": reply " + std::to_string(i + 1) + " is not what the second engine says");
            // Rule 6: every request counts, and counts once. The client sent it with a
            // token of its own, so look for each token among the agreed entries.
            std::map<std::uint64_t, int> seen;
            std::uint32_t last = 0;
            for (const raft::Entry& e : agreed_) {
                const OwnerId owner = c->who.account == kFloor ? kOperator : c->who.account;
                if (e.request != last + 1 || e.command.owner != owner) continue;
                last = e.request;
                if (++seen[e.command.token] != 1) return fail(name + ": a request counted twice");
            }
            if (last != c->session.last_request()) return fail(name + ": a request is missing");
        }
    }
    static unsigned long long ull(std::uint64_t v) { return v; }

    const SimConfig cfg_;
    ReplicaConfig shared_;
    std::mt19937_64 rng_;
    raft::Time now_ = 0;
    std::uint64_t planned_ = 0;
    std::priority_queue<Event> events_;
    std::vector<std::unique_ptr<Machine>> machines_;
    std::vector<std::unique_ptr<Client>> clients_;
    std::array<int, raft::kMaxNodes> side_{};  // machines on different sides cannot talk
    int connections_ = 0;
    bool auctions_[2] = {};
    bool peace_ = false;

    std::vector<raft::Entry> agreed_;
    std::vector<raft::Term> agreed_in_;  // the term of the machine that first called it agreed
    std::map<raft::Term, raft::NodeId> leaders_;
    std::string failure_;
    SimStats stats_;
};

// Runs one seed with a mistake that is only known at run time.
template <std::size_t kI = 0>
std::string run_with_bug(raft::Bug bug, const SimConfig& cfg, SimStats* stats = nullptr) {
    if constexpr (kI <= std::size(raft::kAllBugs)) {
        constexpr auto kThis = static_cast<raft::Bug>(kI);
        if (bug != kThis) return run_with_bug<kI + 1>(bug, cfg, stats);
        SimCluster<kThis> sim(cfg);
        std::string failure = sim.run();
        if (stats) stats->add(sim.stats());
        return failure;
    } else {
        return "no such bug";
    }
}

}  // namespace le::cluster
