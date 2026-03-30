/*
 * Nidhugg model: Verify erase + find under ARM memory model.
 *
 * Slot starts as ready with valid value.
 * Thread 1 erases (CAS ready→erased, acq_rel).
 * Thread 2 loads state with acquire — if still ready, value must be intact.
 *
 * CAS uses acq_rel/acquire (ARM-compatible orderings).
 *
 * Compile: clang++ -std=c++17 -S -emit-llvm -o erase_arm.ll erase_arm.cpp
 * Run:     nidhugg --sc  erase_arm.ll
 *          nidhugg --arm erase_arm.ll
 */

#include <atomic>
#include <cassert>
#include <cstdint>
#include <pthread.h>

struct Slot {
    std::atomic<uint32_t> state;    // 0=empty, 1=writing, 2=ready, 3=erased
    std::atomic<uint32_t> key;
    uint32_t value;
};

Slot slot;

constexpr uint32_t READY   = 2;
constexpr uint32_t ERASED  = 3;

constexpr uint32_t TEST_KEY = 42;
constexpr uint32_t TEST_VAL = 0xDEAD;

void* eraser(void* /*arg*/) {
    uint32_t expected = READY;
    slot.state.compare_exchange_strong(expected, ERASED,
        std::memory_order_acq_rel, std::memory_order_acquire);
    return nullptr;
}

void* reader(void* /*arg*/) {
    uint32_t st = slot.state.load(std::memory_order_acquire);
    if (st == READY) {
        uint32_t k = slot.key.load(std::memory_order_relaxed);
        if (k == TEST_KEY) {
            /* If state is READY, value must be fully written */
            assert(slot.value == TEST_VAL);
        }
    }
    return nullptr;
}

int main() {
    /* Pre-condition: slot contains a ready key */
    slot.state.store(READY, std::memory_order_seq_cst);
    slot.key.store(TEST_KEY, std::memory_order_seq_cst);
    slot.value = TEST_VAL;

    pthread_t t1, t2;
    pthread_create(&t1, nullptr, eraser, nullptr);
    pthread_create(&t2, nullptr, reader, nullptr);
    pthread_join(t1, nullptr);
    pthread_join(t2, nullptr);

    return 0;
}
