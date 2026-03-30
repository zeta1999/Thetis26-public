#pragma once

/// @file buffer_pool.hpp
/// @brief Pre-allocated buffer pool for zero-allocation recv/send.
///
/// Uses a lock-free Treiber stack internally. Buffers are fixed-size
/// (default 2048 bytes — fits any standard UDP datagram).

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>

namespace thetis::net {

template <std::size_t BufSize = 2048, std::size_t PoolSize = 256>
class buffer_pool {
public:
    struct buffer {
        alignas(64) uint8_t data[BufSize];
        std::size_t len{0};

        // Intrusive stack pointer (internal use)
        buffer* next{nullptr};
    };

    buffer_pool() {
        storage_ = std::make_unique<buffer[]>(PoolSize);
        // Push all buffers onto the free stack
        for (std::size_t i = 0; i < PoolSize; ++i) {
            storage_[i].next = free_.load(std::memory_order_relaxed);
            free_.store(&storage_[i], std::memory_order_relaxed);
        }
        // Ensure all stores are visible before any acquire load
        std::atomic_thread_fence(std::memory_order_release);
    }

    /// Acquire a buffer from the pool. Returns nullptr if exhausted.
    buffer* acquire() {
        buffer* top = free_.load(std::memory_order_acquire);
        while (top) {
            if (free_.compare_exchange_weak(top, top->next,
                                            std::memory_order_acq_rel,
                                            std::memory_order_acquire)) {
                top->next = nullptr;
                top->len = 0;
                return top;
            }
        }
        return nullptr;
    }

    /// Return a buffer to the pool.
    void release(buffer* buf) {
        if (!buf) return;
        buf->len = 0;
        buffer* top = free_.load(std::memory_order_relaxed);
        do {
            buf->next = top;
        } while (!free_.compare_exchange_weak(top, buf,
                                               std::memory_order_release,
                                               std::memory_order_relaxed));
    }

    /// Approximate count of available buffers.
    std::size_t available() const {
        std::size_t count = 0;
        buffer* cur = free_.load(std::memory_order_acquire);
        while (cur) {
            ++count;
            cur = cur->next;
        }
        return count;
    }

    static constexpr std::size_t buf_size() { return BufSize; }
    static constexpr std::size_t pool_size() { return PoolSize; }

private:
    std::unique_ptr<buffer[]> storage_;
    std::atomic<buffer*> free_{nullptr};
};

} // namespace thetis::net
