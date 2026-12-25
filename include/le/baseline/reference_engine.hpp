#pragma once
// The obvious, slow, easy-to-check matching engine: std::map of std::list.
// Two jobs: the "correct answer" in randomized tests, and the baseline in
// benchmarks. Must follow the same rules as MatchingEngine.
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
        Qty qty;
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
    explicit ReferenceEngine(std::size_t n_symbols) : books_(n_symbols) {}

    template <class Emit>
    void process(const Command& c, Emit&& emit) {
        switch (c.type) {
            case CmdType::New: return on_new(c, emit);
            case CmdType::Cancel: return on_cancel(c, emit);
            case CmdType::Replace: return on_replace(c, emit);
            case CmdType::StartAuction:
            case CmdType::Uncross: break;  // not supported yet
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
        const bool market = c.ord == OrdType::Market;
        const std::int32_t limit =
            market ? INT32_MIN : price_to_key(opposite(c.side), c.price);
        const Ladder& opp = books_[c.symbol][index_of(opposite(c.side))];
        if (c.ord == OrdType::PostOnly && !opp.empty() && opp.begin()->first >= limit)
            return reject(c, Reason::WouldCross, emit);
        if (c.ord == OrdType::Fok) {
            std::uint64_t got = 0;
            bool stop = false;
            for (auto l = opp.begin(); l != opp.end() && l->first >= limit && !stop; ++l)
                for (const auto& o : l->second) {
                    if (got >= c.qty) break;
                    if (o.owner == c.owner) {
                        stop = true;
                        break;
                    }
                    got += o.qty;
                }
            if (got < c.qty) return reject(c, Reason::NoLiquidity, emit);
        }
        const OrderId id = ++last_id_;
        const Price price = market ? 0 : c.price;
        emit(make(EventType::Accepted, c, id, c.owner, c.symbol, c.side, price, c.qty, c.qty));
        run(c, id, c.symbol, c.side, price, limit, c.qty,
            c.ord == OrdType::Limit || c.ord == OrdType::PostOnly, emit);
    }

    template <class Emit>
    void run(const Command& c, OrderId id, SymbolId sym, Side side, Price price,
             std::int32_t limit, Qty left, bool may_rest, Emit& emit) {
        Ladder& opp = books_[sym][index_of(opposite(side))];
        bool self = false;
        while (left && !opp.empty() && opp.begin()->first >= limit) {
            const auto lvl = opp.begin();
            Order& m = lvl->second.front();
            if (m.owner == c.owner) {
                self = true;
                break;
            }
            const Qty q = std::min(left, m.qty);
            left -= q;
            m.qty -= q;
            Event e = make(EventType::Trade, c, m.id, m.owner, sym, opposite(side),
                           key_to_price(opposite(side), lvl->first), q, m.qty);
            e.other_id = id;
            e.other_owner = c.owner;
            e.other_leaves = left;
            if (m.qty == 0) {
                where_.erase(m.id);
                lvl->second.pop_front();
                if (lvl->second.empty()) opp.erase(lvl);
            }
            emit(e);
        }
        if (!left) return;
        if (may_rest && !self) {
            const auto key = price_to_key(side, price);
            Queue& q = books_[sym][index_of(side)][key];
            q.push_back({id, c.owner, left});
            where_[id] = {sym, side, key, std::prev(q.end())};
            emit(make(EventType::Rested, c, id, c.owner, sym, side, price, left, left));
        } else {
            Event e = make(EventType::Canceled, c, id, c.owner, sym, side, price, left, 0);
            e.reason = self ? Reason::SelfTrade : Reason::IocRemainder;
            emit(e);
        }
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
                       key_to_price(w.side, w.key), w.it->qty, 0);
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
        if (c.price == key_to_price(w.side, w.key) && c.qty <= w.it->qty) {
            const Qty removed = w.it->qty - c.qty;
            w.it->qty = c.qty;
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
        run(c, id, w.symbol, w.side, c.price, price_to_key(opposite(w.side), c.price), c.qty, true,
            emit);
    }

    std::vector<std::array<Ladder, 2>> books_;
    std::unordered_map<OrderId, Where> where_;
    OrderId last_id_ = 0;
};

}  // namespace le
