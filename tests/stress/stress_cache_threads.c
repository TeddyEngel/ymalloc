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

#define WORKER_COUNT 8
#define CACHE_COUNT 3
#define QUEUE_CAPACITY 4096
#define MAGIC_WORD 0x39C7B41E5A0D2F86ULL

/* Ops per worker; divided by 10 under TSan because the instrumented
 * allocator is far slower. */
static long g_operationsPerWorker = 50000;

static ym_cache_t* g_caches[CACHE_COUNT];
static int g_cacheHasConstructor[CACHE_COUNT];

static atomic_long g_objectsAllocated;
static atomic_long g_destructorFailures;

typedef struct CacheQueueEntry
{
	unsigned cache_index;
	void* pointer;
} CacheQueueEntry;

static CacheQueueEntry g_queue[QUEUE_CAPACITY];
static size_t g_queueHead;
static size_t g_queueCount;
static pthread_mutex_t g_queueMutex = PTHREAD_MUTEX_INITIALIZER;

static void constructorWriteMagic(void* object, size_t size)
{
	(void)size;
	*(uint64_t*)object = MAGIC_WORD;
}

static void destructorCheckMagic(void* object, size_t size)
{
	(void)size;
	if (*(const uint64_t*)object != MAGIC_WORD)
		atomic_fetch_add(&g_destructorFailures, 1);
}

static int enqueueEntry(CacheQueueEntry entry)
{
	pthread_mutex_lock(&g_queueMutex);
	if (g_queueCount == QUEUE_CAPACITY)
	{
		pthread_mutex_unlock(&g_queueMutex);
		return 1;
	}
	size_t tail = (g_queueHead + g_queueCount) % QUEUE_CAPACITY;
	g_queue[tail] = entry;
	g_queueCount++;
	pthread_mutex_unlock(&g_queueMutex);
	return 0;
}

/* Returns 1 when an entry was taken, 0 when the queue was empty. */
static int dequeueEntry(CacheQueueEntry* entry)
{
	pthread_mutex_lock(&g_queueMutex);
	if (g_queueCount == 0)
	{
		pthread_mutex_unlock(&g_queueMutex);
		return 0;
	}
	*entry = g_queue[g_queueHead];
	g_queueHead = (g_queueHead + 1) % QUEUE_CAPACITY;
	g_queueCount--;
	pthread_mutex_unlock(&g_queueMutex);
	return 1;
}

typedef struct WorkerState
{
	uint32_t index;
	int error;
} WorkerState;

/* Frees every queued object this worker can take; objects another worker
 * enqueues later are picked up by that worker or by the final main drain. */
static void drainQueue(void)
{
	CacheQueueEntry entry;
	while (dequeueEntry(&entry))
		ym_cache_free(g_caches[entry.cache_index], entry.pointer);
}

static void* workerMain(void* argument)
{
	WorkerState* state = (WorkerState*)argument;
	uint64_t randomState = (uint64_t)(state->index + 1) * 0x9E3779B97F4A7C15ULL + 0xD1B54A32D192ED03ULL;

	for (long iteration = 0; iteration < g_operationsPerWorker; iteration++)
	{
		randomState ^= randomState >> 12;
		randomState ^= randomState << 25;
		randomState ^= randomState >> 27;
		uint64_t randomValue = randomState * 2685821657736338717ULL;

		unsigned cacheIndex = (unsigned)(randomValue % CACHE_COUNT);
		ym_cache_t* cache = g_caches[cacheIndex];
		void* object = ym_cache_alloc(cache);
		if (object == NULL)
		{
			fprintf(stderr, "stress_cache_threads: ym_cache_alloc returned NULL\n");
			state->error = 1;
			break;
		}
		atomic_fetch_add(&g_objectsAllocated, 1);

		if (g_cacheHasConstructor[cacheIndex])
		{
			if (*(const uint64_t*)object != MAGIC_WORD)
			{
				fprintf(stderr, "stress_cache_threads: magic corrupted on cache %u\n", cacheIndex);
				state->error = 1;
				break;
			}
		}

		if (randomValue & 1)
		{
			CacheQueueEntry entry = { cacheIndex, object };
			/* When the queue is full, help drain it (freeing other
			 * threads' objects) until the enqueue fits. */
			while (enqueueEntry(entry) != 0)
				drainQueue();
		}
		else
		{
			ym_cache_free(cache, object);
		}
	}

	drainQueue();
	return NULL;
}

int main(void)
{
#if defined(__has_feature)
#if __has_feature(thread_sanitizer)
	g_operationsPerWorker /= 10;
#endif
#endif

	g_caches[0] = ym_cache_create("stress_ctor24", 24, 0, constructorWriteMagic, NULL);
	g_caches[1] = ym_cache_create("stress_plain200", 200, 0, NULL, NULL);
	g_caches[2] = ym_cache_create("stress_ctor1000", 1000, 64, constructorWriteMagic, destructorCheckMagic);
	for (int index = 0; index < CACHE_COUNT; index++)
	{
		if (g_caches[index] == NULL)
		{
			fprintf(stderr, "stress_cache_threads: ym_cache_create failed\n");
			return 1;
		}
		g_cacheHasConstructor[index] = (index != 1);
	}

	WorkerState states[WORKER_COUNT];
	pthread_t workers[WORKER_COUNT];
	for (uint32_t index = 0; index < WORKER_COUNT; index++)
	{
		states[index].index = index;
		states[index].error = 0;
		if (pthread_create(&workers[index], NULL, workerMain, &states[index]) != 0)
		{
			fprintf(stderr, "stress_cache_threads: pthread_create failed\n");
			return 1;
		}
	}
	for (uint32_t index = 0; index < WORKER_COUNT; index++)
		pthread_join(workers[index], NULL);

	drainQueue();

	for (uint32_t index = 0; index < WORKER_COUNT; index++)
	{
		if (states[index].error != 0)
			return 1;
	}
	if (atomic_load(&g_destructorFailures) != 0)
	{
		fprintf(stderr, "stress_cache_threads: destructor saw %ld corrupted objects\n",
			(long)atomic_load(&g_destructorFailures));
		return 1;
	}

	for (int index = 0; index < CACHE_COUNT; index++)
		ym_cache_destroy(g_caches[index]);

	printf("stress_cache_threads: OK %ld objects\n", (long)atomic_load(&g_objectsAllocated));
	return 0;
}