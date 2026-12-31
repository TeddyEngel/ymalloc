#ifndef YM_BENCH_THREADS_H
#define YM_BENCH_THREADS_H

#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>

/* Single-producer single-consumer ring of void pointers. One thread pushes
 * and one thread pops; capacity must be a power of two. Head and tail live
 * on separate cache lines. */
typedef struct ym_bench_spsc_ring_s
{
	_Alignas(128) _Atomic size_t head;
	char padding_head[120];
	_Alignas(128) _Atomic size_t tail;
	char padding_tail[120];
	void** slots; /* written by the producer before the release store of tail */
	size_t capacity; /* fixed after initialize, power of two */
} ym_bench_spsc_ring_t;

/* Allocates the slot array. Returns 0 on success, -1 when capacity is 0,
 * not a power of two, or memory allocation fails. */
int ym_bench_spsc_ring_initialize(ym_bench_spsc_ring_t* ring, size_t capacity);

void ym_bench_spsc_ring_destroy(ym_bench_spsc_ring_t* ring);

/* Pushes pointer when the ring is not full. Returns 1 on success, 0 when
 * full. */
int ym_bench_spsc_ring_push(ym_bench_spsc_ring_t* ring, void* pointer);

/* Pops the oldest pointer, or NULL when the ring is empty. */
void* ym_bench_spsc_ring_pop(ym_bench_spsc_ring_t* ring);

/* Starts thread_count threads, each running thread_main with
 * (char*)arguments + i * argument_size. The threads wait at a start barrier
 * so the timer starts when all threads are ready, and the returned value is
 * the elapsed nanoseconds from that point until the last thread finished. */
uint64_t ym_bench_run_threads(unsigned thread_count, void* (*thread_main)(void*),
	void* arguments, size_t argument_size);

#endif /* YM_BENCH_THREADS_H */