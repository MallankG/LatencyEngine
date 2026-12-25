#pragma once
// Price-time priority matching. Single-threaded and deterministic: it reads no
// clock and no random numbers, so the same commands always give the same events.
// That is what makes journal replay possible.
#include <limits>
#include <vector>

#include "le/book/side_ladder.hpp"
#include "le/match/messages.hpp"

namespace le {

class MatchingEngine {
public:
    MatchingEngine(std::size_t n_symbols, std::uint32_t max_orders)
        : pool_(max_orders), books_(n_symbols) {}

    // `emit(const Event&)` is a template parameter, not std::function or a
    // virtual, so the compiler can inline it.
    template <class Emit>
    LE_INLINE void process(const Command& c, Emit&& emit) {
        switch (c.type) {
            case CmdType::New: return on_new(c, emit);
            case CmdType::Cancel: return on_cancel(c, emit);
            case CmdType::Replace: return on_replace(c, emit);
            case CmdType::StartAuction:
            case CmdType::Uncross: break;  // not supported yet
        }
        reject(c, Reason::BadType, emit);
    }

    const Book& book(SymbolId s) const noexcept { return books_[s]; }
    std::size_t symbols() const noexcept { return books_.size(); }
    const OrderPool& pool() const noexcept { return pool_; }

    // Fingerprint of every resting order in priority order. Two engines with
    // the same hash hold the same book, including ids and queue positions.
    std::uint64_t state_hash() const {
        std::uint64_t h = 0xcbf29ce484222325ULL;
        const auto mix = [&h](std::uint64_t v) {
            h ^= v;
            h *= 0x100000001b3ULL;
            h ^= h >> 29;
        };
        for (std::size_t s = 0; s < books_.size(); ++s)
            for (const auto& side : books_[s].sides) {
                mix(s + 1);
                side.for_each([&](std::int32_t key, const Level& l) {
                    mix(static_cast<std::uint32_t>(key));
                    for (OrderIdx i = l.head; i != kNil; i = pool_[i].next) {
                        mix(pool_[i].id);
                        mix(pool_[i].qty);
                        mix(pool_[i].owner);
                    }
                    return true;
                });
            }
        return h;
    }

private:
    template <class Emit>
    static void reject(const Command& c, Reason r, Emit& emit) {
        Event e;
        e.type = EventType::Rejected;
        e.reason = r;
        e.order_id = c.order_id;
        e.token = c.token;
        e.ts = c.ts;
        e.owner = c.owner;
        e.symbol = c.symbol;
        e.side = c.side;
        e.price = c.price;
        e.qty = c.qty;
        emit(static_cast<const Event&>(e));
    }

    Event event_for(EventType t, const Command& c, const OrderNode& n) const noexcept {
        Event e;
        e.type = t;
        e.order_id = n.id;
        e.token = c.token;
        e.ts = c.ts;
        e.owner = n.owner;
        e.price = n.price;
        e.qty = n.qty;
        e.leaves = n.qty;
        e.symbol = n.symbol;
        e.side = n.side;
        return e;
    }

    // Because the EXCHANGE picks order ids, it can hide the pool slot inside:
    // high 32 bits = running counter, low 32 bits = slot. Lookup needs no hash
    // table, and the counter makes a reused slot reject old ids.
    LE_INLINE OrderId next_id(OrderIdx i) noexcept {
        return (static_cast<OrderId>(++id_counter_) << 32) | i;
    }
    LE_INLINE OrderIdx lookup(OrderId id, OwnerId owner) const noexcept {
        const auto i = static_cast<OrderIdx>(id);
        if (i == kNil || i > pool_.capacity()) return kNil;
        const OrderNode& n = pool_[i];
        return n.id == id && n.owner == owner ? i : kNil;
    }

    // Worst opposite-side key this order may trade with.
    static LE_INLINE std::int32_t limit_key(Side s, Price p, OrdType t) noexcept {
        return t == OrdType::Market ? std::numeric_limits<std::int32_t>::min()
                                    : price_to_key(opposite(s), p);
    }

    template <class Emit>
    LE_INLINE void on_new(const Command& c, Emit& emit) {
        const Reason bad = validate_new(c, books_.size());
        if (LE_UNLIKELY(bad != Reason::None)) return reject(c, bad, emit);
        Book& book = books_[c.symbol];
        const SideLadder& opp = book.side(opposite(c.side));
        const std::int32_t limit = limit_key(c.side, c.price, c.ord);
        if (c.ord == OrdType::PostOnly && !opp.empty() && opp.best_key() >= limit)
            return reject(c, Reason::WouldCross, emit);
        if (c.ord == OrdType::Fok && !can_fill(opp, limit, c.qty, c.owner))
            return reject(c, Reason::NoLiquidity, emit);

        // Take the slot BEFORE matching. Running out afterwards would leave a
        // half-done order.
        const OrderIdx i = pool_.allocate();
        if (LE_UNLIKELY(i == kNil)) return reject(c, Reason::BookFull, emit);
        OrderNode& n = pool_[i];
        n = OrderNode{next_id(i), kNil,    kNil,   c.ord == OrdType::Market ? 0 : c.price,
                      c.qty,      c.owner, c.symbol, c.side, 0};
        emit(static_cast<const Event&>(event_for(EventType::Accepted, c, n)));
        match_and_rest(book, i, limit, c, emit,
                       c.ord == OrdType::Limit || c.ord == OrdType::PostOnly);
    }

    template <class Emit>
    LE_INLINE void match_and_rest(Book& book, OrderIdx i, std::int32_t limit, const Command& c,
                                  Emit& emit, bool may_rest) {
        OrderNode& taker = pool_[i];
        SideLadder& opp = book.side(opposite(taker.side));
        bool self_trade = false;
        while (taker.qty != 0 && !opp.empty()) {
            const std::int32_t key = opp.best_key();
            if (key < limit) break;
            const OrderIdx mi = opp.best_level().head;
            OrderNode& maker = pool_[mi];
            if (LE_UNLIKELY(maker.owner == taker.owner)) {
                self_trade = true;  // policy: stop and cancel the incoming rest
                break;
            }
            const Qty q = std::min(maker.qty, taker.qty);
            taker.qty -= q;
            Event e;
            e.type = EventType::Trade;
            e.order_id = maker.id;
            e.other_id = taker.id;
            e.token = c.token;
            e.ts = c.ts;
            e.owner = maker.owner;
            e.other_owner = taker.owner;
            e.price = maker.price;  // the resting order sets the price
            e.qty = q;
            e.leaves = maker.qty - q;
            e.other_leaves = taker.qty;
            e.symbol = maker.symbol;
            e.side = maker.side;
            if (q == maker.qty) {
                opp.remove(pool_, mi, key);
                pool_.release(mi);
            } else {
                opp.reduce(pool_, mi, key, q);
            }
            emit(static_cast<const Event&>(e));
        }
        if (taker.qty == 0) {
            pool_.release(i);
        } else if (may_rest && !self_trade) {
            book.side(taker.side).append(pool_, i, price_to_key(taker.side, taker.price));
            emit(static_cast<const Event&>(event_for(EventType::Rested, c, taker)));
        } else {
            Event e = event_for(EventType::Canceled, c, taker);
            e.leaves = 0;
            e.reason = self_trade ? Reason::SelfTrade : Reason::IocRemainder;
            pool_.release(i);
            emit(static_cast<const Event&>(e));
        }
    }

    // FOK needs the answer before touching anything. It walks orders, not just
    // level totals, because reaching our own order would stop the match.
    bool can_fill(const SideLadder& opp, std::int32_t limit, Qty want, OwnerId owner) const {
        std::uint64_t got = 0;
        opp.for_each([&](std::int32_t key, const Level& l) {
            if (key < limit) return false;
            for (OrderIdx i = l.head; i != kNil && got < want; i = pool_[i].next) {
                if (pool_[i].owner == owner) return false;
                got += pool_[i].qty;
            }
            return got < want;
        });
        return got >= want;
    }

    template <class Emit>
    LE_INLINE void on_cancel(const Command& c, Emit& emit) {
        const OrderIdx i = lookup(c.order_id, c.owner);
        if (i == kNil) return reject(c, Reason::UnknownOrder, emit);
        const OrderNode& n = pool_[i];
        Event e = event_for(EventType::Canceled, c, n);
        e.leaves = 0;
        e.reason = Reason::UserRequest;
        e.on_book = 1;
        books_[n.symbol].side(n.side).remove(pool_, i, price_to_key(n.side, n.price));
        pool_.release(i);
        emit(static_cast<const Event&>(e));
    }

    template <class Emit>
    LE_INLINE void on_replace(const Command& c, Emit& emit) {
        const OrderIdx i = lookup(c.order_id, c.owner);
        if (i == kNil) return reject(c, Reason::UnknownOrder, emit);
        if (c.qty == 0 || c.qty > kMaxOrderQty) return reject(c, Reason::BadQty, emit);
        if (c.price <= 0 || c.price > kMaxPrice || c.price % kPennyTick != 0)
            return reject(c, Reason::BadPrice, emit);
        OrderNode& n = pool_[i];
        Book& book = books_[n.symbol];
        const std::int32_t key = price_to_key(n.side, n.price);

        if (c.price == n.price && c.qty <= n.qty) {  // smaller only: keep priority
            const Qty removed = n.qty - c.qty;
            if (removed) book.side(n.side).reduce(pool_, i, key, removed);
            Event e = event_for(EventType::Reduced, c, n);
            e.qty = removed;
            return emit(static_cast<const Event&>(e));
        }
        // Anything else loses its place, exactly like cancel + new, but atomic.
        book.side(n.side).remove(pool_, i, key);
        const OrderId old_id = n.id;
        n.id = next_id(i);
        n.price = c.price;
        n.qty = c.qty;
        Event e = event_for(EventType::Replaced, c, n);
        e.order_id = old_id;
        e.other_id = n.id;
        emit(static_cast<const Event&>(e));
        match_and_rest(book, i, limit_key(n.side, n.price, OrdType::Limit), c, emit, true);
    }

    OrderPool pool_;
    std::vector<Book> books_;
    std::uint32_t id_counter_ = 0;
};

}  // namespace le
