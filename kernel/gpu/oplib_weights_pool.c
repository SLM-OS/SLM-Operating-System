/*
 * oplib_weights_pool.c — range allocator + CPU staging for the GPU
 * weights pool. See header for design notes and
 * docs/design/gpu-weights-pool.md for the architecture trail.
 *
 * The pool belongs to the cold channel (#1092): oplib_cold.c allocates
 * it from SLM-OS memory (physically contiguous chunks behind one GPU
 * VA range in the channel's own VM, `nvgpu oplib wpool`), so the
 * descriptor comes from oplib_cold_wpool() and staging is a CPU memcpy
 * + clean into the chunks. The kexec path's helper-published pool and
 * its Copy Engine bounce staging were removed with Jetson kexec boot
 * (#1252).
 */

#include "oplib_weights_pool.h"
#include "oplib_pool.h"          /* OPLIB_POOL_SLOT_BYTES + slot offsets */
#include "uart.h"

#include <stdbool.h>
#include <string.h>

/* Test kernels compile the real pool on every platform, so QEMU can run
 * it over a test pool (oplib_weights_pool_test_use, #1556). */
#if defined(PLATFORM_JETSON_ORIN_NANO) || defined(ENABLE_BOOT_TESTS)
#include "oplib_cold.h"
#include "oplib_gpu_as.h"

#define POOL_DEFAULT_ALIGN 256u

/* Live allocations, sorted by GPU VA. Free space is whatever lies between
 * them, so neighbouring freed ranges are one gap without any merging, and
 * a free that matches no entry (a second free, a range never handed out)
 * changes nothing. VAs are absolute, so a free works even while no pool is
 * active. When the table is full, allocation fails as if the pool were. */
struct pool_range {
    uint64_t va;
    uint64_t size;
};

struct pool_table {
    struct pool_range *r;
    uint32_t cap;
    uint32_t n;
    uint64_t used;               /* sum of sizes */
};

static struct pool_range g_pool_ranges[OPLIB_WEIGHTS_POOL_MAX_ALLOCS];
static struct pool_table g_pool_table = {
    .r = g_pool_ranges, .cap = OPLIB_WEIGHTS_POOL_MAX_ALLOCS,
};
static struct pool_table *g_table = &g_pool_table;

#if defined(ENABLE_BOOT_TESTS)
static const struct oplib_wpool *g_test_pool;
static const struct oplib_gpu_as *g_test_as;
static struct pool_range g_test_ranges[OPLIB_WEIGHTS_POOL_TEST_MAX_ALLOCS];
static struct pool_table g_test_table = {
    .r = g_test_ranges, .cap = OPLIB_WEIGHTS_POOL_TEST_MAX_ALLOCS,
};

void oplib_weights_pool_test_use(const struct oplib_wpool *w,
                                 const struct oplib_gpu_as *as)
{
    g_test_table.n = 0;
    g_test_table.used = 0;
    g_table = w != NULL ? &g_test_table : &g_pool_table;
    g_test_pool = w;
    g_test_as = as;
}
#endif

/* Index of the first live allocation at or above `va`. */
static uint32_t table_find(const struct pool_table *t, uint64_t va)
{
    uint32_t lo = 0;
    uint32_t hi = t->n;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        if (t->r[mid].va < va) {
            lo = mid + 1u;
        } else {
            hi = mid;
        }
    }
    return lo;
}

/* Active pool descriptor: the cold channel's SLM-OS pool while
 * oplib_cold_active() and published, else NULL (no pool). */
static const struct oplib_wpool *cold_pool(void)
{
#if defined(ENABLE_BOOT_TESTS)
    if (g_test_pool != NULL) {
        return g_test_pool;
    }
#endif
    return oplib_cold_active() ? oplib_cold_wpool() : NULL;
}

/* The address space whose `clean` and `evict` publish staged bytes. */
static const struct oplib_gpu_as *pool_as(void)
{
#if defined(ENABLE_BOOT_TESTS)
    if (g_test_pool != NULL) {
        return g_test_as;
    }
#endif
    return oplib_cold_as();
}

uint64_t oplib_weights_pool_gpu_va(void)
{
    const struct oplib_wpool *w = cold_pool();
    return w != NULL ? w->gpu_va : 0;
}

static uint64_t pool_size_bytes(void)
{
    const struct oplib_wpool *w = cold_pool();
    return w != NULL ? w->size : 0;
}

uint64_t oplib_weights_pool_alloc(size_t size, size_t align)
{
    if (size == 0) {
        return 0;
    }
    if (align == 0) {
        align = POOL_DEFAULT_ALIGN;
    }
    if ((align & (align - 1u)) != 0u) {
        return 0;
    }

    uint64_t pool_base = oplib_weights_pool_gpu_va();
    uint64_t pool_size = pool_size_bytes();
    if (pool_base == 0 || pool_size == 0) {
        return 0;
    }

    struct pool_table *t = g_table;
    if (size > pool_size || t->n == t->cap) {
        return 0;
    }

    /* First fit: try the gap below each live allocation, then the tail. */
    uint64_t pool_end = pool_base + pool_size;
    uint64_t start = pool_base;
    for (uint32_t i = 0; i <= t->n; i++) {
        uint64_t gap_end = i < t->n ? t->r[i].va : pool_end;
        uint64_t va = (start + (uint64_t)align - 1u) & ~((uint64_t)align - 1u);
        /* va < start: the round-up wrapped. */
        if (va >= start && va <= gap_end && size <= gap_end - va) {
            memmove(&t->r[i + 1u], &t->r[i], (t->n - i) * sizeof(t->r[0]));
            t->r[i].va = va;
            t->r[i].size = size;
            t->n++;
            t->used += size;
            return va;
        }
        if (i < t->n) {
            start = t->r[i].va + t->r[i].size;
        }
    }
    return 0;
}

int oplib_weights_pool_free(uint64_t gpu_va, size_t size)
{
    struct pool_table *t = g_table;
    uint32_t i = table_find(t, gpu_va);
    if (size == 0 || i == t->n || t->r[i].va != gpu_va || t->r[i].size != size) {
        return -1;
    }
    t->used -= size;
    t->n--;
    memmove(&t->r[i], &t->r[i + 1u], (t->n - i) * sizeof(t->r[0]));
    return 0;
}

int oplib_weights_pool_stage(uint64_t gpu_va,
                              const void *src,
                              size_t len)
{
    if (src == NULL || len == 0) {
        return -1;
    }

    uint64_t pool_base = oplib_weights_pool_gpu_va();
    uint64_t pool_size = pool_size_bytes();
    if (pool_base == 0 || pool_size == 0) {
        return -1;
    }
    if (gpu_va < pool_base) {
        return -1;
    }
    if ((uint64_t)len > pool_size) {
        return -1;
    }
    if (gpu_va - pool_base > pool_size - (uint64_t)len) {
        return -1;
    }

    /* Only into a live allocation: the last one at or below gpu_va. */
    const struct pool_table *t = g_table;
    uint32_t i = table_find(t, gpu_va);
    if (i == t->n || t->r[i].va != gpu_va) {
        if (i == 0) {
            return -1;
        }
        i--;
    }
    uint64_t off = gpu_va - t->r[i].va;
    if (off > t->r[i].size || (uint64_t)len > t->r[i].size - off) {
        return -1;
    }

    /* The chunks are CPU-reachable: copy directly. */
    const struct oplib_wpool *cw = cold_pool();
    const struct oplib_gpu_as *as = pool_as();
    if (cw == NULL || as == NULL ||
        oplib_wpool_write(cw, as, gpu_va, src, len) != OPLIB_AS_OK) {
        return -1;
    }
    /* The range may have held an unloaded model's tensor, and the GPU L2
     * can keep lines of it. Evict after the write: a kernel that outlived
     * its dispatch timeout could load old lines again before it. */
    if (as->evict != NULL && as->evict(as->ctx) != OPLIB_AS_OK) {
        return -1;
    }
    return 0;
}

void oplib_weights_pool_reset(void)
{
    g_table->n = 0;
    g_table->used = 0;
}

size_t oplib_weights_pool_bytes_used(void)
{
    return (size_t)g_table->used;
}

size_t oplib_weights_pool_total_size(void)
{
    return (size_t)pool_size_bytes();
}

#else  /* !PLATFORM_JETSON_ORIN_NANO && !ENABLE_BOOT_TESTS */

/* Stubs for non-Jetson platforms (QEMU, Pi 5, x86-64). The weights
 * pool is GA10B-channel-specific; on every other platform the
 * accessors return 0 and the pool is permanently empty. The Rust
 * `LoadedSlm::stage_tensor_to_gpu` wrapper treats a zero return
 * from `slm_runtime_stage_weight` as "not available, use CPU path",
 * so these stubs need only return failure. */

uint64_t oplib_weights_pool_alloc(size_t size, size_t align)
{
    (void)size;
    (void)align;
    return 0;
}

int oplib_weights_pool_free(uint64_t gpu_va, size_t size)
{
    (void)gpu_va;
    (void)size;
    return -1;
}

int oplib_weights_pool_stage(uint64_t gpu_va,
                              const void *src,
                              size_t len)
{
    (void)gpu_va;
    (void)src;
    (void)len;
    return -1;
}

void oplib_weights_pool_reset(void) { }

size_t oplib_weights_pool_bytes_used(void) { return 0; }
size_t oplib_weights_pool_total_size(void) { return 0; }
uint64_t oplib_weights_pool_gpu_va(void) { return 0; }

#endif

#if !defined(ENABLE_BOOT_TESTS)
void oplib_weights_pool_test_use(const struct oplib_wpool *w,
                                 const struct oplib_gpu_as *as)
{
    (void)w;
    (void)as;
}
#endif
