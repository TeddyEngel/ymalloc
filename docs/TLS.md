# Thread-local storage choice

Measured with the `tls_bench` microbenchmark on 2026-12-31. This records the
machine, the three medians, and the read path ymalloc uses for its per-thread
heap pointer.

## Machine

- Apple M5 Ultra, arm64
- macOS 27.0.1
- Apple clang 21, built with `-O3`

## What was measured

`benchmarks/tls_bench.c` reads one thread-local value 100,000,000 times per
repetition and reports the median over 5 repetitions. Every loop carries a
compiler memory barrier so no method's read is hoisted, and the repetitions
alternate between the three methods so frequency drift cannot favour one. The
three read paths are:

| Method | median ns per read |
|---|---|
| `_Thread_local` (C11 keyword) | 0.229 |
| `pthread_getspecific(key)` | 0.571 |
| `ym_thread_slot_get()` (direct TSD read) | 0.248 |

`_Thread_local` and the direct read held within 0.001 ns across runs.
`pthread_getspecific` moved between 0.536 and 0.585 ns.

## Decision

ymalloc stores the per-thread heap pointer in a `pthread_key_t` created once
with `pthread_key_create`. Reads use a direct TSD array read on Apple arm64
and `pthread_getspecific` everywhere else. Writes always go through
`pthread_setspecific`, so libpthread's destructor bookkeeping stays correct.

The direct read is within about 8% of native `_Thread_local` (0.248 against
0.229 ns) and about 2.3x faster than `pthread_getspecific` (0.571 ns), while
staying safe inside a malloc replacement. On Apple arm64 the read is
`mrs x, tpidrro_el0`, mask the low 3 bits, then index the slot as
`((void**)base)[key]`. Direct mode turns on only after a sentinel round-trip
confirms the direct read returns a value just written through
`pthread_setspecific`.

`_Thread_local` is the fastest method but is excluded on macOS. A `__thread`
variable in a dylib compiles to a call to `__tlv_get_addr`, which can call
`malloc` on first access per thread. Inside a malloc replacement that is
unbounded recursion, not just slow. The pthread key path reserves a real key
and never touches that machinery.

On non-Apple targets `ym_thread_slot_direct` is 0 and every read falls back to
`pthread_getspecific`. A Linux initial-exec `__thread` path can replace the
fallback later; it is not part of this session.