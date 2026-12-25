#pragma once
// Lock-free ring buffer for exactly ONE producer thread and ONE consumer thread.
#include <atomic>
#include <bit>
#include <type_traits>

#include "le/common/platform.hpp"

namespace le {

template <class T, std::size_t Capacity>
class SpscQueue {
    static_assert(std::has_single_bit(Capacity), "capacity must be a power of two");
    static_assert(std::is_trivially_copyable_v<T>);
    static constexpr std::size_t kMask = Capacity - 1;

public:
    // --- producer thread only ---
    LE_INLINE bool try_push(const T& v) noexcept {
        const std::size_t t = tail_.load(std::memory_order_relaxed);
        if (LE_UNLIKELY(t - head_cache_ == Capacity)) {
            // Looks full from our cached copy: only now read the consumer's line.
            head_cache_ = head_.load(std::memory_order_acquire);
            if (t - head_cache_ == Capacity) return false;
        }
        slots_[t & kMask] = v;
        // release: the slot write above becomes visible before the new tail does.
        tail_.store(t + 1, std::memory_order_release);
        return true;
    }
    bool has_room() noexcept {
        const std::size_t t = tail_.load(std::memory_order_relaxed);
        if (t - head_cache_ < Capacity) return true;
        head_cache_ = head_.load(std::memory_order_acquire);
        return t - head_cache_ < Capacity;
    }

    // --- consumer thread only ---
    LE_INLINE bool try_pop(T& out) noexcept {
        const std::size_t h = head_.load(std::memory_order_relaxed);
        if (h == tail_cache_) {
            // acquire pairs with the producer's release: seeing the tail means
            // we also see the slot contents.
            tail_cache_ = tail_.load(std::memory_order_acquire);
            if (h == tail_cache_) return false;
        }
        out = slots_[h & kMask];
        head_.store(h + 1, std::memory_order_release);
        return true;
    }

private:
    // Producer and consumer state live on separate cache lines (no false sharing).
    alignas(kNoShare) std::atomic<std::size_t> tail_{0};
    std::size_t head_cache_ = 0;
    alignas(kNoShare) std::atomic<std::size_t> head_{0};
    std::size_t tail_cache_ = 0;
    alignas(kNoShare) T slots_[Capacity];
};

}  // namespace le
