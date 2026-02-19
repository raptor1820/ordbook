#pragma once

#include "types.hpp"
#include <cstring>
#include <string>
#include <vector>
#include <optional>

namespace ordbook {

enum class MsgType : uint8_t {
    NewOrder,
    MarketOrder,
    Cancel,
    Modify,
    Unknown
};

struct InboundMessage {
    MsgType     msg_type = MsgType::Unknown;
    Side        side     = Side::Buy;
    char        symbol[16] = {};
    uint64_t    quantity = 0;
    Price       price    = 0;
    OrderId     order_id = 0;  // for cancel/modify
};

// Zero-copy parser: splits on '|', newline-terminated messages.
// Feed raw bytes; extract complete messages one at a time.
class MessageParser {
    static constexpr size_t BUF_SIZE = 16384;
    char buf_[BUF_SIZE];
    size_t len_ = 0;

public:
    // Append incoming bytes to the parse buffer.
    // Returns false if buffer would overflow (caller should drain first).
    bool feed(const char* data, size_t n) {
        if (len_ + n > BUF_SIZE) {
            // Try to compact: move unconsumed data to front
            // (In practice, messages are small and this rarely triggers)
            return false;
        }
        std::memcpy(buf_ + len_, data, n);
        len_ += n;
        return true;
    }

    // Extract the next complete message (up to \n).
    // Returns nullopt if no complete message is available.
    std::optional<InboundMessage> nextMessage() {
        // Find newline
        char* nl = static_cast<char*>(std::memchr(buf_, '\n', len_));
        if (!nl) return std::nullopt;

        size_t msg_len = nl - buf_;
        InboundMessage msg = parseRaw(buf_, msg_len);

        // Consume: shift remaining data
        size_t consumed = msg_len + 1; // +1 for the newline
        len_ -= consumed;
        if (len_ > 0) {
            std::memmove(buf_, buf_ + consumed, len_);
        }

        return msg;
    }

    // Parse a single raw message (no newline). Static for testing.
    static InboundMessage parseRaw(const char* data, size_t len) {
        InboundMessage msg;

        // Split into fields by '|'
        const char* fields[8];
        size_t field_lens[8];
        size_t nfields = 0;

        const char* start = data;
        const char* end = data + len;
        for (const char* p = data; p <= end && nfields < 8; ++p) {
            if (p == end || *p == '|') {
                fields[nfields] = start;
                field_lens[nfields] = p - start;
                ++nfields;
                start = p + 1;
            }
        }

        if (nfields == 0) return msg;

        // First field: message type
        if (nfields >= 5 && field_lens[0] == 3 &&
            std::memcmp(fields[0], "NEW", 3) == 0) {
            // NEW|BUY/SELL|SYMBOL|QTY|PRICE
            msg.msg_type = MsgType::NewOrder;
            msg.side = (field_lens[1] == 3 && std::memcmp(fields[1], "BUY", 3) == 0)
                       ? Side::Buy : Side::Sell;
            size_t sym_len = field_lens[2] < 15 ? field_lens[2] : 15;
            std::memcpy(msg.symbol, fields[2], sym_len);
            msg.symbol[sym_len] = '\0';
            msg.quantity = parseUint(fields[3], field_lens[3]);
            msg.price    = priceFromString(fields[4], field_lens[4]);

        } else if (nfields >= 4 && field_lens[0] == 6 &&
                   std::memcmp(fields[0], "MARKET", 6) == 0) {
            // MARKET|BUY/SELL|SYMBOL|QTY
            msg.msg_type = MsgType::MarketOrder;
            msg.side = (field_lens[1] == 3 && std::memcmp(fields[1], "BUY", 3) == 0)
                       ? Side::Buy : Side::Sell;
            size_t sym_len = field_lens[2] < 15 ? field_lens[2] : 15;
            std::memcpy(msg.symbol, fields[2], sym_len);
            msg.symbol[sym_len] = '\0';
            msg.quantity = parseUint(fields[3], field_lens[3]);

        } else if (nfields >= 2 && field_lens[0] == 6 &&
                   std::memcmp(fields[0], "CANCEL", 6) == 0) {
            // CANCEL|ORDER_ID
            msg.msg_type = MsgType::Cancel;
            msg.order_id = parseUint(fields[1], field_lens[1]);

        } else if (nfields >= 4 && field_lens[0] == 6 &&
                   std::memcmp(fields[0], "MODIFY", 6) == 0) {
            // MODIFY|ORDER_ID|QTY|PRICE
            msg.msg_type = MsgType::Modify;
            msg.order_id = parseUint(fields[1], field_lens[1]);
            msg.quantity = parseUint(fields[2], field_lens[2]);
            msg.price    = priceFromString(fields[3], field_lens[3]);
        }

        return msg;
    }

private:
    static uint64_t parseUint(const char* s, size_t len) {
        uint64_t val = 0;
        for (size_t i = 0; i < len; ++i) {
            if (s[i] < '0' || s[i] > '9') break;
            val = val * 10 + (s[i] - '0');
        }
        return val;
    }
};

// Serialization helpers — write directly into a char buffer, return bytes written.
// All functions assume buf has at least 512 bytes available.
namespace serialize {

inline size_t writeAck(char* buf, OrderId id) {
    return snprintf(buf, 512, "ACK|%llu\n", (unsigned long long)id);
}

inline size_t writeFill(char* buf, OrderId buy_id, OrderId sell_id,
                        uint64_t qty, Price price) {
    std::string ps = priceToString(price);
    return snprintf(buf, 512, "FILL|%llu|%llu|%llu|%s\n",
                    (unsigned long long)buy_id,
                    (unsigned long long)sell_id,
                    (unsigned long long)qty,
                    ps.c_str());
}

inline size_t writeCanceled(char* buf, OrderId id) {
    return snprintf(buf, 512, "CANCELED|%llu\n", (unsigned long long)id);
}

inline size_t writeReject(char* buf, OrderId id, const char* reason) {
    return snprintf(buf, 512, "REJECT|%llu|%s\n",
                    (unsigned long long)id, reason);
}

inline size_t writeBBO(char* buf, const char* symbol, const BBO& bbo) {
    std::string bp = bbo.has_bid ? priceToString(bbo.bid_price) : "---";
    std::string ap = bbo.has_ask ? priceToString(bbo.ask_price) : "---";
    return snprintf(buf, 512, "BBO|%s|%s|%llu|%s|%llu\n",
                    symbol, bp.c_str(), (unsigned long long)bbo.bid_size,
                    ap.c_str(), (unsigned long long)bbo.ask_size);
}

inline size_t writeDepth(char* buf, size_t buf_size, const char* symbol,
                         const std::vector<DepthEntry>& bids,
                         const std::vector<DepthEntry>& asks) {
    size_t off = 0;
    off += snprintf(buf + off, buf_size - off, "DEPTH|%s", symbol);

    off += snprintf(buf + off, buf_size - off, "|BIDS");
    for (auto& e : bids) {
        std::string ps = priceToString(e.price);
        off += snprintf(buf + off, buf_size - off, "|%s|%llu",
                        ps.c_str(), (unsigned long long)e.total_qty);
    }

    off += snprintf(buf + off, buf_size - off, "|ASKS");
    for (auto& e : asks) {
        std::string ps = priceToString(e.price);
        off += snprintf(buf + off, buf_size - off, "|%s|%llu",
                        ps.c_str(), (unsigned long long)e.total_qty);
    }

    off += snprintf(buf + off, buf_size - off, "\n");
    return off;
}

inline size_t writeLatency(char* buf, const char* op, int64_t nanos) {
    return snprintf(buf, 512, "LATENCY|%s|%lldns\n", op, (long long)nanos);
}

} // namespace serialize

} // namespace ordbook
