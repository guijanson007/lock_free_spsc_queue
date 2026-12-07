// REFERENCE SOLUTION: don't read this until you've tried the exercise yourself.
//
// Design: two free-running indices and a power-of-two buffer.
//   write_  : written ONLY by the producer, read by the consumer.
//   read_   : written ONLY by the consumer, read by the producer.
// Indices are never masked when stored; they just increment and wrap at the
// limit of `Index`. The slot is (index & kMask). Then:
//   used  = write - read   (computed modulo 2^bits(Index))
//   empty = used == 0
//   full  = used == Capacity
// This uses every slot. It works as long as Capacity divides 2^bits(Index)
// (true for any power of two that fits) and Capacity < 2^bits(Index), so
// "full" and "empty" give different differences.
//
// Memory ordering (the core of the exercise):
//   * The producer writes the slot, then publishes with a RELEASE store to write_.
//     The consumer reads write_ with ACQUIRE, so the slot contents written before
//     the release are visible to it.
//   * Symmetrically, the consumer reads the slot, then frees it with a RELEASE
//     store to read_. The producer reads read_ with ACQUIRE, so it can't overwrite
//     a slot the consumer is still copying out of.
//   * Each side reads its OWN index with RELAXED, since nobody else writes it.
// Only loads and stores are used, no RMW, so this is fine on Cortex-M0.
#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <type_traits>

#ifndef SPSC_CACHE_LINE
#define SPSC_CACHE_LINE 64  // 32 on Cortex-M7. Irrelevant (set to 4) on cacheless MCUs.
#endif

template <typename T, std::size_t Capacity, typename Index = std::uint32_t>
class SpscQueue {
    static_assert(Capacity >= 2, "Capacity must be at least 2");
    static_assert((Capacity & (Capacity - 1)) == 0, "Capacity must be a power of two");
    static_assert(std::is_trivially_copyable<T>::value, "T must be trivially copyable");
    static_assert(std::is_unsigned<Index>::value, "Index must be an unsigned integer type");
    static_assert(std::atomic<Index>::is_always_lock_free, "atomic<Index> must be lock-free");
    // write - read must be able to hold the value Capacity (full) as distinct from 0 (empty).
    static_assert(Capacity <= (static_cast<std::uintmax_t>(std::numeric_limits<Index>::max()) >> 1) + 1,
                  "Capacity too large for Index type");

    static constexpr Index kMask = static_cast<Index>(Capacity - 1);

public:
    SpscQueue() = default;
    SpscQueue(const SpscQueue&) = delete;
    SpscQueue& operator=(const SpscQueue&) = delete;

    bool push(const T& item) {
        const Index w = write_.load(std::memory_order_relaxed);   // own index
        const Index r = read_.load(std::memory_order_acquire);    // pairs with pop's release
        if (used(w, r) == Capacity) return false;
        buf_[w & kMask] = item;
        write_.store(static_cast<Index>(w + 1), std::memory_order_release);  // publish
        return true;
    }

    bool pop(T& out) {
        const Index r = read_.load(std::memory_order_relaxed);    // own index
        const Index w = write_.load(std::memory_order_acquire);   // pairs with push's release
        if (used(w, r) == 0) return false;
        out = buf_[r & kMask];
        read_.store(static_cast<Index>(r + 1), std::memory_order_release);   // free slot
        return true;
    }

    std::size_t size() const {
        // Load read_ FIRST. read_ only increases and never passes write_, so a
        // write_ loaded afterwards is >= that read_. The difference can still
        // briefly exceed Capacity (read_ is stale while the producer refilled),
        // so clamp it.
        const Index r = read_.load(std::memory_order_acquire);
        const Index w = write_.load(std::memory_order_acquire);
        const std::size_t n = used(w, r);
        return n > Capacity ? Capacity : n;
    }
    bool empty() const { return size() == 0; }
    bool full() const { return size() == Capacity; }
    static constexpr std::size_t capacity() { return Capacity; }

#ifdef SPSC_PART2
    std::size_t push_n(const T* src, std::size_t n) {
        const Index w = write_.load(std::memory_order_relaxed);
        const Index r = read_.load(std::memory_order_acquire);
        n = std::min(n, Capacity - used(w, r));
        if (n == 0) return 0;
        const std::size_t start = w & kMask;
        const std::size_t first = std::min(n, Capacity - start);    // up to end of buffer
        std::memcpy(&buf_[start], src, first * sizeof(T));
        std::memcpy(&buf_[0], src + first, (n - first) * sizeof(T)); // wrapped part (maybe 0)
        write_.store(static_cast<Index>(w + n), std::memory_order_release);  // one publish
        return n;
    }

    std::size_t pop_n(T* dst, std::size_t n) {
        const Index r = read_.load(std::memory_order_relaxed);
        const Index w = write_.load(std::memory_order_acquire);
        n = std::min(n, used(w, r));
        if (n == 0) return 0;
        const std::size_t start = r & kMask;
        const std::size_t first = std::min(n, Capacity - start);
        std::memcpy(dst, &buf_[start], first * sizeof(T));
        std::memcpy(dst + first, &buf_[0], (n - first) * sizeof(T));
        read_.store(static_cast<Index>(r + n), std::memory_order_release);
        return n;
    }
#endif

private:
    // The cast matters. With Index = uint8_t, `w - r` is computed in *int*
    // (integer promotion), so 3 - 250 = -247 instead of 9. Cast back to Index
    // to get the modular difference.
    static std::size_t used(Index w, Index r) { return static_cast<Index>(w - r); }

    // Producer-owned and consumer-owned indices on separate cache lines, so the
    // two cores don't keep stealing the line from each other (false sharing).
    alignas(SPSC_CACHE_LINE) std::atomic<Index> write_{0};
    alignas(SPSC_CACHE_LINE) std::atomic<Index> read_{0};
    alignas(SPSC_CACHE_LINE) T buf_[Capacity];
};
