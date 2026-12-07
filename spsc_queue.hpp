// spsc_queue.hpp: lock-free single-producer / single-consumer ring buffer.
//
// YOUR IMPLEMENTATION GOES HERE. See README.md for the full problem statement.
//
// Producer context: UART RX ISR (calls push / push_n only)
// Consumer context: main loop   (calls pop  / pop_n  only)
#pragma once

#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <type_traits>

template<typename T, std::size_t Capacity, typename Index = std::uint32_t>
class SpscQueue
{
    // TODO: compile-time checks (power of two, trivially copyable T,
    //       lock-free atomic<Index>, ...)
    static_assert(std::__has_single_bit(Capacity));
    static_assert(std::is_trivially_copyable<T>());
    static_assert(std::atomic<Index>::is_always_lock_free);

public:
    SpscQueue() = default;

    // Non-copyable, non-movable: it is shared between two contexts.
    SpscQueue(const SpscQueue &) = delete;
    SpscQueue &operator=(const SpscQueue &) = delete;

    // Producer only. Returns false (and drops the item) if the queue is full.
    bool push(const T &item)
    {
        if (full())
            return false;

        // placement new to avoid heap allocation
        // ::new (data[tail % capacity()]) T(item);

        std::construct_at(&data[tail % capacity()].value, item);

        tail++;
        return true;
    }

    // Consumer only. Returns false if the queue is empty; `out` is left untouched.
    bool pop(T &out)
    {
        if (empty())
            return false;

        std::construct_at(&out, data[head % capacity()].value);
        std::destroy_at(&data[head % capacity()].value);
        head++;
        return true; // TODO
    }

    // Snapshots: may be stale by the time the caller looks at them.
    [[nodiscard]] bool empty() const { return tail == head; } // TODO
    [[nodiscard]] bool full() const { return (tail - head) >= capacity(); } // TODO
    [[nodiscard]] std::size_t size() const { return tail - head; } // TODO

    // Maximum number of items the queue can hold at once.
    static constexpr std::size_t capacity() { return Capacity; } // TODO

#ifdef SPSC_PART2
    // Producer only. Copies up to n items; returns how many were written.
    std::size_t push_n(const T *src, std::size_t n)
    {
        std::size_t written{0};

        for (std::size_t i{0}; i < n; i++)
        {
            if (!push(src[i]))
                return written;
            written++;
        }
        return written; // TODO
    }

    // Consumer only. Copies up to n items; returns how many were read.
    std::size_t pop_n(T *dst, std::size_t n)
    {
        std::size_t read{0};

        for (std::size_t i{0}; i < n; i++)
        {
            if (!pop(dst[i]))
                return read;
            read++;
        }

        return read; // TODO
    }
#endif

private:
    // TODO: design your state here. Think about:
    //   - who writes each field, and who only reads it
    //   - which fields need to be std::atomic
    //   - how you'll tell "full" from "empty"
    union Slot
    {
        T value;
        Slot() noexcept {}
        ~Slot() noexcept {}
    };
    Slot data[Capacity];
    std::atomic<std::size_t> tail{0};
    std::atomic<std::size_t> head{0};
};
