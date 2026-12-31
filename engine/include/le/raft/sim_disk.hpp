#pragma once
// The disk of a simulated machine, and the moments at which its program can die.
#include <algorithm>
#include <vector>

#include "le/raft/types.hpp"

namespace le::raft {

// Where in its work a program can die. Any = at the n-th action of whatever kind.
enum class Act : std::uint8_t { Any, Send, Sync, Vote };
struct SimCrash {};  // thrown out of the middle of whatever the machine was doing

// The disk of one machine. What was written but not synced is in the kernel's memory:
// it survives the death of the program, but not a power failure.
class SimDisk {
public:
    explicit SimDisk(bool wait) : wait_(wait) {}
    // --- the Log that Node wants ---
    Index last() const noexcept { return list_.size(); }
    const Entry& at(Index i) const noexcept { return list_[i - 1]; }
    bool append(const Entry& e) {
        danger(Act::Any);
        list_.push_back(e);
        return true;
    }
    void cut(Index i) {
        danger(Act::Any);
        list_.resize(i);
        safe_ = std::min(safe_, i);
    }
    void sync() {
        danger(Act::Sync);
        safe_ = last();
        danger(Act::Sync);
    }
    Index durable() const noexcept { return wait_ ? safe_ : last(); }
    Term term() const noexcept { return term_; }
    int voted_for() const noexcept { return voted_for_; }
    void save_vote(Term t, int who) {
        danger(Act::Vote);
        term_ = t;
        voted_for_ = who;
        danger(Act::Vote);
    }
    bool recovering() const noexcept { return recovering_; }
    void recovered() noexcept { recovering_ = false; }

    // --- for the villain ---
    void danger(Act what) {
        if (dies_in_ == 0 || (dies_at_ != Act::Any && dies_at_ != what)) return;
        if (--dies_in_ == 0) throw SimCrash{};
    }
    void die_in(int actions, Act kind = Act::Any) noexcept {
        dies_in_ = actions;
        dies_at_ = kind;
    }
    void write_back() noexcept { safe_ = last(); }  // the kernel does this now and then
    void lose_power(std::uint64_t random) {
        list_.resize(safe_ + random % (last() - safe_ + 1));
        safe_ = last();
        if (!wait_) recovering_ = true;  // nobody can tell how much is missing
    }

private:
    bool wait_;
    std::vector<Entry> list_;
    Index safe_ = 0;
    Term term_ = 0;
    int voted_for_ = kNobody;
    bool recovering_ = false;
    int dies_in_ = 0;  // 0 = lives on
    Act dies_at_ = Act::Any;
};

}  // namespace le::raft
