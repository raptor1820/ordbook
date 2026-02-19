#pragma once

#include "types.hpp"
#include "order.hpp"
#include "price_level.hpp"
#include "object_pool.hpp"

#include <map>
#include <unordered_map>
#include <vector>
#include <functional>
#include <algorithm>
#include <string>

namespace ordbook {

// Execution report for a single fill
struct Fill {
    OrderId buy_id;
    OrderId sell_id;
    Price   price;
    uint64_t qty;
};

// Best bid and offer snapshot
struct BBO {
    Price    bid_price = 0;
    uint64_t bid_size  = 0;
    Price    ask_price = 0;
    uint64_t ask_size  = 0;
    bool     has_bid   = false;
    bool     has_ask   = false;
};

// A single depth level for display
struct DepthEntry {
    Price    price;
    uint64_t total_qty;
    uint32_t order_count;
};

// Result of an order operation
struct OrderResult {
    OrderId            order_id = 0;
    bool               accepted = false;
    bool               fully_filled = false;
    std::string        reject_reason;
    std::vector<Fill>  fills;
};

class OrderBook {
    // Bids: descending price (begin() = best bid)
    std::map<Price, PriceLevel, std::greater<Price>> bids_;
    // Asks: ascending price (begin() = best ask)
    std::map<Price, PriceLevel, std::less<Price>>    asks_;
    // O(1) order lookup by ID
    std::unordered_map<OrderId, Order*> orders_;
    // Object pool for zero-allocation order lifecycle
    ObjectPool<Order> pool_;

    uint64_t sequence_ = 0;  // monotonic timestamp counter

    uint64_t nextTimestamp() { return ++sequence_; }

    // Try to match an incoming order against the opposite side.
    // Fills are appended to result.fills. Returns remaining qty.
    uint64_t matchOrder(Order* incoming, OrderResult& result) {
        auto matchSide = [&](auto& book) {
            while (incoming->remaining_qty > 0 && !book.empty()) {
                auto it = book.begin();
                PriceLevel& level = it->second;

                // For limit orders, check price crosses
                if (incoming->type == OrderType::Limit) {
                    if (incoming->side == Side::Buy && it->first > incoming->price)
                        break;
                    if (incoming->side == Side::Sell && it->first < incoming->price)
                        break;
                }

                // Walk orders at this price level (FIFO)
                Order* resting = level.head;
                while (resting && incoming->remaining_qty > 0) {
                    uint64_t fill_qty = std::min(incoming->remaining_qty,
                                                 resting->remaining_qty);
                    // Record fill
                    Fill f;
                    f.price = resting->price;
                    f.qty   = fill_qty;
                    if (incoming->side == Side::Buy) {
                        f.buy_id  = incoming->id;
                        f.sell_id = resting->id;
                    } else {
                        f.buy_id  = resting->id;
                        f.sell_id = incoming->id;
                    }
                    result.fills.push_back(f);

                    incoming->remaining_qty -= fill_qty;
                    resting->remaining_qty  -= fill_qty;
                    level.total_qty         -= fill_qty;

                    Order* next = resting->next;
                    if (resting->remaining_qty == 0) {
                        // Fully filled resting order: remove from book
                        level.remove(resting);
                        orders_.erase(resting->id);
                        pool_.deallocate(resting);
                    }
                    resting = next;
                }

                // Remove empty price levels
                if (level.empty()) {
                    book.erase(it);
                }
            }
        };

        if (incoming->side == Side::Buy) {
            matchSide(asks_);
        } else {
            matchSide(bids_);
        }

        return incoming->remaining_qty;
    }

    // Rest an order in the book (post-matching, if qty remains)
    void restOrder(Order* order) {
        // bids_ and asks_ have different comparator types, so use a lambda
        auto insertInto = [&](auto& book) {
            auto [it, inserted] = book.try_emplace(order->price);
            if (inserted) {
                it->second.price = order->price;
            }
            it->second.append(order);
        };
        if (order->side == Side::Buy) {
            insertInto(bids_);
        } else {
            insertInto(asks_);
        }
        orders_[order->id] = order;
    }

public:
    explicit OrderBook(size_t pool_capacity = 65536)
        : pool_(pool_capacity) {
        orders_.reserve(pool_capacity);
    }

    // Add a new limit or market order. Returns result with fills/ack.
    OrderResult addOrder(OrderId id, Side side, Price price,
                         uint64_t qty, OrderType type) {
        OrderResult result;
        result.order_id = id;

        if (qty == 0) {
            result.reject_reason = "ZERO_QTY";
            return result;
        }

        Order* order = pool_.allocate();
        order->id            = id;
        order->side          = side;
        order->type          = type;
        order->price         = price;
        order->quantity      = qty;
        order->remaining_qty = qty;
        order->timestamp     = nextTimestamp();
        order->prev          = nullptr;
        order->next          = nullptr;
        order->level         = nullptr;

        // Attempt matching against opposite side
        matchOrder(order, result);

        if (order->remaining_qty > 0 && type == OrderType::Limit) {
            // Rest the remaining quantity in the book
            restOrder(order);
            result.accepted = true;
        } else if (order->remaining_qty == 0) {
            // Fully filled — return to pool
            result.accepted     = true;
            result.fully_filled = true;
            pool_.deallocate(order);
        } else {
            // Market order with remaining qty (no liquidity) — partial fill
            result.accepted     = true;
            result.fully_filled = (qty == order->remaining_qty) ? false : true;
            if (order->remaining_qty == qty) {
                result.reject_reason = "NO_LIQUIDITY";
                result.accepted = false;
            }
            pool_.deallocate(order);
        }

        return result;
    }

    // Cancel an order by ID. Returns true if cancelled.
    bool cancelOrder(OrderId id) {
        auto it = orders_.find(id);
        if (it == orders_.end()) return false;

        Order* order = it->second;
        PriceLevel* level = order->level;
        if (!level) {
            // Order exists in map but not in a level — shouldn't happen
            orders_.erase(it);
            return false;
        }

        // Remove from the intrusive list
        level->remove(order);

        // If the price level is now empty, remove it from the map
        if (level->empty()) {
            if (order->side == Side::Buy) {
                bids_.erase(order->price);
            } else {
                asks_.erase(order->price);
            }
        }

        orders_.erase(it);
        pool_.deallocate(order);
        return true;
    }

    // Modify an order (cancel + replace). Loses time priority.
    OrderResult modifyOrder(OrderId id, uint64_t new_qty, Price new_price) {
        OrderResult result;
        result.order_id = id;

        auto it = orders_.find(id);
        if (it == orders_.end()) {
            result.reject_reason = "UNKNOWN_ORDER";
            return result;
        }

        Side side = it->second->side;

        cancelOrder(id);
        return addOrder(id, side, new_price, new_qty, OrderType::Limit);
    }

    BBO getBBO() const {
        BBO bbo;
        if (!bids_.empty()) {
            auto it = bids_.begin();
            bbo.bid_price = it->first;
            bbo.bid_size  = it->second.total_qty;
            bbo.has_bid   = true;
        }
        if (!asks_.empty()) {
            auto it = asks_.begin();
            bbo.ask_price = it->first;
            bbo.ask_size  = it->second.total_qty;
            bbo.has_ask   = true;
        }
        return bbo;
    }

    std::vector<DepthEntry> getBidDepth(size_t max_levels = 10) const {
        std::vector<DepthEntry> depth;
        depth.reserve(max_levels);
        size_t count = 0;
        for (auto& [price, level] : bids_) {
            if (count++ >= max_levels) break;
            depth.push_back({price, level.total_qty, level.order_count});
        }
        return depth;
    }

    std::vector<DepthEntry> getAskDepth(size_t max_levels = 10) const {
        std::vector<DepthEntry> depth;
        depth.reserve(max_levels);
        size_t count = 0;
        for (auto& [price, level] : asks_) {
            if (count++ >= max_levels) break;
            depth.push_back({price, level.total_qty, level.order_count});
        }
        return depth;
    }

    size_t orderCount() const { return orders_.size(); }
    size_t bidLevels()  const { return bids_.size(); }
    size_t askLevels()  const { return asks_.size(); }
};

} // namespace ordbook
