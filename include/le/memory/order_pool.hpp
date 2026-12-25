#pragma once
// Preallocated storage for orders. No malloc after startup.
#include "le/common/types.hpp"
#include "le/memory/mapped_array.hpp"

namespace le {

using OrderIdx = std::uint32_t;  // 4-byte index instead of an 8-byte pointer
inline constexpr OrderIdx kNil = 0;

// Exactly half a cache line. prev/next link orders at the same price, oldest first.
struct OrderNode {
    OrderId id;
    OrderIdx prev, next;
    Price price;
    Qty qty;
    OwnerId owner;
    SymbolId symbol;
    Side side;
    std::uint8_t iceberg;  // 1: MatchingEngine keeps a hidden size for this slot
};
static_assert(sizeof(OrderNode) == 32);

class OrderPool {
public:
    explicit OrderPool(std::uint32_t capacity)
        : nodes_(static_cast<std::size_t>(capacity) + 1, Pages::Prefault), capacity_(capacity) {}

    // Returns kNil when full. Freed slots are reused last-in-first-out, because
    // the most recently freed slot is the one most likely still in cache.
    LE_INLINE OrderIdx allocate() noexcept {
        if (free_head_ != kNil) {
            const OrderIdx i = free_head_;
            free_head_ = nodes_[i].next;
            ++live_;
            return i;
        }
        if (LE_UNLIKELY(high_water_ == capacity_)) return kNil;
        ++live_;
        return ++high_water_;
    }
    LE_INLINE void release(OrderIdx i) noexcept {
        nodes_[i].id = 0;  // makes stale order ids fail validation
        nodes_[i].next = free_head_;
        free_head_ = i;
        --live_;
    }

    LE_INLINE OrderNode& operator[](OrderIdx i) noexcept { return nodes_[i]; }
    LE_INLINE const OrderNode& operator[](OrderIdx i) const noexcept { return nodes_[i]; }
    std::uint32_t capacity() const noexcept { return capacity_; }
    std::uint32_t live() const noexcept { return live_; }

private:
    MappedArray<OrderNode> nodes_;
    std::uint32_t capacity_;
    std::uint32_t high_water_ = 0;
    OrderIdx free_head_ = kNil;
    std::uint32_t live_ = 0;
};

}  // namespace le
