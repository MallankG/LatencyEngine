// Who is who: login, reconnecting, heartbeats, rate limits and the operator.
#include <fstream>
#include <set>

#include "system_rig.hpp"

namespace le {
// Hands events straight to the exchange, as if the engine had made them.
struct ExchangeProbe {
    static void event(Exchange& ex, const Event& e) { ex.on_event(e); }
    static void command_sent(Exchange& ex, OwnerId owner) { ++ex.account_of(owner)->in_flight; }
    static std::uint64_t in_flight(Exchange& ex, OwnerId owner) { return ex.account_of(owner)->in_flight; }
    static std::uint32_t open(Exchange& ex, OwnerId owner) { return ex.account_of(owner)->open.count; }
};
}  // namespace le

namespace {
const std::string kSecretA = "aaaaaaaaaaaaaaaa", kSecretB = "bbbbbbbbbbbbbbbbbbbbbbbb";
const std::string kSecretOp = "0123456789abcdef0123456789abcdef";

ExchangeConfig guarded_config() {
    ExchangeConfig cfg = small_config();
    cfg.accounts = {{1, "alice", kSecretA, false}, {2, "bob", kSecretB, false}, {9, "floor", kSecretOp, true}};
    return cfg;
}
net::LoginReject login_result(Rig& rig, const net::Credentials& who) {
    Client& c = rig.client(who);
    c.buy(1, 100, kMid);  // sent along with the login: must not count if it is refused
    EXPECT_TRUE(rig.until([&] { return !c.tcp.connected() || c.tcp.ready(); }));
    return c.tcp.login_reject();
}

// ---------------- login ----------------

TEST(Login, OnlyTheRightSecretGetsIn) {
    Rig rig(guarded_config());
    using enum net::LoginReject;
    EXPECT_EQ(login_result(rig, {1, kSecretB}), BadCredentials);
    EXPECT_EQ(login_result(rig, {1, "aaaaaaaaaaaaaaab"}), BadCredentials);
    EXPECT_EQ(login_result(rig, {1, kSecretA + "a"}), BadCredentials);
    EXPECT_EQ(login_result(rig, {3, kSecretA}), BadCredentials);  // no such account: same answer
    EXPECT_EQ(login_result(rig, {0, kSecretA}), BadCredentials);
    EXPECT_EQ(rig.ex->io_stats().rejected_logins, 5U);
    EXPECT_EQ(rig.ex->io_stats().commands, 0U);
    EXPECT_EQ(rig.ex->busy_sessions(), 0U);
    EXPECT_EQ(login_result(rig, {1, kSecretA}), None);
    EXPECT_EQ(login_result(rig, {2, kSecretB}), None);
    ASSERT_TRUE(rig.until([&] { return rig.ex->engine().pool().live() == 2; }));
}

TEST(Login, MustComeFirst) {
    Rig rig(guarded_config());
    const net::Fd raw = net::tcp_connect({"127.0.0.1", rig.ex->tcp_port()});
    net::NewMsg m;
    m.qty = 100;
    m.price = kMid;
    ASSERT_EQ(::send(raw.get(), &m, sizeof m, 0), static_cast<ssize_t>(sizeof m));
    net::ByteBuffer in(1024);
    bool alive = true;
    ASSERT_TRUE(rig.until([&] {
        std::size_t got = 0;
        alive = in.fill_from(raw, got);
        return !alive;
    }));
    ASSERT_EQ(net::next_frame(in), net::Frame::Ready);
    const auto r = net::take_message<net::LoginReply>(in);
    EXPECT_EQ(r.type, net::MsgType::LoginRejected);
    EXPECT_EQ(r.reason, net::LoginReject::LoginRequired);
    EXPECT_EQ(rig.ex->io_stats().commands, 0U);
}

TEST(Login, AWildSecretLengthIsJustWrong) {
    Rig rig(guarded_config());
    const net::Fd raw = net::tcp_connect({"127.0.0.1", rig.ex->tcp_port()});
    net::LoginMsg m;
    m.account = 1;
    m.secret_len = 255;
    std::memcpy(m.secret, kSecretA.data(), kSecretA.size());
    ASSERT_EQ(::send(raw.get(), &m, sizeof m, 0), static_cast<ssize_t>(sizeof m));
    ASSERT_TRUE(rig.until([&] { return rig.ex->io_stats().rejected_logins == 1; }));
}

TEST(Login, SecondConnectionIsRefusedAndTheFirstLivesOn) {
    Rig rig(guarded_config());
    Client& first = rig.client({1, kSecretA});
    ASSERT_TRUE(rig.until([&] { return first.tcp.ready(); }));
    EXPECT_EQ(login_result(rig, {1, kSecretA}), net::LoginReject::AlreadyLoggedIn);
    // Without the secret you do not even learn that the account is in use.
    EXPECT_EQ(login_result(rig, {1, kSecretB}), net::LoginReject::BadCredentials);
    first.buy(5, 100, kMid);
    ASSERT_TRUE(rig.until([&] { return first.got.size() == 1; }));
    first.tcp.close();
    ASSERT_TRUE(rig.until([&] { return rig.ex->busy_sessions() == 0; }));
    EXPECT_EQ(login_result(rig, {1, kSecretA}), net::LoginReject::None);
}

TEST(Login, KeptOrdersAreListedAtTheNextLogin) {
    Rig rig(guarded_config());
    Client& a = rig.client({1, kSecretA, true});
    Client& b = rig.client({2, kSecretB});
    a.buy(1, 300, kMid);
    a.sell(2, 200, kMid + 500, OrdType::Limit, 1);
    a.buy(3, 100, kMid - 100);
    b.sell(4, 120, kMid);  // takes 120 of the 300
    ASSERT_TRUE(rig.until([&] { return a.got.size() == 4 && b.got.size() == 2; }));
    EXPECT_TRUE(a.status.empty());
    const OrderId partly = a.got[0].order_id, msft = a.got[1].order_id, gone = a.got[2].order_id;
    a.tcp.send_cancel(5, gone);  // still on its way when we hang up
    a.tcp.close();
    ASSERT_TRUE(rig.until([&] { return rig.ex->busy_sessions() == 1; }));

    Client& again = rig.client({1, kSecretA});  // this time without keeping
    ASSERT_TRUE(rig.until([&] { return again.tcp.ready(); }));
    ASSERT_EQ(again.status.size(), 2U);
    std::map<OrderId, ExecReport> list;
    for (const auto& r : again.status) list[r.order_id] = r;
    ASSERT_TRUE(list.contains(partly) && list.contains(msft));
    EXPECT_EQ(list[partly].leaves, 180U);
    EXPECT_EQ(list[partly].price, kMid);
    EXPECT_EQ(list[partly].side, Side::Buy);
    EXPECT_EQ(list[partly].symbol, 0);
    EXPECT_EQ(list[msft].leaves, 200U);
    EXPECT_EQ(list[msft].price, kMid + 500);
    EXPECT_EQ(list[msft].side, Side::Sell);
    EXPECT_EQ(list[msft].symbol, 1);

    b.tcp.send_cancel(6, partly);  // still not bob's
    again.tcp.send_cancel(7, partly);
    ASSERT_TRUE(rig.until([&] { return b.got.size() == 3 && again.got.size() == 1; }));
    EXPECT_EQ(b.got[2].reason, Reason::UnknownOrder);
    EXPECT_EQ(again.got[0].kind, ExecKind::Canceled);
    EXPECT_EQ(again.got[0].last_qty, 180U);
    // The newest login decides, also about orders that are older than it.
    again.tcp.close();
    ASSERT_TRUE(rig.until([&] { return rig.ex->busy_sessions() == 1; }));
    EXPECT_EQ(rig.ex->engine().pool().live(), 0U);
}

TEST(Login, FillsWhileAwayShowUpInTheStatus) {
    Rig rig(guarded_config());
    Client& a = rig.client({1, kSecretA, true});
    a.buy(1, 300, kMid);
    a.buy(2, 100, kMid + 100);
    ASSERT_TRUE(rig.until([&] { return a.got.size() == 2; }));
    a.tcp.close();
    ASSERT_TRUE(rig.until([&] { return rig.ex->busy_sessions() == 0; }));
    Client& b = rig.client({2, kSecretB});
    b.sell(1, 250, kMid);  // all of the 100, half of the 300
    ASSERT_TRUE(rig.until([&] { return b.got.size() == 3; }));
    Client& again = rig.client({1, kSecretA, true});
    ASSERT_TRUE(rig.until([&] { return again.tcp.ready(); }));
    ASSERT_EQ(again.status.size(), 1U);
    EXPECT_EQ(again.status[0].leaves, 150U);
}

// Reconnect while commands and cancels of the old connection are still under way.
TEST(Login, WaitsForTheEndOfThePreviousConnection) {
    Rig rig(guarded_config());
    Client& a = rig.client({1, kSecretA});
    ASSERT_TRUE(rig.until([&] { return a.tcp.ready(); }));
    for (std::uint64_t i = 0; i < 1000; ++i) a.buy(i, 100, kMid);
    while (rig.ex->io_stats().commands < 1000) rig.ex->io_poll();  // nothing matched yet
    a.tcp.close();
    Client& again = rig.client({1, kSecretA});
    for (int i = 0; i < 100; ++i) {
        rig.ex->io_poll();
        again.poll();
    }
    EXPECT_FALSE(again.tcp.logged_in());
    EXPECT_TRUE(again.tcp.connected());
    again.buy(7, 100, kMid);
    ASSERT_TRUE(rig.until([&] { return again.got.size() == 1; }));
    EXPECT_TRUE(again.status.empty());
    EXPECT_EQ(again.got[0].token, 7U);  // and nothing about the thousand old ones
    EXPECT_EQ(rig.ex->engine().pool().live(), 1U);
}

TEST(Login, ALongStatusListIsNoSlowConsumer) {
    ExchangeConfig cfg = guarded_config();
    cfg.session_output_bytes = 4 * sizeof(ExecReport);
    Rig rig(cfg);
    Client& a = rig.client({1, kSecretA, true});
    for (std::uint64_t i = 0; i < 1500; ++i) {
        a.buy(i, 100, kMid);
        ASSERT_TRUE(rig.until([&] { return a.got.size() == i + 1; }));
    }
    a.tcp.close();
    ASSERT_TRUE(rig.until([&] { return rig.ex->busy_sessions() == 0; }));
    Client& again = rig.client({1, kSecretA, true});
    ASSERT_TRUE(rig.until([&] { return again.tcp.ready() || !again.tcp.connected(); }));
    EXPECT_EQ(again.status.size(), 1500U);
}

// The exchange's own list of open orders against the engine's book.
TEST(Login, StatusEqualsTheBookAfterRandomTrading) {
    Rig rig(small_config());
    std::vector<RandomPlayer> players;
    for (OwnerId i = 1; i <= 3; ++i)
        players.emplace_back(rig.client({.account = i, .keep_orders = true}), 90 + i);
    for (int round = 0; round < 5'000; ++round) {
        for (auto& p : players) p.act();
        rig.step();
    }
    for (auto& p : players) p.c->tcp.close();
    ASSERT_TRUE(rig.until([&] { return rig.ex->busy_sessions() == 0; }));
    std::size_t total = 0;
    for (OwnerId i = 1; i <= 3; ++i) {
        Client& again = rig.client({.account = i, .keep_orders = true});
        ASSERT_TRUE(rig.until([&] { return again.tcp.ready(); }));
        std::set<std::tuple<SymbolId, Side, Price, OrderId, Qty>> told, real;
        for (const auto& r : again.status) told.insert({r.symbol, r.side, r.price, r.order_id, r.leaves});
        const auto& e = rig.ex->engine();
        for (SymbolId s = 0; s < 2; ++s)
            for (const Side side : {Side::Buy, Side::Sell})
                for (const auto& [price, id, qty] : orders_of(&e.book(s), side, e.pool()))
                    if (e.pool()[static_cast<OrderIdx>(id)].owner == i) real.insert({s, side, price, id, qty});
        EXPECT_EQ(told, real);
        total += told.size();
    }
    EXPECT_EQ(total, rig.ex->engine().pool().live());
    EXPECT_GT(total, 20U);
}

// ---------------- the accounts file ----------------

TEST(Accounts, FileFormat) {
    const std::string path = temp_file("accounts.txt");
    const auto load = [&](const std::string& text) {
        std::ofstream(path) << text;
        return load_accounts(path);
    };
    const auto good = load("# comment\n\n1 alice " + kSecretA + "\n 9  floor " + kSecretOp + " operator # x\n");
    ASSERT_EQ(good.size(), 2U);
    EXPECT_EQ(good[0].id, 1U);
    EXPECT_EQ(good[0].name, "alice");
    EXPECT_EQ(good[0].secret, kSecretA);
    EXPECT_FALSE(good[0].is_operator);
    EXPECT_TRUE(good[1].is_operator);
    for (const std::string& bad : std::vector<std::string>{
          "1 alice\n", "x alice " + kSecretA, "0 alice " + kSecretA, "1 alice short", "-1 a " + kSecretA,
          "1 a " + kSecretA + " boss", "1 a " + kSecretA + " operator x", "1 a " + kSecretOp + "x",
          "1 a " + kSecretA + "\n1 b " + kSecretB, "4294967296 a " + kSecretA,
          "1 a " + kSecretA + " operator\n2 b " + kSecretB + " operator"}) {
        try {
            load(bad);
            ADD_FAILURE() << "accepted: " << bad;
        } catch (const std::exception& e) {
            for (const auto& secret : {kSecretA, kSecretB, kSecretOp})
                EXPECT_EQ(std::string(e.what()).find(secret), std::string::npos) << e.what();
        }
    }
    std::filesystem::remove(path);
    EXPECT_THROW(load_accounts(path), std::runtime_error);
}

TEST(Accounts, SameSecret) {
    EXPECT_TRUE(same_secret(kSecretA, kSecretA.data(), kSecretA.size()));
    EXPECT_TRUE(same_secret(kSecretOp, kSecretOp.data(), kSecretOp.size()));
    EXPECT_FALSE(same_secret(kSecretA, kSecretA.data(), kSecretA.size() - 1));
    for (std::size_t i = 0; i < kSecretOp.size(); ++i) {
        std::string s = kSecretOp;
        s[i] = static_cast<char>(s[i] ^ 1);
        EXPECT_FALSE(same_secret(kSecretOp, s.data(), s.size())) << i;
    }
}

// ---------------- heartbeats and timeouts ----------------

TEST(Heartbeat, IdleButAliveStaysAndSilentGoes) {
    ExchangeConfig cfg = guarded_config();
    cfg.session_timeout_ms = 100;
    Rig rig(cfg);
    Client& alive = rig.client({1, kSecretA});
    net::Fd frozen = net::tcp_connect({"127.0.0.1", rig.ex->tcp_port()});  // logs in, then nothing
    net::LoginMsg m;
    m.account = 2;
    m.secret_len = static_cast<std::uint8_t>(kSecretB.size());
    std::memcpy(m.secret, kSecretB.data(), kSecretB.size());
    ASSERT_EQ(::send(frozen.get(), &m, sizeof m, 0), static_cast<ssize_t>(sizeof m));
    net::NewMsg n;
    n.qty = 100;
    n.price = kMid;
    ASSERT_EQ(::send(frozen.get(), &n, sizeof n, 0), static_cast<ssize_t>(sizeof n));
    const net::Fd stranger = net::tcp_connect({"127.0.0.1", rig.ex->tcp_port()});  // never logs in
    alive.buy(1, 100, kMid);
    ASSERT_TRUE(rig.until([&] { return rig.ex->engine().pool().live() == 2; }));

    ASSERT_TRUE(rig.until([&] { return rig.ex->io_stats().timeouts == 2; }));
    ASSERT_TRUE(rig.until([&] { return rig.ex->busy_sessions() == 1; }));
    EXPECT_EQ(rig.ex->engine().pool().live(), 1U);  // the frozen one's order is out
    const std::uint64_t end = mono_ns() + 300'000'000;
    while (mono_ns() < end) rig.step();
    EXPECT_TRUE(alive.tcp.connected());
    EXPECT_EQ(rig.ex->io_stats().timeouts, 2U);
}

TEST(Heartbeat, ClientNoticesADeadExchange) {
    ExchangeConfig cfg = guarded_config();
    cfg.session_timeout_ms = 100;
    Rig rig(cfg);
    Client& a = rig.client({1, kSecretA});
    ASSERT_TRUE(rig.until([&] { return a.tcp.ready(); }));
    // The exchange stands still now. The connection itself stays open.
    const std::uint64_t start = mono_ns();
    while (a.tcp.connected() && mono_ns() < start + 5'000'000'000) a.poll();
    EXPECT_FALSE(a.tcp.connected());
    EXPECT_GE(mono_ns() - start, 80'000'000U);
    EXPECT_STREQ(a.tcp.why_disconnected(), "the exchange went silent");
}

// ---------------- rate limit ----------------

TEST(RateLimit, ExcessHasToWaitAndNothingIsLost) {
    ExchangeConfig cfg = guarded_config();
    cfg.messages_per_second = 1000;
    cfg.message_burst = 50;
    cfg.session_timeout_ms = 100;  // waiting for us must not look like silence
    Rig rig(cfg);
    const std::uint64_t start = mono_ns();
    Client &a = rig.client({1, kSecretA}), &b = rig.client({2, kSecretB});
    for (std::uint64_t i = 0; i < 450; ++i) a.buy(i, 100, kMid);
    b.buy(1, 100, kMid);
    ASSERT_TRUE(rig.until([&] { return b.got.size() == 1; }));
    EXPECT_LT(a.got.size(), 450U);  // b did not have to queue behind a
    ASSERT_TRUE(rig.until([&] { return a.got.size() == 450; }));
    // 50 at once, then 1 per ms.
    EXPECT_GE(mono_ns() - start, 399'000'000U);
    for (std::uint64_t i = 0; i < 450; ++i) {
        ASSERT_EQ(a.got[i].kind, ExecKind::Accepted);
        ASSERT_EQ(a.got[i].token, i);
    }
    EXPECT_EQ(rig.ex->io_stats().timeouts, 0U);
}

// ---------------- the market operator ----------------

TEST(Operator, OnlyTheOperatorAccountAndNothingElse) {
    Rig rig(guarded_config());
    Client &a = rig.client({1, kSecretA}), &op = rig.client({9, kSecretOp});
    a.tcp.send_operator(net::MsgType::StartAuction, 1, pad_ticker("AAPL"));
    op.buy(2, 100, kMid);  // a referee does not play
    op.tcp.send_operator(net::MsgType::StartAuction, 3, pad_ticker("NOPE"));
    op.tcp.send_operator(net::MsgType::StartAuction, 4, pad_ticker("MSFT"));
    ASSERT_TRUE(rig.until([&] { return a.got.size() == 1 && op.got.size() == 3; }));
    EXPECT_EQ(a.got[0].kind, ExecKind::Rejected);
    EXPECT_EQ(a.got[0].reason, Reason::NotAllowed);
    EXPECT_EQ(op.got[0].reason, Reason::NotAllowed);
    EXPECT_EQ(op.got[1].reason, Reason::BadSymbol);
    // TODO-merge: the second half goes away once the engine knows auctions.
    EXPECT_EQ(op.got[2].token, 4U);
    EXPECT_TRUE(op.got[2].kind == ExecKind::AuctionStarted || op.got[2].reason == Reason::BadType);
    EXPECT_EQ(ExchangeProbe::in_flight(*rig.ex, kOperator), 0U);
    EXPECT_EQ(rig.ex->engine().pool().live(), 0U);
    EXPECT_TRUE(a.tcp.connected());
}

// The engine cannot do icebergs and auctions yet. These events follow the
// contract in messages.hpp.
Event event_of(EventType t, OwnerId owner, OrderId id, Qty qty, Qty leaves) {
    Event e;
    e.type = t;
    e.owner = owner;
    e.order_id = id;
    e.qty = qty;
    e.leaves = leaves;
    e.price = kMid;
    e.side = Side::Sell;
    e.token = 99;
    return e;
}
constexpr OrderId id_of(std::uint32_t counter, std::uint32_t slot) { return (OrderId{counter} << 32) | slot; }

TEST(EngineEvents, IcebergShowsItsNextPart) {
    Rig rig(guarded_config());
    Client& a = rig.client({1, kSecretA, true});
    ASSERT_TRUE(rig.until([&] { return a.tcp.ready(); }));
    Exchange& ex = *rig.ex;
    ExchangeProbe::command_sent(ex, 1);
    ExchangeProbe::event(ex, event_of(EventType::Accepted, 1, id_of(1, 1), 250, 250));
    ExchangeProbe::event(ex, event_of(EventType::Rested, 1, id_of(1, 1), 100, 250));  // shows 100
    EXPECT_EQ(ExchangeProbe::in_flight(ex, 1), 0U);

    Event trade = event_of(EventType::Trade, 1, id_of(1, 1), 100, 0);  // tip used up
    trade.other_owner = 2;
    trade.other_id = id_of(2, 2);
    trade.other_leaves = 50;
    ExchangeProbe::command_sent(ex, 1);  // something unrelated is under way all the time
    ExchangeProbe::event(ex, trade);
    Event next = event_of(EventType::Replenished, 1, id_of(1, 1), 100, 150);
    next.other_id = id_of(3, 1);  // may well be the same slot
    ExchangeProbe::event(ex, next);
    trade.order_id = id_of(3, 1);
    trade.qty = 50;
    trade.leaves = 50;
    trade.other_leaves = 0;
    ExchangeProbe::event(ex, trade);
    EXPECT_EQ(ExchangeProbe::in_flight(ex, 1), 1U);

    ASSERT_TRUE(rig.until([&] { return a.got.size() == 4; }));
    EXPECT_EQ(a.got[1].kind, ExecKind::Fill);
    EXPECT_EQ(a.got[1].leaves, 150U);  // hidden shares are still open, so this is not 0
    EXPECT_EQ(a.got[2].kind, ExecKind::Replaced);
    EXPECT_EQ(a.got[2].order_id, id_of(1, 1));
    EXPECT_EQ(a.got[2].new_order_id, id_of(3, 1));
    EXPECT_EQ(a.got[2].leaves, 150U);
    EXPECT_EQ(a.got[2].token, 0U);  // not the taker's token
    EXPECT_EQ(a.got[3].order_id, id_of(3, 1));
    EXPECT_EQ(a.got[3].leaves, 100U);
    EXPECT_EQ(ExchangeProbe::open(ex, 1), 1U);
}

TEST(EngineEvents, AuctionTradesHaveTwoRestingOrders) {
    Rig rig(guarded_config());
    Client &a = rig.client({1, kSecretA}), &b = rig.client({2, kSecretB}), &op = rig.client({9, kSecretOp});
    ASSERT_TRUE(rig.until([&] { return a.tcp.ready() && b.tcp.ready() && op.tcp.ready(); }));
    Exchange& ex = *rig.ex;
    ExchangeProbe::command_sent(ex, kOperator);
    ExchangeProbe::event(ex, event_of(EventType::AuctionStarted, kOperator, 0, 0, 0));
    ExchangeProbe::command_sent(ex, 1);
    ExchangeProbe::command_sent(ex, 2);
    ExchangeProbe::event(ex, event_of(EventType::Rested, 1, id_of(1, 1), 300, 300));
    ExchangeProbe::event(ex, event_of(EventType::Rested, 2, id_of(2, 2), 200, 200));

    ExchangeProbe::command_sent(ex, kOperator);
    Event t = event_of(EventType::Trade, 1, id_of(1, 1), 200, 100);
    t.other_owner = 2;
    t.other_id = id_of(2, 2);
    t.other_leaves = 0;
    t.auction = 1;
    ExchangeProbe::event(ex, t);
    ExchangeProbe::event(ex, event_of(EventType::Uncrossed, kOperator, 0, 200, 0));
    EXPECT_EQ(ExchangeProbe::in_flight(ex, 1), 0U);
    EXPECT_EQ(ExchangeProbe::in_flight(ex, 2), 0U);
    EXPECT_EQ(ExchangeProbe::in_flight(ex, kOperator), 0U);
    EXPECT_EQ(ExchangeProbe::open(ex, 1), 1U);
    EXPECT_EQ(ExchangeProbe::open(ex, 2), 0U);

    ASSERT_TRUE(rig.until([&] { return a.got.size() == 1 && b.got.size() == 1 && op.got.size() == 2; }));
    EXPECT_EQ(a.got[0].kind, ExecKind::Fill);
    EXPECT_EQ(a.got[0].side, Side::Sell);
    EXPECT_EQ(a.got[0].leaves, 100U);
    EXPECT_EQ(b.got[0].kind, ExecKind::Fill);
    EXPECT_EQ(b.got[0].order_id, id_of(2, 2));
    EXPECT_EQ(b.got[0].side, Side::Buy);
    EXPECT_EQ(b.got[0].last_qty, 200U);
    EXPECT_EQ(b.got[0].leaves, 0U);
    EXPECT_EQ(b.got[0].token, 0U);  // the operator's token is nobody's business
    EXPECT_EQ(op.got[0].kind, ExecKind::AuctionStarted);
    EXPECT_EQ(op.got[1].kind, ExecKind::Uncrossed);
    EXPECT_EQ(op.got[1].last_qty, 200U);
    EXPECT_EQ(op.got[1].price, kMid);
}
}  // namespace
