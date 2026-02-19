#pragma once

#include "types.hpp"
#include "order_book.hpp"

#include <unordered_map>
#include <string>

namespace ordbook {

class MatchingEngine {
    std::unordered_map<std::string, OrderBook> books_;
    OrderId next_id_ = 0;
    size_t pool_capacity_;

public:
    explicit MatchingEngine(size_t pool_capacity = 65536)
        : pool_capacity_(pool_capacity) {}

    OrderId nextOrderId() { return ++next_id_; }

    OrderBook& getBook(const std::string& symbol) {
        auto [it, inserted] = books_.try_emplace(symbol, pool_capacity_);
        return it->second;
    }

    OrderResult newOrder(const std::string& symbol, Side side,
                         Price price, uint64_t qty, OrderType type) {
        OrderId id = nextOrderId();
        auto& book = getBook(symbol);
        return book.addOrder(id, side, price, qty, type);
    }

    bool cancelOrder(const std::string& symbol, OrderId id) {
        auto it = books_.find(symbol);
        if (it == books_.end()) return false;
        return it->second.cancelOrder(id);
    }

    // Cancel by ID only — searches all books (less efficient but simpler API)
    bool cancelOrder(OrderId id) {
        for (auto& [sym, book] : books_) {
            if (book.cancelOrder(id)) return true;
        }
        return false;
    }

    OrderResult modifyOrder(const std::string& symbol, OrderId id,
                            uint64_t new_qty, Price new_price) {
        auto it = books_.find(symbol);
        if (it == books_.end()) {
            OrderResult r;
            r.order_id = id;
            r.reject_reason = "UNKNOWN_SYMBOL";
            return r;
        }
        return it->second.modifyOrder(id, new_qty, new_price);
    }

    OrderResult modifyOrder(OrderId id, uint64_t new_qty, Price new_price) {
        for (auto& [sym, book] : books_) {
            auto r = book.modifyOrder(id, new_qty, new_price);
            if (r.reject_reason != "UNKNOWN_ORDER") return r;
        }
        OrderResult r;
        r.order_id = id;
        r.reject_reason = "UNKNOWN_ORDER";
        return r;
    }

    BBO getBBO(const std::string& symbol) {
        auto it = books_.find(symbol);
        if (it == books_.end()) return {};
        return it->second.getBBO();
    }

    std::vector<DepthEntry> getBidDepth(const std::string& symbol, size_t n = 10) {
        auto it = books_.find(symbol);
        if (it == books_.end()) return {};
        return it->second.getBidDepth(n);
    }

    std::vector<DepthEntry> getAskDepth(const std::string& symbol, size_t n = 10) {
        auto it = books_.find(symbol);
        if (it == books_.end()) return {};
        return it->second.getAskDepth(n);
    }
};

} // namespace ordbook
