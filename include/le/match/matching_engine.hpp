#pragma once
// Price-time priority matching. Single-threaded and deterministic: it reads no
// clock and no random numbers, so the same commands always give the same events.
// That is what makes journal replay possible.
#include <algorithm>
#include <limits>
#include <vector>

#include "le/book/side_ladder.hpp"
#include "le/match/messages.hpp"

namespace le {

class MatchingEngine {
public:
    MatchingEngine(std::size_t n_symbols, std::uint32_t max_orders)
        : pool_(max_orders),
          hidden_(static_cast<std::size_t>(max_orders) + 1, Pages::Prefault),
          books_(n_symbols),
          phase_(n_symbols) {}

    // `emit(const Event&)` is a template parameter, not std::function or a
    // virtual, so the compiler can inline it.
    template <class Emit>
    LE_INLINE void process(const Command& c, Emit&& emit) {
        switch (c.type) {
            case CmdType::New: return on_new(c, emit);
            case CmdType::Cancel: return on_cancel(c, emit);
            case CmdType::Replace: return on_replace(c, emit);
            default: return on_operator(c, emit);
        }
    }

    const Book& book(SymbolId s) const noexcept { return books_[s]; }
    std::size_t symbols() const noexcept { return books_.size(); }
    const OrderPool& pool() const noexcept { return pool_; }
    // During an auction nothing matches, so the book may be crossed.
    bool in_auction(SymbolId s) const noexcept { return phase_[s] == Phase::Auction; }

    // After a power failure some ids that clients saw may be missing from the
    // journal. Skipping ahead makes sure none of them is given out again.
    void skip_ids(std::uint32_t n) noexcept { id_counter_ += n; }

    // Fingerprint of every resting order in priority order. Two engines with
    // the same hash hold the same book, including ids and queue positions.
    std::uint64_t state_hash() const {
        std::uint64_t h = 0xcbf29ce484222325ULL;
        const auto mix = [&h](std::uint64_t v) {
            h ^= v;
            h *= 0x100000001b3ULL;
            h ^= h >> 29;
        };
        for (std::size_t s = 0; s < books_.size(); ++s) {
            mix(static_cast<std::uint64_t>(phase_[s]));
            for (const auto& side : books_[s].sides) {
                mix(s + 1);
                side.for_each([&](std::int32_t key, const Level& l) {
                    mix(static_cast<std::uint32_t>(key));
                    for (OrderIdx i = l.head; i != kNil; i = pool_[i].next) {
                        mix(pool_[i].id);
                        mix(pool_[i].qty);
                        mix(pool_[i].owner);
                        if (pool_[i].iceberg) {
                            mix(hidden_[i].qty);
                            mix(hidden_[i].tip);
                        }
                    }
                    return true;
                });
            }
        }
        return h;
    }

private:
    // The invisible half of an iceberg, one entry per pool slot. Kept outside
    // OrderNode so that the node stays 32 bytes and plain orders, which are
    // nearly all orders, never load it. Valid only while node.iceberg is true.
    struct Hidden {
        Qty qty;  // shares not shown yet; 0 when only the last tip is left
        Qty tip;  // how many to show at a time
    };
    // An enum, not a byte: the compiler must assume that a write through a byte
    // may change anything, and would then reload values it already has.
    enum class Phase : std::uint8_t { Trading, Auction };
    // A key better than every real price: no resting order is good enough.
    static constexpr std::int32_t kMatchNothing = std::numeric_limits<std::int32_t>::max();

    LE_INLINE Qty hidden_qty(OrderIdx i) const noexcept {
        return LE_UNLIKELY(pool_[i].iceberg) ? hidden_[i].qty : 0;
    }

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
        std::int32_t limit = limit_key(c.side, c.price, c.ord);
        if (LE_UNLIKELY(in_auction(c.symbol))) {
            // The other types are about trading right now, and nothing trades now.
            if (c.ord != OrdType::Limit) return reject(c, Reason::AuctionOnly, emit);
            limit = kMatchNothing;
        }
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
                      c.qty,      c.owner, c.symbol, c.side, false};
        if (LE_UNLIKELY(c.display != 0 && c.display < c.qty)) {
            n.iceberg = true;
            hidden_[i] = {0, c.display};  // split when it rests; it matches with full size
        }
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
            const bool show_more = take(opp, mi, key, q);
            emit(static_cast<const Event&>(e));
            if (LE_UNLIKELY(show_more)) replenish(opp, mi, key, c, emit);
        }
        if (taker.qty == 0) {
            pool_.release(i);
        } else if (may_rest && !self_trade) {
            Event e = event_for(EventType::Rested, c, taker);
            if (LE_UNLIKELY(taker.iceberg)) {
                e.qty = std::min(hidden_[i].tip, taker.qty);
                hidden_[i].qty = taker.qty - e.qty;
                taker.qty = e.qty;
            }
            book.side(taker.side).append(pool_, i, price_to_key(taker.side, taker.price));
            emit(static_cast<const Event&>(e));
        } else {
            Event e = event_for(EventType::Canceled, c, taker);
            e.leaves = 0;
            e.reason = self_trade ? Reason::SelfTrade : Reason::IocRemainder;
            pool_.release(i);
            emit(static_cast<const Event&>(e));
        }
    }

    // Remove q traded shares from resting order i. Returns true when only its
    // visible part is gone: then the caller reports the trade and calls replenish.
    LE_INLINE bool take(SideLadder& side, OrderIdx i, std::int32_t key, Qty q) {
        if (q != pool_[i].qty) {
            side.reduce(pool_, i, key, q);
            return false;
        }
        if (hidden_qty(i) != 0) return true;
        side.remove(pool_, i, key);
        pool_.release(i);
        return false;
    }

    // Show the next tip of an iceberg. It gets a new id and goes to the back of
    // the queue: only shares that everybody can see may keep a good place.
    template <class Emit>
    LE_COLD void replenish(SideLadder& side, OrderIdx i, std::int32_t key, const Command& c,
                           Emit& emit) {
        OrderNode& n = pool_[i];
        Hidden& h = hidden_[i];
        const Qty tip = std::min(h.tip, h.qty);
        h.qty -= tip;
        const OrderId old_id = n.id;
        n.id = next_id(i);
        side.requeue(pool_, i, key, tip);
        Event e = event_for(EventType::Replenished, c, n);
        e.order_id = old_id;
        e.other_id = n.id;
        e.leaves = tip + h.qty;
        emit(static_cast<const Event&>(e));
    }

    // FOK needs the answer before touching anything. It walks orders, not just
    // level totals, because reaching our own order would stop the match.
    // Hidden shares trade after everything visible at their price, so they do
    // not help when our own order is in that level.
    bool can_fill(const SideLadder& opp, std::int32_t limit, Qty want, OwnerId owner) const {
        std::uint64_t got = 0;
        opp.for_each([&](std::int32_t key, const Level& l) {
            if (key < limit) return false;
            std::uint64_t hidden = 0;
            for (OrderIdx i = l.head; i != kNil && got < want; i = pool_[i].next) {
                if (pool_[i].owner == owner) return false;
                got += pool_[i].qty;
                hidden += hidden_qty(i);
            }
            got += hidden;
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
        e.qty += hidden_qty(i);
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
        if (LE_UNLIKELY(n.iceberg) && tip_too_small(c.qty, hidden_[i].tip))
            return reject(c, Reason::BadDisplay, emit);
        Book& book = books_[n.symbol];
        const std::int32_t key = price_to_key(n.side, n.price);

        if (c.price == n.price && c.qty <= n.qty + hidden_qty(i)) {  // smaller only: keep priority
            // An iceberg gives up hidden shares first, visible ones only after that.
            const Qty removed = n.qty > c.qty ? n.qty - c.qty : 0;
            if (removed) book.side(n.side).reduce(pool_, i, key, removed);
            if (LE_UNLIKELY(n.iceberg)) hidden_[i].qty = c.qty - n.qty;
            Event e = event_for(EventType::Reduced, c, n);
            e.qty = removed;
            e.leaves = c.qty;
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
        const std::int32_t limit = LE_UNLIKELY(in_auction(n.symbol))
                                       ? kMatchNothing
                                       : limit_key(n.side, n.price, OrdType::Limit);
        match_and_rest(book, i, limit, c, emit, true);
    }

    // ------------------------------------------------------------- auctions

    template <class Emit>
    LE_COLD void on_operator(const Command& c, Emit& emit) {
        if (c.type == CmdType::StartAuction) return on_start_auction(c, emit);
        if (c.type == CmdType::Uncross) return on_uncross(c, emit);
        reject(c, Reason::BadType, emit);
    }

    template <class Emit>
    void on_start_auction(const Command& c, Emit& emit) {
        Reason bad = validate_operator(c, books_.size());
        if (bad == Reason::None && in_auction(c.symbol)) bad = Reason::NotAllowed;
        if (bad != Reason::None) return reject(c, bad, emit);
        phase_[c.symbol] = Phase::Auction;
        emit(static_cast<const Event&>(auction_event(EventType::AuctionStarted, c)));
    }

    template <class Emit>
    void on_uncross(const Command& c, Emit& emit) {
        Reason bad = validate_operator(c, books_.size());
        if (bad == Reason::None && !in_auction(c.symbol)) bad = Reason::NotAllowed;
        if (bad != Reason::None) return reject(c, bad, emit);
        const Cross cross = find_cross(books_[c.symbol]);
        SideLadder& asks = books_[c.symbol].side(Side::Sell);
        SideLadder& bids = books_[c.symbol].side(Side::Buy);
        // Best price first, then queue order, on both sides at once. Every pair
        // trades at the one auction price, also two orders of the same owner.
        for (std::uint64_t left = cross.volume; left != 0;) {
            const std::int32_t ask_key = asks.best_key(), bid_key = bids.best_key();
            const OrderIdx si = asks.best_level().head, bi = bids.best_level().head;
            const OrderNode& sell = pool_[si];
            const OrderNode& buy = pool_[bi];
            const Qty q = std::min(sell.qty, buy.qty);
            left -= q;
            Event e = auction_event(EventType::Trade, c);
            e.auction = 1;
            e.order_id = sell.id;
            e.other_id = buy.id;
            e.owner = sell.owner;
            e.other_owner = buy.owner;
            e.side = Side::Sell;
            e.price = cross.price;
            e.qty = q;
            e.leaves = sell.qty - q;
            e.other_leaves = buy.qty - q;
            const bool more_ask = take(asks, si, ask_key, q);
            const bool more_bid = take(bids, bi, bid_key, q);
            emit(static_cast<const Event&>(e));
            if (more_ask) replenish(asks, si, ask_key, c, emit);
            if (more_bid) replenish(bids, bi, bid_key, c, emit);
        }
        phase_[c.symbol] = Phase::Trading;
        Event e = auction_event(EventType::Uncrossed, c);
        e.price = cross.price;
        e.qty = static_cast<Qty>(
            std::min<std::uint64_t>(cross.volume, std::numeric_limits<Qty>::max()));
        emit(static_cast<const Event&>(e));
    }

    static Event auction_event(EventType t, const Command& c) noexcept {
        Event e;
        e.type = t;
        e.token = c.token;
        e.ts = c.ts;
        e.owner = c.owner;
        e.symbol = c.symbol;
        return e;
    }

    // Reads one side level by level, best first. When no level is left, the
    // price becomes one that can never cross: no special case for the caller.
    class LevelWalk {
    public:
        LevelWalk(const MatchingEngine& e, const Book& b, Side s)
            : engine_(e), ladder_(b.side(s)), side_(s) {
            if (!ladder_.empty()) key_ = ladder_.best_key();
            read(ladder_.empty() ? nullptr : &ladder_.best_level());
        }
        void next() { read(ladder_.next_worse(key_)); }

        Price price = 0;
        std::uint64_t left = 0;  // shares, visible + hidden, that found no partner yet

    private:
        void read(const Level* l) {
            left = 0;
            if (!l) return void(price = side_ == Side::Buy ? 0 : kMaxPrice + kPennyTick);
            price = key_to_price(side_, key_);
            left = l->qty;
            for (OrderIdx i = l->head; i != kNil; i = engine_.pool_[i].next)
                left += engine_.hidden_qty(i);
        }
        const MatchingEngine& engine_;
        const SideLadder& ladder_;
        Side side_;
        std::int32_t key_ = 0;
    };

    struct Cross {
        Price price = 0;
        std::uint64_t volume = 0;
    };
    // The auction price: most shares traded, then fewest shares left over at
    // that price, then the middle of the prices that are still equal (rounded
    // down to a cent).
    Cross find_cross(const Book& book) const {
        LevelWalk bid(*this, book, Side::Buy), ask(*this, book, Side::Sell);
        // Pair the highest bids with the lowest asks while they agree on a price.
        // The last pair that agrees gives the most volume, and every price
        // between its two limits, lo..hi, reaches that volume.
        std::uint64_t volume = 0;
        Price lo = 0, hi = 0;
        while (bid.price >= ask.price) {
            lo = ask.price;
            hi = bid.price;
            const std::uint64_t q = std::min(bid.left, ask.left);
            volume += q;
            if ((bid.left -= q) == 0) bid.next();
            if ((ask.left -= q) == 0) ask.next();
        }
        if (volume == 0) return {};

        // bid and ask now stand on the first shares without a partner, and
        // bid.price < ask.price. Strictly between them nobody is left over.
        Price from = std::max(lo, bid.price + kPennyTick);
        Price to = std::min(hi, ask.price - kPennyTick);
        if (from > to) {
            // No such price. Take the side with fewer left over; when equal,
            // both. The same shares are left over up to the next worse level.
            const bool at_bid = bid.price >= lo && (ask.price > hi || bid.left <= ask.left);
            const bool at_ask = ask.price <= hi && (bid.price < lo || ask.left <= bid.left);
            from = ask.price;
            to = bid.price;
            if (at_bid) bid.next(), from = std::max(lo, bid.price + kPennyTick);
            if (at_ask) ask.next(), to = std::min(hi, ask.price - kPennyTick);
        }
        return {from + (to - from) / (2 * kPennyTick) * kPennyTick, volume};
    }

    OrderPool pool_;
    MappedArray<Hidden> hidden_;
    std::vector<Book> books_;
    std::vector<Phase> phase_;  // per symbol
    std::uint32_t id_counter_ = 0;
};

}  // namespace le
