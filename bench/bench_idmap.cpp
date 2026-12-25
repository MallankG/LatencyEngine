// IdMap against std::unordered_map while orders keep coming and going.
// Usage: bench_idmap [cpu=-1]
#include <random>
#include <unordered_map>

#include "bench_util.hpp"
#include "le/memory/id_map.hpp"

namespace {
using namespace le;

struct StdMap {
    explicit StdMap(std::size_t n) { m.reserve(n); }
    bool insert(OrderId k, std::uint32_t v) { return m.emplace(k, v).second; }
    std::uint32_t find(OrderId k) const {
        const auto it = m.find(k);
        return it == m.end() ? 0 : it->second;
    }
    std::uint32_t take(OrderId k) {
        const auto it = m.find(k);
        if (it == m.end()) return 0;
        const auto v = it->second;
        m.erase(it);
        return v;
    }
    std::unordered_map<OrderId, std::uint32_t> m;
};

constexpr std::size_t kBatch = 1000;

// Each round: insert kBatch new ids, find kBatch random live ids, remove
// kBatch random live ids. The number of live ids stays the same.
struct Ops {
    std::vector<OrderId> initial, insert, find, take;
};

// Ids grow with random small gaps, like the ones exchanges hand out.
Ops generate(std::size_t live, std::size_t rounds) {
    std::mt19937_64 rng(5);
    Ops o;
    OrderId last = 1'000'000;
    const auto next_id = [&] { return last += 1 + rng() % 4; };
    std::vector<OrderId> alive;
    for (std::size_t i = 0; i < live; ++i) alive.push_back(next_id());
    o.initial = alive;
    for (std::size_t r = 0; r < rounds; ++r) {
        for (std::size_t i = 0; i < kBatch; ++i) {
            alive.push_back(next_id());
            o.insert.push_back(alive.back());
        }
        for (std::size_t i = 0; i < kBatch; ++i) o.find.push_back(alive[rng() % alive.size()]);
        for (std::size_t i = 0; i < kBatch; ++i) {
            const auto at = rng() % alive.size();
            o.take.push_back(alive[at]);
            alive[at] = alive.back();
            alive.pop_back();
        }
    }
    return o;
}

struct Result {
    bench::Runs insert, find, take;
    std::vector<Histogram> h{3};
    std::uint64_t sum = 0;
};

template <class Map, bool kTimeEachOp>
void run(const Ops& o, std::size_t capacity, Result& res) {
    Map m(capacity);
    std::uint32_t v = 0;
    for (const auto k : o.initial) m.insert(k, ++v);
    std::uint64_t total[3] = {}, sum = 0;
    const auto phase = [&](unsigned which, const std::vector<OrderId>& keys, std::size_t from, auto&& op) {
        const auto t0 = ticks_begin();
        for (std::size_t i = from; i < from + kBatch; ++i) {
            if constexpr (kTimeEachOp) {
                const auto s = ticks_begin();
                op(keys[i]);
                res.h[which].record(ticks_end() - s);
            } else {
                op(keys[i]);
            }
        }
        total[which] += ticks_end() - t0;
    };
    for (std::size_t at = 0; at < o.insert.size(); at += kBatch) {
        phase(0, o.insert, at, [&](OrderId k) { sum += m.insert(k, ++v); });
        phase(1, o.find, at, [&](OrderId k) { sum += m.find(k); });
        phase(2, o.take, at, [&](OrderId k) { sum += m.take(k); });
    }
    if constexpr (!kTimeEachOp) {
        res.insert.add(total[0], o.insert.size());
        res.find.add(total[1], o.find.size());
        res.take.add(total[2], o.take.size());
    }
    res.sum = sum;
}

void compare(std::size_t live) {
    const Ops o = generate(live, 2'000);
    const std::size_t capacity = live + kBatch;
    Result a, b;
    for (int r = 0; r < 5; ++r) {
        run<IdMap, false>(o, capacity, a);
        run<StdMap, false>(o, capacity, b);
        bench::require(a.sum == b.sum, "both maps gave the same answers");
    }
    run<IdMap, true>(o, capacity, a);
    run<StdMap, true>(o, capacity, b);
    std::printf("--- %zu live ids, %zu of each operation ---\n", live, o.insert.size());
    bench::Runs::print_header();
    a.insert.print_row("IdMap          insert");
    b.insert.print_row("unordered_map  insert");
    a.find.print_row("IdMap          find");
    b.find.print_row("unordered_map  find");
    a.take.print_row("IdMap          take");
    b.take.print_row("unordered_map  take");
    Histogram::print_header();
    const char* names[3] = {"insert", "find", "take"};
    for (unsigned i = 0; i < 3; ++i) {
        a.h[i].print_row((std::string("IdMap          ") + names[i]).c_str(), ns_per_tick());
        b.h[i].print_row((std::string("unordered_map  ") + names[i]).c_str(), ns_per_tick());
    }
    std::printf("\n");
}
}  // namespace

int main(int argc, char** argv) {
    bench::print_env("bench_idmap", bench::arg_int(argc, argv, 1, -1));
    compare(10'000);
    compare(100'000);
    compare(1'000'000);
}
