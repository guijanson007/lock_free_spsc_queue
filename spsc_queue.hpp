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

#ifndef SPSC_CACHE_LINE
#define SPSC_CACHE_LINE 64
#endif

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
        auto tailCursor = m_tail.load(std::memory_order_relaxed);
        auto headCursor = m_head.load(std::memory_order_acquire);

        if (full(tailCursor, headCursor))
            return false;


        std::construct_at(&data[tailCursor & (capacity() - 1)].value, item);

        m_tail.store(tailCursor + 1, std::memory_order_release);
        return true;
    }

    // Consumer only. Returns false if the queue is empty; `out` is left untouched.
    bool pop(T &out)
    {
        auto tailCursor = m_tail.load(std::memory_order_acquire);
        auto headCursor = m_head.load(std::memory_order_relaxed);

        if (empty(tailCursor, headCursor))
            return false;

        std::construct_at(&out, data[headCursor & (capacity() - 1)].value);
        std::destroy_at(&data[headCursor & (capacity() - 1)].value);
        m_head.store(headCursor + 1, std::memory_order_release);
        return true;
    }

    // Snapshots: may be stale by the time the caller looks at them.
    [[nodiscard]] bool empty(std::size_t tailCursor, std::size_t headCursor) const { return tailCursor == headCursor; }
    [[nodiscard]] bool full(std::size_t tailCursor, std::size_t headCursor) const
    {
        return (tailCursor - headCursor) >= capacity();
    }
    [[nodiscard]] std::size_t size() const { return m_tail - m_head; }

    // Maximum number of items the queue can hold at once.
    static constexpr std::size_t capacity() { return Capacity; }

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
        return written;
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

        return read;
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
    alignas(SPSC_CACHE_LINE) std::atomic<std::size_t> m_tail{0};
    alignas(SPSC_CACHE_LINE) std::atomic<std::size_t> m_head{0};
};
