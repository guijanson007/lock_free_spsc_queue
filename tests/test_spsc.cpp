// Test harness for SpscQueue. You shouldn't need to edit this file.
//
// Part 1 tests always run. Part 2 tests run when compiled with -DSPSC_PART2.
#include "spsc_queue.hpp"

#include <chrono>
#include <concepts>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <random>
#include <thread>
#include <vector>

// ---------------------------------------------------------------------------
// Tiny test framework
// ---------------------------------------------------------------------------
namespace {

struct TestCase {
    const char* name;
    std::function<void()> fn;
};

std::vector<TestCase>& registry() {
    static std::vector<TestCase> r;
    return r;
}

struct Registrar {
    Registrar(const char* n, std::function<void()> f) { registry().push_back({n, std::move(f)}); }
};

int g_failures_in_test = 0;

#define TEST(name)                                         \
    static void name();                                    \
    static Registrar registrar_##name(#name, name);        \
    static void name()

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::printf("    CHECK failed: %s  (%s:%d)\n", #cond, __FILE__, __LINE__); \
            ++g_failures_in_test;                                                \
            return;                                                              \
        }                                                                        \
    } while (0)

#define CHECK_EQ(a, b)                                                           \
    do {                                                                         \
        auto va_ = (a);                                                          \
        auto vb_ = (b);                                                          \
        if (!(va_ == vb_)) {                                                     \
            std::printf("    CHECK_EQ failed: %s == %s  (%lld vs %lld)  (%s:%d)\n", #a, #b, \
                        (long long)va_, (long long)vb_, __FILE__, __LINE__);     \
            ++g_failures_in_test;                                                \
            return;                                                              \
        }                                                                        \
    } while (0)

#ifdef SPSC_TSAN
constexpr std::uint32_t kStressItems = 200'000;   // TSan is ~10x slower
#else
constexpr std::uint32_t kStressItems = 5'000'000;
#endif
constexpr auto kStressTimeout = std::chrono::seconds(5);

using Clock = std::chrono::steady_clock;

// empty()/full() are optional parts of the public API: an implementation may
// keep them private (e.g. as helpers taking already-loaded cursors). In that
// case the tests fall back to size(), which must always be public.
template <typename Q>
bool is_empty(const Q& q) {
    if constexpr (requires { { q.empty() } -> std::convertible_to<bool>; })
        return q.empty();
    else
        return q.size() == 0;
}

template <typename Q>
bool is_full(const Q& q) {
    if constexpr (requires { { q.full() } -> std::convertible_to<bool>; })
        return q.full();
    else
        return q.size() == Q::capacity();
}

}  // namespace

// ---------------------------------------------------------------------------
// Part 1: single-threaded behaviour
// ---------------------------------------------------------------------------

TEST(capacity_is_sane) {
    using Q = SpscQueue<int, 8>;
    CHECK(Q::capacity() == 8 || Q::capacity() == 7);
    static_assert(Q::capacity() == Q::capacity(), "capacity() must be constexpr");
}

TEST(new_queue_is_empty) {
    static SpscQueue<int, 8> q;  // static, like it would be in firmware
    int out = 42;
    CHECK(is_empty(q));
    CHECK(!is_full(q));
    CHECK_EQ(q.size(), 0u);
    CHECK(!q.pop(out));
    CHECK_EQ(out, 42);  // untouched on failure
}

TEST(push_then_pop_single) {
    SpscQueue<int, 8> q;
    CHECK(q.push(123));
    CHECK(!is_empty(q));
    CHECK_EQ(q.size(), 1u);
    int out = 0;
    CHECK(q.pop(out));
    CHECK_EQ(out, 123);
    CHECK(is_empty(q));
    CHECK(!q.pop(out));
}

TEST(fifo_order) {
    SpscQueue<int, 16> q;
    for (int i = 0; i < 5; ++i) CHECK(q.push(i * 10));
    CHECK_EQ(q.size(), 5u);
    for (int i = 0; i < 5; ++i) {
        int out = -1;
        CHECK(q.pop(out));
        CHECK_EQ(out, i * 10);
    }
    CHECK(is_empty(q));
}

TEST(fill_to_capacity_then_reject) {
    SpscQueue<int, 8> q;
    std::size_t pushed = 0;
    while (q.push(static_cast<int>(pushed))) {
        ++pushed;
        CHECK(pushed <= 8);
    }
    CHECK_EQ(pushed, q.capacity());
    CHECK(is_full(q));
    CHECK_EQ(q.size(), q.capacity());
    CHECK(!q.push(999));  // still full, still rejected

    int out = -1;
    CHECK(q.pop(out));
    CHECK_EQ(out, 0);
    CHECK(!is_full(q));
    CHECK(q.push(1000));  // one slot freed, one push succeeds
    CHECK(is_full(q));

    for (std::size_t i = 1; i < pushed; ++i) {
        CHECK(q.pop(out));
        CHECK_EQ(out, static_cast<int>(i));
    }
    CHECK(q.pop(out));
    CHECK_EQ(out, 1000);
    CHECK(is_empty(q));
}

TEST(wraparound_buffer) {
    // Interleave so the buffer position wraps many times.
    SpscQueue<std::uint32_t, 4> q;
    std::uint32_t next_in = 0, next_out = 0;
    for (int round = 0; round < 1000; ++round) {
        int n_push = 1 + round % 3;
        for (int i = 0; i < n_push; ++i)
            if (q.push(next_in)) ++next_in;
        int n_pop = 1 + (round * 7) % 3;
        for (int i = 0; i < n_pop; ++i) {
            std::uint32_t out;
            if (q.pop(out)) {
                CHECK_EQ(out, next_out);
                ++next_out;
            }
        }
        CHECK_EQ(q.size(), static_cast<std::size_t>(next_in - next_out));
    }
    CHECK(next_out > 500);
}

TEST(wraparound_index_type_uint8) {
    // Index = uint8_t wraps after 256 increments. Push/pop >> 256 items, and
    // repeatedly fill to full and drain to empty across the wrap point.
    SpscQueue<std::uint16_t, 16, std::uint8_t> q;
    std::uint16_t next_in = 0, next_out = 0;
    for (int cycle = 0; cycle < 200; ++cycle) {
        std::size_t pushed = 0;
        while (q.push(next_in)) {
            ++next_in;
            CHECK(++pushed <= 16);  // push must start failing once full
        }
        CHECK(is_full(q));
        CHECK(!is_empty(q));
        CHECK_EQ(q.size(), q.capacity());
        std::uint16_t out;
        // drain a varying amount so the full/empty points land on many index values
        const std::size_t cap = q.capacity() > 0 ? q.capacity() : 1;  // (stub-safe)
        std::size_t drain = 1 + static_cast<std::size_t>(cycle) % cap;
        for (std::size_t i = 0; i < drain; ++i) {
            CHECK(q.pop(out));
            CHECK_EQ(out, next_out);
            ++next_out;
        }
        CHECK_EQ(q.size(), q.capacity() - drain);
    }
    std::uint16_t out;
    for (std::size_t popped = 0; q.pop(out); ++popped) {
        CHECK(popped < 16);  // pop must start failing once empty
        CHECK_EQ(out, next_out);
        ++next_out;
    }
    CHECK(is_empty(q));
    CHECK_EQ(next_in, next_out);
    CHECK(next_in > 1000);
}

struct Packet {
    std::uint32_t seq;
    std::uint8_t payload[13];
    std::uint32_t check;  // ~seq
};

TEST(struct_payload) {
    SpscQueue<Packet, 8> q;
    for (std::uint32_t i = 0; i < 3; ++i) {
        Packet p{};
        p.seq = i;
        std::memset(p.payload, static_cast<int>(i), sizeof p.payload);
        p.check = ~i;
        CHECK(q.push(p));
    }
    for (std::uint32_t i = 0; i < 3; ++i) {
        Packet p{};
        CHECK(q.pop(p));
        CHECK_EQ(p.seq, i);
        CHECK_EQ(p.payload[12], static_cast<std::uint8_t>(i));
        CHECK_EQ(p.check, ~i);
    }
}

// ---------------------------------------------------------------------------
// Part 1: concurrent stress (producer thread = "ISR", consumer = "main loop")
// ---------------------------------------------------------------------------

template <typename Q>
static void run_seq_stress(Q& q) {
    const auto deadline = Clock::now() + kStressTimeout;
    std::atomic<bool> timed_out{false};
    std::uint32_t bad_value = 0, expected_at_bad = 0;
    bool order_error = false;

    std::thread producer([&] {
        for (std::uint32_t i = 0; i < kStressItems;) {
            if (q.push(i)) { ++i; continue; }
            if (timed_out.load(std::memory_order_relaxed)) return;
            if (Clock::now() > deadline) { timed_out = true; return; }
        }
    });

    std::uint32_t expected = 0;
    while (expected < kStressItems) {
        std::uint32_t v;
        if (q.pop(v)) {
            if (v != expected) { order_error = true; bad_value = v; expected_at_bad = expected; break; }
            ++expected;
            continue;
        }
        if (timed_out.load(std::memory_order_relaxed)) break;
        if (Clock::now() > deadline) { timed_out = true; break; }
    }
    timed_out = true;  // stop the producer if we bailed out early
    producer.join();

    if (order_error)
        std::printf("    got %u, expected %u\n", bad_value, expected_at_bad);
    CHECK(!order_error);
    if (expected < kStressItems)
        std::printf("    timed out after %u/%u items\n", expected, kStressItems);
    CHECK_EQ(expected, kStressItems);
    CHECK(is_empty(q));
}

TEST(stress_sequence_cap8) {
    static SpscQueue<std::uint32_t, 8> q;
    run_seq_stress(q);
}

TEST(stress_sequence_cap1024) {
    static SpscQueue<std::uint32_t, 1024> q;
    run_seq_stress(q);
}

TEST(stress_sequence_uint8_index) {
    // Indices wrap every 256 operations *while* both sides are racing.
    static SpscQueue<std::uint32_t, 16, std::uint8_t> q;
    run_seq_stress(q);
}

TEST(stress_torn_payload) {
    // Tiny queue = maximum contention on each slot. If the consumer can see a
    // slot before the producer finished writing it, seq/check won't match.
    static SpscQueue<Packet, 4> q;
    const auto deadline = Clock::now() + kStressTimeout;
    std::atomic<bool> stop{false};

    std::thread producer([&] {
        for (std::uint32_t i = 0; i < kStressItems / 4;) {
            Packet p;
            p.seq = i;
            std::memset(p.payload, static_cast<int>(i & 0xFF), sizeof p.payload);
            p.check = ~i;
            if (q.push(p)) { ++i; continue; }
            if (stop.load(std::memory_order_relaxed) || Clock::now() > deadline) return;
        }
    });

    std::uint32_t expected = 0;
    bool torn = false;
    while (expected < kStressItems / 4) {
        Packet p;
        if (q.pop(p)) {
            bool payload_ok = true;
            for (auto b : p.payload) payload_ok &= (b == static_cast<std::uint8_t>(p.seq & 0xFF));
            if (p.seq != expected || p.check != ~p.seq || !payload_ok) { torn = true; break; }
            ++expected;
            continue;
        }
        if (Clock::now() > deadline) break;
    }
    stop = true;
    producer.join();
    CHECK(!torn);
    if (expected < kStressItems / 4)
        std::printf("    timed out after %u/%u items\n", expected, kStressItems / 4);
    CHECK_EQ(expected, kStressItems / 4);
}

// ---------------------------------------------------------------------------
// Part 2
// ---------------------------------------------------------------------------
#ifdef SPSC_PART2

TEST(p2_uses_every_slot) {
    CHECK_EQ((SpscQueue<int, 8>::capacity()), 8u);
    CHECK_EQ((SpscQueue<int, 16, std::uint8_t>::capacity()), 16u);
    SpscQueue<int, 4> q;
    for (int i = 0; i < 4; ++i) CHECK(q.push(i));
    CHECK(is_full(q));
    CHECK(!q.push(4));
}

TEST(p2_bulk_basic) {
    SpscQueue<int, 8> q;
    int in[10];
    for (int i = 0; i < 10; ++i) in[i] = i;

    CHECK_EQ(q.push_n(in, 0), 0u);
    CHECK_EQ(q.push_n(in, 5), 5u);
    CHECK_EQ(q.push_n(in + 5, 5), 3u);   // only 3 slots left
    CHECK(is_full(q));
    CHECK_EQ(q.push_n(in, 1), 0u);

    int out[10] = {};
    CHECK_EQ(q.pop_n(out, 0), 0u);
    CHECK_EQ(q.pop_n(out, 3), 3u);
    for (int i = 0; i < 3; ++i) CHECK_EQ(out[i], i);
    CHECK_EQ(q.pop_n(out, 10), 5u);      // only 5 left
    for (int i = 0; i < 5; ++i) CHECK_EQ(out[i], i + 3);
    CHECK(is_empty(q));
    CHECK_EQ(q.pop_n(out, 1), 0u);
}

TEST(p2_bulk_across_wrap) {
    // Move the read/write position to the middle, then do bulk ops that must
    // split into two copies (end of buffer + start of buffer).
    SpscQueue<std::uint8_t, 8, std::uint8_t> q;
    std::uint8_t next_in = 0, next_out = 0;
    std::mt19937 rng(1234);
    for (int iter = 0; iter < 5000; ++iter) {
        std::uint8_t buf[12];
        std::size_t want = rng() % 12;
        for (std::size_t i = 0; i < want; ++i) buf[i] = static_cast<std::uint8_t>(next_in + i);
        std::size_t free_before = q.capacity() - q.size();
        std::size_t wrote = q.push_n(buf, want);
        CHECK_EQ(wrote, want < free_before ? want : free_before);
        next_in = static_cast<std::uint8_t>(next_in + wrote);

        want = rng() % 12;
        std::size_t used_before = q.size();
        std::size_t got = q.pop_n(buf, want);
        CHECK_EQ(got, want < used_before ? want : used_before);
        for (std::size_t i = 0; i < got; ++i) {
            CHECK_EQ(buf[i], next_out);
            ++next_out;
        }
    }
}

TEST(p2_bulk_interop_with_single) {
    SpscQueue<int, 8> q;
    int a[3] = {1, 2, 3};
    CHECK(q.push(0));
    CHECK_EQ(q.push_n(a, 3), 3u);
    CHECK(q.push(4));
    int out[5];
    CHECK_EQ(q.pop_n(out, 2), 2u);
    int x;
    CHECK(q.pop(x));
    CHECK_EQ(x, 2);
    CHECK_EQ(q.pop_n(out + 2, 5), 2u);
    CHECK_EQ(out[0], 0);
    CHECK_EQ(out[1], 1);
    CHECK_EQ(out[2], 3);
    CHECK_EQ(out[3], 4);
}

TEST(p2_stress_bulk) {
    static SpscQueue<std::uint32_t, 64, std::uint8_t> q;
    const auto deadline = Clock::now() + kStressTimeout;
    std::atomic<bool> stop{false};

    std::thread producer([&] {
        std::mt19937 rng(42);
        std::uint32_t chunk[40];
        std::uint32_t next = 0;
        while (next < kStressItems) {
            std::size_t n = 1 + rng() % 40;
            if (n > kStressItems - next) n = kStressItems - next;
            for (std::size_t i = 0; i < n; ++i) chunk[i] = next + static_cast<std::uint32_t>(i);
            std::size_t w = q.push_n(chunk, n);
            next += static_cast<std::uint32_t>(w);
            if (w == 0 && (stop.load(std::memory_order_relaxed) || Clock::now() > deadline)) return;
        }
    });

    std::mt19937 rng(7);
    std::uint32_t chunk[40];
    std::uint32_t expected = 0;
    bool order_error = false;
    while (expected < kStressItems && !order_error) {
        std::size_t r = q.pop_n(chunk, 1 + rng() % 40);
        for (std::size_t i = 0; i < r; ++i) {
            if (chunk[i] != expected) { order_error = true; break; }
            ++expected;
        }
        if (r == 0 && Clock::now() > deadline) break;
    }
    stop = true;
    producer.join();
    CHECK(!order_error);
    CHECK_EQ(expected, kStressItems);
}

#endif  // SPSC_PART2

// ---------------------------------------------------------------------------

int main() {
    int passed = 0, failed = 0;
    for (auto& tc : registry()) {
        g_failures_in_test = 0;
        std::printf("[ RUN  ] %s\n", tc.name);
        std::fflush(stdout);
        auto t0 = Clock::now();
        tc.fn();
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count();
        if (g_failures_in_test == 0) {
            std::printf("[ PASS ] %-32s (%lld ms)\n", tc.name, static_cast<long long>(ms));
            ++passed;
        } else {
            std::printf("[ FAIL ] %-32s (%lld ms)\n", tc.name, static_cast<long long>(ms));
            ++failed;
        }
    }
    std::printf("\n%d passed, %d failed\n", passed, failed);
    return failed == 0 ? 0 : 1;
}
