#pragma once
/// @file perf_counters.hpp
/// Thread-safe performance counter registry with RAII timer and reporter.
/// Header-only. Uses mutex-guarded map — intended for profiling, not hot paths.

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace thetis {

/// Snapshot of a single counter's accumulated data.
struct perf_sample {
    std::string name;
    uint64_t total_ns = 0;
    uint64_t count = 0;
    uint64_t max_ns = 0;
};

/// Singleton registry of named performance counters.
/// Thread-safe via mutex — not designed for lock-free hot paths.
class perf_counter_registry {
public:
    static perf_counter_registry& instance() {
        static perf_counter_registry reg;
        return reg;
    }

    /// Record a timing sample for the named counter.
    void add_sample(std::string_view name, uint64_t elapsed_ns) {
        std::lock_guard<std::mutex> lock(mu_);
        auto& entry = counters_[std::string(name)];
        entry.total_ns += elapsed_ns;
        entry.count++;
        if (elapsed_ns > entry.max_ns) {
            entry.max_ns = elapsed_ns;
        }
    }

    /// Reset all counters.
    void reset() {
        std::lock_guard<std::mutex> lock(mu_);
        counters_.clear();
    }

    /// Return a snapshot of all counters, sorted by total_ns descending.
    std::vector<perf_sample> snapshot() const {
        std::lock_guard<std::mutex> lock(mu_);
        std::vector<perf_sample> result;
        result.reserve(counters_.size());
        for (const auto& [name, data] : counters_) {
            result.push_back({name, data.total_ns, data.count, data.max_ns});
        }
        std::sort(result.begin(), result.end(),
                  [](const perf_sample& a, const perf_sample& b) {
                      return a.total_ns > b.total_ns;
                  });
        return result;
    }

    /// Print a summary table to stderr.
    void log_summary() const {
        auto snap = snapshot();
        if (snap.empty()) return;

        std::fprintf(stderr,
            "\n--- Perf Counter Summary ---\n"
            "%-40s %10s %10s %12s %12s\n",
            "Counter", "Count", "Total(us)", "Avg(us)", "Max(us)");
        std::fprintf(stderr,
            "%-40s %10s %10s %12s %12s\n",
            "-------", "-----", "---------", "-------", "-------");

        for (const auto& s : snap) {
            double total_us = static_cast<double>(s.total_ns) / 1000.0;
            double avg_us = s.count > 0
                ? total_us / static_cast<double>(s.count)
                : 0.0;
            double max_us = static_cast<double>(s.max_ns) / 1000.0;
            std::fprintf(stderr, "%-40s %10lu %10.1f %12.2f %12.2f\n",
                         s.name.c_str(),
                         static_cast<unsigned long>(s.count),
                         total_us, avg_us, max_us);
        }
        std::fprintf(stderr, "----------------------------\n\n");
    }

private:
    perf_counter_registry() = default;

    struct counter_data {
        uint64_t total_ns = 0;
        uint64_t count = 0;
        uint64_t max_ns = 0;
    };

    mutable std::mutex mu_;
    std::map<std::string, counter_data, std::less<>> counters_;
};

/// RAII timer — records elapsed nanoseconds to registry on destruction.
class scoped_perf_timer {
public:
    explicit scoped_perf_timer(std::string_view name)
        : name_(name)
        , start_(std::chrono::steady_clock::now()) {}

    ~scoped_perf_timer() {
        auto end = std::chrono::steady_clock::now();
        auto ns = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(end - start_).count());
        perf_counter_registry::instance().add_sample(name_, ns);
    }

    scoped_perf_timer(const scoped_perf_timer&) = delete;
    scoped_perf_timer& operator=(const scoped_perf_timer&) = delete;

private:
    std::string name_;
    std::chrono::steady_clock::time_point start_;
};

/// RAII reporter — calls log_summary() on destruction.
class perf_counter_reporter {
public:
    perf_counter_reporter() = default;

    ~perf_counter_reporter() {
        perf_counter_registry::instance().log_summary();
    }

    perf_counter_reporter(const perf_counter_reporter&) = delete;
    perf_counter_reporter& operator=(const perf_counter_reporter&) = delete;
};

} // namespace thetis
