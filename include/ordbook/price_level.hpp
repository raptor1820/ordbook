#pragma once

#include "order.hpp"
#include <cstdint>

namespace ordbook {

struct PriceLevel {
    Price     price        = 0;
    Order*    head         = nullptr;
    Order*    tail         = nullptr;
    uint32_t  order_count  = 0;
    uint64_t  total_qty    = 0;

    bool empty() const { return order_count == 0; }

    // Append order to the tail of the queue (FIFO: new orders go to back)
    void append(Order* order) {
        order->prev = tail;
        order->next = nullptr;
        order->level = this;
        if (tail) {
            tail->next = order;
        } else {
            head = order;
        }
        tail = order;
        ++order_count;
        total_qty += order->remaining_qty;
    }

    // Remove a specific order from anywhere in the list — O(1)
    void remove(Order* order) {
        if (order->prev) {
            order->prev->next = order->next;
        } else {
            head = order->next;
        }
        if (order->next) {
            order->next->prev = order->prev;
        } else {
            tail = order->prev;
        }
        --order_count;
        total_qty -= order->remaining_qty;
        order->prev = nullptr;
        order->next = nullptr;
        order->level = nullptr;
    }
};

} // namespace ordbook
