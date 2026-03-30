#pragma once

/// @file pool_allocator.hpp
/// @brief Lock-free fixed-size pool allocator for hot-path packet buffers.
///
/// Provides O(1) allocation and deallocation with no system calls on the
/// fast path. Designed for sensor_sample, detection_entry, and other
/// fixed-size objects that are allocated/freed at high frequency.
///
/// Thread safety: alloc() and free() are lock-free (Treiber stack of free blocks).
/// Capacity is fixed at construction — alloc() returns nullptr when exhausted.
///
/// Usage:
///   thetis::pool_allocator<detection_entry, 1024> pool;
///   auto* p = pool.alloc();       // O(1), lock-free
///   // use p...
///   pool.free(p);                 // O(1), lock-free

#include <atomic>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <type_traits>

namespace thetis {

/// Lock-free pool allocator using an ABA-safe Treiber stack.
///
/// The free list uses tagged indices (32-bit block index + 32-bit version
/// counter) packed into a single 64-bit atomic, eliminating the ABA problem
/// that plagues raw-pointer Treiber stacks.
///
/// ABA scenario (without fix):
///   1. Thread A: load head=X, read X.next=Y
///   2. Thread B: pop X, pop Y, push X back (X.next=Z now)
///   3. Thread A: CAS(X→Y) succeeds — but Y was already allocated!
///   Free list is now corrupted → SEGV on next alloc.
///
/// Fix: each CAS bumps a version tag, so even if the index matches, the
/// stale tag causes CAS failure.
template <typename T, std::size_t Capacity>
class pool_allocator {
    static_assert(Capacity > 0, "pool capacity must be > 0");
    static_assert(Capacity <= UINT32_MAX - 1, "capacity must fit in 32 bits");

    static constexpr std::size_t kBlockAlign =
        alignof(T) > alignof(uint32_t) ? alignof(T) : alignof(uint32_t);

    static constexpr uint32_t kNull = UINT32_MAX;

    // Aligned storage for each block.
    struct alignas(kBlockAlign) block {
        alignas(kBlockAlign) unsigned char data[sizeof(T)];
    };

    // Tagged index: 32-bit block index + 32-bit version counter.
    // Packed into a single uint64_t for atomic CAS.
    struct tagged_idx {
        uint32_t idx;
        uint32_t tag;

        uint64_t pack() const noexcept {
            return (static_cast<uint64_t>(tag) << 32) | idx;
        }
        static tagged_idx unpack(uint64_t v) noexcept {
            return {static_cast<uint32_t>(v),
                    static_cast<uint32_t>(v >> 32)};
        }
    };

    // Free-list next pointers are stored in a separate atomic array
    // (not inline in block data) to avoid a data race between alloc's
    // next-pointer read and concurrent construct/destruct writes on
    // the same block.
    uint32_t next_of(uint32_t idx) const noexcept {
        return free_next_[idx].load(std::memory_order_relaxed);
    }

    void set_next(uint32_t idx, uint32_t next) noexcept {
        free_next_[idx].store(next, std::memory_order_relaxed);
    }

public:
    using value_type = T;

    pool_allocator() {
        // Initialize free list: link all blocks together by index.
        for (std::size_t i = 0; i < Capacity; ++i) {
            uint32_t next = (i + 1 < Capacity) ? static_cast<uint32_t>(i + 1)
                                                 : kNull;
            set_next(static_cast<uint32_t>(i), next);
        }
        tagged_idx head{0, 0};
        free_head_.store(head.pack(), std::memory_order_relaxed);
    }

    // Not copyable or movable (blocks_ is fixed storage).
    pool_allocator(const pool_allocator&) = delete;
    pool_allocator& operator=(const pool_allocator&) = delete;

    /// Allocate one T-sized block. Returns nullptr if pool is exhausted.
    /// Lock-free (Treiber stack pop with ABA-safe tagged index).
    T* alloc() noexcept {
        uint64_t raw = free_head_.load(std::memory_order_acquire);
        while (true) {
            auto cur = tagged_idx::unpack(raw);
            if (cur.idx == kNull) return nullptr;  // pool exhausted

            uint32_t nxt = next_of(cur.idx);
            tagged_idx desired{nxt, cur.tag + 1};
            if (free_head_.compare_exchange_weak(raw, desired.pack(),
                    std::memory_order_acq_rel, std::memory_order_acquire)) {
                alloc_count_.fetch_add(1, std::memory_order_relaxed);
                return reinterpret_cast<T*>(blocks_[cur.idx].data);
            }
            // CAS failed — raw was reloaded, retry.
        }
    }

    /// Return a block to the pool. The pointer must have been obtained from alloc().
    /// Lock-free (Treiber stack push with ABA-safe tagged index).
    void free(T* ptr) noexcept {
        assert(ptr != nullptr);
        assert(owns(ptr));
        uint32_t idx = block_index(ptr);
        uint64_t raw = free_head_.load(std::memory_order_relaxed);
        tagged_idx cur;
        do {
            cur = tagged_idx::unpack(raw);
            set_next(idx, cur.idx);
        } while (!free_head_.compare_exchange_weak(raw,
                    tagged_idx{idx, cur.tag + 1}.pack(),
                    std::memory_order_release, std::memory_order_relaxed));
        alloc_count_.fetch_sub(1, std::memory_order_relaxed);
    }

    /// Construct a T in-place. Returns nullptr if pool is exhausted.
    template <typename... Args>
    T* construct(Args&&... args) noexcept(std::is_nothrow_constructible_v<T, Args...>) {
        T* p = alloc();
        if (p) ::new (static_cast<void*>(p)) T(std::forward<Args>(args)...);
        return p;
    }

    /// Destroy and return to pool.
    void destroy(T* ptr) noexcept {
        ptr->~T();
        free(ptr);
    }

    /// Check if a pointer belongs to this pool.
    bool owns(const T* ptr) const noexcept {
        auto addr = reinterpret_cast<std::uintptr_t>(ptr);
        auto base = reinterpret_cast<std::uintptr_t>(&blocks_[0]);
        auto end  = reinterpret_cast<std::uintptr_t>(&blocks_[Capacity]);
        return addr >= base && addr < end;
    }

    /// Number of currently allocated blocks.
    std::size_t allocated() const noexcept {
        return alloc_count_.load(std::memory_order_relaxed);
    }

    /// Total capacity.
    static constexpr std::size_t capacity() noexcept { return Capacity; }

    /// Number of available blocks.
    std::size_t available() const noexcept {
        return Capacity - allocated();
    }

private:
    /// Convert a T* back to a block index.
    uint32_t block_index(const T* ptr) const noexcept {
        auto addr = reinterpret_cast<std::uintptr_t>(ptr);
        auto base = reinterpret_cast<std::uintptr_t>(&blocks_[0]);
        return static_cast<uint32_t>((addr - base) / sizeof(block));
    }

    block blocks_[Capacity];
    std::atomic<uint32_t> free_next_[Capacity];  // separate free-list links
    std::atomic<uint64_t> free_head_{0};
    std::atomic<std::size_t> alloc_count_{0};
};

} // namespace thetis
