# GPU / Accelerator Inference — Fact Sheet

What each platform's GPU or accelerator does today. How the Jetson GPU is
driven: [`../gpu.md`](../gpu.md). Measured figures:
[`../results.md`](../results.md).

**Headline.** On the Jetson Orin Nano, SLM-OS powers the GA10B GPU up itself
on every boot and runs the whole language-model forward pass on it as one GPU
program; with Qwen2.5-1.5B it decodes faster than llama.cpp CUDA on the same
board at identical clocks, and its time to first token is slower
([results](../results.md#language-model-inference-against-linux-jetson)).
No other platform has GPU compute.

Legend: ✅ working · 🟡 partial · ❌ blocked · — not applicable

## Matrix

| Sub-capability | QEMU | Pi 5 | Jetson Orin Nano | x86-64 |
|---|---|---|---|---|
| GPU / accelerator hardware | — | VideoCore (not used); AI HAT+ (Hailo-8L) | GA10B, integrated Ampere: 1 GPC, 4 TPCs, 1024 CUDA cores, 32 tensor cores | RTX 3050 (GA107, PCIe) |
| GPU driver | stub | stub | GA10B stack in `kernel/gpu/nvidia/ga10b_*` | GSP-RM bring-up (`kernel/gpu/nvidia/bringup.c`) |
| Firmware | — | — | 17 NVIDIA-signed GA10B files, fetched from L4T and embedded at build (not in the repo) | R535 GSP-RM firmware |
| Bring-up from power-on | — | — | ✅ every boot, 13 steps: power, PRI ring, engines, MMU, netlist, ACR on the GSP, LS PMU RTOS, FECS/GPCCS, GR init, golden context, channel, pipelines (`ga10b_cold_run()`, #1088) | 🟡 stops at Booter Load ([#185](https://github.com/SLM-OS/SLM-Operating-System/issues/185)) |
| Channel and submission | — | — | ✅ one SLM-OS-created channel shared by every consumer (#1092); GPFIFO + doorbell, QMD 03_00 launches, drained semaphore completion (#1345) | ❌ #185 |
| Channel recovery | — | — | ✅ step timeout → TSG preempt, then GR engine reset; program rebuilt and history replayed ([ADR 0006](../adr/0006-gpu-channel-recovery.md)) | — |
| GPU kernels | — | — | CUDA C compiled ahead of time with `nvcc` (CUDA 12.0, sm_87), SASS extracted and embedded | — |
| Language-model forward pass as one GPU program (`slm launch --gpu auto\|on`, [ADR 0003](../adr/0003-slm-gpu-graph.md)) | — | — | ✅ Qwen2.5-1.5B. 🟡 Llama-3.2-1B: GPU output is wrong ([#1431](https://github.com/SLM-OS/SLM-Operating-System/issues/1431), fix in progress); CPU path only. SmolLM2-135M: refused (hidden size 576 not a multiple of 256), runs on the CPU | — |
| GPU output checked on the board | — | — | `slm outcheck` (16 greedy tokens against the CPU path; Qwen2.5-1.5B passes, Llama-3.2-1B fails at step 0), `slm gpu opcheck` (each kernel against an exact reference) | — |
| Per-op hybrid path (operator library) | — | — | ✅ RMSNorm, GQA, Q4_K embedding, HMMA matmul, SwiGLU; per-op outcome counters in `slm gpu ops` (#1349) | — |
| ONNX engine (MNIST) | CPU | CPU | ✅ whole-graph GPU fast path, gated by `gpu use inference on` + `model use-gpu`; CPU otherwise | CPU |
| Scheduler MLP / eviction Q-network | CPU | CPU | ✅ on the GPU with `gpu use sched on` / `gpu use eviction on` ([`../design/gpu-policy-models.md`](../design/gpu-policy-models.md)); CPU otherwise | CPU |
| Host-side tests | — | — | `make test-ga10b-bringup` (pushbuffer, QMD, drain and program-builder tests, `host-tools/gsp-harness/test_ga10b_bringup.c`; run by `make test` and CI); seeded GPU-program fixture against a naive FP32 reference in the runtime tests (#1371) | VBIOS, firmware-wrapper, Falcon and bring-up tests in `host-tools/gsp-harness/` |

The `gpu use` toggles are off at boot; the GPU program is not behind them and
is chosen per session by `slm launch --gpu`.

## Skipped / Blocked

- **Llama-3.2-1B on the GPU** — wrong output from the first token (#1431,
  fix in progress); use `--gpu cpu`.
- **#185 — x86-64 SEC2 priv-lockdown.** Booter Load is blocked because SEC2's
  privilege level is raised above what the host can reach, at bare-metal UEFI
  handoff as well as under VFIO. `nouveau` clears the lock by replaying VBIOS
  DEVINIT; porting that is out of scope. Every later x86-64 GPU step is
  blocked on it. Status: [`../x86-64-gpu-inference-status.md`](../x86-64-gpu-inference-status.md).
- **Pi 5 GPU (VideoCore)** — stub driver only; not a compute target.
- **Pi 5 AI HAT+ (Hailo-8L)** — frozen
  ([ADR 0017](../adr/0017-hailo-path.md)). The driver loads firmware and the
  model, but the first inference never completes (#682, closed as not
  planned); write-up in [`../hailo-inference-wedge.md`](../hailo-inference-wedge.md).
- **QEMU** — the `virt` machine has no GPU; the stub reports no device.
- **Jetson kexec channel inheritance** — removed with ADR 0018 (#1252).

## See also

- [`../gpu.md`](../gpu.md) — how SLM-OS drives the GA10B
- [`../design/slm-gpu-program.md`](../design/slm-gpu-program.md) — the GPU
  program, its checks and its engineering measurements
- [`../design/gpu-policy-models.md`](../design/gpu-policy-models.md) — the
  scheduler and eviction networks on the GPU
- [`../deploy/jetson-uefi-direct.md`](../deploy/jetson-uefi-direct.md) —
  §"GA10B cold bring-up" and the GPU shell verbs
- [`../nvidia-gsp.md`](../nvidia-gsp.md) — GSP-RM platform shim (x86-64)
- [`../archive/plans/gpu-qmd-per-dispatch-plan.md`](../archive/plans/gpu-qmd-per-dispatch-plan.md)
  — per-dispatch QMD plan (archived)

*Last updated: 7 December 2026*
