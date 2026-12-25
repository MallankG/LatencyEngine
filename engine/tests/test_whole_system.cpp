// Everything at once: random traders with icebergs, a market maker, auctions,
// lost packets, a crash in the middle of an auction, and a restart.
#include "system_rig.hpp"

namespace {
constexpr OwnerId kFloor = 9;  // account of the market operator

ExchangeConfig full_config(const std::string& journal) {
    ExchangeConfig cfg = small_config();
    cfg.journal_path = journal;
    cfg.drop_a_every = 5;
    cfg.drop_b_every = 7;  // every 35th packet is lost on both feeds
    for (const OwnerId id : {1U, 2U, 3U, 4U, 50U})
        cfg.accounts.push_back({id, "p" + std::to_string(id), net::kDemoSecret, false});
    cfg.accounts.push_back({kFloor, "floor", net::kDemoSecret, true});
    return cfg;
}
TraderConfig maker_config() {
    TraderConfig tc = trader_config(100);
    tc.login.account = 50;
    tc.maker.half_spread = 0;  // quote at the front, to get many fills
    return tc;
}

struct Market {
    Rig rig;
    std::vector<RandomPlayer> players;
    Client& floor;
    std::mt19937_64 rng;

    Market(const ExchangeConfig& cfg, std::uint64_t seed)
        : rig(cfg, maker_config()), floor(rig.client({.account = kFloor})), rng(seed) {
        for (OwnerId i = 1; i <= 4; ++i)  // 1 and 2 keep their orders after a disconnect
            players.emplace_back(rig.client({.account = i, .keep_orders = i <= 2}), seed + i);
    }
    void trade(int rounds) {
        for (int i = 0; i < rounds; ++i) {
            for (RandomPlayer& p : players) {
                p.act();
                if (rng() % 4 != 0) continue;
                // An iceberg close to the middle, so that its tips really trade.
                const Side side = rng() % 2 ? Side::Buy : Side::Sell;
                const Price off = static_cast<Price>(rng() % 6) * 100;
                p.c->tcp.send_new(4, static_cast<SymbolId>(rng() % 2), side, OrdType::Limit,
                                  static_cast<Qty>(300 + rng() % 1000),
                                  side == Side::Buy ? kMid - off : kMid + off,
                                  static_cast<Qty>(20 + rng() % 100));
            }
            rig.step();
        }
    }
    void order(net::MsgType what, const char* ticker, ExecKind answer) {
        const std::size_t before = floor.got.size();
        floor.tcp.send_operator(what, 1, pad_ticker(ticker));
        ASSERT_TRUE(rig.until([&] { return floor.got.size() > before; }));
        EXPECT_EQ(floor.got.back().kind, answer);
    }
    void settle() {
        ASSERT_TRUE(rig.until([&] { return rig.trader_caught_up(); }));
        for (int i = 0; i < 50; ++i) rig.step();
        ASSERT_TRUE(rig.until([&] { return rig.trader_caught_up(); }));
        for (RandomPlayer& p : players) p.catch_up();
    }
    // Shares and money only move from one to another; none may appear or vanish.
    void expect_nothing_lost() {
        std::int64_t shares[2] = {rig.trader->position(), 0}, cash = rig.trader->cash();
        for (const RandomPlayer& p : players) {
            shares[0] += p.shares[0];
            shares[1] += p.shares[1];
            cash += p.cash;
        }
        EXPECT_EQ(shares[0], 0);
        EXPECT_EQ(shares[1], 0);
        EXPECT_EQ(cash, 0);
    }
};

TEST(WholeSystem, IcebergsAndAuctionsKeepEverybodyInAgreement) {
    const std::string journal = temp_file("whole.journal");
    {
        Market m(full_config(journal), 1);
        std::uint64_t auction_shares = 0;
        for (int day = 0; day < 6; ++day) {
            m.trade(400);
            m.order(net::MsgType::StartAuction, "AAPL", ExecKind::AuctionStarted);
            m.settle();
            EXPECT_FALSE(m.rig.trader->book().trading(1));
            EXPECT_TRUE(m.rig.trader->flat_quotes()) << "quotes during an auction";
            m.trade(200);
            m.settle();
            expect_same_books(*m.rig.ex, *m.rig.trader);  // crossed by now, but the same
            EXPECT_TRUE(m.rig.trader->flat_quotes());
            m.order(net::MsgType::Uncross, "AAPL", ExecKind::Uncrossed);
            auction_shares += m.floor.got.back().last_qty;
            m.settle();
            EXPECT_TRUE(m.rig.trader->book().trading(1));
            expect_same_books(*m.rig.ex, *m.rig.trader);
            m.expect_nothing_lost();
        }
        EXPECT_GT(auction_shares, 1'000U);
        EXPECT_GT(m.rig.trader->stats().fills, 10U);
        EXPECT_EQ(m.rig.trader->halt_reason(), nullptr);
        EXPECT_EQ(replay_hash(journal), m.rig.ex->engine().state_hash());

        // The exchange must know the NEWEST id of every iceberg to cancel it.
        for (RandomPlayer& p : m.players)
            for (const OrderId id : p.resting) p.c->tcp.send_cancel(5, id);
        ASSERT_TRUE(m.rig.trader->flat_quotes() || m.rig.until([&] {
            m.rig.trader->risk().kill();
            return m.rig.ex->engine().pool().live() <= 2;
        }));
        m.rig.clients.clear();
        ASSERT_TRUE(m.rig.until([&] { return m.rig.ex->engine().pool().live() <= 2; }))
            << m.rig.ex->engine().pool().live() << " orders nobody can cancel";
    }
    std::filesystem::remove(journal);
}

TEST(WholeSystem, DisconnectAlsoCancelsIcebergs) {
    ExchangeConfig cfg = small_config();
    Rig rig(cfg);
    {
        std::vector<RandomPlayer> players;
        for (std::uint64_t i = 0; i < 4; ++i) players.emplace_back(rig.client(), i);
        std::mt19937_64 rng(3);
        for (int i = 0; i < 2'000; ++i) {
            for (RandomPlayer& p : players) {
                p.act();
                p.c->tcp.send_new(4, 0, rng() % 2 ? Side::Buy : Side::Sell, OrdType::Limit, 500,
                                  kMid + static_cast<Price>(rng() % 5) * 100, 30);
            }
            rig.step();
        }
    }
    ASSERT_GT(rig.ex->engine().pool().live(), 100U);
    rig.clients.clear();  // with replies and commands still on their way
    EXPECT_TRUE(rig.until([&] { return rig.ex->engine().pool().live() == 0; }));
    EXPECT_TRUE(rig.until([&] { return rig.ex->busy_sessions() == 0; }));
}

TEST(WholeSystem, ACrashInTheMiddleOfAnAuction) {
    const std::string journal = temp_file("auction.journal"), copy = temp_file("auction2.journal");
    {
        Market m(full_config(journal), 7);
        m.trade(500);
        m.order(net::MsgType::StartAuction, "AAPL", ExecKind::AuctionStarted);
        m.trade(200);
        std::filesystem::copy_file(journal, copy);  // what `kill -9` leaves behind
    }
    ExchangeConfig cfg = full_config(copy);
    cfg.recover = true;
    {
        Market m(cfg, 8);
        EXPECT_GT(m.rig.ex->recovery().kept, 20U);
        EXPECT_TRUE(m.rig.ex->engine().in_auction(0));
        m.settle();
        EXPECT_FALSE(m.rig.trader->book().trading(1));  // told so in the new session
        EXPECT_TRUE(m.rig.trader->flat_quotes());
        expect_same_books(*m.rig.ex, *m.rig.trader);
        m.trade(100);
        m.order(net::MsgType::Uncross, "AAPL", ExecKind::Uncrossed);
        EXPECT_GT(m.floor.got.back().last_qty, 0U);
        m.trade(300);
        m.settle();
        expect_same_books(*m.rig.ex, *m.rig.trader);
        EXPECT_GT(m.rig.trader->stats().news, 0U);
        EXPECT_EQ(replay_hash(copy), m.rig.ex->engine().state_hash());
    }
    std::filesystem::remove(journal);
    std::filesystem::remove(copy);
}
}  // namespace
