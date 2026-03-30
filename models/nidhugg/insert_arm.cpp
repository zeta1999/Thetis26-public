/*
 * Nidhugg model: Verify insert + find under ARM memory model.
 *
 * Thread 1 inserts (key, value): CAS(empty→writing, acq_rel), write,
 * store(ready, release). Thread 2 loads state with acquire — if READY,
 * value must be visible.
 *
 * Uses 32-bit atomics (Nidhugg handles these reliably).
 * CAS uses acq_rel/acquire (the minimum ARM-compatible ordering —
 * ARM CAS via ldaxr/stlxr is always at least acq_rel).
 *
 * Compile: clang++ -std=c++17 -S -emit-llvm -o insert_arm.ll insert_arm.cpp
 * Run:     nidhugg --sc  insert_arm.ll   (baseline)
 *          nidhugg --arm insert_arm.ll   (weak memory)
 */

#include <atomic>
#include <cassert>
#include <cstdint>
#include <pthread.h>

struct Slot {
    std::atomic<uint32_t> state;    // 0=empty, 1=writing, 2=ready
    std::atomic<uint32_t> key;
    uint32_t value;                 // Non-atomic
};

Slot slot;

constexpr uint32_t EMPTY   = 0;
constexpr uint32_t WRITING = 1;
constexpr uint32_t READY   = 2;

constexpr uint32_t TEST_KEY = 42;
constexpr uint32_t TEST_VAL = 0xDEAD;

void* writer(void* /*arg*/) {
    uint32_t expected = EMPTY;
    if (slot.state.compare_exchange_strong(expected, WRITING,
            std::memory_order_acq_rel, std::memory_order_acquire)) {
        slot.key.store(TEST_KEY, std::memory_order_relaxed);
        slot.value = TEST_VAL;
        slot.state.store(READY, std::memory_order_release);
    }
    return nullptr;
}

void* reader(void* /*arg*/) {
    if (slot.state.load(std::memory_order_acquire) == READY) {
        uint32_t k = slot.key.load(std::memory_order_relaxed);
        if (k == TEST_KEY) {
            assert(slot.value == TEST_VAL);
        }
    }
    return nullptr;
}

int main() {
    slot.state.store(EMPTY, std::memory_order_seq_cst);
    slot.key.store(0, std::memory_order_seq_cst);
    slot.value = 0;

    pthread_t t1, t2;
    pthread_create(&t1, nullptr, writer, nullptr);
    pthread_create(&t2, nullptr, reader, nullptr);
    pthread_join(t1, nullptr);
    pthread_join(t2, nullptr);

    return 0;
}
