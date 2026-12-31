#pragma once
// Raft alone under the worst possible scheduler. There is no time here: again and
// again a random choice says what happens next. Some message arrives (any one, not
// the oldest), or arrives twice, or never. Somebody loses patience and wants to be
// leader. Somebody crashes in the middle of its work. Real networks do this too, only
// so rarely that a wrong program can run for years before it loses something.
//
// A run takes well under a millisecond, so a test can try tens of thousands. The
// exchange around Raft has its own simulation, with real time: cluster/sim.hpp.
#include <map>
#include <memory>
#include <random>
#include <string>
#include <vector>

#include "le/raft/node.hpp"
#include "le/raft/sim_disk.hpp"

namespace le::raft {

struct SchedulerStats {
    std::uint64_t agreed = 0, elections = 0, crashes = 0, power_failures = 0, delivered = 0, steps = 0;
};

template <Bug kBug = Bug::None>
class Scheduler {
public:
    explicit Scheduler(std::uint64_t seed) : rng_(seed * 0x9E3779B97F4A7C15ULL) {
        nodes_ = below(2) ? 3 : 5;
        wait_ = below(2) != 0;
        pre_vote_ = below(4) == 0;  // it hides many of the bad moments we are looking for
        // Each run likes other things. Always the same mix would always miss the same bugs.
        for (std::uint32_t& w : weight_) w = 1U << below(6);
        weight_[kDeliver] = 60;
        for (std::uint32_t i = 0; i < nodes_; ++i) {
            machines_.push_back(std::make_unique<Machine>(*this, static_cast<NodeId>(i), wait_));
            start(*machines_.back());
        }
    }

    // Returns what went wrong, or "".
    std::string run(int steps) {
        for (int i = 0; i < steps && failure_.empty(); ++i) step();
        stats_.agreed = agreed_.size();
        return failure_;
    }
    const SchedulerStats& stats() const noexcept { return stats_; }

private:
    enum What { kDeliver, kRepeat, kLose, kImpatient, kBeat, kPropose, kCrash, kWriteBack, kKinds };
    struct Packet {
        Message m;
        std::vector<Entry> entries;
    };
    struct Machine {
        Scheduler& world;
        NodeId id;
        SimDisk disk;
        std::unique_ptr<Node<SimDisk, Machine, kBug>> node;
        Time now = 0;
        Index checked = 0;
        Term led = 0;
        bool power_next = false;
        Machine(Scheduler& w, NodeId i, bool wait) : world(w), id(i), disk(wait) {}
        void send(const Message& m, const Entry* entries) {
            Packet p{m, {}};
            if (entries != nullptr) p.entries.assign(entries, entries + m.count);
            world.network_.push_back(std::move(p));
            disk.danger(m.kind == Kind::VoteReply ? Act::Vote : Act::Send);
        }
        Command first_command() { return {}; }
    };

    std::uint64_t below(std::uint64_t n) { return rng_() % n; }

    void start(Machine& m) {
        Config c;
        c.id = m.id;
        c.nodes = nodes_;
        c.pre_vote = pre_vote_;
        c.max_entries = 1 + static_cast<std::uint32_t>(m.id % 2);
        c.window = 8;
        c.seed = rng_();
        m.checked = 0;
        m.node = std::make_unique<Node<SimDisk, Machine, kBug>>(c, m.disk, m, m.now);
    }

    void step() {
        ++stats_.steps;
        std::uint64_t total = 0;
        for (const std::uint32_t w : weight_) total += w;
        std::uint64_t pick = below(total);
        int what = 0;
        while (pick >= weight_[what]) pick -= weight_[what++];
        Machine& m = *machines_[below(nodes_)];
        switch (what) {
            case kDeliver:
            case kRepeat:
            case kLose: {
                if (network_.empty()) return;
                const std::size_t i = below(network_.size());
                const Packet p = network_[i];
                if (what != kRepeat || network_.size() > 200) {
                    std::swap(network_[i], network_.back());
                    network_.pop_back();
                }
                if (what == kLose) return;
                ++stats_.delivered;
                return turn(*machines_[p.m.to],
                            [&](Machine& to) { to.node->on_message(p.m, p.entries.data(), to.now); });
            }
            case kImpatient:
                if (m.node->leading()) return;
                [[fallthrough]];
            case kBeat:
                if (what == kBeat && !m.node->leading()) return;
                return turn(m, [&](Machine& x) {
                    x.now = std::max(x.now, x.node->timer());
                    x.node->tick(x.now);
                });
            case kPropose:
                return turn(m, [&](Machine& x) {
                    Command c;
                    c.token = ++token_;
                    (void)x.node->propose(c, 0);
                });
            case kCrash: {
                m.power_next = below(2) != 0;
                const Act kinds[] = {Act::Any, Act::Send, Act::Sync, Act::Vote};
                m.disk.die_in(static_cast<int>(1 + below(4)), kinds[below(4)]);
                return;
            }
            case kWriteBack: return m.disk.write_back();
            default: return;
        }
    }
    template <class F>
    void turn(Machine& m, F&& f) {
        try {
            f(m);
            m.node->flush();
        } catch (const SimCrash&) {
            return crash(m);
        }
        check(m);
    }
    void crash(Machine& m) {
        bool power = m.power_next;
        if (power && !wait_) {  // the promise without waiting: only a minority loses power
            std::uint32_t weak = 0;
            for (const auto& o : machines_) weak += o.get() != &m && o->disk.recovering();
            if (weak + 1 > (nodes_ - 1) / 2) power = false;
        }
        ++(power ? stats_.power_failures : stats_.crashes);
        m.disk.die_in(0);
        if (power) m.disk.lose_power(rng_());
        start(m);  // at once: the time away does not matter, only what was forgotten
    }

    void check(Machine& m) {
        const auto& n = *m.node;
        if (n.leading() && m.led != n.term()) {
            m.led = n.term();
            ++stats_.elections;
            const auto [it, first] = leaders_.emplace(n.term(), m.id);
            if (!first && it->second != m.id) return fail("two leaders in term " + std::to_string(n.term()));
            // Only leaders of later terms owe us the agreed entries. Late votes can still
            // make somebody leader of an older term. That is harmless: nobody follows it.
            for (std::size_t i = 0; i < agreed_.size(); ++i)
                if (n.term() > agreed_in_[i] &&
                    (m.disk.last() <= i || m.disk.at(i + 1).check != agreed_[i].check))
                    return fail("the new leader lacks agreed entry " + std::to_string(i + 1));
        }
        if (n.commit() > m.disk.last()) return fail("agreed on entries that are not there");
        for (Index i = m.checked + 1; i <= n.commit(); ++i) {
            if (i > agreed_.size()) agreed_.push_back(m.disk.at(i)), agreed_in_.push_back(n.term());
            else if (agreed_[i - 1].check != m.disk.at(i).check)
                return fail("machines disagree about entry " + std::to_string(i));
        }
        m.checked = std::max(m.checked, n.commit());
    }
    void fail(std::string why) { failure_ = std::move(why); }

    std::mt19937_64 rng_;
    std::uint32_t nodes_ = 3;
    bool wait_ = false, pre_vote_ = false;
    std::uint32_t weight_[kKinds] = {};
    std::vector<std::unique_ptr<Machine>> machines_;
    std::vector<Packet> network_;
    std::vector<Entry> agreed_;
    std::vector<Term> agreed_in_;  // the term of the machine that first called it agreed
    std::map<Term, NodeId> leaders_;
    std::uint64_t token_ = 0;
    std::string failure_;
    SchedulerStats stats_;
};

}  // namespace le::raft
