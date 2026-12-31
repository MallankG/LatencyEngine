#pragma once
// The simple second version of a cluster exchange's rules: takes the agreed list and
// says which replies each client must have got. Built on ReferenceEngine and
// std::map, without a line in common with Replica. Tests compare the two.
#include <map>
#include <memory>
#include <set>
#include <stdexcept>
#include <vector>

#include "le/baseline/reference_engine.hpp"
#include "le/cluster/replica.hpp"

namespace le {

class ReferenceReplies {
public:
    explicit ReferenceReplies(const cluster::ReplicaConfig& cfg)
        : cfg_(cfg), slow_(cfg.symbols.size()), ids_(cfg.symbols.size(), cfg.max_orders) {
        for (const AccountConfig& a : cfg.accounts) {
            people_[a.id].owner = a.is_operator ? kOperator : a.id;
            if (a.is_operator) operator_ = a.id;
        }
    }

    void apply(const raft::Entry& entry) {
        ++count_;
        const Command& c = entry.command;
        if (c.type == cluster::kNoteNewLeader) return;
        const OwnerId id = c.owner == kOperator ? operator_ : c.owner;
        if (id == 0 || (!cfg_.accounts.empty() && !people_.contains(id))) return;
        Person& p = people_[id];
        p.owner = c.owner;
        if (entry.request != 0) {
            if (entry.request != p.requests + 1) return;
            ++p.requests;
        }
        if (c.type == kNoteKeepOrders) return;
        if (c.type == cluster::kNoteCancelAll) {
            std::map<std::uint64_t, OrderId, std::greater<>> newest_first;
            for (const auto& [order, o] : orders_)
                if (o.person == id) newest_first[o.since] = order;
            for (const auto& [since, order] : newest_first) {
                Command cancel;
                cancel.type = CmdType::Cancel;
                cancel.owner = c.owner;
                cancel.order_id = order;
                match(cancel);
            }
            return;
        }
        Reason no = Reason::None;
        const bool floor = c.type == CmdType::StartAuction || c.type == CmdType::Uncross;
        if (c.owner == kOperator && !floor) no = Reason::NotAllowed;
        else if (c.type != CmdType::Cancel && count_ + cfg_.max_orders > cfg_.journal_capacity)
            no = net::kJournalFull;
        else if (c.type == CmdType::New && open_orders(id) >= cfg_.max_open_per_account)
            no = net::kTooManyOrders;
        if (no == Reason::None) return match(c);
        tell(id, {.kind = net::ExecKind::Rejected, .reason = no, .side = c.side, .symbol = c.symbol,
                  .token = c.token, .order_id = c.order_id, .price = c.price, .last_qty = c.qty});
    }

    const std::vector<net::ExecReport>& replies(OwnerId id) { return people_[id].replies; }
    std::uint32_t requests(OwnerId id) { return people_[id].requests; }

private:
    struct Person {
        OwnerId owner = 0;
        std::uint32_t requests = 0;
        std::vector<net::ExecReport> replies;
    };
    struct Order {
        OwnerId person;
        std::uint64_t since;
        Qty left;
    };

    void tell(OwnerId id, net::ExecReport r) {
        r.number = static_cast<std::uint32_t>(people_[id].replies.size() + 1);
        people_[id].replies.push_back(r);
    }
    std::uint32_t open_orders(OwnerId id) const {
        std::uint32_t n = 0;
        for (const auto& [order, o] : orders_) n += o.person == id;
        return n;
    }
    // The two engines number their orders differently. The fast one runs next to the
    // slow one, but only as a dictionary: what happens is decided by the slow one.
    void match(const Command& c) {
        std::vector<Event> fast, slow;
        ids_.process(c, [&](const Event& e) { fast.push_back(e); });
        Command sc = c;
        if (c.order_id != 0) {
            const auto known = to_slow_.find(c.order_id);
            sc.order_id = known != to_slow_.end() ? known->second : ~OrderId{0};
        }
        slow_.process(sc, [&](const Event& e) { slow.push_back(e); });
        if (fast.size() != slow.size()) throw std::logic_error("the two engines disagree");
        for (std::size_t i = 0; i < slow.size(); ++i) {
            const Event& f = fast[i];
            if (f.type == EventType::Accepted) learn(f.order_id, slow[i].order_id);
            if (f.type == EventType::Replaced || f.type == EventType::Replenished)
                learn(f.other_id, slow[i].other_id);
        }
        for (Event e : slow) {
            e.order_id = e.type == EventType::Rejected ? c.order_id : fast_id(e.order_id);
            e.other_id = fast_id(e.other_id);
            happened(e);
        }
    }
    void learn(OrderId fast, OrderId slow) {
        if (!to_slow_.emplace(fast, slow).second) throw std::logic_error("an order id was used twice");
        to_fast_[slow] = fast;
    }
    OrderId fast_id(OrderId slow) const { return slow == 0 ? 0 : to_fast_.at(slow); }

    void happened(const Event& e) {
        using net::ExecKind;
        const OwnerId id = e.owner == kOperator ? operator_ : e.owner;
        net::ExecReport r{.reason = e.reason, .side = e.side, .symbol = e.symbol, .token = e.token,
                          .order_id = e.order_id, .price = e.price, .last_qty = e.qty, .leaves = e.leaves};
        const auto say = [&](ExecKind kind) { r.kind = kind; tell(id, r); };
        switch (e.type) {
            case EventType::Accepted: return say(ExecKind::Accepted);
            case EventType::Rejected: r.leaves = 0; return say(ExecKind::Rejected);
            case EventType::Rested: orders_[e.order_id] = {id, ++clock_, e.leaves}; return;
            case EventType::Canceled: orders_.erase(e.order_id); return say(ExecKind::Canceled);
            case EventType::Reduced:
                orders_.at(e.order_id).left = e.leaves;
                r.new_order_id = e.order_id;
                r.last_qty = e.leaves;
                return say(ExecKind::Replaced);
            case EventType::Replaced:
                orders_.erase(e.order_id);
                r.new_order_id = e.other_id;
                return say(ExecKind::Replaced);
            case EventType::Replenished:
                orders_.erase(e.order_id);
                orders_[e.other_id] = {id, ++clock_, e.leaves};
                r.token = 0;
                r.new_order_id = e.other_id;
                r.last_qty = e.leaves;
                return say(ExecKind::Replaced);
            case EventType::AuctionStarted: return say(ExecKind::AuctionStarted);
            case EventType::Uncrossed: return say(ExecKind::Uncrossed);
            case EventType::Trade: break;
        }
        const auto fill = [&](OrderId order, OwnerId person, Side side, bool resting, Qty left) {
            r.kind = ExecKind::Fill;
            r.order_id = order;
            r.side = side;
            r.token = resting ? 0 : e.token;
            if (resting) {
                left = orders_.at(order).left -= e.qty;
                if (left == 0) orders_.erase(order);
            }
            r.leaves = left;
            tell(person, r);
        };
        fill(e.order_id, e.owner, e.side, true, 0);
        fill(e.other_id, e.other_owner, opposite(e.side), e.auction != 0, e.other_leaves);
    }

    const cluster::ReplicaConfig cfg_;
    ReferenceEngine slow_;
    MatchingEngine ids_;
    std::map<OrderId, OrderId> to_slow_, to_fast_;
    std::map<OwnerId, Person> people_;
    std::map<OrderId, Order> orders_;
    OwnerId operator_ = 0;
    std::uint64_t clock_ = 0, count_ = 0;
};

}  // namespace le
