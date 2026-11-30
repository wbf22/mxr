#pragma once

#include <atomic>
#include <cstddef>

namespace mxr {

// Single-producer / single-consumer lock-free ring buffer. The producer calls
// push(), the consumer calls pop(); neither allocates or locks. Capacity must
// be a power of two; one slot is reserved to distinguish full from empty.
template <typename T, std::size_t Capacity>
class SpscQueue {
    static_assert(Capacity >= 2 && (Capacity & (Capacity - 1)) == 0,
                  "Capacity must be a power of two");

public:
    bool push(const T& value) {
        const std::size_t write = write_.load(std::memory_order_relaxed);
        const std::size_t next = (write + 1) & (Capacity - 1);
        if (next == read_.load(std::memory_order_acquire)) return false;
        buffer_[write] = value;
        write_.store(next, std::memory_order_release);
        return true;
    }

    // Pops up to `max` elements into `out`, returning how many were read.
    int pop(T* out, int max) {
        std::size_t read = read_.load(std::memory_order_relaxed);
        const std::size_t write = write_.load(std::memory_order_acquire);
        int count = 0;
        while (read != write && count < max) {
            out[count++] = buffer_[read];
            read = (read + 1) & (Capacity - 1);
        }
        read_.store(read, std::memory_order_release);
        return count;
    }

private:
    T buffer_[Capacity]{};
    std::atomic<std::size_t> write_{0};
    std::atomic<std::size_t> read_{0};
};

} // namespace mxr
