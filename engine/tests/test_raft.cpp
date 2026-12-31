// Raft alone: single rules checked by hand, then many thousands of random runs, then
// the same runs with a planted mistake that they must notice.
#include <gtest/gtest.h>

#include <algorithm>
#include <memory>
#include <random>
#include <vector>

#include "le/raft/node.hpp"
#include "le/raft/scheduler.hpp"
#include "le/raft/sim_disk.hpp"
#include "slow_build.hpp"

namespace {
using namespace le;
using namespace le::raft;

// One node whose messages end up in a list instead of on a network.
struct Lonely {
    struct Sent {
        Message m;
        std::vector<Entry> entries;
    };
    SimDisk disk;
    std::vector<Sent> out;
    std::unique_ptr<Node<SimDisk, Lonely>> node;
    Config cfg;

    explicit Lonely(bool wait = true, std::uint32_t nodes = 3, bool pre_vote = false) : disk(wait) {
        cfg.nodes = nodes;
        cfg.pre_vote = pre_vote;
        restart();
    }
    void restart() { node = std::make_unique<Node<SimDisk, Lonely>>(cfg, disk, *this, 0); }
    void send(const Message& m, const Entry* e) {
        out.push_back({m, e != nullptr ? std::vector<Entry>(e, e + m.count) : std::vector<Entry>{}});
    }
    Command first_command() { return {}; }

    void hear(Message m, const std::vector<Entry>& entries = {}, Time now = 0) {
        m.to = cfg.id;
        m.count = static_cast<std::uint32_t>(entries.size());
        node->on_message(m, entries.data(), now);
        node->flush();
    }
    Message last(Kind kind) const {
        for (auto it = out.rbegin(); it != out.rend(); ++it)
            if (it->m.kind == kind) return it->m;
        ADD_FAILURE() << "no message of kind " << int(kind);
        return {};
    }
    void win(Time now = 0) {  // stands for election and gets the vote of node 1
        node->tick(std::max(now, node->timer()));
        hear({.kind = Kind::VoteReply, .from = 1, .ok = 1, .term = node->term()});
        ASSERT_TRUE(node->leading());
    }
};
Entry entry(Term term, Index index, std::uint64_t token = 0) {
    Entry e;
    e.term = term;
    e.command.token = token;
    e.check = e.expected_check(index);
    return e;
}
Message vote(NodeId from, Term term, Index last, Term last_term) {
    return {.kind = Kind::Vote, .from = from, .term = term, .log_term = last_term, .index = last};
}
Message append(NodeId from, Term term, Index before, Term before_term, Index commit = 0) {
    return {.kind = Kind::Append, .from = from, .term = term, .log_term = before_term,
            .index = before, .commit = commit, .echo = 1};
}

TEST(Raft, AnEntryKnowsItsPlace) {
    const Entry e = entry(3, 7, 99);
    EXPECT_TRUE(e.good(7));
    EXPECT_FALSE(e.good(8));  // right bytes, wrong place
    for (std::size_t byte = 0; byte < sizeof e; ++byte) {
        Entry bad = e;
        reinterpret_cast<unsigned char*>(&bad)[byte] ^= 0x10;
        EXPECT_FALSE(bad.good(7)) << byte;
    }
    EXPECT_FALSE(Entry{}.good(0));  // empty space on the disk is not an entry
}

TEST(Raft, OneVotePerTermEvenAfterACrash) {
    Lonely n;
    n.hear(vote(1, 5, 0, 0));
    EXPECT_TRUE(n.last(Kind::VoteReply).ok);
    n.hear(vote(2, 5, 0, 0));
    EXPECT_FALSE(n.last(Kind::VoteReply).ok);
    n.restart();
    n.hear(vote(2, 5, 0, 0));
    EXPECT_FALSE(n.last(Kind::VoteReply).ok);
    n.hear(vote(1, 5, 0, 0));  // the same candidate again: our answer was lost
    EXPECT_TRUE(n.last(Kind::VoteReply).ok);
    n.hear(vote(2, 6, 0, 0));
    EXPECT_TRUE(n.last(Kind::VoteReply).ok);
}

TEST(Raft, NoVoteForSomebodyWhoLacksEntries) {
    Lonely n;
    n.hear(append(1, 2, 0, 0), {entry(1, 1), entry(2, 2)});
    n.hear(vote(2, 3, 1, 2));  // shorter
    EXPECT_FALSE(n.last(Kind::VoteReply).ok);
    n.hear(vote(2, 4, 9, 1));  // longer, but its last entry is from an older term
    EXPECT_FALSE(n.last(Kind::VoteReply).ok);
    n.hear(vote(2, 5, 2, 2));
    EXPECT_TRUE(n.last(Kind::VoteReply).ok);
}

// Found by the simulated cluster, once in 2,000 runs: refusals that arrived in another
// order sent the leader back to a place that was refused again, forever.
TEST(Raft, AFollowerWithLeftoversCatchesUpInAnyOrder) {
    for (std::uint64_t seed = 0; seed < 200; ++seed) {
        std::mt19937_64 rng(seed);
        Lonely leader, follower;
        follower.cfg.id = 1;
        follower.restart();
        for (Index i = 1; i <= 16; ++i) follower.disk.append(entry(static_cast<Term>((i + 1) / 2), i));  // eight old terms
        follower.disk.save_vote(8, kNobody);
        leader.disk.append(entry(1, 1));
        for (Index i = 2; i <= 40; ++i) leader.disk.append(entry(9, i));
        leader.disk.save_vote(9, kNobody);
        leader.cfg.max_entries = 1;
        leader.cfg.window = 32;
        leader.restart();
        leader.win();
        Time now = leader.node->timer();
        int rounds = 0;
        for (; rounds < 300 && follower.disk.last() < leader.disk.last(); ++rounds) {
            if (rounds < 100) leader.node->propose({}, 0);  // trading goes on meanwhile
            now = std::max(now, leader.node->timer());
            // Somebody else has to answer, or the leader steps down.
            leader.hear({.kind = Kind::AppendReply, .from = 2, .ok = 1, .term = leader.node->term()}, {}, now);
            leader.node->tick(now);
            leader.node->flush();
            auto to_follower = std::move(leader.out);
            leader.out.clear();
            std::erase_if(to_follower, [](const auto& x) { return x.m.to != 1; });
            // The first refusals arrive last (seed 0) or anywhere.
            if (seed != 0) std::shuffle(to_follower.begin(), to_follower.end(), rng);
            for (const auto& x : to_follower) follower.hear(x.m, x.entries, now);
            auto to_leader = std::move(follower.out);
            follower.out.clear();
            std::reverse(to_leader.begin(), to_leader.end());
            for (const auto& x : to_leader) leader.hear(x.m, {}, now);
        }
        ASSERT_EQ(follower.disk.last(), leader.disk.last()) << "seed " << seed;
        for (Index i = 1; i <= leader.disk.last(); ++i)
            ASSERT_EQ(follower.disk.at(i).term, leader.disk.at(i).term) << "entry " << i;
    }
}

TEST(Raft, AgreedMeansOnMoreThanHalf) {
    Lonely n(true, 5);
    n.node->tick(n.node->timer());
    n.hear({.kind = Kind::VoteReply, .from = 1, .ok = 1, .term = 1});
    EXPECT_FALSE(n.node->leading());  // 2 of 5
    n.hear({.kind = Kind::VoteReply, .from = 1, .ok = 1, .term = 1});
    EXPECT_FALSE(n.node->leading());  // the same voter twice is still one vote
    n.hear({.kind = Kind::VoteReply, .from = 2, .ok = 1, .term = 1});
    ASSERT_TRUE(n.node->leading());
    EXPECT_EQ(n.node->propose({}, 0), 2U);
    n.node->flush();
    const auto have = [&](NodeId who, Index i) {
        n.hear({.kind = Kind::AppendReply, .from = who, .ok = 1, .term = 1, .index = i, .echo = 1});
    };
    have(1, 2);
    EXPECT_EQ(n.node->commit(), 0U);
    have(3, 1);
    EXPECT_EQ(n.node->commit(), 1U);
    have(3, 2);
    EXPECT_EQ(n.node->commit(), 2U);
}

// Figure 8 of the paper: an entry of an earlier term can be on most machines and
// still be replaced. It only counts once an entry of the leader's own term does.
TEST(Raft, OldEntriesAreNotCounted) {
    Lonely n(true, 5);
    n.hear(append(1, 2, 0, 0), {entry(1, 1), entry(2, 2)});
    n.node->tick(n.node->timer());
    for (const NodeId v : {NodeId{1}, NodeId{2}})
        n.hear({.kind = Kind::VoteReply, .from = v, .ok = 1, .term = 3});
    ASSERT_TRUE(n.node->leading());
    EXPECT_EQ(n.node->term_start(), 3U);
    for (NodeId f = 1; f < 5; ++f)
        n.hear({.kind = Kind::AppendReply, .from = f, .ok = 1, .term = 3, .index = 2, .echo = 1});
    EXPECT_EQ(n.node->commit(), 0U);  // on all five, and still not agreed
    for (NodeId f = 1; f < 3; ++f)
        n.hear({.kind = Kind::AppendReply, .from = f, .ok = 1, .term = 3, .index = 3, .echo = 1});
    EXPECT_EQ(n.node->commit(), 3U);
}

TEST(Raft, AFollowerComparesBeforeItTakes) {
    Lonely n;
    n.hear(append(1, 1, 3, 1), {entry(1, 4)});  // a hole before it
    EXPECT_FALSE(n.last(Kind::AppendReply).ok);
    EXPECT_EQ(n.last(Kind::AppendReply).index, 0U);  // "I have nothing yet"
    n.hear(append(1, 1, 0, 0), {entry(1, 1), entry(1, 2), entry(1, 3)});
    EXPECT_EQ(n.last(Kind::AppendReply).index, 3U);
    // Another leader has something else in place 2.
    n.hear(append(2, 2, 2, 2), {entry(2, 3)});
    EXPECT_FALSE(n.last(Kind::AppendReply).ok);
    n.hear(append(2, 2, 1, 1), {entry(2, 2)});
    EXPECT_TRUE(n.last(Kind::AppendReply).ok);
    EXPECT_EQ(n.disk.last(), 2U);
    EXPECT_EQ(n.disk.at(2).term, 2U);
}

TEST(Raft, AnOldMessageDoesNotCutTheList) {
    Lonely n;
    n.hear(append(1, 1, 0, 0), {entry(1, 1), entry(1, 2), entry(1, 3)});
    n.hear(append(1, 1, 0, 0), {entry(1, 1)});
    EXPECT_EQ(n.disk.last(), 3U);
}

TEST(Raft, CommitCoversOnlyWhatWasCompared) {
    Lonely n;
    n.hear(append(1, 1, 0, 0), {entry(1, 1), entry(1, 2)});
    n.hear(append(2, 2, 1, 1, 2));  // compared up to 1, agreed up to 2. Ours at 2 may be wrong
    EXPECT_EQ(n.node->commit(), 1U);
}

TEST(Raft, ConfirmsOnlyWhatIsSafe) {
    Lonely waits(true), trusts(false);
    for (Lonely* n : {&waits, &trusts}) {
        Message m = append(1, 1, 0, 0);
        m.count = 1;
        const Entry e = entry(1, 1);
        n->node->on_message(m, &e, 0);
        EXPECT_TRUE(n->out.empty());  // no answer before flush()
        n->node->flush();
        EXPECT_EQ(n->last(Kind::AppendReply).index, 1U);
    }
    waits.disk.lose_power(0);
    trusts.disk.lose_power(0);
    EXPECT_EQ(waits.disk.last(), 1U);
    EXPECT_EQ(trusts.disk.last(), 0U);
    EXPECT_FALSE(waits.disk.recovering());
    EXPECT_TRUE(trusts.disk.recovering());
}

TEST(Raft, NoVoiceUntilTheLostEntriesAreBack) {
    Lonely n(false);
    n.hear(append(1, 1, 0, 0), {entry(1, 1), entry(1, 2)});
    n.disk.lose_power(0);  // it had confirmed two entries and has none now
    n.restart();
    n.out.clear();
    n.hear(vote(2, 2, 0, 0));
    EXPECT_FALSE(n.last(Kind::VoteReply).ok);
    n.node->tick(n.node->timer());
    EXPECT_EQ(n.node->role(), Role::Follower);
    // A leader appears. It says how far its list goes, and then fills ours.
    n.hear(append(1, 2, 0, 0), {entry(1, 1)});
    const Message ask = n.last(Kind::RecoverAsk);
    n.hear({.kind = Kind::RecoverTell, .from = 1, .term = 2, .index = 2, .echo = ask.echo + 2});
    n.hear(append(1, 2, 1, 1), {entry(1, 2)});
    EXPECT_TRUE(n.node->recovering());  // that answer was for somebody before the crash
    n.hear({.kind = Kind::RecoverTell, .from = 1, .term = 2, .index = 2, .echo = ask.echo});
    EXPECT_FALSE(n.node->recovering());
    n.hear(vote(2, 3, 2, 1));
    EXPECT_TRUE(n.last(Kind::VoteReply).ok);
}

TEST(Raft, ALeaderWithoutFollowersStepsDown) {
    Lonely n;
    n.win();
    const Time start = n.node->timer();
    for (Time t = start; t < start + 2 * n.cfg.election_max && n.node->leading(); t += n.cfg.heartbeat)
        n.node->tick(t);
    EXPECT_FALSE(n.node->leading());
    EXPECT_EQ(n.node->propose({}, 0), 0U);
}

TEST(Raft, PreVoteLeavesAHealthyClusterAlone) {
    Lonely n(true, 3, true);
    n.hear(append(1, 1, 0, 0));
    n.hear({.kind = Kind::PreVote, .from = 2, .term = 50});
    EXPECT_FALSE(n.last(Kind::PreVoteReply).ok);
    EXPECT_EQ(n.node->term(), 1U);  // and nobody's term was raised
    // The leader has been silent for long enough: now the answer is yes.
    Message m{.kind = Kind::PreVote, .from = 2, .to = 0, .term = 50};
    n.node->on_message(m, nullptr, n.cfg.election_min + 1);
    EXPECT_TRUE(n.last(Kind::PreVoteReply).ok);
    EXPECT_EQ(n.node->term(), 1U);
}

TEST(Raft, NonsenseFromTheNetworkIsIgnored) {
    Lonely n;
    n.win();
    const Term term = n.node->term();
    n.hear({.kind = Kind::AppendReply, .from = 1, .ok = 1, .term = term, .index = 1'000'000});
    EXPECT_LE(n.node->commit(), n.disk.last());
    n.hear({.kind = Kind::VoteReply, .from = 200, .ok = 1, .term = term + 1});
    n.hear({.kind = Kind::Append, .from = 0, .term = term + 1});  // from ourselves
    EXPECT_EQ(n.node->term(), term);
}

// ---------------- random runs ----------------

constexpr int kSteps = 1500;

class RaftRandom : public testing::TestWithParam<int> {};
TEST_P(RaftRandom, NothingAgreedIsLost) {
    const int runs = runs_here(25'000);
    SchedulerStats sum;
    for (int i = 0; i < runs; ++i) {
        const auto seed = static_cast<std::uint64_t>(GetParam() * 25'000 + i + 1);
        Scheduler<> s(seed);
        ASSERT_EQ(s.run(kSteps), "") << "seed " << seed;
        sum.agreed += s.stats().agreed;
        sum.elections += s.stats().elections;
        sum.power_failures += s.stats().power_failures;
    }
    // Runs in which nothing happens would prove nothing.
    EXPECT_GT(sum.agreed, static_cast<std::uint64_t>(2 * runs));
    EXPECT_GT(sum.elections, static_cast<std::uint64_t>(2 * runs));
    EXPECT_GT(sum.power_failures, static_cast<std::uint64_t>(2 * runs));
}
INSTANTIATE_TEST_SUITE_P(Seeds, RaftRandom, testing::Range(0, 4));

// The first seed that notices each mistake is always the same one, so these cost
// little. No seed notices it: then the simulation is too kind, and this fails.
template <Bug kBug>
void must_be_noticed() {
    for (std::uint64_t seed = 1; seed <= 5000; ++seed)
        if (!Scheduler<kBug>(seed).run(kSteps).empty()) return;
    FAIL() << "5000 runs did not notice " << bug_name(kBug);
}
TEST(RaftBugs, VoteTwice) { must_be_noticed<Bug::VoteTwice>(); }
TEST(RaftBugs, ForgetVote) { must_be_noticed<Bug::ForgetVote>(); }
TEST(RaftBugs, VoteForShortLog) { must_be_noticed<Bug::VoteForShortLog>(); }
TEST(RaftBugs, CountOldEntries) { must_be_noticed<Bug::CountOldEntries>(); }
TEST(RaftBugs, CountTooFew) { must_be_noticed<Bug::CountTooFew>(); }
TEST(RaftBugs, SkipMatchCheck) { must_be_noticed<Bug::SkipMatchCheck>(); }
TEST(RaftBugs, CommitUnverified) { must_be_noticed<Bug::CommitUnverified>(); }
TEST(RaftBugs, CutOnOldMessage) { must_be_noticed<Bug::CutOnOldMessage>(); }
TEST(RaftBugs, AckBeforeDisk) { must_be_noticed<Bug::AckBeforeDisk>(); }
TEST(RaftBugs, FollowOldLeader) { must_be_noticed<Bug::FollowOldLeader>(); }
TEST(RaftBugs, VoteAfterLoss) { must_be_noticed<Bug::VoteAfterLoss>(); }

}  // namespace
