#pragma once

#include <cstdint>
#include <cstring>
#include <array>
#include <string>
#include <functional>

namespace ordbook {

using Price   = int64_t;   // price × 10000 (hundredths of a cent)
using OrderId = uint64_t;

enum class Side : uint8_t { Buy, Sell };

enum class OrderType : uint8_t { Limit, Market };

struct Symbol {
    std::array<char, 8> data{};

    Symbol() = default;

    explicit Symbol(const char* s) {
        size_t len = std::strlen(s);
        if (len > 8) len = 8;
        std::memcpy(data.data(), s, len);
    }

    explicit Symbol(const std::string& s) : Symbol(s.c_str()) {}

    bool operator==(const Symbol& o) const { return data == o.data; }
    bool operator!=(const Symbol& o) const { return data != o.data; }

    std::string str() const {
        size_t len = 0;
        while (len < 8 && data[len] != '\0') ++len;
        return std::string(data.data(), len);
    }
};

struct SymbolHash {
    size_t operator()(const Symbol& s) const {
        uint64_t v;
        std::memcpy(&v, s.data.data(), sizeof(v));
        return std::hash<uint64_t>{}(v);
    }
};

// Convert a decimal price string like "52.30" to int64_t (523000)
inline Price priceFromString(const char* s, size_t len) {
    int64_t whole = 0;
    int64_t frac = 0;
    int frac_digits = 0;
    bool in_frac = false;
    bool negative = false;
    size_t i = 0;

    if (i < len && s[i] == '-') { negative = true; ++i; }

    for (; i < len; ++i) {
        if (s[i] == '.') {
            in_frac = true;
            continue;
        }
        if (s[i] < '0' || s[i] > '9') break;
        if (!in_frac) {
            whole = whole * 10 + (s[i] - '0');
        } else {
            frac = frac * 10 + (s[i] - '0');
            ++frac_digits;
        }
    }
    // Normalize to 4 decimal places
    while (frac_digits < 4) { frac *= 10; ++frac_digits; }
    while (frac_digits > 4) { frac /= 10; --frac_digits; }

    Price p = whole * 10000 + frac;
    return negative ? -p : p;
}

// Convert int64_t price to string with 4 decimal places
inline std::string priceToString(Price p) {
    bool neg = p < 0;
    if (neg) p = -p;
    int64_t whole = p / 10000;
    int64_t frac = p % 10000;
    char buf[32];
    int n = snprintf(buf, sizeof(buf), "%s%lld.%04lld",
                     neg ? "-" : "",
                     (long long)whole, (long long)frac);
    return std::string(buf, n);
}

} // namespace ordbook
