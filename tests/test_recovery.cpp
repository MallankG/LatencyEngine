// Warm restart: a new exchange goes on where the last one stopped.
#include <fstream>
#include <set>

#include "system_rig.hpp"

namespace {

// What a machine finds after `kill -9`: the journal as it was at that moment,
// without any of the work a proper shutdown does.
std::string crash_copy(const std::string& journal, const char* name) {
    const std::string copy = temp_file(name);
    std::filesystem::copy_file(journal, copy);
    return copy;
}

struct Restart {
    ExchangeConfig cfg = small_config();
    explicit Restart(const char* name) { cfg.journal_path = temp_file(name); }
    ~Restart() { std::filesystem::remove(cfg.journal_path); }
};

using Mine = std::vector<std::pair<SymbolId, Line>>;
Mine resting(const Exchange& ex, const std::set<OwnerId>& owners) {
    Mine v;
    const auto& e = ex.engine();
    for (std::size_t s = 0; s < e.symbols(); ++s)
        for (const Side side : {Side::Buy, Side::Sell})
            for (const Line& l : orders_of(&e.book(static_cast<SymbolId>(s)), side, e.pool()))
                if (owners.contains(e.pool()[static_cast<OrderIdx>(std::get<1>(l))].owner))
                    v.emplace_back(static_cast<SymbolId>(s), l);
    return v;
}

void trade_at_random(Rig& rig, int rounds, std::set<OrderId>* ids = nullptr) {
    std::vector<RandomPlayer> players;
    for (OwnerId i = 1; i <= 4; ++i)  // 1 and 2 keep their orders, 3 and 4 do not
        players.emplace_back(rig.client({.account = i, .keep_orders = i <= 2}), 200 + i);
    for (int round = 0; round < rounds; ++round) {
        for (auto& p : players) p.act();
        rig.step();
    }
    for (int i = 0; i < 100; ++i) rig.step();
    if (ids == nullptr) return;
    for (const auto& p : players)
        for (const auto& r : p.c->got) {
            if (r.kind == ExecKind::Accepted) ids->insert(r.order_id);
            if (r.kind == ExecKind::Replaced) ids->insert(r.new_order_id);
        }
}

TEST(Recovery, BooksIdsAndOwnersSurviveACrash) {
    Restart r("crash.journal");
    std::set<OrderId> used;
    Mine kept;
    std::string crashed;
    std::uint64_t journaled = 0;
    {
        Rig rig(r.cfg);
        trade_at_random(rig, 5'000, &used);
        kept = resting(*rig.ex, {1, 2});
        ASSERT_GT(kept.size(), 10U);
        ASSERT_GT(resting(*rig.ex, {3, 4}).size(), 10U);
        journaled = rig.ex->journaled();
        crashed = crash_copy(r.cfg.journal_path, "crash2.journal");
    }
    ExchangeConfig cfg = r.cfg;
    cfg.journal_path = crashed;
    EXPECT_THROW(Exchange{cfg}, std::system_error);  // never without being told to
    cfg.recover = true;
    {
        TraderConfig tc = trader_config(0);  // a trader that joins the new session
        tc.login.account = 50;
        Rig rig(cfg, tc);
        const auto& rec = rig.ex->recovery();
        EXPECT_TRUE(rec.done);
        EXPECT_FALSE(rec.clean);
        EXPECT_EQ(rec.lost, 0U);
        EXPECT_EQ(rec.commands, journaled);
        EXPECT_EQ(rec.kept, kept.size());
        EXPECT_GT(rec.cancelled, 10U);
        EXPECT_EQ(resting(*rig.ex, {1, 2}), kept);  // same orders, ids and queue places
        EXPECT_EQ(rig.ex->engine().pool().live(), kept.size());
        ASSERT_TRUE(rig.until([&] { return rig.trader->receiver().expected() > 1 && rig.trader_caught_up(); }));
        expect_same_books(*rig.ex, *rig.trader);

        Client& one = rig.client({.account = 1, .keep_orders = true});
        Client& three = rig.client({.account = 3});
        ASSERT_TRUE(rig.until([&] { return one.tcp.ready() && three.tcp.ready(); }));
        EXPECT_EQ(one.status.size(), resting(*rig.ex, {1}).size());
        EXPECT_TRUE(three.status.empty());
        ASSERT_FALSE(one.status.empty());
        one.tcp.send_cancel(1, one.status[0].order_id);
        ASSERT_TRUE(rig.until([&] { return one.got.size() == 1; }));
        EXPECT_EQ(one.got[0].kind, ExecKind::Canceled);
        one.tcp.close();
        three.tcp.close();
        ASSERT_TRUE(rig.until([&] { return rig.ex->busy_sessions() == 1; }));  // the trader

        // Trading goes on, and no id is ever used twice.
        std::set<OrderId> fresh;
        trade_at_random(rig, 3'000, &fresh);
        EXPECT_GT(fresh.size(), 1'000U);
        for (const OrderId id : fresh) ASSERT_FALSE(used.contains(id)) << id;
        ASSERT_TRUE(rig.until([&] { return rig.trader_caught_up(); }));
        expect_same_books(*rig.ex, *rig.trader);
        EXPECT_EQ(replay_hash(cfg.journal_path), rig.ex->engine().state_hash());
        kept = resting(*rig.ex, {1, 2});
    }
    {   // And a second time, now after a proper stop.
        Rig rig(cfg);
        EXPECT_TRUE(rig.ex->recovery().clean);
        EXPECT_EQ(resting(*rig.ex, {1, 2}), kept);
        EXPECT_EQ(rig.ex->engine().pool().live(), kept.size());
        EXPECT_EQ(replay_hash(cfg.journal_path), rig.ex->engine().state_hash());
    }
    std::filesystem::remove(crashed);
}

TEST(Recovery, DamagedEndIsCutAtEveryPlace) {
    Restart r("torn.journal");
    {
        Rig rig(r.cfg);
        Client& a = rig.client({.account = 1, .keep_orders = true});
        for (std::uint64_t i = 1; i <= 9; ++i) a.buy(i, 100, kMid);
        ASSERT_TRUE(rig.until([&] { return a.got.size() == 9; }));
        EXPECT_EQ(rig.ex->journaled(), 10U);  // the first one notes keep_orders
    }
    for (std::size_t broken = 0; broken <= 10; ++broken) {
        ExchangeConfig cfg = r.cfg;
        cfg.recover = true;
        cfg.journal_path = crash_copy(r.cfg.journal_path, "torn2.journal");
        if (broken < 10) {
            std::fstream f(cfg.journal_path, std::ios::in | std::ios::out | std::ios::binary);
            f.seekp(static_cast<std::streamoff>(kJournalDataOffset + broken * sizeof(JournalRecord) + 40));
            f.write("half written", 12);
        }
        {
            Rig rig(cfg);
            EXPECT_EQ(rig.ex->recovery().commands, broken);
            EXPECT_EQ(rig.ex->recovery().lost, 10 - broken);
            // Cut before the note: nobody asked to keep anything, so nothing is kept.
            EXPECT_EQ(rig.ex->engine().pool().live(), broken == 0 ? 0 : broken - 1);
            Client& a = rig.client({.account = 1, .keep_orders = true});
            a.buy(50, 100, kMid);
            ASSERT_TRUE(rig.until([&] { return a.got.size() == 1; }));
            EXPECT_EQ(a.status.size(), broken == 0 ? 0 : broken - 1);
        }
        EXPECT_EQ(JournalReader(cfg.journal_path).lost(), 0U);  // repaired
        std::filesystem::remove(cfg.journal_path);
    }
}

TEST(Recovery, KeepOrdersFollowsTheLastLogin) {
    Restart r("keep.journal");
    {
        Rig rig(r.cfg);
        for (const bool keep : {true, false, true}) {
            Client& a = rig.client({.account = 1, .keep_orders = keep});
            Client& b = rig.client({.account = 2, .keep_orders = !keep});
            a.buy(1, 100, kMid);
            b.buy(1, 100, kMid);
            ASSERT_TRUE(rig.until([&] { return a.got.size() == 1 && b.got.size() == 1; }));
            if (rig.clients.size() == 6) break;  // these two are still connected when we stop
            a.tcp.close();
            b.tcp.close();
            ASSERT_TRUE(rig.until([&] { return rig.ex->busy_sessions() == 0; }));
        }
    }
    ExchangeConfig cfg = r.cfg;
    cfg.recover = true;
    const Exchange ex(cfg);
    EXPECT_EQ(resting(ex, {1}).size(), 1U);  // the first was cancelled by the second login's end
    EXPECT_TRUE(resting(ex, {2}).empty());
    EXPECT_EQ(ex.recovery().cancelled, 2U);
}

TEST(Recovery, OrdersOfRemovedAccountsAreCancelled) {
    Restart r("removed.journal");
    const std::string secret(16, 's');
    r.cfg.accounts = {{1, "stays", secret, false}, {2, "goes", secret, false}};
    {
        Rig rig(r.cfg);
        for (const OwnerId id : {1U, 2U}) rig.client({id, secret, true}).buy(1, 100, kMid);
        ASSERT_TRUE(rig.until([&] { return rig.ex->engine().pool().live() == 2; }));
    }
    ExchangeConfig cfg = r.cfg;
    cfg.recover = true;
    cfg.accounts.pop_back();
    Rig rig(cfg);
    EXPECT_EQ(resting(*rig.ex, {1}).size(), 1U);
    EXPECT_EQ(rig.ex->engine().pool().live(), 1U);
    Client& gone = rig.client({2, secret, true});
    ASSERT_TRUE(rig.until([&] { return !gone.tcp.connected(); }));
    EXPECT_EQ(gone.tcp.login_reject(), net::LoginReject::BadCredentials);
}

TEST(Recovery, RefusesWhatDoesNotFit) {
    Restart r("other.journal");
    { const Exchange ex(r.cfg); }
    ExchangeConfig good = r.cfg;
    good.recover = true;
    ExchangeConfig cfg = good;
    cfg.symbols = {"MSFT", "AAPL"};  // the journal knows only numbers: this would swap the books
    EXPECT_THROW(Exchange{cfg}, std::invalid_argument);
    cfg = good;
    cfg.max_orders += 1;
    EXPECT_THROW(Exchange{cfg}, std::invalid_argument);
    {
        const Exchange running(good);
        EXPECT_THROW(Exchange{good}, std::exception);  // somebody is using it
    }
    const Exchange ok(good);
    cfg = good;
    cfg.journal_path = temp_file("first_start.journal");
    {
        const Exchange fresh(cfg);  // nothing there yet: just start
        EXPECT_FALSE(fresh.recovery().done);
    }
    std::filesystem::remove(cfg.journal_path);
}

// A restarted trader finds quotes of its previous life and cleans up first.
TEST(Recovery, TraderCancelsWhatAnEarlierRunLeftBehind) {
    ExchangeConfig cfg = small_config();
    TraderConfig tc = trader_config(100);
    Rig rig(cfg, tc);
    ASSERT_TRUE(rig.until([&] { return rig.trader->orders().ready(); }));
    rig.trader.reset();
    ASSERT_TRUE(rig.until([&] { return rig.ex->busy_sessions() == 0; }));
    Client& before = rig.client({.account = 1, .keep_orders = true});
    before.buy(1, 100, kMid);
    before.sell(2, 200, kMid + 100);
    ASSERT_TRUE(rig.until([&] { return before.got.size() == 2; }));
    before.tcp.close();
    ASSERT_TRUE(rig.until([&] { return rig.ex->busy_sessions() == 0; }));
    rig.trader = std::make_unique<Trader>(tc);
    rig.connect_trader();
    ASSERT_TRUE(rig.until([&] { return rig.trader->orders().ready() && rig.ex->engine().pool().live() == 0; }));
    for (int i = 0; i < 100; ++i) rig.step();
    EXPECT_EQ(rig.trader->risk().open(Side::Buy) + rig.trader->risk().open(Side::Sell), 0);
    EXPECT_TRUE(rig.trader->connected());
}

// After a power failure the journal can miss orders whose ids clients have seen.
// Their ids must stay unused.
template <class Engine>
constexpr bool kCanSkipIds = requires(Engine& e) { e.skip_ids(1U); };

TEST(Recovery, IdsOfLostCommandsAreNotUsedAgain) {
    if (!kCanSkipIds<MatchingEngine>) GTEST_SKIP() << "TODO-merge: MatchingEngine::skip_ids is missing";
    Restart r("ids.journal");
    std::set<OrderId> seen;
    {
        Rig rig(r.cfg);
        Client& a = rig.client({.account = 1, .keep_orders = true});
        for (std::uint64_t i = 1; i <= 20; ++i) a.buy(i, 100, kMid);
        ASSERT_TRUE(rig.until([&] { return a.got.size() == 20; }));
        for (const auto& rep : a.got) seen.insert(rep.order_id);
    }
    std::filesystem::resize_file(r.cfg.journal_path, kJournalDataOffset + 5 * sizeof(JournalRecord));
    r.cfg.recover = true;
    std::uint64_t hash = 0;
    {
        Rig rig(r.cfg);
        Client& a = rig.client({.account = 1, .keep_orders = true});
        for (std::uint64_t i = 1; i <= 20; ++i) a.buy(i, 100, kMid);
        ASSERT_TRUE(rig.until([&] { return a.got.size() == 20; }));
        for (const auto& rep : a.got) EXPECT_FALSE(seen.contains(rep.order_id));
        hash = rig.ex->engine().state_hash();
    }
    EXPECT_EQ(replay_hash(r.cfg.journal_path), hash);  // the jump is in the journal too
}
}  // namespace
