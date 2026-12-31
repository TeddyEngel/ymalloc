#if defined(__APPLE__)
#define _DARWIN_C_SOURCE
#else
#define _DEFAULT_SOURCE
#endif

#include "ymalloc.h"

#include <inttypes.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Reproduces the production case: owner threads keep allocating and
 * publishing objects while freer threads pop and free those very objects,
 * with no barrier between the two waves. Every allocation is checked against
 * a global live set so a double allocation is caught the moment it happens. */

#define OWNER_COUNT 8
#define FREER_COUNT 8
#define QUEUE_CAPACITY 4096
/* 8 owners * 25000 objects = 200000 objects per round. */
#define OBJECTS_PER_OWNER_PER_ROUND 25000
#define LIVE_SET_CAPACITY (1u << 20)
#define LIVE_SET_MASK (LIVE_SET_CAPACITY - 1)

/* Rounds; the argv[1] scale multiplies this. TSan builds divide by 10
 * below because the instrumented allocator is far slower. */
static long g_rounds = 50;

/* One queued object handed from an owner to a freer. */
typedef struct QueueEntry
{
    void* pointer;
    size_t size;
    uint64_t tag;
    uint32_t ownerId;
} QueueEntry;

static uint64_t makeTag(uint32_t ownerId, uint64_t sequence)
{
    /* 32-bit owner id in the high half, sequence in the low half. */
    return ((uint64_t)ownerId << 32) | (sequence & 0xFFFFFFFFu);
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
 * 8..15 the head and tail regions overlap, so the tail region is checked
 * first and the head check only covers the head-only prefix. */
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

/* xorshift64* PRNG state held per thread. */
static uint64_t nextRandom(uint64_t* state)
{
    uint64_t value = *state;
    value ^= value >> 12;
    value ^= value << 25;
    value ^= value >> 27;
    *state = value;
    return value * 2685821657736338717ULL;
}

/* Size between 16 and 2048 bytes inclusive. */
static size_t pickSize(uint64_t randomValue)
{
    return 16 + (size_t)(randomValue % (2048 - 16 + 1));
}

/* Global live set: open-addressing hash set of every live pointer, guarded by
 * its own mutex. Insert on malloc (duplicate means double allocation), remove
 * right before free. Linear probing with tombstones and backward-shift
 * deletion so lookups stay correct after removals. */
#define LIVE_TOMBSTONE ((void*)(uintptr_t)1)

static void* g_liveSet[LIVE_SET_CAPACITY];
static pthread_mutex_t g_liveSetMutex = PTHREAD_MUTEX_INITIALIZER;

static size_t hashPointer(const void* pointer)
{
    uint64_t value = (uint64_t)(uintptr_t)pointer >> 4;
    value *= 0x9E3779B97F4A7C15ULL;
    value ^= value >> 32;
    return (size_t)(value & LIVE_SET_MASK);
}

static void liveSetInsert(const void* pointer, uint32_t threadId, size_t size)
{
    pthread_mutex_lock(&g_liveSetMutex);
    size_t index = hashPointer(pointer);
    size_t firstTombstone = LIVE_SET_CAPACITY;
    for (size_t probe = 0; probe < LIVE_SET_CAPACITY; probe++)
    {
        void* slot = g_liveSet[index];
        if (slot == NULL)
        {
            size_t target = (firstTombstone != LIVE_SET_CAPACITY) ? firstTombstone : index;
            g_liveSet[target] = (void*)pointer;
            pthread_mutex_unlock(&g_liveSetMutex);
            return;
        }
        if (slot == LIVE_TOMBSTONE)
        {
            if (firstTombstone == LIVE_SET_CAPACITY)
                firstTombstone = index;
        }
        else if (slot == pointer)
        {
            pthread_mutex_unlock(&g_liveSetMutex);
            fprintf(stderr, "DOUBLE ALLOCATION %p size %zu thread %u\n", pointer, size, threadId);
            exit(1);
        }
        index = (index + 1) & LIVE_SET_MASK;
    }

    /* Full wrap: either place into a tombstone or the table is truly full. */
    if (firstTombstone != LIVE_SET_CAPACITY)
    {
        g_liveSet[firstTombstone] = (void*)pointer;
        pthread_mutex_unlock(&g_liveSetMutex);
        return;
    }
    pthread_mutex_unlock(&g_liveSetMutex);
    fprintf(stderr, "live set overflow at %p (capacity %u)\n", pointer, LIVE_SET_CAPACITY);
    exit(1);
}

static void liveSetRemove(const void* pointer)
{
    pthread_mutex_lock(&g_liveSetMutex);
    size_t index = hashPointer(pointer);
    size_t slot = LIVE_SET_CAPACITY;
    for (size_t probe = 0; probe < LIVE_SET_CAPACITY; probe++)
    {
        void* value = g_liveSet[index];
        if (value == NULL)
            break;
        if (value == pointer)
        {
            slot = index;
            break;
        }
        index = (index + 1) & LIVE_SET_MASK;
    }
    if (slot == LIVE_SET_CAPACITY)
    {
        pthread_mutex_unlock(&g_liveSetMutex);
        fprintf(stderr, "live set: %p not present at free time\n", pointer);
        exit(1);
    }

    g_liveSet[slot] = LIVE_TOMBSTONE;
    /* Backward-shift deletion: pull successors back while the deleted slot
     * lies on their probe path, i.e. slot is in [natural, next) circularly. */
    for (;;)
    {
        size_t next = (slot + 1) & LIVE_SET_MASK;
        void* value = g_liveSet[next];
        if (value == NULL || value == LIVE_TOMBSTONE)
            break;
        size_t natural = hashPointer(value);
        size_t deletedSpan = (slot - natural) & LIVE_SET_MASK;
        size_t pathSpan = (next - natural) & LIVE_SET_MASK;
        if (deletedSpan >= pathSpan)
            break;
        g_liveSet[slot] = value;
        g_liveSet[next] = LIVE_TOMBSTONE;
        slot = next;
    }
    pthread_mutex_unlock(&g_liveSetMutex);
}

/* Lock-protected shared queue: mutex + array ring of QUEUE_CAPACITY entries. */
static QueueEntry g_queue[QUEUE_CAPACITY];
static size_t g_queueHead;
static size_t g_queueCount;
static size_t g_pushTotal;
static size_t g_popTotal;
static pthread_mutex_t g_queueMutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_queueCond = PTHREAD_COND_INITIALIZER;
static atomic_uint g_ownersFinished;
static atomic_int g_ownersDone;

static void queuePush(QueueEntry entry)
{
    pthread_mutex_lock(&g_queueMutex);
    while (g_queueCount == QUEUE_CAPACITY)
        pthread_cond_wait(&g_queueCond, &g_queueMutex);
    size_t tail = (g_queueHead + g_queueCount) % QUEUE_CAPACITY;
    g_queue[tail] = entry;
    g_queueCount++;
    g_pushTotal++;
    pthread_cond_signal(&g_queueCond);
    pthread_mutex_unlock(&g_queueMutex);
}

/* Returns 0 when the queue is empty and all owners are done. */
static int queuePop(QueueEntry* entry)
{
    pthread_mutex_lock(&g_queueMutex);
    while (g_queueCount == 0)
    {
        if (atomic_load(&g_ownersDone))
        {
            pthread_mutex_unlock(&g_queueMutex);
            return 0;
        }
        pthread_cond_wait(&g_queueCond, &g_queueMutex);
    }
    *entry = g_queue[g_queueHead];
    g_queueHead = (g_queueHead + 1) % QUEUE_CAPACITY;
    g_queueCount--;
    g_popTotal++;
    pthread_cond_signal(&g_queueCond);
    pthread_mutex_unlock(&g_queueMutex);

    /* Sanity-check the popped record; a stale or overwritten ring slot means
     * the queue state itself was corrupted. */
    if (entry->pointer == NULL || entry->size < 16 || entry->size > 2048 || entry->ownerId >= OWNER_COUNT)
    {
        fprintf(stderr, "RING CORRUPTION: popped pointer=%p size=%zu owner=%u (head=%zu count=%zu pushed=%zu popped=%zu)\n",
                entry->pointer, entry->size, entry->ownerId, g_queueHead, g_queueCount, g_pushTotal, g_popTotal);
        exit(1);
    }
    return 1;
}

typedef struct OwnerState
{
    uint32_t index;
    uint64_t randomState;
    uint64_t published;
    int error;
} OwnerState;

static void* ownerMain(void* argument)
{
    OwnerState* state = (OwnerState*)argument;

    uint64_t sequence = 0;
    for (long round = 0; round < g_rounds && state->error == 0; round++)
    {
        for (int object = 0; object < OBJECTS_PER_OWNER_PER_ROUND; object++)
        {
            uint64_t randomValue = nextRandom(&state->randomState);
            size_t size = pickSize(randomValue);
            uint64_t tag = makeTag(state->index, sequence++);
            void* pointer = ym_malloc(size);
            if (pointer == NULL)
            {
                fprintf(stderr, "stress_remote_concurrent: ym_malloc(%zu) returned NULL\n", size);
                state->error = 1;
                break;
            }
            liveSetInsert(pointer, state->index, size);
            writePattern(pointer, size, tag);

            QueueEntry entry;
            entry.pointer = pointer;
            entry.size = size;
            entry.tag = tag;
            entry.ownerId = state->index;
            queuePush(entry);
            state->published++;

            /* Interleaved local alloc/free wave so owners also churn their
             * own slabs while freers are freeing published objects. */
            if ((object & 15) == 0)
            {
                size_t localSize = pickSize(randomValue / 7);
                uint64_t localTag = makeTag(state->index, sequence++);
                void* local = ym_malloc(localSize);
                if (local == NULL)
                {
                    fprintf(stderr, "stress_remote_concurrent: local ym_malloc(%zu) returned NULL\n", localSize);
                    state->error = 1;
                    break;
                }
                liveSetInsert(local, state->index, localSize);
                writePattern(local, localSize, localTag);
                if (verifyPattern("local", local, localSize, localTag) != 0)
                {
                    state->error = 1;
                    break;
                }
                liveSetRemove(local);
                ym_free(local);
            }
        }
    }

    /* Freers may only stop once EVERY owner is done: a single flag set by
     * the first finished owner lets freers exit while a later owner is
     * still pushing, which deadlocks that owner on a full queue. */
    unsigned finished = atomic_fetch_add(&g_ownersFinished, 1) + 1;
    if (finished == OWNER_COUNT)
    {
        pthread_mutex_lock(&g_queueMutex);
        atomic_store(&g_ownersDone, 1);
        pthread_cond_broadcast(&g_queueCond);
        pthread_mutex_unlock(&g_queueMutex);
    }
    return NULL;
}

typedef struct FreerState
{
    uint64_t freed;
    int error;
} FreerState;

static void* freerMain(void* argument)
{
    FreerState* state = (FreerState*)argument;

    for (;;)
    {
        QueueEntry entry;
        if (queuePop(&entry) == 0)
            break;
        if (verifyPattern("remote", entry.pointer, entry.size, entry.tag) != 0)
        {
            state->error = 1;
            break;
        }
        liveSetRemove(entry.pointer);
        ym_free(entry.pointer);
        state->freed++;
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
        g_rounds = 50 * scale;
    }

#if defined(__has_feature)
#if __has_feature(thread_sanitizer)
    g_rounds /= 10;
#endif
#endif

    OwnerState owners[OWNER_COUNT];
    FreerState freers[FREER_COUNT];
    pthread_t ownerThreads[OWNER_COUNT];
    pthread_t freerThreads[FREER_COUNT];

    for (uint32_t i = 0; i < OWNER_COUNT; i++)
    {
        owners[i].index = i;
        owners[i].randomState = (uint64_t)(i + 1) * 0x9E3779B97F4A7C15ULL + 0xD1B54A32D192ED03ULL;
        owners[i].published = 0;
        owners[i].error = 0;
        if (pthread_create(&ownerThreads[i], NULL, ownerMain, &owners[i]) != 0)
        {
            fprintf(stderr, "stress_remote_concurrent: pthread_create(owner) failed\n");
            return 1;
        }
    }
    for (uint32_t i = 0; i < FREER_COUNT; i++)
    {
        freers[i].freed = 0;
        freers[i].error = 0;
        if (pthread_create(&freerThreads[i], NULL, freerMain, &freers[i]) != 0)
        {
            fprintf(stderr, "stress_remote_concurrent: pthread_create(freer) failed\n");
            return 1;
        }
    }

    for (uint32_t i = 0; i < OWNER_COUNT; i++)
        pthread_join(ownerThreads[i], NULL);
    for (uint32_t i = 0; i < FREER_COUNT; i++)
        pthread_join(freerThreads[i], NULL);

    uint64_t totalPublished = 0;
    uint64_t totalFreed = 0;
    for (uint32_t i = 0; i < OWNER_COUNT; i++)
    {
        if (owners[i].error != 0)
            return 1;
        totalPublished += owners[i].published;
    }
    for (uint32_t i = 0; i < FREER_COUNT; i++)
    {
        if (freers[i].error != 0)
            return 1;
        totalFreed += freers[i].freed;
    }
    if (totalPublished != totalFreed)
    {
        fprintf(stderr, "corruption: published %" PRIu64 " but freed %" PRIu64 " (ring pushed %zu popped %zu)\n",
                totalPublished, totalFreed, g_pushTotal, g_popTotal);
        return 1;
    }

    printf("stress_remote_concurrent: OK %ld rounds, %" PRIu64 " objects\n", g_rounds, totalPublished);
    return 0;
}