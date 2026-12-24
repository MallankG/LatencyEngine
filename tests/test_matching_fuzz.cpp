// Differential test: the fast engine and the simple engine get the same random
// commands and must produce the same events, one by one.
#include <gtest/gtest.h>

#include <cstring>
#include <unordered_map>

#include "le/baseline/order_flow.hpp"
#include "le/baseline/reference_engine.hpp"
#include "le/match/matching_engine.hpp"

namespace {
using namespace le;

void run_differential(const FlowConfig& cfg, int steps, int check_every) {
    MatchingEngine fast(cfg.symbols, 200'000);
    ReferenceEngine slow(cfg.symbols);
    OrderFlow flow(cfg);
    // The two engines number orders differently, so translate fast id -> slow id.
    std::unordered_map<OrderId, OrderId> to_slow;
    std::vector<Event> fe, se;
    for (int step = 0; step < steps; ++step) {
        const Command c = flow.next();
        Command sc = c;
        if (c.order_id) sc.order_id = to_slow.at(c.order_id);
        fe.clear();
        se.clear();
        fast.process(c, [&](const Event& e) { fe.push_back(e); });
        slow.process(sc, [&](const Event& e) { se.push_back(e); });
        ASSERT_EQ(fe.size(), se.size()) << "step " << step;
        for (std::size_t i = 0; i < fe.size(); ++i) {
            Event e = fe[i];
            if (e.type == EventType::Accepted) to_slow[e.order_id] = se[i].order_id;
            if (e.type == EventType::Replaced) to_slow[e.other_id] = se[i].other_id;
            if (e.order_id) e.order_id = to_slow.at(e.order_id);
            if (e.other_id) e.other_id = to_slow.at(e.other_id);
            ASSERT_EQ(0, std::memcmp(&e, &se[i], sizeof e))
                << "step " << step << " event " << i << " type " << int(e.type);
            flow.observe(fe[i]);
        }
        if (step % check_every == 0) {
            for (std::size_t s = 0; s < cfg.symbols; ++s) {
                const auto sym = static_cast<SymbolId>(s);
                ASSERT_EQ(fast.book(sym).bbo(), slow.bbo(sym)) << "step " << step;
                for (const auto& side : fast.book(sym).sides)
                    ASSERT_TRUE(side.check_invariants(fast.pool())) << "step " << step;
            }
            ASSERT_EQ(fast.pool().live(), slow.live());
        }
    }
}

TEST(MatchingFuzz, RealisticFlow) {
    run_differential({.seed = 11, .symbols = 3, .target_live = 2000}, 300'000, 503);
}
TEST(MatchingFuzz, WildPricesHitColdPathAndRecenter) {
    run_differential({.seed = 12, .symbols = 2, .target_live = 800, .wild = 0.2}, 200'000, 211);
}
TEST(MatchingFuzz, TinyBookEmptiesOften) {
    for (std::uint64_t seed = 100; seed < 130; ++seed)
        run_differential({.seed = seed, .target_live = 6, .wild = 0.3, .weird = 0.3}, 5'000, 1);
}
TEST(MatchingFuzz, EveryOrderType) {
    run_differential({.seed = 13, .symbols = 2, .target_live = 500, .wild = 0.02, .weird = 0.3},
                     200'000, 211);
}
}  // namespace
