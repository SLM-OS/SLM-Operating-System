# GPU / Accelerator Inference — Fact Sheet

Current inference paths and what each platform delivers today.

## Matrix

| Sub-capability | QEMU | Pi 5 | Jetson | x86-64 |
|---|---|---|---|---|
| GPU / accelerator hardware | — | None (VideoCore blocked) | GA10B integrated Ampere | RTX 3050 (GA107, PCIe) |
| AI HAT+ / NPU path | — | ❌ blocked at boundary IN ch=2 (#682) | — | — |
| GPU driver stub | ✅ | ✅ | Full shim + nvgpu bringup | Full shim + GSP-RM |
| Platform shim (`gsp_platform_ops`) | — | — | Complete (11/11 fns) | Complete (11/11 fns) |
| BAR0/1 MMIO access | — | — | ✅ at NS EL2 | ✅ via PCI |
| Engine reset + PIO IMEM/DMEM | — | — | Working on GSP Falcon | Working on GSP + SEC2 |
| Firmware embedded at build | — | — | 17 GA10B blobs via `.incbin` (gated on `-DGA10B_FIRMWARE_DIR`) | Discrete Ampere R535 firmware |
| Boot phases 1-5 | — | — | ✅ cold bring-up from power-on on every boot (`ga10b_cold_run()`: power, PRI, ACR, LS PMU RTOS, FECS/GPCCS, channel; #1088) | 🟡 E3 (FWSEC-FRTS succeeds) |
| Channel create / submit | — | — | ✅ SLM-OS creates its own channel during the cold bring-up (#1088); MNIST, sched, eviction and the operator library share it (#1092) | ❌ (#185 — see Skipped) |
| Compute dispatch (v7 SASS pipeline) | — | — | ✅ end-to-end — v7 + HMMA tensor-core MNIST | ❌ blocked at Booter Load |
| GMMU (cold channel's `struct ga10b_vm`: nvgpu-layout page tables, mapping, TLB invalidate) | — | — | ✅ | — |
| Operator library | — | — | ✅ embedded `operator_library.bin` via `.incbin`, parsed at boot, staged into GPU VA | — |
| Operator dispatcher | — | — | ✅ per-op dispatch metadata registry + cbuf builders + GMMU constant-buffer + launch shape | — |
| Operator coverage on GA10B (operator library, per-op hybrid path) | — | — | RMSNORM, GQA_ATTN FP16, EMBEDDING.Q4K FP16, HMMA matmul, MNIST MLP fastpath. The GPU program (next rows) has its own kernels and covers every op | — |
| L2 cross-dispatch coherency | — | — | ✅ 3-point GA10B L2 evict, narrowed to post_launch-only (~40 µs/dispatch) | — |
| Whole-forward-pass GPU program (`slm launch --gpu auto\|on`, ADR 0003) | — | — | ✅ on the cold channel (#475): every op of the forward pass, RoPE, SwiGLU and the LM head included (`runtime/src/slm/gpu_program.rs`) | — |
| Host-side test count | — | — | 41 tests (26 bringup + 15 platform shim) + per-op golden vectors | 117 tests across 5 suites |
| Inference backend | CPU NEON (AI sched MLP) | CPU NEON | CPU NEON (default) + **GA10B GPU fastpath via v7 dispatch loop**, gated by `gpu use inference on`. The SLM GPU program is not behind that gate: `slm launch --gpu auto\|on` chooses it per session (`Session::choose_path`, `runtime/src/slm/session.rs`) | CPU SSE (GPU not in inference path) |
| Model formats supported | ONNX via rust runtime | Same | Same + GGUF via rust slm runtime | Same |
| Operator toggle surface | — | — | `gpu use inference on/off` (master), `model use-gpu <name> on/off` (per-model), `gpu use sched on/off` (ai_mlp on GA10B, rate-limited under bursts; 0.154 ms per GPU-served pass with IRQs masked on the cold channel (2026-12-04, jetson-nano-2, UEFI-direct, image I-jetson-prod cae637f7 (sha 6ccbc328), CPU NDIV 135 (1728 MHz, all 6 CPUs), emc 3199 MHz, gpc0clk 1020 MHz: `sched stats` after five `bench sched-policy` passes with `gpu use sched on`, policy ai_mlp, avg 154 µs, min 143, max 191 over 77 passes, first 556 µs including bring-up); 0.23 ms on the former kexec path's v6 helper handoff (2026-10-30); counters and dispatch timing in `sched stats`), `gpu use eviction on/off` (`mlp` only, also needs master on; one batched dispatch per decision, fixed batch of 64 in the cold pipeline, 50 ms rate-limited, all-GPU or all-CPU per decision — #1020; 0.25 ms per GPU-served decision with IRQs masked after #1036 (was 0.71 ms), measured on the former Jetson kexec boot (2026-10-30), not re-measured on UEFI-direct; GPU-served on 10/10 jetson-nano-2 boots producer-alone and 10/10 alongside MNIST and sched, 2026-10-30 (measured on the kexec path removed in ADR 0018) — #965, #1029; counters and dispatch timing in `eviction stats`) | Same toggle surface (master flag is no-op until GA10x dispatch lands) |

## Skipped / Blocked

- **#185 — x86-64 SEC2 priv-lockdown.** Booter Load blocked by SEC2 PLM raised above VFIO-userspace access level (865/1024 offsets locked). Present at bare-metal UEFI handoff too, not just VFIO. `nouveau` clears the lock via VBIOS DEVINIT replay; porting that is out of scope.
- **x86-64 RPC / compute / inference loop** — transitively blocked on #185. Code ships and transfers cleanly to any platform where SEC2 is accessible.
- **Jetson kexec channel inherit** — removed (ADR 0018, #1252). SLM-OS brings GA10B up from cold and creates its own channel on every boot (#1088); see `docs/deploy/jetson-uefi-direct.md`, "GA10B cold bring-up".
- **Pi 5 GPU (VideoCore)** — stub driver only. No NVIDIA hardware, no intent to bring up VideoCore as a compute engine. AI HAT+ (Hailo-8L) is the accelerator path for Pi 5 (#260).
- **#682 — Pi 5 AI HAT+ Hailo-8L boundary IN wedge.** Driver brings the chip through `state=running`, byte-identical FW_CONTROL RPCs vs HailoRT, HEF load completes (`last_err=0`), CCW upload reaches expected `num_proc`. First inference submit to boundary IN ch=2 wedges: `dev_proc` stays at 0 across the full 500 ms timeout, `dev_base[31:16]` never advances to `0x001f` (HailoRT shows fw pre-arms this during load). Correlated symptoms: `CPU_ECC_ERROR/FATAL` with `memory_bitmap=0x1000` (`SAGE1_ISP_12`) on every runtime CORE-CPU RPC (HailoRT gets 0/10 boots), and EP-internal `DEVSTA.UR=1` with `rcv_mabort=0` post-timeout (RC bridge clean). Disconfirmed: hyp-R prefetch=1, hyp-S D3 hold, hyp-T VDM QoS, hyp-V `SCB0` size widen (kept for Linux parity), hyp-X-1 IRQ drain, hyp-X-2 production build (no `HAILO_WIRE_DEBUG`), hyp-X-3 longer post-BOOT_IRQ settle (2000 ms), ATR audit. Suspect: fw-internal SAGE1_ISP scrub trigger we can't drive from the host. #682 is closed as not planned and the Hailo integration is frozen ([ADR 0017](../adr/0017-hailo-path.md)); the write-up is `docs/hailo-inference-wedge.md`.
- **QEMU GPU** — no GPU device in `virt` machine; stub driver returns "no device."

## See also

- `docs/nvidia-gsp.md` — Platform shim contract
- `docs/jetson-cbb-report.md` — CBB firewall impact on GPU path
- `docs/x86-64-gpu-inference-status.md` — x86-64 GPU status
- `docs/design/gpu-policy-models.md` — Plan for wiring sched + eviction policy MLPs to GA10B compute dispatch
- `docs/design/admin-telemetry-suite.md` §9 — `gpu use` shell command + `gpu_consumer_set` validation contract
- `docs/archive/plans/gpu-qmd-per-dispatch-plan.md` — per-dispatch QMD plan (archived)

*Last updated: 6 December 2026*
