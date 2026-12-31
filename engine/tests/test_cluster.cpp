// The parts of a cluster exchange, one at a time: the shared state, one copy with its
// clients, and what a client remembers.
#include <gtest/gtest.h>

#include <memory>
#include <vector>

#include "le/baseline/order_flow.hpp"
#include "le/baseline/reference_replies.hpp"
#include "le/cluster/client_session.hpp"
#include "le/cluster/cluster_node.hpp"
#include "le/raft/sim_disk.hpp"

namespace {
using namespace le;
using namespace le::cluster;
using net::ExecKind;
using net::ExecReport;
using net::LoginReject;

constexpr Price kMid = 1'500'000;
constexpr raft::Time kMs = 1'000'000;

ReplicaConfig small() {
    ReplicaConfig c;
    c.symbols = {"AAPL", "MSFT"};
    c.max_orders = 1000;
    c.max_open_per_account = 100;
    c.journal_capacity = 100'000;
    c.report_history = 64;
    c.history_messages = 1 << 12;
    return c;
}

// ---------------- the shared state ----------------

struct Collect {
    std::vector<ExecReport> got;
    void on_report(Account&, const ExecReport& r) { got.push_back(r); }
};
raft::Entry entry(CmdType type, OwnerId owner, std::uint32_t request) {
    raft::Entry e;
    e.command.type = type;
    e.command.owner = owner;
    e.command.token = request;
    e.command.ts = 1000 + request;
    e.request = request;
    e.term = 1;
    return e;
}
raft::Entry first_of_leader(std::uint64_t ms) {
    raft::Entry e = entry(kNoteNewLeader, 0, 0);
    e.command.token = ms;
    e.command.ts = 1000;
    return e;
}
raft::Entry order(OwnerId owner, std::uint32_t request, Side side, Qty qty, Price price) {
    raft::Entry e = entry(CmdType::New, owner, request);
    e.command.side = side;
    e.command.qty = qty;
    e.command.price = price;
    return e;
}

TEST(Replica, ARepeatedRequestTradesOnce) {
    Collect host;
    Replica<Collect> r(small(), host);
    r.apply(first_of_leader(1));
    r.apply(order(1, 1, Side::Buy, 100, kMid));
    r.apply(order(1, 1, Side::Buy, 100, kMid));  // two leaders put it into the list
    r.apply(order(1, 3, Side::Buy, 100, kMid));  // number 2 is missing: not in this order
    EXPECT_EQ(r.skipped(), 2U);
    ASSERT_EQ(host.got.size(), 1U);
    EXPECT_EQ(r.engine().pool().live(), 1U);
    r.apply(order(1, 2, Side::Buy, 100, kMid));
    EXPECT_EQ(host.got.size(), 2U);
    EXPECT_EQ(host.got[1].number, 2U);
}

TEST(Replica, NameAndOpeningOfTheFeedComeFromTheFirstEntry) {
    Collect ha, hb;
    Replica<Collect> a(small(), ha), b(small(), hb);
    for (auto* r : {&a, &b}) r->apply(first_of_leader(1'234'567'890));
    a.apply(first_of_leader(99));  // a later leader changes nothing
    EXPECT_EQ(std::string(a.session().begin(), a.session().end()), "1234567890");
    EXPECT_EQ(a.session(), b.session());
    EXPECT_EQ(a.hash(), b.hash());
    EXPECT_EQ(a.history().next(), 4U);  // start of day and two stocks
}

TEST(Replica, TimeDoesNotRunBackwards) {
    Collect host;
    Replica<Collect> r(small(), host);
    r.apply(first_of_leader(1));
    raft::Entry e = order(1, 1, Side::Buy, 1, kMid);
    e.command.ts = 5000;
    r.apply(e);
    e = order(1, 2, Side::Buy, 1, kMid);
    e.command.ts = 4000;  // the new leader's clock is behind
    r.apply(e);
    const auto& last = r.history()[r.history().next() - 1];
    std::uint64_t ts = 0;
    for (int i = 5; i < 11; ++i) ts = ts << 8 | static_cast<unsigned char>(last.data[i]);
    EXPECT_EQ(ts, 5000U);
}

TEST(Replica, CancelAllTakesOnlyThatAccount) {
    Collect host;
    Replica<Collect> r(small(), host);
    r.apply(first_of_leader(1));
    for (std::uint32_t i = 1; i <= 5; ++i) r.apply(order(1, i, Side::Buy, 10, kMid));
    r.apply(order(2, 1, Side::Buy, 10, kMid));
    r.apply(entry(kNoteCancelAll, 1, 0));
    EXPECT_EQ(r.engine().pool().live(), 1U);
    EXPECT_EQ(r.find(1)->open.count, 0U);
    EXPECT_EQ(r.find(2)->open.count, 1U);
}

TEST(Replica, ANearlyFullListTakesOnlyCancels) {
    ReplicaConfig c = small();
    c.journal_capacity = c.max_orders + 3;
    Collect host;
    Replica<Collect> r(c, host);
    r.apply(first_of_leader(1));
    r.apply(order(1, 1, Side::Buy, 10, kMid));
    r.apply(order(1, 2, Side::Buy, 10, kMid));
    r.apply(order(1, 3, Side::Buy, 10, kMid));
    ASSERT_EQ(host.got.size(), 3U);
    EXPECT_EQ(host.got[1].kind, ExecKind::Accepted);
    EXPECT_EQ(host.got[2].reason, net::kJournalFull);
    raft::Entry e = entry(CmdType::Cancel, 1, 4);
    e.command.order_id = host.got[0].order_id;
    r.apply(e);
    EXPECT_EQ(host.got.back().kind, ExecKind::Canceled);
}

TEST(Replica, SettingsHaveAFingerprint) {
    const std::uint64_t h = small().fingerprint(3);
    EXPECT_EQ(h, small().fingerprint(3));
    EXPECT_NE(h, small().fingerprint(5));
    ReplicaConfig c = small();
    c.symbols = {"AAPL", "MSFU"};
    EXPECT_NE(h, c.fingerprint(3));
    c = small();
    c.max_orders = 1001;
    EXPECT_NE(h, c.fingerprint(3));
}

// The agreed list played through the simple second engine gives the same replies.
TEST(Replica, SimpleSecondVersionGivesTheSameReplies) {
    ReplicaConfig cfg = small();
    cfg.max_orders = 50'000;
    cfg.journal_capacity = 200'000;
    cfg.report_history = 1 << 16;
    Collect host;
    Replica<Collect> r(cfg, host);
    ReferenceReplies expected(cfg);
    FlowConfig fc{.seed = 5, .symbols = 2, .target_live = 300};
    fc.iceberg = 0.2;
    OrderFlow flow(fc);
    std::map<OwnerId, std::uint32_t> requests;
    const auto both = [&](const raft::Entry& e) {
        r.apply(e);
        expected.apply(e);
    };
    both(first_of_leader(7));
    std::mt19937_64 rng(3);
    std::unordered_map<OrderId, OwnerId> owners;
    MatchingEngine shadow(2, 50'000);  // only so that the flow learns what happened
    for (int i = 0; i < 20'000; ++i) {
        raft::Entry e;
        e.command = flow.next();
        shadow.process(e.command, [&](const Event& ev) { flow.observe(ev); });
        if (e.command.owner == 0) e.command.owner = 1;
        e.request = ++requests[e.command.owner];
        both(e);
        if (rng() % 10 == 0) both(e);  // resent
    }
    std::size_t n = 0;
    for (const auto& [id, count] : requests) {
        const auto& want = expected.replies(id);
        const auto& got = r.find(id)->reports;
        ASSERT_EQ(want.size(), got.last()) << "account " << id;
        for (std::uint32_t k = got.oldest(); k <= got.last(); ++k, ++n)
            ASSERT_EQ(0, std::memcmp(&want[k - 1], &got[k], sizeof(ExecReport))) << id << " " << k;
    }
    EXPECT_GT(n, 10'000U);
}

// ---------------- one copy and its clients ----------------

struct Quiet {
    std::uint64_t ms = 1'700'000'000'000;
    void send(const raft::Message&, const raft::Entry*) {}
    WallClock wall() const { return {ms, 34'200'000'000'000}; }
};
struct Person {
    ClientSession session;
    net::ByteBuffer in{1 << 16};
    int seat = -1;
    std::vector<ExecReport> got, status;
    LoginReject refused = LoginReject::None;
    bool in_market = false, alive = true;
    std::vector<ClientSession::Request> again;

    void send_again(const ClientSession::Request& r) { again.push_back(r); }
    void on_login(const net::ClusterLoginReply&) { in_market = true; }
    void on_refused(const net::ClusterLoginReply& r) { refused = r.reason; }
    void on_report(const ExecReport& r) { (r.number != 0 ? got : status).push_back(r); }
};
// A cluster of one is agreed with itself at once, so it shows the session rules alone.
struct Alone {
    raft::SimDisk disk{false};
    Quiet io;
    NodeConfig cfg;
    std::unique_ptr<ClusterNode<raft::SimDisk, Quiet>> node;
    raft::Time now = 0;

    explicit Alone(ReplicaConfig shared = small()) {
        cfg.raft.nodes = 1;
        cfg.shared = std::move(shared);
        cfg.session_timeout_ms = 1000;
        cfg.return_ms = 100;
        start();
    }
    void start() {
        node = std::make_unique<ClusterNode<raft::SimDisk, Quiet>>(cfg, disk, io, now);
        now = node->raft().timer();
        for (int i = 0; i < 3; ++i) node->step(now);
        ASSERT_TRUE(node->ready());
    }
    void login(Person& p, const net::Credentials& who) {
        p.seat = node->connect();
        p.alive = true;
        p.in.clear();
        ASSERT_GE(p.seat, 0);
        const auto m = p.session.login(who);
        (void)node->input(p.seat).append(&m, sizeof m);
        run(p);
    }
    void run(Person& p) {
        for (int i = 0; i < 4; ++i) {
            node->step(now);
            if (p.seat < 0) continue;
            net::ByteBuffer& out = node->output(p.seat);
            if (out.size() != 0) {
                (void)p.in.append(out.data(), out.size());
                out.consume(out.size());
                if (!p.session.read(p.in, p)) p.alive = false;
            }
            for (const auto& r : p.again) (void)node->input(p.seat).append(r.bytes, r.len);
            p.again.clear();
            if (node->wants_close(p.seat)) hang_up(p);
        }
    }
    void hang_up(Person& p) {
        node->disconnected(p.seat);
        p.seat = -1;
        p.alive = false;
    }
    void buy(Person& p, Qty qty, bool arrives = true) {
        net::NewMsg m;
        m.side = Side::Buy;
        m.ord = OrdType::Limit;
        m.qty = qty;
        m.price = kMid;
        const auto* r = p.session.add(m);
        ASSERT_NE(r, nullptr);
        if (arrives) (void)node->input(p.seat).append(r->bytes, r->len);
    }
    void silence(Person& p, raft::Time ns) {
        for (const raft::Time end = now + ns; now < end; now += 10 * kMs) {
            if (p.seat >= 0 && p.alive) node->heard(p.seat);
            run(p);
        }
    }
};

TEST(ClusterSession, WhatWasLostOnTheWayIsSentAgain) {
    Alone x;
    Person p;
    x.login(p, {.account = 1, .keep_orders = true});
    ASSERT_TRUE(p.in_market);
    x.buy(p, 10);
    x.run(p);
    x.buy(p, 20, false);  // never arrives
    x.buy(p, 30, false);
    ASSERT_EQ(p.got.size(), 1U);
    x.hang_up(p);
    x.login(p, {.account = 1, .keep_orders = true});
    ASSERT_EQ(p.got.size(), 3U);
    EXPECT_EQ(p.got[2].last_qty, 30U);
    EXPECT_EQ(x.node->replica().find(1)->open.count, 3U);
}

TEST(ClusterSession, RepliesThatWereLostAreSentAgainAndNothingTradesTwice) {
    Alone x;
    Person p;
    x.login(p, {.account = 1, .keep_orders = true});
    x.buy(p, 10);
    x.buy(p, 20);
    for (int i = 0; i < 3; ++i) x.node->step(x.now);  // done, but nobody read the replies
    x.hang_up(p);
    EXPECT_TRUE(p.got.empty());
    EXPECT_EQ(p.session.waiting(), 2U);
    x.login(p, {.account = 1, .keep_orders = true});
    EXPECT_EQ(p.got.size(), 2U);
    EXPECT_EQ(p.session.waiting(), 0U);
    EXPECT_EQ(x.node->replica().find(1)->open.count, 2U);
}

TEST(ClusterSession, ANewProgramSeesItsOrdersAndGoesOnCounting) {
    Alone x;
    Person first, second;
    x.login(first, {.account = 1, .keep_orders = true});
    x.buy(first, 10);
    x.run(first);
    x.hang_up(first);
    x.login(second, {.account = 1, .keep_orders = true});
    ASSERT_EQ(second.status.size(), 2U);  // one order and the end of the list
    EXPECT_EQ(second.status[0].last_qty, 10U);
    x.buy(second, 5);
    x.run(second);
    ASSERT_EQ(second.got.size(), 1U);
    EXPECT_EQ(second.got[0].number, 2U);
    EXPECT_EQ(second.session.last_request(), 2U);
}

TEST(ClusterSession, TooFarBehindIsSaidAndNotHidden) {
    Alone x;  // keeps 64 reports
    Person p, other;
    x.login(p, {.account = 1, .keep_orders = true});
    x.buy(p, 1);
    x.run(p);
    for (int i = 0; i < 90; ++i) x.buy(p, 1);
    for (int i = 0; i < 3; ++i) x.node->step(x.now);
    x.hang_up(p);
    x.login(p, {.account = 1, .keep_orders = true});
    EXPECT_EQ(p.refused, LoginReject::TooFarBehind);
}

TEST(ClusterSession, WhoLeavesLosesItsOrdersUnlessItAskedToKeepThem) {
    Alone x;
    Person a, b;
    x.login(a, {.account = 1, .keep_orders = false});
    x.login(b, {.account = 2, .keep_orders = true});
    x.buy(a, 10);
    x.buy(b, 10);
    x.run(a);
    x.run(b);
    EXPECT_EQ(x.node->replica().engine().pool().live(), 2U);
    x.hang_up(a);
    x.hang_up(b);
    for (int i = 0; i < 3; ++i) x.node->step(x.now);
    EXPECT_EQ(x.node->replica().find(1)->open.count, 0U);
    EXPECT_EQ(x.node->replica().find(2)->open.count, 1U);
}

TEST(ClusterSession, AfterATakeoverThereIsTimeToComeBack) {
    Alone x;
    Person a, gone;
    x.login(a, {.account = 1});
    x.login(gone, {.account = 2});
    x.buy(a, 10);
    x.buy(gone, 10);
    x.run(a);
    x.run(gone);
    a.seat = gone.seat = -1;
    x.start();  // the program dies and comes back. Its books come from the list
    EXPECT_EQ(x.node->replica().engine().pool().live(), 2U);
    x.login(a, {.account = 1});
    x.silence(a, 200 * kMs);
    EXPECT_EQ(x.node->replica().find(1)->open.count, 1U);
    EXPECT_EQ(x.node->replica().find(2)->open.count, 0U);
}

TEST(ClusterSession, AHeartbeatTellsWhatMayBeForgotten) {
    Alone x;
    Person p;
    x.login(p, {.account = 1});
    x.buy(p, 10);
    x.run(p);
    EXPECT_EQ(p.session.waiting(), 1U);
    x.silence(p, 1000 * kMs);
    EXPECT_EQ(p.session.waiting(), 0U);
    EXPECT_GE(p.seat, 0);
}

TEST(ClusterSession, SilentClientsAreDisconnected) {
    Alone x;
    Person p;
    x.login(p, {.account = 1});
    p.alive = false;  // says nothing more
    x.silence(p, 3000 * kMs);
    EXPECT_LT(p.seat, 0);
    EXPECT_EQ(x.node->stats().timeouts, 1U);
}

TEST(ClusterSession, WrongSecretUnknownNumberAndOldLogin) {
    ReplicaConfig cfg = small();
    cfg.accounts = {{7, "seven", "a-secret-of-sixteen", false}};
    Alone x(cfg);
    Person bad, unknown, good, twice;
    x.login(bad, {.account = 7, .secret = "another-secret-16"});
    EXPECT_EQ(bad.refused, LoginReject::BadCredentials);
    x.login(unknown, {.account = 8, .secret = "a-secret-of-sixteen"});
    EXPECT_EQ(unknown.refused, LoginReject::BadCredentials);
    x.login(good, {.account = 7, .secret = "a-secret-of-sixteen"});
    EXPECT_TRUE(good.in_market);
    x.login(twice, {.account = 7, .secret = "a-secret-of-sixteen"});
    EXPECT_EQ(twice.refused, LoginReject::AlreadyLoggedIn);

    const int seat = x.node->connect();
    const net::LoginMsg old;
    (void)x.node->input(seat).append(&old, sizeof old);
    x.node->step(x.now);
    ASSERT_TRUE(x.node->wants_close(seat));
    const auto r = net::take_message<net::LoginReply>(x.node->output(seat));
    EXPECT_EQ(r.reason, LoginReject::OtherLogin);
}

TEST(ClusterSession, ANumberOutOfOrderEndsTheConnection) {
    Alone x;
    Person p;
    x.login(p, {.account = 1});
    net::NewMsg m;
    m.request = 5;
    m.qty = 1;
    m.price = kMid;
    (void)x.node->input(p.seat).append(&m, sizeof m);
    x.run(p);
    EXPECT_LT(p.seat, 0);
    EXPECT_EQ(x.node->stats().protocol_errors, 1U);
}

TEST(ClusterSession, AFollowerSendsClientsAway) {
    raft::SimDisk disk(false);
    Quiet io;
    NodeConfig cfg;
    cfg.shared = small();
    ClusterNode<raft::SimDisk, Quiet> node(cfg, disk, io, 0);
    raft::Message m{.kind = raft::Kind::Append, .from = 2, .term = 1, .cluster = node.cluster()};
    EXPECT_TRUE(node.on_peer(m, nullptr, 0));
    m.cluster ^= 1;
    EXPECT_FALSE(node.on_peer(m, nullptr, 0));  // other settings: no conversation
    const int seat = node.connect();
    const auto hello = ClientSession().login({.account = 1});
    (void)node.input(seat).append(&hello, sizeof hello);
    node.step(0);
    const auto r = net::take_message<net::ClusterLoginReply>(node.output(seat));
    EXPECT_EQ(r.reason, LoginReject::NotLeader);
    EXPECT_EQ(r.leader, 2);
}

TEST(ClusterSession, DamagedEntriesAreRefused) {
    raft::SimDisk disk(false);
    Quiet io;
    NodeConfig cfg;
    cfg.shared = small();
    ClusterNode<raft::SimDisk, Quiet> node(cfg, disk, io, 0);
    raft::Entry e = first_of_leader(1);
    e.check = e.expected_check(1);
    raft::Message m{.kind = raft::Kind::Append, .from = 1, .term = 1, .count = 1, .cluster = node.cluster()};
    e.command.qty ^= 1;
    EXPECT_FALSE(node.on_peer(m, &e, 0));
    EXPECT_EQ(disk.last(), 0U);
    e.command.qty ^= 1;
    EXPECT_TRUE(node.on_peer(m, &e, 0));
    EXPECT_EQ(disk.last(), 1U);
}

// ---------------- what a client remembers ----------------

TEST(ClientSession, SeesHolesAndRepeats) {
    ClientSession s;
    s.on_login({.last_request = 7, .last_report = 3}, [](const auto&) { FAIL(); });
    ExecReport r;
    r.number = 4;
    EXPECT_EQ(s.on_report(r), ClientSession::Verdict::Deliver);
    EXPECT_EQ(s.on_report(r), ClientSession::Verdict::Seen);
    r.number = 6;
    EXPECT_EQ(s.on_report(r), ClientSession::Verdict::Hole);
    EXPECT_EQ(s.last_report(), 4U);
    ASSERT_NE(s.add(net::CancelMsg{}), nullptr);
    EXPECT_EQ(s.last_request(), 8U);
}

}  // namespace
