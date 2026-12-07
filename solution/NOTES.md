# Reference notes: read only after attempting the exercise

## The design in one breath

Two indices, each **owned by exactly one side**: the producer writes `write_`, and the consumer
writes `read_`. Each side reads its own index `relaxed`, reads the other side's index `acquire`,
touches the slot, and then stores its own index `release`. Because no location has two
writers, no RMW is needed. That's why SPSC is the one lock-free queue that works on a
Cortex-M0.

```
producer:  w = write_(relaxed); r = read_(acquire); full? ; buf[w&M] = x; write_ = w+1 (release)
consumer:  r = read_(relaxed);  w = write_(acquire); empty?; x = buf[r&M]; read_  = r+1 (release)
```

The two acquire/release pairs give two separate guarantees:
* `write_` release → acquire: the consumer **sees the data** that was written into the slot.
* `read_` release → acquire: the producer **doesn't overwrite** a slot the consumer is still reading.
  People often forget this second pair. Mutant 3 below shows what breaks.

## Full vs empty: the two standard answers

| | wasted slot (`capacity = N-1`) | free-running indices (`capacity = N`) |
|---|---|---|
| stored index | already masked, `0..N-1` | raw counter, wraps at 2^bits |
| empty | `w == r` | `w - r == 0` |
| full | `(w+1) & M == r` | `w - r == N` |
| constraint | N power of 2 (or use `%`/compare) | N power of 2 **and** N ≤ 2^(bits-1) |
| gotcha | loses one slot | integer promotion: with `uint8_t`, `w - r` is an `int`. Cast back to `Index` |

A third option, a separate `count` field, needs RMW from both sides (`fetch_add`/`fetch_sub`),
so it's **not** SPSC-friendly on M0. Say that if it comes up.

## Bugs the tests are built to catch (all verified against mutants)

1. **Relaxed publish** (`write_.store(..., relaxed)`): TSan reports a data race on the slot, and on
   ARM the consumer can read stale data.
2. **No cast in `w - r`** with `Index = uint8_t`: `wraparound_index_type_uint8` and
   `stress_sequence_uint8_index` fail.
3. **Consumer stores `read_` before copying the slot out**: TSan reports a race. The producer
   can overwrite the slot mid-copy.

## Discussion answers (short versions)

**1. Why not `volatile`?** `volatile` makes the compiler perform every access, in program order
*relative to other volatile accesses*. It says nothing about ordering relative to **non-volatile**
accesses (the buffer slot!), gives no atomicity guarantee, emits no barriers, and a data race on a
volatile is still UB in C/C++. Still use it for **memory-mapped registers** (`UART->DR`) and,
in legacy code, for flags shared with ISRs on single-core parts. Even there, an
`std::atomic`/`atomic_signal_fence` is the correct tool.

**2. Single-core M4, ISR vs main loop.** There is no other observer with a different view of
memory, so the hardware needs no barrier for acquire/release *between an ISR and thread code on
the same core*. What you need is to stop the **compiler** from reordering the slot write past the
index store. `std::atomic_signal_fence(std::memory_order_release)` does exactly that (compiler barrier only,
no instruction). With `std::atomic` and acquire/release, GCC/Clang for ARMv7-M still emit `DMB`
(they're conservative because they don't know the code is single-core). That's correct, it just
costs a few cycles. Aligned 32-bit loads and stores are single-copy atomic on Cortex-M, so
`atomic<uint32_t>` load/store compile to plain `LDR`/`STR` (+ `DMB`).

**3. Two producers.** Both read `w = 5`, both write `buf[5]`, and both store `write_ = 6`. One item
is lost and the other may be torn. Fixes, cheapest first in firmware: (a) give each producer its
own SPSC queue and have the consumer poll both; (b) make the push a short critical section
(disable IRQs / `PRIMASK`, or `BASEPRI` to mask only the relevant priorities); (c) on M3+ use
`LDREX/STREX` CAS to reserve a slot (an MPSC design with per-slot sequence numbers, Vyukov-style).
That gets complicated fast.

**4. Power of two.** It lets `idx & (N-1)` replace `idx % N` (a divide is slow, and M0 has no
hardware divider at all). With free-running indices it is also **required for correctness**,
because the counter wraps at 2^bits, and that boundary must be a multiple of N, otherwise the slot
sequence jumps at wrap. For a 100-entry queue, either round up to 128 or use masked indices
with `if (++i == N) i = 0;` (a compare is cheap, a divide isn't) plus a wasted slot.

**5. DMA producer on a cached part (M7).** DMA writes go to RAM and bypass the D-cache, so the CPU
may read **stale cached lines**. You have to invalidate the cache over the received region before
reading (`SCB_InvalidateDCache_by_Addr`), align buffers to 32-byte cache lines so an invalidate doesn't
destroy neighboring data, or put the buffer in a non-cacheable MPU region / DTCM. The DMA's
"write index" is usually the hardware counter (`NDTR`), read via a register, so it needs a `DSB`
before you trust the data. For CPU→DMA (TX) you **clean** the cache before starting the transfer.

**6. Full-queue policy.** In an ISR you can **drop newest and count it** (`rx_overflow++`), or
assert in debug builds. **Blocking is never OK** in an ISR. "Overwrite oldest" means the *producer*
advances `read_`, so `read_` now has two writers, which breaks the single-writer rule.
You need an RMW/CAS on `read_` by both sides or a critical section. That's why lossy logging
buffers are usually designed differently (e.g. sequence-numbered slots).

**7. `size()` > capacity?** With free-running indices, yes, transiently: if you load `write_` first
and `read_` second you can get `r > w` and a huge unsigned result. If you load `read_` first, a
fast producer can still make `w - r_stale > N`. So load `read_` first and clamp to `Capacity`.
In any case, `size()` is only a **snapshot** and must never be used to decide whether a subsequent
`push`/`pop` will succeed. Use their return values instead.

**8. Testing on target.** Use a stress test with a timer interrupt firing at a high rate pushing a
sequence counter while the main loop verifies it. Vary the interrupt rate to sweep interleavings.
Keep overflow/underflow counters in a debug struct you can inspect via SWD. Watch the index
variables with DWT watchpoints. Build with `-O0` and `-O3` (reordering bugs often only appear
when optimized). Use static analysis (cppcheck/clang-tidy) and review the disassembly for the `DMB`s.
On host, run the same code under TSan (as in this repo).

**2c. Dual-core M7.** Put `write_`, `read_`, and the buffer on **separate cache lines**
(`alignas(32)` on M7) to avoid false sharing. With caches and two cores, acquire/release now
compile to real `DMB`s that matter. You also need the shared buffer to be **coherent**. Many
dual-core MCUs (e.g. STM32H7 M7+M4) are *not* cache-coherent between cores, so the shared queue
goes in a non-cacheable region (MPU) or you do explicit clean/invalidate. Also consider caching
the *other* side's index locally (re-read `read_` only when the queue *looks* full). That cuts
cross-core traffic and is a common follow-up optimization.
