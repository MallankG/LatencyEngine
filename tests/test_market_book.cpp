// MarketBook: ITCH messages in, order books out.
#include <gtest/gtest.h>

#include <array>
#include <deque>
#include <functional>
#include <map>
#include <random>
#include <unordered_map>
#include <vector>

#include "le/baseline/order_flow.hpp"
#include "le/book/market_book.hpp"
#include "le/match/matching_engine.hpp"

namespace {
using namespace le;

struct Resting {
    OrderId id;
    Qty qty;
    bool operator==(const Resting&) const = default;
};
using SideView = std::vector<std::pair<Price, std::vector<Resting>>>;  // best level first

SideView view(const Book* book, Side side, const OrderPool& pool) {
    SideView out;
    if (!book) return out;
    book->side(side).for_each([&](std::int32_t key, const Level& level) {
        auto& [price, orders] = out.emplace_back(key_to_price(side, key), std::vector<Resting>{});
        for (OrderIdx i = level.head; i != kNil; i = pool[i].next)
            orders.push_back({pool[i].id, pool[i].qty});
        return true;
    });
    return out;
}

// Sends real ITCH bytes, so the codec is part of every test here.
class Feed {
public:
    explicit Feed(std::uint32_t capacity) : book(capacity) {}
    void add(SymbolId s, OrderId id, Side side, Qty q, Price p) {
        send(itch::encode_add(buf_, s, id, side, q, "TEST    ", p, 0));
    }
    void execute(OrderId id, Qty q) { send(itch::encode_execute(buf_, 0, id, q, 1, 0)); }
    void cancel(OrderId id, Qty q) { send(itch::encode_cancel(buf_, 0, id, q, 0)); }
    void erase(OrderId id) { send(itch::encode_delete(buf_, 0, id, 0)); }
    void replace(OrderId a, OrderId b, Qty q, Price p) {
        send(itch::encode_replace(buf_, 0, a, b, q, p, 0));
    }
    void directory(SymbolId s, const char* stock8) {
        send(itch::encode_directory(buf_, s, stock8, 0));
    }
    void system(char code) { send(itch::encode_system(buf_, code, 0)); }

    MarketBook book;

private:
    void send(std::size_t n) {
        book.prefetch_far(buf_, n);  // must never change the result
        book.prefetch_near(buf_, n);
        ASSERT_EQ(book.apply(buf_, n), itch::ParseResult::Ok);
    }
    std::uint8_t buf_[itch::kMaxMessage] = {};
};

TEST(MarketBook, PrefetchIgnoresGarbage) {
    // Prefetch runs before validation, so it sees raw bytes. ASan checks that
    // it never reads past the message.
    Feed f(10);
    f.add(5, 1, Side::Buy, 100, 1'000'000);
    for (const char type : {'A', 'F', 'E', 'D', 'U', 'Z'})
        for (std::size_t len = 0; len <= itch::kMaxMessage; ++len)
            for (const int fill : {0x00, 0x05, 0xFF}) {
                std::vector<std::uint8_t> m(len, static_cast<std::uint8_t>(fill));
                if (len > 0) m[0] = static_cast<std::uint8_t>(type);
                if (len > 2) m[1] = 0, m[2] = 5;  // a stock that has a book
                f.book.prefetch_far(m.data(), len);
                f.book.prefetch_near(m.data(), len);
            }
    EXPECT_EQ(f.book.bbo(5).bid_qty, 100U);
}

TEST(MarketBook, BuildsAndShrinksABook) {
    Feed f(10);
    EXPECT_EQ(f.book.bbo(5), Bbo{});
    EXPECT_EQ(f.book.book(5), nullptr);
    f.add(5, 1, Side::Buy, 100, 10'000);
    f.add(5, 2, Side::Sell, 200, 10'100);
    EXPECT_EQ(f.book.bbo(5), (Bbo{10'000, 10'100, 100, 200}));
    f.execute(1, 40);
    EXPECT_EQ(f.book.bbo(5).bid_qty, 60U);
    f.cancel(2, 50);
    EXPECT_EQ(f.book.bbo(5).ask_qty, 150U);
    f.execute(1, 60);  // the last shares remove the order
    EXPECT_EQ(f.book.bbo(5).bid_qty, 0U);
    f.erase(2);
    EXPECT_EQ(f.book.bbo(5), Bbo{});
    EXPECT_EQ(f.book.pool().live(), 0U);
    EXPECT_EQ(f.book.stats().unknown_order + f.book.stats().inconsistent, 0U);
}

TEST(MarketBook, ReplaceKeepsSideAndSymbolButGoesToTheBack) {
    Feed f(10);
    f.add(7, 1, Side::Sell, 100, 10'000);
    f.add(7, 2, Side::Sell, 100, 10'000);
    f.replace(1, 3, 300, 10'000);  // the message itself carries no side or symbol
    EXPECT_EQ(view(f.book.book(7), Side::Sell, f.book.pool()),
              (SideView{{10'000, {{2, 100}, {3, 300}}}}));
    f.erase(1);
    EXPECT_EQ(f.book.stats().unknown_order, 1U);
}

TEST(MarketBook, UnknownIdsAreCountedAndIgnored) {
    Feed f(10);
    f.execute(9, 1);
    f.cancel(9, 1);
    f.erase(9);
    f.replace(9, 10, 1, 100);
    f.erase(0);
    EXPECT_EQ(f.book.stats().unknown_order, 5U);
    EXPECT_EQ(f.book.pool().live(), 0U);
}

TEST(MarketBook, DuplicatesAndOverExecutionAreInconsistent) {
    Feed f(10);
    f.add(1, 1, Side::Buy, 100, 10'000);
    f.add(1, 1, Side::Sell, 999, 20'000);  // same id again: first one wins
    EXPECT_EQ(f.book.stats().inconsistent, 1U);
    EXPECT_EQ(f.book.bbo(1), (Bbo{10'000, 0, 100, 0}));
    f.add(1, 0, Side::Buy, 100, 10'000);  // id 0 is reserved
    EXPECT_EQ(f.book.stats().inconsistent, 2U);
    f.execute(1, 101);  // more shares than it has: remove it, do not wrap below 0
    EXPECT_EQ(f.book.stats().inconsistent, 3U);
    EXPECT_EQ(f.book.bbo(1), Bbo{});
    EXPECT_EQ(f.book.pool().live(), 0U);
}

TEST(MarketBook, FullPoolDropsAndRecovers) {
    Feed f(2);
    f.add(1, 1, Side::Buy, 1, 100);
    f.add(1, 2, Side::Buy, 1, 100);
    f.add(1, 3, Side::Buy, 1, 100);
    EXPECT_EQ(f.book.stats().capacity_drops, 1U);
    f.replace(1, 4, 1, 200);  // frees one before taking one: fits
    EXPECT_EQ(f.book.stats().capacity_drops, 1U);
    EXPECT_EQ(f.book.bbo(1).bid, 200);
    f.erase(2);
    f.add(1, 5, Side::Buy, 1, 300);
    EXPECT_EQ(f.book.bbo(1).bid, 300);
}

TEST(MarketBook, DirectoryAndSystemEvents) {
    Feed f(2);
    EXPECT_EQ(f.book.find_symbol("AAPL"), 0);
    f.directory(42, "AAPL    ");
    f.directory(65535, "LONGNAME");
    f.system('Q');
    EXPECT_EQ(f.book.find_symbol("AAPL"), 42);
    EXPECT_EQ(f.book.find_symbol("LONGNAME"), 65535);
    EXPECT_EQ(f.book.find_symbol("AAP"), 0);
    EXPECT_EQ(f.book.find_symbol(""), 0);
    EXPECT_EQ(f.book.system_event(), 'Q');
}

// The same rules, written the slow and obvious way.
class ModelBook {
public:
    explicit ModelBook(std::size_t capacity) : capacity_(capacity) {}
    void add(SymbolId s, OrderId id, Side side, Qty q, Price p) {
        if (orders.size() == capacity_) return void(++drops);
        if (id == 0 || orders.contains(id)) return void(++inconsistent);
        orders[id] = {s, side, q, p};
        levels[{s, side}][price_to_key(side, p)].push_back(id);
    }
    void take(OrderId id, Qty q) {
        const auto f = orders.find(id);
        if (f == orders.end()) return void(++unknown);
        inconsistent += q > f->second.qty;
        if (q >= f->second.qty) erase(id);
        else f->second.qty -= q;
    }
    void erase(OrderId id) {
        const auto f = orders.find(id);
        if (f == orders.end()) return void(++unknown);
        auto& side = levels[{f->second.symbol, f->second.side}];
        const auto level = side.find(price_to_key(f->second.side, f->second.price));
        std::erase(level->second, id);
        if (level->second.empty()) side.erase(level);
        orders.erase(f);
    }
    void replace(OrderId a, OrderId b, Qty q, Price p) {
        const auto f = orders.find(a);
        if (f == orders.end()) return void(++unknown);
        const Order o = f->second;
        erase(a);
        add(o.symbol, b, o.side, q, p);
    }
    SideView side_view(SymbolId s, Side side) {
        SideView out;
        for (const auto& [key, ids] : levels[{s, side}]) {
            auto& level = out.emplace_back(key_to_price(side, key), std::vector<Resting>{});
            for (const OrderId id : ids) level.second.push_back({id, orders.at(id).qty});
        }
        return out;
    }

    struct Order {
        SymbolId symbol;
        Side side;
        Qty qty;
        Price price;
    };
    std::unordered_map<OrderId, Order> orders;
    std::map<std::pair<SymbolId, Side>, std::map<std::int32_t, std::deque<OrderId>, std::greater<>>>
        levels;
    std::uint64_t unknown = 0, inconsistent = 0, drops = 0;

private:
    std::size_t capacity_;
};

TEST(MarketBook, RandomMessagesMatchTheModel) {
    constexpr SymbolId kSymbols[] = {0, 1, 300, 65535};
    for (std::uint64_t seed = 0; seed < 10; ++seed) {
        const std::uint32_t capacity = seed % 2 ? 40 : 300;
        Feed f(capacity);
        ModelBook m(capacity);
        std::mt19937_64 rng(seed);
        for (int step = 0; step < 10'000; ++step) {
            // Few distinct ids, so duplicates and unknown ids happen by themselves.
            const OrderId id = rng() % 400, id2 = rng() % 400;
            const auto q = static_cast<Qty>(1 + rng() % 200);
            const Price p = rng() % 50 == 0  ? static_cast<Price>(1 + rng() % 2'000'000'000)
                            : rng() % 3 == 0 ? static_cast<Price>(5'000 + rng() % 5'000)
                                             : static_cast<Price>(100 * (50 + rng() % 50));
            const SymbolId s = kSymbols[rng() % 4];
            const Side side = rng() % 2 ? Side::Buy : Side::Sell;
            switch (rng() % 8) {
                case 0: f.execute(id, q), m.take(id, q); break;
                case 1: f.cancel(id, q), m.take(id, q); break;
                case 2: f.erase(id), m.erase(id); break;
                case 3: f.replace(id, id2, q, p), m.replace(id, id2, q, p); break;
                default: f.add(s, id, side, q, p), m.add(s, id, side, q, p); break;
            }
            ASSERT_EQ(f.book.stats().unknown_order, m.unknown);
            ASSERT_EQ(f.book.stats().inconsistent, m.inconsistent);
            ASSERT_EQ(f.book.stats().capacity_drops, m.drops);
            ASSERT_EQ(f.book.pool().live(), m.orders.size());
            if (step % 25) continue;
            for (const SymbolId sym : kSymbols)
                for (const Side sd : {Side::Buy, Side::Sell}) {
                    ASSERT_EQ(view(f.book.book(sym), sd, f.book.pool()), m.side_view(sym, sd))
                        << "seed " << seed << " step " << step;
                    if (const Book* b = f.book.book(sym)) {
                        ASSERT_TRUE(b->side(sd).check_invariants(f.book.pool()));
                    }
                }
        }
    }
}

// The whole loop: the exchange matches orders and publishes ITCH; a trader who
// sees only those bytes must end up with the exchange's exact book.
TEST(MarketBook, RebuildsTheEnginesBookFromItsFeed) {
    const FlowConfig cfg{.seed = 21, .symbols = 3, .target_live = 300, .wild = 0.05, .weird = 0.2};
    MatchingEngine engine(cfg.symbols, 50'000);
    OrderFlow flow(cfg);
    Feed f(50'000);
    for (int step = 0; step < 60'000; ++step) {
        engine.process(flow.next(), [&](const Event& e) {
            flow.observe(e);
            switch (e.type) {
                case EventType::Rested: f.add(e.symbol, e.order_id, e.side, e.qty, e.price); break;
                case EventType::Trade: f.execute(e.order_id, e.qty); break;
                case EventType::Reduced:
                    if (e.qty) f.cancel(e.order_id, e.qty);
                    break;
                case EventType::Canceled:
                    if (e.on_book) f.erase(e.order_id);
                    break;
                case EventType::Replaced: f.erase(e.order_id); break;  // re-added when it rests
                default: break;
            }
        });
        if (step % 50) continue;
        for (SymbolId s = 0; s < cfg.symbols; ++s)
            for (const Side side : {Side::Buy, Side::Sell})
                ASSERT_EQ(view(f.book.book(s), side, f.book.pool()),
                          view(&engine.book(s), side, engine.pool()))
                    << "step " << step;
    }
    EXPECT_GT(f.book.stats().executes, 1000U);
    EXPECT_EQ(f.book.stats().unknown_order, 0U);
    EXPECT_EQ(f.book.stats().inconsistent, 0U);
    EXPECT_EQ(f.book.pool().live(), engine.pool().live());
}
}  // namespace
