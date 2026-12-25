#pragma once
// One fixed run of everything, squeezed into three numbers. Linux and the
// browser must agree on them, or the browser build does not do the same work.
#include "le/demo/replay.hpp"
#include "le/demo/simulator.hpp"

namespace le::demo {

struct Golden {
    std::uint64_t engine = 0, day = 0;
    std::int64_t cash = 0;
};
inline constexpr std::uint64_t kGoldenEngine = 16099967483236239603ULL;
inline constexpr std::uint64_t kGoldenDay = 12931650186862892960ULL;
inline constexpr std::int64_t kGoldenCash = 4'994'110'000;

inline Golden golden_run() {
    Golden g;
    Simulator s(42);
    s.set_loss(10, 15);
    s.step(20 * kSecond);
    s.user_order(Side::Sell, OrdType::Limit, 5'000, 990'000, 100);
    s.step(5 * kSecond);
    s.auction(true);
    s.step(5 * kSecond);
    s.crash();
    s.restart();
    s.auction(false);
    s.step(20 * kSecond);
    g.engine = s.engine()->state_hash();
    g.cash = s.maker().cash() + s.user_cash();
    g.day = 14695981039346656037ULL;  // FNV-1a over every byte of a made-up day
    for (const std::uint8_t b : make_day(42, 2)) g.day = (g.day ^ b) * 1099511628211ULL;
    return g;
}

}  // namespace le::demo
