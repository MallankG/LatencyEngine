#pragma once
// Seeded random order flow shaped roughly like a real book: most orders land
// near the best price, most get cancelled, few trade. SYNTHETIC: good for
// comparing designs, not a claim about any real market.
#include <algorithm>
#include <random>
#include <unordered_map>
#include <vector>

#include "le/match/messages.hpp"

namespace le {

struct FlowConfig {
    std::uint64_t seed = 1;
    std::size_t symbols = 1;
    std::uint32_t owners = 8;
    std::size_t target_live = 10'000;  // resting orders the flow hovers around
    double wild = 0.0;   // share of far-away prices (stress the cold path)
    double weird = 0.0;  // share of invalid / IOC / FOK / market / post-only orders
    // At 0 these draw no random numbers, so the flow is the same as without them.
    double iceberg = 0.0;  // share of new orders that show only a part
    double auction = 0.0;  // chance per command to start or end an auction
};

// Feed it the events of each command so it knows which ids are live.
class OrderFlow {
public:
    explicit OrderFlow(const FlowConfig& cfg)
        : cfg_(cfg), rng_(cfg.seed), mid_(cfg.symbols, 1'500'000), auction_(cfg.symbols) {}

    Command next() {
        Command c;
        c.token = ++token_;
        c.ts = token_ * 100;
        if (cfg_.auction > 0 && unit() < cfg_.auction) {
            c.owner = kOperator;
            c.symbol = static_cast<SymbolId>(below(cfg_.symbols));
            c.type = auction_[c.symbol] ? CmdType::Uncross : CmdType::StartAuction;
            if (unit() < cfg_.weird) c.owner = 1;  // not allowed
            if (unit() < cfg_.weird) c.type = CmdType::StartAuction;
            return c;
        }
        const bool grow = live_.size() < cfg_.target_live;
        const double u = unit();
        if (!live_.empty() && u > (grow ? 0.65 : 0.45)) {
            const auto pick = below(live_.size());
            const Live& l = live_[pick];
            c.order_id = l.id;
            c.owner = l.owner;
            if (unit() < 0.85) {
                c.type = CmdType::Cancel;
            } else {
                c.type = CmdType::Replace;
                c.qty = 100 * static_cast<Qty>(1 + below(10));
                c.price = unit() < 0.3 ? l.price : price_near(l.symbol, l.side);
            }
            if (unit() < cfg_.weird * 0.2) ++c.owner;  // someone else's order
            return c;
        }
        c.symbol = static_cast<SymbolId>(below(cfg_.symbols));
        c.owner = 1 + static_cast<OwnerId>(below(cfg_.owners));
        c.side = below(2) ? Side::Sell : Side::Buy;
        c.qty = 100 * static_cast<Qty>(1 + below(10));
        if (unit() < 0.01) mid_[c.symbol] += below(2) ? kPennyTick : -kPennyTick;
        c.price = price_near(c.symbol, c.side);
        if (unit() < cfg_.wild)
            c.price = kPennyTick * static_cast<Price>(1 + below(unit() < 0.5 ? 30'000 : 19'999'999));
        if (unit() < cfg_.weird) {
            switch (below(8)) {
                case 0: c.qty = 0; break;
                case 1: c.price += 1; break;
                case 2: c.symbol = static_cast<SymbolId>(cfg_.symbols); break;
                case 3: c.ord = OrdType::Fok; c.qty *= 5; break;
                case 4: c.ord = OrdType::PostOnly; break;
                case 5: c.ord = OrdType::Market; break;
                default: c.ord = OrdType::Ioc; break;
            }
        }
        if (cfg_.iceberg > 0 && unit() < cfg_.iceberg) {
            c.display = 10 * static_cast<Qty>(1 + below(30));  // may be more than qty: plain
            c.qty *= static_cast<Qty>(1 + below(4));
        }
        return c;
    }

    void observe(const Event& e) {
        switch (e.type) {
            case EventType::Rested: add(e.order_id, e); break;
            case EventType::Replenished: add(e.other_id, e); break;
            case EventType::AuctionStarted: auction_[e.symbol] = true; break;
            case EventType::Uncrossed: auction_[e.symbol] = false; break;
            case EventType::Trade:
                if (e.leaves == 0) forget(e.order_id);
                if (e.auction && e.other_leaves == 0) forget(e.other_id);
                break;
            case EventType::Canceled:
                if (e.on_book) forget(e.order_id);
                break;
            case EventType::Replaced: forget(e.order_id); break;
            default: break;
        }
    }

private:
    struct Live {
        OrderId id;
        OwnerId owner;
        Price price;
        SymbolId symbol;
        Side side;
    };
    double unit() { return static_cast<double>(rng_() >> 11) * 0x1.0p-53; }
    std::uint64_t below(std::uint64_t n) { return rng_() % n; }

    Price price_near(SymbolId s, Side side) {
        // Geometric distance from the mid; slightly crossing now and then.
        int d = -1;
        if (auction_[s]) d -= 4;  // overlap more, so that an auction has work to do
        while (d < 200 && unit() < 0.88) ++d;
        const Price p = side == Side::Buy ? mid_[s] - d * kPennyTick : mid_[s] + d * kPennyTick;
        return std::max(p, kPennyTick);
    }
    void add(OrderId id, const Event& e) {
        index_[id] = live_.size();
        live_.push_back({id, e.owner, e.price, e.symbol, e.side});
    }
    void forget(OrderId id) {
        const auto f = index_.find(id);
        if (f == index_.end()) return;
        const std::size_t i = f->second;
        index_.erase(f);
        if (i + 1 != live_.size()) {
            live_[i] = live_.back();
            index_[live_[i].id] = i;
        }
        live_.pop_back();
    }

    FlowConfig cfg_;
    std::mt19937_64 rng_;
    std::vector<Price> mid_;
    std::vector<bool> auction_;  // which stocks are in an auction now
    std::vector<Live> live_;
    std::unordered_map<OrderId, std::size_t> index_;
    std::uint64_t token_ = 0;
};

}  // namespace le
