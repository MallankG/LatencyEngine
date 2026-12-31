// Joining late with the help of the snapshot service.
#include "system_rig.hpp"

namespace {
// The feeds are plain UDP here, so each has one listener: the service gets feed A
// and the trader feed B. (With multicast everybody gets both.)
struct LateRig {
    TraderConfig tc = trader_config(0);
    std::unique_ptr<SnapshotServer> service;
    std::unique_ptr<Rig> rig;
    std::uint16_t retransmit_port = 0;

    explicit LateRig(std::size_t history = 1 << 17, SnapshotConfig sc = {}) {
        ExchangeConfig cfg = small_config();
        cfg.history_messages = history;
        cfg.accounts.push_back({1, "late", net::kDemoSecret, false});
        for (OwnerId id = 101; id <= 120; ++id)
            cfg.accounts.push_back({id, "p" + std::to_string(id), net::kDemoSecret, false});
        cfg.accounts.push_back({9, "floor", net::kDemoSecret, true});
        // Reserve a retransmit port: the service must know it before the exchange starts.
        cfg.retransmit.port = retransmit_port = net::local_port(net::udp_receiver({"127.0.0.1", 0}));
        sc.feed_a = sc.feed_b = {"127.0.0.1", 0};
        sc.retransmit = {cfg.retransmit};
        sc.max_orders = 20'000;
        sc.min_interval_ns = 1'000'000;
        service = std::make_unique<SnapshotServer>(sc);
        cfg.feed_a.port = service->feed_a_port();
        tc.feed_b.port = cfg.feed_b.port = net::local_port(net::udp_receiver({"127.0.0.1", 0}));
        rig = std::make_unique<Rig>(cfg);
        tc.login.account = 1;
        tc.snapshot = net::Endpoint{"127.0.0.1", service->tcp_port()};
    }
    void step() {
        service->poll();
        rig->step();
    }
    bool until(const std::function<bool()>& ok) {
        const std::uint64_t end = mono_ns() + 20'000'000'000;
        while (!ok()) {
            if (mono_ns() > end) return false;
            step();
        }
        return true;
    }
    void start_trader() {
        rig->trader = std::make_unique<Trader>(tc);
        rig->connect_trader();
    }
};
void trade(LateRig& r, RandomPlayer& p, int rounds) {
    for (int i = 0; i < rounds; ++i) {
        p.act();
        r.step();
    }
}

TEST(Snapshot, LateTraderHasTheSameBooks) {
    LateRig r;
    RandomPlayer p(r.rig->client(), 5);
    trade(r, p, 5'000);
    r.start_trader();
    trade(r, p, 2'000);  // the market does not wait for us
    ASSERT_TRUE(r.until([&] { return r.rig->trader_caught_up(); }));
    EXPECT_GT(r.rig->trader->stats().snapshot_messages, 20U);
    EXPECT_GT(r.rig->ex->engine().pool().live(), 20U);
    expect_same_books(*r.rig->ex, *r.rig->trader);
    EXPECT_EQ(r.service->stats().served, 1U);
}

TEST(Snapshot, JoiningDuringAnAuctionWithIcebergs) {
    LateRig r;
    Client& floor = r.rig->client({.account = 9});
    RandomPlayer p(r.rig->client(), 5);
    trade(r, p, 1'000);
    floor.tcp.send_operator(net::MsgType::StartAuction, 1, pad_ticker("AAPL"));
    for (std::uint64_t i = 0; i < 20; ++i) {
        p.c->tcp.send_new(i, 0, i % 2 ? Side::Buy : Side::Sell, OrdType::Limit, 1'000, kMid, 100);
        p.c->tcp.send_new(i, 1, i % 2 ? Side::Buy : Side::Sell, OrdType::Limit, 1'000, kMid, 100);
    }
    ASSERT_TRUE(r.until([&] { return floor.got.size() == 1; }));
    for (int i = 0; i < 100; ++i) r.step();
    r.start_trader();
    ASSERT_TRUE(r.until([&] { return r.rig->trader_caught_up(); }));
    EXPECT_GT(r.rig->trader->stats().snapshot_messages, 20U);
    EXPECT_FALSE(r.rig->trader->book().trading(1));
    EXPECT_TRUE(r.rig->trader->book().trading(2));
    expect_same_books(*r.rig->ex, *r.rig->trader);  // visible shares only
}

// Impossible without the service: the exchange has forgotten the beginning.
TEST(Snapshot, WorksAfterTheHistoryWasOverwritten) {
    constexpr std::size_t kHistory = 1 << 9;
    LateRig r(kHistory);
    RandomPlayer p(r.rig->client(), 6);
    trade(r, p, 5'000);
    ASSERT_GT(r.rig->ex->next_sequence(), 5 * kHistory);
    r.start_trader();
    trade(r, p, 1'000);
    ASSERT_TRUE(r.until([&] { return r.rig->trader_caught_up(); }));
    EXPECT_GT(r.rig->trader->stats().snapshot_messages, 20U);
    expect_same_books(*r.rig->ex, *r.rig->trader);
}

TEST(Snapshot, WithoutTheServiceRetransmissionDoesTheJob) {
    for (const bool dead : {true, false}) {  // nobody listens / somebody who never answers
        LateRig r;
        RandomPlayer p(r.rig->client(), 7);
        trade(r, p, 3'000);
        const net::Fd mute = net::tcp_listen({"127.0.0.1", 0});
        r.tc.snapshot->port = net::local_port(mute);
        if (dead) r.tc.snapshot->port = net::local_port(net::tcp_listen({"127.0.0.1", 0}));
        r.tc.snapshot_timeout_ns = 50'000'000;
        r.start_trader();
        ASSERT_TRUE(r.until([&] { return r.rig->trader->receiver().expected() > 1 && r.rig->trader_caught_up(); }));
        EXPECT_EQ(r.rig->trader->stats().snapshot_messages, 0U);
        expect_same_books(*r.rig->ex, *r.rig->trader);
    }
}

TEST(Snapshot, SlowAndHostileClientsDoNotHurt) {
    SnapshotConfig sc;
    sc.client_timeout_ns = 1'000'000'000;
    LateRig r(1 << 17, sc);
    RandomPlayer p(r.rig->client(), 8);
    // Much to send, so that it cannot all hide in the socket buffers.
    for (OwnerId who = 0; who < 8; ++who) {
        Client& c = r.rig->client();
        for (std::uint64_t i = 0; i < 1900; ++i) c.buy(i, 100, kMid - 50'000);
        ASSERT_TRUE(r.until([&] { return c.got.size() == 1900; }));
    }
    const net::Endpoint at{"127.0.0.1", r.service->tcp_port()};
    std::vector<net::Fd> bad;
    for (std::size_t i = 0; i < SnapshotServer::kMaxClients + 4; ++i) {
        net::Fd fd = net::make_socket(SOCK_STREAM);
        net::hint_option(fd, SOL_SOCKET, SO_RCVBUF, 2048);  // before connecting: a tiny window
        const sockaddr_in a = net::to_sockaddr(at);
        (void)!::connect(fd.get(), net::as_sockaddr(a), sizeof a);
        bad.push_back(std::move(fd));
    }
    trade(r, p, 500);
    const std::vector<char> noise(1 << 16, 'x');
    for (const auto& fd : bad) (void)!::send(fd.get(), noise.data(), noise.size(), MSG_NOSIGNAL);
    bad[3].reset();
    trade(r, p, 2'000);
    EXPECT_EQ(r.service->stats().refused, 4U);
    EXPECT_LE(r.service->stats().snapshots, 4U);  // shared, not one for each
    ASSERT_TRUE(r.until([&] { return r.service->expected() == r.rig->ex->next_sequence(); }));

    // They all sit there without reading, until the time limit throws them out.
    ASSERT_TRUE(r.until([&] { return r.service->stats().cut_off + r.service->stats().served >=
                                     SnapshotServer::kMaxClients; }));
    EXPECT_GT(r.service->stats().cut_off, 10U);
    r.start_trader();
    ASSERT_TRUE(r.until([&] { return r.rig->trader_caught_up(); }));
    EXPECT_GT(r.rig->trader->stats().snapshot_messages, 15'000U);
    expect_same_books(*r.rig->ex, *r.rig->trader);
}

// What a wrong or dying server could send must be refused as a whole.
TEST(Snapshot, BrokenAnswersAreRefused) {
    std::vector<std::uint8_t> good(kSnapshotHeader);
    std::memcpy(good.data(), kSnapshotMagic, 8);
    std::memcpy(good.data() + 8, "SESSION001", 10);
    itch::store_be<std::uint64_t>(good.data() + 18, 7);
    itch::store_be<std::uint64_t>(good.data() + 26, 2);
    for (int i = 0; i < 2; ++i) {
        good.insert(good.end(), {0, 19});
        good.resize(good.size() + 19);
    }
    itch::store_be<std::uint64_t>(good.data() + 34, good.size() - kSnapshotHeader);
    const net::Fd listener = net::tcp_listen({"127.0.0.1", 0});
    const auto result = [&](const std::vector<std::uint8_t>& bytes, std::uint32_t max_orders = 100) {
        SnapshotClient c({"127.0.0.1", net::local_port(listener)}, max_orders);
        net::Fd server;
        while (!server) server = net::Fd(::accept(listener.get(), nullptr, nullptr));
        std::size_t sent = 0;
        while (sent < bytes.size() && c.poll() == SnapshotClient::Status::Working) {
            const ssize_t n = ::send(server.get(), bytes.data() + sent, bytes.size() - sent,
                                     MSG_NOSIGNAL | MSG_DONTWAIT);
            if (n > 0) sent += static_cast<std::size_t>(n);
        }
        server.reset();
        while (c.poll() == SnapshotClient::Status::Working) {}
        return c.poll() == SnapshotClient::Status::Complete;
    };
    EXPECT_TRUE(result(good));
    for (std::size_t n = 0; n < good.size(); ++n)
        EXPECT_FALSE(result({good.begin(), good.begin() + static_cast<std::ptrdiff_t>(n)})) << n;
    for (const std::size_t at : {0U, 26U, 33U, 34U, 41U, 42U, 43U, 63U, 64U}) {
        auto bad = good;
        bad[at] ^= 0x41;
        EXPECT_FALSE(result(bad)) << at;
    }
    auto bad = good;
    bad.push_back(0);
    EXPECT_FALSE(result(bad));
    bad.resize(10 << 20);  // endless data: stops at the limit instead of eating all memory
    EXPECT_FALSE(result(bad, 1));
}

TEST(Snapshot, ServiceFollowsARestartedExchange) {
    SnapshotConfig sc;
    sc.session_timeout_ns = 50'000'000;
    LateRig r(1 << 17, sc);
    ASSERT_TRUE(r.until([&] { return r.service->ready(); }));
    ExchangeConfig cfg = small_config();
    cfg.feed_a.port = r.service->feed_a_port();
    cfg.feed_b.port = r.tc.feed_b.port;
    cfg.symbols = {"ZZZ"};
    r.rig = nullptr;  // the old one goes, a new one comes at the same place
    // Same retransmit port as before: the service keeps asking there.
    cfg.retransmit.port = r.retransmit_port;
    std::this_thread::sleep_for(std::chrono::milliseconds(5));  // session names count milliseconds
    r.rig = std::make_unique<Rig>(cfg);
    ASSERT_TRUE(r.until([&] { return r.service->stats().restarts == 1 && r.service->ready(); }));
    EXPECT_EQ(r.service->expected(), r.rig->ex->next_sequence());
}
}  // namespace
