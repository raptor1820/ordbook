#pragma once

#include "types.hpp"
#include <cstdint>

namespace ordbook {

struct PriceLevel; // forward declaration

struct Order {
    OrderId   id              = 0;
    Symbol    symbol;
    Side      side            = Side::Buy;
    OrderType type            = OrderType::Limit;
    Price     price           = 0;
    uint64_t  quantity        = 0;
    uint64_t  remaining_qty   = 0;
    uint64_t  timestamp       = 0;   // monotonic sequence number

    // Intrusive doubly-linked list pointers (within a PriceLevel)
    Order*    prev            = nullptr;
    Order*    next            = nullptr;

    // Back-pointer to the price level this order belongs to.
    // Enables O(1) cancel without a map lookup.
    PriceLevel* level        = nullptr;
};

} // namespace ordbook
