#pragma once
// Rebuilds every stock's order book from an ITCH feed (the trader's side).
// Order ids come from the exchange, so unlike MatchingEngine we need a hash map.
#include <cstring>
#include <memory>

#include "le/book/side_ladder.hpp"
#include "le/itch/codec.hpp"
#include "le/memory/id_map.hpp"

namespace le {

class MarketBook {
public:
    struct Stats {
        std::uint64_t adds = 0, executes = 0, cancels = 0, deletes = 0, replaces = 0;
        std::uint64_t unknown_order = 0;  // refers to an id we never saw
        std::uint64_t inconsistent = 0;   // duplicate id, or more shares than exist
        std::uint64_t capacity_drops = 0; // pool full: books are no longer right
    };

    explicit MarketBook(std::uint32_t max_orders)
        : pool_(max_orders), ids_(max_orders), books_(65536), state_(65536, 'T') {}

    LE_INLINE itch::ParseResult apply(const std::uint8_t* msg, std::size_t len) {
        return itch::parse(msg, len, *this);
    }
    // Two-step prefetch. Each step loads what the next one needs to read:
    // far (~8 messages early): hash slot + ladder headers;
    // near (~4 early): the order node, or for an add the price level.
    // Only hints, so a wrong guess is harmless. Worth it for a whole market;
    // a slowdown for a few stocks whose books already fit in cache.
    LE_INLINE void prefetch_far(const std::uint8_t* msg, std::size_t len) const noexcept {
        const OrderId id = itch::peek_order_id(msg, len);
        if (id == 0) return;
        ids_.prefetch_slot(id);
        if (const Book* b = books_[itch::load_be<std::uint16_t>(msg + 1)].get()) {
            prefetch(&b->sides[0]);
            prefetch(&b->sides[1]);
        }
    }
    LE_INLINE void prefetch_near(const std::uint8_t* msg, std::size_t len) const noexcept {
        const OrderId id = itch::peek_order_id(msg, len);
        if (id == 0) return;
        if (msg[0] == 'A' || msg[0] == 'F') {
            const Book* b = books_[itch::load_be<std::uint16_t>(msg + 1)].get();
            if (!b || len < 36) return;
            const Side side = msg[19] == 'S' ? Side::Sell : Side::Buy;
            const auto price = itch::load_be<std::uint32_t>(msg + 32);
            if (price <= static_cast<std::uint32_t>(kMaxPrice))
                b->side(side).prefetch_key(price_to_key(side, static_cast<Price>(price)));
        } else if (const OrderIdx i = ids_.find(id)) {
            prefetch(&pool_[i]);
        }
    }

    Bbo bbo(SymbolId s) const noexcept { return books_[s] ? books_[s]->bbo() : Bbo{}; }
    const Book* book(SymbolId s) const noexcept { return books_[s].get(); }
    const OrderPool& pool() const noexcept { return pool_; }
    // The resting order with this id, or nullptr.
    const OrderNode* order(OrderId id) const noexcept {
        const OrderIdx i = ids_.find(id);
        return i == kNil ? nullptr : &pool_[i];
    }
    const Stats& stats() const noexcept { return stats_; }
    char system_event() const noexcept { return system_event_; }
    // False during an auction or a halt: orders only collect, and the book may
    // be crossed (bid >= ask). True until the feed says otherwise.
    bool trading(SymbolId s) const noexcept { return state_[s] == 'T'; }
    // Locate code for a ticker such as "AAPL", or 0 when not in the directory.
    SymbolId find_symbol(const char* ticker) const noexcept {
        char padded[8];
        std::memset(padded, ' ', 8);
        std::memcpy(padded, ticker, std::min<std::size_t>(std::strlen(ticker), 8));
        for (std::size_t i = 1; i < names_.size(); ++i)
            if (std::memcmp(names_[i].text, padded, 8) == 0) return static_cast<SymbolId>(i);
        return 0;
    }

    // --- itch::parse callbacks ---
    void on_system(char code, std::uint64_t) noexcept { system_event_ = code; }
    void on_trading_action(SymbolId s, char state, std::uint64_t) noexcept { state_[s] = state; }
    void on_directory(SymbolId s, const char* stock8) {
        if (names_.empty()) names_.resize(65536);
        std::memcpy(names_[s].text, stock8, 8);
    }
    LE_INLINE void on_add(SymbolId s, OrderId id, Side side, Qty qty, Price price, std::uint64_t) {
        ++stats_.adds;
        insert(s, id, side, qty, price);
    }
    LE_INLINE void on_execute(OrderId id, Qty qty, std::uint64_t) {
        ++stats_.executes;
        take_shares(id, qty);
    }
    LE_INLINE void on_cancel(OrderId id, Qty qty, std::uint64_t) {
        ++stats_.cancels;
        take_shares(id, qty);
    }
    LE_INLINE void on_delete(OrderId id, std::uint64_t) {
        ++stats_.deletes;
        const OrderIdx i = ids_.take(id);
        if (LE_UNLIKELY(i == kNil)) return void(++stats_.unknown_order);
        erase(i);
    }
    LE_INLINE void on_replace(OrderId old_id, OrderId new_id, Qty qty, Price price,
                              std::uint64_t) {
        ++stats_.replaces;
        const OrderIdx i = ids_.take(old_id);
        if (LE_UNLIKELY(i == kNil)) return void(++stats_.unknown_order);
        const SymbolId s = pool_[i].symbol;  // side and stock carry over
        const Side side = pool_[i].side;
        erase(i);
        insert(s, new_id, side, qty, price);
    }

private:
    struct Name {
        char text[8] = {};
    };

    LE_INLINE void insert(SymbolId s, OrderId id, Side side, Qty qty, Price price) {
        const OrderIdx i = pool_.allocate();
        if (LE_UNLIKELY(i == kNil)) return void(++stats_.capacity_drops);
        if (LE_UNLIKELY(!ids_.insert(id, i))) {
            pool_.release(i);
            return void(++stats_.inconsistent);
        }
        pool_[i] = OrderNode{id, kNil, kNil, price, qty, 0, s, side, false};
        if (LE_UNLIKELY(!books_[s])) books_[s] = std::make_unique<Book>();
        books_[s]->side(side).append(pool_, i, price_to_key(side, price));
    }
    LE_INLINE void erase(OrderIdx i) {
        const OrderNode& n = pool_[i];
        books_[n.symbol]->side(n.side).remove(pool_, i, price_to_key(n.side, n.price));
        pool_.release(i);
    }
    LE_INLINE void take_shares(OrderId id, Qty qty) {
        const OrderIdx i = ids_.find(id);
        if (LE_UNLIKELY(i == kNil)) return void(++stats_.unknown_order);
        const OrderNode& n = pool_[i];
        if (qty < n.qty) {
            books_[n.symbol]->side(n.side).reduce(pool_, i, price_to_key(n.side, n.price), qty);
            return;
        }
        if (LE_UNLIKELY(qty > n.qty)) ++stats_.inconsistent;
        ids_.take(id);
        erase(i);
    }

    OrderPool pool_;
    IdMap ids_;
    std::vector<std::unique_ptr<Book>> books_;
    std::vector<char> state_;  // last trading action per stock
    std::vector<Name> names_;
    Stats stats_;
    char system_event_ = 0;
};

}  // namespace le
