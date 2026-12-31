#pragma once
// What Raft writes down and what it sends. Fixed-size structs without padding,
// so the same bytes go to the disk and over the network.
#include <cstring>
#include <type_traits>

#include "le/match/messages.hpp"

namespace le::raft {

using NodeId = std::uint8_t;    // position in the member list: 0, 1, 2...
using Term = std::uint32_t;     // number of the election. At most one leader for each
using Index = std::uint64_t;    // place in the agreed list: 1, 2, 3... 0 = before the first
using Time = std::uint64_t;     // ns on any clock that only goes forward. The caller reads it

inline constexpr std::uint32_t kMaxNodes = 7;
inline constexpr int kNobody = -1;

// One line of the shared journal. Exactly one cache line.
struct Entry {
    Command command;
    Term term = 0;              // the leader's election number when it was added
    std::uint32_t request = 0;  // the client's own number for it, 0 = from the exchange itself
    std::uint64_t check = 0;

    // The same idea as JournalRecord: every word times its own odd number. The
    // index is part of the sum, so an entry in the wrong place is not valid.
    LE_INLINE std::uint64_t expected_check(Index index) const noexcept {
        static constexpr std::uint64_t k[8] = {
            0x9E3779B97F4A7C15, 0xBF58476D1CE4E5B9, 0x94D049BB133111EB, 0xD6E8FEB86659FD93,
            0xA0761D6478BD642F, 0xE7037ED1A0B428DB, 0x8EBC6AF09C88C6E3, 0x589965CC75374CC3};
        std::uint64_t w[7];
        std::memcpy(w, this, sizeof w);
        std::uint64_t h = index * k[7];
        for (int i = 0; i < 7; ++i) h += w[i] * k[i];
        return h ^ (h >> 32);
    }
    bool good(Index index) const noexcept { return term != 0 && check == expected_check(index); }
};
static_assert(sizeof(Entry) == 64 && std::is_trivially_copyable_v<Entry>);

enum class Kind : std::uint8_t {
    PreVote = 1,    // "would you vote for me?" Changes nothing, so it disturbs nobody
    PreVoteReply,
    Vote,           // "vote for me in this term"
    VoteReply,
    Append,         // leader: here is what follows entry `index`. Without entries: a heartbeat
    AppendReply,
    RecoverAsk,     // "I may have forgotten entries. How far does the list go?"
    RecoverTell,
};

struct Message {  // followed by `count` entries
    Kind kind = Kind::PreVote;
    NodeId from = 0;
    NodeId to = 0;
    std::uint8_t ok = 0;        // replies: granted / matches
    Term term = 0;              // sender's term. PreVote: the term it would start
    Term log_term = 0;          // Votes: term of the last entry. Append: of the entry before
    std::uint32_t count = 0;    // Append: entries behind this header
    // Votes: last entry of the candidate. Append: the entry before the new ones.
    // AppendReply: ok = "I have the same as you up to here", else "try after this one".
    // RecoverTell: the leader's last entry.
    Index index = 0;
    // Append: agreed up to here. AppendReply: compared up to here, so if this equals
    // `index`, a refusal is not a guess.
    Index commit = 0;
    std::uint64_t echo = 0;     // Append, RecoverAsk: comes back in the reply
    std::uint64_t cluster = 0;  // fingerprint of the settings. The program fills it in
};
static_assert(sizeof(Message) == 48 && std::is_trivially_copyable_v<Message>);

// Mistakes that people really make when they write Raft. Tests build the node with
// one of them and the simulated cluster must notice. Normal builds use None, and
// the compiler then removes every trace of this.
enum class Bug : std::uint8_t {
    None = 0,
    VoteTwice,          // two votes in one term: two leaders at once
    ForgetVote,         // answers before the vote is on the disk
    VoteForShortLog,    // votes for somebody who lacks agreed entries
    CountOldEntries,    // counts copies of an EARLIER term's entry as agreed (figure 8 in the paper)
    CountTooFew,        // agreed with half of the copies, not more than half
    SkipMatchCheck,     // follower takes entries without comparing what comes before
    CommitUnverified,   // follower believes "agreed up to n" about entries it never compared
    CutOnOldMessage,    // follower throws away its tail when a delayed message arrives
    AckBeforeDisk,      // says "I have it" before the disk does
    FollowOldLeader,    // obeys a leader of an earlier term
    VoteAfterLoss,      // lost entries in a power failure and votes as if nothing happened
    // These three are not in Raft but in the exchange on top of it.
    AnswerBeforeAgreed,  // matches and replies before a majority has the order
    NoRequestNumbers,    // a resent order counts as a new one
    LocalClock,          // every copy stamps the feed with its own clock
};
inline constexpr Bug kAllBugs[] = {
    Bug::VoteTwice, Bug::ForgetVote, Bug::VoteForShortLog, Bug::CountOldEntries, Bug::CountTooFew,
    Bug::SkipMatchCheck, Bug::CommitUnverified, Bug::CutOnOldMessage, Bug::AckBeforeDisk,
    Bug::FollowOldLeader, Bug::VoteAfterLoss, Bug::AnswerBeforeAgreed, Bug::NoRequestNumbers,
    Bug::LocalClock};
constexpr const char* bug_name(Bug b) noexcept {
    constexpr const char* names[] = {
        "none", "vote-twice", "forget-vote", "vote-for-short-log", "count-old-entries",
        "count-too-few", "skip-match-check", "commit-unverified", "cut-on-old-message",
        "ack-before-disk", "follow-old-leader", "vote-after-loss", "answer-before-agreed",
        "no-request-numbers", "local-clock"};
    return names[static_cast<std::size_t>(b)];
}

}  // namespace le::raft
