/*
 * slm_prog.c - Per-session GPU program (#475). See slm_prog.h and
 * docs/adr/0003-slm-gpu-graph.md.
 *
 * Shape: everything above struct slm_prog_backend is host-testable with
 * fake ops (kernel/tests/test_slm_prog.c). The Jetson backend at the
 * bottom is the only part that touches hardware.
 *
 * Page-table cost: mapping 1.1 GB with 4 KB PTEs takes about 2.2 MB of
 * tables and 280K PTEs, and a forward pass walks the whole file per
 * token, so a 4 KB TLB would miss constantly. 64 KB PTEs need 140 KB.
 * Boot models and PMM allocations of 64 KB or more are aligned for it.
 * Scattered memory (slm xload's kbuf) falls back to one 4 KB PTE per
 * page, which works and costs both of those.
 */
#include "slm_prog.h"

#include "gpu_handoff.h"
#include "slm_kernels_gen.h"
#include "nvidia/ga10b_chan.h"
#include "nvidia/ga10b_prog.h"
#include "nvidia/ga10b_qmd.h"
#include "string.h"
#include "uart.h"

/* ---- Kernels ----
 *
 * scripts/cuda/slm/ is the source of the ABI. gen-slm-kernel-table.py checks
 * its manifest's offsets against the writes below when the kernel is built,
 * and supplies registers and shared memory. All kernels take block (32,1,1). */

struct slm_sass_info {
    const char *name;
    uint32_t tier;
    uint32_t regs;
    uint32_t smem;
    uint32_t barriers;
};

static const struct slm_sass_info g_sass[SLM_SASS_COUNT] = { SLM_SASS_TABLE };

static inline void put64(uint8_t *a, uint32_t cbuf_off, uint64_t v)
{
    memcpy(a + (cbuf_off - GA10B_PROG_CBUF_ARGS_BASE), &v, 8);
}

static inline void put32(uint8_t *a, uint32_t cbuf_off, uint32_t v)
{
    memcpy(a + (cbuf_off - GA10B_PROG_CBUF_ARGS_BASE), &v, 4);
}

enum mm_variant { MM_SIMT, MM_B1, MM_B1S, MM_B8, MM_BS, MM_AHEAD, MM_BS16, MM_B64, MM_PF8, MM_PF16 };

static enum mm_variant mm_variant_of(uint32_t sass)
{
    switch (sass) {
    case SLM_SASS_MM_Q4K_SIMT: case SLM_SASS_MM_Q6K_SIMT: return MM_SIMT;
    case SLM_SASS_MM_Q4K_HMMA_B1: case SLM_SASS_MM_Q6K_HMMA_B1: return MM_B1;
    case SLM_SASS_MM_Q6K_HMMA_B1S: return MM_B1S;
    case SLM_SASS_MM_Q4K_HMMA_BS: case SLM_SASS_MM_Q6K_HMMA_BS: return MM_BS;
    case SLM_SASS_MM_Q4K_HMMA_AHEAD: return MM_AHEAD;
    case SLM_SASS_MM_Q6K_HMMA_BS16: return MM_BS16;
    case SLM_SASS_MM_Q4K_HMMA_B64: case SLM_SASS_MM_Q6K_HMMA_B64: return MM_B64;
    case SLM_SASS_MM_Q4K_HMMA_PF8: case SLM_SASS_MM_Q6K_HMMA_PF8: return MM_PF8;
    case SLM_SASS_MM_Q4K_HMMA_PF16: case SLM_SASS_MM_Q6K_HMMA_PF16: return MM_PF16;
    default: return MM_B8;
    }
}

/* Most rows a variant takes: SIMT and pf have no limit of their own, but pf is
 * checked against the exact reference up to 512 (#1744). */
static uint32_t mm_max_rows(enum mm_variant v)
{
    return v == MM_SIMT ? UINT32_MAX : v == MM_PF8 || v == MM_PF16 ? 512u : 64u;
}

/* The HMMA GQA kernels (scripts/cuda/slm/slm_gqa_hmma.cu), one pair per head
 * dim: 128 (#1167, Qwen2.5-1.5B) and 64 (#1488, Llama-3.2-1B). */
struct gqa_hmma_pair {
    uint32_t hd;
    uint32_t dec, pf;
    uint32_t dec_rows;  /* M rows (batch rows * group) one decode tile takes */
    uint32_t dec_dims;  /* output dims one decode CTA writes */
};
static const struct gqa_hmma_pair g_gqa_hmma[] = {
    { 128u, SLM_SASS_GQA_HMMA_DEC, SLM_SASS_GQA_HMMA_PF, 16u, 16u },
    { 64u, SLM_SASS_GQA_HMMA_DEC_HD64, SLM_SASS_GQA_HMMA_PF_HD64, 8u, 32u },
};

/* The pair for this op and its query heads per KV head, or NULL when no pair
 * fits: another head dim, or groups that are not whole. */
static const struct gqa_hmma_pair *gqa_hmma_for(const struct slm_prog_op *op, uint32_t *group)
{
    uint32_t nhq = op->dim[0], nhkv = op->dim[1];
    if (nhkv == 0u || nhq == 0u || nhq % nhkv != 0u) return NULL;
    for (size_t i = 0; i < sizeof(g_gqa_hmma) / sizeof(g_gqa_hmma[0]); i++) {
        if (g_gqa_hmma[i].hd == op->dim[2]) {
            *group = nhq / nhkv;
            return &g_gqa_hmma[i];
        }
    }
    return NULL;
}

static bool gqa_sass_is_hmma(uint32_t sass)
{
    for (size_t i = 0; i < sizeof(g_gqa_hmma) / sizeof(g_gqa_hmma[0]); i++) {
        if (sass == g_gqa_hmma[i].dec || sass == g_gqa_hmma[i].pf) return true;
    }
    return false;
}

/* GQA: Q.K^T and P.V on HMMA when the shape allows, the decode kernel while
 * one M tile holds every row's heads of a KV head (Qwen2.5-1.5B and
 * Llama-3.2-1B: up to 2 rows), the prefill kernel past that. The hd 128 pair
 * is faster than slm_gqa_w8 at every KV length measured (64 to 4096, #1167),
 * so the choice depends on rows only, which a prebuilt program can make. Other
 * shapes (the tiny test model, hd 32) keep slm_gqa_w8. */
static int gqa_sass(const struct slm_prog_op *op)
{
    uint32_t group = 0u;
    const struct gqa_hmma_pair *p = gqa_hmma_for(op, &group);
    if (!p) return SLM_SASS_GQA_W8;
    return (int)((uint64_t)op->rows * group <= p->dec_rows ? p->dec : p->pf);
}

/* Smallest N for the one-row Q6_K kernel that stages weights through shared
 * memory (#1488, scripts/cuda/slm/slm_mm_b1s.cu). It runs one warp per 15 rows
 * and never more, so a small N (attn_v, 256 or 512 rows) would leave the 8 SMs
 * nearly empty; 1024 rows give each about 9 warps. Time against b1 on SLM-OS:
 * 0.71 at N = 1536 (Qwen2.5-1.5B's ffn_down), the smallest N of that model or
 * Llama-3.2-1B that gets b1s. Under JetPack, where both kernels are slower:
 * 0.93 at 1024, 1.04 at 512, 1.36 at 256 (all 2026-12-22). */
#define MM_B1S_MIN_N 1024u

/* What b1s needs of its weights: an even address, because its lanes shift by
 * whole 16-bit halves, and an extent that its uint32_t offsets, counted from
 * the address rounded down to 16 bytes, can hold. */
static bool b1s_weights_ok(uint64_t w, uint32_t k, uint32_t n)
{
    uint64_t row_bytes = (uint64_t)(k / 256u) * 210u;
    return (w & 1u) == 0u && (w & 15u) + row_bytes * n <= UINT32_MAX;
}

/* Warps per CTA of slm_mm_q6k_hmma_bs16, 4 to 8, 16 weight rows each: 128 rows
 * per CTA from N = 1793 up, fewer below, to keep 13 to 16 CTAs for the 8 SMs.
 * Below N = 769 four warps make fewer than that. As bs16_nw in the harness. */
static uint32_t mm_bs16_nw(uint32_t n)
{
    uint32_t nw = n / 256u + (n % 256u != 0u ? 1u : 0u);
    return nw < 4u ? 4u : nw > 8u ? 8u : nw;
}

/* What the pf kernels need of their weights: cp.async copies 16 bytes at a time
 * for Q4_K, and Q6_K is shifted by whole 16-bit halves. */
static bool pf_weights_ok(bool q6, uint64_t w)
{
    return (w & (q6 ? 1u : 15u)) == 0u;
}

/* From 2 to 8 rows b8 beats pf8 only for a big N: it reads its weights once per
 * tile, but starts a CTA for each. On jetson-nano-2 pf8 at 9 rows took 0.74 of
 * b8's time at 2 rows for Qwen's Q6_K ffn_down (N = 1536), 0.53 for Llama's
 * (N = 2048), 1.03 at most for the other shapes up to N = 2048, and 1.3 and 1.2
 * for ffn_gate (N = 8960, 8192). Between 2048 and 8192 nothing was timed. */
#define MM_PF_FEW_ROWS_MAX_N 2048u

static bool pf_takes_it(bool q6, const struct slm_prog_op *op)
{
    return pf_weights_ok(q6, op->ptr[1]) &&
           (op->rows > 8u || op->dim[1] <= MM_PF_FEW_ROWS_MAX_N);
}

/* The pf kernel for 2 rows and up (#1744, scripts/cuda/slm/slm_mm_pf.cu). A CTA
 * of pf16 takes 128 rows of x and always computes them all, so it is the faster
 * one only while the last group is more than half full, and only for a big N:
 * at 256 rows it took 0.95 of pf8's time for N = 8960 and 1.5 for N = 256
 * (JetPack, 2026-12-23, docs/evidence/ttft-1744/kernels/). */
static uint32_t pf_sass(bool q6, uint32_t rows, uint32_t n)
{
    bool half_full = ((rows - 1u) & 127u) >= 64u;
    if (half_full && n > 512u) return q6 ? SLM_SASS_MM_Q6K_HMMA_PF16 : SLM_SASS_MM_Q4K_HMMA_PF16;
    return q6 ? SLM_SASS_MM_Q6K_HMMA_PF8 : SLM_SASS_MM_Q4K_HMMA_PF8;
}

/* Decode: B = 1 kernels. Prefill: pf, except b8 for a big N to 8 rows. Weights
 * that pf can't read stay on the kernels of a 64-row step: bs past 8 rows when
 * N is big enough to fill the SMs, otherwise b8 split per x tile. */
int slm_prog_op_sass(const struct slm_prog_op *op)
{
    if (!op) return -1;
    bool simt = (op->scal[1] & SLM_PROG_MM_SIMT) != 0u;
    uint32_t rows = op->rows;
    bool big = op->dim[1] > 256u;
    switch (op->kernel) {
    case SLM_PROG_K_RMSNORM: return SLM_SASS_RMSNORM_W8;
    case SLM_PROG_K_ROPE:
        /* #1431: the pairing is the model's, carried in scal[0]. An unknown
         * flag is refused, not guessed. */
        if (op->scal[0] & ~SLM_PROG_ROPE_NORM) return -1;
        return (op->scal[0] & SLM_PROG_ROPE_NORM) ? SLM_SASS_ROPE_NORM : SLM_SASS_ROPE;
    case SLM_PROG_K_SWIGLU: return SLM_SASS_SWIGLU_W8;
    case SLM_PROG_K_GQA: return gqa_sass(op);
    case SLM_PROG_K_ADD: return SLM_SASS_ADD_W8;
    case SLM_PROG_K_EMBED_Q4K: return SLM_SASS_EMBED_Q4K;
    case SLM_PROG_K_EMBED_Q6K: return SLM_SASS_EMBED_Q6K;
    case SLM_PROG_K_MM_Q4K:
        return simt ? SLM_SASS_MM_Q4K_SIMT : rows == 1u ? SLM_SASS_MM_Q4K_HMMA_B1
             : pf_takes_it(false, op) ? pf_sass(false, rows, op->dim[1])
             : rows > 8u && big ? SLM_SASS_MM_Q4K_HMMA_BS : SLM_SASS_MM_Q4K_HMMA_B8;
    case SLM_PROG_K_MM_Q6K:
        return simt ? SLM_SASS_MM_Q6K_SIMT
             : rows == 1u ? (op->dim[1] >= MM_B1S_MIN_N ? SLM_SASS_MM_Q6K_HMMA_B1S
                                                        : SLM_SASS_MM_Q6K_HMMA_B1)
             : pf_takes_it(true, op) ? pf_sass(true, rows, op->dim[1])
             : rows > 8u && big ? SLM_SASS_MM_Q6K_HMMA_BS16 : SLM_SASS_MM_Q6K_HMMA_B8;
    default:
        return -1;
    }
}

/* Warps per CTA of a B = 1 matmul: enough tiles to fill the SMs, never more
 * warps than weight blocks. As mm_nw in the harness. */
static uint32_t mm_nw(uint32_t k, uint32_t n)
{
    uint32_t grid = (n + 14u) / 15u;
    uint32_t want = (200u + grid - 1u) / grid;
    uint32_t nw = k / 256u < 8u ? k / 256u : 8u;
    if (want < nw) nw = want;
    return nw ? nw : 1u;
}

/* Largest element count a launch can cover: grid fields are 32-bit. */
static bool total_of(const struct slm_prog_op *op, uint32_t *total)
{
    uint64_t t = (uint64_t)op->rows * op->dim[0];
    if (t == 0u || t > 0x7FFFFFFFu) return false;
    *total = (uint32_t)t;
    return true;
}

/* CTAs of an elementwise launch and, in *span, the chunks of 512 elements each
 * one does. The GPU starts about 70 CTAs per us, so one warp of 32 elements per
 * CTA made a 64-row SwiGLU wait for 17920 launches (#1166). 64 CTAs of 8 warps
 * are twice what the 8 SMs hold at once. As SLM_SPAN_OF and SLM_SPAN_GRID in
 * scripts/cuda/slm/slm_chunks.h. */
static uint32_t elementwise_grid(uint32_t total, uint32_t *span)
{
    uint32_t chunks = (total + 511u) / 512u;
    *span = (chunks + 63u) / 64u;
    return (chunks + *span - 1u) / *span;
}

int slm_prog_encode(const struct slm_prog_op *op, uint32_t sass, uint64_t shader_va,
                    struct ga10b_prog_launch *l, uint8_t *args)
{
    if (!op || !l || !args || shader_va == 0u || sass >= SLM_SASS_COUNT || op->rows == 0u) {
        return -1;
    }
    memset(l, 0, sizeof(*l));
    memset(args, 0, GA10B_PROG_CBUF_ARGS_MAX);
    l->shader_gpu_va = shader_va;
    l->args = args;
    l->register_count_v = g_sass[sass].regs;
    l->smem_size_bytes = g_sass[sass].smem;
    l->barrier_count = g_sass[sass].barriers;
    l->block_x = 32;
    l->block_y = 1;
    l->block_z = 1;
    l->grid_y = 1;
    l->grid_z = 1;

    uint32_t rows = op->rows;
    uint32_t total = 0, span = 1;
    switch (op->kernel) {
    case SLM_PROG_K_MM_Q4K:
    case SLM_PROG_K_MM_Q6K: {
        uint32_t k = op->dim[0], n = op->dim[1], flags = op->scal[0];
        enum mm_variant v = mm_variant_of(sass);
        if (k == 0u || n == 0u || !op->ptr[0] || !op->ptr[1] || !op->ptr[2] ||
            (op->ptr[0] & 15u) || ((v == MM_B1 || v == MM_B1S) && rows != 1u) ||
            rows > mm_max_rows(v) || (v == MM_AHEAD && (op->ptr[1] & 15u)) ||
            ((v == MM_PF8 || v == MM_PF16) &&
             ((k & 255u) != 0u || !pf_weights_ok(op->kernel == SLM_PROG_K_MM_Q6K, op->ptr[1]))) ||
            (v == MM_B1S && !b1s_weights_ok(op->ptr[1], k, n))) {
            return -1;
        }
        l->grid_x = (n + 14u) / 15u;    /* a tile holds 15 weight rows */
        switch (v) {
        case MM_SIMT:
            l->grid_x = n;
            l->grid_y = rows;
            break;
        case MM_B1: {
            uint32_t nw = mm_nw(k, n);
            l->block_y = nw;
            flags |= nw << 8;
            break;
        }
        case MM_B1S:
            break;      /* one warp per tile, as the defaults above */
        case MM_BS:
            l->grid_x = (n + 119u) / 120u;
            l->block_y = 8;
            break;
        case MM_AHEAD:
            l->grid_x = n / 128u + (n % 128u != 0u ? 1u : 0u);
            l->block_y = 8;
            break;
        case MM_BS16: {
            uint32_t nw = mm_bs16_nw(n);
            l->grid_x = (n + 16u * nw - 1u) / (16u * nw);
            l->block_y = nw;
            flags |= nw << 8;
            break;
        }
        case MM_PF8:
        case MM_PF16: {
            /* x groups count in grid x, so that the CTAs that read the same
             * weights start next to each other. */
            uint32_t groups = v == MM_PF8 ? (rows + 63u) >> 6 : (rows + 127u) >> 7;
            uint32_t nw = v == MM_PF16 ? 6u : n > 2048u ? 8u : mm_bs16_nw(n * groups);
            l->grid_x = groups;
            l->grid_y = n / (16u * nw) + (n % (16u * nw) != 0u ? 1u : 0u);
            l->block_y = nw;
            flags |= (nw << 8) | SLM_PROG_MM_XFIRST;
            break;
        }
        case MM_B64:
            /* One CTA per (tile, x tile): flags SPLIT_XT, the whole K as the range. */
            l->grid_y = (rows + 7u) >> 3;
            flags |= SLM_PROG_MM_SPLIT_XT | ((k / 256u) << 16);
            break;
        case MM_B8:
            /* Past 8 rows: one CTA per (tile, x tile of 8 rows). */
            if (rows > 8u) {
                l->grid_y = (rows + 7u) >> 3;
                flags |= SLM_PROG_MM_SPLIT_XT;
            }
            break;
        }
        put64(args, 0x160, op->ptr[0]);
        put64(args, 0x168, op->ptr[1]);
        put64(args, 0x170, op->ptr[2]);
        put64(args, 0x178, op->ptr[3]);     /* bias: null when absent */
        put32(args, 0x180, k);
        put32(args, 0x184, n);
        put32(args, 0x188, rows);
        put32(args, 0x18C, flags);
        l->args_len = 0x30;
        return 0;
    }
    case SLM_PROG_K_EMBED_Q4K:
    case SLM_PROG_K_EMBED_Q6K:
        if (op->dim[0] == 0u || !op->ptr[0] || !op->ptr[1] || !op->ptr[2]) return -1;
        put64(args, 0x160, op->ptr[0]);
        put64(args, 0x168, op->ptr[1]);
        put64(args, 0x170, op->ptr[2]);
        put32(args, 0x178, op->dim[0]);
        put32(args, 0x17C, rows);
        l->args_len = 0x20;
        l->grid_x = rows;
        return 0;
    case SLM_PROG_K_RMSNORM:
        if (op->dim[0] == 0u || (op->dim[0] & 31u) || !op->ptr[0] || !op->ptr[1] || !op->ptr[2]) {
            return -1;
        }
        put64(args, 0x160, op->ptr[0]);
        put64(args, 0x168, op->ptr[1]);
        put64(args, 0x170, op->ptr[2]);
        put32(args, 0x178, op->dim[0]);
        put32(args, 0x17C, rows);
        put32(args, 0x180, op->scal[0]);
        l->args_len = 0x24;
        l->grid_x = rows;
        l->block_y = 8;
        return 0;
    case SLM_PROG_K_ADD:
    case SLM_PROG_K_SWIGLU:
        if (!total_of(op, &total) || !op->ptr[0] || !op->ptr[1] || !op->ptr[2]) return -1;
        put64(args, 0x160, op->ptr[0]);
        put64(args, 0x168, op->ptr[1]);
        put64(args, 0x170, op->ptr[2]);
        put32(args, 0x178, total);
        l->grid_x = elementwise_grid(total, &span);
        put32(args, 0x17C, span);
        l->args_len = 0x20;
        l->block_y = 8;
        return 0;
    case SLM_PROG_K_ROPE:
        if (op->dim[0] == 0u || op->dim[1] == 0u || (op->dim[1] & 31u) ||
            !op->ptr[0] || !op->ptr[1] || !op->ptr[2] || !op->ptr[3]) {
            return -1;
        }
        put64(args, 0x160, op->ptr[0]);
        put64(args, 0x168, op->ptr[1]);
        put64(args, 0x170, op->ptr[2]);
        put64(args, 0x178, op->ptr[3]);
        put32(args, 0x180, op->dim[0]);
        put32(args, 0x184, op->dim[1]);
        put32(args, 0x188, rows);
        l->args_len = 0x2C;
        l->grid_x = op->dim[0];
        l->grid_y = rows;
        return 0;
    case SLM_PROG_K_GQA:
        if (op->dim[0] == 0u || op->dim[1] == 0u || op->dim[2] == 0u || (op->dim[2] & 31u) ||
            op->dim[2] > 256u || !op->ptr[0] || !op->ptr[1] || !op->ptr[2] || !op->ptr[3] ||
            !op->ptr[4]) {
            return -1;
        }
        put64(args, 0x160, op->ptr[0]);
        put64(args, 0x168, op->ptr[1]);
        put64(args, 0x170, op->ptr[2]);
        put64(args, 0x178, op->ptr[3]);
        put64(args, 0x180, op->ptr[4]);
        put32(args, 0x188, op->dim[0]);
        put32(args, 0x18C, op->dim[1]);
        put32(args, 0x190, op->dim[2]);
        put32(args, 0x194, rows);
        l->args_len = 0x38;
        if (gqa_sass_is_hmma(sass)) {
            /* Grids from slm_gqa_hmma.cu: a CTA per KV head and dec_dims
             * output dims (decode, 8 warps), or per KV head and four 16-row
             * M tiles (prefill, 4 warps). The kernels write nothing outside
             * their shape, the other head dim's included, so refuse it
             * here. */
            uint32_t group = 0u;
            const struct gqa_hmma_pair *p = gqa_hmma_for(op, &group);
            if (!p || (sass != p->dec && sass != p->pf)) return -1;
            /* q, k and v are read 16 bytes at a time, pos as u32, out
             * written 4 bytes at a time. */
            if (((op->ptr[0] | op->ptr[1] | op->ptr[2]) & 15u) != 0u ||
                ((op->ptr[3] | op->ptr[4]) & 3u) != 0u) {
                return -1;
            }
            uint64_t m = (uint64_t)rows * group;
            l->grid_x = op->dim[1];
            if (sass == p->dec) {
                if (m > p->dec_rows) return -1;
                l->grid_y = p->hd / p->dec_dims;
                l->block_y = 8;
            } else {
                l->grid_y = (uint32_t)(((m + 15u) / 16u + 3u) / 4u);
                l->block_y = 4;
            }
            return 0;
        }
        l->grid_x = op->dim[0];
        l->grid_y = rows;
        l->block_y = 8;
        return 0;
    default:
        return -1;
    }
}

/* ---- Sessions ---- */

struct prog_shape {
    struct ga10b_prog p;
    bool used;
};

struct prog_session {
    bool open;
    bool dead;
    bool quiesced;          /* dead, but the channel was recovered: the GPU can't touch it */
    bool close_pending;     /* closed while the lock was held elsewhere */
    const struct slm_prog_backend *be;
    /* The model bytes this session maps, for slm_prog_weights_mapped. */
    uintptr_t weights_cpu;
    uint64_t weights_bytes;
    struct ga10b_dma data;
    struct ga10b_dma control;
    uint64_t data_va, control_va;
    uint64_t data_va_size, control_va_size;
    uint8_t *step_cpu;
    uint32_t step_bytes;
    int wmap;
    /* GQA fell back to slm_gqa_w8 (no HMMA SASS) and that was printed. */
    bool gqa_w8_noted;
    /* The same for Q6_K at one row: no slm_mm_q6k_hmma_b1s, so b1. */
    bool q6k_b1_noted;
    /* The same for prefill matmuls on slm_mm_*_hmma_bs (older SASS). */
    bool mm_bs_noted;
    /* The same for pf matmuls on the kernels of a 64-row step (#1744). */
    bool mm_pf_noted;
    struct prog_shape shapes[SLM_PROG_SHAPES];
};

/* A weights mapping outlives sessions: the same model is often launched
 * again, and a boot model's pages never go away. Owned pages can be freed
 * by `slm unload`, so an owned mapping is dropped with its last session.
 * VA is bump-allocated with no way back, so ranges are kept for reuse. */
struct prog_wmap {
    const void *cpu;
    uint64_t bytes;
    uint64_t va;
    uint64_t va_size;
    uint32_t refs;
    bool big;
    bool mapped;
};

#define WMAP_MAX 4
#define VA_FREE_MAX 16

struct prog_va_range {
    uint64_t va;
    uint64_t size;
    bool big;       /* its PDE0s hold big-page tables */
};

static struct prog_session g_sessions[SLM_PROG_MAX_SESSIONS];
static struct prog_wmap g_wmaps[WMAP_MAX];
static struct prog_va_range g_va_free[VA_FREE_MAX];
static const struct slm_prog_backend *g_backend_override;
/* Test hook (#1231): no backend at all, the platform's included, so the
 * "no channel" path can be tested on a boot that has one. */
static bool g_backend_none;
static uint32_t g_leaked_sessions;

/* Weights whose close found the TLB invalidate failing: their PTEs are gone
 * but the GPU's TLB may still translate them, so they count as mapped for
 * good (#1159). Written under the lock, read without it. Past the table's
 * size every range counts. */
#define LEAKED_WEIGHTS_MAX 4
struct prog_leaked_weights {
    uintptr_t cpu;
    uint64_t bytes;
};
static struct prog_leaked_weights g_leaked_weights[LEAKED_WEIGHTS_MAX];
static uint32_t g_leaked_weights_n;

/* ---- Lock ----
 *
 * One lock covers the tables above, the cold channel's GPU VM and the one
 * program in flight.
 *
 * The VM: its VA bump allocator and its page tables, whoever writes them.
 * This file writes them under the lock (open and close); every other
 * writer takes the same lock through slm_prog_vm_lock (#1173): the
 * operator library's cold address space (oplib_gpu_as.c, including
 * `nvgpu oplib wpool`), the cold sched / eviction / MNIST pipeline builds
 * and oplib_cold_lookup. ga10b_vm_reserve is a plain bump allocator and
 * ga10b_vm_map allocates a table and then writes the entry pointing at
 * it, so two writers at once could get the same VA, or one could
 * overwrite the other's new table and lose its mappings.
 *
 * The program in flight: run_step holds the lock from submit to the end
 * of its wait, so the in-flight flag in slm_ffi.c always belongs to the
 * step that set it (the shell and slm-runner each have a session) and
 * slm_gpu_prog_finished can only clear its own.
 *
 * Lock order: this lock, then the GPU dispatch lock (submit, l2_evict and
 * the TLB invalidate take it inside). Never the reverse: no VM writer
 * holds the dispatch lock, and a taker with IRQs masked, as every
 * dispatch-lock holder is, makes one try and gets SLM_PROG_ERR_BUSY, so
 * no ABBA is possible. The VM writers outside this file take no other
 * lock of slm_prog's and never call back into it while they hold this one.
 *
 * Not a spinlock: the holder waits for the GPU with IRQs on and yields, and
 * may be preempted. A waiter yields too (be->relax), never spins with IRQs
 * masked (#1093): with IRQs off it only tries once. A wait is bounded at
 * 9 s (PROG_LOCK_WAIT_US below), which no healthy holder comes near; past
 * that the caller gets SLM_PROG_ERR_BUSY. slm_prog_close can't fail, so a
 * close that can't take the lock marks the session and the holder frees it
 * on unlock, whether the holder is slm_prog or another VM writer.
 *
 * Such a deferred close keeps the session's PTEs, its weights mapping
 * included, until the holder finishes it, but its caller (GpuProgram's
 * Drop) has already returned and dropped the registry pin that kept
 * `slm unload` from freeing those weights (#1159). The registry's unload
 * therefore also asks slm_prog_weights_mapped, which reads the session
 * table without this lock: a session counts until session_free has
 * removed its PTEs and invalidated the TLB.
 *
 * g_lock holds who has it (enum lock_holder), for the contention counters
 * in slm_prog_vm_lock_stats. */
enum lock_holder {
    HOLD_NONE = 0u,
    HOLD_PROG,      /* build, patch, steps: no VM writes */
    HOLD_MAP,       /* slm_prog_open / slm_prog_close: VM writes */
    HOLD_VM,        /* another VM writer, through slm_prog_vm_lock */
};
static uint32_t g_lock;
static struct slm_prog_vm_lock_stats g_vm_stats;

/* A step timeout, then the channel recovery it starts (#1171), then a
 * second. */
#define PROG_RECOVERY_BUDGET_MS 3000u
#define PROG_LOCK_WAIT_US \
    (((uint64_t)SLM_PROG_STEP_TIMEOUT_MS + PROG_RECOVERY_BUDGET_MS + 1000u) * 1000u)

static bool lock_try(uint32_t who)
{
    uint32_t free_word = HOLD_NONE;
    return __atomic_compare_exchange_n(&g_lock, &free_word, who, false, __ATOMIC_ACQUIRE,
                                       __ATOMIC_RELAXED);
}

static void count(uint32_t *c)
{
    __atomic_fetch_add(c, 1u, __ATOMIC_RELAXED);
}

/* An acquisition by `who` found the lock held by `holder`. */
static void note_wait(uint32_t who, uint32_t holder)
{
    if (who == HOLD_VM) {
        if (holder == HOLD_MAP) count(&g_vm_stats.vm_waited_on_map);
        if (holder == HOLD_PROG) count(&g_vm_stats.vm_waited_on_prog);
        if (holder == HOLD_VM) count(&g_vm_stats.vm_waited_on_vm);
    } else if (holder == HOLD_VM) {
        count(who == HOLD_MAP ? &g_vm_stats.map_waited_on_vm : &g_vm_stats.prog_waited_on_vm);
    }
}

static int prog_lock(const struct slm_prog_backend *be, uint32_t who)
{
    if (lock_try(who)) return 0;
    note_wait(who, __atomic_load_n(&g_lock, __ATOMIC_RELAXED));
    if (!be || (be->irqs_enabled && !be->irqs_enabled())) return SLM_PROG_ERR_BUSY;
    uint64_t t0 = be->now_us();
    for (;;) {
        be->relax();
        if (lock_try(who)) return 0;
        if (be->now_us() - t0 >= PROG_LOCK_WAIT_US) return SLM_PROG_ERR_BUSY;
    }
}

static void session_free(struct prog_session *s);

static void prog_unlock(void)
{
    for (;;) {
        for (unsigned i = 0; i < SLM_PROG_MAX_SESSIONS; i++) {
            struct prog_session *s = &g_sessions[i];
            if (s->open && __atomic_load_n(&s->close_pending, __ATOMIC_ACQUIRE)) {
                session_free(s);
            }
        }
        __atomic_store_n(&g_lock, HOLD_NONE, __ATOMIC_RELEASE);
        /* A close that failed to take the lock after the scan above: take it
         * back and free that session, or leave it to whoever has it now. */
        bool pending = false;
        for (unsigned i = 0; i < SLM_PROG_MAX_SESSIONS; i++) {
            if (__atomic_load_n(&g_sessions[i].close_pending, __ATOMIC_ACQUIRE)) pending = true;
        }
        if (!pending || !lock_try(HOLD_MAP)) return;
    }
}

static const struct slm_prog_backend *jetson_backend(void);
static const struct slm_prog_backend *platform_lock_backend(void);
static const char *platform_reason(void);

static const struct slm_prog_backend *backend(void)
{
    if (g_backend_none) return NULL;
    return g_backend_override ? g_backend_override : jetson_backend();
}

/* What a VM writer outside this file waits with. Not backend(): on Jetson
 * that is NULL until the operator library is attached, and attach itself
 * writes the VM. */
static const struct slm_prog_backend *lock_backend(void)
{
    return g_backend_override ? g_backend_override : platform_lock_backend();
}

int slm_prog_vm_lock(void)
{
    int rc = prog_lock(lock_backend(), HOLD_VM);
    count(rc == 0 ? &g_vm_stats.vm_takes : &g_vm_stats.vm_busy);
    return rc;
}

void slm_prog_vm_unlock(void)
{
    prog_unlock();
}

void slm_prog_vm_lock_stats(struct slm_prog_vm_lock_stats *out)
{
    if (!out) return;
    out->vm_takes = __atomic_load_n(&g_vm_stats.vm_takes, __ATOMIC_RELAXED);
    out->vm_busy = __atomic_load_n(&g_vm_stats.vm_busy, __ATOMIC_RELAXED);
    out->vm_waited_on_map = __atomic_load_n(&g_vm_stats.vm_waited_on_map, __ATOMIC_RELAXED);
    out->vm_waited_on_prog = __atomic_load_n(&g_vm_stats.vm_waited_on_prog, __ATOMIC_RELAXED);
    out->vm_waited_on_vm = __atomic_load_n(&g_vm_stats.vm_waited_on_vm, __ATOMIC_RELAXED);
    out->map_waited_on_vm = __atomic_load_n(&g_vm_stats.map_waited_on_vm, __ATOMIC_RELAXED);
    out->prog_waited_on_vm = __atomic_load_n(&g_vm_stats.prog_waited_on_vm, __ATOMIC_RELAXED);
}

void slm_prog_backend_set_none(void)
{
    slm_prog_backend_set(NULL);
    g_backend_none = true;
}

void slm_prog_backend_set(const struct slm_prog_backend *b)
{
    g_backend_none = false;
    g_backend_override = b;
    g_lock = HOLD_NONE;
    memset(&g_vm_stats, 0, sizeof(g_vm_stats));
    g_leaked_sessions = 0u;
    memset(g_leaked_weights, 0, sizeof(g_leaked_weights));
    g_leaked_weights_n = 0u;
    /* Tests run against several fake VMs: forget what the last one held. */
    memset(g_wmaps, 0, sizeof(g_wmaps));
    memset(g_va_free, 0, sizeof(g_va_free));
    memset(g_sessions, 0, sizeof(g_sessions));
}

/* Ranges are 2 MB aligned and whole, so none shares a PDE0 with another.
 * A PDE0 keeps the page size it first had (tables are never given back), so
 * a free range is only reused for the same size and the same page size. */
static uint64_t va_get(const struct slm_prog_backend *be, uint64_t size, bool big)
{
    for (unsigned i = 0; i < VA_FREE_MAX; i++) {
        if (g_va_free[i].va != 0u && g_va_free[i].size == size && g_va_free[i].big == big) {
            uint64_t va = g_va_free[i].va;
            g_va_free[i].va = 0u;
            return va;
        }
    }
    return ga10b_vm_reserve(be->vm, size, GA10B_VM_PDE0_SPAN, false);
}

static void va_put(uint64_t va, uint64_t size, bool big)
{
    for (unsigned i = 0; i < VA_FREE_MAX; i++) {
        if (g_va_free[i].va == 0u) {
            g_va_free[i].va = va;
            g_va_free[i].size = size;
            g_va_free[i].big = big;
            return;
        }
    }
    /* Table full: the VA stays unused. 128 GB of user VA allows it. */
}

static uint64_t span_round(uint64_t n)
{
    return (n + GA10B_VM_PDE0_SPAN - 1u) & ~(uint64_t)(GA10B_VM_PDE0_SPAN - 1u);
}

static uint64_t big_round(uint64_t n)
{
    return (n + GA10B_BIG_PAGE_SIZE - 1u) & ~(uint64_t)(GA10B_BIG_PAGE_SIZE - 1u);
}

static uint32_t rd_table_pages(const struct slm_prog_backend *be)
{
    return be->vm->table_pages;
}

/* Map a weights file. Contiguous and 64 KB aligned: big pages, rounded up
 * to 64 KB (read-only, and only ever read in bounds). Otherwise 4 KB per
 * page, each translated on its own. Returns 0 or SLM_PROG_ERR_*. */
static int map_weights_fresh(const struct slm_prog_backend *be, struct prog_wmap *w)
{
    uint64_t bytes = w->bytes;
    uint64_t va_size = span_round(bytes);
    uint32_t flags = GA10B_MAP_CACHEABLE | GA10B_MAP_RO;
    uint64_t phys = be->virt_to_phys(w->cpu);
    w->big = phys != 0u && be->is_contiguous(w->cpu, bytes) &&
             (phys & (GA10B_BIG_PAGE_SIZE - 1u)) == 0u;
    const uint8_t *c = (const uint8_t *)w->cpu;
    if (!w->big && ((uintptr_t)c & (GA10B_PAGE_SIZE - 1u)) != 0u) return SLM_PROG_ERR_ARG;
    uint64_t va = va_get(be, va_size, w->big);
    if (va == 0u) return SLM_PROG_ERR_MAP;
    int rc;
    if (w->big) {
        rc = ga10b_vm_map_big(be->ops, be->vm, va, phys, big_round(bytes), flags);
    } else {
        rc = GA10B_CHAN_OK;
        for (uint64_t off = 0; off < bytes && rc == GA10B_CHAN_OK; off += GA10B_PAGE_SIZE) {
            uint64_t ph = be->virt_to_phys(c + off);
            rc = ph ? ga10b_vm_map(be->ops, be->vm, va + off, ph, GA10B_PAGE_SIZE, flags)
                    : GA10B_CHAN_ERR_VA;
        }
    }
    if (rc != GA10B_CHAN_OK) {
        /* Pull down whatever part was written. */
        ga10b_vm_unmap(be->ops, be->vm, va, w->big ? big_round(bytes) : bytes);
        va_put(va, va_size, w->big);
        return rc == GA10B_CHAN_ERR_NOMEM ? SLM_PROG_ERR_NOMEM : SLM_PROG_ERR_MAP;
    }
    /* The loader may have left dirty lines (a copy into PMM pages); GPU reads
     * go to DRAM. Boot models were cleaned by the stub, this is then a no-op
     * walk. Once per mapping, not per session. */
    be->ops->cache_clean(be->ops->ctx, w->cpu, bytes);
    w->va = va;
    w->va_size = va_size;
    w->mapped = true;
    return 0;
}

static int wmap_get(const struct slm_prog_backend *be, const void *cpu, uint64_t bytes, int *idx)
{
    int free_slot = -1;
    for (int i = 0; i < WMAP_MAX; i++) {
        struct prog_wmap *w = &g_wmaps[i];
        if (w->mapped && w->cpu == cpu && w->bytes == bytes) {
            w->refs++;
            *idx = i;
            return 0;
        }
        if (!w->mapped && free_slot < 0) free_slot = i;
    }
    if (free_slot < 0) {
        /* Every slot holds a mapping. Drop one nobody uses. */
        for (int i = 0; i < WMAP_MAX; i++) {
            struct prog_wmap *w = &g_wmaps[i];
            if (w->refs == 0u) {
                ga10b_vm_unmap(be->ops, be->vm, w->va, w->big ? big_round(w->bytes) : w->bytes);
                va_put(w->va, w->va_size, w->big);
                w->mapped = false;
                free_slot = i;
                break;
            }
        }
        if (free_slot < 0) return SLM_PROG_ERR_NOMEM;
    }
    struct prog_wmap *w = &g_wmaps[free_slot];
    memset(w, 0, sizeof(*w));
    w->cpu = cpu;
    w->bytes = bytes;
    int rc = map_weights_fresh(be, w);
    if (rc != 0) {
        memset(w, 0, sizeof(*w));
        return rc;
    }
    w->refs = 1;
    *idx = free_slot;
    return 0;
}

/* Sessions keep a mapping alive through refs. A mapping at zero refs
 * stays in place for the next launch only if its pages cannot go away:
 * the registry's owned pages are freed on unload, boot-model pages are
 * not. Telling them apart needs the registry, so every mapping is
 * dropped with its last session; relaunch costs a few ms of PTE writes. */
static void wmap_put(const struct slm_prog_backend *be, int idx)
{
    struct prog_wmap *w = &g_wmaps[idx];
    if (w->refs > 0u) w->refs--;
    if (w->refs == 0u && w->mapped) {
        ga10b_vm_unmap(be->ops, be->vm, w->va, w->big ? big_round(w->bytes) : w->bytes);
        va_put(w->va, w->va_size, w->big);
        memset(w, 0, sizeof(*w));
    }
}

static struct prog_session *session(int32_t h)
{
    if (h < 0 || h >= SLM_PROG_MAX_SESSIONS || !g_sessions[h].open) return NULL;
    return &g_sessions[h];
}

static uint32_t align256(uint32_t v)
{
    return (v + 255u) & ~255u;
}

/* The second pushbuffer of a shape. Only decode steps are profiled, so they
 * carry the marked copy; only prompt steps can do without logits, so they
 * carry the cut one (#1166). */
static uint32_t shape_copy(unsigned shape)
{
    return shape == 0u ? GA10B_PROG_F_MARKS : GA10B_PROG_F_CUT;
}

static uint64_t control_bytes(const struct slm_prog_open_args *a)
{
    uint64_t total = align256(a->step_bytes);
    uint32_t f = (a->flags & SLM_PROG_FLAG_PROFILE) ? GA10B_PROG_F_PROFILE : 0u;
    /* Room for the injected acquire in the sizes below as well. */
    f |= (a->flags & SLM_PROG_FLAG_INJECT_HANG) ? GA10B_PROG_F_INJECT_HANG : 0u;
    for (unsigned s = 0; s < SLM_PROG_SHAPES; s++) {
        if (a->max_launches[s] == 0u) continue;
        uint32_t pb, q, c, se;
        ga10b_prog_sizes(a->max_launches[s], f | shape_copy(s), &pb, &q, &c, &se);
        total += (uint64_t)align256(pb) + align256(q) + align256(c) + align256(se);
    }
    return (total + GA10B_PAGE_SIZE - 1u) & ~(uint64_t)(GA10B_PAGE_SIZE - 1u);
}

uint32_t slm_prog_leaked_sessions(void)
{
    return g_leaked_sessions;
}

/* Under the lock. Published before the session's `open` goes false. */
static void leak_weights(uintptr_t cpu, uint64_t bytes)
{
    uint32_t n = g_leaked_weights_n;
    if (n < LEAKED_WEIGHTS_MAX) {
        __atomic_store_n(&g_leaked_weights[n].cpu, cpu, __ATOMIC_RELAXED);
        __atomic_store_n(&g_leaked_weights[n].bytes, bytes, __ATOMIC_RELAXED);
    }
    if (n <= LEAKED_WEIGHTS_MAX) __atomic_store_n(&g_leaked_weights_n, n + 1u, __ATOMIC_RELEASE);
}

static void session_free(struct prog_session *s)
{
    const struct slm_prog_backend *be = s->be;
    /* A dead session's last step timed out or its evict failed: the GPU may
     * still be running it, and L2 may hold its dirty lines. Either can land
     * on these pages after they are reused (the CPU KV cache the fallback
     * allocates next, say). Unless the channel recovery that followed
     * (#1171) quiesced it, its arena, control pages and VA ranges are
     * leaked on purpose; the PTEs still go, so a late GPU access faults
     * instead. A recovered channel preempted or reset the program,
     * restarted its GPFIFO and evicted L2: nothing of it is left to run. */
    bool leak = s->dead && !s->quiesced;
    if (s->data.cpu) {
        if (s->data_va) {
            ga10b_vm_unmap(be->ops, be->vm, s->data_va, big_round(s->data.size));
        }
    }
    if (s->control.cpu && s->control_va) {
        ga10b_vm_unmap(be->ops, be->vm, s->control_va, s->control.size);
    }
    if (s->wmap >= 0) wmap_put(be, s->wmap);
    /* Unmapped PTEs are only gone once the TLB says so. If that fails
     * the pages stay allocated rather than reused under a live walk. */
    if (be->tlb_invalidate && be->tlb_invalidate() != 0) {
        uart_puts("[slm-prog] TLB invalidate failed on close: leaking the arena, "
                  "and its weights stay mapped for unload\n");
        g_leaked_sessions++;
        /* The TLB may still translate the weights: keep `slm unload` from
         * freeing them (#1159). */
        uint64_t wb = __atomic_load_n(&s->weights_bytes, __ATOMIC_RELAXED);
        if (wb != 0u) leak_weights(__atomic_load_n(&s->weights_cpu, __ATOMIC_RELAXED), wb);
    } else if (leak) {
        uart_printf("[slm-prog] GPU step failed: leaking this session's %llu KB arena "
                    "(the GPU may still write it)\n",
                    (unsigned long long)((s->data.size + s->control.size) / 1024u));
        g_leaked_sessions++;
    } else {
        if (s->data.cpu) ga10b_dma_free(be->ops, &s->data);
        if (s->control.cpu) ga10b_dma_free(be->ops, &s->control);
        if (s->data_va) va_put(s->data_va, s->data_va_size, true);
        if (s->control_va) va_put(s->control_va, s->control_va_size, false);
    }
    /* Released after the PTEs went and the TLB was invalidated (or, if
     * that failed, after the weights went into g_leaked_weights):
     * slm_prog_weights_mapped stops counting this session here (#1159). */
    __atomic_store_n(&s->open, false, __ATOMIC_RELEASE);
    memset(s, 0, sizeof(*s));
}

int slm_prog_weights_mapped(const void *cpu, uint64_t bytes)
{
    uintptr_t lo = (uintptr_t)cpu;
    if (bytes == 0u) return 0;
    for (unsigned i = 0; i < SLM_PROG_MAX_SESSIONS; i++) {
        struct prog_session *s = &g_sessions[i];
        if (!__atomic_load_n(&s->open, __ATOMIC_ACQUIRE)) continue;
        uintptr_t w = __atomic_load_n(&s->weights_cpu, __ATOMIC_RELAXED);
        uint64_t n = __atomic_load_n(&s->weights_bytes, __ATOMIC_RELAXED);
        if (n != 0u && w < lo + bytes && lo < w + n) return 1;
    }
    /* After the sessions: a session seen closed above leaked its weights
     * before it closed. */
    uint32_t leaked = __atomic_load_n(&g_leaked_weights_n, __ATOMIC_ACQUIRE);
    if (leaked > LEAKED_WEIGHTS_MAX) return 1;
    for (uint32_t i = 0; i < leaked; i++) {
        uintptr_t w = __atomic_load_n(&g_leaked_weights[i].cpu, __ATOMIC_RELAXED);
        uint64_t n = __atomic_load_n(&g_leaked_weights[i].bytes, __ATOMIC_RELAXED);
        if (w < lo + bytes && lo < w + n) return 1;
    }
    return 0;
}

int slm_prog_available(void)
{
    return backend() != NULL;
}

const char *slm_prog_reason_for(bool uefi, bool library_empty, bool channel_up, bool attached)
{
    if (!uefi) return SLM_PROG_WHY_NOT_UEFI;
    /* First: with no SASS nothing later can succeed, and the cold bring-up
     * stops at MNIST, which would otherwise read as a GPU fault. */
    if (library_empty) return SLM_PROG_WHY_NO_SASS;
    if (!channel_up) return SLM_PROG_WHY_NO_CHANNEL;
    if (!attached) return SLM_PROG_WHY_NOT_ATTACHED;
    return NULL;
}

const char *slm_prog_unavailable_reason(void)
{
    if (backend() != NULL) return NULL;
    /* Not platform_reason(): on a UEFI-direct boot it finds nothing wrong
     * and would return NULL while slm_prog_available() is 0. */
    if (g_backend_none) return SLM_PROG_WHY_TEST_NONE;
    return platform_reason();
}

static int open_locked(const struct slm_prog_backend *be, const struct slm_prog_open_args *a,
                       struct slm_prog_open_out *out);

int slm_prog_open(const struct slm_prog_open_args *a, struct slm_prog_open_out *out)
{
    const struct slm_prog_backend *be = backend();
    if (!be) return SLM_PROG_ERR_NO_BACKEND;
    if (!a || !out || (a->weights && a->weights_bytes == 0u) || a->data_bytes == 0u ||
        a->data_bytes > 0xFFFF0000ull || a->barrier >= GA10B_PROG_BARRIER_COUNT) {
        return SLM_PROG_ERR_ARG;
    }
    int rc = prog_lock(be, HOLD_MAP);
    if (rc != 0) return rc;
    rc = open_locked(be, a, out);
    prog_unlock();
    return rc;
}

static int open_locked(const struct slm_prog_backend *be, const struct slm_prog_open_args *a,
                       struct slm_prog_open_out *out)
{
    int32_t h = -1;
    for (int32_t i = 0; i < SLM_PROG_MAX_SESSIONS; i++) {
        if (!g_sessions[i].open) {
            h = i;
            break;
        }
    }
    if (h < 0) return SLM_PROG_ERR_NOMEM;
    struct prog_session *s = &g_sessions[h];
    memset(s, 0, sizeof(*s));
    s->be = be;
    s->wmap = -1;
    __atomic_store_n(&s->open, true, __ATOMIC_RELEASE);
    memset(out, 0, sizeof(*out));

    int rc;
    uint32_t tp0 = rd_table_pages(be);
    uint64_t t0 = be->now_us();
    /* No weights: `slm gpu smoke`, which only needs the arena. */
    if (a->weights) {
        rc = wmap_get(be, a->weights, a->weights_bytes, &s->wmap);
        if (rc != 0) goto fail;
        __atomic_store_n(&s->weights_cpu, (uintptr_t)a->weights, __ATOMIC_RELAXED);
        __atomic_store_n(&s->weights_bytes, a->weights_bytes, __ATOMIC_RELAXED);
        out->weights_map_us = be->now_us() - t0;
        out->weights_gpu_va = g_wmaps[s->wmap].va;
        out->weights_big = g_wmaps[s->wmap].big;
    }

    /* Data: big pages when PMM gives 64 KB alignment (blocks are aligned
     * to their size, so any block this large is). Zeroed by the allocator,
     * cleaned so no dirty CPU line lands on GPU data later. */
    uint64_t data_bytes = big_round(a->data_bytes);
    if (ga10b_dma_alloc(be->ops, (uint32_t)data_bytes, &s->data) != GA10B_CHAN_OK) {
        rc = SLM_PROG_ERR_NOMEM;
        goto fail;
    }
    ga10b_dma_clean(be->ops, &s->data);
    s->data_va_size = span_round(data_bytes);
    s->data_va = va_get(be, s->data_va_size, true);
    if (s->data_va == 0u) {
        rc = SLM_PROG_ERR_MAP;
        goto fail;
    }
    if ((s->data.phys & (GA10B_BIG_PAGE_SIZE - 1u)) != 0u) {
        rc = SLM_PROG_ERR_MAP;   /* PMM contract broken: don't guess */
        goto fail;
    }
    if (ga10b_vm_map_big(be->ops, be->vm, s->data_va, s->data.phys, data_bytes,
                         GA10B_MAP_CACHEABLE) != GA10B_CHAN_OK) {
        rc = SLM_PROG_ERR_MAP;
        goto fail;
    }

    /* Control: GPU-uncached, so the CPU's cleaned writes are what the
     * host and SKED read, and L2 never holds a stale cbuf. */
    uint64_t cbytes = control_bytes(a);
    if (cbytes > 0xFFFF0000ull ||
        ga10b_dma_alloc(be->ops, (uint32_t)cbytes, &s->control) != GA10B_CHAN_OK) {
        rc = SLM_PROG_ERR_NOMEM;
        goto fail;
    }
    s->control_va_size = span_round(cbytes);
    s->control_va = va_get(be, s->control_va_size, false);
    if (s->control_va == 0u || ga10b_vm_map(be->ops, be->vm, s->control_va, s->control.phys,
                                            cbytes, 0u) != GA10B_CHAN_OK) {
        rc = SLM_PROG_ERR_MAP;
        goto fail;
    }

    uint32_t off = 0;
    s->step_cpu = (uint8_t *)s->control.cpu;
    s->step_bytes = a->step_bytes;
    off = align256(a->step_bytes);
    uint32_t pf = 0;
    if (a->flags & SLM_PROG_FLAG_LEAN_QMD) pf |= GA10B_PROG_F_LEAN_QMD;
    if (a->flags & SLM_PROG_FLAG_PROFILE) pf |= GA10B_PROG_F_PROFILE;
    uint32_t sized = pf | ((a->flags & SLM_PROG_FLAG_INJECT_HANG) ? GA10B_PROG_F_INJECT_HANG : 0u);
    for (unsigned i = 0; i < SLM_PROG_SHAPES; i++) {
        if (a->max_launches[i] == 0u) continue;
        uint32_t pb, q, c, se;
        uint32_t fi = sized | shape_copy(i);
        ga10b_prog_sizes(a->max_launches[i], fi, &pb, &q, &c, &se);
        struct ga10b_prog_mem m_pb = { (uint8_t *)s->control.cpu + off, s->control_va + off, pb };
        off += align256(pb);
        struct ga10b_prog_mem m_q = { (uint8_t *)s->control.cpu + off, s->control_va + off, q };
        off += align256(q);
        struct ga10b_prog_mem m_c = { (uint8_t *)s->control.cpu + off, s->control_va + off, c };
        off += align256(c);
        struct ga10b_prog_mem m_s = { (uint8_t *)s->control.cpu + off, s->control_va + off, se };
        off += align256(se);
        uint32_t spf = pf | shape_copy(i);
        if (i == 0u && (a->flags & SLM_PROG_FLAG_INJECT_HANG)) spf |= GA10B_PROG_F_INJECT_HANG;
        if (i == 1u && (a->flags & SLM_PROG_FLAG_SMCFG_ALL)) spf |= GA10B_PROG_F_SMCFG_ALL;
        if (i == 1u && (a->flags & SLM_PROG_FLAG_SMCFG_NOTQ6)) spf |= GA10B_PROG_F_SMCFG_NOTQ6;
        if (ga10b_prog_init(&s->shapes[i].p, &m_pb, &m_q, &m_c, &m_s, a->max_launches[i], spf,
                            (enum ga10b_prog_barrier)a->barrier) != GA10B_PROG_OK) {
            rc = SLM_PROG_ERR_ARG;
            goto fail;
        }
        s->shapes[i].used = true;
    }

    if (be->tlb_invalidate && be->tlb_invalidate() != 0) {
        rc = SLM_PROG_ERR_MAP;
        goto fail;
    }
    out->handle = h;
    out->data_gpu_va = s->data_va;
    out->data_cpu = (uint8_t *)s->data.cpu;
    out->step_gpu_va = s->control_va;
    out->step_cpu = s->step_cpu;
    out->table_pages_added = rd_table_pages(be) - tp0;
    return 0;

fail:
    session_free(s);
    return rc;
}

void slm_prog_close(int32_t h)
{
    if (h < 0 || h >= SLM_PROG_MAX_SESSIONS) return;
    const struct slm_prog_backend *be = backend();
    if (prog_lock(be, HOLD_MAP) != 0) {
        /* The holder frees it in prog_unlock. Until then the session stays
         * open with its PTEs, so slm_prog_weights_mapped keeps `slm unload`
         * from freeing its weights after the caller drops its pin. */
        if (g_sessions[h].open) __atomic_store_n(&g_sessions[h].close_pending, true, __ATOMIC_RELEASE);
        if (lock_try(HOLD_MAP)) prog_unlock();
        return;
    }
    struct prog_session *s = session(h);
    if (s) session_free(s);
    prog_unlock();
}

static struct prog_shape *shape_of(struct prog_session *s, uint32_t shape)
{
    if (!s || shape >= SLM_PROG_SHAPES || !s->shapes[shape].used) return NULL;
    return &s->shapes[shape];
}

/* The kernel that does the same op in an operator library built before `sass`
 * existed, or -1: slm_gqa_w8 for an HMMA GQA pair (#1167 for head dim 128,
 * #1488 for 64), the b1 kernel for b1s (#1488), the kernels of a 64-row step
 * for pf (#1744), bs for those (#1166). Slower, but better than refusing the
 * whole program. slm_prog_max_batch keeps a step to 64 rows without pf. */
static int older_sass(int sass, const struct slm_prog_op *op)
{
    enum mm_variant v = mm_variant_of((uint32_t)sass);
    if (v == MM_PF8 || v == MM_PF16) {
        bool q6 = op->kernel == SLM_PROG_K_MM_Q6K;
        if (op->rows <= 8u || op->dim[1] <= 256u) {
            return q6 ? SLM_SASS_MM_Q6K_HMMA_B8 : SLM_SASS_MM_Q4K_HMMA_B8;
        }
        return q6 ? SLM_SASS_MM_Q6K_HMMA_BS16 : SLM_SASS_MM_Q4K_HMMA_AHEAD;
    }
    if (gqa_sass_is_hmma((uint32_t)sass)) return SLM_SASS_GQA_W8;
    if (sass == SLM_SASS_MM_Q6K_HMMA_B1S) return SLM_SASS_MM_Q6K_HMMA_B1;
    if (sass == SLM_SASS_MM_Q4K_HMMA_AHEAD) return SLM_SASS_MM_Q4K_HMMA_BS;
    if (sass == SLM_SASS_MM_Q6K_HMMA_BS16) return SLM_SASS_MM_Q6K_HMMA_BS;
    return -1;
}

/* *fell_back (may be NULL) is set to the older kernel when the op had to take
 * one, and is left alone otherwise. Two steps back at most: pf to a kernel of
 * #1166, and that to bs. */
static int encode_for(const struct prog_session *s, const struct slm_prog_op *op,
                      struct ga10b_prog_launch *l, uint8_t *args, int *fell_back)
{
    int sass = slm_prog_op_sass(op);
    if (sass < 0) return SLM_PROG_ERR_ARG;
    uint64_t va = 0;
    while (s->be->kernel_va((uint32_t)sass, &va) != 0) {
        sass = older_sass(sass, op);
        if (sass < 0) return SLM_PROG_ERR_NO_KERNEL;
        if (fell_back) *fell_back = sass;
    }
    return slm_prog_encode(op, (uint32_t)sass, va, l, args) == 0 ? 0 : SLM_PROG_ERR_ARG;
}

static int slm_prog_add_locked(int32_t h, uint32_t shape, const struct slm_prog_op *op)
{
    struct prog_session *s = session(h);
    struct prog_shape *ps = shape_of(s, shape);
    if (!ps || !op) return SLM_PROG_ERR_ARG;
    struct ga10b_prog_launch l;
    uint8_t args[GA10B_PROG_CBUF_ARGS_MAX];
    int fell_back = -1;
    int rc = encode_for(s, op, &l, args, &fell_back);
    if (rc != 0) return rc;
    /* Building the program, never on the dispatch path: one line a session for
     * each kind of fallback. */
    if (fell_back == SLM_SASS_MM_Q6K_HMMA_B1 && !s->q6k_b1_noted) {
        s->q6k_b1_noted = true;
        uart_puts("[slm-prog] no slm_mm_q6k_hmma_b1s in the operator library (SASS older than "
                  "#1488): one-row Q6_K matmuls run on slm_mm_q6k_hmma_b1\n");
    }
    if ((fell_back == SLM_SASS_MM_Q4K_HMMA_AHEAD || fell_back == SLM_SASS_MM_Q6K_HMMA_BS16) &&
        !s->mm_pf_noted) {
        s->mm_pf_noted = true;
        uart_puts("[slm-prog] no slm_mm_*_hmma_pf in the operator library (SASS older than "
                  "#1744): prompt steps stay at 64 rows, on the #1166 matmuls\n");
    }
    if ((fell_back == SLM_SASS_MM_Q4K_HMMA_BS || fell_back == SLM_SASS_MM_Q6K_HMMA_BS) &&
        !s->mm_bs_noted) {
        s->mm_bs_noted = true;
        uart_puts("[slm-prog] no #1166 prefill matmuls in the operator library (older SASS): "
                  "they run on slm_mm_*_hmma_bs\n");
    }
    if (fell_back == SLM_SASS_GQA_W8 && !s->gqa_w8_noted) {
        s->gqa_w8_noted = true;
        uart_puts("[slm-prog] no HMMA GQA kernel for this head dim in the operator library "
                  "(SASS older than #1167, or #1488 for head dim 64): GQA runs on slm_gqa_w8\n");
    }
    rc = ga10b_prog_add_launch(&ps->p, &l);
    return rc < 0 ? SLM_PROG_ERR_ARG : rc;
}

int slm_prog_add(int32_t h, uint32_t shape, const struct slm_prog_op *op)
{
    int rc = prog_lock(backend(), HOLD_PROG);
    if (rc != 0) return rc;
    rc = slm_prog_add_locked(h, shape, op);
    prog_unlock();
    return rc;
}

static int slm_prog_barrier_locked(int32_t h, uint32_t shape)
{
    struct prog_shape *ps = shape_of(session(h), shape);
    if (!ps) return SLM_PROG_ERR_ARG;
    return ga10b_prog_add_barrier(&ps->p) == GA10B_PROG_OK ? 0 : SLM_PROG_ERR_ARG;
}

int slm_prog_barrier(int32_t h, uint32_t shape)
{
    int rc = prog_lock(backend(), HOLD_PROG);
    if (rc != 0) return rc;
    rc = slm_prog_barrier_locked(h, shape);
    prog_unlock();
    return rc;
}

static int slm_prog_mark_locked(int32_t h, uint32_t shape)
{
    struct prog_shape *ps = shape_of(session(h), shape);
    if (!ps) return SLM_PROG_ERR_ARG;
    int rc = ga10b_prog_add_mark(&ps->p);
    return rc >= 0 ? rc : SLM_PROG_ERR_ARG;
}

int slm_prog_mark(int32_t h, uint32_t shape)
{
    int rc = prog_lock(backend(), HOLD_PROG);
    if (rc != 0) return rc;
    rc = slm_prog_mark_locked(h, shape);
    prog_unlock();
    return rc;
}

static int slm_prog_cut_locked(int32_t h, uint32_t shape)
{
    struct prog_shape *ps = shape_of(session(h), shape);
    if (!ps) return SLM_PROG_ERR_ARG;
    return ga10b_prog_cut(&ps->p) == GA10B_PROG_OK ? 0 : SLM_PROG_ERR_ARG;
}

int slm_prog_cut(int32_t h, uint32_t shape)
{
    int rc = prog_lock(backend(), HOLD_PROG);
    if (rc != 0) return rc;
    rc = slm_prog_cut_locked(h, shape);
    prog_unlock();
    return rc;
}

static int slm_prog_finish_locked(int32_t h, uint32_t shape)
{
    struct prog_session *s = session(h);
    struct prog_shape *ps = shape_of(s, shape);
    if (!ps) return SLM_PROG_ERR_ARG;
    if (ga10b_prog_finish(&ps->p) != GA10B_PROG_OK) return SLM_PROG_ERR_ARG;
    ga10b_dma_clean(s->be->ops, &s->control);
    return 0;
}

int slm_prog_finish(int32_t h, uint32_t shape)
{
    int rc = prog_lock(backend(), HOLD_PROG);
    if (rc != 0) return rc;
    rc = slm_prog_finish_locked(h, shape);
    prog_unlock();
    return rc;
}

static int slm_prog_patch_locked(int32_t h, uint32_t shape, uint32_t idx, const struct slm_prog_op *op)
{
    struct prog_session *s = session(h);
    struct prog_shape *ps = shape_of(s, shape);
    if (!ps || !op) return SLM_PROG_ERR_ARG;
    uint8_t *dst = ga10b_prog_cbuf_args(&ps->p, idx);
    if (!dst) return SLM_PROG_ERR_ARG;
    struct ga10b_prog_launch l;
    uint8_t args[GA10B_PROG_CBUF_ARGS_MAX];
    int rc = encode_for(s, op, &l, args, NULL);
    if (rc != 0) return rc;
    memcpy(dst, args, l.args_len);
    s->be->ops->cache_clean(s->be->ops->ctx, dst, l.args_len);
    return 0;
}

int slm_prog_patch(int32_t h, uint32_t shape, uint32_t idx, const struct slm_prog_op *op)
{
    int rc = prog_lock(backend(), HOLD_PROG);
    if (rc != 0) return rc;
    rc = slm_prog_patch_locked(h, shape, idx, op);
    prog_unlock();
    return rc;
}

static int slm_prog_update_locked(int32_t h, uint32_t shape, uint32_t idx, const struct slm_prog_op *op)
{
    struct prog_session *s = session(h);
    struct prog_shape *ps = shape_of(s, shape);
    if (!ps || !op) return SLM_PROG_ERR_ARG;
    struct ga10b_prog_launch l;
    uint8_t args[GA10B_PROG_CBUF_ARGS_MAX];
    int rc = encode_for(s, op, &l, args, NULL);
    if (rc != 0) return rc;
    if (ga10b_prog_update_launch(&ps->p, idx, &l) != GA10B_PROG_OK) return SLM_PROG_ERR_ARG;
    const struct ga10b_gpu_ops *ops = s->be->ops;
    ops->cache_clean(ops->ctx, ga10b_prog_qmd(&ps->p, idx), GA10B_QMD_SIZE_BYTES);
    ops->cache_clean(ops->ctx, ga10b_prog_cbuf_args(&ps->p, idx) - GA10B_PROG_CBUF_ARGS_BASE,
                     GA10B_PROG_CBUF_STRIDE);
    return 0;
}

int slm_prog_update(int32_t h, uint32_t shape, uint32_t idx, const struct slm_prog_op *op)
{
    int rc = prog_lock(backend(), HOLD_PROG);
    if (rc != 0) return rc;
    rc = slm_prog_update_locked(h, shape, idx, op);
    prog_unlock();
    return rc;
}

/* Cache maintenance takes no lock. It touches only the caller's own session
 * memory (its arena or step page). Only the session's owner closes it
 * (GpuProgram's Drop; the session table hands a session to one task at a
 * time), and the owner makes no call on the handle after slm_prog_close
 * returns. A close that finds the lock busy is finished later by the
 * holder, but by then the owner has stopped using the memory, so no free
 * can overlap its clean or invalidate. Taking the lock here would let a
 * busy lock skip the clean or invalidate silently and compute on stale
 * data (#475 W-A). */
static const struct ga10b_gpu_ops *session_ops(int32_t h)
{
    if (h < 0 || h >= SLM_PROG_MAX_SESSIONS) return NULL;
    const struct prog_session *s = &g_sessions[h];
    if (!__atomic_load_n(&s->open, __ATOMIC_ACQUIRE) || !s->be) return NULL;
    return s->be->ops;
}

void slm_prog_clean(int32_t h, const void *p, size_t len)
{
    const struct ga10b_gpu_ops *ops = session_ops(h);
    if (ops) ops->cache_clean(ops->ctx, p, len);
}

void slm_prog_invalidate(int32_t h, const void *p, size_t len)
{
    const struct ga10b_gpu_ops *ops = session_ops(h);
    if (ops) ops->cache_inval(ops->ctx, p, len);
}

/* Print once per session: a dead program means every later step of the
 * session is on the CPU, which Rust reports. */
/* After a failed step: recover the channel if the backend can. True when
 * the session's memory is safe to free (see slm_prog_backend.recover). */
static bool recover_after(struct prog_session *s, uint32_t why, uint64_t t_us)
{
    if (!s->be->recover) return false;
    if (s->be->recover(why, t_us) != 0) return false;
    s->quiesced = true;
    return true;
}

static void describe_timeout(const struct prog_session *s, const struct ga10b_prog *p)
{
    uint32_t start = ga10b_prog_sema_payload(p, GA10B_PROG_SEMA_START);
    const char *what = start == GA10B_PROG_PAYLOAD_START
        ? "start semaphore fired, end did not: a kernel hung or faulted"
        : "start semaphore never fired: the channel did not run";
    uart_printf("[slm-prog] step timed out after %u ms: %s\n",
                (unsigned)SLM_PROG_STEP_TIMEOUT_MS, what);
    s->be->dump_fault(what);
}

/* Which of a shape's pushbuffers a step submits. */
enum run_kind { RUN_WHOLE, RUN_MARKED, RUN_CUT };

static int run_step_locked(int32_t h, uint32_t shape, struct slm_prog_run_stats *stats,
                           enum run_kind kind, uint64_t *ns, uint32_t cap)
{
    bool marked = kind == RUN_MARKED;
    struct prog_session *s = session(h);
    struct prog_shape *ps = shape_of(s, shape);
    if (!ps || !ps->p.finished) return SLM_PROG_ERR_ARG;
    if (s->dead) return SLM_PROG_ERR_DEAD;
    const struct slm_prog_backend *be = s->be;
    const struct ga10b_gpu_ops *ops = be->ops;

    const struct ga10b_prog *p = &ps->p;
    uint64_t entry = marked ? ga10b_prog_gp_entry_marked(p)
                   : kind == RUN_CUT ? ga10b_prog_gp_entry_cut(p) : ga10b_prog_gp_entry(p);
    if (entry == 0u) return SLM_PROG_ERR_ARG;
    uint32_t end_payload = kind == RUN_CUT ? GA10B_PROG_PAYLOAD_END_CUT : GA10B_PROG_PAYLOAD_END;
    uint32_t sema_len = ga10b_prog_sema_bytes(p);
    ga10b_prog_sema_arm(p);
    ops->cache_clean(ops->ctx, p->sema.cpu, sema_len);
    uint8_t *marks = NULL;
    uint32_t marks_len = 0;
    if (marked) {
        marks = p->sema.cpu + ga10b_prog_mark_slot0(p) * GA10B_PROG_SEMA_SLOT_BYTES;
        marks_len = ga10b_prog_marks_bytes(p);
        memset(marks, 0, marks_len);
        ops->cache_clean(ops->ctx, marks, marks_len);
    }

    uint64_t t0 = be->now_us();
    int rc = be->submit(entry, p->sema.cpu + GA10B_PROG_SEMA_END * GA10B_PROG_SEMA_SLOT_BYTES,
                        end_payload, SLM_PROG_STEP_TIMEOUT_MS);
    if (rc != 0) {
        /* Nothing reached the GPU: not fatal to the session's state, but
         * the session can't run this step; Rust moves it to the CPU. */
        return SLM_PROG_ERR_SUBMIT;
    }
    /* From the doorbell, not from the call: submit may have waited for the
     * dispatch lock behind another GPU consumer. */
    uint64_t deadline = be->now_us() + (uint64_t)SLM_PROG_STEP_TIMEOUT_MS * 1000u;
    bool done = false;
    for (;;) {
        ops->cache_inval(ops->ctx, p->sema.cpu, 2u * GA10B_PROG_SEMA_SLOT_BYTES);
        if (ga10b_prog_sema_payload(p, GA10B_PROG_SEMA_END) == end_payload) {
            done = true;
            break;
        }
        if (be->now_us() >= deadline) break;
        be->relax();
    }
    if (!done) {
        uint64_t t_fail = be->now_us();
        s->dead = true;
        describe_timeout(s, p);
        /* The recovery ends the flight itself, after it has shut the
         * other dispatchers out: finished() first would let them queue
         * behind the hung program in between (#1171). */
        if (recover_after(s, SLM_PROG_RECOVER_TIMEOUT, t_fail)) return SLM_PROG_ERR_RECOVERED;
        be->finished();
        return SLM_PROG_ERR_TIMEOUT;
    }
    be->finished();
    uint64_t t1 = be->now_us();
    if (be->l2_evict() != 0) {
        s->dead = true;
        if (recover_after(s, SLM_PROG_RECOVER_EVICT, be->now_us())) return SLM_PROG_ERR_RECOVERED;
        return SLM_PROG_ERR_EVICT;
    }
    if (stats) {
        stats->wait_us = t1 - t0;
        stats->evict_us = be->now_us() - t1;
        stats->gpu_ns = ga10b_prog_sema_ts(p, GA10B_PROG_SEMA_END) -
                        ga10b_prog_sema_ts(p, GA10B_PROG_SEMA_START);
    }
    if (marked) {
        ops->cache_inval(ops->ctx, marks, marks_len);
        (void)ga10b_prog_marks_ns(p, ns, cap);
    }
    return 0;
}

static int run_step(int32_t h, uint32_t shape, struct slm_prog_run_stats *stats,
                    enum run_kind kind, uint64_t *ns, uint32_t cap)
{
    const struct slm_prog_backend *be = backend();
    if (!be) return SLM_PROG_ERR_ARG;
    /* A wait under masked IRQs is the #1093 hang, so refuse outright. */
    if (be->irqs_enabled && !be->irqs_enabled()) return SLM_PROG_ERR_IRQS_OFF;
    int rc = prog_lock(be, HOLD_PROG);
    if (rc != 0) return rc;
    rc = run_step_locked(h, shape, stats, kind, ns, cap);
    prog_unlock();
    return rc;
}

int slm_prog_run(int32_t h, uint32_t shape, struct slm_prog_run_stats *stats)
{
    return run_step(h, shape, stats, RUN_WHOLE, NULL, 0u);
}

int slm_prog_run_cut(int32_t h, uint32_t shape, struct slm_prog_run_stats *stats)
{
    return run_step(h, shape, stats, RUN_CUT, NULL, 0u);
}

int slm_prog_run_marked(int32_t h, uint32_t shape, struct slm_prog_run_stats *stats,
                        uint64_t *ns, uint32_t cap)
{
    return run_step(h, shape, stats, RUN_MARKED, ns, cap);
}

/* No lock, for the reason session_ops gives: the timestamps are this
 * session's own memory, written only by its own steps, and the caller owns
 * the session, so no step of it runs meanwhile. Waiting on the lock here
 * held `slm gpu profile` behind other sessions' steps once per launch, with
 * the Rust session table locked (#1164 review W1). */
uint32_t slm_prog_profile(int32_t h, uint32_t shape, uint64_t *ns, uint32_t cap)
{
    if (!ns || !session_ops(h)) return 0;
    struct prog_shape *ps = shape_of(&g_sessions[h], shape);
    if (!ps || !(ps->p.flags & GA10B_PROG_F_PROFILE)) return 0;
    const struct ga10b_prog *p = &ps->p;
    const struct ga10b_gpu_ops *ops = g_sessions[h].be->ops;
    ops->cache_inval(ops->ctx, p->sema.cpu, ga10b_prog_sema_bytes(p));
    uint32_t n = p->n_launches < cap ? p->n_launches : cap;
    uint64_t prev = ga10b_prog_sema_ts(p, GA10B_PROG_SEMA_START);
    for (uint32_t i = 0; i < n; i++) {
        uint64_t t = ga10b_prog_sema_ts(p, GA10B_PROG_SEMA_OP0 + i);
        ns[i] = t >= prev ? t - prev : 0u;
        prev = t;
    }
    return n;
}

uint32_t slm_prog_sm_config(int32_t h, uint32_t shape, uint32_t idx)
{
    if (!session_ops(h)) return UINT32_MAX;
    struct prog_shape *ps = shape_of(&g_sessions[h], shape);
    if (!ps || idx >= ps->p.n_launches) return UINT32_MAX;
    const uint32_t *q = ga10b_prog_qmd(&ps->p, idx);
    const uint32_t mask = 0x3Fu;    /* all three fields are 6 bits in one word */
    return ((q[GA10B_QMD_MIN_SM_CONFIG_SMEM_LO / 32u] >> (GA10B_QMD_MIN_SM_CONFIG_SMEM_LO % 32u)) & mask) |
           (((q[GA10B_QMD_TARGET_SM_CONFIG_SMEM_LO / 32u] >>
              (GA10B_QMD_TARGET_SM_CONFIG_SMEM_LO % 32u)) & mask) << 8) |
           (((q[GA10B_QMD_MAX_SM_CONFIG_SMEM_LO / 32u] >>
              (GA10B_QMD_MAX_SM_CONFIG_SMEM_LO % 32u)) & mask) << 16);
}

static bool sass_present(const struct slm_prog_backend *be, uint32_t sass)
{
    uint64_t va = 0;
    return be->kernel_va(sass, &va) == 0 && va != 0u;
}

uint32_t slm_prog_max_batch(bool simt)
{
    const struct slm_prog_backend *be = backend();
    if (!be) return 0u;
    if (simt) {
        return sass_present(be, SLM_SASS_MM_Q4K_SIMT) && sass_present(be, SLM_SASS_MM_Q6K_SIMT)
                   ? 64u : 0u;
    }
    if (!sass_present(be, SLM_SASS_MM_Q4K_HMMA_B1) || !sass_present(be, SLM_SASS_MM_Q6K_HMMA_B1)) {
        return 0u;
    }
    if (!sass_present(be, SLM_SASS_MM_Q4K_HMMA_B8) || !sass_present(be, SLM_SASS_MM_Q6K_HMMA_B8)) {
        return 1u;
    }
    if (sass_present(be, SLM_SASS_MM_Q4K_HMMA_PF8) && sass_present(be, SLM_SASS_MM_Q6K_HMMA_PF8) &&
        sass_present(be, SLM_SASS_MM_Q4K_HMMA_PF16) && sass_present(be, SLM_SASS_MM_Q6K_HMMA_PF16)) {
        return SLM_PROG_PROMPT_ROWS;
    }
    return sass_present(be, SLM_SASS_MM_Q4K_HMMA_BS) && sass_present(be, SLM_SASS_MM_Q6K_HMMA_BS) &&
                   sass_present(be, SLM_SASS_MM_Q4K_HMMA_B64) &&
                   sass_present(be, SLM_SASS_MM_Q6K_HMMA_B64)
               ? 64u : 8u;
}

const char *slm_prog_strerror(int err)
{
    switch (err) {
    case 0: return "ok";
    case SLM_PROG_ERR_NO_BACKEND: return "no SLM-OS-built GPU channel (needs a UEFI-direct boot)";
    case SLM_PROG_ERR_ARG: return "invalid program";
    case SLM_PROG_ERR_NOMEM: return "out of memory for the session arena";
    case SLM_PROG_ERR_MAP: return "GPU mapping failed";
    case SLM_PROG_ERR_NO_KERNEL: return "a kernel is missing from the operator library";
    case SLM_PROG_ERR_TIMEOUT: return "GPU step timed out";
    case SLM_PROG_ERR_SUBMIT: return "GPU submit failed";
    case SLM_PROG_ERR_DEAD: return "GPU program failed earlier";
    case SLM_PROG_ERR_EVICT: return "L2 evict timed out";
    case SLM_PROG_ERR_IRQS_OFF: return "step started with IRQs masked";
    case SLM_PROG_ERR_BUSY: return "another GPU program held the lock too long";
    case SLM_PROG_ERR_RECOVERED: return "GPU step timed out; channel recovered";
    default: return "unknown error";
    }
}

/* Written by jb_relax only: zero on every other platform. */
static struct slm_prog_wait_stats g_wait;

void slm_prog_wait_stats(struct slm_prog_wait_stats *out)
{
    out->waits = __atomic_load_n(&g_wait.waits, __ATOMIC_RELAXED);
    out->counts = __atomic_load_n(&g_wait.counts, __ATOMIC_RELAXED);
}

/* ---- Jetson backend ---- */

#if defined(PLATFORM_JETSON_ORIN_NANO)

#include "boot_source.h"
#include "bpmp.h"
#include "event_wait.h"
#include "kbuf.h"
#include "nvidia/ga10b_cold.h"
#include "oplib_cold.h"
#include "oplib_gpu_as.h"
#include "oplib_pool.h"
#include "sched.h"
#include "slm_ffi.h"
#include "smp.h"            /* SMP_NOTIFY_SGI, for jb_relax */
#include "timer.h"
#include "vmm.h"
#include "arch.h"
#include "platform.h"

/* TEGRA234_CLK_EMC (dt-bindings/clock/tegra234-clock.h). */
#define T234_CLK_EMC 31u

/* SLM_OP_KIND_BASE + index, FP16: how build-operator-library.py files them. */
static int jb_kernel_va(uint32_t sass, uint64_t *va)
{
    size_t size = 0;
    return oplib_pool_get_sass_gpu_va(SLM_OP_KIND_BASE + sass, g_sass[sass].tier,
                                      SLM_GPU_DTYPE_FP16, va, &size);
}

static int jb_tlb(void)
{
    const struct oplib_gpu_as *as = oplib_cold_as();
    /* as->tlb_invalidate takes the dispatch lock itself (oplib_cold.c). */
    return as ? as->tlb_invalidate(as->ctx) : -1;
}

/* The kernel's RAM identity map, or a kbuf translated page by page. */
static uint64_t jb_v2p(const void *p)
{
    if (kbuf_owns_va(p)) return vmm_virt_to_phys((uint64_t)(uintptr_t)p);
    return (uint64_t)(uintptr_t)p;
}

static bool jb_contig(const void *p, uint64_t len)
{
    (void)len;
    return !kbuf_owns_va(p);
}

static uint64_t jb_now_us(void)
{
    return slm_get_time_ns() / 1000u;
}

/* One turn of a wait for the GPU or for this file's lock: yield runs
 * whatever is ready, then the CPU sleeps for up to 20 us (16.4 at the
 * Jetson's counter rate) instead of spinning for them (#1543). Timed, so
 * that `nvgpu wait` shows whether the waits really wait.
 *
 * Only where every CPU idles in WFI (SMP_NOTIFY_SGI, smp.h). With
 * JETSON_HW_TICK=OFF, CPU 0 idles in a yield() loop, whose lock releases
 * keep setting every CPU's event register: the WFE returned after 0.1 us
 * and decode lost about 1 %. That build keeps the spin. */
static void jb_relax(void)
{
    yield();
    uint64_t t0 = timer_get_count();
#if defined(SMP_NOTIFY_SGI)
    event_wait(20u);
    isb();    /* WFE does not keep the next counter read behind it */
#else
    timer_busy_wait_us(20u);
#endif
    uint64_t counts = timer_get_count() - t0;
    __atomic_fetch_add(&g_wait.counts, counts, __ATOMIC_RELAXED);
    __atomic_fetch_add(&g_wait.waits, 1u, __ATOMIC_RELAXED);
}

static bool jb_irqs(void)
{
    return arch_irqs_enabled() != 0;
}

/* The full GR / MMU / PBDMA dump is about 270 UART lines (some 2 s at
 * 115200 baud), all of it before the recovery can start. Once per boot;
 * after that each recovery's line carries the key registers and
 * `nvgpu cold recover status` lists them (#1171). */
static void jb_dump(const char *why)
{
    (void)why;
    static uint32_t dumped;
    if (__atomic_exchange_n(&dumped, 1u, __ATOMIC_RELAXED) == 0u) {
        slm_gpu_prog_dump_fault();
    } else {
        uart_puts("[slm-prog] (full fault state printed at the first timeout of this boot; "
                  "`nvgpu cold recover status` lists each recovery's registers)\n");
    }
}

/* The channel recovery in slm_ffi.c (#1171), which ends the flight. */
static int jb_recover(uint32_t why, uint64_t t_us)
{
    return slm_gpu_channel_recover(why == SLM_PROG_RECOVER_EVICT ? SLM_GPU_RECOVER_EVICT
                                                                 : SLM_GPU_RECOVER_STEP_TIMEOUT,
                                   t_us * 1000u);
}

static struct slm_prog_backend g_jb;

static const struct slm_prog_backend *jetson_backend(void)
{
    if (!oplib_cold_active()) return NULL;
    const struct ga10b_gpu_ops *ops = NULL;
    struct ga10b_vm *vm = NULL;
    if (oplib_cold_vm(&ops, &vm) != 0) return NULL;
    g_jb.ops = ops;
    g_jb.vm = vm;
    g_jb.tlb_invalidate = jb_tlb;
    g_jb.kernel_va = jb_kernel_va;
    g_jb.virt_to_phys = jb_v2p;
    g_jb.is_contiguous = jb_contig;
    g_jb.submit = slm_gpu_prog_submit;
    g_jb.finished = slm_gpu_prog_finished;
    g_jb.l2_evict = slm_gpu_prog_l2_evict;
    g_jb.now_us = jb_now_us;
    g_jb.relax = jb_relax;
    g_jb.dump_fault = jb_dump;
    g_jb.irqs_enabled = jb_irqs;
    g_jb.recover = jb_recover;
    return &g_jb;
}

/* prog_lock reads only these three. */
static const struct slm_prog_backend g_jb_lock = {
    .now_us = jb_now_us,
    .relax = jb_relax,
    .irqs_enabled = jb_irqs,
};

static const struct slm_prog_backend *platform_lock_backend(void)
{
    return &g_jb_lock;
}

static const char *platform_reason(void)
{
    return slm_prog_reason_for(boot_source_is_uefi(), oplib_cold_library_empty(),
                               ga10b_cold_progress() >= GA10B_COLD_CHANNEL, oplib_cold_active());
}

void slm_prog_clocks(uint64_t *emc_hz, uint64_t *gpc_hz)
{
    uint64_t e = 0, g = 0;
    (void)bpmp_clk_get_rate(T234_CLK_EMC, &e);
    (void)bpmp_clk_get_rate(TEGRA234_CLK_GPC0CLK, &g);
    if (emc_hz) *emc_hz = e;
    if (gpc_hz) *gpc_hz = g;
}

#else

static const struct slm_prog_backend *jetson_backend(void)
{
    return NULL;
}

/* No cold channel, so no other VM writer: a VM lock caller tries once. */
static const struct slm_prog_backend *platform_lock_backend(void)
{
    return NULL;
}

static const char *platform_reason(void)
{
    return SLM_PROG_WHY_NOT_UEFI;
}

void slm_prog_clocks(uint64_t *emc_hz, uint64_t *gpc_hz)
{
    if (emc_hz) *emc_hz = 0;
    if (gpc_hz) *gpc_hz = 0;
}

#endif
