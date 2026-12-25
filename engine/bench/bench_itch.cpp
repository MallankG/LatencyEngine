// How fast can we rebuild all books from an ITCH feed, and does prefetching
// a few messages ahead help? ("8 then 4": the hash slot 8 messages early, the
// order or price level it leads to 4 early.)
// Usage: bench_itch [cpu=-1] [measured_messages=5000000] [live_orders=500000] [symbols=2000]
#include <map>
#include <memory>
#include <unordered_map>

#include "bench_util.hpp"
#include "le/baseline/order_flow.hpp"
#include "le/book/market_book.hpp"
#include "le/match/matching_engine.hpp"

namespace {
using namespace le;

// One contiguous buffer: 2-byte big-endian length, message, length, message...
struct Feed {
    std::vector<std::uint8_t> bytes;
    std::size_t warm_bytes = 0, warm_msgs = 0, msgs = 0;
    std::vector<Bbo> final_bbo;  // the exchange's own books: the right answer
    std::uint32_t live = 0;
};

class Encoder {  // matching-engine events -> ITCH, as an exchange publisher would
public:
    explicit Encoder(Feed& f) : f_(f) {}
    void on(const Event& e) {
        const char name[9] = "SYMBOL  ";
        const SymbolId loc = static_cast<SymbolId>(e.symbol + 1);  // locate 0 is reserved
        switch (e.type) {
            case EventType::Replaced: replaced_ = e.order_id; break;  // decide when we know its fate
            case EventType::Rested:
                if (replaced_)
                    put([&](auto* p) { return itch::encode_replace(p, loc, replaced_, e.order_id, e.qty, e.price, e.ts); });
                else
                    put([&](auto* p) { return itch::encode_add(p, loc, e.order_id, e.side, e.qty, name, e.price, e.ts); });
                replaced_ = 0;
                break;
            case EventType::Trade:
                drop_replaced(loc, e.ts);
                put([&](auto* p) { return itch::encode_execute(p, loc, e.order_id, e.qty, ++match_, e.ts); });
                break;
            case EventType::Reduced:
                if (e.qty) put([&](auto* p) { return itch::encode_cancel(p, loc, e.order_id, e.qty, e.ts); });
                break;
            case EventType::Canceled:
                drop_replaced(loc, e.ts);
                if (e.on_book) put([&](auto* p) { return itch::encode_delete(p, loc, e.order_id, e.ts); });
                break;
            default: break;
        }
    }

private:
    // A replaced order that trades or dies at once is simply deleted.
    void drop_replaced(SymbolId loc, std::uint64_t ts) {
        if (replaced_) put([&](auto* p) { return itch::encode_delete(p, loc, replaced_, ts); });
        replaced_ = 0;
    }
    template <class F>
    void put(F&& encode) {
        std::uint8_t tmp[itch::kMaxMessage + 2];
        const std::size_t n = encode(tmp + 2);
        itch::store_be<std::uint16_t>(tmp, static_cast<std::uint16_t>(n));
        f_.bytes.insert(f_.bytes.end(), tmp, tmp + 2 + n);
        ++f_.msgs;
    }
    Feed& f_;
    OrderId replaced_ = 0;
    std::uint64_t match_ = 0;
};

Feed generate(std::size_t measured, std::size_t live, std::size_t symbols) {
    Feed f;
    f.bytes.reserve((measured + live * 4) * 36);
    const auto e = std::make_unique<MatchingEngine>(symbols, static_cast<std::uint32_t>(live * 2));
    OrderFlow flow({.seed = 7, .symbols = symbols, .owners = 100, .target_live = live});
    Encoder enc(f);
    while (f.warm_msgs == 0 || f.msgs < f.warm_msgs + measured) {
        e->process(flow.next(), [&](const Event& ev) {
            enc.on(ev);
            flow.observe(ev);
        });
        if (f.warm_msgs == 0 && e->pool().live() >= live) {
            f.warm_msgs = f.msgs;
            f.warm_bytes = f.bytes.size();
        }
    }
    for (std::size_t s = 0; s < symbols; ++s)
        f.final_bbo.push_back(e->book(static_cast<SymbolId>(s)).bbo());
    f.live = e->pool().live();
    return f;
}

// What most people write first: a hash map of orders and a tree of price
// levels. It only keeps level totals, so it does LESS work than MarketBook
// (no queue order), which favours it.
class StdBook {
    struct Order { SymbolId symbol; Side side; Price price; Qty qty; };
    struct Lvl { std::uint64_t qty = 0; std::uint32_t orders = 0; };
    using Ladder = std::map<std::int32_t, Lvl, std::greater<>>;

public:
    StdBook(std::size_t symbols, std::size_t orders) : books_(symbols + 1) { orders_.reserve(orders); }
    void apply(const std::uint8_t* p, std::size_t n) { itch::parse(p, n, *this); }
    Bbo bbo(SymbolId s) const {
        Bbo b;
        const auto& [bids, asks] = books_[s];
        if (!bids.empty()) b.bid = bids.begin()->first, b.bid_qty = bids.begin()->second.qty;
        if (!asks.empty()) b.ask = -asks.begin()->first, b.ask_qty = asks.begin()->second.qty;
        return b;
    }
    void on_system(char, std::uint64_t) {}
    void on_trading_action(SymbolId, char, std::uint64_t) {}
    void on_directory(SymbolId, const char*) {}
    void on_add(SymbolId s, OrderId id, Side side, Qty q, Price p, std::uint64_t) {
        orders_.emplace(id, Order{s, side, p, q});
        Lvl& l = books_[s][index_of(side)][price_to_key(side, p)];
        l.qty += q;
        ++l.orders;
    }
    void on_execute(OrderId id, Qty q, std::uint64_t) { shrink(id, q); }
    void on_cancel(OrderId id, Qty q, std::uint64_t) { shrink(id, q); }
    void on_delete(OrderId id, std::uint64_t) { shrink(id, UINT32_MAX); }
    void on_replace(OrderId old_id, OrderId id, Qty q, Price p, std::uint64_t ts) {
        const Order o = orders_.at(old_id);
        shrink(old_id, UINT32_MAX);
        on_add(o.symbol, id, o.side, q, p, ts);
    }

private:
    void shrink(OrderId id, Qty by) {
        const auto it = orders_.find(id);
        if (it == orders_.end()) return;
        Order& o = it->second;
        by = std::min(by, o.qty);
        Ladder& ladder = books_[o.symbol][index_of(o.side)];
        const auto lvl = ladder.find(price_to_key(o.side, o.price));
        lvl->second.qty -= by;
        o.qty -= by;
        if (o.qty != 0) return;
        if (--lvl->second.orders == 0) ladder.erase(lvl);
        orders_.erase(it);
    }
    std::unordered_map<OrderId, Order> orders_;
    std::vector<std::array<Ladder, 2>> books_;
};

struct ParseOnly {  // decodes every field, keeps no book
    std::uint64_t sum = 0;
    void on_system(char, std::uint64_t) {}
    void on_trading_action(SymbolId, char, std::uint64_t) {}
    void on_directory(SymbolId, const char*) {}
    void on_add(SymbolId s, OrderId id, Side d, Qty q, Price p, std::uint64_t ts) {
        sum += s + id + index_of(d) + q + static_cast<std::uint64_t>(p) + ts;
    }
    void on_execute(OrderId id, Qty q, std::uint64_t ts) { sum += id + q + ts; }
    void on_cancel(OrderId id, Qty q, std::uint64_t ts) { sum += id + q + ts; }
    void on_delete(OrderId id, std::uint64_t ts) { sum += id + ts; }
    void on_replace(OrderId a, OrderId b, Qty q, Price p, std::uint64_t ts) {
        sum += a + b + q + static_cast<std::uint64_t>(p) + ts;
    }
};

LE_INLINE std::size_t length_at(const std::uint8_t* p) { return itch::load_be<std::uint16_t>(p); }

// Calls f(message, length) on each message. With a book, also prefetches for
// messages Far ahead and Far/2 ahead.
template <unsigned Far, class F>
LE_INLINE void walk(const std::uint8_t* p, const std::uint8_t* end, const MarketBook* book, F&& f) {
    const auto skip = [end](const std::uint8_t* q, unsigned n) {
        while (n-- != 0 && q != end) q += 2 + length_at(q);
        return q;
    };
    const std::uint8_t *far = skip(p, Far), *near = skip(p, Far / 2);
    while (p != end) {
        if constexpr (Far != 0) {
            if (far != end) {
                const std::size_t n = length_at(far);
                book->prefetch_far(far + 2, n);
                far += 2 + n;
            }
            if (near != end) {
                const std::size_t n = length_at(near);
                book->prefetch_near(near + 2, n);
                near += 2 + n;
            }
        }
        const std::size_t n = length_at(p);
        f(p + 2, n);
        p += 2 + n;
    }
}

void check(const Feed& f, const auto& book) {
    for (std::size_t s = 0; s < f.final_bbo.size(); ++s)
        bench::require(book.bbo(static_cast<SymbolId>(s + 1)) == f.final_bbo[s], "final best prices match the exchange");
}

template <unsigned Far>
void run_market(const Feed& f, bench::Runs* runs, Histogram* h) {
    const auto owner = std::make_unique<MarketBook>(f.live * 2);
    MarketBook* const b = owner.get();
    const std::uint8_t *mid = f.bytes.data() + f.warm_bytes, *end = f.bytes.data() + f.bytes.size();
    const auto apply = [b](const std::uint8_t* p, std::size_t n) { b->apply(p, n); };
    walk<0>(f.bytes.data(), mid, nullptr, apply);
    if (h) {
        walk<Far>(mid, end, b, [&](const std::uint8_t* p, std::size_t n) {
            const auto t0 = ticks_begin();
            b->apply(p, n);
            h->record(ticks_end() - t0);
        });
    } else {
        const auto t0 = ticks_begin();
        walk<Far>(mid, end, b, apply);
        runs->add(ticks_end() - t0, f.msgs - f.warm_msgs);
    }
    bench::require(b->stats().unknown_order + b->stats().inconsistent + b->stats().capacity_drops == 0, "clean feed");
    check(f, *b);
}

void run_std(const Feed& f, bench::Runs* runs, Histogram* h) {
    StdBook b(f.final_bbo.size(), f.live * 2);
    const std::uint8_t *mid = f.bytes.data() + f.warm_bytes, *end = f.bytes.data() + f.bytes.size();
    const auto apply = [&](const std::uint8_t* p, std::size_t n) { b.apply(p, n); };
    walk<0>(f.bytes.data(), mid, nullptr, apply);
    if (h) {
        walk<0>(mid, end, nullptr, [&](const std::uint8_t* p, std::size_t n) {
            const auto t0 = ticks_begin();
            b.apply(p, n);
            h->record(ticks_end() - t0);
        });
    } else {
        const auto t0 = ticks_begin();
        walk<0>(mid, end, nullptr, apply);
        runs->add(ticks_end() - t0, f.msgs - f.warm_msgs);
    }
    check(f, b);
}

void run_parse(const Feed& f, bench::Runs& runs) {
    ParseOnly sink;
    const auto t0 = ticks_begin();
    walk<0>(f.bytes.data() + f.warm_bytes, f.bytes.data() + f.bytes.size(), nullptr,
            [&](const std::uint8_t* p, std::size_t n) { itch::parse(p, n, sink); });
    runs.add(ticks_end() - t0, f.msgs - f.warm_msgs);
    bench::keep(sink.sum);
}
}  // namespace

int main(int argc, char** argv) {
    bench::print_env("bench_itch", bench::arg_int(argc, argv, 1, -1));
    const auto n = static_cast<std::size_t>(bench::arg_int(argc, argv, 2, 5'000'000));
    const auto live = static_cast<std::size_t>(bench::arg_int(argc, argv, 3, 500'000));
    const auto symbols = static_cast<std::size_t>(bench::arg_int(argc, argv, 4, 2'000));
    const Feed f = generate(n, live, symbols);
    std::printf("%zu measured messages after %zu warm-up, %zu symbols, %u live orders, %zu MB feed\n\n",
                f.msgs - f.warm_msgs, f.warm_msgs, symbols, f.live, f.bytes.size() >> 20);

    bench::Runs parse, p0, p4, p8, p16, p32, base;
    for (int r = 0; r < 5; ++r) {  // interleaved, so noise hits every row alike
        run_parse(f, parse);
        run_market<0>(f, &p0, nullptr);
        run_market<4>(f, &p4, nullptr);
        run_market<8>(f, &p8, nullptr);
        run_market<16>(f, &p16, nullptr);
        run_market<32>(f, &p32, nullptr);
        run_std(f, &base, nullptr);
    }
    bench::Runs::print_header();
    parse.print_row("parse only (upper bound)");
    p0.print_row("MarketBook, no prefetch");
    p4.print_row("MarketBook, prefetch 4 then 2");
    p8.print_row("MarketBook, prefetch 8 then 4");
    p16.print_row("MarketBook, prefetch 16 then 8");
    p32.print_row("MarketBook, prefetch 32 then 16");
    base.print_row("unordered_map + map");

    // The timer's fences stop the CPU overlapping neighbouring messages, so
    // these are "one message on its own" costs, higher than the ns/op above.
    // The prefetch calls run outside the timed part, so judge prefetching by the
    // throughput table, not by this one.
    std::vector<Histogram> h(3);
    for (int r = 0; r < 2; ++r) {
        run_market<0>(f, nullptr, &h[0]);
        run_market<8>(f, nullptr, &h[1]);
        run_std(f, nullptr, &h[2]);
    }
    std::printf("\n");
    Histogram::print_header();
    h[0].print_row("MarketBook, no prefetch", ns_per_tick());
    h[1].print_row("MarketBook, prefetch 8 then 4", ns_per_tick());
    h[2].print_row("unordered_map + map", ns_per_tick());
}
