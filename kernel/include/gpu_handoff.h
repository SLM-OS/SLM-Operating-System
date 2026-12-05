/*
 * gpu_handoff.h - SLM-OS GPU operator enums (op kind, tier, dtype).
 *
 * The operator library (operator_library.h), the GPU tier table
 * (gpu_tier.h), the cold-channel pipelines and the Rust runtime
 * (`runtime/src/inference/gpu_slm.rs`) share these values. Op-kind
 * values are mirrored on the Rust side as `OpKind` and tier values as
 * `Tier`; keep the enums in sync (scripts/build-operator-library.py
 * mirrors them too).
 *
 * The file name is historical: it once also held
 * `slm_gpu_handoff_v1_t`, a descriptor a pre-kexec L4T loader was to
 * stage across the Linux -> SLM-OS kexec. That loader was never
 * written, and the struct went with the Jetson kexec path (#1252).
 */

#ifndef GPU_HANDOFF_H
#define GPU_HANDOFF_H

#include <stdint.h>

/*
 * Per-op tier flag: which kernel family runs an op. Part of the
 * operator library's lookup key (op_kind, tier, dtype). See
 * docs/archive/plans/gpu-slm-handoff.md §"Tier model" for the fallback ladder.
 */
#define SLM_GPU_TIER_AUTO  0u  /* prefer Tier1, fall back to Tier2 → CPU */
#define SLM_GPU_TIER_HMMA  1u  /* Tier 1: HMMA tensor-core kernel        */
#define SLM_GPU_TIER_SIMT  2u  /* Tier 2: CUDA-core fp16 fallback        */
#define SLM_GPU_TIER_CPU   3u  /* Skip GPU entirely; M4 NEON path        */

/*
 * Op-kind enum — keep in sync with runtime/src/inference/gpu_slm.rs::OpKind.
 *
 * Single namespace shared by the SLM transformer pipeline AND the CNN
 * pipeline (per #663 alignment note). Tier 1 / Tier 2 SASS kernels
 * exist for the matmul-shaped ops (Q4K_DOT, Q4K_GEMM, GQA_ATTN,
 * SWIGLU, LM_HEAD, GEMM_GENERIC, CONV2D); element-wise / gather ops
 * ship as a single SIMT variant.
 *
 * Discriminants 0..7 are pinned by gpu_slm.rs::OpKind. Add new ops
 * after SLM_GPU_OP_LM_HEAD; keep low-numbered IDs stable.
 */
enum slm_gpu_op_kind {
    /* SLM transformer ops (0..7) — pinned, do not renumber. */
    SLM_GPU_OP_RMSNORM       = 0,  /* element-wise, single tier         */
    SLM_GPU_OP_ROPE          = 1,  /* element-wise, single tier         */
    SLM_GPU_OP_EMBEDDING     = 2,  /* gather, single tier               */
    SLM_GPU_OP_Q4K_DOT       = 3,  /* quant matmul (decode)             */
    SLM_GPU_OP_Q4K_GEMM      = 4,  /* quant matmul (prefill)            */
    SLM_GPU_OP_GQA_ATTN      = 5,  /* fused attention                   */
    SLM_GPU_OP_SWIGLU        = 6,  /* fused MLP                         */
    SLM_GPU_OP_LM_HEAD       = 7,  /* final projection                  */
    /* CNN-shaped ops (8+). Generic GEMM and Conv2D are dtype-
     * polymorphic — the (op_kind, tier, dtype) triple in the
     * operator library disambiguates which kernel runs. */
    SLM_GPU_OP_GEMM_GENERIC  = 8,  /* dense matmul, no quant            */
    SLM_GPU_OP_CONV2D        = 9,  /* 2D conv, direct or implicit-GEMM  */
    SLM_GPU_OP_ADD_BIAS      = 10, /* element-wise, optional ReLU flag  */
    SLM_GPU_OP_MAXPOOL       = 11, /* spatial max pooling               */
    /* SLM building blocks (12+). Q4K_DEQUANT materializes Q4_K-packed
     * weights to FP16 before consumption; useful as a standalone step
     * for prefill-once-then-decode patterns and as a stepping-stone
     * before the fused Q4K_DOT / Q4K_GEMM kernels land. */
    SLM_GPU_OP_Q4K_DEQUANT   = 12, /* Q4_K → FP16 dequantize            */
    /* Element-wise FP32 sigmoid: the eviction MLP's output activation
     * (cold-boot eviction pipeline, #1092). */
    SLM_GPU_OP_SIGMOID       = 13,
    /* 32+: the #475 GPU program kernels, SLM_SASS_* in order
     * (scripts/cuda/gen-slm-kernel-table.py). */
};

/* Number of SLM transformer ops (discriminants 0..7) — sizes the
 * runtime's `TIER_TABLE` (gpu_slm.rs::OpKind::COUNT) and the C-side
 * `slm_runtime_dispatch_stats` counter arrays. The full enum
 * continues past this (CNN ops at 8+, Q4K_DEQUANT at 12) but those
 * don't share the per-op SLM dispatch FFI, so they aren't counted. */
#define SLM_GPU_OP_COUNT 8u

/* Belt-and-braces: pin SLM_GPU_OP_COUNT against renumbering of the
 * transformer-op range. If a future PR moves LM_HEAD's discriminant
 * or inserts an op below it without bumping the count, the build
 * fails here instead of silently mis-sizing
 * `g_op_dispatch_attempts[]` and friends. */
_Static_assert(SLM_GPU_OP_LM_HEAD + 1u == SLM_GPU_OP_COUNT,
               "SLM_GPU_OP_COUNT must equal LM_HEAD discriminant + 1");

/*
 * Data-type enum used by the operator library to disambiguate
 * within a tier (e.g. SIMT FP32 vs SIMT FP16 vs IMMA INT8). The
 * library lookup key is (op_kind, tier, dtype). Discriminants are
 * stable; reserve 0 for "unknown / use library default".
 */
enum slm_gpu_dtype {
    SLM_GPU_DTYPE_FP32  = 1,
    SLM_GPU_DTYPE_FP16  = 2,
    SLM_GPU_DTYPE_BF16  = 3,
    SLM_GPU_DTYPE_TF32  = 4,
    SLM_GPU_DTYPE_INT8  = 5,
    SLM_GPU_DTYPE_Q4K   = 6,
};

#endif /* GPU_HANDOFF_H */
