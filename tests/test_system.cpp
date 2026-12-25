// The whole system over real loopback sockets: exchange, clients and trader.
// Except for the last test, one thread steps everybody in turn, so there are no
// races and a failure can be repeated.
#include "system_rig.hpp"

namespace {
// ---------------- order entry ----------------

TEST(System, FillsAreReportedToBothSides) {
    Rig rig(small_config());
    Client &a = rig.client(), &b = rig.client();
    a.sell(11, 300, kMid);
    ASSERT_TRUE(rig.until([&] { return a.got.size() == 1; }));
    const ExecReport acc = a.got[0];
    EXPECT_EQ(acc.kind, ExecKind::Accepted);
    EXPECT_EQ(acc.token, 11U);
    EXPECT_EQ(acc.side, Side::Sell);
    EXPECT_EQ(acc.price, kMid);
    EXPECT_EQ(acc.last_qty, 300U);
    EXPECT_EQ(acc.leaves, 300U);
    EXPECT_NE(acc.order_id, 0U);

    b.buy(22, 500, kMid + 100, OrdType::Ioc);  // takes 300, the rest is cancelled
    ASSERT_TRUE(rig.until([&] { return a.got.size() == 2 && b.got.size() == 3; }));
    const ExecReport maker = a.got[1];
    EXPECT_EQ(maker.kind, ExecKind::Fill);
    EXPECT_EQ(maker.order_id, acc.order_id);
    EXPECT_EQ(maker.token, 0U);  // must not reveal the other client's token
    EXPECT_EQ(maker.side, Side::Sell);
    EXPECT_EQ(maker.price, kMid);
    EXPECT_EQ(maker.last_qty, 300U);
    EXPECT_EQ(maker.leaves, 0U);
    EXPECT_EQ(b.got[0].kind, ExecKind::Accepted);
    const ExecReport taker = b.got[1];
    EXPECT_EQ(taker.kind, ExecKind::Fill);
    EXPECT_EQ(taker.order_id, b.got[0].order_id);
    EXPECT_EQ(taker.token, 22U);
    EXPECT_EQ(taker.side, Side::Buy);
    EXPECT_EQ(taker.price, kMid);  // the resting price, better than asked
    EXPECT_EQ(taker.leaves, 200U);
    EXPECT_EQ(b.got[2].kind, ExecKind::Canceled);
    EXPECT_EQ(b.got[2].reason, Reason::IocRemainder);
    EXPECT_EQ(b.got[2].last_qty, 200U);
    EXPECT_EQ(b.got[2].leaves, 0U);
}

TEST(System, ReplaceReportsOldAndNewId) {
    Rig rig(small_config());
    Client& a = rig.client();
    a.buy(1, 300, kMid);
    ASSERT_TRUE(rig.until([&] { return a.got.size() == 1; }));
    const OrderId id = a.got[0].order_id;
    a.tcp.send_replace(2, id, 100, kMid);  // smaller only: keeps its place and id
    a.tcp.send_replace(3, id, 200, kMid - 100);
    ASSERT_TRUE(rig.until([&] { return a.got.size() == 3; }));
    EXPECT_EQ(a.got[1].kind, ExecKind::Replaced);
    EXPECT_EQ(a.got[1].order_id, id);
    EXPECT_EQ(a.got[1].new_order_id, id);
    EXPECT_EQ(a.got[1].leaves, 100U);
    EXPECT_EQ(a.got[2].kind, ExecKind::Replaced);
    EXPECT_EQ(a.got[2].order_id, id);
    EXPECT_NE(a.got[2].new_order_id, id);
    EXPECT_EQ(a.got[2].price, kMid - 100);
    EXPECT_EQ(a.got[2].leaves, 200U);
    a.tcp.send_cancel(4, a.got[2].new_order_id);
    ASSERT_TRUE(rig.until([&] { return a.got.size() == 4; }));
    EXPECT_EQ(a.got[3].kind, ExecKind::Canceled);
    EXPECT_EQ(a.got[3].reason, Reason::UserRequest);
    EXPECT_EQ(a.got[3].token, 4U);
    EXPECT_EQ(rig.ex->engine().pool().live(), 0U);
}

TEST(System, RejectsSayWhy) {
    Rig rig(small_config());
    Client &a = rig.client(), &b = rig.client();
    a.buy(1, 100, kMid);
    ASSERT_TRUE(rig.until([&] { return a.got.size() == 1; }));
    b.tcp.send_cancel(7, a.got[0].order_id);  // somebody else's order
    b.buy(8, 0, kMid);
    b.buy(9, 100, kMid, OrdType::Limit, 99);
    b.sell(10, 100, kMid, OrdType::PostOnly);
    ASSERT_TRUE(rig.until([&] { return b.got.size() == 4; }));
    const Reason want[] = {Reason::UnknownOrder, Reason::BadQty, Reason::BadSymbol, Reason::WouldCross};
    for (std::size_t i = 0; i < 4; ++i) {
        EXPECT_EQ(b.got[i].kind, ExecKind::Rejected);
        EXPECT_EQ(b.got[i].token, 7 + i);
        EXPECT_EQ(b.got[i].reason, want[i]) << net::reason_name(b.got[i].reason);
    }
    EXPECT_EQ(rig.ex->engine().pool().live(), 1U);
}

TEST(System, OpenOrderLimitPerSession) {
    ExchangeConfig cfg = small_config();
    cfg.max_open_per_account = 5;
    Rig rig(cfg);
    Client &a = rig.client(), &b = rig.client();
    for (std::uint64_t i = 1; i <= 8; ++i) a.buy(i, 100, kMid);  // all in one go
    b.buy(1, 100, kMid);  // others are not affected
    ASSERT_TRUE(rig.until([&] { return a.got.size() == 8 && b.got.size() == 1; }));
    EXPECT_EQ(b.got[0].kind, ExecKind::Accepted);
    int accepted = 0;
    for (const auto& r : a.got) {
        if (r.kind == ExecKind::Accepted) ++accepted;
        else EXPECT_EQ(r.reason, net::kTooManyOrders);
    }
    EXPECT_EQ(accepted, 5);
    a.tcp.send_cancel(9, a.got.back().order_id);
    ASSERT_TRUE(rig.until([&] { return a.got.size() == 9; }));
    a.buy(10, 100, kMid);  // there is room again
    ASSERT_TRUE(rig.until([&] { return a.got.size() == 10; }));
    EXPECT_EQ(a.got[9].kind, ExecKind::Accepted);
}

TEST(System, SessionLimitAndSlotReuse) {
    Rig rig(small_config());
    for (std::uint32_t i = 0; i < Exchange::kMaxSessions; ++i) rig.client();
    ASSERT_TRUE(rig.until([&] { return rig.ex->busy_sessions() == Exchange::kMaxSessions; }));
    Client& extra = rig.client();
    ASSERT_TRUE(rig.until([&] { return !extra.tcp.connected(); }));
    EXPECT_EQ(rig.ex->io_stats().refused_sessions, 1U);
    rig.clients[3].tcp.close();
    ASSERT_TRUE(rig.until([&] { return rig.ex->busy_sessions() == Exchange::kMaxSessions - 1; }));
    Client& next = rig.client();
    next.buy(1, 100, kMid);
    ASSERT_TRUE(rig.until([&] { return next.got.size() == 1; }));
    EXPECT_EQ(next.got[0].kind, ExecKind::Accepted);
}

TEST(System, CancelOnDisconnect) {
    Rig rig(small_config());
    Client &a = rig.client(), &b = rig.client();
    for (std::uint64_t i = 0; i < 50; ++i) a.buy(i, 100, kMid - static_cast<Price>(i) * 100);
    b.buy(1, 100, kMid);
    ASSERT_TRUE(rig.until([&] { return a.got.size() == 50 && b.got.size() == 1; }));
    ASSERT_EQ(rig.ex->engine().pool().live(), 51U);
    // These are still on the wire when the connection closes. They reach the book
    // after the client is gone and must not stay there.
    for (std::uint64_t i = 0; i < 20; ++i) a.sell(i, 100, kMid + 500);
    a.tcp.send_replace(1, a.got[3].order_id, 300, kMid - 700);  // changes an id behind our back
    a.tcp.close();
    ASSERT_TRUE(rig.until([&] { return rig.ex->busy_sessions() == 1; }));
    EXPECT_EQ(rig.ex->engine().pool().live(), 1U);  // only b's order
    // b still owns its order: the freed slot did not mix the two up.
    Client& c = rig.client();
    c.tcp.send_cancel(5, b.got[0].order_id);
    b.tcp.send_cancel(6, b.got[0].order_id);
    ASSERT_TRUE(rig.until([&] { return b.got.size() == 2 && c.got.size() == 1; }));
    EXPECT_EQ(b.got[1].kind, ExecKind::Canceled);
    EXPECT_EQ(c.got[0].kind, ExecKind::Rejected);
}

TEST(System, GarbageGetsDisconnectedAndOrdersCancelled) {
    Rig rig(small_config());
    const net::Fd raw = raw_login(*rig.ex);
    net::NewMsg m;
    m.qty = 100;
    m.price = kMid;
    ASSERT_EQ(::send(raw.get(), &m, sizeof m, 0), static_cast<ssize_t>(sizeof m));
    ASSERT_TRUE(rig.until([&] { return rig.ex->engine().pool().live() == 1; }));
    ASSERT_EQ(::send(raw.get(), "GET / HTTP/1.1\r\n", 16, 0), 16);
    ASSERT_TRUE(rig.until([&] { return rig.ex->busy_sessions() == 0; }));
    EXPECT_EQ(rig.ex->io_stats().protocol_errors, 1U);
    EXPECT_EQ(rig.ex->engine().pool().live(), 0U);
}

TEST(System, SlowConsumerIsCutOff) {
    ExchangeConfig cfg = small_config();
    cfg.session_output_bytes = 16 * sizeof(ExecReport);
    Rig rig(cfg);
    const net::Fd raw = raw_login(*rig.ex);  // never reads
    net::hint_option(raw, SOL_SOCKET, SO_RCVBUF, 4096);
    const std::vector<net::CancelMsg> burst(64);  // each earns a reject
    const auto keep_sending = [&] {
        (void)!::send(raw.get(), burst.data(), burst.size() * sizeof burst[0], MSG_NOSIGNAL);
        return rig.ex->io_stats().slow_consumers == 1;
    };
    EXPECT_TRUE(rig.until(keep_sending));
    EXPECT_TRUE(rig.until([&] { return rig.ex->busy_sessions() == 0; }));
}

// One command that causes more events than the queue holds. With a blocking push
// this would hang, because the same thread also has to empty the queue.
TEST(System, HugeSweepOverflowsTheEventQueueWithoutDeadlock) {
    constexpr std::size_t kOrders = Exchange::kQueue + 5000;
    ExchangeConfig cfg = small_config();
    cfg.max_orders = cfg.max_open_per_account = kOrders + 100;
    cfg.session_output_bytes = 8 << 20;
    Rig rig(cfg);
    Client &a = rig.client(), &b = rig.client();
    for (std::size_t i = 0; i < kOrders; ++i) {
        a.sell(i, 1, kMid);
        if (i % 512 == 0) rig.step();
    }
    ASSERT_TRUE(rig.until([&] { return a.got.size() == kOrders; }));
    b.buy(1, static_cast<Qty>(kOrders), kMid, OrdType::Ioc);
    ASSERT_TRUE(rig.until([&] { return b.got.size() == kOrders + 1 && a.got.size() == 2 * kOrders; }));
    for (std::size_t i = 0; i < kOrders; ++i) {  // in time priority, nothing lost or swapped
        ASSERT_EQ(a.got[kOrders + i].order_id, a.got[i].order_id);
        ASSERT_EQ(b.got[1 + i].leaves, kOrders - 1 - i);
    }
    EXPECT_EQ(rig.ex->engine().pool().live(), 0U);
}

// The matching thread stands still while one client floods the exchange.
TEST(System, FullCommandQueueSlowsClientsDownFairlyAndLosesNothing) {
    constexpr std::size_t kFlood = Exchange::kQueue + 60'000;
    ExchangeConfig cfg = small_config();
    cfg.session_output_bytes = 16 << 20;
    Rig rig(cfg);
    const net::Fd greedy = raw_login(*rig.ex);
    std::vector<net::CancelMsg> flood(kFlood);  // every one gets a reject with its token
    for (std::size_t i = 0; i < kFlood; ++i) flood[i].token = i;
    std::size_t sent = 0;
    const auto push = [&] {
        const auto* p = reinterpret_cast<const std::uint8_t*>(flood.data());
        const ssize_t n = ::send(greedy.get(), p + sent, kFlood * sizeof flood[0] - sent, MSG_NOSIGNAL);
        if (n > 0) sent += static_cast<std::size_t>(n);
    };
    std::vector<std::uint64_t> replies;
    net::ByteBuffer in(1 << 16);
    bool welcomed = false;
    const auto read_replies = [&] {
        std::size_t got = 0;
        in.fill_from(greedy, got);
        if (!welcomed && in.size() >= sizeof(net::LoginReply) + sizeof(ExecReport)) {
            welcomed = true;
            EXPECT_EQ(net::take_message<net::LoginReply>(in).type, net::MsgType::LoginAccepted);
            EXPECT_EQ(net::take_message<ExecReport>(in).kind, ExecKind::EndOfStatus);
        }
        while (welcomed && net::next_frame(in) == net::Frame::Ready)
            replies.push_back(net::take_message<ExecReport>(in).token);
    };

    const auto& stats = rig.ex->io_stats();
    const std::uint64_t end = mono_ns() + 20'000'000'000;
    while (stats.commands < Exchange::kQueue && mono_ns() < end) {
        push();
        rig.ex->io_poll();
    }
    for (int i = 0; i < 100; ++i) {
        push();
        rig.ex->io_poll();  // returns although nobody makes room
    }
    ASSERT_EQ(stats.commands, Exchange::kQueue);  // full, and not one more was taken

    // A polite client arrives while the greedy one still has a long line waiting.
    Client& polite = rig.client();
    for (std::uint64_t i = 0; i < 100; ++i) polite.buy(i, 100, kMid);
    while (polite.got.size() < 100 && mono_ns() < end) {
        push();
        rig.ex->io_poll();
        for (int i = 0; i < 300; ++i) rig.ex->match_poll();
        read_replies();
        polite.poll();
    }
    ASSERT_EQ(polite.got.size(), 100U);
    EXPECT_LT(stats.commands, kFlood);  // did not have to wait for the whole flood

    while (replies.size() < kFlood && mono_ns() < end) {
        push();
        rig.step();
        read_replies();
    }
    ASSERT_EQ(replies.size(), kFlood);
    for (std::size_t i = 0; i < kFlood; ++i) ASSERT_EQ(replies[i], i);  // nothing lost or swapped
}

TEST(System, FullJournalStillAllowsCancels) {
    ExchangeConfig cfg = small_config();
    cfg.max_orders = 10;
    cfg.journal_path = temp_file("full.journal");
    cfg.journal_capacity = 10;
    EXPECT_THROW(Exchange{cfg}, std::invalid_argument);  // no room for anything but cancels
    cfg.journal_capacity = 13;
    {
        Rig rig(cfg);
        Client &a = rig.client(), &b = rig.client();
        for (std::uint64_t i = 1; i <= 5; ++i) a.buy(i, 100, kMid);
        ASSERT_TRUE(rig.until([&] { return a.got.size() == 5; }));
        for (std::size_t i = 0; i < 5; ++i) {
            EXPECT_EQ(a.got[i].kind, i < 3 ? ExecKind::Accepted : ExecKind::Rejected);
            EXPECT_EQ(a.got[i].reason, i < 3 ? Reason::None : net::kJournalFull);
        }
        EXPECT_TRUE(rig.ex->journal_full());
        a.tcp.send_replace(6, a.got[0].order_id, 50, kMid);
        ASSERT_TRUE(rig.until([&] { return a.got.size() == 6; }));
        EXPECT_EQ(a.got[5].reason, net::kJournalFull);
        // Useless cancels, far more than the reserve, must not use it up.
        for (std::uint64_t i = 0; i < 50; ++i) b.tcp.send_cancel(i, a.got[0].order_id);
        ASSERT_TRUE(rig.until([&] { return b.got.size() == 50; }));
        a.tcp.send_cancel(7, a.got[0].order_id);
        ASSERT_TRUE(rig.until([&] { return a.got.size() == 7; }));
        EXPECT_EQ(a.got[6].kind, ExecKind::Canceled);
        EXPECT_EQ(replay_hash(cfg.journal_path), rig.ex->engine().state_hash());
        a.tcp.close();  // cancel-on-disconnect works too
        ASSERT_TRUE(rig.until([&] { return rig.ex->busy_sessions() == 1; }));
        EXPECT_EQ(rig.ex->engine().pool().live(), 0U);
        EXPECT_EQ(rig.ex->journaled(), 6U);  // 3 orders, 3 cancels
        EXPECT_EQ(replay_hash(cfg.journal_path), rig.ex->engine().state_hash());
    }
    std::filesystem::remove(cfg.journal_path);
}

// ---------------- market data ----------------

// The main test: random trading, both feeds losing packets (often the same one),
// a live market maker, and everybody must agree in the end.
TEST(System, TraderBookEqualsExchangeBookDespitePacketLoss) {
    ExchangeConfig cfg = small_config();
    cfg.drop_a_every = 3;
    cfg.drop_b_every = 5;  // so every 15th packet is lost on both
    cfg.journal_path = temp_file("loss.journal");
    {
        TraderConfig tc = trader_config(100);
        tc.retransmit_timeout_ns = 1'000'000;
        tc.maker.half_spread = 0;  // quote at the front, to get many fills
        Rig rig(cfg, tc);
        std::vector<RandomPlayer> players;
        for (std::uint64_t i = 0; i < 3; ++i) players.emplace_back(rig.client(), 70 + i);
        for (int round = 0; round < 6'000; ++round) {
            for (auto& p : players) p.act();
            rig.step();
            if (round % 1000 == 999) {
                ASSERT_TRUE(rig.until([&] { return rig.trader_caught_up(); }));
            }
        }
        // Stop quoting, then compare what is left in the market.
        const auto quiet = [&] {
            for (const auto& p : players)
                if (p.c->got.size() != p.seen) return false;
            return true;
        };
        for (int i = 0; i < 100; ++i) rig.step();
        for (auto& p : players) p.catch_up();
        ASSERT_TRUE(rig.until([&] { return rig.trader_caught_up() && quiet(); }));

        const auto& st = rig.trader->stats();
        EXPECT_GT(rig.ex->io_stats().dropped_a, 500U);
        EXPECT_GT(st.gaps, 50U);
        EXPECT_GT(st.fills, 4U);
        EXPECT_GT(rig.ex->engine().pool().live(), 20U);
        expect_same_books(*rig.ex, *rig.trader);

        // Trading only moves shares and money around, it never creates any.
        std::int64_t aapl = rig.trader->position(), msft = 0, cash = rig.trader->cash();
        for (const auto& p : players) {
            aapl += p.shares[0];
            msft += p.shares[1];
            cash += p.cash;
        }
        EXPECT_EQ(aapl, 0);
        EXPECT_EQ(msft, 0);
        EXPECT_EQ(cash, 0);

        EXPECT_EQ(replay_hash(cfg.journal_path), rig.ex->engine().state_hash());
    }
    std::filesystem::remove(cfg.journal_path);
}

TEST(System, LateJoinerRebuildsTheBookFromRetransmissions) {
    // Find two free ports, then release them until the trader starts.
    TraderConfig tc = trader_config(0);
    {
        const net::Fd a = net::udp_receiver({"127.0.0.1", 0}), b = net::udp_receiver({"127.0.0.1", 0});
        tc.feed_a.port = net::local_port(a);
        tc.feed_b.port = net::local_port(b);
    }
    ExchangeConfig cfg = small_config();
    cfg.feed_a = tc.feed_a;
    cfg.feed_b = tc.feed_b;
    Rig rig(cfg);
    RandomPlayer p(rig.client(), 5);
    for (int i = 0; i < 10'000; ++i) {
        p.act();
        rig.step();
    }
    ASSERT_GT(rig.ex->next_sequence(), 2 * net::MoldReceiver::kMaxRequest);  // needs several requests
    rig.trader = std::make_unique<Trader>(tc);
    rig.connect_trader();
    ASSERT_TRUE(rig.until([&] { return rig.trader->receiver().expected() > 1 && rig.trader_caught_up(); }));
    expect_same_books(*rig.ex, *rig.trader);
    EXPECT_EQ(rig.trader->stats().gaps, 1U);
}

TEST(System, BadRetransmitRequestsAreIgnored) {
    Rig rig(small_config(), trader_config(0));
    ASSERT_TRUE(rig.until([&] { return rig.trader_caught_up(); }));
    const net::Fd fd = net::udp_sender({"127.0.0.1", rig.ex->retransmit_port()});
    std::uint8_t req[64] = {};
    net::write_mold_header(req, {{'w', 'r', 'o', 'n', 'g'}, 1, 5});
    net::udp_send(fd, req, 20);
    net::udp_send(fd, req, 3);
    net::udp_send(fd, req, 64);
    for (int i = 0; i < 200; ++i) rig.step();
    EXPECT_EQ(rig.ex->io_stats().retransmit_requests, 0U);
    EXPECT_EQ(net::udp_recv(fd, req, sizeof req), 0U);
}

// ---------------- the trader against a scripted exchange ----------------

// Plays the exchange's part by hand, so a test can choose the exact order in
// which things happen, including orders that are rare in real life.
struct Script {
    net::Fd listener = net::tcp_listen({"127.0.0.1", 0});
    net::Fd retransmit = net::udp_receiver({"127.0.0.1", 0});
    Trader trader;
    net::Fd feed, tcp;
    net::MoldPacketizer mold{{'S', 'C', 'R', 'I', 'P', 'T', ' ', ' ', ' ', '1'}};
    net::ByteBuffer in{1 << 16};
    std::uint64_t dropped = 0;

    // `left_over`: status reports of orders from an earlier run.
    explicit Script(const TraderConfig& cfg, const std::vector<ExecReport>& left_over = {})
        : trader(cfg), feed(net::udp_sender({"127.0.0.1", trader.feed_a_port()})) {
        trader.connect({"127.0.0.1", net::local_port(listener)}, {"127.0.0.1", net::local_port(retransmit)});
        while (!tcp) tcp = net::Fd(::accept4(listener.get(), nullptr, nullptr, SOCK_NONBLOCK));
        net::set_nodelay(tcp);  // without this, Nagle delays our second report by 40 ms
        const net::LoginReply hello{.account = 1, .timeout_ms = 60'000};
        EXPECT_EQ(::send(tcp.get(), &hello, sizeof hello, 0), static_cast<ssize_t>(sizeof hello));
        for (const ExecReport& r : left_over)
            EXPECT_EQ(::send(tcp.get(), &r, sizeof r, 0), static_cast<ssize_t>(sizeof r));
        report(ExecKind::EndOfStatus, 0, Side::Buy, 0, 0, 0, 0);
        std::uint8_t m[50];
        publish(m, itch::encode_directory(m, 7, "AAPL    ", 0));
    }
    void publish(const std::uint8_t* m, std::size_t n, bool lose = false) {
        const auto send = [&](const std::uint8_t* p, std::size_t len) {
            if (lose) ++dropped;
            else net::udp_send(feed, p, len);
        };
        mold.add(m, n, send);
        mold.flush(send);
    }
    void add(OrderId id, Side side, Qty qty, Price price, bool lose = false) {
        std::uint8_t m[50];
        publish(m, itch::encode_add(m, 7, id, side, qty, "AAPL    ", price, 0), lose);
    }
    void market(Price bid, Price ask) {  // new best prices, 100 shares each
        add(++next_id, Side::Buy, 100, bid);
        add(++next_id, Side::Sell, 100, ask);
    }
    void report(ExecKind kind, std::uint64_t token, Side side, OrderId id, Price price, Qty last,
                Qty leaves, OrderId new_id = 0, Reason why = Reason::None) {
        ExecReport r;
        r.kind = kind;
        r.token = token;
        r.side = side;
        r.order_id = id;
        r.new_order_id = new_id;
        r.price = price;
        r.last_qty = last;
        r.leaves = leaves;
        r.reason = why;
        ASSERT_EQ(::send(tcp.get(), &r, sizeof r, 0), static_cast<ssize_t>(sizeof r));
    }
    // Next thing the trader sends. `within_ms` is only used up when nothing comes.
    std::optional<Command> next(int within_ms = 5000) {
        const std::uint64_t end = mono_ns() + static_cast<std::uint64_t>(within_ms) * 1'000'000;
        for (;;) {
            trader.poll();
            std::size_t got = 0;
            in.fill_from(tcp, got);
            while (net::next_frame(in) == net::Frame::Ready) {
                const auto type = static_cast<net::MsgType>(in.data()[0]);
                if (type == net::MsgType::Login) { (void)net::take_message<net::LoginMsg>(in); continue; }
                if (type == net::MsgType::Heartbeat) { (void)net::take_message<net::HeartbeatMsg>(in); continue; }
                Command c;
                EXPECT_TRUE(net::take_command(in, c));
                return c;
            }
            if (mono_ns() > end) return std::nullopt;
        }
    }
    bool silent() { return !next(20); }

    // Does what a normal exchange would do: feed first, then the reply.
    void obey(const Command& c) {
        std::uint8_t m[50];
        if (c.type != CmdType::New && !own.contains(c.order_id))  // it filled in the meantime
            return report(ExecKind::Rejected, c.token, Side::Buy, c.order_id, c.price, c.qty, 0, 0,
                          Reason::UnknownOrder);
        Own o = c.type == CmdType::New ? Own{c.side, 0, 0} : own.at(c.order_id);
        if (c.type != CmdType::New) {
            publish(m, itch::encode_delete(m, 7, c.order_id, 0));
            own.erase(c.order_id);
        }
        if (c.type == CmdType::Cancel)
            return report(ExecKind::Canceled, c.token, o.side, c.order_id, o.price, o.qty, 0, 0,
                          Reason::UserRequest);
        const OrderId id = ++last_own;
        o.price = c.price;
        o.qty = c.qty;
        own[id] = o;
        add(id, o.side, o.qty, o.price);
        if (c.type == CmdType::New) report(ExecKind::Accepted, c.token, o.side, id, o.price, o.qty, o.qty);
        else report(ExecKind::Replaced, c.token, o.side, c.order_id, o.price, o.qty, o.qty, id);
    }
    void fill(OrderId id, Qty qty, std::uint64_t token = 0) {
        std::uint8_t m[50];
        Own& o = own.at(id);
        o.qty -= qty;
        publish(m, itch::encode_execute(m, 7, id, qty, 1, 0));
        report(ExecKind::Fill, token, o.side, id, o.price, qty, o.qty);
        if (o.qty == 0) own.erase(id);
    }
    // Obey until the trader is content. It must get there quickly, not chase itself.
    void settle() {
        for (int i = 0; i < 20; ++i) {
            const auto c = next(20);
            if (!c) return;
            obey(*c);
        }
        ADD_FAILURE() << "the trader never comes to rest";
    }
    std::int64_t open(Side side) const {
        std::int64_t n = 0;
        for (const auto& [id, o] : own)
            if (o.side == side) n += o.qty;
        return n;
    }
    void expect_risk_matches() {  // shares we count as open = shares really open
        EXPECT_EQ(trader.risk().open(Side::Buy), open(Side::Buy));
        EXPECT_EQ(trader.risk().open(Side::Sell), open(Side::Sell));
    }

    struct Own {
        Side side;
        Price price;
        Qty qty;
    };
    std::map<OrderId, Own> own;  // the trader's orders
    OrderId last_own = 0, next_id = 1000;
};

// Both quotes live: bid id 1 at 149.98, ask id 2 at 150.02.
void open_quotes(Script& s) {
    s.market(kMid - 500, kMid + 500);
    const auto bid = s.next(), ask = s.next();
    ASSERT_TRUE(bid && ask);
    EXPECT_EQ(bid->type, CmdType::New);
    EXPECT_EQ(bid->ord, OrdType::PostOnly);
    EXPECT_EQ(bid->symbol, 6);  // locate 7 on the feed
    EXPECT_EQ(bid->side, Side::Buy);
    EXPECT_EQ(bid->price, kMid - 200);
    EXPECT_EQ(ask->side, Side::Sell);
    EXPECT_EQ(ask->price, kMid + 200);
    s.obey(*bid);
    s.obey(*ask);
    ASSERT_TRUE(s.silent());  // our orders are on the public feed now, and we do not react to ourselves
    ASSERT_FALSE(s.trader.flat_quotes());
}

TEST(TraderScript, FillRacesWithReplace) {
    Script s(trader_config(100));
    open_quotes(s);
    s.add(1500, Side::Sell, 100, kMid + 300);  // the fair price falls: bid moves first
    const auto r = s.next();
    ASSERT_TRUE(r);
    ASSERT_EQ(r->type, CmdType::Replace);
    ASSERT_EQ(r->order_id, 1U);
    // Before the replace arrives somebody sells to us, so there is nothing left to replace.
    s.fill(1, 100);
    s.report(ExecKind::Rejected, r->token, Side::Buy, 1, r->price, 100, 0, 0, Reason::UnknownOrder);
    s.settle();
    EXPECT_EQ(s.trader.position(), 100);
    EXPECT_EQ(s.trader.cash(), -100 * std::int64_t{kMid - 200});
    s.add(9000, Side::Buy, 1, kMid - 5000);  // any packet: time to quote again
    s.settle();
    EXPECT_EQ(s.open(Side::Buy), 100);
    EXPECT_EQ(s.open(Side::Sell), 100);
    s.expect_risk_matches();
}

TEST(TraderScript, PartialFillThenReplaceSucceeds) {
    Script s(trader_config(100));
    open_quotes(s);
    s.add(1500, Side::Sell, 100, kMid + 300);
    const auto r = s.next();
    ASSERT_TRUE(r && r->type == CmdType::Replace);
    s.fill(1, 40);
    s.obey(*r);
    s.fill(s.last_own, 100, r->token);  // and the new one trades at once
    s.settle();
    EXPECT_EQ(s.trader.position(), 140);
    s.add(9000, Side::Buy, 1, kMid - 5000);
    s.settle();
    EXPECT_EQ(s.open(Side::Buy), 100);
    s.expect_risk_matches();
}

TEST(TraderScript, FillRacesWithCancel) {
    Script s(trader_config(100));
    open_quotes(s);
    s.trader.risk().kill();
    s.add(9000, Side::Buy, 1, kMid - 5000);
    for (int i = 0; i < 2; ++i) {
        const auto c = s.next();
        ASSERT_TRUE(c && c->type == CmdType::Cancel);
        const Side side = s.own.at(c->order_id).side;
        s.fill(c->order_id, 100);
        s.report(ExecKind::Rejected, c->token, Side::Buy, c->order_id, 0, 0, 0, 0, Reason::UnknownOrder);
        EXPECT_EQ(s.open(side), 0);
    }
    EXPECT_TRUE(s.silent());
    EXPECT_TRUE(s.trader.flat_quotes());
    EXPECT_EQ(s.trader.position(), 0);
    EXPECT_EQ(s.trader.cash(), 100 * 400);  // bought at 149.98, sold at 150.02
    s.expect_risk_matches();
}

TEST(TraderScript, RejectedNewIsNotRetriedInALoop) {
    Script s(trader_config(100));
    s.market(kMid - 500, kMid + 500);
    for (int i = 0; i < 2; ++i) {
        const auto c = s.next();
        ASSERT_TRUE(c);
        s.report(ExecKind::Rejected, c->token, c->side, 0, c->price, c->qty, 0, 0, Reason::WouldCross);
    }
    EXPECT_TRUE(s.silent());
    EXPECT_EQ(s.trader.stats().rejects, 2U);
    EXPECT_EQ(s.trader.risk().open(Side::Buy), 0);
    s.add(9000, Side::Buy, 1, kMid - 5000);
    EXPECT_TRUE(s.next());  // new information: try again
}

TEST(TraderScript, GapPullsQuotesAndRecoveryBringsThemBack) {
    Script s(trader_config(100));
    open_quotes(s);
    std::uint8_t lost[50];
    const std::size_t len = itch::encode_add(lost, 7, 500, Side::Buy, 100, "AAPL    ", kMid - 600, 0);
    s.publish(lost, len, true);
    s.add(501, Side::Sell, 100, kMid + 600);  // reveals the gap
    for (int i = 0; i < 2; ++i) {
        const auto c = s.next();
        ASSERT_TRUE(c);
        EXPECT_EQ(c->type, CmdType::Cancel);
        s.report(ExecKind::Canceled, c->token, c->order_id == 1 ? Side::Buy : Side::Sell, c->order_id,
                 kMid, 100, 0, 0, Reason::UserRequest);
    }
    EXPECT_TRUE(s.silent());
    EXPECT_TRUE(s.trader.flat_quotes());
    EXPECT_EQ(s.trader.stats().gaps, 1U);

    // Answer the request that must be waiting for us.
    std::uint8_t req[64];
    sockaddr_in from{};
    socklen_t from_len = sizeof from;
    ASSERT_EQ(::recvfrom(s.retransmit.get(), req, sizeof req, 0, reinterpret_cast<sockaddr*>(&from),
                         &from_len), 20);
    const net::MoldHeader h = net::read_mold_header(req);
    EXPECT_EQ(h.count, 1);  // the second one has arrived and is waiting
    net::MoldPacketizer again(h.session, h.sequence);
    const auto send = [&](const std::uint8_t* p, std::size_t n) {
        ::sendto(s.retransmit.get(), p, n, 0, net::as_sockaddr(from), from_len);
    };
    again.add(lost, len, send);
    again.flush(send);
    const auto c = s.next();
    ASSERT_TRUE(c);
    EXPECT_EQ(c->type, CmdType::New);
}

TEST(TraderScript, SilentFeedPullsQuotes) {
    TraderConfig cfg = trader_config(100);
    cfg.stale_ns = 200'000'000;
    Script s(cfg);
    s.market(kMid - 500, kMid + 500);
    const auto bid = s.next(), ask = s.next();
    ASSERT_TRUE(bid && ask);
    s.report(ExecKind::Accepted, bid->token, Side::Buy, 1, bid->price, 100, 100);
    s.report(ExecKind::Accepted, ask->token, Side::Sell, 2, ask->price, 100, 100);
    for (int i = 0; i < 2; ++i) {
        const auto c = s.next();
        ASSERT_TRUE(c);
        EXPECT_EQ(c->type, CmdType::Cancel);
    }
}

TEST(TraderScript, KillSwitchCancelsAndStaysOff) {
    Script s(trader_config(100));
    open_quotes(s);
    EXPECT_FALSE(s.trader.shutdown(1'000'000));  // nobody answers in 1 ms: reports honestly
    for (int i = 0; i < 2; ++i) {
        const auto c = s.next();
        ASSERT_TRUE(c && c->type == CmdType::Cancel);
        s.obey(*c);
    }
    s.market(kMid - 100, kMid + 100);
    EXPECT_TRUE(s.silent());
    EXPECT_TRUE(s.trader.flat_quotes());
    EXPECT_EQ(s.trader.risk().open(Side::Buy) + s.trader.risk().open(Side::Sell), 0);
}

TEST(TraderScript, WrongBookStopsQuotingForGood) {
    for (const int fault : {0, 1, 2}) {
        TraderConfig cfg = trader_config(100);
        if (fault == 0) cfg.max_orders = 4;  // exactly the two orders of each side
        Script s(cfg);
        open_quotes(s);
        EXPECT_EQ(s.trader.halt_reason(), nullptr);
        std::uint8_t m[50];
        if (fault == 0) s.add(9000, Side::Buy, 1, kMid - 5000);                  // does not fit
        if (fault == 1) s.publish(m, itch::encode_delete(m, 7, 12345, 0));        // never existed
        if (fault == 2) s.add(1001, Side::Buy, 1, kMid - 5000);                  // id already used
        for (int i = 0; i < 2; ++i) {
            const auto c = s.next();
            ASSERT_TRUE(c) << fault;
            EXPECT_EQ(c->type, CmdType::Cancel);
            s.obey(*c);
        }
        EXPECT_NE(s.trader.halt_reason(), nullptr);
        s.market(kMid - 300, kMid + 300);
        EXPECT_TRUE(s.silent());
        EXPECT_TRUE(s.trader.flat_quotes());
    }
}

TEST(TraderScript, LostConnectionStopsQuoting) {
    Script s(trader_config(100));
    open_quotes(s);
    s.tcp.reset();
    const std::uint64_t end = mono_ns() + 5'000'000'000;
    while (s.trader.connected() && mono_ns() < end) s.trader.poll();
    ASSERT_FALSE(s.trader.connected());
    const auto sent = s.trader.stats().news + s.trader.stats().replaces;
    s.market(kMid - 100, kMid + 100);
    for (int i = 0; i < 1000; ++i) s.trader.poll();
    EXPECT_TRUE(s.trader.flat_quotes());
    EXPECT_EQ(s.trader.stats().news + s.trader.stats().replaces, sent);
}

// ---------------- the real thing, with threads ----------------

TEST(System, ThreadedStartStop) {
    ExchangeConfig cfg = small_config();
    cfg.drop_a_every = 11;
    cfg.drop_b_every = 7;
    cfg.journal_path = temp_file("threads.journal");
    {
        Rig rig(cfg, trader_config(100));
        rig.ex->start();
        std::atomic<bool> stop{false};
        std::thread trading([&] {
            while (!stop.load(std::memory_order_relaxed))
                if (!rig.trader->poll()) cpu_relax();
        });
        std::vector<RandomPlayer> players;
        for (std::uint64_t i = 0; i < 2; ++i) players.emplace_back(rig.client(), 40 + i);
        for (int i = 0; i < 10'000; ++i)
            for (auto& p : players) {
                p.act();
                p.c->poll();
            }
        rig.ex->stop();  // with orders still in flight
        stop = true;
        trading.join();
        for (const auto& p : players) EXPECT_TRUE(p.c->tcp.connected());

        // The exchange threads are gone; step by hand until the trader has it all.
        ASSERT_TRUE(rig.until([&] { return rig.trader_caught_up(); }));
        // Orders the trader sent in the last moments may still be processed now.
        for (int i = 0; i < 200; ++i) rig.step();
        ASSERT_TRUE(rig.until([&] { return rig.trader_caught_up(); }));
        EXPECT_GT(rig.ex->match_latency().count(), 5'000U);
        expect_same_books(*rig.ex, *rig.trader);
        EXPECT_EQ(replay_hash(cfg.journal_path), rig.ex->engine().state_hash());
    }
    std::filesystem::remove(cfg.journal_path);
}

TEST(System, StopWithoutStartAndTwiceIsFine) {
    Exchange ex(small_config());
    ex.stop();
    ex.start();
    ex.stop();
    ex.stop();
}
}  // namespace
