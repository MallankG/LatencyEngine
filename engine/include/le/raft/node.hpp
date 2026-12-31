#pragma once
// Raft: several machines keep the same list, and go on when some of them die.
// Written from the paper "In Search of an Understandable Consensus Algorithm"
// (Ongaro and Ousterhout, 2014). "5.4.2" in a comment is a section of it.
//
// This class makes decisions and nothing else. It reads no clock, opens no file
// and no socket: the time comes in as a parameter, everything else goes through
// Log and Host. So a test can run a whole cluster in one thread with a made-up
// network, and repeat a failure exactly.
//
//   Log   last()                 number of the newest entry, 0 = empty
//         at(i)                  entry i. Entries lie next to each other in memory
//         append(entry)          false = full
//         cut(i)                 forget everything behind entry i, for good
//         sync()                 returns when everything appended is safe
//         durable()              newest entry that is safe. Without waiting for the disk
//                                this is simply last(): a decision, not an accident
//         term(), voted_for()    what save_vote stored
//         save_vote(term, who)   returns when it is ON THE DISK, in every mode
//         recovering()           entries may be missing that we once confirmed
//         recovered()            the leader has filled them in
//   Host  send(message, entries) may lose it, delay it, send it twice
//         first_command()        what a new leader writes first (see lead())
//
// How to drive it: on_message() for all that has arrived, tick(), propose() for
// new commands, then flush() once. Answers wait for flush(), so many messages
// share one trip to the disk. Then look at commit().
#include <algorithm>
#include <utility>

#include "le/common/platform.hpp"
#include "le/raft/types.hpp"

namespace le::raft {

struct Config {
    NodeId id = 0;
    std::uint32_t nodes = 3;
    // Silence for a random time in this range makes a follower stand for election.
    Time election_min = 150'000'000, election_max = 300'000'000;
    Time heartbeat = 30'000'000;
    bool pre_vote = true;  // ask first whether an election could be won (thesis, 9.6)
    std::uint32_t max_entries = 20;  // per message; 20 fit into one Ethernet frame
    std::uint64_t window = 1024;     // entries on their way to one follower
    std::uint64_t seed = 1;          // must be different at every start
};

enum class Role : std::uint8_t { Follower, PreCandidate, Candidate, Leader };

template <class Log, class Host, Bug kBug = Bug::None>
class Node {
public:
    Node(const Config& cfg, Log& log, Host& host, Time now)
        : cfg_(cfg), log_(log), host_(host), random_(cfg.seed) {
        nonce_ = next_random() | 1;
        restart_timer(now);
    }

    Role role() const noexcept { return role_; }
    bool leading() const noexcept { return role_ == Role::Leader; }
    Term term() const noexcept { return log_.term(); }
    int leader() const noexcept { return leader_; }     // kNobody = not known
    Index commit() const noexcept { return commit_; }   // agreed: will never change again
    Index term_start() const noexcept { return term_start_; }  // leader: its first entry
    bool recovering() const noexcept { return log_.recovering(); }
    Time timer() const noexcept { return role_ == Role::Leader ? next_beat_ : deadline_; }
    // What the leader knows about a follower.
    Index match(NodeId n) const noexcept { return peers_[n].match; }

    // Leader only: adds a command to the list. It is NOT agreed yet. Returns its
    // number, or 0 if we do not lead or the log is full.
    LE_INLINE Index propose(const Command& c, std::uint32_t request) {
        if (LE_UNLIKELY(role_ != Role::Leader)) return 0;
        Entry e;
        e.command = c;
        e.term = log_.term();
        e.request = request;
        e.check = e.expected_check(log_.last() + 1);
        return log_.append(e) ? log_.last() : 0;
    }

    void on_message(const Message& m, const Entry* entries, Time now) {
        if (m.from >= cfg_.nodes || m.from == cfg_.id || m.to != cfg_.id) return;
        // 5.1: somebody is ahead of us, so whatever we were is over. A pre-vote only
        // talks about a term that nobody has started yet.
        const bool hypothetical = m.kind == Kind::PreVote || (m.kind == Kind::PreVoteReply && m.ok);
        if (m.term > log_.term() && !hypothetical) {
            // A vote request may get our vote in a moment: one trip to the disk for both.
            const bool vote = m.kind == Kind::Vote && may_vote_for(m) && kBug != Bug::ForgetVote;
            follow(kNobody);
            log_.save_vote(m.term, vote ? int{m.from} : kNobody);
        }
        switch (m.kind) {
            case Kind::PreVote: return on_pre_vote(m, now);
            case Kind::PreVoteReply:
                if (m.ok && role_ == Role::PreCandidate && m.term == log_.term() + 1 && count_vote(m.from))
                    campaign(now);
                return;
            case Kind::Vote: return on_vote(m, now);
            case Kind::VoteReply:
                if (m.ok && role_ == Role::Candidate && m.term == log_.term() && count_vote(m.from))
                    lead(now);
                return;
            case Kind::Append: return on_append(m, entries, now);
            case Kind::AppendReply: return on_append_reply(m, now);
            case Kind::RecoverAsk:
                if (role_ == Role::Leader && m.term == log_.term()) {
                    Message r = to(m.from, Kind::RecoverTell);
                    r.index = log_.last();
                    r.echo = m.echo;
                    host_.send(r, nullptr);
                }
                return;
            case Kind::RecoverTell:
                if (m.term == log_.term() && m.from == leader_ && m.echo == nonce_) {
                    recover_term_ = m.term;
                    recover_to_ = m.index;
                }
                return;
        }
    }

    void tick(Time now) {
        if (role_ == Role::Leader) {
            if (now >= next_beat_) beat(now);
            return;
        }
        if (now < deadline_) return;
        leader_ = kNobody;
        restart_timer(now);
        // Entries we once confirmed may be gone. Until the leader has filled them in,
        // our voice could help to elect somebody who does not have them either.
        if (kBug != Bug::VoteAfterLoss && log_.recovering()) return follow(kNobody);
        if (!cfg_.pre_vote) return campaign(now);
        role_ = Role::PreCandidate;
        votes_ = 1U << cfg_.id;
        if (enough(1)) return campaign(now);
        ask_for_votes(Kind::PreVote, log_.term() + 1);
    }

    // Sends what is new, waits for the disk if this Log does, then confirms.
    void flush() {
        // The followers write at the same time as we do, not after us.
        if (role_ == Role::Leader) {
            for (NodeId n = 0; n < cfg_.nodes; ++n)
                if (n != cfg_.id) replicate(n);
        }
        if (kBug == Bug::AckBeforeDisk) reply_to_leader(log_.last());
        if (log_.durable() < log_.last()) log_.sync();
        if (role_ == Role::Leader) return count_copies();
        if (LE_UNLIKELY(log_.recovering())) try_finish_recovery();
        reply_to_leader(log_.durable());
    }

private:
    struct Peer {
        Index next = 1;    // first entry that was not sent yet
        Index match = 0;   // the follower surely has everything up to here
        std::uint64_t sent = 0;     // Append messages so far
        std::uint64_t back_at = 0;  // `sent` when we last went back
        bool searching = false;     // it refused: find where our lists agree, one message at a time
        bool asked = false;         // searching: a message is on its way
        Time heard = 0;
    };

    // ---------------- small helpers ----------------

    std::uint64_t next_random() noexcept {  // splitmix64
        std::uint64_t z = random_ += 0x9E3779B97F4A7C15ULL;
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
        return z ^ (z >> 31);
    }
    // 5.2: a random time, so that rarely two stand for election at the same moment.
    void restart_timer(Time now) noexcept {
        deadline_ = now + cfg_.election_min +
                    next_random() % (cfg_.election_max - cfg_.election_min + 1);
    }
    bool enough(std::uint32_t copies) const noexcept {
        if (kBug == Bug::CountTooFew) return copies >= cfg_.nodes / 2;
        return copies > cfg_.nodes / 2;
    }
    Term term_at(Index i) const noexcept { return i == 0 ? 0 : log_.at(i).term; }
    Message to(NodeId n, Kind kind) const noexcept {
        Message m;
        m.kind = kind;
        m.from = cfg_.id;
        m.to = n;
        m.term = log_.term();
        return m;
    }
    void follow(int leader) noexcept {
        role_ = Role::Follower;
        leader_ = leader;
        verified_ = 0;  // compared with that leader so far: nothing
        owe_reply_ = false;
        reject_ = false;
        recover_term_ = 0;
    }

    // ---------------- elections ----------------

    // 5.4.1: only somebody whose list is at least as complete as ours. Every agreed
    // entry is on a majority, and every winner needs a majority: at least one voter
    // is in both, and it refuses anybody who lacks the entry.
    bool complete_enough(const Message& m) const noexcept {
        if (kBug == Bug::VoteForShortLog) return true;
        const Term mine = term_at(log_.last());
        return m.log_term != mine ? m.log_term > mine : m.index >= log_.last();
    }
    bool may_vote_for(const Message& m) const noexcept {
        return complete_enough(m) && (kBug == Bug::VoteAfterLoss || !log_.recovering());
    }
    void on_pre_vote(const Message& m, Time now) {
        // While we hear from a leader there is no reason for an election. This
        // keeps a machine with a bad cable from stopping a healthy cluster.
        const bool leader_lives = role_ == Role::Leader ||
                                  (leader_ != kNobody && now < heard_leader_ + cfg_.election_min);
        Message r = to(m.from, Kind::PreVoteReply);
        r.ok = m.term > log_.term() && !leader_lives && may_vote_for(m);
        if (r.ok) r.term = m.term;
        host_.send(r, nullptr);
    }
    void on_vote(const Message& m, Time now) {
        Message r = to(m.from, Kind::VoteReply);
        if (m.term == log_.term() && role_ != Role::Leader) {
            const int voted = forgetful_term_ == m.term ? forgetful_vote_ : log_.voted_for();
            if (kBug == Bug::VoteTwice) {
                r.ok = may_vote_for(m);
            } else if (voted == kNobody && may_vote_for(m)) {
                // 5.2: one vote per term, and it must survive a crash. That is why this
                // waits for the disk even when orders do not.
                if (kBug != Bug::ForgetVote) {
                    log_.save_vote(m.term, m.from);
                } else {  // remembers it, but only until the next crash
                    forgetful_term_ = m.term;
                    forgetful_vote_ = m.from;
                }
                r.ok = 1;
            } else {
                r.ok = voted == m.from;  // our first answer may have been lost
            }
            if (r.ok) restart_timer(now);
        }
        host_.send(r, nullptr);
    }
    bool count_vote(NodeId from) noexcept {
        votes_ |= 1U << from;
        return enough(static_cast<std::uint32_t>(__builtin_popcount(votes_)));
    }
    void ask_for_votes(Kind kind, Term term) {
        for (NodeId n = 0; n < cfg_.nodes; ++n) {
            if (n == cfg_.id) continue;
            Message m = to(n, kind);
            m.term = term;
            m.index = log_.last();
            m.log_term = term_at(log_.last());
            host_.send(m, nullptr);
        }
    }
    void campaign(Time now) {
        follow(kNobody);
        role_ = Role::Candidate;
        log_.save_vote(log_.term() + 1, cfg_.id);
        votes_ = 1U << cfg_.id;
        restart_timer(now);
        if (enough(1)) return lead(now);
        ask_for_votes(Kind::Vote, log_.term());
    }
    void lead(Time now) {
        role_ = Role::Leader;
        leader_ = cfg_.id;
        lead_since_ = now;
        for (Peer& p : peers_) {
            p = Peer{};
            p.next = log_.last() + 1;
            p.heard = now;
        }
        // 5.4.2 and 8: entries of earlier terms may not be counted as agreed. An entry
        // of our own term settles everything before it, so write one at once.
        const Index i = propose(host_.first_command(), 0);
        if (i == 0) return follow(kNobody);  // the log is full: we cannot do the job
        term_start_ = i;
        next_beat_ = now;  // tell everybody right away
    }

    // ---------------- leader ----------------

    void beat(Time now) {
        next_beat_ = now + cfg_.heartbeat;
        // A leader without followers must know it. Otherwise it would keep its
        // clients waiting while the others already have a new leader.
        std::uint32_t alive = 1;
        for (NodeId n = 0; n < cfg_.nodes; ++n)
            alive += n != cfg_.id && now - peers_[n].heard < cfg_.election_max;
        if (alive <= cfg_.nodes / 2 && now - lead_since_ >= cfg_.election_max) {
            follow(kNobody);
            return restart_timer(now);
        }
        for (NodeId n = 0; n < cfg_.nodes; ++n)
            if (n != cfg_.id) append_to(n, 0);
    }
    LE_INLINE void replicate(NodeId n) {
        Peer& p = peers_[n];
        if (LE_UNLIKELY(p.searching)) {
            // `next` stays where it is. A lost message is no problem: heartbeats ask the same.
            if (p.asked || p.next > log_.last()) return;
            p.asked = true;
            return append_to(n, static_cast<std::uint32_t>(std::min<Index>(log_.last() - p.next + 1, cfg_.max_entries)));
        }
        // Do not wait for one answer before sending the next part ("pipelining").
        while (p.next <= log_.last() && p.next <= p.match + cfg_.window) {
            const Index left = std::min(log_.last(), p.match + cfg_.window) - p.next + 1;
            const auto count = static_cast<std::uint32_t>(std::min<Index>(left, cfg_.max_entries));
            append_to(n, count);
            p.next += count;
        }
    }
    LE_INLINE void append_to(NodeId n, std::uint32_t count) {
        Peer& p = peers_[n];
        Message m = to(n, Kind::Append);
        m.index = p.next - 1;
        m.log_term = term_at(m.index);
        m.count = count;
        m.commit = commit_;
        m.echo = ++p.sent;
        host_.send(m, count != 0 ? &log_.at(p.next) : nullptr);
    }
    void on_append_reply(const Message& m, Time now) {
        if (role_ != Role::Leader || m.term != log_.term()) return;
        Peer& p = peers_[m.from];
        p.heard = now;
        if (m.ok) {
            // Never above our own end: a broken follower must not make us read there.
            p.match = std::max(p.match, std::min(m.index, log_.last()));
            p.next = p.searching ? p.match + 1 : std::max(p.next, p.match + 1);
            p.searching = false;
            return count_copies();
        }
        // One lost message makes the follower refuse every one behind it. React to
        // the first refusal only, or the same entries would go out many times.
        if (m.echo <= p.back_at) return;
        p.back_at = p.sent;
        // If the hint is a guess, go on one at a time. Many at once bring many refusals
        // with different guesses, and if they arrive out of order we could go back too
        // little, again and again, forever. One at a time, each takes us further back.
        // If the follower knows (a message was only lost or late), nothing has to slow down.
        p.searching = m.index != 0 && m.commit != m.index;
        p.asked = false;
        p.next = std::min(p.next, m.index + 1);
        // After a power failure the follower may have less than it once told us.
        p.match = std::min(p.match, m.index);
    }
    // 5.3 and 5.4.2: agreed = on more than half of the machines, and of OUR term.
    LE_INLINE void count_copies() noexcept {
        Index have[kMaxNodes];
        for (NodeId n = 0; n < cfg_.nodes; ++n) have[n] = peers_[n].match;
        have[cfg_.id] = log_.durable();
        for (std::uint32_t i = 1; i < cfg_.nodes; ++i)  // sort, highest first. At most 7 numbers
            for (std::uint32_t k = i; k > 0 && have[k - 1] < have[k]; --k) std::swap(have[k - 1], have[k]);
        std::uint32_t copies = 1;
        while (!enough(copies)) ++copies;
        const Index n = have[copies - 1];
        if (n > commit_ && (kBug == Bug::CountOldEntries || term_at(n) == log_.term())) commit_ = n;
    }

    // ---------------- follower ----------------

    void on_append(const Message& m, const Entry* entries, Time now) {
        if (m.term < log_.term() && kBug != Bug::FollowOldLeader) {
            Message r = to(m.from, Kind::AppendReply);  // carries our term: it will step down
            return host_.send(r, nullptr);
        }
        if (role_ != Role::Follower || leader_ != m.from) follow(m.from);
        heard_leader_ = now;
        restart_timer(now);
        if (LE_UNLIKELY(log_.recovering()) && recover_term_ != log_.term()) {
            Message ask = to(m.from, Kind::RecoverAsk);
            ask.echo = nonce_;
            host_.send(ask, nullptr);
        }
        owe_reply_ = true;
        echo_ = m.echo;
        // 5.3: take the new entries only if we agree about the one before them. By
        // induction we then agree about everything before that one too.
        const bool hole = m.index > log_.last();
        if (hole || (kBug != Bug::SkipMatchCheck && term_at(m.index) != m.log_term)) {
            reject_ = true;
            hint_ = log_.last();
            if (verified_ > 0) {  // we have compared with this leader before: no need to guess
                hint_ = verified_;
            } else if (!hole) {  // skip the whole term we disagree about, not one entry per message
                hint_ = m.index - 1;
                while (hint_ > commit_ && term_at(hint_) == term_at(m.index)) --hint_;
            }
            return;
        }
        reject_ = false;
        if (kBug == Bug::CutOnOldMessage && m.index < log_.last()) log_.cut(m.index);
        Index have = m.index;
        for (std::uint32_t k = 0; k < m.count; ++k) {
            const Index i = m.index + 1 + k;
            if (i <= log_.last()) {
                // Cut only at a real difference. The message may be old and describe
                // less than we already have.
                if (log_.at(i).term == entries[k].term) {
                    have = i;
                    continue;
                }
                log_.cut(i - 1);
                verified_ = std::min(verified_, i - 1);
            }
            if (!log_.append(entries[k])) break;  // full: confirm only what we have
            have = i;
        }
        verified_ = std::max(verified_, have);
        // Entries behind `verified_` may be leftovers of another leader.
        const Index known = kBug == Bug::CommitUnverified ? log_.last() : verified_;
        commit_ = std::max(commit_, std::min(m.commit, known));
    }
    void reply_to_leader(Index safe) {
        if (!owe_reply_ || leader_ == kNobody) return;
        owe_reply_ = false;
        Message r = to(static_cast<NodeId>(leader_), Kind::AppendReply);
        r.ok = !reject_;
        r.index = reject_ ? hint_ : std::min(verified_, safe);
        r.commit = verified_;  // so the leader sees whether the hint is a guess
        r.echo = echo_;
        reject_ = false;
        host_.send(r, nullptr);
    }
    // The leader told us its last entry AFTER we came back. Whatever we confirmed
    // before the power failure is at or before that one.
    void try_finish_recovery() {
        if (recover_term_ == log_.term() && recover_term_ != 0 && verified_ >= recover_to_)
            log_.recovered();
    }

    const Config cfg_;
    Log& log_;
    Host& host_;
    std::uint64_t random_;

    Role role_ = Role::Follower;
    int leader_ = kNobody;
    Index commit_ = 0;  // starts at 0 after a crash: a new leader will tell us
    Time deadline_ = 0;
    std::uint32_t votes_ = 0;  // one bit per node
    Term forgetful_term_ = 0;  // only used by Bug::ForgetVote
    int forgetful_vote_ = kNobody;

    Peer peers_[kMaxNodes];  // leader
    Index term_start_ = 0;
    Time next_beat_ = 0, lead_since_ = 0;

    Index verified_ = 0;  // follower: equal to this leader's list up to here
    Time heard_leader_ = 0;
    bool owe_reply_ = false, reject_ = false;
    Index hint_ = 0;
    std::uint64_t echo_ = 0;

    std::uint64_t nonce_ = 0;  // recovery: tells our question from one before the crash
    Term recover_term_ = 0;
    Index recover_to_ = 0;
};

}  // namespace le::raft
