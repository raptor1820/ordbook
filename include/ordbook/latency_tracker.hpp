#pragma once

#include <vector>
#include <algorithm>
#include <cstdint>
#include <chrono>
#include <cstdio>
#include <numeric>

namespace ordbook {

class LatencyTracker {
    std::vector<int64_t> samples_;
    size_t count_ = 0;

public:
    explicit LatencyTracker(size_t capacity = 2'000'000) {
        samples_.resize(capacity);
    }

    void record(int64_t nanos) {
        if (count_ < samples_.size()) {
            samples_[count_++] = nanos;
        }
    }

    void reset() { count_ = 0; }
    size_t count() const { return count_; }

    void report(const char* label) const {
        if (count_ == 0) {
            std::printf("[%s] No samples recorded.\n", label);
            return;
        }

        // Copy for sorting (don't mutate original order)
        std::vector<int64_t> sorted(samples_.begin(),
                                     samples_.begin() + count_);
        std::sort(sorted.begin(), sorted.end());

        double mean = std::accumulate(sorted.begin(), sorted.end(), 0.0)
                      / count_;

        auto pct = [&](double p) -> int64_t {
            size_t idx = static_cast<size_t>(p * count_ / 100.0);
            if (idx >= count_) idx = count_ - 1;
            return sorted[idx];
        };

        std::printf("=== %s Latency (%zu samples) ===\n", label, count_);
        std::printf("  Min   : %lld ns\n", (long long)sorted[0]);
        std::printf("  Mean  : %.0f ns\n", mean);
        std::printf("  p50   : %lld ns\n", (long long)pct(50));
        std::printf("  p90   : %lld ns\n", (long long)pct(90));
        std::printf("  p99   : %lld ns\n", (long long)pct(99));
        std::printf("  p99.9 : %lld ns\n", (long long)pct(99.9));
        std::printf("  Max   : %lld ns\n", (long long)sorted[count_ - 1]);
    }
};

// RAII timer: records elapsed nanoseconds into a LatencyTracker on destruction
class ScopedTimer {
    using Clock = std::chrono::high_resolution_clock;
    Clock::time_point start_;
    LatencyTracker& tracker_;
    int64_t* out_nanos_;  // optional: also write the value here

public:
    explicit ScopedTimer(LatencyTracker& tracker, int64_t* out_nanos = nullptr)
        : start_(Clock::now()), tracker_(tracker), out_nanos_(out_nanos) {}

    ~ScopedTimer() {
        auto end = Clock::now();
        int64_t ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                         end - start_).count();
        tracker_.record(ns);
        if (out_nanos_) *out_nanos_ = ns;
    }
};

} // namespace ordbook
