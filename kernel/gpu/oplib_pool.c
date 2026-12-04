/*
 * oplib_pool.c - In-kernel handle for the embedded operator-library blob (#714).
 *
 * Caches a parsed `operator_library` handle over the .incbin'ed blob
 * so dispatchers (B follow-on; #714) can look up SASS kernels by
 * (op_kind, tier, dtype) without re-validating headers on every
 * call.
 *
 * It also owns the GPU-VA staging of the SASS pool + cbuf (#718,
 * #832). Staging goes through a struct oplib_gpu_as (#1092): on
 * Jetson, the cold-channel backend from oplib_cold.c (SLM-OS's
 * ga10b_vm). The kexec backend (Linux's page tables via ga10b_gmmu.c)
 * was removed with Jetson kexec boot (#1252).
 */

#include "oplib_pool.h"

#include "operator_library.h"
#include "oplib_gpu_as.h"
#include "string.h"
#include "uart.h"

#if defined(PLATFORM_JETSON_ORIN_NANO)
#include "oplib_cold.h"
#endif

/* Linker-supplied symbols from kernel/src/oplib_embed.S. */
extern const uint8_t oplib_blob_start[];
extern const uint8_t oplib_blob_end[];

/* Cached parser handle. Zero-initialized = uninitialized; `g_init_rc`
 * captures the open() result so `oplib_pool_lookup` can return the
 * right error class without re-running the parser. */
static struct operator_library g_handle;
static int g_init_rc = OPERATOR_LIBRARY_ERR_NULL;
static bool g_initialized;

/* GPU-VA staging state (#718, A.1.5). `g_staged` flips to true after
 * the first successful `oplib_pool_stage_to_gpu()` call; subsequent
 * calls are idempotent and return `g_stage_rc`. The stub blob
 * (sass_region_len == 0) staging path is also recorded as "staged"
 * with `g_sass_pool_gpu_va == 0` so callers see a stable,
 * NOT_AVAILABLE-returning lookup contract.
 *
 * Atomic (sequentially consistent) because a post-boot re-stage
 * (`nvgpu oplib stage` after a failed boot-time staging) publishes the
 * pool from the shell while the W-series FFIs read it under the GPU
 * dispatch lock on other CPUs: every stage path writes the pool fields
 * first and sets g_stage_rc / g_staged last, and every reader tests
 * g_staged first, so a reader never pairs them with half-written
 * fields. A retry clears g_staged before touching them. */
static _Atomic bool g_staged;
static _Atomic int g_stage_rc = OPERATOR_LIBRARY_ERR_NULL;
static uint64_t g_sass_pool_gpu_va;
static size_t g_sass_pool_n_pages;

/* #832: physical base of the pool — i.e. the CPU phys at slot 0
 * (SASS). Required by the W-series dispatch FFI for per-call
 * scratch-slot CPU↔GPU memcpys. Set from the self-allocated pool.
 * Stays 0 until a pool is staged. */
static uint64_t g_sass_pool_base_phys;

/* Offset of the scratch base (see oplib_pool_scratch_off) from the
 * pool base: more than 0 when the pool holds SASS larger than one
 * slot (#1092). */
static uint64_t g_scratch_off;

/* #832: cbuf is a separate 4 KB page in the channel's GMMU,
 * populated per-dispatch by `slm_oplib_prepare_dispatch` with the
 * shader's cbuf[0] argument layout. Allocated and mapped by the
 * staging (stage_common). */
static uint64_t g_cbuf_phys;
static uint64_t g_cbuf_gpu_va;

size_t oplib_pool_blob_size(void)
{
    return (size_t)(oplib_blob_end - oplib_blob_start);
}

int oplib_pool_init(void)
{
    if (g_initialized) {
        return g_init_rc;
    }

    size_t len = oplib_pool_blob_size();
    g_init_rc = operator_library_open(&g_handle, oplib_blob_start, len);
    g_initialized = true;

    if (g_init_rc == 0) {
        uart_printf("[oplib] embedded blob: %zu B, op_count=%u\n",
                    len, (unsigned)g_handle.op_count);
    } else {
        uart_printf("[oplib] embedded blob parse FAILED: rc=%d "
                    "(blob_size=%zu)\n", g_init_rc, len);
    }
    return g_init_rc;
}

int oplib_pool_lookup(uint32_t op_kind, uint32_t tier, uint32_t dtype,
                      const uint8_t **out_sass, size_t *out_size)
{
    if (!g_initialized || g_init_rc != 0) {
        return OPERATOR_LIBRARY_ERR_NULL;
    }
    return operator_library_lookup(&g_handle, op_kind, tier, dtype,
                                   out_sass, out_size);
}

/* `nvgpu oplib status` helper. Output is intentionally compact —
 * one summary line plus one line per entry. */
void oplib_pool_status_print(void)
{
    size_t len = oplib_pool_blob_size();

    if (!g_initialized) {
        uart_printf("[oplib] not initialized (oplib_pool_init not called)\n");
        return;
    }
    if (g_init_rc != 0) {
        uart_printf("[oplib] init failed: rc=%d, blob_size=%zu\n",
                    g_init_rc, len);
        return;
    }

    uart_printf("[oplib] blob: start=%p end=%p size=%zu\n",
                (const void *)oplib_blob_start,
                (const void *)oplib_blob_end, len);
    uart_printf("[oplib] op_count=%u, sass_region_len=%zu\n",
                (unsigned)g_handle.op_count, g_handle.sass_region_len);

    /* Walk the entries array — same 32-byte layout
     * `operator_library.h` documents. */
    for (uint32_t i = 0; i < g_handle.op_count; i++) {
        const uint8_t *e = g_handle.entries + (size_t)i *
                           OPERATOR_LIBRARY_ENTRY_LEN;
        uint32_t op_kind = (uint32_t)e[0]  | ((uint32_t)e[1]  <<  8) |
                           ((uint32_t)e[2]  << 16) | ((uint32_t)e[3]  << 24);
        uint32_t tier    = (uint32_t)e[4]  | ((uint32_t)e[5]  <<  8) |
                           ((uint32_t)e[6]  << 16) | ((uint32_t)e[7]  << 24);
        uint32_t dtype   = (uint32_t)e[8]  | ((uint32_t)e[9]  <<  8) |
                           ((uint32_t)e[10] << 16) | ((uint32_t)e[11] << 24);
        uint64_t off     = (uint64_t)e[16] | ((uint64_t)e[17] <<  8) |
                           ((uint64_t)e[18] << 16) | ((uint64_t)e[19] << 24) |
                           ((uint64_t)e[20] << 32) | ((uint64_t)e[21] << 40) |
                           ((uint64_t)e[22] << 48) | ((uint64_t)e[23] << 56);
        uint64_t sz      = (uint64_t)e[24] | ((uint64_t)e[25] <<  8) |
                           ((uint64_t)e[26] << 16) | ((uint64_t)e[27] << 24) |
                           ((uint64_t)e[28] << 32) | ((uint64_t)e[29] << 40) |
                           ((uint64_t)e[30] << 48) | ((uint64_t)e[31] << 56);
        uart_printf("[oplib]   [%u] op_kind=%u tier=%u dtype=%u "
                    "sass_offset=0x%llx size=%llu\n",
                    (unsigned)i, (unsigned)op_kind, (unsigned)tier,
                    (unsigned)dtype, (unsigned long long)off,
                    (unsigned long long)sz);
    }

    if (!g_staged) {
        uart_printf("[oplib] GPU staging: not staged "
                    "(call oplib_pool_stage_to_gpu)\n");
    } else if (g_stage_rc != 0) {
        uart_printf("[oplib] GPU staging: FAILED (rc=%d)\n", g_stage_rc);
    } else if (g_sass_pool_gpu_va == 0) {
        uart_printf("[oplib] GPU staging: stub (sass_region_len=0, "
                    "no allocation needed)\n");
    } else {
        uart_printf("[oplib] GPU staging: pool gpu_va=0x%llx, %zu pages "
                    "(%zu B SASS region)\n",
                    (unsigned long long)g_sass_pool_gpu_va,
                    g_sass_pool_n_pages, g_handle.sass_region_len);
    }
}

/* ============================================================================
 * GPU-VA staging (#718, A.1.5)
 * ============================================================================ */

uint64_t oplib_pool_gpu_va_base(void)
{
    return g_sass_pool_gpu_va;
}

uint64_t oplib_pool_base_phys(void)
{
    return g_sass_pool_base_phys;
}

uint64_t oplib_pool_cbuf_phys(void)
{
    return g_cbuf_phys;
}

uint64_t oplib_pool_cbuf_gpu_va(void)
{
    return g_cbuf_gpu_va;
}

/* ---- Backend-independent staging (#1092) ----
 *
 * Stage the SASS pool + cbuf through `as` and publish the result in
 * the g_* accessors. Caller has checked/reset g_staged. Records the
 * outcome in g_staged / g_stage_rc. */
/* Make a successfully staged pool visible to dispatchers. Order
 * matters on a post-boot retry, when W-series FFIs on other CPUs read
 * the pool under the dispatch lock:
 *   1. drop stale GPU translations (an address space the GPU may
 *      already have walked: the cold channel's) before anything can
 *      dispatch into the new VAs;
 *   2. write the pool fields;
 *   3. publish with g_stage_rc = 0, then g_staged (both atomic): a
 *      reader that sees rc 0 also sees the fields written before it.
 * A retry clears g_staged and leaves g_stage_rc nonzero until step 3,
 * so readers reject the pool in between. */
static void stage_publish(const struct oplib_gpu_as *as,
                          const struct oplib_staged_pool *sp, size_t sass_len)
{
    if (as->tlb_invalidate != NULL && as->tlb_invalidate(as->ctx) != OPLIB_AS_OK) {
        uart_printf("[oplib] stage_to_gpu: %s: TLB invalidate timed out — "
                    "the pool may not be visible to the GPU yet\n", as->name);
    }
    g_sass_pool_gpu_va    = sp->pool_gpu_va + OPLIB_POOL_OFF_SASS;
    g_sass_pool_n_pages   = (sass_len + 4095) / 4096;
    g_sass_pool_base_phys = sp->pool_phys;
    g_scratch_off         = sp->scratch_off;
    g_stage_rc = 0;
    g_staged   = true;
}

static int stage_common(const struct oplib_gpu_as *as)
{
    if (!g_initialized || g_init_rc != 0) {
        g_staged = true;
        g_stage_rc = OPERATOR_LIBRARY_ERR_NULL;
        return g_stage_rc;
    }
    /* Stub blob (op_count=0, sass_region_len=0): nothing to map. Mark
     * staged so subsequent lookups return NOT_AVAILABLE cleanly via
     * g_sass_pool_gpu_va == 0. */
    if (g_handle.sass_region_len == 0) {
        g_staged = true;
        g_stage_rc = 0;
        uart_printf("[oplib] stage_to_gpu: stub blob, no SASS region "
                    "(op_count=%u)\n", (unsigned)g_handle.op_count);
        return 0;
    }

    /* The W-series dispatch FFIs compute their per-call scratch slots
     * as `pool_base + OPLIB_POOL_OFF_SCRATCH<N>`, so the pool is one
     * contiguous physical buffer (SASS in slot 0, 64 KB). */
    size_t sass_len = g_handle.sass_region_len;
    struct oplib_staged_pool sp;
    memset(&sp, 0, sizeof(sp));
    int rc = oplib_gpu_as_stage_pool(as, g_handle.sass_region, sass_len, &sp);
    if (rc != OPLIB_AS_OK) {
        g_staged = true;
        g_stage_rc = -1;
        if (rc == OPLIB_AS_ERR_TOO_BIG) {
            uart_printf("[oplib] stage_to_gpu: SASS region %zu B exceeds "
                        "the %u B self-allocated pool limit "
                        "(OPLIB_POOL_SASS_MAX_BYTES)\n",
                        sass_len, (unsigned)OPLIB_POOL_SASS_MAX_BYTES);
        } else {
            uart_printf("[oplib] stage_to_gpu: %s: %llu KB pool alloc/map "
                        "failed rc=%d\n", as->name,
                        (unsigned long long)(oplib_pool_self_bytes(sass_len) >> 10), rc);
        }
        return -1;
    }

    /* Cbuf gets its own 4 KB page. A cbuf failure makes the W-series
     * FFIs fall back to CPU but leaves the pool usable. */
    if (g_cbuf_phys == 0 || g_cbuf_gpu_va == 0) {
        if (oplib_gpu_as_stage_cbuf(as, &sp) == OPLIB_AS_OK) {
            g_cbuf_phys   = sp.cbuf_phys;
            g_cbuf_gpu_va = sp.cbuf_gpu_va;
        } else {
            uart_printf("[oplib] stage_cbuf: %s: cbuf alloc/map failed — "
                        "W-series dispatches will fall back to CPU\n",
                        as->name);
        }
    }

    stage_publish(as, &sp, sass_len);

    uart_printf("[oplib] stage_to_gpu: %zu B SASS staged at gpu_va=0x%llx "
                "(%s, self-allocated %llu KB pool, base phys=0x%llx, "
                "cbuf gpu_va=0x%llx)\n",
                sass_len, (unsigned long long)g_sass_pool_gpu_va, as->name,
                (unsigned long long)(sp.pool_bytes >> 10),
                (unsigned long long)sp.pool_phys,
                (unsigned long long)g_cbuf_gpu_va);
    return 0;
}

int oplib_pool_stage_with_as(const struct oplib_gpu_as *as)
{
    if (as == NULL) {
        return OPERATOR_LIBRARY_ERR_NULL;
    }
    if (g_staged && g_stage_rc == 0) {
        return 0;
    }
    /* A previous attempt failed (e.g. `nvgpu oplib stage` run before
     * the cold channel existed): retry from scratch. */
    g_staged = false;
    g_stage_rc = OPERATOR_LIBRARY_ERR_NULL;
    g_sass_pool_gpu_va = 0;
    g_sass_pool_n_pages = 0;
    g_sass_pool_base_phys = 0;
    g_scratch_off = 0;
    return stage_common(as);
}

void oplib_pool_unstage(void)
{
    g_staged = false;
    g_stage_rc = OPERATOR_LIBRARY_ERR_NULL;
    g_sass_pool_gpu_va = 0;
    g_sass_pool_n_pages = 0;
    g_sass_pool_base_phys = 0;
    g_scratch_off = 0;
    g_cbuf_phys = 0;
    g_cbuf_gpu_va = 0;
}

/* ---- Test-only: save and restore the staging state (#1281) ----
 *
 * test_oplib_gpu_as.c stages and unstages a pool through a fake address
 * space. After a UEFI-direct boot the cold bring-up has already staged
 * the real pool, and oplib_pool_unstage() at the end of those tests
 * dropped it for the rest of the boot. The suite saves the real state
 * before its first test and puts it back after its last one, whatever
 * the tests did in between (a failed assertion included, #512). Only the
 * bookkeeping is saved: no page is freed or mapped by either call. */
void oplib_pool_test_save_state(struct oplib_pool_saved_state *s)
{
    s->staged       = g_staged;
    s->stage_rc     = g_stage_rc;
    s->gpu_va       = g_sass_pool_gpu_va;
    s->n_pages      = g_sass_pool_n_pages;
    s->base_phys    = g_sass_pool_base_phys;
    s->scratch_off  = g_scratch_off;
    s->cbuf_phys    = g_cbuf_phys;
    s->cbuf_gpu_va  = g_cbuf_gpu_va;
}

void oplib_pool_test_restore_state(const struct oplib_pool_saved_state *s)
{
    /* Same order as stage_publish: unpublish, write the fields, publish. */
    g_staged = false;
    g_stage_rc = OPERATOR_LIBRARY_ERR_NULL;
    g_sass_pool_gpu_va    = s->gpu_va;
    g_sass_pool_n_pages   = s->n_pages;
    g_sass_pool_base_phys = s->base_phys;
    g_scratch_off         = s->scratch_off;
    g_cbuf_phys           = s->cbuf_phys;
    g_cbuf_gpu_va         = s->cbuf_gpu_va;
    g_stage_rc = s->stage_rc;
    g_staged   = s->staged;
}

size_t oplib_pool_sass_region_len(void)
{
    return (g_initialized && g_init_rc == 0) ? g_handle.sass_region_len : 0;
}

int oplib_pool_scratch_base(uint64_t *out_phys, uint64_t *out_gpu_va)
{
    if (out_phys == NULL || out_gpu_va == NULL) {
        return -1;
    }
    if (g_staged && g_stage_rc == 0 && g_sass_pool_base_phys != 0 &&
        g_sass_pool_gpu_va != 0) {
        *out_phys   = g_sass_pool_base_phys + g_scratch_off;
        *out_gpu_va = g_sass_pool_gpu_va - OPLIB_POOL_OFF_SASS + g_scratch_off;
        return 0;
    }
    return -1;
}

#if defined(PLATFORM_JETSON_ORIN_NANO)

int oplib_pool_stage_to_gpu(uint64_t inst_block_phys)
{
    /* The channel is SLM-OS's own (the cold bring-up, #1088): stage
     * into its VM. inst_block_phys is ignored. */
    (void)inst_block_phys;
    if (oplib_cold_active()) {
        return oplib_pool_stage_with_as(oplib_cold_as());
    }
    if (g_staged) {
        return g_stage_rc;
    }
    /* No cold channel with the operator library attached
     * (oplib_cold_attach): nothing to stage into. */
    g_staged = true;
    g_stage_rc = -1;
    uart_puts("[oplib] stage_to_gpu: the operator library is not attached "
              "to an SLM-OS channel (oplib_cold_attach) — not staging\n");
    return -1;
}

#else  /* !PLATFORM_JETSON_ORIN_NANO */

int oplib_pool_stage_to_gpu(uint64_t inst_block_phys)
{
    (void)inst_block_phys;
    /* Non-Jetson platforms have no GA10B GMMU. Staging is a no-op
     * stub; `oplib_pool_get_sass_gpu_va` will always return
     * NOT_AVAILABLE because g_sass_pool_gpu_va stays 0. */
    g_staged = true;
    g_stage_rc = OPERATOR_LIBRARY_ERR_NULL;
    return -1;
}

#endif /* PLATFORM_JETSON_ORIN_NANO */

int oplib_pool_get_sass_gpu_va(uint32_t op_kind, uint32_t tier, uint32_t dtype,
                                uint64_t *out_gpu_va, size_t *out_size)
{
    if (out_gpu_va == NULL || out_size == NULL) {
        return OPERATOR_LIBRARY_ERR_NULL;
    }
    if (!g_initialized || g_init_rc != 0) {
        return OPERATOR_LIBRARY_ERR_NULL;
    }
    if (!g_staged || g_stage_rc != 0 || g_sass_pool_gpu_va == 0) {
        return OPERATOR_LIBRARY_ERR_NULL;
    }
    const uint8_t *sass = NULL;
    size_t size = 0;
    int rc = operator_library_lookup(&g_handle, op_kind, tier, dtype,
                                     &sass, &size);
    if (rc != 0) {
        return rc;
    }
    /* Defensive bound check: the parser guarantees `sass` lies inside
     * `[sass_region, sass_region + sass_region_len)` and `size`
     * doesn't run past the end. But a corrupted blob (e.g. one that
     * passed the outer-header checksum but had an entry table tampered
     * with after parsing) could produce out-of-range pointers that
     * yield wild GPU VAs. Re-check here so the dispatcher never sees
     * a VA outside the staged pool. */
    if (sass < g_handle.sass_region ||
        size > g_handle.sass_region_len ||
        (size_t)(sass - g_handle.sass_region) >
            g_handle.sass_region_len - size) {
        return OPERATOR_LIBRARY_ERR_LAYOUT;
    }
    /* Translate CPU-side pointer into the embedded blob's SASS region
     * to GPU VA inside the staged pool. */
    size_t offset = (size_t)(sass - g_handle.sass_region);
    *out_gpu_va = g_sass_pool_gpu_va + offset;
    *out_size   = size;
    return 0;
}
