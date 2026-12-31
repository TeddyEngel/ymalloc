#if defined(__APPLE__)
#define _DARWIN_C_SOURCE
#else
#define _DEFAULT_SOURCE
#endif

#include "ymalloc.h"
#include "heap.h"

#include <inttypes.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define THREADS_PER_ROUND 8
#define OBJECTS_PER_THREAD 2000
/* Rounds; multiplied by argv[1] scale factor. TSan builds divide by 10 below
   because the instrumented allocator is far slower. */
static long g_rounds = 200;

typedef struct WorkerSlot
{
    void* pointers[OBJECTS_PER_THREAD];
    size_t sizes[OBJECTS_PER_THREAD];
    uint64_t tags[OBJECTS_PER_THREAD];
    int error;
} WorkerSlot;

static WorkerSlot g_workers[THREADS_PER_ROUND];

/* pthread_barrier is unavailable on macOS, so this is a simple counting
   barrier built from a mutex and two condition variables. */
typedef struct SimpleBarrier
{
    pthread_mutex_t mutex;
    pthread_cond_t condition;
    int count;
    int generation;
    int waiting;
} SimpleBarrier;

static void barrierInit(SimpleBarrier* barrier, int partyCount)
{
    pthread_mutex_init(&barrier->mutex, NULL);
    pthread_cond_init(&barrier->condition, NULL);
    barrier->count = partyCount;
    barrier->generation = 0;
    barrier->waiting = 0;
}

static void barrierWait(SimpleBarrier* barrier)
{
    pthread_mutex_lock(&barrier->mutex);
    int currentGeneration = barrier->generation;
    barrier->waiting++;
    if (barrier->waiting == barrier->count)
    {
        barrier->waiting = 0;
        barrier->generation++;
        pthread_cond_broadcast(&barrier->condition);
    }
    else
    {
        while (barrier->generation == currentGeneration)
            pthread_cond_wait(&barrier->condition, &barrier->mutex);
    }
    pthread_mutex_unlock(&barrier->mutex);
}

static uint64_t makeTag(uint32_t threadIndex, uint64_t sequence)
{
    return ((uint64_t)threadIndex << 48) ^ sequence ^ 0x9E3779B97F4A7C15ULL;
}

static void writePattern(void* pointer, size_t size, uint64_t tag)
{
    size_t edge = size < 8 ? size : 8;
    memcpy(pointer, &tag, edge);
    memcpy((uint8_t*)pointer + size - edge, &tag, edge);
    if (size <= 256)
    {
        size_t middleStart = edge;
        size_t middleEnd = size - edge;
        if (middleEnd > middleStart)
            memset((uint8_t*)pointer + middleStart, (int)(uint8_t)tag, middleEnd - middleStart);
    }
}

/* Verifies every byte exactly once with its final expected value. For sizes
   8..15 the head and tail regions overlap, so the tail region is checked
   first and the head check only covers the head-only prefix. */
static int verifyPattern(const char* what, void* pointer, size_t size, uint64_t tag)
{
    const uint8_t* bytes = (const uint8_t*)pointer;
    size_t edge = size < 8 ? size : 8;

    for (size_t i = 0; i < edge; i++)
    {
        size_t offset = size - edge + i;
        uint8_t expected = (uint8_t)(tag >> (8 * i));
        if (bytes[offset] != expected)
        {
            fprintf(stderr, "corruption: %s tail mismatch at byte %zu (size %zu, tag %" PRIu64 ", got %02x)\n",
                    what, offset, size, tag, bytes[offset]);
            return 1;
        }
    }

    size_t headOnly = size > edge ? size - edge : 0;
    if (headOnly > edge)
        headOnly = edge;
    for (size_t i = 0; i < headOnly; i++)
    {
        uint8_t expected = (uint8_t)(tag >> (8 * i));
        if (bytes[i] != expected)
        {
            fprintf(stderr, "corruption: %s head mismatch at byte %zu (size %zu, tag %" PRIu64 ", got %02x)\n",
                    what, i, size, tag, bytes[i]);
            return 1;
        }
    }

    if (size <= 256)
    {
        for (size_t i = edge; i + edge < size; i++)
        {
            if (bytes[i] != (uint8_t)tag)
            {
                fprintf(stderr, "corruption: %s body mismatch at byte %zu (size %zu, tag %" PRIu64 ")\n",
                        what, i, size, tag);
                return 1;
            }
        }
    }
    return 0;
}

typedef struct ThreadArgument
{
    uint32_t index;
    SimpleBarrier* barrier;
} ThreadArgument;

static void* threadMain(void* argument)
{
    ThreadArgument* threadArgument = (ThreadArgument*)argument;
    uint32_t index = threadArgument->index;
    WorkerSlot* slot = &g_workers[index];
    uint32_t nextIndex = (index + 1) % THREADS_PER_ROUND;
    WorkerSlot* nextSlot = &g_workers[nextIndex];
    uint64_t randomState = (uint64_t)(index + 1) * 0x9E3779B97F4A7C15ULL + 0xD1B54A32D192ED03ULL;

    for (int i = 0; i < OBJECTS_PER_THREAD; i++)
    {
        randomState ^= randomState >> 12;
        randomState ^= randomState << 25;
        randomState ^= randomState >> 27;
        uint64_t randomValue = randomState * 2685821657736338717ULL;
        size_t size = 1 + randomValue % 4096;
        uint64_t tag = makeTag(index, (uint64_t)i);
        void* pointer = ym_malloc(size);
        if (pointer == NULL)
        {
            fprintf(stderr, "stress_malloc_thread_churn: ym_malloc(%zu) returned NULL\n", size);
            slot->error = 1;
            break;
        }
        writePattern(pointer, size, tag);
        slot->pointers[i] = pointer;
        slot->sizes[i] = size;
        slot->tags[i] = tag;
    }

    /* Workers must still reach both barriers after an error, or the surviving
       threads would block forever; NULL slots are skipped below. */
    barrierWait(threadArgument->barrier);

    for (int i = OBJECTS_PER_THREAD / 2; i < OBJECTS_PER_THREAD; i++)
    {
        if (nextSlot->pointers[i] == NULL)
            continue;
        if (verifyPattern("churn cross", nextSlot->pointers[i], nextSlot->sizes[i], nextSlot->tags[i]) != 0)
        {
            slot->error = 1;
            continue;
        }
        ym_free(nextSlot->pointers[i]);
        nextSlot->pointers[i] = NULL;
    }

    barrierWait(threadArgument->barrier);

    for (int i = 0; i < OBJECTS_PER_THREAD / 2; i++)
    {
        if (slot->pointers[i] == NULL)
            continue;
        if (verifyPattern("churn own", slot->pointers[i], slot->sizes[i], slot->tags[i]) != 0)
        {
            slot->error = 1;
            continue;
        }
        ym_free(slot->pointers[i]);
        slot->pointers[i] = NULL;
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
        g_rounds = 200 * scale;
    }

#if defined(__has_feature)
#if __has_feature(thread_sanitizer)
    g_rounds /= 10;
#endif
#endif

    for (long round = 0; round < g_rounds; round++)
    {
        SimpleBarrier barrier;
        barrierInit(&barrier, THREADS_PER_ROUND);
        ThreadArgument arguments[THREADS_PER_ROUND];
        pthread_t threads[THREADS_PER_ROUND];

        for (uint32_t i = 0; i < THREADS_PER_ROUND; i++)
        {
            memset(&g_workers[i], 0, sizeof(g_workers[i]));
            arguments[i].index = i;
            arguments[i].barrier = &barrier;
            if (pthread_create(&threads[i], NULL, threadMain, &arguments[i]) != 0)
            {
                fprintf(stderr, "stress_malloc_thread_churn: pthread_create failed\n");
                return 1;
            }
        }
        for (uint32_t i = 0; i < THREADS_PER_ROUND; i++)
        {
            pthread_join(threads[i], NULL);
            if (g_workers[i].error != 0)
                return 1;
        }
        pthread_mutex_destroy(&barrier.mutex);
        pthread_cond_destroy(&barrier.condition);
    }

    for (int i = 0; i < 1000; i++)
    {
        void* pointer = ym_malloc(64);
        if (pointer == NULL)
        {
            fprintf(stderr, "stress_malloc_thread_churn: final ym_malloc returned NULL\n");
            return 1;
        }
        ym_free(pointer);
    }

    size_t heapCount = ym_heap_debug_created_count();
    if (heapCount > 9)
    {
        fprintf(stderr, "stress_malloc_thread_churn: too many heaps created (%zu)\n", heapCount);
        return 1;
    }

    printf("stress_malloc_thread_churn: OK %ld rounds %zu heaps\n", g_rounds, heapCount);
    return 0;
}