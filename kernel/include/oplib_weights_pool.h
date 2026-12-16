/*
 * oplib_weights_pool.h — bump allocator + CPU-to-GPU staging for the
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
 * Allocator is a bump pointer with no free list — designed for
 * single-model "load once, run inference until reboot" usage.
 * `slm unload` would reset the pointer; in practice today nothing
 * unloads.
 */

#ifndef OPLIB_WEIGHTS_POOL_H
#define OPLIB_WEIGHTS_POOL_H

#include <stddef.h>
#include <stdint.h>

/* Allocate `size` bytes from the weights pool, aligned
 * to `align` bytes (must be a power of two; pass 0 to use the default
 * 256-byte alignment that matches GA10B QMD granularity).
 *
 * Returns a non-zero GPU VA on success — within the contiguous range
 * [pool_base .. pool_base + pool_size). Returns 0 on:
 *   - no pool (pool size == 0),
 *   - pool exhausted,
 *   - non-power-of-two `align`.
 *
 * Pure-logic — no MMIO, no GMMU touches. The returned GPU VA is
 * useable from the GPU side immediately (oplib_cold.c mapped the
 * whole pool when it published it); SLM-OS calls
 * `oplib_weights_pool_stage` to populate the bytes before the GPU
 * reads them. */
uint64_t oplib_weights_pool_alloc(size_t size, size_t align);

/* Copy `len` bytes from CPU-resident `src` into the GPU-mapped
 * weights pool at `gpu_va`. The destination range
 * [gpu_va .. gpu_va + len) MUST lie inside a slot previously
 * returned by `oplib_weights_pool_alloc`.
 *
 * CPU memcpy into the pool's chunks followed by a cache clean, so
 * the GPU reads the staged bytes from DRAM.
 *
 * Returns 0 on success. Negative on:
 *   - null src or zero len,
 *   - no pool, or gpu_va range outside the pool,
 *   - a chunk write failure (oplib_wpool_write). */
int oplib_weights_pool_stage(uint64_t gpu_va,
                              const void *src,
                              size_t len);

/* Reset the bump pointer to the start of the pool. After this, all
 * GPU VAs previously returned by `oplib_weights_pool_alloc` are
 * stale (the underlying GPU bytes are unchanged but the next alloc
 * will hand out the same VAs again). Intended for unload paths and
 * unit tests; production runtime never calls this today. */
void oplib_weights_pool_reset(void);

/* Inspector: bytes consumed by the bump allocator. */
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
 * `as`, with the allocator empty. NULL puts back the boot's own pool and
 * what it had allocated. */
struct oplib_wpool;
struct oplib_gpu_as;
void oplib_weights_pool_test_use(const struct oplib_wpool *w,
                                 const struct oplib_gpu_as *as);

#endif /* OPLIB_WEIGHTS_POOL_H */
