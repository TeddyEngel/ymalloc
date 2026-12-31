#ifndef YM_PLATFORM_ATOMIC_H
#define YM_PLATFORM_ATOMIC_H

#include <stdatomic.h>

/* Thin wrappers over <stdatomic.h> so every call site states its memory
 * order explicitly. The macro names are lower-case on purpose: they behave
 * like functions. */
#define ym_atomic_load_relaxed(pointer)          atomic_load_explicit((pointer), memory_order_relaxed)
#define ym_atomic_load_acquire(pointer)          atomic_load_explicit((pointer), memory_order_acquire)
#define ym_atomic_store_relaxed(pointer, value)  atomic_store_explicit((pointer), (value), memory_order_relaxed)
#define ym_atomic_store_release(pointer, value)  atomic_store_explicit((pointer), (value), memory_order_release)
#define ym_atomic_exchange_acquire(pointer, value) atomic_exchange_explicit((pointer), (value), memory_order_acquire)
#define ym_atomic_exchange_acq_rel(pointer, value) atomic_exchange_explicit((pointer), (value), memory_order_acq_rel)
#define ym_atomic_cas_weak_release(pointer, expected, desired) atomic_compare_exchange_weak_explicit((pointer), (expected), (desired), memory_order_release, memory_order_relaxed)
#define ym_atomic_cas_weak_acq_rel(pointer, expected, desired) atomic_compare_exchange_weak_explicit((pointer), (expected), (desired), memory_order_acq_rel, memory_order_acquire)
#define ym_atomic_cas_strong_acq_rel(pointer, expected, desired) atomic_compare_exchange_strong_explicit((pointer), (expected), (desired), memory_order_acq_rel, memory_order_acquire)
#define ym_atomic_fetch_add_relaxed(pointer, value) atomic_fetch_add_explicit((pointer), (value), memory_order_relaxed)
#define ym_atomic_fetch_add_acq_rel(pointer, value) atomic_fetch_add_explicit((pointer), (value), memory_order_acq_rel)
#define ym_atomic_fetch_sub_acq_rel(pointer, value) atomic_fetch_sub_explicit((pointer), (value), memory_order_acq_rel)

#endif