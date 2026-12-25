#pragma once
// Shared by the tests of the whole system: an exchange, clients and a trader over
// real loopback sockets. One thread steps everybody in turn, so there are no
// races and a failure can be repeated.
#include <gtest/gtest.h>

#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <random>

#include "le/exchange/exchange.hpp"
#include "le/trading/trader.hpp"

namespace {
using namespace le;
using net::ExecKind;
using net::ExecReport;

constexpr Price kMid = 1'500'000;

struct Client {
    net::OrderClient tcp;
    std::vector<ExecReport> got;
    std::vector<ExecReport> status;  // orders from before the login
    Client(const Exchange& ex, const net::Credentials& who)
        : tcp({"127.0.0.1", ex.tcp_port()}, who) {}
    void poll() {
        tcp.poll([this](const ExecReport& r) {
            if (r.kind == ExecKind::EndOfStatus) return;
            (r.kind == ExecKind::OrderStatus ? status : got).push_back(r);
        });
    }
    void buy(std::uint64_t token, Qty q, Price p, OrdType t = OrdType::Limit, SymbolId s = 0) {
        tcp.send_new(token, s, Side::Buy, t, q, p);
    }
    void sell(std::uint64_t token, Qty q, Price p, OrdType t = OrdType::Limit, SymbolId s = 0) {
        tcp.send_new(token, s, Side::Sell, t, q, p);
    }
};

ExchangeConfig small_config() {
    ExchangeConfig cfg;
    cfg.feed_a = cfg.feed_b = {"127.0.0.1", 9};  // replaced where a test listens
    cfg.symbols = {"AAPL", "MSFT"};
    cfg.max_orders = 20'000;
    cfg.max_open_per_account = 2'000;
    // Tests may be paused for a long time on a busy machine, and they flood.
    cfg.session_timeout_ms = 60'000;
    cfg.messages_per_second = 0;
    cfg.history_messages = 1 << 17;
    cfg.heartbeat_ns = 1'000'000;
    return cfg;
}
[[maybe_unused]] TraderConfig trader_config(Qty quote_qty) {
    TraderConfig cfg;
    cfg.feed_a = cfg.feed_b = {"127.0.0.1", 0};
    cfg.max_orders = 20'000;
    cfg.maker.quote_qty = quote_qty;
    cfg.risk.messages_per_second = 1e6;
    cfg.risk.burst = 1000;
    cfg.stale_ns = 60'000'000'000;  // tests may be paused for a long time on a busy machine
    return cfg;
}

// Everything that takes part, stepped round-robin.
struct Rig {
    std::unique_ptr<Exchange> ex;
    std::unique_ptr<Trader> trader;
    std::deque<Client> clients;
    OwnerId last_account = 100;

    explicit Rig(const ExchangeConfig& cfg) : ex(std::make_unique<Exchange>(cfg)) {}
    // The trader opens its feed sockets first, then the exchange learns the ports.
    Rig(ExchangeConfig cfg, const TraderConfig& tc) : trader(std::make_unique<Trader>(tc)) {
        cfg.feed_a.port = trader->feed_a_port();
        cfg.feed_b.port = trader->feed_b_port();
        ex = std::make_unique<Exchange>(cfg);
        connect_trader();
    }
    void connect_trader() {
        trader->connect({"127.0.0.1", ex->tcp_port()}, {"127.0.0.1", ex->retransmit_port()});
    }
    Client& client() { return client({.account = ++last_account}); }  // somebody new
    Client& client(const net::Credentials& who) { return clients.emplace_back(*ex, who); }

    void step() {
        ex->io_poll();
        while (ex->match_poll()) {}
        ex->io_poll();
        if (trader) trader->poll();
        for (auto& c : clients) c.poll();
    }
    // The time limit only matters when something is broken.
    bool until(const std::function<bool()>& ok, std::uint64_t limit_ns = 20'000'000'000) {
        const std::uint64_t end = mono_ns() + limit_ns;
        while (!ok()) {
            if (mono_ns() > end) return false;
            step();
        }
        return true;
    }
    bool trader_caught_up() const {
        return trader->receiver().expected() == ex->next_sequence() && !trader->receiver().in_gap();
    }
};

using Line = std::tuple<Price, OrderId, Qty>;
[[maybe_unused]] std::vector<Line> orders_of(const Book* book, Side side, const OrderPool& pool) {
    std::vector<Line> v;
    if (book == nullptr) return v;
    book->side(side).for_each([&](std::int32_t key, const Level& l) {
        for (OrderIdx i = l.head; i != kNil; i = pool[i].next)
            v.emplace_back(key_to_price(side, key), pool[i].id, pool[i].qty);
        return true;
    });
    return v;
}
// Same orders, same sizes, same queue positions, on every level.
[[maybe_unused]] void expect_same_books(const Exchange& ex, const Trader& t) {
    for (std::size_t s = 0; s < ex.engine().symbols(); ++s)
        for (const Side side : {Side::Buy, Side::Sell}) {
            const auto sym = static_cast<SymbolId>(s);
            EXPECT_EQ(orders_of(&ex.engine().book(sym), side, ex.engine().pool()),
                      orders_of(t.book().book(locate_of(sym)), side, t.book().pool()))
                << "symbol " << s << " side " << int(index_of(side));
        }
    const auto& st = t.book().stats();
    EXPECT_EQ(st.unknown_order + st.inconsistent + st.capacity_drops, 0U);
    EXPECT_EQ(t.stats().bad_messages + t.stats().bad_packets, 0U);
}

// Trades at random, and keeps score of its shares and money.
struct RandomPlayer {
    Client* c;
    std::mt19937_64 rng;
    std::vector<OrderId> resting;
    std::size_t seen = 0;
    std::int64_t shares[2] = {0, 0}, cash = 0;

    RandomPlayer(Client& client, std::uint64_t seed) : c(&client), rng(seed) {}
    void act() {
        catch_up();
        const auto r = rng() % 100;
        const OrderId any = resting.empty() ? 0 : resting[rng() % resting.size()];
        const Price near = kMid + static_cast<Price>(rng() % 21) * 100 - 1000;
        const Qty qty = 100 * static_cast<Qty>(1 + rng() % 5);
        if (any && r < 25) return void(c->tcp.send_cancel(1, any));
        if (any && r < 35) return void(c->tcp.send_replace(2, any, qty, near));
        const Side side = rng() % 2 ? Side::Buy : Side::Sell;
        const Price away = static_cast<Price>(rng() % 15) * 100 - 100;
        c->tcp.send_new(3, static_cast<SymbolId>(rng() % 2), side, r < 50 ? OrdType::Ioc : OrdType::Limit,
                        qty, side == Side::Buy ? kMid - away : kMid + away);
    }
    void catch_up() {
        for (; seen < c->got.size(); ++seen) {
            const ExecReport& r = c->got[seen];
            if (r.kind == ExecKind::Accepted) resting.push_back(r.order_id);
            if (r.kind == ExecKind::Replaced && r.new_order_id != r.order_id) {
                std::erase(resting, r.order_id);
                resting.push_back(r.new_order_id);
            }
            if (r.kind == ExecKind::Canceled || (r.kind == ExecKind::Fill && r.leaves == 0))
                std::erase(resting, r.order_id);
            if (r.kind == ExecKind::Fill) {
                const std::int64_t sign = r.side == Side::Buy ? 1 : -1;
                shares[r.symbol] += sign * r.last_qty;
                cash -= sign * static_cast<std::int64_t>(r.price) * r.last_qty;
            }
        }
    }
};

[[maybe_unused]] std::string temp_file(const char* name) {
    const auto p = std::filesystem::temp_directory_path() /
                   ("le_" + std::to_string(::getpid()) + "_" + name);
    std::filesystem::remove(p);
    return p.string();
}
[[maybe_unused]] std::uint64_t replay_hash(const std::string& path) {
    const JournalReader r(path);
    MatchingEngine e(r.n_symbols(), r.max_orders());
    for (const JournalRecord& rec : r.records()) replay_command(e, rec.command, [](const Event&) {});
    return e.state_hash();
}

// A connection made by hand, for sending what OrderClient never would.
[[maybe_unused]] net::Fd raw_login(const Exchange& ex, OwnerId account = 77) {
    net::Fd fd = net::tcp_connect({"127.0.0.1", ex.tcp_port()});
    net::LoginMsg m;
    m.account = account;
    m.secret_len = net::kMinSecret;
    EXPECT_EQ(::send(fd.get(), &m, sizeof m, 0), static_cast<ssize_t>(sizeof m));
    return fd;
}
}  // namespace
