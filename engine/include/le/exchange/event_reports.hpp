#pragma once
// From engine events to private reports: who has which orders, which command is
// finished, and what each client is told. Every kind of event is handled here and
// only here. Used by the single exchange and by each copy of a cluster.
//
// `Host` provides
//   AccountOrders* account_of(OwnerId)               null = nobody we know
//   void report(AccountOrders&, const ExecReport&)   to the client, if there is one
//
// Every command ends with exactly one of: Rejected, Rested, Canceled, Reduced,
// AuctionStarted, Uncrossed, or a Trade that leaves the taker with 0 shares.
// That is when in_flight goes down.
#include <vector>

#include "le/exchange/open_orders.hpp"
#include "le/match/messages.hpp"
#include "le/net/order_entry.hpp"

namespace le {

struct AccountOrders {
    OwnerId owner = 0;              // what the engine sees; kOperator for the operator
    bool closing = false;           // its orders are being cancelled
    OpenOrders::List open;
    std::uint64_t in_flight = 0;    // commands sent to the engine, not finished yet
    std::vector<OrderId> to_cancel;  // closing: cancels still to be queued
};

LE_INLINE net::ExecReport report_for(const Event& e, net::ExecKind kind) noexcept {
    net::ExecReport r;
    r.kind = kind;
    r.reason = e.reason;
    r.side = e.side;
    r.symbol = e.symbol;
    r.token = e.token;
    r.order_id = e.order_id;
    r.price = e.price;
    r.last_qty = e.qty;
    r.leaves = e.leaves;
    return r;
}

template <class Host>
class EventReports {
public:
    EventReports(Host& host, std::uint32_t max_orders) : host_(host), open_(max_orders) {}

    OpenOrders& open() noexcept { return open_; }

    void on_event(const Event& e) {
        if (e.type == EventType::Trade) return on_trade(e);
        AccountOrders* a = host_.account_of(e.owner);
        if (LE_UNLIKELY(a == nullptr)) return;
        switch (e.type) {
            case EventType::Accepted: host_.report(*a, report_for(e, net::ExecKind::Accepted)); break;
            case EventType::Rejected: {
                net::ExecReport r = report_for(e, net::ExecKind::Rejected);
                r.leaves = 0;
                host_.report(*a, r);
                --a->in_flight;
                break;
            }
            case EventType::Rested:
                add_open(*a, e, e.order_id);
                --a->in_flight;
                break;
            case EventType::Canceled:
                host_.report(*a, report_for(e, net::ExecKind::Canceled));
                if (e.on_book) forget(*a, e.order_id);
                --a->in_flight;
                break;
            case EventType::Reduced: {  // a Replace that kept id and queue position
                net::ExecReport r = report_for(e, net::ExecKind::Replaced);
                r.new_order_id = e.order_id;
                r.last_qty = e.leaves;
                host_.report(*a, r);
                if (OpenOrder* o = open_.find(e.order_id)) o->qty = e.leaves;
                --a->in_flight;
                break;
            }
            case EventType::Replaced: {  // Rested or a Trade follows
                net::ExecReport r = report_for(e, net::ExecKind::Replaced);
                r.new_order_id = e.other_id;
                host_.report(*a, r);
                forget(*a, e.order_id);
                break;
            }
            case EventType::Replenished: {  // nobody's command: an iceberg shows its next part
                net::ExecReport r = report_for(e, net::ExecKind::Replaced);
                r.token = 0;  // the event carries the token of whoever traded
                r.new_order_id = e.other_id;
                r.last_qty = e.leaves;
                host_.report(*a, r);
                forget(*a, e.order_id);
                add_open(*a, e, e.other_id);
                break;
            }
            case EventType::AuctionStarted:
                host_.report(*a, report_for(e, net::ExecKind::AuctionStarted));
                --a->in_flight;
                break;
            case EventType::Uncrossed:
                host_.report(*a, report_for(e, net::ExecKind::Uncrossed));
                --a->in_flight;
                break;
            case EventType::Trade: break;  // above
        }
    }

private:
    void on_trade(const Event& e) {
        fill_resting(e, e.owner, e.order_id, e.leaves, e.side);
        // In an auction both orders were resting. Otherwise other_id is the order
        // that just came in, and it is somebody's unfinished command.
        if (LE_UNLIKELY(e.auction != 0))
            return fill_resting(e, e.other_owner, e.other_id, e.other_leaves, opposite(e.side));
        if (AccountOrders* taker = host_.account_of(e.other_owner)) {
            net::ExecReport r = report_for(e, net::ExecKind::Fill);
            r.order_id = e.other_id;
            r.side = opposite(e.side);
            r.leaves = e.other_leaves;
            host_.report(*taker, r);
            if (e.other_leaves == 0) --taker->in_flight;
        }
    }
    void fill_resting(const Event& e, OwnerId owner, OrderId id, Qty leaves, Side side) {
        AccountOrders* a = host_.account_of(owner);
        OpenOrder* o = open_.find(id);
        if (LE_UNLIKELY(a == nullptr)) return;
        // The event's `leaves` is only the visible part of an iceberg. We know the
        // whole, and "0 left" must mean to the client that the order is gone.
        if (LE_LIKELY(o != nullptr)) leaves = o->qty -= e.qty;
        net::ExecReport r = report_for(e, net::ExecKind::Fill);
        r.token = 0;  // the event carries the TAKER's token: not the maker's business
        r.order_id = id;
        r.side = side;
        r.leaves = leaves;
        host_.report(*a, r);
        if (leaves == 0) forget(*a, id);
    }
    LE_INLINE void add_open(AccountOrders& a, const Event& e, OrderId id) {
        open_.add(a.open, {id, kNil, kNil, e.price, e.leaves, a.owner, e.symbol, e.side, 0});
        // The client hung up while this order was on its way to the book.
        if (LE_UNLIKELY(a.closing)) a.to_cancel.push_back(id);
    }
    LE_INLINE void forget(AccountOrders& a, OrderId id) noexcept {
        if (OpenOrder* o = open_.find(id)) open_.remove(a.open, *o);
    }

    Host& host_;
    OpenOrders open_;
};

}  // namespace le
