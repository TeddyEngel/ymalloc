# Research notes: macOS malloc zone, interposing, TLS, fork

Collected Dec 2026 from pinned mimalloc, jemalloc, libmalloc, xnu and libpthread sources. Reference material for session 4.

Sources pinned: mimalloc `v3.1.5` = `dfa50c37d951128b1e77167dd9291081aa88eea4`, mimalloc `v2.1.7` = `8c532c32c3c96e5ba1f2283e032f69ead8add00f`, jemalloc `5.3.0` = `54eaed1d8b56b1aa528be3bdd1877e59c56fa90c`, Apple `libmalloc-812.100.31` = `c49dafa25f1efe8607701ae6014a663ad2ee437f`, `xnu-12377.1.9` = `f6217f891ac0bb64f3d375211650a4c1ff8ca1ea`, `libpthread-539` = `42d026df5b07825070f60134b980a1ec2552dfee`.

---

# 1. malloc_zone_t and malloc_introspection_t

## Authoritative layout (Apple, current)

[libmalloc `include/malloc/malloc.h#L124-L246`](https://github.com/apple-oss-distributions/libmalloc/blob/c49dafa25f1efe8607701ae6014a663ad2ee437f/include/malloc/malloc.h#L124-L246). Field order, with the version that introduced each:

```c
typedef struct _malloc_zone_t {
	void *reserved1;                 /* RESERVED FOR CFAllocator DO NOT USE */
	void *reserved2;                 /* RESERVED FOR CFAllocator DO NOT USE */
	size_t   (*size)(struct _malloc_zone_t *zone, const void *ptr);
	void *   (*malloc)(struct _malloc_zone_t *zone, size_t size);
	void *   (*calloc)(struct _malloc_zone_t *zone, size_t num_items, size_t size);
	void *   (*valloc)(struct _malloc_zone_t *zone, size_t size);
	void     (*free)(struct _malloc_zone_t *zone, void *ptr);
	void *   (*realloc)(struct _malloc_zone_t *zone, void *ptr, size_t size);
	void     (*destroy)(struct _malloc_zone_t *zone);
	const char *zone_name;
	unsigned (*batch_malloc)(struct _malloc_zone_t *, size_t, void **results, unsigned num_requested);
	void     (*batch_free)(struct _malloc_zone_t *, void **to_be_freed, unsigned num_to_be_freed);
	struct malloc_introspection_t *introspect;
	unsigned version;
	void *   (*memalign)(struct _malloc_zone_t *, size_t alignment, size_t size);          /* >= 5 */
	void     (*free_definite_size)(struct _malloc_zone_t *, void *ptr, size_t size);       /* >= 6 */
	size_t   (*pressure_relief)(struct _malloc_zone_t *, size_t goal);                     /* >= 8 */
	boolean_t (*claimed_address)(struct _malloc_zone_t *, void *ptr);                      /* >= 10 */
	void     (*try_free_default)(struct _malloc_zone_t *, void *ptr);                      /* >= 13, libmalloc-internal only */
	void *   (*malloc_with_options)(struct _malloc_zone_t *, size_t align, size_t size, uint64_t options); /* >= 15 */
	void *   (*malloc_type_malloc)(struct _malloc_zone_t *, size_t, malloc_type_id_t);     /* >= 16 */
	void *   (*malloc_type_calloc)(struct _malloc_zone_t *, size_t, size_t, malloc_type_id_t);
	void *   (*malloc_type_realloc)(struct _malloc_zone_t *, void *, size_t, malloc_type_id_t);
	void *   (*malloc_type_memalign)(struct _malloc_zone_t *, size_t, size_t, malloc_type_id_t);
	void *   (*malloc_type_malloc_with_options)(struct _malloc_zone_t *, size_t, size_t, uint64_t, malloc_type_id_t);
} malloc_zone_t;
```

## Which callbacks are mandatory

Apple states the rule explicitly at [`malloc.h#L654-L694`](https://github.com/apple-oss-distributions/libmalloc/blob/c49dafa25f1efe8607701ae6014a663ad2ee437f/include/malloc/malloc.h#L654-L694):

```c
// Zone functions are optional unless specified otherwise above. Calling a zone
// function requires two checks:
//  * Check zone version to ensure zone struct is large enough to include the member.
//  * Check that the function pointer is not null.
```

Practically, for a zone you declare at `version = 10`:

| Field | Required | Notes |
|---|---|---|
| `size` | yes | Must be fast and must return 0 for pointers you do not own. Called on arbitrary pointers by `find_registered_zone`. |
| `malloc`, `calloc`, `valloc`, `free`, `realloc` | yes | `valloc` must be page aligned (16384 on arm64 macOS). |
| `destroy` | yes (non-NULL) | Can be a no-op; `malloc_destroy_zone` calls it unconditionally. |
| `zone_name` | yes | Used by `malloc_get_zone_name`, and by jemalloc's "is the default still `DefaultMallocZone`" check. |
| `batch_malloc`, `batch_free` | optional | Header: "Optional batch callbacks; these may be NULL". Both mimalloc and jemalloc implement them as trivial loops. |
| `introspect` | yes | Dereferenced unconditionally during fork (`zone->introspect->force_lock`). |
| `version` | yes | Declares how many fields are present. |
| `memalign` | optional (v>=5) | `posix_memalign`/`aligned_alloc` route here. |
| `free_definite_size` | optional (v>=6) | `find_zone_and_free` prefers it when `version >= 6 && free_definite_size != NULL`. |
| `pressure_relief` | optional (v>=8) | |
| `claimed_address` | optional (v>=10) | False positives allowed, false negatives not. |
| `try_free_default` | do not set | Header says libmalloc-internal zone 0 only. |
| `malloc_type_*` | mandatory only at v>=16 | Stay below 16 and libmalloc handles typed allocation for you (see §6). |

## Introspection struct

[libmalloc `malloc.h#L552-L576`](https://github.com/apple-oss-distributions/libmalloc/blob/c49dafa25f1efe8607701ae6014a663ad2ee437f/include/malloc/malloc.h#L552-L576):

```c
typedef struct malloc_introspection_t {
	kern_return_t (*enumerator)(task_t, void *, unsigned type_mask, vm_address_t zone_address,
	                            memory_reader_t, vm_range_recorder_t);
	size_t    (*good_size)(malloc_zone_t *zone, size_t size);
	boolean_t (*check)(malloc_zone_t *zone);
	void      (*print)(malloc_zone_t *zone, boolean_t verbose);
	void      (*log)(malloc_zone_t *zone, void *address);
	void      (*force_lock)(malloc_zone_t *zone);
	void      (*force_unlock)(malloc_zone_t *zone);
	void      (*statistics)(malloc_zone_t *zone, malloc_statistics_t *stats);
	boolean_t (*zone_locked)(malloc_zone_t *zone);
	/* version >= 7 */
	boolean_t (*enable_discharge_checking)(malloc_zone_t *zone);
	void      (*disable_discharge_checking)(malloc_zone_t *zone);
	void      (*discharge)(malloc_zone_t *zone, void *memory);
#ifdef __BLOCKS__
	void      (*enumerate_discharged_pointers)(malloc_zone_t *zone, void (^)(void *memory, void *info));
#else
	void      *enumerate_unavailable_without_blocks;
#endif
	void      (*reinit_lock)(malloc_zone_t *zone);   /* >= 9, called from atfork_child */
	void      (*print_task)(task_t, unsigned level, vm_address_t, memory_reader_t, print_task_printer_t); /* >= 11 */
	void      (*task_statistics)(task_t, vm_address_t, memory_reader_t, malloc_statistics_t *); /* >= 12 */
	unsigned  zone_type;  /* >= 14, mandatory, set 0 */
} malloc_introspection_t;
```

`enumerator`, `good_size`, `check`, `print`, `log`, `force_lock`, `force_unlock`, `statistics`, `zone_locked` must all be non-NULL: `_malloc_lock_all` / `_malloc_unlock_all` / `_malloc_reinit_lock_all` call `force_lock`, `force_unlock`, and `reinit_lock` with no NULL check ([`malloc.c#L3645-L3716`](https://github.com/apple-oss-distributions/libmalloc/blob/c49dafa25f1efe8607701ae6014a663ad2ee437f/src/malloc.c#L3645-L3716)). `malloc_good_size()` calls `zone->introspect->good_size(zone, size)` with no NULL check either ([`malloc.c#L2915-L2920`](https://github.com/apple-oss-distributions/libmalloc/blob/c49dafa25f1efe8607701ae6014a663ad2ee437f/src/malloc.c#L2915-L2920)).

`reinit_lock` is only consulted when `zone->version >= 9` ([`malloc.c#L3706-L3710`](https://github.com/apple-oss-distributions/libmalloc/blob/c49dafa25f1efe8607701ae6014a663ad2ee437f/src/malloc.c#L3706-L3710)).

## Reference initializers

mimalloc, static initializer, [`src/prim/osx/alloc-override-zone.c#L191-L238`](https://github.com/microsoft/mimalloc/blob/dfa50c37d951128b1e77167dd9291081aa88eea4/src/prim/osx/alloc-override-zone.c#L191-L238):

```c
static malloc_introspection_t mi_introspect = {
  .enumerator = &intro_enumerator,  .good_size = &intro_good_size,
  .check = &intro_check,            .print = &intro_print,
  .log = &intro_log,                .force_lock = &intro_force_lock,
  .force_unlock = &intro_force_unlock,
  .statistics = &intro_statistics,  .zone_locked = &intro_zone_locked,
};

static malloc_zone_t mi_malloc_zone = {
  // note: even with designators, the order is important for C++ compilation
  .size = &zone_size,   .malloc = &zone_malloc,  .calloc = &zone_calloc,
  .valloc = &zone_valloc, .free = &zone_free,    .realloc = &zone_realloc,
  .destroy = &zone_destroy, .zone_name = "mimalloc",
  .batch_malloc = &zone_batch_malloc, .batch_free = &zone_batch_free,
  .introspect = &mi_introspect,
  .version = 10,
  .memalign = &zone_memalign,
  .free_definite_size = &zone_free_definite_size,
  .pressure_relief = &zone_pressure_relief,
  .claimed_address = &zone_claimed_address,
};
```

jemalloc assigns at runtime instead, which avoids the stale-SDK problem, and declares `version = 9`: [`src/zone.c#L331-L367`](https://github.com/jemalloc/jemalloc/blob/54eaed1d8b56b1aa528be3bdd1877e59c56fa90c/src/zone.c#L331-L367). jemalloc also redeclares both structs locally rather than trusting `<malloc/malloc.h>`, with this comment at [`zone.c#L10-L13`](https://github.com/jemalloc/jemalloc/blob/54eaed1d8b56b1aa528be3bdd1877e59c56fa90c/src/zone.c#L10-L13):

```c
/* Definitions of the following structs in malloc/malloc.h might be too old
 * for the built binary to run on newer versions of OSX. So use the newest
 * possible version of those structs.
 */
```

For ymalloc, declare your own struct with every field through `malloc_type_malloc_with_options` and set `version = 10`. That way the struct is large enough no matter which SDK you build against, and libmalloc will never read past `claimed_address`.

One arm64e detail: on `__has_feature(ptrauth_calls)` targets, every zone function pointer is signed under `ptrauth_key_process_independent_code` with a per-field string discriminator ([`malloc.h#L35-L56`](https://github.com/apple-oss-distributions/libmalloc/blob/c49dafa25f1efe8607701ae6014a663ad2ee437f/include/malloc/malloc.h#L35-L56)), and `introspect` is signed under `ptrauth_key_process_independent_data`. Third-party macOS binaries are plain arm64, so the macros expand to nothing, but if you ever build arm64e you must take the signed function pointer types from the real header rather than your private copy.

---

# 2. Registering as the default zone

## What `malloc_zone_register` actually does

It appends, it does not promote ([`malloc.c#L2581-L2587`](https://github.com/apple-oss-distributions/libmalloc/blob/c49dafa25f1efe8607701ae6014a663ad2ee437f/src/malloc.c#L2581-L2587)):

```c
void
malloc_zone_register(malloc_zone_t *zone)
{
	MALLOC_LOCK();
	malloc_zone_register_while_locked(zone, false);   /* make_default = false */
	MALLOC_UNLOCK();
}
```

and in `malloc_zone_register_while_locked` ([`malloc.c#L1055-L1060`](https://github.com/apple-oss-distributions/libmalloc/blob/c49dafa25f1efe8607701ae6014a663ad2ee437f/src/malloc.c#L1055-L1060)):

```c
	if (make_default) {
		memmove(&malloc_zones[1], &malloc_zones[0], malloc_num_zones * sizeof(malloc_zone_t *));
		malloc_zones[0] = zone;
	} else {
		malloc_zones[malloc_num_zones] = zone;
	}
```

The `malloc_zones` array is `mprotect(PROT_READ)` outside of register/unregister ([`malloc.c#L1072-L1074`](https://github.com/apple-oss-distributions/libmalloc/blob/c49dafa25f1efe8607701ae6014a663ad2ee437f/src/malloc.c#L1072-L1074)), so poking `malloc_zones[0]` directly is not an option.

## Why unregistering the default promotes yours

`malloc_zone_unregister` fills the hole with the last element ([`malloc.c#L2609-L2613`](https://github.com/apple-oss-distributions/libmalloc/blob/c49dafa25f1efe8607701ae6014a663ad2ee437f/src/malloc.c#L2609-L2613)):

```c
		// If we found a match, replace it with the entry at the end of the list, shrink the list,
		// and leave the end of the list intact to avoid racing with find_registered_zone().
		malloc_zones[index] = malloc_zones[malloc_num_zones - 1];
		--malloc_num_zones;
```

So: register yours (lands at the end), then unregister zone 0, and yours is moved into slot 0. jemalloc's comment says the same thing at [`zone.c#L404-L414`](https://github.com/jemalloc/jemalloc/blob/54eaed1d8b56b1aa528be3bdd1877e59c56fa90c/src/zone.c#L404-L414).

Unregister also swaps the two FRZ reader counters and spins until the drain counter hits zero, which is why this must happen before the process goes multithreaded ([`malloc.c#L2621-L2631`](https://github.com/apple-oss-distributions/libmalloc/blob/c49dafa25f1efe8607701ae6014a663ad2ee437f/src/malloc.c#L2621-L2631)).

## Reading the real default zone

`malloc_default_zone()` does not return `malloc_zones[0]`. It returns a static "virtual" zone that forwards to the runtime default ([`malloc.c#L806-L834`](https://github.com/apple-oss-distributions/libmalloc/blob/c49dafa25f1efe8607701ae6014a663ad2ee437f/src/malloc.c#L806-L834), [`malloc.c#L1462-L1466`](https://github.com/apple-oss-distributions/libmalloc/blob/c49dafa25f1efe8607701ae6014a663ad2ee437f/src/malloc.c#L1462-L1466)):

```c
static virtual_default_zone_t virtual_default_zone
__attribute__((section("__DATA,__v_zone")))
__attribute__((aligned(PAGE_MAX_SIZE))) = { ... DEFAULT_MALLOC_ZONE_STRING ... 10 ... };

MALLOC_NOEXPORT malloc_zone_t *default_zone = &virtual_default_zone.malloc_zone;

malloc_zone_t *
malloc_default_zone(void) { return default_zone; }
```

Both allocators therefore read `malloc_get_all_zones()[0]` instead. mimalloc, [`alloc-override-zone.c#L406-L419`](https://github.com/microsoft/mimalloc/blob/dfa50c37d951128b1e77167dd9291081aa88eea4/src/prim/osx/alloc-override-zone.c#L406-L419):

```c
static inline malloc_zone_t* mi_get_default_zone(void)
{
  // The first returned zone is the real default
  malloc_zone_t** zones = NULL;
  unsigned count = 0;
  kern_return_t ret = malloc_get_all_zones(0, NULL, (vm_address_t**)&zones, &count);
  if (ret == KERN_SUCCESS && count > 0) { return zones[0]; }
  else { return malloc_default_zone(); }  // fallback
}
```

jemalloc's `zone_default_get` is identical in effect, with a longer comment about the 10.12 lite zone: [`zone.c#L369-L397`](https://github.com/jemalloc/jemalloc/blob/54eaed1d8b56b1aa528be3bdd1877e59c56fa90c/src/zone.c#L369-L397).

## Full registration sequence

mimalloc, [`alloc-override-zone.c#L421-L459`](https://github.com/microsoft/mimalloc/blob/dfa50c37d951128b1e77167dd9291081aa88eea4/src/prim/osx/alloc-override-zone.c#L421-L459):

```c
#if defined(__clang__)
__attribute__((constructor(101))) // highest priority
#else
__attribute__((constructor))      // priority level is not supported by gcc
#endif
__attribute__((used))
static void _mi_macos_override_malloc(void) {
  malloc_zone_t* purgeable_zone = NULL;

  // force the purgeable zone to exist to avoid strange bugs
  if (malloc_default_purgeable_zone) {
    purgeable_zone = malloc_default_purgeable_zone();
  }

  malloc_zone_register(&mi_malloc_zone);

  // Unregister the default zone, this makes our zone the new default
  // as that was the last registered.
  malloc_zone_t *default_zone = mi_get_default_zone();
  if (default_zone != &mi_malloc_zone) {
    malloc_zone_unregister(default_zone);
    // Reregister the default zone so free and realloc in that zone keep working.
    malloc_zone_register(default_zone);
  }

  // Unregister, and re-register the purgeable_zone to avoid bugs if it occurs
  // earlier than the default zone.
  if (purgeable_zone != NULL) {
    malloc_zone_unregister(purgeable_zone);
    malloc_zone_register(purgeable_zone);
  }
}
```

Constructor priority changed between the two tags you asked about. v2.1.7 used `constructor(0)` with the comment "seems not supported by g++-11 on the M1"; v3 uses `constructor(101)`. Diff confirmed locally against both checkouts; see [v2.1.7 `#L418-L425`](https://github.com/microsoft/mimalloc/blob/8c532c32c3c96e5ba1f2283e032f69ead8add00f/src/prim/osx/alloc-override-zone.c#L418-L425) vs [v3.1.5 `#L419-L426`](https://github.com/microsoft/mimalloc/blob/dfa50c37d951128b1e77167dd9291081aa88eea4/src/prim/osx/alloc-override-zone.c#L419-L426). Use 101, which is the lowest value clang permits for user code.

jemalloc adds two things mimalloc omits, both worth copying. It bails out if someone else already replaced the default ([`zone.c#L436-L447`](https://github.com/jemalloc/jemalloc/blob/54eaed1d8b56b1aa528be3bdd1877e59c56fa90c/src/zone.c#L436-L447)):

```c
JEMALLOC_ATTR(constructor)
void
zone_register(void) {
	default_zone = zone_default_get();
	if (!default_zone->zone_name || strcmp(default_zone->zone_name,
	    "DefaultMallocZone") != 0) {
		return;
	}
	...
```

and it loops until promotion actually took effect ([`zone.c#L400-L434`](https://github.com/jemalloc/jemalloc/blob/54eaed1d8b56b1aa528be3bdd1877e59c56fa90c/src/zone.c#L400-L434)):

```c
	do {
		malloc_zone_unregister(default_zone);
		malloc_zone_register(default_zone);
		if (purgeable_zone != NULL) {
			malloc_zone_unregister(purgeable_zone);
			malloc_zone_register(purgeable_zone);
		}
		zone = zone_default_get();
	} while (zone != &jemalloc_zone);
```

The purgeable zone must be materialized *before* you become default, because libc builds it lazily and assumes the then-current default is a scalable zone ([`zone.c#L449-L461`](https://github.com/jemalloc/jemalloc/blob/54eaed1d8b56b1aa528be3bdd1877e59c56fa90c/src/zone.c#L449-L461)). Declare it `weak_import` and null-check it.

When you do become zone 0, libmalloc notices and permanently flips to its slow path: `has_injected_zone0` feeds `malloc_slowpath_update()` ([`malloc.c#L233-L248`](https://github.com/apple-oss-distributions/libmalloc/blob/c49dafa25f1efe8607701ae6014a663ad2ee437f/src/malloc.c#L233-L248)) and `has_default_zone0()` ([`malloc.c#L836-L841`](https://github.com/apple-oss-distributions/libmalloc/blob/c49dafa25f1efe8607701ae6014a663ad2ee437f/src/malloc.c#L836-L841)). That is expected and correct.

---

# 3. `__DATA,__interpose`

## The macro set

[mimalloc `src/alloc-override.c#L58-L104`](https://github.com/microsoft/mimalloc/blob/dfa50c37d951128b1e77167dd9291081aa88eea4/src/alloc-override.c#L58-L104):

```c
#if defined(__APPLE__) && defined(MI_SHARED_LIB_EXPORT) && defined(MI_OSX_INTERPOSE)
  #define MI_OSX_IS_INTERPOSED

  mi_decl_externc size_t mi_malloc_size_checked(void *p) {
    if (!mi_is_in_heap_region(p)) return 0;
    return mi_usable_size(p);
  }

  // use interposing so `DYLD_INSERT_LIBRARIES` works without `DYLD_FORCE_FLAT_NAMESPACE=1`
  struct mi_interpose_s {
    const void* replacement;
    const void* target;
  };
  #define MI_INTERPOSE_FUN(oldfun,newfun) { (const void*)&newfun, (const void*)&oldfun }
  #define MI_INTERPOSE_MI(fun)            MI_INTERPOSE_FUN(fun,mi_##fun)
  #define MI_INTERPOSE_DECLS(name) \
      __attribute__((used)) static struct mi_interpose_s name[] \
      __attribute__((section("__DATA, __interpose")))

  MI_INTERPOSE_DECLS(_mi_interposes) =
  {
    MI_INTERPOSE_MI(malloc),
    MI_INTERPOSE_MI(calloc),
    MI_INTERPOSE_MI(realloc),
    MI_INTERPOSE_MI(strdup),
    MI_INTERPOSE_MI(realpath),
    MI_INTERPOSE_MI(posix_memalign),
    MI_INTERPOSE_MI(reallocf),
    MI_INTERPOSE_MI(valloc),
    MI_INTERPOSE_FUN(malloc_size,mi_malloc_size_checked),
    MI_INTERPOSE_MI(malloc_good_size),
    #ifdef MI_OSX_ZONE
    // we interpose malloc_default_zone in alloc-override-osx.c so we can use mi_free safely
    MI_INTERPOSE_MI(free),
    MI_INTERPOSE_FUN(vfree,mi_free),
    #else
    // sometimes code allocates from default zone but deallocates using plain free :-(
    MI_INTERPOSE_FUN(free,mi_cfree), // use safe free that checks if pointers are from us
    MI_INTERPOSE_FUN(vfree,mi_cfree),
    #endif
  };
  MI_INTERPOSE_DECLS(_mi_interposes_10_7) __OSX_AVAILABLE(10.7) = {
    MI_INTERPOSE_MI(strndup),
  };
  MI_INTERPOSE_DECLS(_mi_interposes_10_15) __OSX_AVAILABLE(10.15) = {
    MI_INTERPOSE_MI(aligned_alloc),
  };
```

Note the field order: `{ replacement, target }`, replacement first. The section string is `"__DATA, __interpose"` with a space, which the assembler accepts.

Note also that `aligned_alloc` goes in a separate array marked `__OSX_AVAILABLE(10.15)`. On older systems the symbol does not exist, and an entry naming a missing symbol makes dyld fail the whole image. Keep availability-gated entries in their own array.

`malloc_size` is not interposed to `mi_malloc_size` directly, because `malloc_size` is called on foreign pointers all the time. It goes through `mi_malloc_size_checked`, which returns 0 when the pointer is not yours. That matches libmalloc's own contract: `malloc_size` returns 0 for unknown pointers ([`malloc.c#L2902-L2913`](https://github.com/apple-oss-distributions/libmalloc/blob/c49dafa25f1efe8607701ae6014a663ad2ee437f/src/malloc.c#L2902-L2913)).

For ymalloc, the equivalent table, covering exactly the functions you listed:

```c
struct y_interpose_s { const void *replacement; const void *target; };
#define Y_INTERPOSE(oldfun, newfun) { (const void*)&newfun, (const void*)&oldfun }

extern void   vfree(void *p);
extern size_t malloc_size(const void *p);
extern size_t malloc_good_size(size_t size);

__attribute__((used))
static const struct y_interpose_s _y_interposes[]
__attribute__((section("__DATA, __interpose"))) =
{
  Y_INTERPOSE(malloc,          ymalloc),
  Y_INTERPOSE(calloc,          ycalloc),
  Y_INTERPOSE(realloc,         yrealloc),
  Y_INTERPOSE(free,            yfree),
  Y_INTERPOSE(reallocf,        yreallocf),
  Y_INTERPOSE(valloc,          yvalloc),
  Y_INTERPOSE(posix_memalign,  yposix_memalign),
  Y_INTERPOSE(malloc_size,     ymalloc_size_checked),
  Y_INTERPOSE(malloc_good_size,ymalloc_good_size),
  Y_INTERPOSE(vfree,           yfree),
};

__attribute__((used))
static const struct y_interpose_s _y_interposes_10_15[]
__attribute__((section("__DATA, __interpose"))) __OSX_AVAILABLE(10.15) =
{
  Y_INTERPOSE(aligned_alloc, yaligned_alloc),
};
```

mimalloc keeps a second table for the Itanium C++ ABI operators, worth copying if ymalloc will be loaded into C++ processes ([`alloc-override.c#L106-L130`](https://github.com/microsoft/mimalloc/blob/dfa50c37d951128b1e77167dd9291081aa88eea4/src/alloc-override.c#L106-L130)):

```c
  void  _ZdlPv(void* p);   // delete
  void  _ZdaPv(void* p);   // delete[]
  void  _ZdlPvm(void* p, size_t n);  // delete
  void  _ZdaPvm(void* p, size_t n);  // delete[]
  void* _Znwm(size_t n);  // new
  void* _Znam(size_t n);  // new[]
  void* _ZnwmRKSt9nothrow_t(size_t n, mi_nothrow_t tag); // new nothrow
  void* _ZnamRKSt9nothrow_t(size_t n, mi_nothrow_t tag); // new[] nothrow

  __attribute__((used)) static struct mi_interpose_s _mi_cxx_interposes[]
  __attribute__((section("__DATA, __interpose"))) =
  {
    MI_INTERPOSE_FUN(_ZdlPv,mi_free),      MI_INTERPOSE_FUN(_ZdaPv,mi_free),
    MI_INTERPOSE_FUN(_ZdlPvm,mi_free_size),MI_INTERPOSE_FUN(_ZdaPvm,mi_free_size),
    MI_INTERPOSE_FUN(_Znwm,mi_new),        MI_INTERPOSE_FUN(_Znam,mi_new),
    MI_INTERPOSE_FUN(_ZnwmRKSt9nothrow_t,mi_new_nothrow),
    MI_INTERPOSE_FUN(_ZnamRKSt9nothrow_t,mi_new_nothrow),
  };
```

## The second table, for zone API calls

When you combine interposing with a zone, mimalloc also redirects the whole `malloc_zone_*` surface so that nothing can reach the system zone behind your back ([`alloc-override-zone.c#L355-L395`](https://github.com/microsoft/mimalloc/blob/dfa50c37d951128b1e77167dd9291081aa88eea4/src/prim/osx/alloc-override-zone.c#L355-L395)):

```c
#define MI_INTERPOSE_ZONE(fun)  MI_INTERPOSE_FUN(malloc_##fun,fun)
__attribute__((used)) static const struct mi_interpose_s _mi_zone_interposes[]
__attribute__((section("__DATA, __interpose"))) =
{
  MI_INTERPOSE_MI(malloc_create_zone),
  MI_INTERPOSE_MI(malloc_default_purgeable_zone),
  MI_INTERPOSE_MI(malloc_default_zone),
  MI_INTERPOSE_MI(malloc_destroy_zone),
  MI_INTERPOSE_MI(malloc_get_all_zones),
  MI_INTERPOSE_MI(malloc_get_zone_name),
  MI_INTERPOSE_MI(malloc_jumpstart),
  MI_INTERPOSE_MI(malloc_printf),
  MI_INTERPOSE_MI(malloc_set_zone_name),
  MI_INTERPOSE_MI(_malloc_fork_child),
  MI_INTERPOSE_MI(_malloc_fork_parent),
  MI_INTERPOSE_MI(_malloc_fork_prepare),

  MI_INTERPOSE_ZONE(zone_batch_free),  MI_INTERPOSE_ZONE(zone_batch_malloc),
  MI_INTERPOSE_ZONE(zone_calloc),      MI_INTERPOSE_ZONE(zone_check),
  MI_INTERPOSE_ZONE(zone_free),        MI_INTERPOSE_ZONE(zone_from_ptr),
  MI_INTERPOSE_ZONE(zone_log),         MI_INTERPOSE_ZONE(zone_malloc),
  MI_INTERPOSE_ZONE(zone_memalign),    MI_INTERPOSE_ZONE(zone_print),
  MI_INTERPOSE_ZONE(zone_print_ptr_info), MI_INTERPOSE_ZONE(zone_realloc),
  MI_INTERPOSE_ZONE(zone_register),    MI_INTERPOSE_ZONE(zone_unregister),
  MI_INTERPOSE_ZONE(zone_valloc)
};
```

In that mode `malloc_zone_register` is interposed to a no-op, so the constructor path is replaced by lazy registration on first call to the interposed `malloc_default_zone` ([`alloc-override-zone.c#L257-L265`](https://github.com/microsoft/mimalloc/blob/dfa50c37d951128b1e77167dd9291081aa88eea4/src/prim/osx/alloc-override-zone.c#L257-L265)):

```c
static inline malloc_zone_t* mi_get_default_zone(void)
{
  static bool init;
  if mi_unlikely(!init) {
    init = true;
    malloc_zone_register(&mi_malloc_zone);  // by calling register we avoid a zone error on free
  }
  return &mi_malloc_zone;
}
```

This variant is aggressive. `mi_malloc_get_all_zones` returns zero zones and `zone_from_ptr` always returns your zone, which breaks `leaks`, `heap`, and Instruments. I would ship only the first table (plain `malloc`/`free`/etc.) plus a real registered zone, and skip the `malloc_zone_*` table.

---

# 4. Freeing pointers you do not own

Three mechanisms, in order of how often they fire.

## 4a. libmalloc's `free()` already handles it

[`malloc.c#L2770-L2797`](https://github.com/apple-oss-distributions/libmalloc/blob/c49dafa25f1efe8607701ae6014a663ad2ee437f/src/malloc.c#L2770-L2797):

```c
void
_free(void *ptr)
{
	if (!ptr) { return; }
	malloc_zone_t *zone0 = malloc_zones[0];
	if (os_unlikely(malloc_slowpath || _malloc_has_logger() || zone0->version < 13)) {
		find_zone_and_free(ptr, false);
		return;
	}
	if (zone0->try_free_default) { zone0->try_free_default(zone0, ptr); }
	else { find_zone_and_free(ptr, false); }
}
```

Your zone will be `version = 10` with no `try_free_default`, so every `free()` that reaches libmalloc goes through `find_zone_and_free` ([`malloc.c#L2706-L2741`](https://github.com/apple-oss-distributions/libmalloc/blob/c49dafa25f1efe8607701ae6014a663ad2ee437f/src/malloc.c#L2706-L2741)):

```c
	zone = _find_registered_zone(ptr, &size, known_non_default);
	if (!zone) {
		...
		malloc_report_pointer_was_not_allocated(flags, ptr);
	} else if (zone->version >= 6 && zone->free_definite_size) {
		malloc_zone_free_definite_size(zone, ptr, size);
	} else {
		malloc_zone_free(zone, ptr);
	}
```

and `_find_registered_zone` dispatches purely on `zone->size()` ([`malloc.c#L844-L931`](https://github.com/apple-oss-distributions/libmalloc/blob/c49dafa25f1efe8607701ae6014a663ad2ee437f/src/malloc.c#L844-L931)):

```c
	for (uint32_t i = known_non_default ? 1 : 0; i < initial_num_zones; i++) {
		zone = malloc_zones[i];
		size = zone->size(zone, ptr);
		if (size) { ... return zone; }
	}
```

So the single most important invariant for ymalloc: `zone_size()` must answer correctly and must never fault on a pointer from another heap, from the stack, from a `mmap` region, or from `__DATA`. Apple's own comment on `size` is "must be fast, especially for negative answers" ([`malloc.h#L128-L133`](https://github.com/apple-oss-distributions/libmalloc/blob/c49dafa25f1efe8607701ae6014a663ad2ee437f/include/malloc/malloc.h#L128-L133)).

jemalloc documents why this is not theoretical at [`zone.c#L132-L144`](https://github.com/jemalloc/jemalloc/blob/54eaed1d8b56b1aa528be3bdd1877e59c56fa90c/src/zone.c#L132-L144):

```c
static size_t
zone_size(malloc_zone_t *zone, const void *ptr) {
	/*
	 * There appear to be places within Darwin (such as setenv(3)) that
	 * cause calls to this function with pointers that *no* zone owns.  If
	 * we knew that all pointers were owned by *some* zone, we could split
	 * our zone into two parts, and use one as the default allocator and
	 * the other as the default deallocator/reallocator.  Since that will
	 * not work in practice, we must check all pointers to assure that they
	 * reside within a mapped extent before determining size.
	 */
	return ivsalloc(tsdn_fetch(), ptr);
}
```

## 4b. jemalloc forwards foreign pointers back to libc

[`zone.c#L165-L205`](https://github.com/jemalloc/jemalloc/blob/54eaed1d8b56b1aa528be3bdd1877e59c56fa90c/src/zone.c#L165-L205):

```c
static void
zone_free(malloc_zone_t *zone, void *ptr) {
	if (ivsalloc(tsdn_fetch(), ptr) != 0) { je_free(ptr); return; }
	free(ptr);
}

static void *
zone_realloc(malloc_zone_t *zone, void *ptr, size_t size) {
	if (ivsalloc(tsdn_fetch(), ptr) != 0) { return je_realloc(ptr, size); }
	return realloc(ptr, size);
}

static void
zone_free_definite_size(malloc_zone_t *zone, void *ptr, size_t size) {
	size_t alloc_size = ivsalloc(tsdn_fetch(), ptr);
	if (alloc_size != 0) { assert(alloc_size == size); je_free(ptr); return; }
	free(ptr);
}
```

Because jemalloc does not interpose, that bare `free(ptr)` lands in libmalloc's `free`, which runs the full zone search. If you *do* interpose `free`, the same code would recurse into yourself. Forward to the saved original default zone instead:

```c
/* captured in the constructor, before promotion */
static malloc_zone_t *y_system_zone;
...
if (!y_owns(ptr)) { malloc_zone_free(y_system_zone, ptr); return; }
```

## 4c. mimalloc's checked free

[`src/alloc-posix.c#L49-L53`](https://github.com/microsoft/mimalloc/blob/dfa50c37d951128b1e77167dd9291081aa88eea4/src/alloc-posix.c#L49-L53):

```c
void mi_cfree(void* p) mi_attr_noexcept {
  if (mi_is_in_heap_region(p)) {
    mi_free(p);
  }
}
```

That silently leaks foreign pointers rather than forwarding them. It is the safer default when you cannot reach the original zone, and mimalloc's own comment in `alloc-override.c` names the real-world case: `NxHashResizeToCapacity` in the ObjC runtime allocates from the default zone and frees with plain `free`.

mimalloc v2.1.7's `zone_free` used `mi_cfree`; v3 switched to plain `mi_free` because the v3 page map makes ownership checks cheap and total:

```c
 static void zone_free(malloc_zone_t* zone, void* p) {
   MI_UNUSED(zone);
-  mi_cfree(p);
+  // mi_cfree(p);  // checked free as `zone_free` may be called with invalid pointers
+  mi_free(p); // with the page_map and pagemap_commit=1 we can use the regular free
 }
```

([v2.1.7 `#L65-L68`](https://github.com/microsoft/mimalloc/blob/8c532c32c3c96e5ba1f2283e032f69ead8add00f/src/prim/osx/alloc-override-zone.c#L65-L68) vs [v3.1.5 `#L65-L69`](https://github.com/microsoft/mimalloc/blob/dfa50c37d951128b1e77167dd9291081aa88eea4/src/prim/osx/alloc-override-zone.c#L65-L69).) ymalloc will need the same thing: a committed page map or equivalent O(1) ownership test that works for any address.

## `malloc_zone_from_ptr` pitfalls

```c
malloc_zone_t *
malloc_zone_from_ptr(const void *ptr)      /* malloc.c:2460 */
{
	...
	return _find_registered_zone(ptr, NULL, false);
}
```

Three traps. It walks every zone and calls each `size()`, so it is not cheap enough for a free path. It returns the *virtual* `default_zone`, not the real zone 0, when the hit is at index 0 and no debug tool has injected ([`malloc.c#L884-L889`](https://github.com/apple-oss-distributions/libmalloc/blob/c49dafa25f1efe8607701ae6014a663ad2ee437f/src/malloc.c#L884-L889)), so pointer-comparing the result against `&y_zone` fails. And it returns NULL for pointers no zone claims, which includes anything from a bare `mmap`. Use your own ownership predicate, not this function.

---

# 5. Thread-local access on macOS arm64

## Why not `__thread`

mimalloc's own explanation, [`include/mimalloc/prim.h#L336-L352`](https://github.com/microsoft/mimalloc/blob/dfa50c37d951128b1e77167dd9291081aa88eea4/include/mimalloc/prim.h#L336-L352):

```
On most platforms (Windows, Linux, FreeBSD, NetBSD, etc), this just returns a
__thread local variable (`_mi_heap_default`). With the initial-exec TLS model this ensures
that the storage will always be available (allocated on the thread stacks).

On some platforms though we cannot use that when overriding `malloc` since the underlying
TLS implementation (or the loader) will call itself `malloc` on a first access and recurse.
We try to circumvent this in an efficient way:
- macOSX : we use an unused TLS slot from the OS allocated slots (MI_TLS_SLOT). On OSX, the
           loader itself calls `malloc` even before the modules are initialized.
```

A dylib's `__thread` variable compiles to a call to `__tlv_get_addr`, which on first touch per thread calls `malloc` to allocate the thread-local block. Inside your `malloc` that is unbounded recursion, not merely slow. There is a second confirmation in the init path at [`src/init.c#L446-L449`](https://github.com/microsoft/mimalloc/blob/dfa50c37d951128b1e77167dd9291081aa88eea4/src/init.c#L446-L449):

```c
  else {
    // allocates tld data
    // note: we cannot access thread-locals yet as that can cause (recursive) allocation
    // (on macOS <= 14 for example where the loader allocates thread-local data on demand).
```

## Reading a TSD slot directly

[`prim.h#L154-L182`](https://github.com/microsoft/mimalloc/blob/dfa50c37d951128b1e77167dd9291081aa88eea4/include/mimalloc/prim.h#L154-L182):

```c
static inline void* mi_prim_tls_slot(size_t slot) mi_attr_noexcept {
  void* res;
  const size_t ofs = (slot*sizeof(void*));
  ...
  #elif defined(__aarch64__)
    void** tcb; MI_UNUSED(ofs);
    #if defined(__APPLE__) // M1, issue #343
    __asm__ volatile ("mrs %0, tpidrro_el0\nbic %0, %0, #7" : "=r" (tcb));
    #else
    __asm__ volatile ("mrs %0, tpidr_el0" : "=r" (tcb));
    #endif
    res = tcb[slot];
  ...
  return res;
}
```

and the setter, [`prim.h#L185-L211`](https://github.com/microsoft/mimalloc/blob/dfa50c37d951128b1e77167dd9291081aa88eea4/include/mimalloc/prim.h#L185-L211):

```c
static inline void mi_prim_tls_slot_set(size_t slot, void* value) mi_attr_noexcept {
  ...
  #elif defined(__aarch64__)
    void** tcb; MI_UNUSED(ofs);
    #if defined(__APPLE__) // M1, issue #343
    __asm__ volatile ("mrs %0, tpidrro_el0\nbic %0, %0, #7" : "=r" (tcb));
    #else
    __asm__ volatile ("mrs %0, tpidr_el0" : "=r" (tcb));
    #endif
    tcb[slot] = value;
  ...
}
```

This is the hand-rolled form of Apple's `_os_tsd_get_direct`. XNU's version, [`libsyscall/os/tsd.h#L145-L189`](https://github.com/apple-oss-distributions/xnu/blob/f6217f891ac0bb64f3d375211650a4c1ff8ca1ea/libsyscall/os/tsd.h#L145-L189):

```c
__attribute__((always_inline, const))
static __inline__ void**
_os_tsd_get_base(void)
{
#if defined(__arm64__)
	/*
	 * <rdar://73762648> Do not use __builtin_arm_rsr64("TPIDRRO_EL0")
	 * so that the "const" attribute takes effect and repeated use
	 * is coalesced properly.
	 */
	uint64_t tsd;
	__asm__ ("mrs %0, TPIDRRO_EL0" : "=r" (tsd));
#endif
	return (void**)(uintptr_t)tsd;
}

static __inline__ void *
_os_tsd_get_direct(unsigned long slot) { return _os_tsd_get_base()[slot]; }

static __inline__ int
_os_tsd_set_direct(unsigned long slot, void *val) { _os_tsd_get_base()[slot] = val; return 0; }
```

Two differences from mimalloc. Apple does not mask the low bits on arm64, mimalloc does `bic #7`. On arm64 `TPIDRRO_EL0` carries CPU-number bits in the low field for `_os_cpu_number()` ([`tsd.h#L71-L88`](https://github.com/apple-oss-distributions/xnu/blob/f6217f891ac0bb64f3d375211650a4c1ff8ca1ea/libsyscall/os/tsd.h#L71-L88) reads those from `TPIDR_EL0`), and masking is the defensive choice. Keep the `bic`. Second, Apple marks `_os_tsd_get_base` `const` so repeated reads in one function coalesce into a single `mrs`. Add `__attribute__((const))` to your own helper to get the same.

`__builtin_thread_pointer()` is explicitly rejected on Apple, [`prim.h#L263`](https://github.com/microsoft/mimalloc/blob/dfa50c37d951128b1e77167dd9291081aa88eea4/include/mimalloc/prim.h#L263):

```c
#if !defined(__APPLE__)  /* on apple (M1) the wrong register is read (tpidr_el0 instead of tpidrro_el0) so fall back to TLS slot assembly */ \
```

## Which slot

mimalloc hardcodes 89, [`prim.h#L356-L360`](https://github.com/microsoft/mimalloc/blob/dfa50c37d951128b1e77167dd9291081aa88eea4/include/mimalloc/prim.h#L356-L360):

```c
#if defined(MI_MALLOC_OVERRIDE)
#if defined(__APPLE__) // macOS
  #define MI_TLS_SLOT               89  // seems unused?
  // other possible unused ones are 9, 29, __PTK_FRAMEWORK_JAVASCRIPTCORE_KEY4 (94), __PTK_FRAMEWORK_GC_KEY9 (112) and __PTK_FRAMEWORK_OLDGC_KEY9 (89)
```

That comment is stale and you should not trust its slot suggestions. In `libpthread-539`, [`private/pthread/tsd_private.h#L188-L229`](https://github.com/apple-oss-distributions/libpthread/blob/42d026df5b07825070f60134b980a1ec2552dfee/private/pthread/tsd_private.h#L188-L229):

```c
/* Keys 80-89 for CoreData */
#define __PTK_FRAMEWORK_COREDATA_KEY9		89
...
/* Keys 110-115 for libmalloc */
#define __PTK_LIBMALLOC_KEY0		110
#define __PTK_LIBMALLOC_KEY1		111
#define __PTK_LIBMALLOC_KEY2		112
#define __PTK_LIBMALLOC_KEY3		113
#define __PTK_LIBMALLOC_KEY4		114
```

So slot 89 is now CoreData key 9, and 112 (mimalloc's "OLDGC_KEY9") is `__PTK_LIBMALLOC_KEY2`, which libmalloc actively uses for thread options ([`src/internal.h#L245-L249`](https://github.com/apple-oss-distributions/libmalloc/blob/c49dafa25f1efe8607701ae6014a663ad2ee437f/src/internal.h#L245-L249)):

```c
# define __TSD_MALLOC_PROB_GUARD_SAMPLE_COUNTER __PTK_LIBMALLOC_KEY0
# define __TSD_MALLOC_ZERO_CORRUPTION_COUNTER   __PTK_LIBMALLOC_KEY1
# define __TSD_MALLOC_THREAD_OPTIONS            __PTK_LIBMALLOC_KEY2
# define __TSD_MALLOC_TYPE_DESCRIPTOR           __PTK_LIBMALLOC_KEY3
# define __TSD_MALLOC_XZONE_THREAD_CACHE        __PTK_LIBMALLOC_KEY4
```

Slots 0 through 9 are libsyscall ([`tsd.h#L32-L48`](https://github.com/apple-oss-distributions/xnu/blob/f6217f891ac0bb64f3d375211650a4c1ff8ca1ea/libsyscall/os/tsd.h#L32-L48)), 10 to 29 Libc and libdispatch, 30 to 109 frameworks, 110 to 124 libmalloc and libdispatch workgroups, and 125 to 209 are "for shared cache dylibs `__thread` support", so they get handed out dynamically. There is no slot that is genuinely yours.

The robust version: call `pthread_key_create` once in your constructor, keep the returned key, and if it is small enough to be a direct slot index, read it with the `mrs` sequence on the fast path. You get a legitimately reserved slot plus a destructor. mimalloc already creates such a key purely for the thread-exit callback, [`src/prim/unix/prim.c#L926-L953`](https://github.com/microsoft/mimalloc/blob/dfa50c37d951128b1e77167dd9291081aa88eea4/src/prim/unix/prim.c#L926-L953):

```c
pthread_key_t _mi_heap_default_key = (pthread_key_t)(-1);

static void mi_pthread_done(void* value) {
  if (value!=NULL) { _mi_thread_done((mi_heap_t*)value); }
}

void _mi_prim_thread_init_auto_done(void) {
  mi_assert_internal(_mi_heap_default_key == (pthread_key_t)(-1));
  pthread_key_create(&_mi_heap_default_key, &mi_pthread_done);
}

void _mi_prim_thread_associate_default_heap(mi_heap_t* heap) {
  if (_mi_heap_default_key != (pthread_key_t)(-1)) {
    pthread_setspecific(_mi_heap_default_key, heap);
  }
}
```

## Fast path read and write

[`prim.h#L380-L391`](https://github.com/microsoft/mimalloc/blob/dfa50c37d951128b1e77167dd9291081aa88eea4/include/mimalloc/prim.h#L380-L391):

```c
static inline mi_heap_t* mi_prim_get_default_heap(void) {
  mi_heap_t* heap = (mi_heap_t*)mi_prim_tls_slot(MI_TLS_SLOT);
  #if MI_HAS_TLS_SLOT == 1   // check if the TLS slot is initialized
  if mi_unlikely(heap == NULL) {
    #ifdef __GNUC__
    __asm(""); // prevent conditional load of the address of _mi_heap_empty
    #endif
    heap = (mi_heap_t*)&_mi_heap_empty;
  }
  #endif
  return heap;
}
```

The empty `__asm("")` is a scheduling barrier that stops clang from hoisting the `_mi_heap_empty` address computation ahead of the branch. Write side, [`src/init.c#L590-L600`](https://github.com/microsoft/mimalloc/blob/dfa50c37d951128b1e77167dd9291081aa88eea4/src/init.c#L590-L600):

```c
void _mi_heap_set_default_direct(mi_heap_t* heap)  {
  mi_assert_internal(heap != NULL);
  #if defined(MI_TLS_SLOT)
  mi_prim_tls_slot_set(MI_TLS_SLOT,heap);
  ...
```

Thread id uses slot 0, which is `__TSD_THREAD_SELF`, [`prim.h#L312-L323`](https://github.com/microsoft/mimalloc/blob/dfa50c37d951128b1e77167dd9291081aa88eea4/include/mimalloc/prim.h#L312-L323):

```c
    // in all our other targets, slot 0 is the thread id
    // apple: https://github.com/apple/darwin-xnu/blob/main/libsyscall/os/tsd.h#L36
    return (uintptr_t)mi_prim_tls_slot(0);
```

That one is safe and stable: `#define __TSD_THREAD_SELF 0` in [`tsd.h#L37`](https://github.com/apple-oss-distributions/xnu/blob/f6217f891ac0bb64f3d375211650a4c1ff8ca1ea/libsyscall/os/tsd.h#L37).

Simulator caveat: `_pthread_getspecific_direct` falls back to real `pthread_getspecific` under `TARGET_OS_SIMULATOR` ([`tsd_private.h#L297-L305`](https://github.com/apple-oss-distributions/libpthread/blob/42d026df5b07825070f60134b980a1ec2552dfee/private/pthread/tsd_private.h#L297-L305)), so direct slot access is a device-and-Mac-only optimization.

---

# 6. Gotchas

## Allocation during dyld init

This is the reason mimalloc's header comment says the zone alone is not enough ([`alloc-override-zone.c#L17-L24`](https://github.com/microsoft/mimalloc/blob/dfa50c37d951128b1e77167dd9291081aa88eea4/src/prim/osx/alloc-override-zone.c#L17-L24)):

```
   Override system malloc on macOS
   This is done through the malloc zone interface.
   It seems to be most robust in combination with interposing
   though or otherwise we may get zone errors as there are could
   be allocations done by the time we take over the
   zone.
```

Interposes are applied by dyld at bind time, before any initializer runs, so they cover the pre-constructor window that the zone cannot. Your `free` must therefore be prepared to receive, from instruction one, pointers that libmalloc allocated before your constructor ran. That is exactly case 4b: keep the original default zone pointer and forward.

Your constructor itself must not allocate before the allocator is usable. Make `ymalloc` work from a statically allocated bootstrap arena with no lazy init, the way libmalloc does with its "frozen malloc" arena ([`src/early_malloc.c#L46-L54`](https://github.com/apple-oss-distributions/libmalloc/blob/c49dafa25f1efe8607701ae6014a663ad2ee437f/src/early_malloc.c#L46-L54), a 4 MB static arena with 16-byte quanta).

## Interposition is detected and accommodated (macOS 14+)

This is the single most important modern finding, and it is not in either allocator. libmalloc checks at init whether its own `malloc`/`free`/etc. symbols resolve outside its `__TEXT` segment ([`src/malloc_type.c#L86-L139`](https://github.com/apple-oss-distributions/libmalloc/blob/c49dafa25f1efe8607701ae6014a663ad2ee437f/src/malloc_type.c#L86-L139)):

```c
static bool
_malloc_symbol_interposed(void *symbol)
{
	uintptr_t symbol_addr = (uintptr_t)symbol;
	uintptr_t malloc_start_addr = (uintptr_t)&_malloc_text_start;
	uintptr_t malloc_end_addr = (uintptr_t)&_malloc_text_end;
	return symbol_addr < malloc_start_addr || symbol_addr >= malloc_end_addr;
}

void
_malloc_detect_interposition(void)
{
	bool non_typed_symbols_interposed = _malloc_symbol_interposed(malloc) ||
			_malloc_symbol_interposed(calloc) || _malloc_symbol_interposed(free) ||
			_malloc_symbol_interposed(realloc) || _malloc_symbol_interposed(valloc) ||
			_malloc_symbol_interposed(aligned_alloc) ||
			_malloc_symbol_interposed(posix_memalign) || ...;

	bool typed_symbols_interposed = _malloc_symbol_interposed(malloc_type_malloc) || ...;

	bool interposition_compat = non_typed_symbols_interposed && !typed_symbols_interposed;
	if (malloc_interposition_compat != interposition_compat) {
		malloc_interposition_compat = interposition_compat;
	}
}
```

Called from `_malloc_initialize` at [`malloc.c#L1137`](https://github.com/apple-oss-distributions/libmalloc/blob/c49dafa25f1efe8607701ae6014a663ad2ee437f/src/malloc.c#L1137). When the flag is set, the typed entry points route back out through the external symbol ([`malloc_type.c#L166-L176`](https://github.com/apple-oss-distributions/libmalloc/blob/c49dafa25f1efe8607701ae6014a663ad2ee437f/src/malloc_type.c#L166-L176)):

```c
	if (malloc_interposition_compat && !prev_type_desc.type_id &&
			do_interposition_compat) {
		// We're (potentially) interposed at the symbol level and aren't in a
		// recursive call, so call through the external symbol
		ptr = malloc(size);
```

Two consequences. Interposing the classic C API is a supported configuration on current macOS, and compiler-rewritten `malloc_type_malloc` callsites will reach you. But if you interpose *some* typed symbols and not others, `typed_symbols_interposed` goes true, compat mode turns off, and typed allocations bypass you. Interpose the untyped set only, as in §3. Note also that setting the flag puts libmalloc on `malloc_slowpath` ([`malloc.c#L236-L243`](https://github.com/apple-oss-distributions/libmalloc/blob/c49dafa25f1efe8607701ae6014a663ad2ee437f/src/malloc.c#L236-L243)).

## Locking

libmalloc uses `os_unfair_lock`, with the inline variants when `os/lock_private.h` is available ([`src/locking.h#L33-L49`](https://github.com/apple-oss-distributions/libmalloc/blob/c49dafa25f1efe8607701ae6014a663ad2ee437f/src/locking.h#L33-L49)):

```c
# define MALLOC_HAS_OS_LOCK 1
# include <os/lock.h>
# if __has_include(<os/lock_private.h>)
#  include <os/lock_private.h>
# endif
# if defined(OS_UNFAIR_LOCK_INLINE) && OS_UNFAIR_LOCK_INLINE
#  define os_unfair_lock_lock_with_options(lock, options) \
		os_unfair_lock_lock_with_options_inline(lock, options)
...
typedef os_unfair_lock _malloc_lock_s;
# define _MALLOC_LOCK_INIT OS_UNFAIR_LOCK_INIT
```

`os_unfair_lock` is right for an allocator: zero-initialized static init, no allocation, priority inversion avoidance. It is not recursive, and `os_unfair_lock_lock` on a lock you already hold aborts. It also cannot be unlocked by a thread that does not own it, which is the fork-child problem below. Public `os/lock.h` has only the out-of-line entry points; the `_inline` variants come from the private header.

## Fork

Libc's `fork()` calls `_malloc_fork_prepare` / `_malloc_fork_parent` / `_malloc_fork_child`, and those iterate every registered zone's introspection table ([`malloc.c#L3645-L3747`](https://github.com/apple-oss-distributions/libmalloc/blob/c49dafa25f1efe8607701ae6014a663ad2ee437f/src/malloc.c#L3645-L3747)):

```c
static void
_malloc_lock_all(void (*callout)(void))
{
	MALLOC_LOCK();
	while (index < malloc_num_zones) {
		malloc_zone_t *zone = malloc_zones[index++];
		zone->introspect->force_lock(zone);
	}
	...
}

static void
_malloc_reinit_lock_all(void (*callout)(void))
{
	while (index < malloc_num_zones) {
		malloc_zone_t *zone = malloc_zones[index++];
		if (zone->version < 9) { // Version must be >= 9 to look at reinit_lock
			zone->introspect->force_unlock(zone);
		} else {
			zone->introspect->reinit_lock(zone);
		}
	}
	MALLOC_REINIT_LOCK();
}

void _malloc_fork_prepare(void) { return _malloc_lock_all(msl.fork_prepare); }
void _malloc_fork_parent(void)  { return _malloc_unlock_all(msl.fork_parent); }
void _malloc_fork_child(void)   { ... return _malloc_reinit_lock_all(msl.fork_child); }
```

Registering your zone gets you this for free. You must implement `force_lock`, `force_unlock`, and (since you are version >= 9) `reinit_lock`, and `reinit_lock` must *reinitialize*, not unlock, because the child cannot release a lock the parent's thread held. jemalloc spells out exactly this, [`zone.c#L284-L307`](https://github.com/jemalloc/jemalloc/blob/54eaed1d8b56b1aa528be3bdd1877e59c56fa90c/src/zone.c#L284-L307):

```c
static void
zone_force_unlock(malloc_zone_t *zone) {
	/*
	 * zone_force_lock and zone_force_unlock are the entry points to the
	 * forking machinery on OS X.  The tricky thing is, the child is not
	 * allowed to unlock mutexes locked in the parent, even if owned by the
	 * forking thread (and the mutex type we use in OS X will fail an assert
	 * if we try).  In the child, we can get away with reinitializing all
	 * the mutexes, which has the effect of unlocking them.  In the parent,
	 * doing this would mean we wouldn't wake any waiters blocked on the
	 * mutexes we unlock.  So, we record the pid of the current thread in
	 * zone_force_lock, and use that to detect if we're in the parent or
	 * child here, to decide which unlock logic we need.
	 */
	if (isthreaded) {
		assert(zone_force_lock_pid != -1);
		if (getpid() == zone_force_lock_pid) { jemalloc_postfork_parent(); }
		else { jemalloc_postfork_child(); }
		zone_force_lock_pid = -1;
	}
}

static void
zone_reinit_lock(malloc_zone_t *zone) {
	/* As of OSX 10.12, this function is only used when force_unlock would
	 * be used if the zone version were < 9. So just use force_unlock. */
	zone_force_unlock(zone);
}
```

For `os_unfair_lock`, "reinitialize" means `*lock = OS_UNFAIR_LOCK_INIT`.

mimalloc, in interpose mode, replaces all three with no-ops ([`alloc-override-zone.c#L311-L319`](https://github.com/microsoft/mimalloc/blob/dfa50c37d951128b1e77167dd9291081aa88eea4/src/prim/osx/alloc-override-zone.c#L311-L319)). Do not copy that. It disables fork protection for libmalloc's remaining zones too, and every library that still allocates from them.

## Other items worth carrying over

Both allocators stub `zone_destroy` rather than actually tearing down ([mimalloc `#L81-L84`](https://github.com/microsoft/mimalloc/blob/dfa50c37d951128b1e77167dd9291081aa88eea4/src/prim/osx/alloc-override-zone.c#L81-L84), [jemalloc `#L207-L211`](https://github.com/jemalloc/jemalloc/blob/54eaed1d8b56b1aa528be3bdd1877e59c56fa90c/src/zone.c#L207-L211) uses `not_reached()`). The pointer must be non-NULL regardless.

`valloc` must be page aligned. mimalloc routes it through the real page size ([`#L60-L63`](https://github.com/microsoft/mimalloc/blob/dfa50c37d951128b1e77167dd9291081aa88eea4/src/prim/osx/alloc-override-zone.c#L60-L63)):

```c
static void* zone_valloc(malloc_zone_t* zone, size_t size) {
  MI_UNUSED(zone);
  return mi_malloc_aligned(size, _mi_os_page_size());
}
```

On arm64 macOS that is 16384, so do not hardcode 4096 anywhere in the zone path.

`claimed_address` has an asymmetric contract: false positives allowed, false negatives forbidden ([`malloc.h#L198-L205`](https://github.com/apple-oss-distributions/libmalloc/blob/c49dafa25f1efe8607701ae6014a663ad2ee437f/include/malloc/malloc.h#L198-L205)). Returning your coarse "is this address inside one of my regions" test is correct even if the block is free.

mimalloc also uses `extern malloc_zone_t* malloc_default_purgeable_zone(void) __attribute__((weak_import));` ([`#L35-L38`](https://github.com/microsoft/mimalloc/blob/dfa50c37d951128b1e77167dd9291081aa88eea4/src/prim/osx/alloc-override-zone.c#L35-L38)), and jemalloc the same ([`zone.c#L79-L84`](https://github.com/jemalloc/jemalloc/blob/54eaed1d8b56b1aa528be3bdd1877e59c56fa90c/src/zone.c#L79-L84)). Keep the weak import and the null check.

Finally, disable this whole path under ASan. mimalloc refuses to combine them on macOS ([`CMakeLists.txt#L235-L238`](https://github.com/microsoft/mimalloc/blob/dfa50c37d951128b1e77167dd9291081aa88eea4/CMakeLists.txt#L235-L238)): ASan installs its own zone 0 and interposes `mprotect` to keep it there.