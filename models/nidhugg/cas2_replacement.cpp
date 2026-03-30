/*
 * Nidhugg model: Verify pointer-to-pair replacement for CAS2 (Phase 5c).
 *
 * v6 design: CAS on pointer to immutable entry (not CAS2 on 128-bit value).
 * All fields are written before publishing the pointer; readers dereference
 * after acquire-loading the pointer.
 *
 * Compile: clang++ -std=c++17 -O1 -S -emit-llvm -o cas2_replacement.ll cas2_replacement.cpp
 * Run:     nidhugg --sc cas2_replacement.ll
 */

#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <pthread.h>

struct entry {
    uint32_t version;
    uint32_t key;
    uint32_t value;
};

/* Sentinel: erased marker (address 0x1 is never a valid heap pointer) */
static entry *const ERASED = reinterpret_cast<entry *>(1);

std::atomic<entry *> slot{nullptr};

constexpr uint32_t TEST_KEY = 42;
constexpr uint32_t TEST_VAL = 0xDEAD;
constexpr uint32_t TEST_VER = 1;

void *inserter(void * /*arg*/) {
    /* Allocate and fully initialize before publishing */
    auto *e = static_cast<entry *>(std::malloc(sizeof(entry)));
    e->version = TEST_VER;
    e->key     = TEST_KEY;
    e->value   = TEST_VAL;

    /* CAS null → entry* (release publishes entry fields) */
    entry *expected = nullptr;
    slot.compare_exchange_strong(expected, e,
        std::memory_order_release, std::memory_order_relaxed);

    return nullptr;
}

void *finder(void * /*arg*/) {
    /* Acquire-load the pointer */
    entry *e = slot.load(std::memory_order_acquire);

    if (e != nullptr && e != ERASED) {
        /* Valid entry — fields must be visible */
        assert(e->version == TEST_VER);
        assert(e->key     == TEST_KEY);
        assert(e->value   == TEST_VAL);
    }

    return nullptr;
}

void *eraser(void * /*arg*/) {
    entry *e = slot.load(std::memory_order_acquire);

    if (e != nullptr && e != ERASED) {
        /* CAS entry* → ERASED */
        slot.compare_exchange_strong(e, ERASED,
            std::memory_order_acq_rel, std::memory_order_relaxed);
        /* In real code: retire e via EBR */
    }

    return nullptr;
}

int main() {
    pthread_t t1, t2, t3;
    pthread_create(&t1, nullptr, inserter, nullptr);
    pthread_create(&t2, nullptr, finder,   nullptr);
    pthread_create(&t3, nullptr, eraser,   nullptr);
    pthread_join(t1, nullptr);
    pthread_join(t2, nullptr);
    pthread_join(t3, nullptr);

    return 0;
}
