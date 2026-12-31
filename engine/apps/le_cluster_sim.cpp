// Runs simulated clusters: many seeds quickly, or one seed step by step.
#include <chrono>

#include "app.hpp"
#include "le/cluster/sim.hpp"

using namespace le;
using app::ull;

int main(int argc, char** argv) {
    return app::run([&] {
        app::Args args(argc, argv, "Simulated cluster: random crashes and a bad network, checked after every step.");
        const auto seed = args.num("seed", std::uint64_t{1}, "first seed. The same seed gives the same run");
        const auto runs = args.num("runs", std::uint64_t{1}, "how many seeds to try, one after the other");
        const std::string name = args.str("bug", "none", "plant a known mistake, or 'list' to see their names");
        const bool trace = args.num("trace", 0, "1 = print what happens") != 0;
        args.done();
        if (name == "list") {
            for (const raft::Bug b : raft::kAllBugs) std::printf("%s\n", raft::bug_name(b));
            return 0;
        }
        raft::Bug bug = raft::Bug::None;
        for (const raft::Bug b : raft::kAllBugs)
            if (name == raft::bug_name(b)) bug = b;
        if (bug == raft::Bug::None && name != "none") args.fail("no bug called '" + name + "'");

        app::stop_on_signals();
        cluster::SimStats s;
        std::uint64_t failed = 0, done = 0;
        for (std::uint64_t i = 0; i < runs && !app::stopping(); ++i, ++done) {
            cluster::SimConfig cfg = cluster::SimConfig::random(seed + i);
            cfg.trace = trace;
            const std::string why = cluster::run_with_bug(bug, cfg, &s);
            if (why.empty()) continue;
            ++failed;
            if (failed <= 10) std::printf("seed %llu: %s\n", ull(seed + i), why.c_str());
        }
        std::printf("%llu runs, %llu failed\n", ull(done), ull(failed));
        std::printf("%llu entries agreed, %llu replies, %llu elections\n", ull(s.agreed), ull(s.replies),
                    ull(s.elections));
        std::printf("%llu programs crashed, %llu machines lost power, %llu network cuts\n", ull(s.crashes),
                    ull(s.power_failures), ull(s.cuts));
        std::printf("%llu messages, %llu of them lost, %llu requests sent again after a reconnect\n",
                    ull(s.messages), ull(s.lost), ull(s.resent_requests));
        return failed == 0 ? 0 : 1;
    });
}
