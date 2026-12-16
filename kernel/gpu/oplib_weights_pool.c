/*
 * oplib_weights_pool.c — bump allocator + CPU staging for the GPU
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

static uint64_t g_pool_bytes_used = 0;

#if defined(ENABLE_BOOT_TESTS)
static const struct oplib_wpool *g_test_pool;
static const struct oplib_gpu_as *g_test_as;
static uint64_t g_test_saved_used;

void oplib_weights_pool_test_use(const struct oplib_wpool *w,
                                 const struct oplib_gpu_as *as)
{
    if (w != NULL && g_test_pool == NULL) {
        g_test_saved_used = g_pool_bytes_used;
        g_pool_bytes_used = 0;
    } else if (w == NULL && g_test_pool != NULL) {
        g_pool_bytes_used = g_test_saved_used;
    }
    g_test_pool = w;
    g_test_as = as;
}
#endif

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

/* The address space whose `clean` publishes staged bytes. */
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

    uint64_t aligned_offset =
        (g_pool_bytes_used + (uint64_t)align - 1u) &
        ~((uint64_t)align - 1u);

    /* Guard the addition against overflow before comparing. */
    if (size > pool_size) {
        return 0;
    }
    if (aligned_offset > pool_size - size) {
        return 0;
    }

    g_pool_bytes_used = aligned_offset + size;
    return pool_base + aligned_offset;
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

    /* The chunks are CPU-reachable: copy directly. */
    const struct oplib_wpool *cw = cold_pool();
    if (cw == NULL) {
        return -1;
    }
    return oplib_wpool_write(cw, pool_as(), gpu_va, src, len) ==
                   OPLIB_AS_OK ? 0 : -1;
}

void oplib_weights_pool_reset(void)
{
    g_pool_bytes_used = 0;
}

size_t oplib_weights_pool_bytes_used(void)
{
    return (size_t)g_pool_bytes_used;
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
