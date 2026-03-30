// Minimal reproducer for ring_buffer_v4 SPSC wrap-around bug.
// Expected: items 0..kItems-1 consumed in order.
// Actual: consumed[N] == 0 (stale data at first wrap-around).
#include <thetis/ring_buffer_v4.hpp>
#include <cstdio>
#include <thread>
#include <vector>

int main() {
    constexpr int N = 1024;           // buffer capacity
    constexpr int kItems = 100'000;   // match 100K test
    int errors = 0;

    for (int trial = 0; trial < 100; ++trial) {
        thetis::ring_buffer_v4<int, N> rb;

        std::thread producer([&] {
            for (int i = 0; i < kItems; ++i)
                while (!rb.try_push(i)) {}
        });

        std::vector<int> consumed;
        consumed.reserve(kItems);

        std::thread consumer([&] {
            while (static_cast<int>(consumed.size()) < kItems) {
                auto v = rb.try_pop();
                if (v.has_value())
                    consumed.push_back(*v);
            }
        });

        producer.join();
        consumer.join();

        for (int i = 0; i < kItems; ++i) {
            if (consumed[i] != i) {
                std::printf("trial %d: MISMATCH consumed[%d] = %d (expected %d), mode=%d\n",
                            trial, i, consumed[i], i, static_cast<int>(rb.mode()));
                ++errors;
                // Show a few more
                for (int j = i+1; j < i+5 && j < kItems; ++j)
                    if (consumed[j] != j)
                        std::printf("  consumed[%d] = %d (expected %d)\n", j, consumed[j], j);
                break;
            }
        }
    }

    if (errors == 0)
        std::printf("PASS (100 trials, %d items each)\n", kItems);
    else
        std::printf("FAIL (%d trials had mismatches)\n", errors);
    return errors ? 1 : 0;
}
