#if defined(__APPLE__)
#define _DARWIN_C_SOURCE
#else
#define _DEFAULT_SOURCE
#endif

#include "ymalloc.h"

#include <inttypes.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PRODUCER_COUNT 4
#define CONSUMER_COUNT 4
#define QUEUE_CAPACITY 1024

/* Ops per producer; multiplied by argv[1] scale factor. TSan builds divide by 10
   below because the instrumented allocator is far slower. */
static long g_objectsPerProducer = 1000000;

typedef struct QueueEntry
{
    void* pointer;
    size_t size;
    uint64_t tag;
    int sentinel;
} QueueEntry;

static QueueEntry g_queue[QUEUE_CAPACITY];
static size_t g_queueHead;
static size_t g_queueCount;
static pthread_mutex_t g_queueMutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_notFull = PTHREAD_COND_INITIALIZER;
static pthread_cond_t g_notEmpty = PTHREAD_COND_INITIALIZER;
static atomic_int g_producersDone;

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

static int enqueueEntry(QueueEntry entry)
{
    pthread_mutex_lock(&g_queueMutex);
    while (g_queueCount == QUEUE_CAPACITY)
        pthread_cond_wait(&g_notFull, &g_queueMutex);
    size_t tail = (g_queueHead + g_queueCount) % QUEUE_CAPACITY;
    g_queue[tail] = entry;
    g_queueCount++;
    pthread_cond_signal(&g_notEmpty);
    pthread_mutex_unlock(&g_queueMutex);
    return 0;
}

static int dequeueEntry(QueueEntry* entry)
{
    pthread_mutex_lock(&g_queueMutex);
    while (g_queueCount == 0)
        pthread_cond_wait(&g_notEmpty, &g_queueMutex);
    *entry = g_queue[g_queueHead];
    g_queueHead = (g_queueHead + 1) % QUEUE_CAPACITY;
    g_queueCount--;
    pthread_cond_signal(&g_notFull);
    pthread_mutex_unlock(&g_queueMutex);
    return 0;
}

typedef struct WorkerState
{
    uint32_t index;
    int error;
} WorkerState;

static void* producerMain(void* argument)
{
    WorkerState* state = (WorkerState*)argument;
    uint64_t randomState = (uint64_t)(state->index + 1) * 0x9E3779B97F4A7C15ULL + 0xD1B54A32D192ED03ULL;

    for (long i = 0; i < g_objectsPerProducer; i++)
    {
        randomState ^= randomState >> 12;
        randomState ^= randomState << 25;
        randomState ^= randomState >> 27;
        uint64_t randomValue = randomState * 2685821657736338717ULL;
        size_t size = 1 + randomValue % 2048;
        uint64_t tag = makeTag(state->index, (uint64_t)i);
        void* pointer = ym_malloc(size);
        if (pointer == NULL)
        {
            fprintf(stderr, "stress_malloc_producer_consumer: ym_malloc(%zu) returned NULL\n", size);
            state->error = 1;
            break;
        }
        writePattern(pointer, size, tag);
        QueueEntry entry = {pointer, size, tag, 0};
        if (enqueueEntry(entry) != 0)
        {
            state->error = 1;
            break;
        }
    }

    /* Only the last producer to finish enqueues the per-consumer sentinels, so
       no consumer can exit while another producer still wants to enqueue. */
    if (atomic_fetch_add(&g_producersDone, 1) + 1 == PRODUCER_COUNT)
    {
        QueueEntry sentinel = {NULL, 0, 0, 1};
        for (int c = 0; c < CONSUMER_COUNT; c++)
            enqueueEntry(sentinel);
    }
    return NULL;
}

static void* consumerMain(void* argument)
{
    WorkerState* state = (WorkerState*)argument;
    long verified = 0;

    for (;;)
    {
        QueueEntry entry;
        dequeueEntry(&entry);
        if (entry.sentinel)
        {
            /* A sentinel means this consumer is done only once every producer
               finished, so the queue stays drained after that. */
            break;
        }
        /* On corruption keep draining and freeing so the other consumers and
           the producers are never left blocked. */
        if (verifyPattern("consumer", entry.pointer, entry.size, entry.tag) != 0)
            state->error = 1;
        ym_free(entry.pointer);
        verified++;
    }

    state->index = (uint32_t)verified;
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
        g_objectsPerProducer = 1000000 * scale;
    }

#if defined(__has_feature)
#if __has_feature(thread_sanitizer)
    g_objectsPerProducer /= 10;
#endif
#endif

    atomic_store(&g_producersDone, 0);

    WorkerState producerStates[PRODUCER_COUNT];
    WorkerState consumerStates[CONSUMER_COUNT];
    pthread_t producers[PRODUCER_COUNT];
    pthread_t consumers[CONSUMER_COUNT];

    for (uint32_t i = 0; i < PRODUCER_COUNT; i++)
    {
        producerStates[i].index = i;
        producerStates[i].error = 0;
        if (pthread_create(&producers[i], NULL, producerMain, &producerStates[i]) != 0)
        {
            fprintf(stderr, "stress_malloc_producer_consumer: pthread_create failed\n");
            return 1;
        }
    }
    for (uint32_t i = 0; i < CONSUMER_COUNT; i++)
    {
        consumerStates[i].index = 0;
        consumerStates[i].error = 0;
        if (pthread_create(&consumers[i], NULL, consumerMain, &consumerStates[i]) != 0)
        {
            fprintf(stderr, "stress_malloc_producer_consumer: pthread_create failed\n");
            return 1;
        }
    }

    for (uint32_t i = 0; i < PRODUCER_COUNT; i++)
        pthread_join(producers[i], NULL);
    for (uint32_t i = 0; i < CONSUMER_COUNT; i++)
        pthread_join(consumers[i], NULL);

    for (uint32_t i = 0; i < PRODUCER_COUNT; i++)
        if (producerStates[i].error != 0)
            return 1;
    for (uint32_t i = 0; i < CONSUMER_COUNT; i++)
        if (consumerStates[i].error != 0)
            return 1;

    long totalObjects = 0;
    for (uint32_t i = 0; i < CONSUMER_COUNT; i++)
        totalObjects += (long)consumerStates[i].index;
    if (totalObjects != g_objectsPerProducer * PRODUCER_COUNT)
    {
        fprintf(stderr, "corruption: expected %ld objects, verified %ld\n",
                g_objectsPerProducer * PRODUCER_COUNT, totalObjects);
        return 1;
    }

    printf("stress_malloc_producer_consumer: OK %ld objects\n", totalObjects);
    return 0;
}