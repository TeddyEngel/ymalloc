/* Hang-detecting stress test: one owner thread and four remote freer
 * threads bounce slabs off the full list while remote frees and owner
 * notifications are in flight (docs/DESIGN.md section 6). A watchdog
 * thread aborts when the owner's progress counter stalls for 10 s. */

#if defined(__APPLE__)
#define _DARWIN_C_SOURCE
#else
#define _DEFAULT_SOURCE
#endif

#include "ymalloc.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "heap.h"

#define OBJECT_SIZE 8192
/* Whole spans filled per round so slabs reach the full list and bounce. The
 * span size is derived from the slab's reserved field at run time. */
#define SPANS_PER_ROUND 3
#define FREER_COUNT 4
#define DEFAULT_ROUNDS 20000
#define WATCHDOG_STALE_SECONDS 10

/* Rounds; argv[1] scales it. TSan builds divide by 10 because the
 * instrumented allocator is far slower. */
static long g_rounds = DEFAULT_ROUNDS;

/* Mutex + condvar queue of pointers the owner hands to the freers. The
 * capacity fits every remote object of every round, so a push never
 * blocks in practice. */
static pthread_mutex_t queue_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t queue_condition = PTHREAD_COND_INITIALIZER;
static void** queue_storage;
static size_t queue_capacity;
static size_t queue_count;
static size_t queue_head_index;
static int queue_closed;

/* Progress the watchdog monitors; the owner advances it once per round. */
static _Atomic uint64_t progress_counter;
static _Atomic int watchdog_stop;

static void queuePush(void* object)
{
	pthread_mutex_lock(&queue_mutex);
	while (queue_count == queue_capacity)
		pthread_cond_wait(&queue_condition, &queue_mutex);
	queue_storage[(queue_head_index + queue_count) % queue_capacity] = object;
	queue_count++;
	pthread_cond_signal(&queue_condition);
	pthread_mutex_unlock(&queue_mutex);
}

static void* freerThread(void* value)
{
	(void)value;

	/* Bind this thread's heap so remote frees go through the batching
	 * path and ym_thread_flush does real work. */
	void* anchor = ym_malloc(8);
	if (anchor == NULL)
	{
		fprintf(stderr, "stress_notify_bounce: out of memory\n");
		abort();
	}

	unsigned frees_since_flush = 0;
	for (;;)
	{
		pthread_mutex_lock(&queue_mutex);
		while (queue_count == 0 && !queue_closed)
			pthread_cond_wait(&queue_condition, &queue_mutex);
		if (queue_count == 0 && queue_closed)
		{
			pthread_mutex_unlock(&queue_mutex);
			break;
		}
		void* object = queue_storage[queue_head_index];
		queue_head_index = (queue_head_index + 1) % queue_capacity;
		queue_count--;
		pthread_cond_signal(&queue_condition);
		pthread_mutex_unlock(&queue_mutex);

		ym_free(object);
		frees_since_flush++;
		if (frees_since_flush == 3)
		{
			frees_since_flush = 0;
			ym_thread_flush();
		}
	}

	ym_free(anchor);
	return NULL;
}

static void* watchdogThread(void* value)
{
	(void)value;

	uint64_t last_seen = 0;
	unsigned stale_seconds = 0;
	while (!atomic_load(&watchdog_stop))
	{
		struct timespec sleep_time = { 1, 0 };
		nanosleep(&sleep_time, NULL);
		uint64_t current = atomic_load(&progress_counter);
		if (current == last_seen)
		{
			stale_seconds++;
			if (stale_seconds >= WATCHDOG_STALE_SECONDS)
			{
				fprintf(stderr, "stress_notify_bounce: HANG\n");
				abort();
			}
		}
		else
		{
			stale_seconds = 0;
			last_seen = current;
		}
	}
	return NULL;
}

int main(int argc, char** argv)
{
	if (argc > 1)
	{
		char* end = NULL;
		long scale = strtol(argv[1], &end, 10);
		if (end == NULL || *end != '\0' || scale < 1)
		{
			fprintf(stderr, "usage: %s [scale]\n", argv[0]);
			return 1;
		}
		g_rounds = DEFAULT_ROUNDS * scale;
	}

#if defined(__has_feature)
#if __has_feature(thread_sanitizer)
	g_rounds /= 10;
	if (g_rounds < 1)
		g_rounds = 1;
#endif
#endif

	/* Derive the span size from the slab's reserved field so each round
	 * fills whole spans and slabs reach the full list. */
	void* probe = ym_malloc(OBJECT_SIZE);
	if (probe == NULL)
	{
		fprintf(stderr, "stress_notify_bounce: out of memory\n");
		return 1;
	}
	uint32_t span_size = ym_slab_of(ym_segment_of(probe), probe)->reserved;
	ym_free(probe);

	long objects_per_round = (long)SPANS_PER_ROUND * span_size;
	long remote_per_round = objects_per_round / 2;

	queue_capacity = (size_t)g_rounds * (size_t)remote_per_round;
	queue_storage = calloc(queue_capacity, sizeof(void*));
	if (queue_storage == NULL)
	{
		fprintf(stderr, "stress_notify_bounce: out of memory\n");
		return 1;
	}

	pthread_t watchdog;
	if (pthread_create(&watchdog, NULL, watchdogThread, NULL) != 0)
	{
		fprintf(stderr, "stress_notify_bounce: pthread_create failed\n");
		return 1;
	}

	pthread_t freers[FREER_COUNT];
	for (int index = 0; index < FREER_COUNT; index++)
	{
		if (pthread_create(&freers[index], NULL, freerThread, NULL) != 0)
		{
			fprintf(stderr, "stress_notify_bounce: pthread_create failed\n");
			return 1;
		}
	}

	void** objects = malloc((size_t)objects_per_round * sizeof(void*));
	if (objects == NULL)
	{
		fprintf(stderr, "stress_notify_bounce: out of memory\n");
		return 1;
	}

	for (long round = 0; round < g_rounds; round++)
	{
		for (long index = 0; index < objects_per_round; index++)
		{
			objects[index] = ym_malloc(OBJECT_SIZE);
			if (objects[index] == NULL)
			{
				fprintf(stderr, "stress_notify_bounce: out of memory\n");
				return 1;
			}
		}

		/* Hand every other object to a freer (alternating slabs) and free
		 * the rest locally, interleaved: this bounces slabs off the full
		 * list while remote frees and notifications are in flight. */
		for (long index = 0; index < objects_per_round; index++)
		{
			if ((index & 1) == 0)
				queuePush(objects[index]);
			else
				ym_free(objects[index]);
		}

		atomic_fetch_add(&progress_counter, 1);
	}

	pthread_mutex_lock(&queue_mutex);
	queue_closed = 1;
	pthread_cond_broadcast(&queue_condition);
	pthread_mutex_unlock(&queue_mutex);

	for (int index = 0; index < FREER_COUNT; index++)
		pthread_join(freers[index], NULL);

	atomic_store(&watchdog_stop, 1);
	pthread_join(watchdog, NULL);

	/* Every object is freed by now; no full-list slab may hold free
	 * blocks. */
	ym_heap_t* heap = ym_heap_thread();
	for (unsigned class_index = 0; class_index < YM_CLASS_LIMIT; class_index++)
	{
		for (ym_slab_t* slab = heap->queues[class_index].full; slab != NULL; slab = slab->next)
		{
			if (slab->in_full && slab->free != NULL)
			{
				fprintf(stderr, "stress_notify_bounce: full slab with free blocks in class %u\n", class_index);
				return 1;
			}
		}
	}

	free(objects);
	printf("stress_notify_bounce: OK %ld rounds\n", g_rounds);
	return 0;
}