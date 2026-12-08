# Generative Language Models (SLM) — Fact Sheet

GGUF language models on SLM-OS: loading, sessions, prompt → streamed reply,
the CPU path on every ARM64 platform and the whole-forward-pass GPU program on
the Jetson Orin Nano. Measured figures: [`../results.md`](../results.md).

## Matrix

Legend: ✅ shipped · 🟡 partial · ❌ not available on this platform · ☐ not verified

| Sub-capability | QEMU (ARM64) | Pi 5 | Jetson Orin Nano | x86-64 |
|---|---|---|---|---|
| Model delivery | `slm load` from VFS, `slm xload` over telnet | same | UEFI boot delivery to `/boot/models` from the NVMe ESP ([ADR 0002](../adr/0002-uefi-model-delivery.md)); `slm load` / `slm xload` also work | 🟡 if VFS reachable |
| Models measured (D1, [results](../results.md#other-models-the-cpu-path-and-the-pi-5)) | none in D1 | SmolLM2-135M on the CPU; Qwen2.5-1.5B does not fit the 512 MB weight pool | Qwen2.5-1.5B (GPU and CPU), Llama-3.2-1B (CPU only), SmolLM2-135M (CPU) | none in D1 |
| GGUF v3 parser, multi-quant dispatch (Q4_0, Q4_K, Q5_0, Q6_K, Q8_0) | ✅ | ✅ | ✅ | 🟡 |
| Transformer op set on the CPU (RMSNorm, RoPE, GQA, SwiGLU), NEON | ✅ | ✅ | ✅ | 🟡 SSE port |
| CPU forward pass | ✅ single-threaded ([#1170](https://github.com/SLM-OS/SLM-Operating-System/issues/1170)) | ✅ same | ✅ same | 🟡 |
| KV cache | ✅ Rust heap | ✅ | ✅ (CPU path); GPU arena (GPU program) | 🟡 |
| BBPE tokenizer, chat template, sampler (greedy, temperature, top-k, top-p) | ✅ | ✅ | ✅ | 🟡 |
| Streaming output, `slm` shell verbs, per-session telemetry | ✅ | ✅ | ✅ | 🟡 |
| Whole forward pass as one GPU program (`slm launch --gpu auto\|on`, [ADR 0003](../adr/0003-slm-gpu-graph.md)) | ❌ | ❌ | ✅ Qwen2.5-1.5B: every op, embedding to LM head, on tensor-core kernels where the op is a matmul. 🟡 Llama-3.2-1B: the program builds and runs, but its output is wrong ([#1431](https://github.com/SLM-OS/SLM-Operating-System/issues/1431), fix in progress); CPU path only. SmolLM2-135M: no program (hidden size 576 is not a multiple of 256), `--gpu auto` runs the CPU | ❌ ([#185](https://github.com/SLM-OS/SLM-Operating-System/issues/185)) |
| GPU program checked against the CPU path on the board (`slm outcheck`) | — | — | ✅ Qwen2.5-1.5B passes; Llama-3.2-1B fails at step 0 | — |
| Per-op hybrid path (operator library: RMSNorm, GQA, Q4_K embedding, HMMA matmul) | ❌ | ❌ | ✅ on the cold channel; sessions reach it when opened on it explicitly (the golden tests do) — `--gpu auto` opens it only when the boot has no GPU-program backend, and then its ops run on the CPU. `slm gpu ops` counts which backend each op ran (#1349) | ❌ |
| Decode against llama.cpp CUDA on the same board ([results](../results.md#language-model-inference-against-linux-jetson)) | — | — | Qwen2.5-1.5B decode faster at identical clocks; time to first token slower | — |
| LRU model eviction (model registry) | ✅ | ✅ | ✅ | ✅ |
| `slm-runner` bus service, in-kernel (`slm runner`, `slm ask`; tests in `make test`, ARM64 only) | ✅ | ☐ | ☐ | ⏸️ |

## Skipped / Blocked

- **Llama-3.2-1B on the GPU** — wrong output from the first token
  ([#1431](https://github.com/SLM-OS/SLM-Operating-System/issues/1431), fix in
  progress). `slm launch --gpu on` accepts it today; use the CPU path
  (`--gpu cpu`).
- **Multi-threaded CPU forward pass** —
  [#1170](https://github.com/SLM-OS/SLM-Operating-System/issues/1170).
- **Faster prefill on the GPU program** —
  [#1166](https://github.com/SLM-OS/SLM-Operating-System/issues/1166).
- **Big.LITTLE-aware decode-thread placement** (Jetson 6× A78AE, two clusters)
  — uniform placement today.
- **`slm-runner` at EL0** — EL0 task primitives are verified on Pi 5 and
  Jetson (#697/#731/#734/#1079); the component runtime does not create
  components at EL0 yet.
- **IMMA (INT8 tensor-core) path** — needs INT8 activations; activations stay
  FP16 ([ADR 0004](../adr/0004-fp16-activations.md)).
- **x86-64** — SSE port works but is not a primary target; GPU blocked on #185.

## See Also

- [`../design/slm-integration.md`](../design/slm-integration.md) — runtime
  stack, memory, shell surface, forward paths, numerics, telemetry.
- [`../design/slm-gpu-program.md`](../design/slm-gpu-program.md) — how the GPU
  program is built and checked.
- [`gpu-inference.md`](gpu-inference.md) — the GA10B compute path.
- [`memory.md`](memory.md) — pool layout and the Jetson memory map.
- [`../tutorials/slm-component.md`](../tutorials/slm-component.md) — the
  `slm-runner` topics and lifecycle.

*Last updated: 7 December 2026*
