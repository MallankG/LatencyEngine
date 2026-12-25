#pragma once
// The IO thread's own list of every resting order, kept up to date from the
// engine's events. The matching thread owns the real book and the two may not
// share memory. This copy answers: what does this account still have open?
//
// No hash table needed: the low half of an order id is the engine's pool slot
// (decision 007), so the same number is our array index.
#include "le/memory/order_pool.hpp"

namespace le {

struct OpenOrder {  // half a cache line, like the engine's node
    OrderId id;
    OrderIdx prev, next;
    Price price;
    Qty qty;  // everything still open, hidden shares too
    OwnerId owner;
    SymbolId symbol;
    Side side;
    std::uint8_t reserved;
};
static_assert(sizeof(OpenOrder) == 32);

class OpenOrders {
public:
    struct List {  // one per account, linked through the orders themselves
        OrderIdx head = kNil;
        std::uint32_t count = 0;
    };

    explicit OpenOrders(std::uint32_t max_orders)
        : nodes_(static_cast<std::size_t>(max_orders) + 1, Pages::Prefault) {}

    // Precondition: the slot's previous order was removed. True because events arrive in the order the engine made them.
    LE_INLINE void add(List& list, const OpenOrder& order) noexcept {
        const OrderIdx i = slot(order.id);
        OpenOrder& n = nodes_[i];
        n = order;
        n.prev = kNil;
        n.next = list.head;
        if (list.head != kNil) nodes_[list.head].prev = i;
        list.head = i;
        ++list.count;
    }
    LE_INLINE OpenOrder* find(OrderId id) noexcept {
        OpenOrder& n = nodes_[slot(id)];
        return id != 0 && n.id == id ? &n : nullptr;
    }
    LE_INLINE void remove(List& list, OpenOrder& n) noexcept {
        if (n.prev != kNil) nodes_[n.prev].next = n.next;
        else list.head = n.next;
        if (n.next != kNil) nodes_[n.next].prev = n.prev;
        n.id = 0;
        --list.count;
    }
    template <class F>
    void for_each(const List& list, F&& f) const {
        for (OrderIdx i = list.head; i != kNil; i = nodes_[i].next) f(nodes_[i]);
    }

private:
    // An id from outside cannot reach memory that is not ours: such an id lands on
    // slot 0, which is never used.
    LE_INLINE OrderIdx slot(OrderId id) const noexcept {
        const auto i = static_cast<OrderIdx>(id);
        return LE_LIKELY(i < nodes_.size()) ? i : kNil;
    }
    MappedArray<OpenOrder> nodes_;
};

}  // namespace le
