# ymalloc plan

Status: AGREED (v3). Decisions are in section 10. Sessions 0 to 3 are done; session 4 is in progress. The implementation spec is `docs/DESIGN.md`.

## 1. Goal

ymalloc is a thread-safe, general-purpose `malloc` replacement built from the MIT-licensed Bonwick slab allocator in `SlabAllocator`. It keeps the fixed-size object cache API (with constructors and destructors) and adds:

- thread-owned slabs with a sharded free list per slab, so the fast path takes no locks and no atomics
- per-thread remote-free magazines that batch cross-thread frees and hand them back with one lock-free push per batch
- a size-class layer for variable sizes, where each class has its own slow-path strategy (section 2.9)
- a medium-object path and a large-object path
- a trace recorder, a trace replayer, and an optimizer that uses dynamic programming to choose size classes and picks a strategy for each class
- a drop-in mode that replaces the system allocator for unmodified programs

### What "beats libc malloc in every case" means

No allocator wins every workload; mimalloc, jemalloc and tcmalloc each lose some benchmarks to the system allocator. So we define "every case" as a fixed benchmark matrix (section 7) and a hard bar per row. A row passes when ymalloc's median is at least as fast as the system allocator (within run-to-run noise, 3 %), and the overall goal is a clear win on most rows. Peak RSS gets the same treatment. If a row fails we either fix it or document why, and you decide whether that is acceptable.

### Reference machine

- Apple M5 Ultra, 30 cores (10 performance, 20 efficiency), 96 GiB, macOS 27.0.1, Apple clang 21
- Page size is **16 KiB**, not 4 KiB. The slab code and tests hardcode 4096 in places; that has to go.
- The system allocator here is Apple's libmalloc (nano zone for small sizes, magazine zone above), not glibc. glibc comparisons run in an arm64 Linux Docker container.
- Mixed P and E cores make benchmarks noisy. The harness asks for P-cores where it can (`QOS_CLASS_USER_INTERACTIVE`), runs at least 10 repetitions and reports median and p95.

## 2. Architecture

### 2.0 Why this design and not classic magazines

You asked which arrangement is the most efficient. I compared three:

| | Bonwick magazines + depot | mimalloc-style thread-owned slabs | Chosen hybrid |
|---|---|---|---|
| Local malloc/free | array pop/push, ~same cost | free-list pop/push, ~same cost | free-list pop/push |
| Locality | objects scatter across threads and slabs | frees go back to their own slab, slabs stay dense | same as mimalloc |
| Locks | depot lock once per magazine, also for purely local free-heavy phases | none for local work | none for local work |
| Cross-thread free | cheap, objects just move to the freeing thread | one CAS per object onto the owner slab, contended if many threads free into one slab | one CAS per batch of objects |
| Memory held per thread | up to 2 magazines x classes x threads, stranded | only partly used slabs | partly used slabs + bounded remote batches |
| Returning memory to the OS | hard, free objects sit in magazines | easy, an empty slab is really empty | easy |

Bonwick magazines win only on cross-thread frees, and they pay for it with scattered objects, a lock on local free-heavy phases and memory that is hard to give back. The thread-owned design matches or beats them everywhere else but pays an atomic per cross-thread free. The hybrid keeps mimalloc's local path and applies the magazine idea where it helps: a thread collects objects it frees on behalf of other threads in small per-destination magazines and hands a whole magazine back with one CAS (snmalloc does something similar with message queues). There is no depot; its balancing job is done by the remote-free lists and by heap adoption when threads exit.

The classic magazine/depot layer comes back as strategy C in section 2.9, used only by the classes where it wins.

### 2.1 Layers

```
             malloc / free / realloc / ym_cache_alloc / ym_cache_free
                                 |
  size -> class (lookup table) --+-- pointer -> segment (mask) -> slab metadata -> owner, class
                                 |
  [1] Thread heap      per-thread table: class -> current slab; slab free lists
                       no locks, no atomics on the fast path
                                 |  (free from a non-owner thread)
  [2] Remote magazines per-thread, a few open batches keyed by destination slab;
                       full batch -> one CAS onto the slab's remote-free list
                                 |  (slab free list empty)
  [3] Slab layer       collect remote frees (one atomic exchange), else next slab of the class,
                       else carve a new slab from one of the heap's segments
                                 |
  [4] Segment layer    4 MiB-aligned segments reserved from the OS, global segment map,
                       medium objects as runs of pages inside a segment
                                 |
  [5] Large path       > 1 MiB (tunable): direct mmap, cached free spans, in-place realloc
                                 |
  [6] OS layer         mmap / munmap / madvise, page size, locks, TLS, atomics
```

### 2.2 Fast path

`malloc(size)` for a small size:

1. Read the thread heap pointer (TLS, see 2.7).
2. For sizes up to 1 KiB, `slab = heap->direct[(size + 7) >> 3]` gives the current slab of the right class in one load. Above 1 KiB, compute the class with `clz`, then `heap->current[class]`.
3. `block = slab->free; if (block == NULL) goto slow; slab->free = block->next; slab->used++; return block;`

Target: under 20 instructions, no atomics, branches predictable in steady state.

`free(pointer)`:

1. `segment = pointer & ~(SEGMENT_SIZE - 1)`, `slab = &segment->slabs[(pointer - segment) >> segment->slab_shift]`.
2. If `slab->owner == heap`, push onto `slab->local_free` and decrement `slab->used`. Done.
3. Otherwise, add to the remote magazine for that slab (2.3).

A separate `local_free` list (merged into `free` on the slow path) keeps the "slab became empty" and "slab became partly free" bookkeeping off the fast path, as mimalloc does.

### 2.3 Slabs and remote frees (sessions 1 and 2)

- A slab is a run of OS pages inside a segment (64 KiB for small classes, larger for bigger classes), holding objects of one class. Slab metadata lives in the segment header, so object memory stays aligned and a pointer lookup is one mask and one shift.
- Free-list links live in the free objects themselves, which drops the `bufctl` array and the `int` per object the current slab code pays. New slabs are carved lazily (bump pointer) so we never touch memory before it is used.
- Each slab has an owner heap. Only the owner pops from `free` and `local_free`.
- Remote magazines: each thread keeps a few open batches (start with 8, tune by benchmark), keyed by destination slab. A non-owner free links the object into the matching batch. When a batch reaches its limit, is evicted, or the thread enters any slow path or exits, the whole chain is pushed onto the slab's `remote_free` list with one CAS.
- `remote_free` is a multi-producer, single-consumer stack. The owner takes the entire list with one atomic exchange, so it never pops single nodes and ABA cannot happen.
- The owner collects `remote_free` when `free` and `local_free` are empty, before moving to another slab.
- `used` counts objects that are allocated or sitting in someone's remote batch, so a slab cannot be released while frees to it are still in flight.
- When a thread exits it flushes its remote batches and its heap goes to a pool; the next new thread adopts the heap as a whole. Remote frees keep landing on its slabs meanwhile.
- Fixed-size caches (`ym_cache_create`) get their own slabs per thread through the same machinery. Objects keep their constructed state across free and reuse; the constructor runs when a slab is carved and the destructor when a slab is released.

### 2.4 Size classes (session 2)

- Small: 8 B up to 32 KiB, four classes per power of two (worst-case internal waste 12.5 %, about 48 classes). Sizes up to 1 KiB resolve with a table lookup; larger with `clz`.
- Medium: 32 KiB up to 1 MiB, served as page runs from segments, still per thread.
- Large: above 1 MiB, see 2.5.
- The class table is a generated header (`ym_size_classes.h`). The default table is hand-tuned; the DP optimizer (section 5) can emit a replacement. The table is fixed at build time so the fast path compiles to constants.
- Every returned pointer is aligned to at least 16 B (`max_align_t` on arm64 and x86-64). `posix_memalign`, `aligned_alloc` and `memalign` pick a class whose natural alignment covers the request, or fall back to an over-allocate path.

### 2.5 Large objects (session 2)

- Direct `mmap`, rounded to the page size, with a small header page or a side table (decided in session 2 after measuring).
- A global cache of recently freed large spans, bucketed by size, so repeated large malloc/free does not pay two system calls each time. Spans older than a decay interval are released.
- `realloc` grows in place when the following virtual range is free; on Linux use `mremap`; on macOS use `mach_vm_remap` or copy, whichever measures faster for the size.

### 2.6 Segment map and foreign pointers

The drop-in mode will see `free` and `realloc` calls on pointers that libSystem allocated before ymalloc installed itself. We need a fast "is this ours?" test:

- All small and medium memory lives in 4 MiB-aligned segments. A two-level bitmap over the 47-bit user address space marks which segments are ours (about 4 MiB of address space reserved lazily, almost none of it touched).
- Large allocations are registered in a lock-free hash keyed by address.
- Anything not ours is forwarded to the original zone (`malloc_zone_from_ptr` on macOS) or the original glibc `free` on Linux.

### 2.7 Thread-local heap access

On macOS, `__thread` variables go through `tlv_get_addr`, which costs a function call. libmalloc itself reads a reserved TSD slot directly. Session 1 starts with a microbenchmark comparing `__thread`, `pthread_getspecific`, and a direct TSD slot read, then picks the fastest one that is safe to use. On Linux, `__thread` with the initial-exec model is the baseline.

### 2.8 Returning memory to the OS (session 4)

- Empty slabs go back to the segment; fully empty segments are decommitted with `madvise(MADV_FREE_REUSABLE)` on macOS (so RSS accounting drops) and `MADV_DONTNEED` or `MADV_FREE` on Linux.
- Purging is lazy with a decay timer, so a workload that frees and reallocates does not page-fault every cycle.
- `ym_cache_reap` keeps its meaning: run destructors and release empty slabs of one cache.

### 2.9 Per-class strategies (sessions 1 to 3)

Every class shares one fast path: allocation pops from the class's free list, and free does the owner check. What differs per class is the slow path.

| Strategy | Ownership | Cross-thread free | Good for |
|---|---|---|---|
| A (default) | thread-owned slabs | batched remote magazines, one CAS per batch | hot small classes |
| B | shared slabs behind a per-class lock, small per-thread cache | push into the shared slab under the lock | rare or large classes (8 to 32 KiB), cuts RSS with many threads |
| C | thread magazines over a per-class depot (Bonwick and Adams) | object moves to the freeing thread's magazine | classes dominated by producer/consumer traffic |

Slab size, refill batch size and memory-return decay are also set per class.

Rules:

- The strategy is one byte in the slab metadata. `free` reads it from the cache line it already loads for the owner check, so the cost is one predictable branch. Allocation never dispatches.
- A pointer is always routed by its slab's strategy, never by the strategy the freeing thread happens to be using.
- The strategy of each class is a constant in the generated `ym_size_classes.h`, next to the class sizes. Session 3's optimizer chooses it from trace statistics (section 5).
- Runtime switching based on per-class counters is a possible later step, only if the static version shows real gains.
- A strategy that never wins a benchmark row is deleted.
- Outcome (session 3): B and C were built in session 2 and both lost. On the replays they were suggested for, B made the webserver trace 25 to 37 % slower with twice the peak RSS, and C made the producer/consumer trace 4.5x slower with about twice the RSS. Their batches go through one lock per strategy pool, while A's batched remote frees already give the magazine benefit without a lock. Both were deleted; the strategy byte stays for large regions and any future strategy.
- Each strategy passes the full stress and TSan suite alone and mixed with the others, including a dedicated test that frees objects of a C class from a thread that owns slabs of an A class.

## 3. Drop-in replacement (session 4)

- macOS: build `libymalloc.dylib`. Install ymalloc as the default malloc zone at load time (a `malloc_zone_t` with all callbacks, including `size`, `introspect`, `pressure_relief` and the batch calls), and also interpose `malloc`, `free`, `calloc`, `realloc`, `posix_memalign` etc. through `__DATA,__interpose` for speed. Use with `DYLD_INSERT_LIBRARIES`. System Integrity Protection strips that variable for binaries in `/usr/bin` and other protected paths, so real-program tests use Homebrew-built binaries.
- Linux: build `libymalloc.so` and use `LD_PRELOAD`. Override `malloc`, `free`, `calloc`, `realloc`, `memalign`, `posix_memalign`, `aligned_alloc`, `valloc`, `pvalloc`, `malloc_usable_size`, and handle `fork` (`pthread_atfork` to take and release every lock).
- Both: ymalloc must never call anything that allocates (no `printf`, no `pthread_key_create` before the bootstrap heap exists, no `dlsym` on the hot path).

## 4. Public API

```c
/* Variable-size allocation, also exported under the standard names in drop-in mode */
void* ym_malloc(size_t size);
void* ym_calloc(size_t count, size_t size);
void* ym_realloc(void* pointer, size_t size);
void  ym_free(void* pointer);
int   ym_posix_memalign(void** result, size_t alignment, size_t size);
void* ym_aligned_alloc(size_t alignment, size_t size);
size_t ym_usable_size(const void* pointer);

/* Fixed-size object caches (the slab allocator's API, now thread-safe) */
ym_cache_t* ym_cache_create(const char* name, size_t object_size, size_t align,
                            void (*constructor)(void*, size_t), void (*destructor)(void*, size_t));
void  ym_cache_destroy(ym_cache_t* cache);
void* ym_cache_alloc(ym_cache_t* cache);
void  ym_cache_free(ym_cache_t* cache, void* object);
void  ym_cache_reap(ym_cache_t* cache);
```

`page_size` disappears from `ym_cache_create`; the OS layer knows it.

## 5. Trace recorder, replayer and DP optimizer (session 3)

- Recorder: built with `-DYM_TRACE=ON`. Each thread appends fixed-size binary records (`operation, pointer, size, thread id, timestamp`) to a thread-local buffer that is flushed to a file with `write(2)`. No allocation inside the recorder.
- Replayer: `ym_replay trace.bin --allocator=system|ymalloc` replays a trace with the original thread structure, measuring time and peak RSS. The same trace then drives benchmarks, fragmentation analysis and the optimizer.
- Optimizer: input is a size histogram from one or more traces, plus `K` (number of classes) and the slab size. Dynamic programming over sorted distinct sizes chooses class boundaries to minimize

  `internal waste (rounding each request up to its class) + slab tail waste (slab_size mod class_size, weighted by slabs needed)`

  in `O(K * N^2)` time, where `N` is the number of distinct sizes (bucketed to 8 B granularity if `N` is too large). Output is a generated `ym_size_classes.h`.
- Strategy choice: the recorder also gives per-class request rate, cross-thread free ratio and object lifetimes. The optimizer picks strategy A, B or C for each class from those numbers, then checks the choice by replaying the trace with each candidate.
- Evaluation: on at least three synthetic traces (uniform, bimodal, "web server" mix with many small strings and some large buffers), report total waste for power-of-two classes, the default ymalloc classes, and DP classes. Success means the DP classes beat power-of-two on all three.

## 6. Testing

- Unit tests: Unity (already vendored), one test file per module, TDD for every task.
- Thread stress tests: N threads doing random malloc/free/realloc with random cross-thread handoff through queues, plus producer/consumer and "all threads free into one" patterns. Each object carries a pattern (thread id, sequence) that is checked on free to catch corruption.
- Sanitizers: a ThreadSanitizer build and an UndefinedBehaviorSanitizer build run the full test and stress suite. AddressSanitizer cannot wrap a malloc replacement, so a debug build (`YM_DEBUG`) adds canaries, poisoning of freed memory and double-free detection instead.
- Drop-in tests: run real programs under the preloaded library (Homebrew `python3` test subset, `sqlite3` speedtest, `git` on a large repo, a clang build of ymalloc itself) and compare output with the system allocator.
- Linux: the same suite in an arm64 Linux Docker container against glibc.

## 7. Benchmark matrix

Every row runs with the system allocator and ymalloc. mimalloc and jemalloc (pinned versions) appear as reference columns only; the pass bar is against the system allocator.

| # | Benchmark | What it stresses |
|---|-----------|------------------|
| 1 | Single-thread alloc, free, alloc/free cycle, 8 B to 32 KiB | fast path latency (ported from the slab benchmark) |
| 2 | Fixed-size cache vs malloc, same sizes | the cache fast path stays at least as fast as today |
| 3 | Random sizes 8 B to 1 KiB, LIFO and random free order | class lookup, locality |
| 4 | Thread scaling 1, 2, 4, 8, 10, 16, 30 threads, thread-local alloc/free | contention, false sharing |
| 5 | Producer/consumer cross-thread frees | remote magazines and remote-free lists |
| 6 | larson-style server simulation | long-lived objects freed by other threads |
| 7 | cache-scratch and cache-thrash | false sharing between threads |
| 8 | realloc growth patterns (string builders, vectors) | realloc, in-place growth |
| 9 | Large objects 1 MiB to 256 MiB | large path, span cache |
| 10 | mimalloc-bench subset (pinned commit): xmalloc-test, sh6bench, mstress, rptest, alloc-test, glibc-simple | external, well-known workloads |
| 11 | Trace replays from section 5 | real-world-like mixes |
| 12 | Peak and steady RSS for rows 4 to 11 | memory efficiency |

The harness writes CSV, a markdown report and gnuplot charts, like the slab benchmark does today. It gets built in session 0 so every later change is measured against a baseline, and a regression of more than 5 % on any row blocks the change.

## 8. Sessions

Each session is a list of small tasks. Every task is handed to the local Qwen agent with exact files, a failing test to write first, the expected result and a list of things not to touch. I review every diff, run the checks (or have Qwen run them with exact commands), and commit only after review. One commit per task.

Workflow rules (agreed):

- One git branch per milestone (`s0/import`, `s1/platform`, `s1/segments`, ...), merged into `main` with `--no-ff` when its definition of done holds.
- One commit per task. Every task starts with a failing unit test.
- Definition of done for every milestone: unit tests for everything it adds, stress tests for everything reachable from more than one thread, and `scripts/check.sh` green (release, unit, stress, TSan, UBSan). See `CLAUDE.md`.

| Session | Content | Exit criteria |
|---------|---------|---------------|
| 0 | New repo from SlabAllocator, `ym_` prefix, 16 KiB page fixes, CMake options (`YM_TSAN`, `YM_UBSAN`, `YM_DEBUG`, `YM_TRACE`), CI script, benchmark harness rows 1 to 3 with system baseline | all ported tests pass on 16 KiB pages, baseline report committed |
| 1 | OS layer, TLS microbenchmark, segments and segment map, thread heaps, thread-owned slabs with sharded free lists, remote magazines and remote-free lists, thread exit and slab adoption, thread-safe `ym_cache_*`; strategy A only, with the strategy byte and routing in place | TSan-clean stress over 10^8 operations on 30 threads, `ym_cache` performance as in 8.1 |
| 2 | Size classes, `ym_malloc` family, medium path, large path with span cache, strategies B and C, mixed-strategy stress tests, rows 4 to 9 | TSan-clean, rows 1 to 9 at least at parity with libmalloc |
| 3 | Trace recorder, replayer, DP optimizer with per-class strategy choice, synthetic traces, rows 10 to 12, tuning pass on whatever loses | DP beats power-of-two on all traces, unused strategies deleted, full matrix report |
| 4 | Memory return with decay, macOS zone plus interpose dylib, Linux `LD_PRELOAD` build, fork safety, real-program tests, glibc comparison in Docker | real programs run clean under the dylib and the `.so`, final matrix report vs libmalloc and glibc |

### 8.1 Session 1 `ym_cache` criterion

With a live set that fits in the last-level cache, the median `ym_cache_alloc` plus `ym_cache_free` cost is no higher than session 0's `slab_cache` at every tested size. With a live set of 50 to 100 MB, measured with the program touching each object before freeing it, classes up to 128 B are no slower than session 0 and classes of 256 B and up may be slower by at most 2.5 ns per object (alloc plus free). Medians of at least 21 repetitions on the reference machine.

The allowance is the cost of dropping the `bufctl` side array (2.3). An intrusive free list has to load each block's link from the block itself, and once the live set leaves the cache those loads miss. Session 0 also never gave empty slabs back, so after its first repetition it only pops a prebuilt array, while ymalloc retires and re-carves slabs every repetition. Seven experiments (bump-pointer carving, prefetching the next block, keeping empty slabs, larger carves, 256 KiB slabs, randomised carve sizes, reusing slabs in address order) did not close the gap; mimalloc and snmalloc accept the same cost. Measured on 2026-12-31 at 100 000 objects: 256 B 8.0 vs 7.7 ns, 512 B 9.3 vs 8.8 ns, 1024 B 9.7 vs 8.5 ns (ymalloc vs session 0); 64 B and 128 B are 25 % to 2x faster.

If a real workload, not a synthetic benchmark, allocates cache objects of 256 B or more in a hot loop over a live set above 50 MB, revisit this with a side free list of 16-bit block indices in the slab metadata.

This follows your three-session split with three changes: a session 0 so we measure from the first commit, the remote-free path moves into session 1 because it is part of the thread-safety design, and a session 4 for memory return and drop-in, which you had listed as "later" and agreed to bring in scope.

## 9. Risks

- The macOS nano allocator is already fast for single-threaded sizes up to 256 B. Row 1 at those sizes is the hardest row to win and depends on the TLS choice in 2.7.
- Remote magazines delay frees. A thread that frees on behalf of others and then goes idle could hold memory, so batches are bounded (a few slots, a few objects each) and flushed on every slow path and at thread exit. If benchmarks show stranded memory we add a flush on a timer.
- Each thread holds one partly used slab per class it touches. With 30 threads that is bounded but visible in RSS for tiny programs; slabs for rarely used classes start small.
- Remote frees and thread exit are the usual source of races. They get dedicated stress tests and TSan from day one.
- Mach-O and the malloc zone API are less documented than glibc's hooks; we verify against Apple's open-source libmalloc and mimalloc's zone code before writing that part.
- Qwen is a small local model with a 128K-token context. Tasks have to stay small and self-contained, and lock-free code gets extra review from me.

## 10. Decisions

| Question | Decision |
|---|---|
| Platform | macOS arm64 first, Linux (glibc) in an arm64 Docker container second |
| "Every case" | Fixed 12-row matrix, parity on every row within 3 % noise, clear wins on most, failures fixed or accepted by you |
| Core design | Thread-owned slabs with sharded free lists plus remote magazines (section 2.0) |
| Per-class strategies | One fast path, slow-path strategy A, B or C per class, chosen statically by the optimizer (section 2.9) |
| Drop-in and memory return | In scope, session 4 |
| Reference allocators | mimalloc and jemalloc as reference columns, pinned versions |
| Hardening | Debug build only (`YM_DEBUG`: canaries, poisoning, double-free detection) |
| Repository | Fresh git history in `~/Projects/ymalloc`, files copied from SlabAllocator with the MIT license kept |


## 11. Progress log

| Date | Milestone | Notes |
|---|---|---|
| 2026-12-31 | s0 merged | 16 KiB page fix, sanitizer builds, `ym_bench` harness |
| 2026-12-31 | s1 small-size malloc/free | First matrix rows 1 to 3 vs libmalloc: 54 of 56 rows at parity or better (1.5x to 4.9x on free and alloc/free cycles). Below parity: `alloc` 256 B (0.88x), 8192 B (0.56x), 128 B (0.91x, within the 3 % margin). Tuning items: skip the notified-list exchange when the list is empty, carve more blocks per refill for large classes, direct-table updates by precomputed range. Baseline in `benchmarks/baseline/s1-heap.csv`. |
| 2026-12-31 | s1 merged | Slow-path tuning (direct-table ranges, skip empty notified exchange and empty remote flush, inline `ym_slab_pop`), cache fast paths without out-of-line calls, thread-slot key folded into the mode word so the fast path takes one relaxed load. In-cache `ym_cache` alloc plus free went from 1.60 to 1.31 ns. Exit run: 240 000 000 ops on 30 threads in 0.78 s, TSan stress suite clean. Cache criterion reworded in 8.1 after the large-live-set investigation. |
| 2026-12-31 | s2 merged | Medium classes up to 256 KiB on multi-slab spans (at least 32 objects per span), large regions with a 1 GiB, 1 s region cache, calloc, realloc (blocks that grow past 8 KiB move to large regions with virtual headroom and grow in place), usable size, aligned allocation, strategies B (shared slab pool) and C (magazines and depot), benchmark rows 4 to 9. Matrix rows 1 to 9 vs libmalloc, 11 repetitions, host load around 10: 78 of 80 ymalloc rows at parity or faster. Speedup range per row: row 1 0.80x to 4.85x, row 2 1.06x to 2.61x, row 3 2.9x to 5.7x, row 4 thread scaling 2.6x to 8.7x, row 5 producer/consumer 1.1x to 1.4x, row 6 larson 6.0x to 9.5x, row 7 cache thrash and scratch 1.6x to 3.3x, row 8 realloc 4.2x to 4.7x, row 9 large 1.7x to 4.5x. Below parity: row 1 `alloc` 256 B (0.80x) and 128 B (0.84x). Both keep 25 MB live, where the intrusive free list misses on every block (the cost described in 8.1) and Apple's nano allocator is strongest (section 9); they are the first items for the session 3 tuning pass. Baseline in `benchmarks/baseline/s2.csv`. |
| 2026-12-31 | s3 merged | Trace recorder (`YM_TRACE`), synthetic trace generator, multi-threaded replayer, DP size-class optimizer, per-class statistics. DP classes beat power-of-two classes on all four synthetic traces (3.7x to 6.6x less waste with 16 classes) and the hand-tuned default table by 2.9x to 8.9x with 53 classes; the build does not use DP classes yet. Strategies B and C lost their replays and were deleted (2.9). Rows 10 to 12 added: mimalloc-bench subset fetched at commit 897d04b (GPL and LGPL sources stay out of the repository; sh6bench cannot be redistributed and alloc-test needs the session 4 drop-in), trace replays, and per-process peak and steady RSS. Full matrix in `benchmarks/baseline/s3-matrix.md` (load around 5): rows 1 to 11 all at parity or faster except row 1 `alloc` 128 B (0.83x) and 256 B (0.82x); row 10 1.04x to 3.3x, row 11 1.3x to 8.5x. RSS is the weak spot: replay webserver 2.3x, bimodal 1.9x, thread scaling 1.4x of libmalloc, because freed spans and cached large regions stay resident until session 4 returns memory to the OS. |
| 2027-01-01 | s4/purge merged | Memory return: retired spans and cached large regions are decommitted after one second (macOS remaps with `MAP_FIXED`, the only call that lowers both resident size and footprint), at most two fully free segments per heap stay mapped, `ym_collect()` forces both. A 10 ms delay first cost up to 20x on rows that free everything and allocate again after a pause; the final version (1 s delay, coarse 3 ns clock, lazy retire stamps, at most one segment walk per 100 ms, no forced purge at thread exit) measures no regression against s3. Refills now carve at most 128 KiB, which brought the webserver replay footprint from 2.5x to 1.35x of libmalloc's on 100 000-event traces. Matrix with 1 000 000-event traces in `benchmarks/baseline/s4-purge-matrix.md`: speed unchanged (row 1 `alloc` 128 B and 256 B still 0.85x and 0.83x, `xmalloc-test` at parity within noise), replay peak RSS 0.97x to 1.12x of libmalloc, thread-scaling and cache rows about 1.3x to 1.4x on 3 to 11 MB. |
