#pragma once
// What a screen shows about a market, built only from public ITCH messages:
// the books (MarketBook), the latest trades, and price candles.
#include <deque>
#include <string>
#include <vector>

#include "le/book/market_book.hpp"

namespace le::demo {

inline constexpr std::uint64_t kMs = 1'000'000, kSecond = 1'000'000'000;

struct Print {  // one trade
    std::uint64_t no = 0, ts = 0, qty = 0;
    Price price = 0;
    char side = 'X';  // who started it: B buyer, S seller. X auction, H met a hidden order
};
struct Candle {
    std::uint64_t start = 0, volume = 0;
    Price open = 0, high = 0, low = 0, close = 0;
};
struct Stock {
    SymbolId locate = 0;
    std::string name;
    std::deque<Print> prints;     // newest last
    std::vector<Candle> candles;  // oldest first
    std::uint64_t volume = 0;
    Price first = 0, last = 0;
    Print auction;  // the latest one; qty 0: none yet
};

class FeedView {
public:
    static constexpr std::size_t kPrints = 40;

    FeedView(std::uint32_t max_orders, std::uint64_t candle_ns)
        : book_(max_orders), candle_ns_(candle_ns) {}

    // Calls on_trade(locate, Print) for every trade the message reports.
    template <class F>
    void apply(const std::uint8_t* m, std::size_t len, F&& on_trade) {
        // A trade refers to a resting order, so look before the book removes it.
        if (len == itch::message_size(len ? m[0] : 0)) {
            Print p;
            SymbolId loc = itch::load_be<std::uint16_t>(m + 1);
            p.ts = itch::load_be48(m + 5);
            switch (m[0]) {
                case 'E':
                case 'C':
                    if (const OrderNode* o = book_.order(itch::load_be<std::uint64_t>(m + 11))) {
                        p.qty = itch::load_be<std::uint32_t>(m + 19);
                        p.price = o->price;
                        p.side = o->side == Side::Buy ? 'S' : 'B';
                        loc = o->symbol;
                        if (m[0] == 'C') {
                            p.price = static_cast<Price>(itch::load_be<std::uint32_t>(m + 32));
                            if (m[31] == 'N') p.qty = 0;  // the cross message counts it
                        }
                    }
                    break;
                case 'P':
                    p.side = 'H';
                    p.qty = itch::load_be<std::uint32_t>(m + 20);
                    p.price = static_cast<Price>(itch::load_be<std::uint32_t>(m + 32));
                    break;
                case 'Q':
                    p.qty = itch::load_be<std::uint64_t>(m + 11);
                    p.price = static_cast<Price>(itch::load_be<std::uint32_t>(m + 27));
                    break;
                default: break;
            }
            if (p.qty != 0) {
                record(loc, p);
                on_trade(loc, static_cast<const Print&>(p));
            }
        }
        if (book_.apply(m, len) != itch::ParseResult::Ok) ++unreadable_;
        if (len == 39 && m[0] == 'R') add_stock(m);
    }
    void apply(const std::uint8_t* m, std::size_t len) {
        apply(m, len, [](SymbolId, const Print&) {});
    }

    const MarketBook& book() const noexcept { return book_; }
    const std::vector<Stock>& stocks() const noexcept { return stocks_; }
    const Stock* stock(SymbolId loc) const noexcept {
        for (const Stock& s : stocks_)
            if (s.locate == loc) return &s;
        return nullptr;
    }
    std::uint64_t unreadable() const noexcept { return unreadable_; }

private:
    void add_stock(const std::uint8_t* m) {
        const auto loc = itch::load_be<std::uint16_t>(m + 1);
        if (stock(loc) || stocks_.size() == 32) return;  // the screen has no room for more
        Stock s;
        s.locate = loc;
        s.name.assign(reinterpret_cast<const char*>(m + 11), 8);
        while (!s.name.empty() && s.name.back() == ' ') s.name.pop_back();
        stocks_.push_back(std::move(s));
    }
    void record(SymbolId loc, Print& p) {
        for (Stock& s : stocks_) {
            if (s.locate != loc) continue;
            p.no = ++count_;
            s.prints.push_back(p);
            if (s.prints.size() > kPrints) s.prints.pop_front();
            if (p.side == 'X') s.auction = p;
            s.volume += p.qty;
            s.last = p.price;
            if (s.first == 0) s.first = p.price;
            const std::uint64_t start = p.ts - p.ts % candle_ns_;
            if (s.candles.empty() || s.candles.back().start < start)
                s.candles.push_back({start, 0, p.price, p.price, p.price, p.price});
            Candle& c = s.candles.back();
            c.high = std::max(c.high, p.price);
            c.low = std::min(c.low, p.price);
            c.close = p.price;
            c.volume += p.qty;
            return;
        }
    }

    MarketBook book_;
    std::vector<Stock> stocks_;
    std::uint64_t candle_ns_, count_ = 0, unreadable_ = 0;
};

}  // namespace le::demo
