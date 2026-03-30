/*
 * Nidhugg model: Verify concurrent insert collision under ARM memory model.
 *
 * Two threads insert different keys that hash to the same slot.
 * One wins the CAS; the loser advances to the next slot (BUG-1 fix).
 *
 * Property: Both keys end up in the table — no lost inserts.
 *
 * Compile: clang++ -std=c++17 -S -emit-llvm -o find_arm.ll find_arm.cpp
 * Run:     nidhugg --sc  find_arm.ll
 *          nidhugg --arm find_arm.ll
 */

#include <atomic>
#include <cassert>
#include <cstdint>
#include <pthread.h>

constexpr int NUM_SLOTS = 4;

struct Slot {
    std::atomic<uint32_t> state;    // 0=empty, 1=writing, 2=ready
    std::atomic<uint32_t> key;
    uint32_t value;
};

Slot table[NUM_SLOTS];
std::atomic<int> insert_count{0};

constexpr uint32_t EMPTY   = 0;
constexpr uint32_t WRITING = 1;
constexpr uint32_t READY   = 2;

void insert(uint32_t k, uint32_t val) {
    int start = k % NUM_SLOTS;
    for (int step = 0; step < NUM_SLOTS; step++) {
        int idx = (start + step) % NUM_SLOTS;

        uint32_t expected = EMPTY;
        if (table[idx].state.compare_exchange_strong(expected, WRITING,
                std::memory_order_acq_rel, std::memory_order_acquire)) {
            table[idx].key.store(k, std::memory_order_relaxed);
            table[idx].value = val;
            table[idx].state.store(READY, std::memory_order_release);
            insert_count.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        /* CAS failed — advance to next slot (the FIX) */
    }
    assert(0 && "insert failed: table full");
}

void* thread1(void* /*arg*/) {
    insert(1, 0xAAAA);
    return nullptr;
}

void* thread2(void* /*arg*/) {
    insert(1 + NUM_SLOTS, 0xBBBB);  /* Same hash bucket, different key */
    return nullptr;
}

int main() {
    for (int i = 0; i < NUM_SLOTS; i++) {
        table[i].state.store(EMPTY, std::memory_order_seq_cst);
        table[i].key.store(0, std::memory_order_seq_cst);
        table[i].value = 0;
    }
    insert_count.store(0, std::memory_order_seq_cst);

    pthread_t t1, t2;
    pthread_create(&t1, nullptr, thread1, nullptr);
    pthread_create(&t2, nullptr, thread2, nullptr);
    pthread_join(t1, nullptr);
    pthread_join(t2, nullptr);

    assert(insert_count.load(std::memory_order_relaxed) == 2);

    return 0;
}
