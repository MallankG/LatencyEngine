#pragma once
// OrderId -> 32-bit value. Open addressing, linear probing, fixed capacity.
// std::unordered_map allocates a node per entry and chases pointers. Here a
// lookup normally touches one cache line.
#include <bit>
#include <stdexcept>

#include "le/common/types.hpp"
#include "le/memory/mapped_array.hpp"

namespace le {

class IdMap {
    struct Slot {
        OrderId key;  // 0 = empty, so key 0 cannot be stored
        std::uint32_t value;
        std::uint32_t reserved;
    };
    static_assert(sizeof(Slot) == 16);

public:
    // Table is at least 2x max_entries, so probe runs stay short.
    explicit IdMap(std::size_t max_entries, Pages pages = Pages::Prefault)
        : max_entries_(max_entries) {
        if (max_entries == 0) throw std::invalid_argument("IdMap: max_entries must be > 0");
        const std::size_t n = std::bit_ceil(max_entries * 2);
        slots_ = MappedArray<Slot>(n, pages);
        mask_ = n - 1;
        shift_ = 64U - static_cast<unsigned>(std::countr_zero(n));
    }

    // False if full, duplicate, or key 0.
    LE_INLINE bool insert(OrderId key, std::uint32_t value) noexcept {
        if (LE_UNLIKELY(key == 0 || size_ == max_entries_)) return false;
        std::size_t i = home(key);
        while (slots_[i].key != 0) {
            if (LE_UNLIKELY(slots_[i].key == key)) return false;
            i = (i + 1) & mask_;
        }
        slots_[i].key = key;
        slots_[i].value = value;
        ++size_;
        return true;
    }

    // Returns 0 when absent (callers store OrderIdx, whose null is 0).
    LE_INLINE std::uint32_t find(OrderId key) const noexcept {
        for (std::size_t i = home(key);; i = (i + 1) & mask_) {
            if (slots_[i].key == key) return key ? slots_[i].value : 0;
            if (slots_[i].key == 0) return 0;
        }
    }

    // Removes and returns the value, or 0 when absent. Backward-shift deletion:
    // pull later entries back into the hole instead of leaving a "tombstone",
    // so lookups do not get slower over a long day of adds and deletes.
    LE_INLINE std::uint32_t take(OrderId key) noexcept {
        if (LE_UNLIKELY(key == 0)) return 0;
        std::size_t hole = home(key);
        while (slots_[hole].key != key) {
            if (slots_[hole].key == 0) return 0;
            hole = (hole + 1) & mask_;
        }
        const std::uint32_t value = slots_[hole].value;
        for (std::size_t j = (hole + 1) & mask_; slots_[j].key != 0; j = (j + 1) & mask_) {
            const std::size_t dist_home = (j - home(slots_[j].key)) & mask_;
            const std::size_t dist_hole = (j - hole) & mask_;
            if (dist_home >= dist_hole) {
                slots_[hole] = slots_[j];
                hole = j;
            }
        }
        slots_[hole].key = 0;
        --size_;
        return value;
    }

    LE_INLINE void prefetch_slot(OrderId key) const noexcept { prefetch(&slots_[home(key)]); }
    std::size_t size() const noexcept { return size_; }

    template <class F>
    void for_each_key(F&& f) const {
        for (std::size_t i = 0; i <= mask_; ++i)
            if (slots_[i].key != 0) f(slots_[i].key);
    }

private:
    // Fibonacci hashing: one multiply, then keep the top bits. Spreads the
    // near-sequential ids exchanges hand out.
    LE_INLINE std::size_t home(OrderId key) const noexcept {
        return (key * 0x9E3779B97F4A7C15ULL) >> shift_;
    }

    MappedArray<Slot> slots_;
    std::size_t mask_ = 0, size_ = 0, max_entries_;
    unsigned shift_ = 0;
};

}  // namespace le
