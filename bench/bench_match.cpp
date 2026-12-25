// MatchingEngine against the std::map/std::list ReferenceEngine, on exactly the
// same commands. Usage: bench_match [cpu=-1] [measured_commands=1000000]
#include <memory>

#include "bench_util.hpp"
#include "le/baseline/order_flow.hpp"
#include "le/baseline/reference_engine.hpp"
#include "le/match/matching_engine.hpp"

namespace {
using namespace le;

enum Kind : std::uint8_t { NewRest, NewMatch, Cancel, Replace, kKinds };
constexpr const char* kKindName[kKinds] = {"new, rests", "new, trades", "cancel", "replace"};

struct Stream {
    std::vector<Command> fast, ref;  // same commands, each engine's own ids
    std::vector<Kind> kind;          // decided here, so the timed loop needs no logic
    std::size_t warm = 0;            // the first `warm` commands only build the book
    std::size_t live = 0;
};

Stream generate(const FlowConfig& cfg, std::uint32_t max_orders, std::size_t measured) {
    Stream s;
    MatchingEngine e(cfg.symbols, max_orders);
    OrderFlow flow(cfg);
    while (s.warm == 0 || s.fast.size() < s.warm + measured) {
        const Command c = flow.next();
        bool traded = false;
        e.process(c, [&](const Event& ev) {
            traded |= ev.type == EventType::Trade;
            flow.observe(ev);
        });
        s.fast.push_back(c);
        // Both engines number orders 1, 2, 3... MatchingEngine keeps that
        // number in the high 32 bits, so the translation is a shift. (If this
        // were ever wrong, the checksum test below would fail.)
        s.ref.push_back(c);
        s.ref.back().order_id = c.order_id >> 32;
        s.kind.push_back(c.type == CmdType::Cancel    ? Cancel
                         : c.type == CmdType::Replace ? Replace
                         : traded                     ? NewMatch
                                                      : NewRest);
        bench::require(s.warm != 0 || s.fast.size() < 20'000'000, "the flow can reach the wanted book size");
        if (s.warm == 0 && e.pool().live() >= cfg.target_live) s.warm = s.fast.size();
    }
    s.live = e.pool().live();
    return s;
}

struct Sink {  // reads every event, so no engine can skip work
    std::uint64_t sum = 0;
    unsigned id_shift;
    LE_INLINE void operator()(const Event& e) noexcept {
        sum = sum * 31 + (e.order_id >> id_shift) + e.qty + e.leaves + static_cast<std::uint64_t>(e.type);
    }
};

template <class Engine>
std::uint64_t throughput(Engine& e, const std::vector<Command>& cmds, std::size_t warm,
                         unsigned shift, bench::Runs& runs) {
    Sink sink{0, shift};
    for (std::size_t i = 0; i < warm; ++i) e.process(cmds[i], sink);
    const auto t0 = ticks_begin();
    for (std::size_t i = warm; i < cmds.size(); ++i) e.process(cmds[i], sink);
    runs.add(ticks_end() - t0, cmds.size() - warm);
    return sink.sum;
}

template <class Engine>
std::uint64_t latency(Engine& e, const std::vector<Command>& cmds, const Stream& s, unsigned shift,
                      std::vector<Histogram>& h) {
    Sink sink{0, shift};
    for (std::size_t i = 0; i < s.warm; ++i) e.process(cmds[i], sink);
    for (std::size_t i = s.warm; i < cmds.size(); ++i) {
        const auto t0 = ticks_begin();
        e.process(cmds[i], sink);
        const auto t1 = ticks_end();
        h[s.kind[i]].record(t1 - t0);
    }
    return sink.sum;
}

void run(std::size_t live, std::size_t symbols, std::size_t measured) {
    const FlowConfig cfg{.seed = 42, .symbols = symbols, .target_live = live};
    const auto max_orders = static_cast<std::uint32_t>(live * 2 + 1000);
    const Stream s = generate(cfg, max_orders, measured);
    std::printf("--- ~%zu live orders, %zu symbol(s), %zu measured commands ---\n", s.live, symbols,
                measured);
    bench::Runs fast_runs, ref_runs;
    std::vector<Histogram> fast_h(kKinds), ref_h(kKinds);
    for (int r = 0; r < 5; ++r) {
        MatchingEngine f(symbols, max_orders);
        const auto a = throughput(f, s.fast, s.warm, 32, fast_runs);
        ReferenceEngine g(symbols);
        const auto b = throughput(g, s.ref, s.warm, 0, ref_runs);
        bench::require(a == b, "both engines produced the same events");
    }
    for (int r = 0; r < 3; ++r) {
        MatchingEngine f(symbols, max_orders);
        const auto a = latency(f, s.fast, s, 32, fast_h);
        ReferenceEngine g(symbols);
        const auto b = latency(g, s.ref, s, 0, ref_h);
        bench::require(a == b, "both engines produced the same events (timed run)");
    }
    bench::Runs::print_header();
    fast_runs.print_row("MatchingEngine");
    ref_runs.print_row("ReferenceEngine");
    Histogram::print_header();
    for (unsigned k = 0; k < kKinds; ++k) {
        fast_h[k].print_row((std::string("Matching   ") + kKindName[k]).c_str(), ns_per_tick());
        ref_h[k].print_row((std::string("Reference  ") + kKindName[k]).c_str(), ns_per_tick());
    }
    std::printf("\n");
}
}  // namespace

int main(int argc, char** argv) {
    bench::print_env("bench_match", bench::arg_int(argc, argv, 1, -1));
    const auto n = static_cast<std::size_t>(bench::arg_int(argc, argv, 2, 1'000'000));
    // Symbols grow with the order count: when the random price of a single stock
    // moves, it trades away old orders, so one OrderFlow stock cannot hold 100k.
    run(1'000, 1, n);
    run(10'000, 10, n);
    run(100'000, 100, n);
    run(100'000, 1'000, n);  // same orders, 10x more books: colder caches
}
