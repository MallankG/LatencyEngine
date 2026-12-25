#pragma once
// A crowd of made-up traders for one stock. They place orders around a hidden
// "fair" price that wanders about, and it follows what really trades, so a big
// order from a visitor moves the market.
//
// Integers only: the same seed must give the same orders on Linux and in a browser.
#include <random>
#include <unordered_map>
#include <vector>

#include "le/match/messages.hpp"

namespace le::demo {

class Crowd {
public:
    static constexpr OwnerId kFirst = 100, kCount = 16;
    static constexpr bool owns(OwnerId o) noexcept { return o >= kFirst && o < kFirst + kCount; }

    Crowd(std::uint64_t seed, SymbolId symbol, Price start, std::size_t resting = 300)
        : rng_(seed), symbol_(symbol), fair_(std::int64_t{start} * kSub), target_(resting) {}

    Command next(std::uint64_t ts, bool auction) {
        wander();
        Command c;
        c.symbol = symbol_;
        c.ts = ts;
        const auto dice = below(100);
        const unsigned cancels = open_.size() < target_           ? 25
                                 : open_.size() < target_ * 5 / 4 ? 45
                                                                  : 65;
        if (dice < cancels && !open_.empty()) {
            const Open o = open_[static_cast<std::size_t>(below(open_.size()))];
            c.type = CmdType::Cancel;
            c.order_id = o.id;
            c.owner = o.owner;
            return c;
        }
        c.owner = kFirst + static_cast<OwnerId>(below(kCount));
        c.side = below(2) ? Side::Buy : Side::Sell;
        c.qty = static_cast<Qty>(100 * (1 + below(5)));
        std::int64_t cents;  // how far from fair, away from the other side
        const bool aggressive = !auction && dice >= 88;
        if (aggressive) {
            c.ord = OrdType::Ioc;
            if (below(25) == 0) c.qty *= 6;
            cents = -static_cast<std::int64_t>(below(12));
        } else if (auction) {
            cents = static_cast<std::int64_t>(below(16)) - 5;
        } else {
            const auto r = below(100);
            cents = static_cast<std::int64_t>(r < 30 ? 1 : r < 90 ? 2 + below(9) : 10 + below(40));
            if (below(30) == 0) {
                c.qty *= 6;
                c.display = 100;
            }
        }
        const std::int64_t mid = fair_ / kSub / kPennyTick;
        const std::int64_t p = c.side == Side::Buy ? mid - cents : mid + cents;
        c.price = static_cast<Price>(std::max<std::int64_t>(p, 1) * kPennyTick);
        return c;
    }

    void on_event(const Event& e) {
        if (e.symbol != symbol_) return;
        switch (e.type) {
            case EventType::Rested: add(e.order_id, e.owner); break;
            case EventType::Replenished: add(e.other_id, e.owner); break;
            case EventType::Canceled: remove(e.order_id); break;
            case EventType::Trade:
                if (e.leaves == 0) remove(e.order_id);
                if (e.auction && e.other_leaves == 0) remove(e.other_id);
                fair_ += (std::int64_t{e.price} * kSub - fair_) / 32;
                break;
            default: break;
        }
    }
    std::size_t open() const noexcept { return open_.size(); }

private:
    static constexpr std::int64_t kSub = 64;  // fair_ counts in 1/64 of a price unit
    struct Open {
        OrderId id;
        OwnerId owner;
    };
    std::uint64_t below(std::uint64_t n) { return rng_() % n; }

    void wander() {
        trend_ += static_cast<std::int64_t>(below(33)) - 16;
        trend_ -= trend_ / 48;
        fair_ += trend_ + static_cast<std::int64_t>(below(2201)) - 1100;
        fair_ = std::max<std::int64_t>(fair_, 50'000 * kSub);  // never below $5
    }
    void add(OrderId id, OwnerId owner) {
        if (!owns(owner)) return;
        where_[id] = open_.size();
        open_.push_back({id, owner});
    }
    void remove(OrderId id) {
        const auto it = where_.find(id);
        if (it == where_.end()) return;
        const std::size_t i = it->second;
        where_.erase(it);
        if (i + 1 != open_.size()) {
            open_[i] = open_.back();
            where_[open_[i].id] = i;
        }
        open_.pop_back();
    }

    std::mt19937_64 rng_;
    SymbolId symbol_;
    std::int64_t fair_, trend_ = 0;
    std::size_t target_;
    std::vector<Open> open_;
    std::unordered_map<OrderId, std::size_t> where_;
};

}  // namespace le::demo
