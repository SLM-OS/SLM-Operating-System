# SLM-OS Fact Sheets

Tight per-capability cross-platform reference. Each row in the matrix
below links to a drill-down sheet covering that capability's major
sub-features across the four supported platforms, including anything
that was attempted but blocked.

**Not** a status report — these are stable facts about the codebase.

**Platforms:**

| Abbrev | Platform |
|---|---|
| QEMU | `QEMU_VIRT` (ARM64 Cortex-A76, 4 cores, GICv2/v3, PL011 UART) |
| Pi 5 | `RASPI5` — Raspberry Pi 5 (BCM2712, 4× Cortex-A76, PL011 via RP1 + MACB) |
| Jetson | `JETSON_ORIN_NANO` — Orin Nano Dev Kit (Tegra234, 6× Cortex-A78AE dual-cluster) |
| x86-64 | `X86_64` — QEMU q35 + bare-metal dev PC (i3-12100F, RTX 3050) |

**Legend:**

| Symbol | Meaning |
|---|---|
| ✅ | Present, working, tested |
| 🟡 | Partial — works with caveats documented in the drill-down |
| ❌ | Blocked — tried and hit a blocker; see drill-down's "Skipped / Blocked" |
| ⏸️ | Deferred — not attempted, planned for future work |
| — | Not applicable on this platform |

---

## Top-level capability matrix

| Capability | QEMU | Pi 5 | Jetson | x86-64 | Drill-down |
|---|---|---|---|---|---|
| Boot to shell | ✅ | ✅ | ✅ | ✅ | [boot.md](boot.md) |
| SMP | ✅ 4 cores | ✅ 4 cores | ✅ 6 cores | ✅ 8 cores | [smp.md](smp.md) |
| Memory management | ✅ | ✅ | ✅ | ✅ | [memory.md](memory.md) |
| Preemptive multitasking | ✅ HW | ✅ HW (default `SECONDARY_PREEMPT=ON`) / 🟡 cooperative (`SECONDARY_PREEMPT=OFF` plus `EXTRA_KERNEL_CMAKE_ARGS="-DCOOP_PREEMPT=ON -DPI5_COOP_PREEMPT=ON"`, see preemption.md) | ✅ HW (default `JETSON_HW_TICK=ON`) / 🟡 cooperative (`JETSON_HW_TICK=OFF`) | ✅ HW | [preemption.md](preemption.md) |
| Networking (telnet shell unauthenticated, at boot on Pi 5 and Jetson) | ✅ DHCP + ping (virtio-net) | 🟡 DHCP, ping and the telnet shell work; bulk receive collapses ([#1425](https://github.com/SLM-OS/SLM-Operating-System/issues/1425)) | ✅ DHCP, telnet, iperf3 (RJ45 RTL8168H on PCIe C8 + USB CDC-ECM) | 🟡 virtio-net in QEMU only; no driver for the PC's NIC (#243) | [networking.md](networking.md) |
| GPU / accelerator inference | — | ❌ Hailo-8L NPU: inference never completes; path frozen ([ADR 0017](../adr/0017-hailo-path.md), [hailo-inference-wedge.md](../hailo-inference-wedge.md)) | ✅ GA10B, powered up from cold by SLM-OS; HMMA kernels and dispatcher | 🟡 SEC2 priv-lockdown blocks dispatch (#185) | [gpu-inference.md](gpu-inference.md) |
| Storage / filesystem | ✅ RAM disk + LittleFS (not persistent) | ✅ LittleFS on the SD card ([#1551](https://github.com/SLM-OS/SLM-Operating-System/issues/1551)); the policy autoload store and staged kernels use the same FAT32 partition | ✅ RAM-backed LittleFS (not persistent); models read from the NVMe ESP at boot ([ADR 0002](../adr/0002-uefi-model-delivery.md)) | ✅ RAM disk + LittleFS (not persistent) | [storage.md](storage.md) |
| Shell / observability | ✅ | ✅ | ✅ | ✅ | [shell.md](shell.md) |
| AI task scheduler | ✅ NEON (`AI_SCHED=ON`; default OFF) | ✅ NEON (default ON) | ✅ NEON (default ON); `ai_mlp` can run on the GPU | ✅ SSE (`AI_SCHED=ON`; default OFF) | [ai-scheduler.md](ai-scheduler.md) |
| AI page eviction | ✅ | ✅ | ✅ | ✅ | [ai-eviction.md](ai-eviction.md) |
| IPC (message router) | ✅ | ✅ | ✅ | ✅ | [ipc.md](ipc.md) |
| Components (hot-swap) | ✅ | ✅ | ✅ | 🟡 no EL0 yet | [components.md](components.md) |
| Lua scripting | ✅ 5.4.7 | ✅ | ✅ | ✅ | [lua.md](lua.md) |
| Multi-session shell (TCP + telnet + telnetd) | ✅ | ✅ | ✅ (RJ45 RTL8168 + USB CDC-ECM) | ✅ | [shell.md](shell.md) |
| SSH (port 2222, wolfSSH + wolfCrypt, Ed25519 + scrypt auth; built only with `NET_SSHD=ON`, default OFF) | ✅ | ✅ (autostart ON when built; host key and users kept on the SD card, unencrypted, #1551; checked on a board for `/mnt/files`, not for the SSH files themselves) | ✅ (autostart ON when built; host key and users lost at every reboot, #1400) | — not built (CMake leaves the SSH sources out on x86-64) | [networking.md](networking.md) |
| Generative SLM (GGUF) | ✅ CPU, small models (1 GB guest RAM) | 🟡 CPU: SmolLM2-135M measured; Qwen2.5-1.5B does not fit the 512 MB weight pool | ✅ CPU (Qwen2.5-1.5B, Llama-3.2-1B, SmolLM2-135M) + whole forward pass on the GPU for Qwen2.5-1.5B and Llama-3.2-1B (GPU program, `slm launch --gpu auto\|on`; Llama since [#1431](https://github.com/SLM-OS/SLM-Operating-System/issues/1431)) | 🟡 SSE | [slm-integration.md](slm-integration.md) |
| Camera (IMX219) | — | — | ✅ capture through the camera RTCPU (RCE) after a UEFI-direct boot | — | [jetson-camera.md](../jetson-camera.md) |
| Testing / CI | ✅ full | 🟡 HW-in-loop | 🟡 HW-in-loop | ✅ QEMU + HW | [testing.md](testing.md) |

---

Additional notes:

- Learned-policy rows: trained models are compiled in only with
  `AI_WEIGHTS=real EVICTION_MODELS=ON`; default builds carry synthetic
  scheduler weights and no eviction models.
- Measured figures for every row that has one (inference, boot, network,
  kernel benchmarks, learned policies) are in [`../results.md`](../results.md),
  campaign of 2026-12-06/07 at `602a5e55` (Llama-3.2-1B on the GPU: same method,
  2026-12-08 at `05ea3791`).

## How to use these sheets

- **Answer "does X work on platform Y?"** — scan the relevant drill-down's matrix.
- **Answer "why doesn't X work on platform Y?"** — read the drill-down's "Skipped / Blocked" section.
- **Update a sheet when delivering code** — every merged PR that adds/removes a capability updates the affected sheet in the same commit.
- **Add a new sheet** when introducing a new top-level capability. Link it from this README. Fact sheets describe shipped behavior; forward-looking design proposals belong in [`../design/`](../design/) and stable interface contracts in [`../contracts/`](../contracts/).

## See also

- [`../design/`](../design/) — design specs and engineering proposals (forward-looking).
- [`../contracts/`](../contracts/) — stable interface contracts (e.g. runtime blob formats, device-file layout).

*Last updated: 14 December 2026*
