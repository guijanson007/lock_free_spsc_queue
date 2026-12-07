# Interview exercise: lock-free SPSC ring buffer

> **Format:** live coding, about 45 minutes, followed by about 15 minutes of discussion.
> **Language:** C++20 (a C11 `<stdatomic.h>` version is fine if you prefer; see the end).
> **You may:** look up `std::atomic` / `std::memory_order` on cppreference.
> **You may not:** look in `solution/` (that's for afterwards).

---

## Scenario

You're working on the firmware for a printer's control board. A UART is
connected to a co-processor, and every received byte triggers an **RX interrupt**.
The ISR has to get the byte out of the peripheral's data register quickly and
return. The actual protocol parsing happens later, in the **main loop**.

```
   UART RX IRQ (producer)                main loop (consumer)
   ───────────────────────               ─────────────────────
   byte = UART->DR;                      while (q.pop(b))
   if (!q.push(byte))                        parser_feed(b);
       stats.rx_overflow++;
```

You need the queue between them. Constraints:

* The ISR **must not block**, so no mutexes and no spinning on the producer side.
  The main loop must not disable interrupts to read the queue either.
* There is **exactly one producer and exactly one consumer**.
* There is **no heap**. The queue is a statically allocated global.
* Part of the fleet runs on a **Cortex-M0+**, which has no `LDREX/STREX`.
  That means atomic read-modify-write operations (`fetch_add`,
  `compare_exchange_*`, `exchange`) either pull in a libatomic helper that
  disables interrupts, or don't link at all. **Use only atomic `load` and `store`.**
* The same code is also unit-tested on a multicore host with real threads
  (that's what `tests/` does), so it has to be correct under the C++ memory model,
  not just "correct on a single core."

## Task (Part 1)

Implement `SpscQueue` in `spsc_queue.hpp`. The public API is already declared;
**you design the private state.**

```cpp
template <typename T, std::size_t Capacity, typename Index = std::uint32_t>
class SpscQueue {
public:
    bool push(const T& item);        // producer only. false if full (item dropped)
    bool pop(T& out);                // consumer only. false if empty (out untouched)

    bool empty() const;              // optional snapshot (tests fall back to size())
    bool full() const;               // optional snapshot (tests fall back to size())
    std::size_t size() const;        // snapshot, callable from either side
    static constexpr std::size_t capacity();  // max number of items storable
};
```

Hard requirements:

1. `Capacity` must be a power of two (≥ 2). Enforce it at **compile time**.
2. `T` must be trivially copyable. Enforce it at compile time.
3. `push`/`pop` are **O(1), wait-free, never block**, and use only atomic load/store.
4. Indices are of type `Index` (default `uint32_t`), and they must be lock-free on the
   target. Enforce that at compile time too.
5. No heap, no exceptions, no `<mutex>`, no `volatile` used as a synchronization
   mechanism, no third-party libraries (`boost::lockfree`, etc).
6. The tests in Part 1 accept a design that wastes one slot (`capacity() == Capacity - 1`)
   **or** one that uses all slots (`capacity() == Capacity`). Pick one and be ready
   to defend it.

Things the interviewer will be watching for:

* Which `memory_order` you use on each load and store, and **why**.
  ("`seq_cst` everywhere" works, but expect to be asked what you'd relax.)
* How you tell **full** from **empty**.
* What happens when your indices **wrap around** their integer type. The tests
  instantiate the queue with `Index = uint8_t` precisely to make this happen quickly.
* Who owns (writes) each piece of shared state.

## Getting started

```bash
make            # build and run Part 1 tests against YOUR spsc_queue.hpp
make part2      # also run the Part 2 tests
make tsan       # Part 1 + Part 2 under ThreadSanitizer (clang++)
make asan       # Part 1 + Part 2 under AddressSanitizer + UBSan
make clean
```

As shipped, the stub compiles and **fails** (the stress tests time out after a few
seconds instead of hanging). Your goal is all green on `make`, `make part2`, and
`make tsan`.

Suggested time budget:

| min   | what                                                           |
|-------|----------------------------------------------------------------|
| 0–5   | Ask clarifying questions; sketch the data layout on paper      |
| 5–25  | Part 1: `push`/`pop`/`empty`/`full`/`size` + compile-time checks |
| 25–30 | Run tests, fix, explain your memory orders out loud            |
| 30–45 | Part 2 (as far as you get)                                     |
| 45–60 | Discussion questions                                           |

## Part 2 (follow-ups, in the order an interviewer would likely ask)

Compile with `make part2` (defines `SPSC_PART2`) to enable these tests.

**2a. Use every slot.** If you wasted a slot in Part 1, change the design so that
`capacity() == Capacity`, still using only atomic loads/stores. Make sure it
still works when `Index` wraps (e.g. `Index = uint8_t`, `Capacity = 16`). What
constraint relating `Capacity` and `Index` must hold now? Enforce it with a `static_assert`.

**2b. Bulk operations.** The consumer wants to drain the queue in chunks, and a
DMA-driven producer wants to publish many bytes at once. Add:

```cpp
std::size_t push_n(const T* src, std::size_t n);  // producer only. returns number actually written (0..n)
std::size_t pop_n(T* dst, std::size_t n);         // consumer only. returns number actually read (0..n)
```

Each call must publish (or release) all of its items with **one** index store,
not one per item. Handle the case where the copy wraps past the end of the buffer.

**2c. (verbal or code)** The board gets a dual-core Cortex-M7 with a data cache,
and the producer and consumer now run on different cores. What would you change
in the layout of the struct, and why?

## Discussion questions

Be ready to answer these without code:

1. Why isn't `volatile` enough to make this queue correct? What *does* `volatile`
   guarantee, and when would you still use it in firmware?
2. On a single-core Cortex-M4, where the "threads" are an ISR and the main loop,
   which of your `memory_order`s actually turn into instructions (e.g. `DMB`), and
   which only constrain the compiler? What is `std::atomic_signal_fence` for?
3. Why does this design break with **two producers**? Describe the exact interleaving
   that loses data. What's the cheapest fix if a second ISR also needs to push?
4. Why does the power-of-two requirement matter? What would you do if the hardware
   team insisted on a 100-entry queue?
5. Suppose the producer is a **DMA engine** writing into the buffer instead of a CPU ISR.
   What new problems appear on a part with a data cache?
6. `push` returns `false` when the queue is full. List the alternatives for a full queue
   (drop newest, overwrite oldest, block, assert) and say which is acceptable inside an ISR.
   Why is "overwrite oldest" hard to do correctly in an SPSC design?
7. Your `size()` is called from the consumer while the producer is running. Can it
   ever return something larger than `capacity()`? How did you handle that?
8. How would you test this on the real target, where you can't run TSan?

## C11 variant

If the interviewer says "do it in C," the same design maps to `<stdatomic.h>`:
`atomic_uint_fast32_t`, `atomic_load_explicit(&x, memory_order_acquire)`,
`atomic_store_explicit(&x, v, memory_order_release)`, and a macro or `static_assert`
for the power-of-two check. Try writing it after the C++ version as extra practice.
