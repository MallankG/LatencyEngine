// The whole cluster exchange in a made-up world: thousands of random runs, each with
// other trouble. The rules that every run is checked against are in cluster/sim.hpp.
#include <gtest/gtest.h>

#include "le/cluster/sim.hpp"
#include "slow_build.hpp"

namespace {
using namespace le;
using namespace le::cluster;

class ClusterRandom : public testing::TestWithParam<int> {};
TEST_P(ClusterRandom, NoOrderIsLostAndAllBooksAreEqual) {
    constexpr int kRuns = 250;
    const int runs = runs_here(kRuns);
    SimStats sum;
    for (int i = 0; i < runs; ++i) {
        const auto seed = static_cast<std::uint64_t>(GetParam() * kRuns + i + 1);
        SimCluster<> sim(SimConfig::random(seed));
        ASSERT_EQ(sim.run(), "") << "see: le_cluster_sim --trace=1 --seed=" << seed;
        sum.add(sim.stats());
    }
    const auto n = static_cast<std::uint64_t>(runs);
    EXPECT_GT(sum.replies, 100 * n);  // people did trade
    EXPECT_GT(sum.elections, 2 * n);
    EXPECT_GT(sum.crashes, n);
    EXPECT_GT(sum.power_failures, n / 2);
    EXPECT_GT(sum.resent_requests, 10 * n);
}
INSTANTIATE_TEST_SUITE_P(Seeds, ClusterRandom, testing::Range(0, 8));

TEST(ClusterSim, TheSameSeedGivesTheSameRun) {
    for (std::uint64_t seed = 1; seed <= 5; ++seed) {
        SimCluster<> a(SimConfig::random(seed)), b(SimConfig::random(seed));
        ASSERT_EQ(a.run(), "");
        ASSERT_EQ(b.run(), "");
        EXPECT_EQ(a.now(), b.now());
        EXPECT_EQ(a.stats().messages, b.stats().messages);
        ASSERT_EQ(a.agreed().size(), b.agreed().size());
        EXPECT_EQ(0, std::memcmp(a.agreed().data(), b.agreed().data(),
                                 a.agreed().size() * sizeof(raft::Entry)));
    }
}

// Mistakes that are not in Raft but in the exchange around it.
template <raft::Bug kBug>
void must_be_noticed() {
    for (std::uint64_t seed = 1; seed <= 100; ++seed)
        if (!SimCluster<kBug>(SimConfig::random(seed)).run().empty()) return;
    FAIL() << "100 runs did not notice " << raft::bug_name(kBug);
}
TEST(ClusterBugs, AnswerBeforeAgreed) { must_be_noticed<raft::Bug::AnswerBeforeAgreed>(); }
TEST(ClusterBugs, NoRequestNumbers) { must_be_noticed<raft::Bug::NoRequestNumbers>(); }
TEST(ClusterBugs, LocalClock) { must_be_noticed<raft::Bug::LocalClock>(); }

}  // namespace
