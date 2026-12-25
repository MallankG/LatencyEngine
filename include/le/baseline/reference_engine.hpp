#pragma once
// The obvious, slow, easy-to-check matching engine: std::map of std::list.
// Two jobs: the "correct answer" in randomized tests, and the baseline in
// benchmarks. Must follow the same rules as MatchingEngine.
#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <list>
#include <map>
#include <unordered_map>
#include <vector>

#include "le/match/messages.hpp"

namespace le {

class ReferenceEngine {
    struct Order {
        OrderId id;
        OwnerId owner;
        Qty qty;         // visible
        Qty hidden = 0;  // icebergs only
        Qty tip = 0;     // 0 = not an iceberg
        Qty total() const { return qty + hidden; }
    };
    using Queue = std::list<Order>;
    using Ladder = std::map<std::int32_t, Queue, std::greater<>>;  // key order: best first
    struct Where {
        SymbolId symbol;
        Side side;
        std::int32_t key;
        Queue::iterator it;
    };

public:
    explicit ReferenceEngine(std::size_t n_symbols) : books_(n_symbols), auction_(n_symbols) {}

    template <class Emit>
    void process(const Command& c, Emit&& emit) {
        switch (c.type) {
            case CmdType::New: return on_new(c, emit);
            case CmdType::Cancel: return on_cancel(c, emit);
            case CmdType::Replace: return on_replace(c, emit);
            case CmdType::StartAuction: return on_start_auction(c, emit);
            case CmdType::Uncross: return on_uncross(c, emit);
        }
        reject(c, Reason::BadType, emit);
    }

    Bbo bbo(SymbolId s) const {
        Bbo b;
        const auto total = [](const Queue& q) {
            std::uint64_t t = 0;
            for (const auto& o : q) t += o.qty;
            return t;
        };
        const auto& bids = books_[s][0];
        const auto& asks = books_[s][1];
        if (!bids.empty()) b.bid = bids.begin()->first, b.bid_qty = total(bids.begin()->second);
        if (!asks.empty()) b.ask = -asks.begin()->first, b.ask_qty = total(asks.begin()->second);
        return b;
    }
    std::size_t live() const { return where_.size(); }
    bool in_auction(SymbolId s) const { return auction_[s]; }

private:
    template <class Emit>
    void reject(const Command& c, Reason r, Emit& emit) {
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
        emit(e);
    }
    static Event make(EventType t, const Command& c, OrderId id, OwnerId owner, SymbolId sym,
                      Side side, Price price, Qty qty, Qty leaves) {
        Event e;
        e.type = t;
        e.order_id = id;
        e.token = c.token;
        e.ts = c.ts;
        e.owner = owner;
        e.symbol = sym;
        e.side = side;
        e.price = price;
        e.qty = qty;
        e.leaves = leaves;
        return e;
    }

    template <class Emit>
    void on_new(const Command& c, Emit& emit) {
        if (const Reason r = validate_new(c, books_.size()); r != Reason::None)
            return reject(c, r, emit);
        if (auction_[c.symbol] && c.ord != OrdType::Limit)
            return reject(c, Reason::AuctionOnly, emit);
        const bool market = c.ord == OrdType::Market;
        const std::int32_t limit =
            market ? INT32_MIN : price_to_key(opposite(c.side), c.price);
        const Ladder& opp = books_[c.symbol][index_of(opposite(c.side))];
        if (c.ord == OrdType::PostOnly && !opp.empty() && opp.begin()->first >= limit)
            return reject(c, Reason::WouldCross, emit);
        if (c.ord == OrdType::Fok) {
            // Play the match on a copy of each level and see how far it gets.
            std::uint64_t got = 0;
            bool stop = false;
            for (auto l = opp.begin(); l != opp.end() && l->first >= limit && !stop; ++l)
                for (Queue q = l->second; !q.empty() && got < c.qty && !stop; q.pop_front()) {
                    Order o = q.front();
                    stop = o.owner == c.owner;
                    if (stop) break;
                    got += o.qty;
                    if (o.hidden) show_next_tip(o), q.push_back(o);
                }
            if (got < c.qty) return reject(c, Reason::NoLiquidity, emit);
        }
        const OrderId id = ++last_id_;
        const Price price = market ? 0 : c.price;
        emit(make(EventType::Accepted, c, id, c.owner, c.symbol, c.side, price, c.qty, c.qty));
        const Qty tip = c.display < c.qty ? c.display : 0;
        run(c, id, c.symbol, c.side, price, limit, c.qty, tip,
            c.ord == OrdType::Limit || c.ord == OrdType::PostOnly, emit);
    }

    template <class Emit>
    void run(const Command& c, OrderId id, SymbolId sym, Side side, Price price,
             std::int32_t limit, Qty left, Qty tip, bool may_rest, Emit& emit) {
        Ladder& opp = books_[sym][index_of(opposite(side))];
        bool self = false;
        while (!auction_[sym] && left && !opp.empty() && opp.begin()->first >= limit) {
            const auto lvl = opp.begin();
            const Order m = lvl->second.front();
            if (m.owner == c.owner) {
                self = true;
                break;
            }
            const Qty q = std::min(left, m.qty);
            left -= q;
            Event e = make(EventType::Trade, c, m.id, m.owner, sym, opposite(side),
                           key_to_price(opposite(side), lvl->first), q, m.qty - q);
            e.other_id = id;
            e.other_owner = c.owner;
            e.other_leaves = left;
            emit(e);
            take_from_front(c, sym, opposite(side), q, emit);
        }
        if (!left) return;
        if (may_rest && !self) {
            const auto key = price_to_key(side, price);
            Queue& q = books_[sym][index_of(side)][key];
            const Qty shown = tip ? std::min(tip, left) : left;
            q.push_back({id, c.owner, shown, left - shown, tip});
            where_[id] = {sym, side, key, std::prev(q.end())};
            emit(make(EventType::Rested, c, id, c.owner, sym, side, price, shown, left));
        } else {
            Event e = make(EventType::Canceled, c, id, c.owner, sym, side, price, left, 0);
            e.reason = self ? Reason::SelfTrade : Reason::IocRemainder;
            emit(e);
        }
    }

    static void show_next_tip(Order& o) {
        o.qty = std::min(o.tip, o.hidden);
        o.hidden -= o.qty;
    }
    // The first order in the queue traded q shares.
    template <class Emit>
    void take_from_front(const Command& c, SymbolId sym, Side side, Qty q, Emit& emit) {
        Ladder& ladder = books_[sym][index_of(side)];
        const auto lvl = ladder.begin();
        Queue& queue = lvl->second;
        queue.front().qty -= q;
        if (queue.front().qty != 0) return;
        Order o = queue.front();
        queue.pop_front();
        where_.erase(o.id);
        if (o.hidden != 0) {  // same owner, new id, back of the queue
            const OrderId old_id = o.id;
            o.id = ++last_id_;
            show_next_tip(o);
            queue.push_back(o);
            where_[o.id] = {sym, side, lvl->first, std::prev(queue.end())};
            Event e = make(EventType::Replenished, c, old_id, o.owner, sym, side,
                           key_to_price(side, lvl->first), o.qty, o.total());
            e.other_id = o.id;
            emit(e);
        }
        if (queue.empty()) ladder.erase(lvl);
    }

    void erase(const Where& w) {
        Ladder& l = books_[w.symbol][index_of(w.side)];
        const auto lvl = l.find(w.key);
        lvl->second.erase(w.it);
        if (lvl->second.empty()) l.erase(lvl);
    }

    template <class Emit>
    void on_cancel(const Command& c, Emit& emit) {
        const auto f = where_.find(c.order_id);
        if (f == where_.end() || f->second.it->owner != c.owner)
            return reject(c, Reason::UnknownOrder, emit);
        const Where w = f->second;
        Event e = make(EventType::Canceled, c, c.order_id, c.owner, w.symbol, w.side,
                       key_to_price(w.side, w.key), w.it->total(), 0);
        e.reason = Reason::UserRequest;
        e.on_book = 1;
        where_.erase(f);
        erase(w);
        emit(e);
    }

    template <class Emit>
    void on_replace(const Command& c, Emit& emit) {
        const auto f = where_.find(c.order_id);
        if (f == where_.end() || f->second.it->owner != c.owner)
            return reject(c, Reason::UnknownOrder, emit);
        if (c.qty == 0 || c.qty > kMaxOrderQty) return reject(c, Reason::BadQty, emit);
        if (c.price <= 0 || c.price > kMaxPrice || c.price % kPennyTick != 0)
            return reject(c, Reason::BadPrice, emit);
        const Where w = f->second;
        const Qty tip = w.it->tip;
        if (tip && tip_too_small(c.qty, tip)) return reject(c, Reason::BadDisplay, emit);
        if (c.price == key_to_price(w.side, w.key) && c.qty <= w.it->total()) {
            const Qty before = w.it->qty;
            w.it->qty = std::min(before, c.qty);  // hidden shares go first
            w.it->hidden = c.qty - w.it->qty;
            const Qty removed = before - w.it->qty;
            return emit(make(EventType::Reduced, c, c.order_id, c.owner, w.symbol, w.side,
                             c.price, removed, c.qty));
        }
        where_.erase(f);
        erase(w);
        const OrderId id = ++last_id_;
        Event e = make(EventType::Replaced, c, c.order_id, c.owner, w.symbol, w.side, c.price,
                       c.qty, c.qty);
        e.other_id = id;
        emit(e);
        run(c, id, w.symbol, w.side, c.price, price_to_key(opposite(w.side), c.price), c.qty, tip,
            true, emit);
    }

    template <class Emit>
    void on_start_auction(const Command& c, Emit& emit) {
        if (const Reason r = validate_operator(c, books_.size()); r != Reason::None)
            return reject(c, r, emit);
        if (auction_[c.symbol]) return reject(c, Reason::NotAllowed, emit);
        auction_[c.symbol] = true;
        emit(make(EventType::AuctionStarted, c, 0, c.owner, c.symbol, Side::Buy, 0, 0, 0));
    }

    template <class Emit>
    void on_uncross(const Command& c, Emit& emit) {
        if (const Reason r = validate_operator(c, books_.size()); r != Reason::None)
            return reject(c, r, emit);
        if (!auction_[c.symbol]) return reject(c, Reason::NotAllowed, emit);
        const auto [price, volume] = auction_price(c.symbol);
        for (std::uint64_t left = volume; left != 0;) {
            const Order sell = books_[c.symbol][1].begin()->second.front();
            const Order buy = books_[c.symbol][0].begin()->second.front();
            const Qty q = std::min(sell.qty, buy.qty);
            left -= q;
            Event e = make(EventType::Trade, c, sell.id, sell.owner, c.symbol, Side::Sell, price, q,
                           sell.qty - q);
            e.auction = 1;
            e.other_id = buy.id;
            e.other_owner = buy.owner;
            e.other_leaves = buy.qty - q;
            emit(e);
            take_from_front(c, c.symbol, Side::Sell, q, emit);
            take_from_front(c, c.symbol, Side::Buy, q, emit);
        }
        auction_[c.symbol] = false;
        const auto shown = static_cast<Qty>(std::min<std::uint64_t>(volume, UINT32_MAX));
        emit(make(EventType::Uncrossed, c, 0, c.owner, c.symbol, Side::Buy, price, shown, 0));
    }

    // Tries every price where the answer can change: each order's price and one
    // cent to both sides. The best ones are next to each other; take the middle.
    std::pair<Price, std::uint64_t> auction_price(SymbolId s) const {
        std::map<Price, std::uint64_t> supply, demand;
        for (const auto& [key, q] : books_[s][0])
            for (const Order& o : q) demand[key] += o.total();
        for (const auto& [key, q] : books_[s][1])
            for (const Order& o : q) supply[-key] += o.total();
        std::uint64_t best_volume = 0, best_left = 0;
        Price lo = 0, hi = 0;
        const auto try_price = [&](Price p) {
            std::uint64_t buy = 0, sell = 0;
            for (const auto& [price, q] : demand) buy += price >= p ? q : 0;
            for (const auto& [price, q] : supply) sell += price <= p ? q : 0;
            const std::uint64_t volume = std::min(buy, sell), left = std::max(buy, sell) - volume;
            if (volume == 0 || volume < best_volume) return;
            if (volume > best_volume || left < best_left) {
                best_volume = volume;
                best_left = left;
                lo = hi = p;
            } else if (left == best_left) {
                lo = std::min(lo, p);
                hi = std::max(hi, p);
            }
        };
        for (const auto* side : {&demand, &supply})
            for (const auto& [price, q] : *side)
                for (const Price p : {price - kPennyTick, price, price + kPennyTick}) try_price(p);
        return {lo + (hi - lo) / 2 / kPennyTick * kPennyTick, best_volume};
    }

    std::vector<std::array<Ladder, 2>> books_;
    std::vector<bool> auction_;
    std::unordered_map<OrderId, Where> where_;
    OrderId last_id_ = 0;
};

}  // namespace le
