#pragma once
// Log-linear latency histogram (the idea behind HdrHistogram).
// Each power of two is split into 128 equal buckets, so any value is stored
// with < 1% error. record() is a few instructions and never allocates.
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdio>

#include "le/common/platform.hpp"

namespace le {

class Histogram {
    static constexpr unsigned kSubBits = 7;
    static constexpr std::uint64_t kSub = 1ULL << kSubBits;
    static constexpr std::size_t kBuckets = (64 - kSubBits + 1) * kSub;

public:
    LE_INLINE void record(std::uint64_t v) noexcept {
        ++counts_[bucket_of(v)];
        ++total_;
        max_ = std::max(max_, v);
    }

    std::uint64_t count() const noexcept { return total_; }
    std::uint64_t max() const noexcept { return max_; }

    // Smallest recorded magnitude that at least q (0..1) of samples do not exceed.
    std::uint64_t quantile(double q) const noexcept {
        if (total_ == 0) return 0;
        const auto want = std::max<std::uint64_t>(
            1, static_cast<std::uint64_t>(std::ceil(q * static_cast<double>(total_))));
        std::uint64_t seen = 0;
        for (std::size_t i = 0; i < kBuckets; ++i) {
            seen += counts_[i];
            if (seen >= want) return std::min(upper_bound_of(i), max_);
        }
        return max_;
    }

    void merge(const Histogram& o) noexcept {
        for (std::size_t i = 0; i < kBuckets; ++i) counts_[i] += o.counts_[i];
        total_ += o.total_;
        max_ = std::max(max_, o.max_);
    }

    // Prints one row; `scale` converts recorded units (ticks) to nanoseconds.
    void print_row(const char* name, double scale) const {
        const auto s = [&](double q) { return static_cast<double>(quantile(q)) * scale; };
        std::printf("%-34s %10llu %9.0f %9.0f %9.0f %9.0f %11.0f\n", name,
                    static_cast<unsigned long long>(total_), s(0.50), s(0.90), s(0.99), s(0.999),
                    static_cast<double>(max_) * scale);
    }
    static void print_header() {
        std::printf("%-34s %10s %9s %9s %9s %9s %11s\n", "latency (ns)", "samples", "p50", "p90",
                    "p99", "p99.9", "max");
    }

private:
    static constexpr std::size_t bucket_of(std::uint64_t v) noexcept {
        if (v < kSub) return v;
        const unsigned shift = 63U - static_cast<unsigned>(std::countl_zero(v)) - kSubBits;
        return (static_cast<std::size_t>(shift) + 1) * kSub + ((v >> shift) - kSub);
    }
    static constexpr std::uint64_t upper_bound_of(std::size_t i) noexcept {
        if (i < kSub) return i;
        const unsigned shift = static_cast<unsigned>(i / kSub) - 1;
        return ((kSub + i % kSub + 1) << shift) - 1;
    }

    std::array<std::uint64_t, kBuckets> counts_{};
    std::uint64_t total_ = 0, max_ = 0;
};

}  // namespace le
