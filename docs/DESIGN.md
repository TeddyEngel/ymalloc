# ymalloc core design (sessions 1 and 2)

This is the implementation spec. `PLAN.md` says what we build and why; this file says exactly how. Every task refers to the sections here. If code and this file disagree, one of them gets fixed in the same commit.

## 1. Constants

| Name | Value | Meaning |
|---|---|---|
| `YM_SEGMENT_SHIFT` | 22 | segments are 4 MiB and 4 MiB aligned |
| `YM_SLAB_SHIFT` | 16 | slabs are 64 KiB |
| `YM_SLABS_PER_SEGMENT` | 64 | slab 0 holds the segment header, slabs 1 to 63 hold objects |
| `YM_SMALL_SIZE_MAXIMUM` | 8192 | largest small class (session 1) |
| `YM_DIRECT_SIZE_MAXIMUM` | 1024 | sizes up to here use the direct table |
| `YM_DIRECT_COUNT` | 129 | `(1024 + 7) / 8 + 1` |
| `YM_SMALL_CLASS_COUNT` | 33 | see section 2 |
| `YM_CACHE_LIMIT` | 256 | maximum live `ym_cache_t` objects |
| `YM_CLASS_LIMIT` | 289 | small classes plus cache classes |
| `YM_CACHE_LINE` | 128 on Apple arm64, 64 elsewhere | |

The 16 KiB OS page divides 64 KiB slabs and 4 MiB segments, so slab and segment boundaries are page boundaries on every supported system. Only the first OS page of slab 0 (the header) is touched; the rest of slab 0 is never written, so it costs address space but no memory.

## 2. Size classes

Small classes, in bytes:

```
8, 16, 32, 48, 64, 80, 96, 112, 128,
160, 192, 224, 256, 320, 384, 448, 512,
640, 768, 896, 1024, 1280, 1536, 1792, 2048,
2560, 3072, 3584, 4096, 5120, 6144, 7168, 8192
```

- Every class of 16 bytes or more is a multiple of 16, so every pointer for a request of 9 bytes or more is 16-byte aligned (what Apple's malloc guarantees). Class 8 is 8-byte aligned, which is enough for any object of 8 bytes or less.
- Request size 0 is treated as 1.
- `ym_size_class_of(size)` for `size <= 1024` reads `ym_direct_class[(size + 7) >> 3]` (a 129-entry `uint8_t` table generated at startup or compile time). Above 1024 it computes the class from the highest set bit: four classes per power of two.
- `ym_size_class_size(class_index)` returns the class size.
- Session 3's optimizer may replace this table. Everything else uses the functions, never the literal sizes.

## 3. Memory layout

### 3.1 Segment

A segment is 4 MiB, reserved from the OS aligned to 4 MiB through the platform layer. Slab 0 starts with the header:

```c
typedef struct ym_segment_s
{
	struct ym_heap_s* heap;               /* owning heap, never changes in session 1 */
	struct ym_segment_s* next;            /* heap's segment list, owner thread only */
	uint32_t free_slab_count;             /* owner thread only */
	uint64_t free_slab_mask;              /* bit i set = slab i unused; bit 0 always clear; owner thread only */
	ym_slab_t slabs[YM_SLABS_PER_SEGMENT];/* slabs[0] is unused padding so the index math stays simple */
} ym_segment_t;
```

Pointer to segment: `(ym_segment_t*)((uintptr_t)pointer & ~(YM_SEGMENT_SIZE - 1))`.
Pointer to slab: `&segment->slabs[((uintptr_t)pointer - (uintptr_t)segment) >> YM_SLAB_SHIFT]`.

### 3.2 Slab metadata

Slab metadata lives in the segment header, never inside the slab, so object memory starts at the slab boundary and is aligned to 64 KiB.

```c
typedef struct ym_block_s
{
	struct ym_block_s* next;
} ym_block_t;

typedef struct ym_slab_s
{
	/* hot: owner thread only */
	ym_block_t* free;                 /* allocation pops from here */
	ym_block_t* local_free;           /* owner frees push here, moved to free on the slow path */
	uint32_t used;                    /* objects handed out and not yet collected back, includes remote frees in flight */
	uint32_t capacity;                /* objects carved so far (bump pointer) */
	uint32_t reserved;                /* objects that fit in the slab */
	uint32_t object_size;             /* class size, including any link padding */
	uint32_t link_offset;             /* offset of the free-list link inside a free object, 0 for malloc classes */
	uint16_t class_index;
	uint8_t strategy;                 /* YM_STRATEGY_A, _B or _C, see section 8 */
	uint8_t in_full;                  /* 1 when on the heap's full list, owner thread only */
	struct ym_heap_s* owner;          /* written once when the slab is initialised; read by any thread, see 5.1 */
	char* start;                      /* first object */
	struct ym_slab_s* next;           /* heap class list, owner thread only */
	struct ym_slab_s* previous;
	/* shared */
	_Atomic(uintptr_t) remote_free;   /* MPSC stack of blocks, low 2 bits are the notify state (section 6) */
	struct ym_slab_s* notify_next;    /* link in heap->notified_slabs, written by the single notifier, see 6.3 */
} ym_slab_t;
```

All block pointers are at least 8-byte aligned, so the low 2 bits of `remote_free` are free for the state.

### 3.3 Free-list links

A free block stores the next pointer at `block + link_offset`. For malloc classes `link_offset` is 0 and the fast paths hardcode that. Caches with a constructor (section 9) use `link_offset = round_up(object_size, 8)` and an object footprint of `link_offset + 8`, so the link never overwrites constructed state.

## 4. Heap

One heap per thread. Heaps are never unmapped; when a thread exits its heap goes to a global pool and the next new thread adopts it (section 7).

```c
typedef struct ym_class_queue_s
{
	ym_slab_t* active;     /* slabs that may have free blocks; head is the current slab */
	ym_slab_t* full;       /* slabs with no free blocks; remote frees bring them back through notification */
} ym_class_queue_t;

typedef struct ym_heap_s
{
	ym_slab_t* direct[YM_DIRECT_COUNT];        /* size -> current slab for sizes <= 1024; never NULL */
	ym_class_queue_t queues[YM_CLASS_LIMIT];
	ym_remote_cache_t remote_cache;            /* section 6.2 */
	ym_segment_t* segments;                    /* segments this heap carves slabs from */
	_Atomic(ym_slab_t*) notified_slabs;        /* MPSC stack of full slabs that received a remote free */
	struct ym_heap_s* pool_next;               /* heap pool link, under the pool lock */
	uint64_t thread_identifier;                /* for debugging and asserts */
} ym_heap_t;
```

### 4.1 Empty heap and empty slab

A static `ym_empty_slab` has `free == NULL` and `reserved == 0`. A static, read-only `ym_empty_heap` has every `direct` entry pointing at `ym_empty_slab`. A new thread's TLS heap pointer starts at `&ym_empty_heap`. The malloc fast path therefore never tests for NULL: it pops from the empty slab, finds `free == NULL`, and enters the slow path, which sees `heap == &ym_empty_heap` and binds a real heap first.

### 4.2 Direct table maintenance

`direct[i]` must always point at the head of `queues[class].active` for the class of size `8 * i` (or at `ym_empty_slab` when the list is empty). Whenever the head of an active list for a class at or below 1024 bytes changes, the code updates every direct entry whose size maps to that class. Write one function, `heap_update_direct(heap, class_index)`, and call it from every place that changes a list head.

### 4.3 Class descriptors

```c
typedef struct ym_class_descriptor_s
{
	uint32_t object_size;            /* footprint in the slab, including link padding */
	uint32_t link_offset;            /* 3.3 */
	uint32_t constructed_size;       /* size passed to constructor and destructor (caches), else object_size */
	uint8_t strategy;                /* section 8 */
	uint8_t in_use;                  /* cache classes: 1 while the cache exists */
	ym_constructor_t constructor;    /* NULL for malloc classes */
	ym_constructor_t destructor;     /* NULL for malloc classes */
} ym_class_descriptor_t;

extern ym_class_descriptor_t ym_class_descriptors[YM_CLASS_LIMIT];
```

Entries 0 to 32 are filled from the size-class table at library initialisation (`object_size = ym_size_class_size(i)`, `link_offset = 0`, strategy A). Cache entries are filled by `ym_cache_create` (section 9).

### 4.4 Queue operations

The heap keeps each class's active and full lists doubly linked through `slab->next` and `slab->previous`. All list operations are owner-only helpers in `heap.c`: push front, remove, move between lists. Every helper that can change the head of an active list calls `heap_update_direct` for that class (4.2).

### 4.5 Getting a new slab

`heap_new_slab(heap, class_index)`: walk `heap->segments` for a segment with `free_slab_count > 0` (remember the last segment that had one); if none, `ym_segment_create(heap)` and link it at the front of `heap->segments`. Take a slab, `ym_slab_initialize` it with the class descriptor and `owner = heap`, and push it on the front of the class's active list.

## 5. Fast paths

### 5.1 malloc (sizes up to 1024)

```c
ym_heap_t* heap = ym_thread_heap();
ym_slab_t* slab = heap->direct[(size + 7) >> 3];
ym_block_t* block = slab->free;
if (YM_UNLIKELY(block == NULL))
	return ym_malloc_slow(heap, size);
slab->free = block->next;
slab->used++;
return block;
```

Sizes above 1024 compute the class, take `heap->queues[class].active` (empty slab if NULL), then the same pop.

### 5.2 free

```c
ym_segment_t* segment = ym_segment_of(pointer);
ym_slab_t* slab = ym_slab_of(segment, pointer);
ym_heap_t* heap = ym_thread_heap();
if (YM_LIKELY(slab->owner == heap))
{
	ym_block_t* block = pointer;
	block->next = slab->local_free;
	slab->local_free = block;
	if (YM_UNLIKELY(--slab->used == 0) || YM_UNLIKELY(slab->in_full))
		ym_free_local_slow(heap, slab);
	return;
}
ym_free_remote(heap, slab, pointer);
```

`slab->owner` is read with a relaxed load. It is written once, with a release store, when the slab is initialised by its owner, before any pointer into the slab is handed out, and a pointer can only reach another thread through some synchronising operation of the program, so the reader always sees the final value.

Session 1 only handles pointers from ymalloc. Foreign pointers are session 4.

### 5.3 malloc slow path (strategy A)

`ym_heap_allocate_slow(heap, class_index)`, owner thread only:

1. If `heap == &ym_empty_heap`, bind a real heap (section 7) and continue with it.
2. Flush the remote cache (6.2).
3. Drain `heap->notified_slabs` (6.3).
4. Walk the class's active list from the head. For each slab: `ym_slab_collect(slab)`; if that leaves `free` empty, `ym_slab_refill(slab, descriptor constructor)`. If `free` is now non-empty, move the slab to the head (if it is not already), update the direct table, pop a block and return it. Otherwise remember `next`, then if `ym_slab_try_watch(slab)` succeeds, move the slab to the full list and set `in_full = 1`; if it fails, blocks arrived or a notifier is busy, so leave the slab where it is and move on (do not loop on the same slab).
5. No slab had a block: `heap_new_slab` (4.5), refill it, pop and return. If the OS refuses memory, return NULL.

### 5.4 free slow path (owner)

`ym_free_local_slow(heap, slab)` runs after the block is already on `local_free` and `used` was decremented:

1. If `in_full`: remove the slab from the full list, clear `in_full`, `ym_slab_unwatch(slab)`, and push it on the front of the active list (direct table update).
2. If `used == 0`, the slab is not the only slab on its active list, and `ym_slab_can_retire(slab)`: retire it (6.5).

## 6. Cross-thread frees

### 6.1 Remote push

`ym_slab_remote_push(slab, first, last, count)` pushes a chain of `count` blocks (already linked first to last through `link_offset`) with one CAS:

```c
uintptr_t old_value = atomic_load_explicit(&slab->remote_free, memory_order_relaxed);
for (;;)
{
	uintptr_t state = old_value & YM_NOTIFY_MASK;
	ym_block_t* old_head = (ym_block_t*)(old_value & ~YM_NOTIFY_MASK);
	link(last, old_head);
	uintptr_t new_state = (state == YM_NOTIFY_WATCH) ? YM_NOTIFY_NOTIFIED : state;
	uintptr_t new_value = (uintptr_t)first | new_state;
	/* acq_rel: release publishes the block links to the owner's collect; acquire makes the
	   owner's earlier read of notify_next (previous watch cycle) happen before this pusher
	   rewrites it when the state was WATCH */
	if (atomic_compare_exchange_weak_explicit(&slab->remote_free, &old_value, new_value,
			memory_order_acq_rel, memory_order_relaxed))
	{
		if (state == YM_NOTIFY_WATCH)
			notify_owner(slab);           /* 6.3 */
		return;
	}
}
```

ABA cannot happen: producers only push, and the single consumer (the owner) never pops one node; it takes the whole list with an exchange, so a producer's expected value can only be stale in a way that makes its CAS fail.

### 6.2 Remote cache (remote magazines)

Each heap has a direct-mapped cache of 16 open batches:

```c
typedef struct ym_remote_batch_s
{
	ym_slab_t* slab;       /* NULL when the entry is empty */
	ym_block_t* first;
	ym_block_t* last;
	uint32_t count;
} ym_remote_batch_t;

typedef struct ym_remote_cache_s
{
	ym_remote_batch_t batches[YM_REMOTE_BATCH_COUNT];   /* 16 */
} ym_remote_cache_t;
```

- Entry index: `((uintptr_t)slab >> 7) % YM_REMOTE_BATCH_COUNT` (slab metadata structs are smaller than 128 bytes but this spreads neighbours well enough; the benchmark decides).
- `ym_free_remote(heap, slab, pointer)`: if the entry holds this slab, prepend the block (the block becomes `first`; `last` stays). Otherwise flush the entry (if not empty) and start a new batch with this block. If `count` reaches `YM_REMOTE_BATCH_LIMIT` (32), flush.
- Flush = `ym_slab_remote_push(slab, first, last, count)` and clear the entry.
- `ym_remote_cache_flush_all(heap)` runs on every malloc slow path, on thread exit, and from `ym_thread_flush()` (public, for tests and long-idle threads).
- If the freeing thread has no heap yet (`ym_empty_heap`), skip the cache and push the single block directly.
- `slab->used` is untouched by remote frees; the owner subtracts the collected count (6.4). So a slab can never be retired while blocks for it sit in some thread's batch.

### 6.3 Full-slab notification

A slab on the owner's full list is not visited by malloc, so a remote free must tell the owner. State in the low bits of `remote_free`:

| Value | Name | Meaning |
|---|---|---|
| 0 | `YM_NOTIFY_NONE` | owner will see remote frees during normal collection |
| 1 | `YM_NOTIFY_WATCH` | slab is on the full list; the next pusher must notify |
| 2 | `YM_NOTIFY_NOTIFIED` | a notifier is in flight, or the slab is linked in `heap->notified_slabs`; only the owner's drain clears it |

- Owner moving a slab to its full list: CAS `remote_free` from exactly `(0 | NONE)` to `(0 | WATCH)` (`ym_slab_try_watch`). If the CAS fails (blocks arrived, or NOTIFIED), do not move it.
- Pusher seeing WATCH: its push CAS stores NOTIFIED in the same step (6.1). Then `notify_owner`: `heap = atomic_load(&slab->owner, acquire)`; `slab->notify_next = head`, then CAS-push the slab onto `heap->notified_slabs` (acq_rel on success, relaxed on failure; the loop rewrites `notify_next`). The pusher does nothing more to the state.
- Owner drain, the first step of every malloc slow path, of thread exit and of `ym_cache_reap`: `list = atomic_exchange(&heap->notified_slabs, NULL, acquire)`. For each slab: read `notify_next` first, then `ym_slab_clear_notified` (CAS NOTIFIED to NONE keeping the pointer bits, release so the plain read of `notify_next` cannot sink past it), then, if `in_full`, move it to the front of its class's active list and clear `in_full`.
- When the owner takes a slab off the full list for any other reason (a local free into it), it clears `in_full` and calls `ym_slab_unwatch` (WATCH to NONE, keeping pointer bits; nothing happens in any other state).
- Exit and reap collect full-list slabs; any slab that ends up with free blocks goes back to the active list (`ym_heap_unfull_if_free`), so a full-list slab never holds free blocks.

Invariants:

1. `state == NOTIFIED` exactly when a notifier is in flight or the slab is linked in `notified_slabs`. `try_watch` needs NONE and retire needs NONE or WATCH (`ym_slab_can_retire`), so a listed slab can be neither re-watched nor retired, and `notify_next` is never rewritten while the slab is listed.
2. A node in the owner's private drained list cannot be re-notified while the drain loop runs: re-notification needs WATCH, and only the owner sets WATCH, after the loop. That is why the Treiber push onto `notified_slabs` has no ABA problem.
3. Retiring a WATCH slab is safe: `used == 0` means no block of the slab is outstanding anywhere, including in other threads' remote batches, so no pusher can exist.

### 6.4 Collect

`ym_slab_collect(slab)`, owner only:

1. If `atomic_load(&slab->remote_free, relaxed)` has no pointer bits, skip to step 3.
2. CAS loop replacing the value with `(0 | state)` (keep the state bits), `memory_order_acq_rel` on success, `acquire` on failure. Walk the taken chain, counting blocks; stop with an assert if the count exceeds `slab->reserved` (corrupted list or double free). Append the chain to `local_free` and subtract the count from `used`.
3. If `free == NULL`, move `local_free` to `free`. If both are non-NULL, leave `local_free` alone (keeps this O(1)).

### 6.5 Retire

When `used` reaches 0 in the owner (local free or after collect), and `ym_slab_can_retire(slab)` holds, and the slab is not the only active slab of its class, the slab is removed from its class list and returned to its segment's free mask. Keeping the last slab of a class avoids thrashing on alloc/free cycles. Memory return to the OS is session 4.

## 7. Thread lifecycle and the heap pool

- `ym_thread_heap()` reads the TLS slot chosen in session 1's TLS benchmark (`docs/TLS.md` records the result) and returns `&ym_empty_heap` when the slot is NULL.
- The thread slot has a mode: 0 not initialised, 1 direct TSD read, 2 `pthread_getspecific`. `ym_thread_slot_get` returns NULL in mode 0 without touching any key, so a malloc that runs before initialisation lands in the slow path instead of reading a random TSD slot. Library initialisation (`__attribute__((constructor(101)))` in `heap.c`, and again lazily from the slow path in case of very early calls) creates the key and fills the class descriptors.
- Binding: the malloc slow path, seeing `&ym_empty_heap`, takes the pool lock; if the pool has a heap, pops it, otherwise allocates a new heap from the metadata allocator (platform `mmap`, never freed). Then it stores the heap in TLS and registers the thread-exit destructor (`pthread_key_create` once, `pthread_setspecific` per thread).
- Thread exit: flush the remote cache, process `notified_slabs`, collect every slab, retire empty slabs, then push the heap onto the pool and set TLS back to `&ym_empty_heap` (frees during later destructors then go through the remote path, which is correct because the heap now belongs to the pool).
- Adoption needs no per-slab work: slabs keep `owner == heap`, and the heap pointer moves to the new thread. Remote frees into a pooled heap's full slabs still notify `heap->notified_slabs`; the adopter processes them on its first slow path.
- `free` from a thread whose heap is `&ym_empty_heap` takes the remote path (owner never equals the empty heap).

## 8. Per-class strategies

The strategy byte lives in `ym_slab_t`. Session 1 builds only strategy A, but the field exists and `ym_free_remote` switches on it, with B and C cases that abort with a clear message until session 2.

- **A** (default): sections 5 to 7.
- **B** (shared slabs, session 2): real slabs have `owner = &ym_shared_owner`, a sentinel no thread ever holds. Each heap has, for a class using B, a per-heap pseudo-slab (a `ym_slab_t` inside the heap, not in a segment) whose `free` list is a small cache of blocks taken from the shared slabs under the class lock. The malloc fast path is unchanged because it only sees a slab with a free list. Free of a B object always reaches `ym_free_remote`, which pushes onto the heap's pseudo-slab and, past a limit, returns a batch to the shared slab under the lock.
- **C** (magazines and depot, session 2): same pseudo-slab trick. The pseudo-slab's `free` list is the loaded magazine; frees push onto a second chain (the "previous" magazine); full magazines go to a per-class depot (lock-protected stack of chains), empty ones come back from it. Real slabs are owned by `&ym_depot_owner`.

Because B and C reuse the pseudo-slab shape, the fast paths in section 5 never branch on the strategy.

## 9. Fixed-size caches

`ym_cache_create(name, object_size, align, constructor, destructor)`:

- Takes a free cache class index (`YM_SMALL_CLASS_COUNT` up to `YM_CLASS_LIMIT - 1`) under a global lock and fills `ym_class_descriptors[index]`: object size rounded up to `max(align, 8)`, link offset (3.3), constructor, destructor, name copy (fixed 32-byte buffer, truncated).
- Session 1 limit: footprint at most 8192 bytes and `align` at most 4096; larger requests return NULL.
- `ym_cache_alloc(cache)` and `ym_cache_free(cache, object)` use `heap->queues[cache->class_index]` with the same slab code, honouring `link_offset`.
- The constructor runs when a block is carved from the bump region (first use). Freed objects keep their constructed state. The destructor runs on every carved block when a slab is retired or the cache is destroyed.
- `ym_cache_reap(cache)`: in the calling thread's heap, retire every slab of the cache with `used == 0`, running destructors. Other threads' empty slabs are reaped by those threads (documented limitation).
- `ym_cache_destroy(cache)`: requires that all objects have been freed and that no other thread uses the cache any more. Each heap's slabs of that class are released at the heap's next slow path or exit; the class index is reused only after that (a per-class generation counter checked on the slow path).
- `ym_free` must not be called on cache objects (assert in debug builds).

## 10. Platform layer

`src/platform/` provides, and core code uses nothing else:

```c
size_t ym_os_page_size(void);
void* ym_os_reserve_aligned(size_t size, size_t alignment);   /* returns NULL on failure, memory is zeroed and committed */
void ym_os_release(void* address, size_t size);
void ym_lock_initialize(ym_lock_t* lock);
void ym_lock_acquire(ym_lock_t* lock);
void ym_lock_release(ym_lock_t* lock);
```

`ym_lock_t` is `os_unfair_lock` on macOS and a `pthread_mutex_t` elsewhere (a futex lock can come later if benchmarks ask for it). `src/platform/atomic.h` wraps `<stdatomic.h>`. `src/ym_common.h` holds `YM_LIKELY`, `YM_UNLIKELY`, `YM_HOT`, `YM_COLD`, `YM_NOINLINE`, `YM_INLINE`, `YM_CACHE_LINE`, `YM_ALIGNED(n)`.

## 11. Testing hooks

To make internal state testable without exposing it in the public header, `src/ym_internal.h` declares internal functions, and unit tests include it. Tests for concurrent code live in `tests/stress/` as standalone programs that exit non-zero on failure and print one `OK` line on success.

## 12. Session 2: medium spans, large objects, the full malloc API

### 12.1 Medium classes and spans

Medium classes continue the small table at four classes per power of two, from 10240 up to `YM_MEDIUM_SIZE_MAXIMUM` = 262144 (256 KiB): 10240, 12288, 14336, 16384, 20480, ..., 229376, 262144. That is 20 more classes. `YM_SMALL_CLASS_COUNT` (33) keeps meaning the classes served from single slabs, `YM_SIZE_CLASS_COUNT` = 53 counts all size classes, and `YM_CLASS_LIMIT` grows by 20. `ym_size_class_of_large` covers every size above 1024 up to the medium maximum with the same formula.

A span is a run of `span_slabs` consecutive slabs in one segment that holds objects of one class. Every class gets `span_slabs = clamp(ceil(32 * class_size / YM_SLAB_SIZE), 1, 32)`: at least 32 objects per span, at most 32 slabs (2 MiB). Classes up to 2048 B keep `span_slabs = 1`; larger classes get multi-slab spans (4096 B → 2 slabs, 8192 B → 4). The value lives in the class descriptor (`span_slabs`) and `ym_slab_initialize` computes `reserved = span_slabs * YM_SLAB_SIZE / object_size`.

Metadata: the first slab of a span (the head) holds the real metadata. Every other slab of the span stores `head_offset` = its distance in slabs from the head (a new `uint8_t` field in `ym_slab_t`; 0 for heads and single slabs). Pointer to slab becomes:

```c
ym_slab_t* slab = &segment->slabs[index];
slab -= slab->head_offset;
```

That is one extra load from the same cache line and one subtraction on the free path, with no branch.

Segments hand out runs: `ym_segment_take_span(segment, count)` finds the lowest run of `count` set bits in `free_slab_mask`, clears them, zeroes the head metadata, writes `head_offset` into the followers, and returns the head. `ym_segment_return_span(head)` sets the bits again and clears the followers' `head_offset`. `ym_segment_take_slab` becomes `take_span(segment, 1)`. `heap_segment_with_free_slab` becomes "segment with a free run of `count`", which also needs `largest_free_run` or a scan; a scan of 64 bits is cheap enough.

### 12.2 Large objects

Sizes above `YM_MEDIUM_SIZE_MAXIMUM` go to the large path. A large allocation is its own region reserved with `ym_os_reserve_aligned(round_up(size + page, page), YM_SEGMENT_SIZE)`. The first page holds a `ym_segment_t` header whose `slabs[0]` describes the region:

- `slabs[0].strategy = YM_KIND_LARGE` (a new value 3 for the strategy byte),
- `slabs[0].owner = NULL` (no heap ever equals NULL, so `ym_free`'s owner test fails and the call reaches `ym_heap_free_remote`, which dispatches on the strategy byte),
- the region size and the requested size in two new `size_t` fields of the segment header (`large_region_size`, `large_requested_size`).

The user pointer is `region + page_size`, so `ym_segment_of(pointer)` is the region start and `ym_slab_of` gives `slabs[0]` (index 0, `head_offset` 0). The fast paths do not change.

A process-wide large cache keeps up to 16 freed regions (at most 1 GiB in total) in a lock-protected array, searched first-fit by region size within 25 %. Cached regions stay resident until the decay releases them; session 4 adds `madvise` to return their pages early. Regions older than 1 s (`ym_os_now()` monotonic clock) or beyond the limits are released at the next large free.

### 12.3 Strategy byte values

`YM_STRATEGY_A = 0`, `YM_STRATEGY_B = 1`, `YM_STRATEGY_C = 2`, `YM_KIND_LARGE = 3`. `ym_heap_free_remote` switches on all four.

### 12.4 calloc, realloc, usable size, aligned allocation

- `ym_calloc(count, size)`: overflow check with `__builtin_mul_overflow`, then `ym_malloc` and `memset`. Fresh large regions come zeroed from the OS and skip the memset; cached ones do not.
- `ym_usable_size(pointer)`: class size for slabs, `large_region_size - page_size` for large regions, 0 for NULL.
- `ym_realloc(pointer, size)`: a NULL pointer behaves like `ym_malloc(size)`; size 0 frees the block and returns `ym_malloc(0)`, matching Apple's behaviour of returning a minimum-size block. If the new size fits in the current usable size and is at least half of it, return the same pointer. Otherwise allocate, copy `min(old usable, new size)`, free. Large to large growth tries the large cache first, then copies.
- `ym_posix_memalign`, `ym_aligned_alloc`, `ym_memalign`, `ym_valloc`: alignment must be a power of two and a multiple of `sizeof(void*)` (posix_memalign returns `EINVAL` otherwise). For alignment up to 16 use `ym_malloc`. Otherwise pick the smallest class whose size is at least `max(size, alignment)` and is a multiple of `alignment`: spans start on 64 KiB boundaries and objects sit at multiples of the class size, so every object of such a class is aligned. Power-of-two classes exist up to 256 KiB, so this always works for alignment up to 256 KiB. Larger alignments, or sizes above the medium maximum, use the large path with the region reserved at `max(YM_SEGMENT_SIZE, alignment)` alignment and the user pointer at `region + max(page, alignment)`; the header still sits at the region start, so `ym_segment_of` only works when `alignment < YM_SEGMENT_SIZE`; larger alignments are rejected with `ENOMEM` (documented limitation). The header records the distance to the user pointer in `large_user_offset` (the page size for plain large allocations), usable size is `large_region_size - large_user_offset`, and the slab metadata entry that covers the user pointer (`slabs[offset >> YM_SLAB_SHIFT]`) carries `YM_KIND_LARGE` so `ym_free` dispatches correctly. Aligned large requests never come from the large cache.

### 12.5 Strategies B and C (deleted in session 3)

This section describes what session 2 built. Session 3's replays showed both strategies losing to A on the workloads they target (PLAN 2.9), so the code was removed; the text stays as a record of the design.

Session 2 implements B and C behind the strategy byte, selectable per size class with `ym_class_set_strategy(class_index, strategy)` before any allocation of that class (tests and the optimizer use it; session 3 decides the defaults). Only size classes (index below `YM_SIZE_CLASS_COUNT`) can use B or C; caches stay on A, so every B or C block links through offset 0. At most `YM_PSEUDO_SLAB_LIMIT` (16) classes may use B or C at once; `ym_class_set_strategy` returns -1 beyond that.

#### 12.5.1 Slab pools

B and C share one building block, a slab pool (`src/slab_pool.c`):

```c
typedef struct ym_slab_pool_s
{
	ym_lock_t lock;          /* guards everything below and every slab the pool owns */
	ym_heap_t* owner;        /* pool heap: owns the pool's segments and slab lists; created on first use */
} ym_slab_pool_t;
```

- The pool heap is an ordinary heap from `ym_heap_create`, never bound to a thread. It owns segments and keeps the class lists, so the pool reuses `ym_heap_new_slab`, `ym_slab_refill`, `ym_slab_push_local` and `ym_heap_retire_slab` unchanged, always under `pool->lock`. Real slabs of a pool have `owner == pool->owner`, which no thread's heap ever equals, so `ym_free` of a pool block always reaches `ym_heap_free_remote`.
- `ym_slab_pool_take(pool, class_index, maximum, &first, &last)` returns up to `maximum` blocks chained through `next` (at least one unless the OS refuses memory): it pops from the head slab of the class's active list (collect local, then carve), moves exhausted slabs to the full list, and takes a new slab when the active list is empty.
- `ym_slab_pool_return(pool, first, count)` gives a chain back: each block goes to `ym_slab_push_local` on its own real slab (`ym_slab_of`). A full-list slab that gets a block back moves to the active list; a slab whose `used` reaches 0 is retired unless it is the only active slab of its class.
- Pool slabs never receive remote pushes, so their notify state stays NONE and retire is always allowed.

There are two static pools, `ym_shared_pool` (B) and `ym_depot_pool` (C). One lock per pool, not per class: B and C serve rare or producer/consumer classes where the batch amortises the lock.

#### 12.5.2 Pseudo-slabs

Each heap embeds `ym_pseudo_slab_t pseudo_slabs[YM_PSEUDO_SLAB_LIMIT]` and `queues[class].pseudo` points at the one bound to a class (NULL until first use).

```c
typedef struct ym_pseudo_slab_s
{
	ym_slab_t slab;          /* the fast path pops slab.free; owner NULL, never inside a segment */
	uint32_t free_count;     /* C: blocks on slab.free when the magazine was loaded, B: unused */
	uint32_t local_count;    /* blocks on slab.local_free */
	unsigned class_index;
} ym_pseudo_slab_t;
```

- Binding (owner only, slow path): the first `ym_heap_allocate_slow` or remote free of a B or C class in a heap takes the next unused entry, sets `slab.object_size`, `class_index` and `strategy`, sets `queues[class].active = &pseudo->slab` and calls `ym_heap_update_direct`, so the unchanged fast paths pop from it.
- `ym_heap_allocate_slow` dispatches on the class descriptor's strategy before touching the active list. `ym_heap_free_remote` dispatches on the real slab's strategy byte. Thread exit and `ym_cache_reap` skip the active lists of B and C classes and hand the pseudo-slab's blocks back instead (below).
- A thread whose heap is `&ym_empty_heap` frees a B or C block straight into the pool with `ym_slab_pool_return(pool, block, 1)`.

#### 12.5.3 Strategy B (shared slabs)

- Allocate slow path: if `local_free` holds blocks, move them to `free` (this thread's own recent frees). Otherwise take `YM_POOL_BATCH` (32) blocks from `ym_shared_pool` into `free`.
- Free: push onto `local_free`, `local_count++`. When `local_count` reaches `2 * YM_POOL_BATCH`, return `YM_POOL_BATCH` blocks to the pool.
- Exit: return `free` and `local_free` to the pool and unbind.

#### 12.5.4 Strategy C (magazines and depot)

Magazine size `YM_MAGAZINE_SIZE` (32). The pseudo-slab's `free` is the loaded magazine, `local_free` the previous one.

- Free: if `local_count < YM_MAGAZINE_SIZE`, push onto `local_free`. Otherwise push the full previous magazine (`local_free`, `YM_MAGAZINE_SIZE` blocks) onto the class's depot, then start a new previous magazine with this block.
- Allocate slow path (`free` is empty): if `local_free` is not empty, swap it in (`free = local_free`, `local_free = NULL`, counts swap). Else pop a full magazine from the depot. Else take `YM_MAGAZINE_SIZE` blocks from `ym_depot_pool`.
- Depot: per size class, under `ym_depot_pool.lock`, a static array of up to `YM_DEPOT_MAGAZINES_MAXIMUM` (64) full magazines used as a stack, each entry the first block of a chain of exactly `YM_MAGAZINE_SIZE` blocks linked through `next`. A push onto a full depot returns the magazine's blocks to the slab pool instead.
- Exit: return `free` and `local_free` to the slab pool (not the depot) and unbind.

Because B and C reuse the pseudo-slab shape, the fast paths in section 5 never branch on the strategy.

## 13. Session 3: traces, replay, size-class optimizer

### 13.1 Trace format

A trace file starts with a 16-byte header, then fixed 40-byte records in the order they were flushed (not globally sorted; the replayer sorts by timestamp).

```c
typedef struct ym_trace_header_s
{
	char magic[8];            /* "YMTRACE1" */
	uint32_t record_size;     /* sizeof(ym_trace_record_t) == 40 */
	uint32_t reserved;
} ym_trace_header_t;

typedef struct ym_trace_record_s
{
	uint64_t timestamp;       /* monotonic nanoseconds */
	uint64_t pointer;         /* result for allocations (0 on failure), argument for free */
	uint64_t argument;        /* realloc: old pointer; aligned: alignment; else 0 */
	uint64_t size;            /* requested size (calloc: count * size); free: 0 */
	uint32_t thread;          /* small thread number, 1, 2, ... per heap in order of first record; 0 for threads without a heap */
	uint8_t operation;        /* YM_TRACE_MALLOC 1, FREE 2, REALLOC 3, CALLOC 4, ALIGNED 5 */
	uint8_t padding[3];
} ym_trace_record_t;
```

The format lives in `src/trace_format.h`, shared by the recorder and the tools.

### 13.2 Recorder (`src/trace.c`, built only with `YM_TRACE`)

- Each heap owns a buffer of `YM_TRACE_BUFFER_RECORDS` (4096) records, reserved with `ym_os_reserve_aligned` when the heap is created; the owner thread appends without locks. Threads without a heap (`&ym_empty_heap`) append to one global buffer under a lock.
- A full buffer is flushed with `write(2)` to the trace file under the global trace lock. The file is opened lazily with `open(2)` from the `YM_TRACE_FILE` environment variable (`getenv` does not allocate); no file means recording is off. A flush writes the header first when the file offset is still 0.
- Each heap buffer takes a thread number from an atomic counter at its first record; records in the global buffer carry thread 0.
- `ym_realloc`, `ym_calloc` and the aligned functions call untraced internal bodies of malloc and free, so one public call produces exactly one record.
- Thread exit flushes the heap's buffer; a `__attribute__((destructor))` flushes the global buffer and the calling thread's buffer at process exit.
- The public entry points in `ymalloc.c` call `ym_trace_record(operation, pointer, argument, size)` after the operation, inside `#if YM_TRACE` only, so default builds carry no trace code.

### 13.3 Replayer (`tools/ym_replay.c`)

`ym_replay trace.bin --allocator=system|ymalloc [--repetitions=N] [--strategies=class:strategy,...]`

- Loads all records, sorts them by timestamp, and gives every allocation event an index. Each free and realloc refers to the allocation event that produced its pointer (a hash map from trace pointer to the latest live allocation index, built in one pass). Pointers with no live allocation (foreign or failed) are dropped and counted.
- One replay thread per trace thread number. Each replay thread walks its own events in order. An event that frees or reallocates a block allocated by another thread spins (with `sched_yield`) until that allocation has been executed (a per-allocation atomic "done" flag holding the replay pointer, acquire/release).
- Every allocation writes its first byte. Reports wall time, operations per second and peak RSS, median of the repetitions, as one CSV line in the `ym_bench` format (row 11, benchmark `replay_<trace name>`).
- `--strategies` calls `ym_class_set_strategy` before the replay (ymalloc only).

### 13.4 Synthetic traces (`tools/ym_tracegen.c`)

`ym_tracegen <kind> <output> [--operations=N] [--seed=S]` writes a trace in the format above with synthetic timestamps. Kinds:

- `uniform`: 4 threads, sizes uniform in 8..4096, each thread keeps up to 1000 live blocks and frees a random one with probability 0.5.
- `bimodal`: 4 threads, 90 % of sizes in 16..64, 10 % in 4096..65536.
- `webserver`: 8 threads; per request, 20 to 60 small strings (8..256 B) freed at the end of the request, one buffer of 4 KiB to 1 MiB, and 20 % of the small blocks handed to another thread that frees them.
- `producer_consumer`: 4 producer threads allocate 16..1024 B, 4 consumer threads free everything.

### 13.5 Size-class optimizer (`tools/ym_optimize.c`)

`ym_optimize --classes=K [--slab-size=65536] trace... > ym_size_classes.h`

- Builds the histogram of requested sizes (allocations, calloc and realloc sizes up to `YM_MEDIUM_SIZE_MAXIMUM`). Sizes are rounded up to 16 bytes (8 for sizes up to 8), so every candidate class keeps the 16-byte alignment guarantee. If more than 4096 distinct rounded sizes remain, the granularity doubles until they fit.
- Dynamic programming over the sorted distinct sizes `s[1..N]`: `cost[k][j]` is the least waste covering sizes `1..j` with `k` classes, where the last class is `s[j]` and covers `s[i+1..j]`:

  `waste(i, j) = sum over m in (i, j] of count[m] * (s[j] - s[m])  +  tail(s[j]) * slabs(i, j)`

  with `span(c) = slab_size * clamp(ceil(32 * c / slab_size), 1, 32)` (the heap's span rule, 12.1), `tail(c) = span(c) mod c` and `slabs(i, j) = ceil(sum count[m] * c / span(c))`. Prefix sums of `count` and `count * s` make `waste` O(1), so the DP is O(K * N^2). The largest observed size is always a class.
- Output: a header with `YM_GENERATED_CLASS_COUNT` and the class sizes, plus a comment with the total waste. The build does not consume it yet; using DP classes at runtime needs a generic size lookup and is a tuning item.
- `--evaluate` prints, for each trace, the total waste (same formula) for power-of-two classes, the default ymalloc table and the DP classes with the same class count. Session 3 succeeds when DP beats power-of-two on every synthetic trace.

### 13.6 Strategy choice

`ym_optimize --strategies trace...` prints one suggested strategy per class from per-class statistics: share of requests, share of frees done by another thread than the allocating one, and median lifetime in events.

- A class whose cross-thread free share is above 50 % gets C.
- A class above 8 KiB with less than 0.5 % of the requests gets B.
- Everything else gets A.

The suggestion is then checked by replaying the trace with and without `--strategies`; a strategy is kept for a class only if the replay is faster. A strategy that never wins any benchmark row or replay is deleted (PLAN 2.9).

Result: on the webserver trace (B suggested for 16 large classes) and the producer/consumer trace (C suggested for 16 classes) both strategies were slower than A and used about twice the peak RSS, so B and C were deleted. `ym_optimize --statistics` keeps printing the per-class statistics.

## 14. Session 4: memory return and drop-in

### 14.1 Platform calls

```c
void ym_os_decommit(void* address, size_t size);   /* pages may be dropped; contents are lost */
void ym_os_recommit(void* address, size_t size);   /* before reusing decommitted pages */
```

macOS: decommit maps a fresh anonymous mapping over the range with `mmap(MAP_FIXED)`, and recommit does nothing. Measured on macOS 27 with 64 MiB of touched memory: `MADV_FREE_REUSABLE` drops the physical footprint but leaves the resident size untouched, `MADV_DONTNEED` changes neither, and the `MAP_FIXED` remap drops both. Linux: `madvise(MADV_DONTNEED)` and nothing. Both take page-aligned ranges.

### 14.2 Purging retired spans

- Each segment gets `uint64_t dirty_mask` (owner only): bit i set when slab i is free but its pages are still resident. `ym_segment_return_span` sets the span's bits and marks the retire pending: `segment->retire_time` stays 0 until `ym_heap_purge` stamps it with the check's `now` (lazy stamping saves a clock read per retire; purges can only come later than the delay, never earlier). `ym_segment_take_span` clears the bits of the span it hands out; if any of its slabs is not dirty (decommitted), it calls `ym_os_recommit` on the span first.
- Newly created segments start with `dirty_mask = 0`: their memory comes zeroed from the OS and nothing is resident yet, so they count as decommitted. Recommit of untouched memory is cheap.
- `ym_heap_purge(heap, now, force)` (owner only) walks the heap's segments; for every segment whose `retire_time` is at least `YM_PURGE_DELAY` (1 s) old, or always when `force`, it decommits every maximal run of dirty slabs in one call per run and clears those bits. Fully free segments whose newest retirement is past the delay (any, when forced) beyond the first `YM_SEGMENT_CACHE` (2) are released to the OS.
- The delay was 10 ms at first. With that, a program that frees everything and allocates it again after a pause refaulted every page: `alloc` 16 KiB went from 10 to 237 ns per object in the benchmark, which runs the system allocator between ymalloc repetitions. One second matches the large cache's decay.
- Triggers: the malloc slow path and each slab retirement count in `heap->purge_tick` (counting every owner free slow path made the common free-of-the-last-object case pay for it); every 64th count reads the clock and runs `ym_heap_purge(heap, now, 0)`. Thread exit runs `ym_heap_purge(heap, now, 0)`: not forced, because programs that start threads per task adopt the pooled heap at once and a forced purge made each new thread refault its memory. `ym_collect()` (new public call) runs a forced purge on the calling thread's heap and a forced purge of the large cache.

### 14.3 Large cache

A region entering the large cache keeps its first page (the header) and decommits the rest once it has been cached for `YM_PURGE_DELAY`; the cache's decay, which unmaps a region, is twice that (2 s); the check runs whenever the cache lock is taken. Reusing a decommitted region recommits it. Fresh regions from the OS are already decommitted in this sense. `ym_calloc`'s zeroing rule does not change: only fresh OS regions skip the memset.

### 14.4 Carve cap

A refill carves at least `YM_CARVE_MINIMUM_BLOCKS` (8) blocks, but never more than `YM_CARVE_MAXIMUM_BYTES` (128 KiB) worth, and always at least one block. Every carved block has its first page touched, and that page stays resident until the span retires; with 8 blocks per refill for the 64 KiB to 256 KiB classes in every thread, the webserver replay used 2.5x libmalloc's physical footprint. The cap brings it to 1.35x without slowing 32 KiB allocation (a 64 KiB cap reached parity on footprint but cost 22 % there).
