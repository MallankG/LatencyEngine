#pragma once
// One side of an order book: a price ladder plus a two-level bitmap.
//
// Prices near the best live in a flat array ("hot window", 4096 ticks) so a
// price turns into an array index with no search. Far-away prices live in a
// small sorted vector ("cold").
//
// Works on KEYS (see price_to_key): a bigger key is always a better price.
//
// Invariants, checked by check_invariants() in the tests:
//   I1  if the side is not empty, the hot window is not empty
//   I2  every cold level is strictly worse than the whole hot window
//   I3  bitmap bit i is set exactly when hot level i has orders
// I1 + I2 mean the best price is ALWAYS in the bitmap: two bit scans, no branches.
#include <algorithm>
#include <bit>
#include <vector>

#include "le/memory/order_pool.hpp"

namespace le {

struct Level {  // four per cache line; all-zero means empty
    OrderIdx head, tail;
    std::uint64_t qty;
};
static_assert(sizeof(Level) == 16);

class SideLadder {
public:
    static constexpr std::uint32_t kWindow = 4096;  // 64 words x 64 bits

    LE_INLINE bool empty() const noexcept { return summary_ == 0; }

    // Precondition for best_*: !empty()
    LE_INLINE std::int32_t best_key() const noexcept { return key_at(best_index()); }
    LE_INLINE Level& best_level() noexcept { return hot_[best_index()]; }
    LE_INLINE const Level& best_level() const noexcept { return hot_[best_index()]; }

    // Hints only: pull what append/remove at `key` will touch into cache.
    LE_INLINE void prefetch_key(std::int32_t key) const noexcept {
        const std::uint64_t d = offset(key);
        if (d >= span_) return;
        const std::uint32_t idx = to_index(d);
        prefetch(&hot_[idx]);
        prefetch(&words_[idx / 64]);
    }

    // Add order i (already filled in) at the back of the queue for `key`.
    LE_INLINE void append(OrderPool& pool, OrderIdx i, std::int32_t key) {
        if (LE_UNLIKELY(!fine_ && key % kPennyTick != 0)) refine(key);
        std::uint64_t d = offset(key);
        if (LE_UNLIKELY(d >= span_)) {
            if (empty() || key > best_key()) {
                recenter(key);
                d = offset(key);
            } else {
                push_back(pool, cold_level(key), i);
                return;
            }
        }
        const std::uint32_t idx = to_index(d);
        if (hot_[idx].head == kNil) set_bit(idx);
        push_back(pool, hot_[idx], i);
    }

    // Unlink order i. Its remaining qty is subtracted from the level.
    LE_INLINE void remove(OrderPool& pool, OrderIdx i, std::int32_t key) {
        const std::uint64_t d = offset(key);
        if (LE_LIKELY(d < span_)) {
            const std::uint32_t idx = to_index(d);
            unlink(pool, hot_[idx], i);
            if (hot_[idx].head == kNil) {
                clear_bit(idx);
                if (LE_UNLIKELY(summary_ == 0 && !cold_.empty())) recenter(cold_.back().key);
            }
        } else {
            const auto it = find_cold(key);
            unlink(pool, it->level, i);
            if (it->level.head == kNil) cold_.erase(it);
        }
    }

    // Shrink an order in place. It keeps its position in the queue.
    LE_INLINE void reduce(OrderPool& pool, OrderIdx i, std::int32_t key, Qty by) noexcept {
        pool[i].qty -= by;
        level_at(key).qty -= by;
    }

    // Give an order a new size and send it to the back of its own level. Unlike
    // remove + append the level never looks empty, so nothing else has to move.
    LE_INLINE void requeue(OrderPool& pool, OrderIdx i, std::int32_t key, Qty qty) noexcept {
        Level& l = level_at(key);
        unlink(pool, l, i);
        pool[i].qty = qty;
        push_back(pool, l, i);
    }

    // The best level strictly worse than `key`, or nullptr. Updates `key`.
    // For walking two sides at the same time, where for_each does not fit.
    const Level* next_worse(std::int32_t& key) const noexcept {
        const std::uint64_t d = offset(key);
        if (d < span_) {
            const std::uint32_t idx = to_index(d);
            unsigned w = idx / 64;
            std::uint64_t b = words_[w] & ((1ULL << (idx % 64)) - 1);
            if (b == 0) {
                const std::uint64_t s = summary_ & ((1ULL << w) - 1);
                if (s == 0) {
                    if (cold_.empty()) return nullptr;
                    key = cold_.back().key;
                    return &cold_.back().level;
                }
                w = 63U - static_cast<unsigned>(std::countl_zero(s));
                b = words_[w];
            }
            const std::uint32_t next = w * 64 + 63U - static_cast<unsigned>(std::countl_zero(b));
            key = key_at(next);
            return &hot_[next];
        }
        auto it = std::lower_bound(cold_.begin(), cold_.end(), key, worse);
        if (it == cold_.begin()) return nullptr;
        --it;
        key = it->key;
        return &it->level;
    }

    // Visit levels from best to worst: f(key, level) returns false to stop.
    template <class F>
    void for_each(F&& f) const {
        for (std::uint64_t s = summary_; s != 0;) {
            const unsigned w = 63U - static_cast<unsigned>(std::countl_zero(s));
            for (std::uint64_t b = words_[w]; b != 0;) {
                const unsigned bit = 63U - static_cast<unsigned>(std::countl_zero(b));
                const std::uint32_t idx = w * 64 + bit;
                if (!f(key_at(idx), hot_[idx])) return;
                b ^= 1ULL << bit;
            }
            s ^= 1ULL << w;
        }
        for (auto it = cold_.rbegin(); it != cold_.rend(); ++it)
            if (!f(it->key, it->level)) return;
    }

    std::uint64_t recenters() const noexcept { return recenters_; }
    std::size_t cold_levels() const noexcept { return cold_.size(); }

    bool check_invariants(const OrderPool& pool) const {
        if (summary_ == 0) return cold_.empty();
        for (std::uint32_t i = 0; i < kWindow; ++i) {
            const bool bit = (words_[i / 64] >> (i % 64)) & 1;
            if (bit != (hot_[i].head != kNil)) return false;
            if (bit && !level_ok(pool, hot_[i])) return false;
        }
        for (std::uint32_t w = 0; w < 64; ++w)
            if (((summary_ >> w) & 1) != (words_[w] != 0)) return false;
        for (std::size_t i = 0; i < cold_.size(); ++i) {
            if (cold_[i].key >= base_ || !level_ok(pool, cold_[i].level)) return false;
            if (i && cold_[i - 1].key >= cold_[i].key) return false;
        }
        return true;
    }

private:
    struct ColdLevel {
        std::int32_t key;
        Level level;
    };

    LE_INLINE std::uint32_t best_index() const noexcept {
        const unsigned w = 63U - static_cast<unsigned>(std::countl_zero(summary_));
        return w * 64 + 63U - static_cast<unsigned>(std::countl_zero(words_[w]));
    }
    // Below-window keys wrap to a huge number, so one comparison checks both ends.
    LE_INLINE std::uint64_t offset(std::int32_t key) const noexcept {
        return static_cast<std::uint64_t>(static_cast<std::int64_t>(key) - base_);
    }
    // Two constant divisors, not one variable divisor: the compiler turns /100
    // into a multiply, and the branch never changes for a given stock.
    LE_INLINE std::uint32_t to_index(std::uint64_t d) const noexcept {
        const auto v = static_cast<std::uint32_t>(d);
        return fine_ ? v : v / static_cast<std::uint32_t>(kPennyTick);
    }
    LE_INLINE std::int32_t key_at(std::uint32_t idx) const noexcept {
        return static_cast<std::int32_t>(base_ + static_cast<std::int64_t>(idx) * grid());
    }
    LE_INLINE std::int64_t grid() const noexcept { return fine_ ? 1 : kPennyTick; }

    LE_INLINE void set_bit(std::uint32_t i) noexcept {
        words_[i / 64] |= 1ULL << (i % 64);
        summary_ |= 1ULL << (i / 64);
    }
    LE_INLINE void clear_bit(std::uint32_t i) noexcept {
        words_[i / 64] &= ~(1ULL << (i % 64));
        if (words_[i / 64] == 0) summary_ &= ~(1ULL << (i / 64));
    }

    static LE_INLINE void push_back(OrderPool& pool, Level& l, OrderIdx i) noexcept {
        OrderNode& n = pool[i];
        n.prev = l.tail;
        n.next = kNil;
        if (l.tail != kNil) pool[l.tail].next = i;
        else l.head = i;
        l.tail = i;
        l.qty += n.qty;
    }
    static LE_INLINE void unlink(OrderPool& pool, Level& l, OrderIdx i) noexcept {
        const OrderNode& n = pool[i];
        if (n.prev != kNil) pool[n.prev].next = n.next;
        else l.head = n.next;
        if (n.next != kNil) pool[n.next].prev = n.prev;
        else l.tail = n.prev;
        l.qty -= n.qty;
    }
    static bool level_ok(const OrderPool& pool, const Level& l) {
        std::uint64_t sum = 0;
        OrderIdx prev = kNil;
        for (OrderIdx i = l.head; i != kNil; i = pool[i].next) {
            if (pool[i].prev != prev || pool[i].qty == 0) return false;
            sum += pool[i].qty;
            prev = i;
        }
        return prev == l.tail && sum == l.qty && sum > 0;
    }

    static bool worse(const ColdLevel& c, std::int32_t key) noexcept { return c.key < key; }
    std::vector<ColdLevel>::iterator find_cold(std::int32_t key) noexcept {
        return std::lower_bound(cold_.begin(), cold_.end(), key, worse);
    }
    LE_INLINE Level& level_at(std::int32_t key) noexcept {  // the level must exist
        const std::uint64_t d = offset(key);
        return LE_LIKELY(d < span_) ? hot_[to_index(d)] : find_cold(key)->level;
    }
    LE_COLD Level& cold_level(std::int32_t key) {
        auto it = find_cold(key);
        if (it == cold_.end() || it->key != key) it = cold_.insert(it, ColdLevel{key, Level{}});
        return it->level;
    }

    // Slide the window so `key` (which must be >= every existing key) sits in
    // the middle. Hot levels are all better than cold ones, so appending them in
    // ascending order keeps cold_ sorted. Then the in-window tail moves back.
    LE_COLD void recenter(std::int32_t key) {
        if (!hot_) {
            hot_ = MappedArray<Level>(kWindow, Pages::Lazy);
            cold_.reserve(256);
        }
        ++recenters_;
        spill_hot();
        base_ = static_cast<std::int64_t>(key) - (kWindow / 2) * grid();
        span_ = static_cast<std::uint64_t>(kWindow * grid());
        while (!cold_.empty() && cold_.back().key >= base_) {
            const std::uint32_t idx = to_index(offset(cold_.back().key));
            hot_[idx] = cold_.back().level;
            set_bit(idx);
            cold_.pop_back();
        }
    }
    void spill_hot() {
        for (std::uint32_t w = 0; w < 64; ++w) {
            for (std::uint64_t b = words_[w]; b != 0; b &= b - 1) {
                const std::uint32_t idx = w * 64 + static_cast<std::uint32_t>(std::countr_zero(b));
                cold_.push_back({key_at(idx), hot_[idx]});
                hot_[idx] = Level{};
            }
            words_[w] = 0;
        }
        summary_ = 0;
    }
    // First sub-penny price seen (stocks under $1): switch from 1-cent rows to
    // 1/100-cent rows. Rare and one-way.
    LE_COLD void refine(std::int32_t key) {
        const std::int32_t anchor = empty() ? key : std::max(key, best_key());
        spill_hot();
        fine_ = true;
        recenter(anchor);
    }

    std::uint64_t summary_ = 0;
    std::int64_t base_ = 0;
    std::uint64_t span_ = 0;
    MappedArray<Level> hot_;
    bool fine_ = false;
    std::uint64_t words_[64] = {};
    std::vector<ColdLevel> cold_;
    std::uint64_t recenters_ = 0;
};

struct Book {
    SideLadder sides[2];

    LE_INLINE SideLadder& side(Side s) noexcept { return sides[index_of(s)]; }
    const SideLadder& side(Side s) const noexcept { return sides[index_of(s)]; }

    LE_INLINE Bbo bbo() const noexcept {
        Bbo b;
        const auto& bids = side(Side::Buy);
        const auto& asks = side(Side::Sell);
        if (!bids.empty()) {
            b.bid = key_to_price(Side::Buy, bids.best_key());
            b.bid_qty = bids.best_level().qty;
        }
        if (!asks.empty()) {
            b.ask = key_to_price(Side::Sell, asks.best_key());
            b.ask_qty = asks.best_level().qty;
        }
        return b;
    }
};

}  // namespace le
