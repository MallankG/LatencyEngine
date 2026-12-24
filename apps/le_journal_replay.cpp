// Rebuilds the matching engine from a journal, twice, and checks that both runs
// end in exactly the same state.
#include "app.hpp"
#include "le/common/clock.hpp"
#include "le/exchange/journal.hpp"
#include "le/match/matching_engine.hpp"

int main(int argc, char** argv) {
    return app::run([&] {
        app::Args args(argc, argv, "Replays an exchange journal and prints the final state hash.");
        const std::string path = args.str("journal", "", "file written by le_exchange --journal=...");
        args.done();
        if (path.empty()) args.fail("--journal is required");

        const le::JournalReader journal(path);
        const auto commands = journal.commands();
        std::printf("%zu commands, %u symbols, room for %u orders\n", commands.size(),
                    journal.n_symbols(), journal.max_orders());
        std::uint64_t hash[2] = {};
        for (int run = 0; run < 2; ++run) {
            le::MatchingEngine engine(journal.n_symbols(), journal.max_orders());
            std::uint64_t events = 0;
            const std::uint64_t t0 = le::mono_ns();
            for (const le::Command& c : commands)
                engine.process(c, [&](const le::Event&) { ++events; });
            const double s = static_cast<double>(le::mono_ns() - t0) / 1e9;
            hash[run] = engine.state_hash();
            std::printf("run %d: hash %016llx, %llu events, %u resting, %.2f M commands/s\n", run + 1,
                        app::ull(hash[run]), app::ull(events), engine.pool().live(),
                        s > 0 ? static_cast<double>(commands.size()) / s / 1e6 : 0.0);
        }
        if (hash[0] != hash[1]) {
            std::printf("MISMATCH: the engine is not deterministic\n");
            return 1;
        }
        std::printf("both runs agree\n");
        return 0;
    });
}
