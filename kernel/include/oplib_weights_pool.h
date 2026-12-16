/*
 * oplib_weights_pool.h — range allocator + CPU-to-GPU staging for the
 * GPU weights pool.
 *
 * Architecture (docs/design/gpu-weights-pool.md):
 *
 *   - The cold channel's operator library (oplib_cold.c, #1092) owns
 *     the pool: SLM-OS memory, physically contiguous chunks mapped
 *     behind one GPU VA range in the channel's own VM. It exists once
 *     `nvgpu oplib wpool` (or an attach with a non-zero pool size) has
 *     built and published it; there is none by default.
 *   - SLM-OS's `slm load` calls `oplib_weights_pool_alloc` to carve
 *     a per-tensor slot out of the pool's contiguous GPU VA range,
 *     then `oplib_weights_pool_stage` to copy CPU-resident tensor
 *     bytes into the chunks backing the slot (CPU memcpy + cache
 *     clean).
 *
 * Before #1252 the pool could also be one a Linux helper published in
 * a v8 channel handoff before kexec, staged through a Copy Engine
 * bounce; that path was removed with Jetson kexec boot.
 *
 * The allocator is first fit over a sorted table of live allocations.
 * `slm unload` gives each of its model's tensors back, so the space is
 * reused whichever order models are loaded and unloaded in (#1556).
 *
 * No locking here: on the running system every alloc, free and stage goes
 * through slm_runtime_stage_weight / slm_runtime_release_weight, which hold
 * the GPU dispatch lock.
 */

#ifndef OPLIB_WEIGHTS_POOL_H
#define OPLIB_WEIGHTS_POOL_H

#include <stddef.h>
#include <stdint.h>

/* Most tensors that can be staged at once: four models (SLM_MAX_SLOTS) of
 * 1024 tensors; Qwen2.5-1.5B has 339. Past it a tensor stays on the CPU
 * path, as when the pool is full. */
#define OPLIB_WEIGHTS_POOL_MAX_ALLOCS       4096u
#define OPLIB_WEIGHTS_POOL_TEST_MAX_ALLOCS  16u     /* the test pool's table */

/* Allocate `size` bytes from the weights pool, aligned
 * to `align` bytes (must be a power of two; pass 0 to use the default
 * 256-byte alignment that matches GA10B QMD granularity).
 *
 * Returns a non-zero GPU VA on success — within the contiguous range
 * [pool_base .. pool_base + pool_size). Returns 0 on:
 *   - no pool (pool size == 0),
 *   - no gap large enough, or OPLIB_WEIGHTS_POOL_MAX_ALLOCS live,
 *   - non-power-of-two `align`.
 *
 * Pure-logic — no MMIO, no GMMU touches. The returned GPU VA is
 * useable from the GPU side immediately (oplib_cold.c mapped the
 * whole pool when it published it); SLM-OS calls
 * `oplib_weights_pool_stage` to populate the bytes before the GPU
 * reads them. */
uint64_t oplib_weights_pool_alloc(size_t size, size_t align);

/* Give back an allocation: exactly the VA oplib_weights_pool_alloc returned
 * and the size it was asked for. Returns 0, or -1 with nothing changed when
 * no live allocation matches (already freed, never allocated, or another
 * size). The memory stays mapped and stays the pool's, so a GPU kernel that
 * outlived its dispatch can at worst read wrong weights for an output
 * nobody uses. */
int oplib_weights_pool_free(uint64_t gpu_va, size_t size);

/* Copy `len` bytes from CPU-resident `src` into the GPU-mapped
 * weights pool at `gpu_va`. The destination range
 * [gpu_va .. gpu_va + len) MUST lie inside a slot previously
 * returned by `oplib_weights_pool_alloc`.
 *
 * CPU memcpy into the pool's chunks, a cache clean, then an evict of
 * the GPU L2, so the GPU reads the staged bytes from DRAM and not what
 * the range held before.
 *
 * Returns 0 on success. Negative on:
 *   - null src or zero len,
 *   - no pool, or a range that is not inside one live allocation,
 *   - a chunk write (oplib_wpool_write) or GPU L2 evict failure. */
int oplib_weights_pool_stage(uint64_t gpu_va,
                              const void *src,
                              size_t len);

/* Forget every allocation. For publishing a new pool and for tests; an
 * unload frees its own allocations instead, because other models may
 * still be loaded. */
void oplib_weights_pool_reset(void);

/* Inspector: bytes in live allocations (without alignment padding). */
size_t oplib_weights_pool_bytes_used(void);

/* Inspector: total bytes available in the pool. 0 when there is no
 * pool. */
size_t oplib_weights_pool_total_size(void);

/* Inspector: GPU VA base of the pool — the cold channel's
 * SLM-OS-allocated pool while oplib_cold_active() (#1092). 0 when
 * there is none. */
uint64_t oplib_weights_pool_gpu_va(void);

/* Test seam, a no-op outside test kernels (which is why it is declared
 * everywhere: production builds compile the test files too): serve allocation and staging from `w`, cleaning through
 * `as`, with an empty table of OPLIB_WEIGHTS_POOL_TEST_MAX_ALLOCS entries.
 * NULL puts back the boot's own pool and what it had allocated. */
struct oplib_wpool;
struct oplib_gpu_as;
void oplib_weights_pool_test_use(const struct oplib_wpool *w,
                                 const struct oplib_gpu_as *as);

#endif /* OPLIB_WEIGHTS_POOL_H */
