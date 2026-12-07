# SLM Integration on Jetson Orin Nano — Fact Sheet

End-to-end support for a generative Small Language Model (Qwen2.5-1.5B-Instruct, Q4_K_M GGUF) on the Jetson Orin Nano: model upload, CLI launch, prompt → streamed response, and GPU-accelerated inference.

## Matrix

Legend: ✅ shipped · 🟡 partial · ❌ not applicable on this platform

| Sub-capability | QEMU (ARM64) | Pi 5 | Jetson Orin Nano | x86-64 |
|---|---|---|---|---|
| GGUF model upload via VFS / `slm xload` | ✅ | ✅ (RAM-constrained) | ✅ (the primary Jetson path is UEFI boot delivery to `/boot/models`, [ADR 0002](../adr/0002-uefi-model-delivery.md)) | 🟡 if VFS reachable |
| GGUF v3 parser | ✅ | ✅ | ✅ | ✅ |
| Q4_K_M dequant + vec_dot (NEON SDOT, 3.3× scalar) | ✅ | ✅ | ✅ | 🟡 SSE scalar |
| Multi-quant dispatch (Q4_0, Q4_K, Q5_0, Q6_K, Q8_0) | ✅ | ✅ | ✅ | 🟡 |
| Transformer op set (RMSNorm, RoPE, GQA, SwiGLU) | ✅ | ✅ | ✅ | 🟡 SSE port |
| KV cache | ✅ Rust heap | ✅ | ✅ | 🟡 |
| BBPE tokenizer (Qwen vocab) + GPT-2 byte-to-unicode | ✅ | ✅ | ✅ | 🟡 |
| Autoregressive decode loop | ✅ | ✅ | ✅ | 🟡 |
| Streaming output to UART (token-by-token) | ✅ | ✅ | ✅ | 🟡 |
| `slm load / launch / prompt / status / unload / xload` shell verbs | ✅ | ✅ | ✅ | 🟡 |
| GPU-accelerated transformer ops (HMMA FP16) | ❌ | ❌ | ✅ the GPU program's HMMA kernels carry every matmul ([ADR 0003](../adr/0003-slm-gpu-graph.md)); the per-op operator library covers RMSNORM, GQA_ATTN, EMBEDDING.Q4K, HMMA matmul, MNIST MLP | ❌ |
| GPU-resident full transformer chain | ❌ | ❌ | ✅ whole forward pass as one GPU program, RoPE, SwiGLU and the LM head included (`slm launch --gpu auto\|on`, UEFI-direct; [ADR 0003](../adr/0003-slm-gpu-graph.md)) | ❌ |
| Per-token latency / TTFT / throughput telemetry | ✅ | ✅ | ✅ | 🟡 |
| Sampler (greedy, temperature, top-k, top-p) | ✅ | ✅ | ✅ | 🟡 |
| Chat template renderer (Qwen ChatML) | ✅ | ✅ | ✅ | 🟡 |
| LRU model eviction (reuses Phase-5 registry) | ✅ | ✅ | ✅ | ✅ |
| `slm-runner` bus service, in-kernel (`slm runner`, `slm ask`; tests in `make test`, ARM64 only) | ✅ | ☐ | ☐ | ⏸️ |

## Skipped / Blocked

- **Big.LITTLE-aware decode-thread placement** (Jetson 6× A78AE dual-cluster) — uniform placement today.
- **`slm-runner` EL0-isolated decode component** — EL0 task primitives verified on Pi 5 and Jetson (#697/#731/#734/#1079); component-runtime EL0 wiring is the missing piece.
- **GPU IMMA INT8 path** — deferred follow-up; needs INT8 activations.
- **x86-64** — most SLM features are NEON-tuned; the SSE port works but is not the primary target.

## See Also

- [`../design/slm-integration.md`](../design/slm-integration.md) — full design spec (target SLM rationale, runtime stack, memory plan, GPU integration paths).
- [`memory.md`](memory.md) — pool layout, OP-TEE carveout, Jetson 1 GB weight pool.
- [`gpu-inference.md`](gpu-inference.md) — GA10B compute path the GPU-resident ops dispatch through.
- [`components.md`](components.md) — component lifecycle the `slm-runner` uses.
- [`../tutorials/slm-component.md`](../tutorials/slm-component.md) — the `slm-runner` topics, delivery guarantees and lifecycle.

*Last updated: 6 December 2026 (model-upload and GPU rows)*
