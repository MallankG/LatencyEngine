// Rebuilds the matching engine from a journal, twice, and checks that both runs
// end in exactly the same state.
#include <cstring>

#include "app.hpp"
#include "le/cluster/cluster_journal.hpp"
#include "le/cluster/replica.hpp"
#include "le/common/clock.hpp"
#include "le/exchange/journal.hpp"
#include "le/match/matching_engine.hpp"

namespace {
// One copy's journal of a cluster. Which of the last entries were agreed is not in the
// file, so this shows only what is there. le_cluster_lab does the full comparison.
int show_cluster(const std::string& path) {
    const le::cluster::ClusterJournalFile file(path);
    const auto& h = file.header;
    std::uint64_t requests = 0;
    std::size_t leaders = 0;
    std::uint64_t sum = 0;
    for (const auto& e : file.entries) {
        requests += e.request != 0;
        leaders += e.request == 0 && e.command.type == le::cluster::kNoteNewLeader;
        sum = (sum ^ e.check) * 0x9E3779B97F4A7C15ULL;
    }
    std::printf("journal of copy %u in a cluster: %zu entries, %llu from clients, %zu times a new leader\n", h.node,
                file.entries.size(), app::ull(requests), leaders);
    std::printf("last term %u, %s, %s\n", file.entries.empty() ? 0U : file.entries.back().term,
                h.clean != 0 ? "closed properly" : "NOT closed properly",
                h.recovering != 0 ? "entries may be MISSING" : "nothing missing that this copy knows of");
    std::printf("fingerprint of the list %016llx (the same on all copies)\n", app::ull(sum));
    return 0;
}
bool is_cluster(const std::string& path) {
    char magic[8] = {};
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (f == nullptr) return false;
    const bool all = std::fread(magic, 1, sizeof magic, f) == sizeof magic;
    std::fclose(f);
    return all && std::memcmp(magic, le::cluster::ClusterJournalHeader::kMagic, sizeof magic) == 0;
}
}  // namespace

int main(int argc, char** argv) {
    return app::run([&] {
        app::Args args(argc, argv, "Replays an exchange journal and prints the final state hash.");
        const std::string path = args.str("journal", "", "file written by le_exchange --journal=...");
        const bool cut = args.num("cut", 0, "1 = accept a damaged end and use what is before it") != 0;
        args.done();
        if (path.empty()) args.fail("--journal is required");
        if (is_cluster(path)) return show_cluster(path);

        const le::JournalReader journal(path, cut ? le::JournalTail::Cut : le::JournalTail::Refuse);
        const auto commands = journal.records();
        std::printf("%zu commands, %u symbols, room for %u orders, %s\n", commands.size(),
                    journal.n_symbols(), journal.max_orders(),
                    journal.clean() ? "closed properly" : "NOT closed properly");
        if (journal.lost() != 0)
            std::printf("WARNING: at least %llu more were written but are damaged\n",
                        app::ull(journal.lost()));
        std::uint64_t hash[2] = {};
        for (int run = 0; run < 2; ++run) {
            le::MatchingEngine engine(journal.n_symbols(), journal.max_orders());
            std::uint64_t events = 0;
            const std::uint64_t t0 = le::mono_ns();
            for (const le::JournalRecord& r : commands)
                le::replay_command(engine, r.command, [&](const le::Event&) { ++events; });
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
