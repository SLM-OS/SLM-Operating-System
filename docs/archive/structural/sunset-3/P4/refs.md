# P4 reference check: deleted scripts and directories (kexec sunset Phase 3, #1252)

Tree: branch `kexec-sunset/p4-tooling` at `b3f4a33d39feef5e4885006e673913659f804422` (the commit before this version of the file;
this file and the rest of `docs/archive/structural/sunset-3/` are excluded).

One `git grep -n -F` per deleted path's basename, without the extension, so that
a bare name (`gpu-kernel-mnist`, `slmos-kexec`) is caught as well as the file
name. The installed name `slmos-kexec`, the module names with underscores,
the files inside the deleted directories (`smmu_probe.c`, `verify.sh`,
`pcie_clk_keepalive.c`, the nvgpu patch file) and the `mnist-shaders` make
target are searched too. `verify.sh` is a generic name: every hit under it is
checked by hand below. Stems overlap (for example
`gpu-kernel-matmul4x4` also matches `gpu-kernel-matmul4x4-mt`), so one line
can appear under several terms.

Excluded by the brief: `docs/` (P5), the three `CLAUDE.md` files (P5),
`docs/archive/` (history) and `docs/archive/structural/sunset-3/` (this run).

Hits outside the excluded paths are all in `kernel/`, `runtime/` or
`host-tools/`, which P4 does not own (P2 owns the kernel code, including
the kexec inherit and handoff code most of these comments describe). They
are routed to the orchestrator in the P4 final message. No hit remains in
`scripts/`, `tools/`, `.claude/`, `.github/`, the Makefile, CMake files or
`.gitignore`. `kernel/src/help.c` hits are listed for P5.

## Summary

| Term | Hits outside excluded paths | Excluded hits |
|---|---|---|
| `jetson-kexec-slmos` | 0 | 39 |
| `slmos-kexec` | 19 | 185 |
| `slmos-autokexec` | 0 | 29 |
| `scripts/systemd` | 0 | 13 |
| `jetson-deploy-retry` | 0 | 8 |
| `test-jetson-deploy-retry-matcher` | 0 | 4 |
| `test-jetson-kexec` | 0 | 17 |
| `test-jetson-kexec-networking-smoke` | 0 | 12 |
| `test-jetson-kexec-networking-smoke-local` | 0 | 3 |
| `jetson-gpu-lockdown-probe` | 0 | 5 |
| `gpu-channel-helper` | 10 | 22 |
| `gpu-kernel-add-bias-relu-fp32` | 0 | 3 |
| `gpu-kernel-conv2d-fp32` | 0 | 3 |
| `gpu-kernel-dot4` | 0 | 4 |
| `gpu-kernel-eviction-qnet` | 11 | 31 |
| `gpu-kernel-gemm-fp32` | 0 | 4 |
| `gpu-kernel-launch` | 6 | 24 |
| `gpu-kernel-matmul4x4` | 0 | 12 |
| `gpu-kernel-matmul4x4-mt` | 0 | 9 |
| `gpu-kernel-matmul4x4-mt-fp32` | 0 | 4 |
| `gpu-kernel-matmul8x8-grid` | 0 | 4 |
| `gpu-kernel-maxpool2d-fp32` | 0 | 3 |
| `gpu-kernel-mnist` | 22 | 45 |
| `gpu-kernel-pipeline-test` | 0 | 3 |
| `gpu-kernel-sched-mlp` | 8 | 30 |
| `gpu-launch-common` | 23 | 45 |
| `gpu-compute-smoke` | 1 | 6 |
| `jetson-channel-helper-rollback` | 0 | 4 |
| `arm-smmu-noshutdown` | 0 | 19 |
| `arm_smmu_noshutdown` | 0 | 16 |
| `tegra-xusb-noshutdown` | 0 | 6 |
| `tegra_xusb_noshutdown` | 0 | 3 |
| `slmos-pcie-keepalive` | 0 | 7 |
| `slmos_pcie_keepalive` | 0 | 3 |
| `smmu_probe` | 0 | 4 |
| `verify.sh` | 0 | 5 |
| `pcie_clk_keepalive` | 0 | 6 |
| `nvgpu-patches` | 2 | 17 |
| `0001-expose-gr-ctx-phys-via-debugfs` | 2 | 9 |
| `expose-gr-ctx-phys` | 2 | 12 |
| `build-mnist-shaders` | 0 | 11 |
| `test-build-mnist-shaders` | 0 | 3 |
| `mnist-shaders` | 0 | 20 |

## Files P5 needs to update

Files under `docs/` (not `docs/archive/`), the `CLAUDE.md` files and
`kernel/src/help.c` that name a deleted script or directory:

- `CLAUDE.md`: `jetson-kexec-slmos`, `slmos-kexec`
- `docs/adr/0010-kexec-vs-uefi-direct.md` (ADR: P1 owns it, step0 D6.1): `jetson-kexec-slmos`, `slmos-kexec`
- `docs/architecture.md`: `jetson-kexec-slmos`, `slmos-kexec`
- `docs/benchmarks.md`: `gpu-kernel-mnist`, `slmos-kexec`
- `docs/cross-platform-inference-bench.md`: `slmos-kexec`
- `docs/demo-admin.md`: `gpu-kernel-sched-mlp`, `slmos-kexec`
- `docs/deploy/jetson-helper-setup.md`: `build-mnist-shaders`, `gpu-kernel-eviction-qnet`, `gpu-kernel-mnist`, `gpu-kernel-sched-mlp`, `gpu-launch-common`, `jetson-kexec-slmos`, `mnist-shaders`, `nvgpu-patches`, `slmos-kexec`
- `docs/deploy/jetson-kexec.md`: `arm-smmu-noshutdown`, `arm_smmu_noshutdown`, `gpu-kernel-eviction-qnet`, `jetson-kexec-slmos`, `nvgpu-patches`, `scripts/systemd`, `slmos-autokexec`, `slmos-kexec`, `test-jetson-kexec`, `test-jetson-kexec-networking-smoke`
- `docs/deploy/jetson-uefi-direct.md`: `gpu-kernel-eviction-qnet`, `gpu-kernel-sched-mlp`, `nvgpu-patches`, `slmos-kexec`
- `docs/design/gpu-policy-models.md`: `gpu-kernel-eviction-qnet`, `gpu-kernel-mnist`, `gpu-kernel-sched-mlp`, `slmos-kexec`
- `docs/design/gpu-slm-handoff.md`: `gpu-kernel-launch`
- `docs/design/gpu-weights-pool.md`: `gpu-channel-helper`
- `docs/design/slm-integration.md`: `gpu-kernel-launch`
- `docs/eviction.md`: `gpu-kernel-eviction-qnet`, `slmos-kexec`
- `docs/evidence/nic-25/PROGRESS.md`: `slmos-autokexec`, `slmos-kexec`
- `docs/evidence/nic-25/slmos/c4/boot-config.md`: `slmos-kexec`
- `docs/evidence/nic-25/slmos/c4/hw-plan.md`: `slmos-kexec`
- `docs/evidence/usb0-1318/README.md`: `slmos-kexec`
- `docs/fact-sheets/boot.md`: `slmos-kexec`
- `docs/fact-sheets/gpu-inference.md`: `slmos-kexec`
- `docs/future-work.md`: `slmos-kexec`
- `docs/jetson-boot.md`: `slmos-kexec`
- `docs/jetson-camera-imx219-plan.md`: `jetson-kexec-slmos`, `slmos-kexec`
- `docs/jetson-camera-rtcpu-ivc-driver-notes.md`: `arm_smmu_noshutdown`, `jetson-kexec-slmos`, `slmos-kexec`
- `docs/jetson-cbb-report.md`: `slmos-kexec`
- `docs/jetson-pcie-investigation.md`: `pcie_clk_keepalive`, `slmos-kexec`, `slmos-pcie-keepalive`
- `docs/lab-operations.md`: `arm_smmu_noshutdown`, `gpu-kernel-eviction-qnet`, `jetson-kexec-slmos`, `scripts/systemd`, `slmos-autokexec`, `slmos-kexec`, `test-jetson-kexec`, `test-jetson-kexec-networking-smoke`
- `docs/networking.md`: `arm-smmu-noshutdown`
- `docs/plans/slm-integration-plan.md`: `gpu-kernel-launch`
- `docs/shell.md`: `gpu-kernel-sched-mlp`, `slmos-kexec`
- `docs/testing.md`: `slmos-kexec`
- `docs/testing/jetson-ws-reliability-2026-04-15.md`: `slmos-kexec`
- `docs/testing/x86-gpu-sec2-unlock-trace-2026-04-17.md`: `slmos-kexec`
- `docs/work-stealing-bench.md`: `slmos-kexec`
- `kernel/CLAUDE.md`: `slmos-kexec`
- `kernel/src/help.c`: `gpu-kernel-eviction-qnet`, `gpu-kernel-sched-mlp`, `slmos-kexec`

## Per-term output

### `jetson-kexec-slmos`

```
$ git grep -n -F -- 'jetson-kexec-slmos'
```

Hits outside the excluded paths: none.

Excluded hits (file: matching lines):

- CLAUDE.md (P5): `CLAUDE.md` (1)
- docs/ (P5): `docs/adr/0010-kexec-vs-uefi-direct.md` (1), `docs/architecture.md` (1), `docs/deploy/jetson-helper-setup.md` (1), `docs/deploy/jetson-kexec.md` (4), `docs/jetson-camera-imx219-plan.md` (1), `docs/jetson-camera-rtcpu-ivc-driver-notes.md` (3), `docs/lab-operations.md` (2)
- docs/archive/ (history, kept): `docs/archive/handoff/jetson-capstone-handoff.md` (1), `docs/archive/handoff/jetson-uefi-direct-handoff.md` (1), `docs/archive/investigations/jetson-nvgpu-bringup-research.md` (2), `docs/archive/plans/capstone-feature-status.md` (1), `docs/archive/plans/jetson-bpmp-ipc-plan.md` (1), `docs/archive/plans/jetson-usb-networking-plan.md` (5), `docs/archive/structural/parity-0.md` (3)
- this run (docs/archive/structural/sunset-3/): `docs/archive/structural/sunset-3/P4/refs.md` (11)

### `slmos-kexec`

```
$ git grep -n -F -- 'slmos-kexec'
```

Hits outside the excluded paths (19):

```
host-tools/gsp-harness/test_ga10b_bringup.c:2420:    /* `slmos-kexec --no-helper`: only the eviction producer staged.
kernel/drivers/camera/nvcsi.c:274:     * streaming, and slmos-kexec doesn't keep it powered up across
kernel/drivers/usb/xhci/xhci.c:1404:    /* The slot-1/slot-3 handoff records are written by slmos-kexec's
kernel/drivers/usb/xhci/xhci.c:2032:             "(did slmos-kexec run without --no-usb-hold?)");
kernel/drivers/usb/xhci/xhci.c:2102:     *   the slmos-kexec helper works around with runtime_pm_suspend.
kernel/gpu/nvidia/ga10b_bringup.c:911: * phases 1–4. This is the fast path after `slmos-kexec --no-gpu-suspend`.
kernel/gpu/nvidia/ga10b_bringup.c:1108:         * slmos-kexec force-restores the GPU clock just before kexec,
kernel/gpu/nvidia/ga10b_cold.c:1198: * without a weights pool: like slmos-kexec, which runs the helper
kernel/gpu/nvidia/ga10b_cold_pipelines.h:23: *   batch of B = 64 rows (the helper's --batch default; slmos-kexec
kernel/include/nvcsi.h:73: *     slmos-kexec doesn't keep it powered up across the handoff).
kernel/include/oplib_cold.h:59: * bring-up passes 0, like slmos-kexec's helper without
kernel/include/platform.h:281: *   (a) slmos-kexec is modified to unbind tegra194-pcie before kexec,
kernel/include/tegra_cpufreq.h:62: * (slmos-kexec pins it to the cpufreq policy max first), so it is
kernel/src/help.c:1253:        "     Task 2 sensor driver, or held across kexec by slmos-kexec).\n"
kernel/src/help.c:1354:        "GPU runtime-suspend (slmos-kexec helper) is required for the\n"
kernel/src/main.c:757:     * non-fatal — the slmos-kexec helper still pre-holds GPU + USB
kernel/src/shell_sys.c:5280:        shell_puts("xhci: not live (clocks gated? check slmos-kexec)\r\n");
kernel/src/shell_sys.c:12476:     * already-live PCIe state when slmos-kexec pre-held the clocks. */
kernel/tests/test_syscall.c:705: * which QEMU can't produce, so `mmaptest` after slmos-kexec on hardware
```

Excluded hits (file: matching lines):

- CLAUDE.md (P5): `CLAUDE.md` (2), `kernel/CLAUDE.md` (1)
- docs/ (P5): `docs/adr/0010-kexec-vs-uefi-direct.md` (1), `docs/architecture.md` (1), `docs/benchmarks.md` (2), `docs/cross-platform-inference-bench.md` (2), `docs/demo-admin.md` (1), `docs/deploy/jetson-helper-setup.md` (4), `docs/deploy/jetson-kexec.md` (18), `docs/deploy/jetson-uefi-direct.md` (1), `docs/design/gpu-policy-models.md` (1), `docs/eviction.md` (4), `docs/evidence/nic-25/PROGRESS.md` (1), `docs/evidence/nic-25/slmos/c4/boot-config.md` (2), `docs/evidence/nic-25/slmos/c4/hw-plan.md` (1), `docs/evidence/usb0-1318/README.md` (2), `docs/fact-sheets/boot.md` (1), `docs/fact-sheets/gpu-inference.md` (1), `docs/future-work.md` (1), `docs/jetson-boot.md` (2), `docs/jetson-camera-imx219-plan.md` (2), `docs/jetson-camera-rtcpu-ivc-driver-notes.md` (2), `docs/jetson-cbb-report.md` (1), `docs/jetson-pcie-investigation.md` (5), `docs/lab-operations.md` (10), `docs/shell.md` (1), `docs/testing.md` (3), `docs/testing/jetson-ws-reliability-2026-04-15.md` (2), `docs/testing/x86-gpu-sec2-unlock-trace-2026-04-17.md` (1), `docs/work-stealing-bench.md` (1)
- docs/archive/ (history, kept): `docs/archive/code-reviews/code-review-fixes/session-e-drivers.md` (3), `docs/archive/coherency-gauntlet/c3-audit.md` (1), `docs/archive/handoff/jetson-capstone-handoff.md` (5), `docs/archive/investigations/jetson-pcie-regression-check.md` (1), `docs/archive/investigations/jetson-uefi-direct-result.md` (1), `docs/archive/plans/capstone-feature-status.md` (1), `docs/archive/plans/capstone-thesis-framing.md` (1), `docs/archive/plans/gpu-qmd-per-dispatch-plan.md` (1), `docs/archive/plans/jetson-usb-networking-plan.md` (7), `docs/archive/plans/networking-expansion-plan.md` (1), `docs/archive/structural/parity-0.md` (9), `docs/archive/structural/parity-2.md` (2), `docs/archive/structural/parity-2/2b/R2/critic-r1.md` (1), `docs/archive/structural/parity-2/2b/R2/tables.md` (2), `docs/archive/structural/parity-2/2b/R4/brief.md` (3), `docs/archive/structural/parity-2/2b/R4/critic-r1.md` (1), `docs/archive/structural/parity-2/2b/R4/tables.md` (2), `docs/archive/structural/parity-2/2b/checklists.md` (2), `docs/archive/structural/parity-2/2b/integration-critic.md` (2), `docs/archive/structural/parity-2/C1/brief.md` (2), `docs/archive/structural/parity-2/C1/critic-r1.md` (2), `docs/archive/structural/parity-2/integration-critic.md` (1), `docs/archive/structural/parity-2/verdict.md` (1), `docs/archive/todos/TODO - PHASE 6.md` (1)
- this run (docs/archive/structural/sunset-3/): `docs/archive/structural/sunset-3/P4/refs.md` (55)

### `slmos-autokexec`

```
$ git grep -n -F -- 'slmos-autokexec'
```

Hits outside the excluded paths: none.

Excluded hits (file: matching lines):

- docs/ (P5): `docs/deploy/jetson-kexec.md` (12), `docs/evidence/nic-25/PROGRESS.md` (1), `docs/lab-operations.md` (8)
- docs/archive/ (history, kept): `docs/archive/structural/parity-0.md` (2)
- this run (docs/archive/structural/sunset-3/): `docs/archive/structural/sunset-3/P4/refs.md` (6)

### `scripts/systemd`

```
$ git grep -n -F -- 'scripts/systemd'
```

Hits outside the excluded paths: none.

Excluded hits (file: matching lines):

- docs/ (P5): `docs/deploy/jetson-kexec.md` (3), `docs/lab-operations.md` (3)
- docs/archive/ (history, kept): `docs/archive/structural/parity-0.md` (2)
- this run (docs/archive/structural/sunset-3/): `docs/archive/structural/sunset-3/P4/refs.md` (5)

### `jetson-deploy-retry`

```
$ git grep -n -F -- 'jetson-deploy-retry'
```

Hits outside the excluded paths: none.

Excluded hits (file: matching lines):

- docs/archive/ (history, kept): `docs/archive/structural/parity-0.md` (2)
- this run (docs/archive/structural/sunset-3/): `docs/archive/structural/sunset-3/P4/refs.md` (6)

### `test-jetson-deploy-retry-matcher`

```
$ git grep -n -F -- 'test-jetson-deploy-retry-matcher'
```

Hits outside the excluded paths: none.

Excluded hits (file: matching lines):

- docs/archive/ (history, kept): `docs/archive/structural/parity-0.md` (1)
- this run (docs/archive/structural/sunset-3/): `docs/archive/structural/sunset-3/P4/refs.md` (3)

### `test-jetson-kexec`

```
$ git grep -n -F -- 'test-jetson-kexec'
```

Hits outside the excluded paths: none.

Excluded hits (file: matching lines):

- docs/ (P5): `docs/deploy/jetson-kexec.md` (1), `docs/lab-operations.md` (1)
- docs/archive/ (history, kept): `docs/archive/structural/parity-0.md` (4)
- this run (docs/archive/structural/sunset-3/): `docs/archive/structural/sunset-3/P4/refs.md` (11)

### `test-jetson-kexec-networking-smoke`

```
$ git grep -n -F -- 'test-jetson-kexec-networking-smoke'
```

Hits outside the excluded paths: none.

Excluded hits (file: matching lines):

- docs/ (P5): `docs/deploy/jetson-kexec.md` (1), `docs/lab-operations.md` (1)
- docs/archive/ (history, kept): `docs/archive/structural/parity-0.md` (2)
- this run (docs/archive/structural/sunset-3/): `docs/archive/structural/sunset-3/P4/refs.md` (8)

### `test-jetson-kexec-networking-smoke-local`

```
$ git grep -n -F -- 'test-jetson-kexec-networking-smoke-local'
```

Hits outside the excluded paths: none.

Excluded hits (file: matching lines):

- this run (docs/archive/structural/sunset-3/): `docs/archive/structural/sunset-3/P4/refs.md` (3)

### `jetson-gpu-lockdown-probe`

```
$ git grep -n -F -- 'jetson-gpu-lockdown-probe'
```

Hits outside the excluded paths: none.

Excluded hits (file: matching lines):

- docs/archive/ (history, kept): `docs/archive/handoff/jetson-capstone-handoff.md` (1), `docs/archive/structural/parity-0.md` (1)
- this run (docs/archive/structural/sunset-3/): `docs/archive/structural/sunset-3/P4/refs.md` (3)

### `gpu-channel-helper`

```
$ git grep -n -F -- 'gpu-channel-helper'
```

Hits outside the excluded paths (10):

```
host-tools/gsp-harness/README.md:108:# handoff block written by scripts/gpu-channel-helper.c, including
kernel/gpu/nvidia/ga10b_channel_handoff.h:5: * The Linux helper (scripts/gpu-channel-helper.c) creates an nvgpu
kernel/gpu/nvidia/ga10b_channel_handoff.h:234:     * Zero on v2..v7. Populated by `gpu-channel-helper
kernel/gpu/nvidia/ga10b_channel_handoff.h:497:               "helper (scripts/gpu-channel-helper.c, "
kernel/gpu/nvidia/ga10b_gmmu.h:367: * Used as a fallback when the Linux-side gpu-channel-helper writes
kernel/gpu/nvidia/ga10b_gmmu.h:369: * `scripts/gpu-channel-helper.c` does this — it leaves the field
kernel/gpu/nvidia/ga10b_handoff_reserve.h:6: * `gpu-channel-helper` is holding an nvgpu channel open, the
kernel/include/oplib_weights_pool.h:8: *   - The Linux gpu-channel-helper pre-allocates a 1.5 GB IOVMM pool
kernel/include/slm_ffi.h:1716: * weights pool published by gpu-channel-helper's --weights-pool-size
runtime/src/inference/gpu_slm.rs:4://! (`scripts/gpu-channel-helper.c`) and exposes a backend the M5
```

Excluded hits (file: matching lines):

- docs/ (P5): `docs/design/gpu-weights-pool.md` (4)
- docs/archive/ (history, kept): `docs/archive/handoff/jetson-capstone-handoff.md` (1), `docs/archive/plans/capstone-feature-status.md` (1), `docs/archive/structural/parity-0.md` (2)
- this run (docs/archive/structural/sunset-3/): `docs/archive/structural/sunset-3/P4/refs.md` (14)

### `gpu-kernel-add-bias-relu-fp32`

```
$ git grep -n -F -- 'gpu-kernel-add-bias-relu-fp32'
```

Hits outside the excluded paths: none.

Excluded hits (file: matching lines):

- this run (docs/archive/structural/sunset-3/): `docs/archive/structural/sunset-3/P4/refs.md` (3)

### `gpu-kernel-conv2d-fp32`

```
$ git grep -n -F -- 'gpu-kernel-conv2d-fp32'
```

Hits outside the excluded paths: none.

Excluded hits (file: matching lines):

- this run (docs/archive/structural/sunset-3/): `docs/archive/structural/sunset-3/P4/refs.md` (3)

### `gpu-kernel-dot4`

```
$ git grep -n -F -- 'gpu-kernel-dot4'
```

Hits outside the excluded paths: none.

Excluded hits (file: matching lines):

- docs/archive/ (history, kept): `docs/archive/handoff/jetson-capstone-handoff.md` (1)
- this run (docs/archive/structural/sunset-3/): `docs/archive/structural/sunset-3/P4/refs.md` (3)

### `gpu-kernel-eviction-qnet`

```
$ git grep -n -F -- 'gpu-kernel-eviction-qnet'
```

Hits outside the excluded paths (11):

```
kernel/gpu/nvidia/ga10b_cold_pipelines.c:7: * scripts/gpu-kernel-eviction-qnet.c, "common.c:N" is
kernel/gpu/nvidia/ga10b_cold_pipelines.h:9: * scripts/gpu-kernel-eviction-qnet.c build before kexec. This module
kernel/gpu/nvidia/ga10b_cold_pipelines.h:22: *   EVICTION_QNET (kind 2), gpu-kernel-eviction-qnet.c, 9 ops over a
kernel/include/slm_ffi.h:1379: * the 9-op pipeline staged by `scripts/gpu-kernel-eviction-qnet.c`
kernel/include/slm_ffi.h:1417: * rows, see scripts/gpu-kernel-eviction-qnet.c) is the real limit. */
kernel/src/help.c:1191:        "(`scripts/gpu-kernel-sched-mlp.c` / `gpu-kernel-eviction-qnet.c`,\n"
kernel/tests/test_eviction.c:1264:         * handoff staged by scripts/gpu-kernel-eviction-qnet
kernel/tests/test_ga10b_cold_pipelines.c:7: * and scripts/gpu-kernel-eviction-qnet.c (buffer sizes, cbuf layouts,
kernel/tests/test_ga10b_cold_pipelines.c:167:    /* gpu-kernel-eviction-qnet.c at --batch 64: GEMM grid ceil(N/16) x 4,
runtime/src/mm/eviction/mlp.rs:21://! batched pipeline staged by `scripts/gpu-kernel-eviction-qnet.c
runtime/src/mm/eviction/mlp.rs:323:    /// still requires the producer (`scripts/gpu-kernel-eviction-qnet
```

Excluded hits (file: matching lines):

- docs/ (P5): `docs/deploy/jetson-helper-setup.md` (4), `docs/deploy/jetson-kexec.md` (1), `docs/deploy/jetson-uefi-direct.md` (1), `docs/design/gpu-policy-models.md` (1), `docs/eviction.md` (1), `docs/lab-operations.md` (1)
- this run (docs/archive/structural/sunset-3/): `docs/archive/structural/sunset-3/P4/refs.md` (22)

### `gpu-kernel-gemm-fp32`

```
$ git grep -n -F -- 'gpu-kernel-gemm-fp32'
```

Hits outside the excluded paths: none.

Excluded hits (file: matching lines):

- docs/archive/ (history, kept): `docs/archive/plans/jetson-gpu-mnist-plan.md` (1)
- this run (docs/archive/structural/sunset-3/): `docs/archive/structural/sunset-3/P4/refs.md` (3)

### `gpu-kernel-launch`

```
$ git grep -n -F -- 'gpu-kernel-launch'
```

Hits outside the excluded paths (6):

```
kernel/gpu/nvidia/ga10b_bringup.c:1479: * placements; kernel-launch helper (gpu-kernel-launch.c) allocates
kernel/gpu/nvidia/ga10b_bringup.c:1922:    /* Matches the Linux helper scripts/gpu-kernel-launch.c's dispatch
kernel/gpu/nvidia/ga10b_bringup.h:669: * by scripts/gpu-kernel-launch.c --preserve-for-kexec). Zeros the
kernel/gpu/nvidia/ga10b_channel_handoff.h:133:     * Zero on v2. Populated by scripts/gpu-kernel-launch.c when
kernel/gpu/nvidia/ga10b_channel_handoff.h:498:               "scripts/gpu-kernel-launch.c, scripts/gpu-launch-common.c) "
kernel/src/shell_sys.c:7563:         * scripts/gpu-kernel-launch.c --preserve-for-kexec). */
```

Excluded hits (file: matching lines):

- docs/ (P5): `docs/design/gpu-slm-handoff.md` (2), `docs/design/slm-integration.md` (2), `docs/plans/slm-integration-plan.md` (1)
- docs/archive/ (history, kept): `docs/archive/handoff/jetson-capstone-handoff.md` (2), `docs/archive/investigations/jetson-nvidia-support.md` (1), `docs/archive/plans/capstone-feature-status.md` (3)
- this run (docs/archive/structural/sunset-3/): `docs/archive/structural/sunset-3/P4/refs.md` (13)

### `gpu-kernel-matmul4x4`

```
$ git grep -n -F -- 'gpu-kernel-matmul4x4'
```

Hits outside the excluded paths: none.

Excluded hits (file: matching lines):

- docs/archive/ (history, kept): `docs/archive/handoff/jetson-capstone-handoff.md` (1), `docs/archive/plans/jetson-gpu-mnist-plan.md` (1)
- this run (docs/archive/structural/sunset-3/): `docs/archive/structural/sunset-3/P4/refs.md` (10)

### `gpu-kernel-matmul4x4-mt`

```
$ git grep -n -F -- 'gpu-kernel-matmul4x4-mt'
```

Hits outside the excluded paths: none.

Excluded hits (file: matching lines):

- docs/archive/ (history, kept): `docs/archive/handoff/jetson-capstone-handoff.md` (1), `docs/archive/plans/jetson-gpu-mnist-plan.md` (1)
- this run (docs/archive/structural/sunset-3/): `docs/archive/structural/sunset-3/P4/refs.md` (7)

### `gpu-kernel-matmul4x4-mt-fp32`

```
$ git grep -n -F -- 'gpu-kernel-matmul4x4-mt-fp32'
```

Hits outside the excluded paths: none.

Excluded hits (file: matching lines):

- docs/archive/ (history, kept): `docs/archive/plans/jetson-gpu-mnist-plan.md` (1)
- this run (docs/archive/structural/sunset-3/): `docs/archive/structural/sunset-3/P4/refs.md` (3)

### `gpu-kernel-matmul8x8-grid`

```
$ git grep -n -F -- 'gpu-kernel-matmul8x8-grid'
```

Hits outside the excluded paths: none.

Excluded hits (file: matching lines):

- docs/archive/ (history, kept): `docs/archive/plans/jetson-gpu-mnist-plan.md` (1)
- this run (docs/archive/structural/sunset-3/): `docs/archive/structural/sunset-3/P4/refs.md` (3)

### `gpu-kernel-maxpool2d-fp32`

```
$ git grep -n -F -- 'gpu-kernel-maxpool2d-fp32'
```

Hits outside the excluded paths: none.

Excluded hits (file: matching lines):

- this run (docs/archive/structural/sunset-3/): `docs/archive/structural/sunset-3/P4/refs.md` (3)

### `gpu-kernel-mnist`

```
$ git grep -n -F -- 'gpu-kernel-mnist'
```

Hits outside the excluded paths (22):

```
host-tools/gsp-harness/test_ga10b_bringup.c:3501:     * (observed empirically — gpu-kernel-mnist.c §"BARRIER_COUNT=3
kernel/gpu/nvidia/ga10b_cold.c:1176: * What scripts/gpu-kernel-mnist.c --preserve-for-kexec --qmd-pool sets
kernel/gpu/nvidia/ga10b_cold_pipelines.h:83:/* QMD pool: the cold MNIST pipeline's size (gpu-kernel-mnist.c
kernel/gpu/nvidia/ga10b_mnist_pipeline.c:5: * Line references are to scripts/gpu-kernel-mnist.c unless another file
kernel/gpu/nvidia/ga10b_mnist_pipeline.h:5: * Reproduces kernel-side what scripts/gpu-kernel-mnist.c builds before
kernel/gpu/nvidia/ga10b_mnist_pipeline.h:49:/* ---- Fixed shape (gpu-kernel-mnist.c) ---- */
kernel/gpu/nvidia/ga10b_mnist_pipeline.h:60:/* --qmd-pool-slots default (gpu-kernel-mnist.c:180) x 256 B. */
kernel/gpu/nvidia/ga10b_mnist_pipeline.h:90:    uint32_t buf_bytes;          /* allocation, gpu-kernel-mnist.c:298-303 */
kernel/gpu/nvidia/ga10b_mnist_pipeline.h:115:     * this cell, as the helper's does (gpu-kernel-mnist.c:898). */
kernel/gpu/nvidia/ga10b_mnist_pipeline.h:121: * handoff's expected_payload (gpu-kernel-mnist.c:973). */
kernel/gpu/nvidia/ga10b_mnist_pipeline.h:124:/* Round up to 4 KB; 0 becomes one page (gpu-kernel-mnist.c:78). */
kernel/gpu/nvidia/ga10b_qmd.c:230:     * its per-op QMD bytes (gpu-kernel-mnist.c sets BARRIER_COUNT=3
kernel/gpu/nvidia/ga10b_qmd.h:227: * SHARED_MEMORY_SIZE = 2048 and BARRIER_COUNT = 3 — gpu-kernel-mnist
kernel/gpu/operator_dispatch.c:147:     * gpu-kernel-mnist.c sets 3 for its HMMA WMMA shaders
kernel/include/operator_library.h:6: * launchers (today: scripts/gpu-kernel-mnist.c; future: the runtime
kernel/include/slm_ffi.h:1214: * scripts/gpu-kernel-mnist.c --preserve-for-kexec pre-kexec) and
kernel/include/slm_ffi.h:1287: * Requires a v6 channel handoff (`scripts/gpu-kernel-mnist.c`
kernel/src/lua_slm.c:681: * scripts/gpu-kernel-mnist.c --preserve-for-kexec).
kernel/src/shell_sys.c:7571:         * pre-uploaded by scripts/gpu-kernel-mnist.c) and read
kernel/src/slm_ffi.c:452: * scripts/gpu-kernel-mnist.c builds pre-kexec. On non-Jetson
kernel/tests/test_ga10b_mnist_pipeline.c:5: * Expected values are written out from scripts/gpu-kernel-mnist.c
kernel/tests/test_gpu.c:884:     * here. (Jetson-side coverage is in scripts/gpu-kernel-mnist
```

Excluded hits (file: matching lines):

- docs/ (P5): `docs/benchmarks.md` (1), `docs/deploy/jetson-helper-setup.md` (9), `docs/design/gpu-policy-models.md` (5)
- docs/archive/ (history, kept): `docs/archive/handoff/jetson-capstone-handoff.md` (1)
- this run (docs/archive/structural/sunset-3/): `docs/archive/structural/sunset-3/P4/refs.md` (29)

### `gpu-kernel-pipeline-test`

```
$ git grep -n -F -- 'gpu-kernel-pipeline-test'
```

Hits outside the excluded paths: none.

Excluded hits (file: matching lines):

- this run (docs/archive/structural/sunset-3/): `docs/archive/structural/sunset-3/P4/refs.md` (3)

### `gpu-kernel-sched-mlp`

```
$ git grep -n -F -- 'gpu-kernel-sched-mlp'
```

Hits outside the excluded paths (8):

```
kernel/gpu/nvidia/ga10b_cold_pipelines.c:6: * "sched.c:N" is scripts/gpu-kernel-sched-mlp.c, "evict.c:N" is
kernel/gpu/nvidia/ga10b_cold_pipelines.h:8: * staged the pipelines scripts/gpu-kernel-sched-mlp.c and
kernel/gpu/nvidia/ga10b_cold_pipelines.h:16: *   SCHED_MLP (kind 1), gpu-kernel-sched-mlp.c, 8 ops:
kernel/include/slm_ffi.h:1324: * the 8-op pipeline staged by `scripts/gpu-kernel-sched-mlp.c`
kernel/sched/ai/ai_inference.c:26: * `scripts/gpu-kernel-sched-mlp.c` pre-kexec). On any error the path
kernel/src/help.c:1191:        "(`scripts/gpu-kernel-sched-mlp.c` / `gpu-kernel-eviction-qnet.c`,\n"
kernel/tests/test_ga10b_cold_pipelines.c:6: * Expected values are written out from scripts/gpu-kernel-sched-mlp.c
kernel/tests/test_ga10b_cold_pipelines.c:143:    /* gpu-kernel-sched-mlp.c: GEMM 16x16 / ceil(N/16) x 1, Add+ReLU 32
```

Excluded hits (file: matching lines):

- docs/ (P5): `docs/demo-admin.md` (1), `docs/deploy/jetson-helper-setup.md` (6), `docs/deploy/jetson-uefi-direct.md` (1), `docs/design/gpu-policy-models.md` (3), `docs/shell.md` (1)
- this run (docs/archive/structural/sunset-3/): `docs/archive/structural/sunset-3/P4/refs.md` (18)

### `gpu-launch-common`

```
$ git grep -n -F -- 'gpu-launch-common'
```

Hits outside the excluded paths (23):

```
host-tools/gsp-harness/test_ga10b_bringup.c:2275: * (`gpu_submit_and_poll` in scripts/gpu-launch-common.c) call this
host-tools/gsp-harness/test_ga10b_bringup.c:3258: * call-site (scripts/gpu-launch-common.c) only runs on Jetson and
kernel/gpu/nvidia/ga10b_bringup.c:1438:     * via `gpu_read_fecs_inst_block_phys()` in gpu-launch-common.c;
kernel/gpu/nvidia/ga10b_chan.h:5: * Reproduces kernel-side what scripts/gpu-launch-common.c makes nvgpu
kernel/gpu/nvidia/ga10b_chan.h:179: * gpu-launch-common.c:300); context buffers go in the kernel range
kernel/gpu/nvidia/ga10b_channel_handoff.h:498:               "scripts/gpu-kernel-launch.c, scripts/gpu-launch-common.c) "
kernel/gpu/nvidia/ga10b_cold_pipelines.c:8: * scripts/gpu-launch-common.c.
kernel/gpu/nvidia/ga10b_cold_pipelines.h:80: * gpu-launch-common.c:542; gpu_launch_setup's ctx shader). */
kernel/gpu/nvidia/ga10b_cold_pipelines.h:87:/* GPU_LAUNCH_REGISTER_COUNT_V_DEFAULT (gpu-launch-common.h). */
kernel/gpu/nvidia/ga10b_handoff_reserve.c:396: * is either 0 (v6/v7 publish path in gpu-launch-common.c) or
kernel/gpu/nvidia/ga10b_mnist_pipeline.c:124:     * (gpu-launch-common.c:671 gpu_write_builtin_dims). */
kernel/gpu/nvidia/ga10b_mnist_pipeline.c:354:    /* MAP_BUFFER_EX without the CACHEABLE flag (gpu-launch-common.c:513):
kernel/gpu/nvidia/ga10b_mnist_pipeline.c:491:    /* QMD pool (gpu_alloc_qmd_pool, gpu-launch-common.c:1092): zeroed. */
kernel/gpu/nvidia/ga10b_mnist_pipeline.c:531:    /* gpu_write_handoff_v7 (gpu-launch-common.c:1196-1244). The v3
kernel/gpu/nvidia/ga10b_mnist_pipeline.h:55: * (gpu-launch-common.c:397 / :557), so instruction prefetch past the
kernel/gpu/nvidia/ga10b_mnist_pipeline.h:63:/* GPU_LAUNCH_REGISTER_COUNT_V_DEFAULT (gpu-launch-common.h:191). */
kernel/gpu/nvidia/ga10b_mnist_pipeline.h:234: * (gpu-launch-common.c:1196-1244). The semaphore stays the channel's
kernel/gpu/nvidia/ga10b_qmd.c:4: * Mirror of scripts/gpu-launch-common.c:gpu_populate_qmd_at, ported
kernel/gpu/nvidia/ga10b_qmd.h:7: * the Linux-side helper at scripts/gpu-launch-common.c — both produce
kernel/gpu/nvidia/ga10b_qmd.h:38: * Mirrored from scripts/gpu-launch-common.h:104-148 — same encoder,
kernel/gpu/oplib_dispatch.c:34: * scripts/gpu-launch-common.h:
kernel/src/slm_ffi.c:2062: *      zero" per gpu-launch-common.c).
kernel/tests/test_ga10b_mnist_pipeline.c:7: * gpu-launch-common.c (gpu_write_handoff_v7 :1155), independently of
```

Excluded hits (file: matching lines):

- docs/ (P5): `docs/deploy/jetson-helper-setup.md` (5)
- docs/archive/ (history, kept): `docs/archive/handoff/jetson-capstone-handoff.md` (1), `docs/archive/investigations/jetson-nvidia-support.md` (1), `docs/archive/plans/capstone-feature-status.md` (1), `docs/archive/plans/gpu-qmd-per-dispatch-plan.md` (7), `docs/archive/structural/parity-0.md` (2)
- this run (docs/archive/structural/sunset-3/): `docs/archive/structural/sunset-3/P4/refs.md` (28)

### `gpu-compute-smoke`

```
$ git grep -n -F -- 'gpu-compute-smoke'
```

Hits outside the excluded paths (1):

```
kernel/gpu/nvidia/ga10b_bringup.c:2922:     * blocker; subsequent investigation (Linux gpu-compute-smoke
```

Excluded hits (file: matching lines):

- docs/archive/ (history, kept): `docs/archive/handoff/jetson-capstone-handoff.md` (1), `docs/archive/plans/capstone-feature-status.md` (1)
- this run (docs/archive/structural/sunset-3/): `docs/archive/structural/sunset-3/P4/refs.md` (4)

### `jetson-channel-helper-rollback`

```
$ git grep -n -F -- 'jetson-channel-helper-rollback'
```

Hits outside the excluded paths: none.

Excluded hits (file: matching lines):

- docs/archive/ (history, kept): `docs/archive/structural/parity-0.md` (1)
- this run (docs/archive/structural/sunset-3/): `docs/archive/structural/sunset-3/P4/refs.md` (3)

### `arm-smmu-noshutdown`

```
$ git grep -n -F -- 'arm-smmu-noshutdown'
```

Hits outside the excluded paths: none.

Excluded hits (file: matching lines):

- docs/ (P5): `docs/deploy/jetson-kexec.md` (2), `docs/networking.md` (1)
- docs/archive/ (history, kept): `docs/archive/plans/jetson-usb-networking-plan.md` (9), `docs/archive/snapshots/open-issue-audit-2026-04-24.md` (1), `docs/archive/structural/parity-0.md` (1)
- this run (docs/archive/structural/sunset-3/): `docs/archive/structural/sunset-3/P4/refs.md` (5)

### `arm_smmu_noshutdown`

```
$ git grep -n -F -- 'arm_smmu_noshutdown'
```

Hits outside the excluded paths: none.

Excluded hits (file: matching lines):

- docs/ (P5): `docs/deploy/jetson-kexec.md` (4), `docs/jetson-camera-rtcpu-ivc-driver-notes.md` (1), `docs/lab-operations.md` (2)
- docs/archive/ (history, kept): `docs/archive/plans/jetson-usb-networking-plan.md` (2), `docs/archive/structural/parity-0.md` (1)
- this run (docs/archive/structural/sunset-3/): `docs/archive/structural/sunset-3/P4/refs.md` (6)

### `tegra-xusb-noshutdown`

```
$ git grep -n -F -- 'tegra-xusb-noshutdown'
```

Hits outside the excluded paths: none.

Excluded hits (file: matching lines):

- docs/archive/ (history, kept): `docs/archive/plans/jetson-usb-networking-plan.md` (2), `docs/archive/structural/parity-0.md` (1)
- this run (docs/archive/structural/sunset-3/): `docs/archive/structural/sunset-3/P4/refs.md` (3)

### `tegra_xusb_noshutdown`

```
$ git grep -n -F -- 'tegra_xusb_noshutdown'
```

Hits outside the excluded paths: none.

Excluded hits (file: matching lines):

- this run (docs/archive/structural/sunset-3/): `docs/archive/structural/sunset-3/P4/refs.md` (3)

### `slmos-pcie-keepalive`

```
$ git grep -n -F -- 'slmos-pcie-keepalive'
```

Hits outside the excluded paths: none.

Excluded hits (file: matching lines):

- docs/ (P5): `docs/jetson-pcie-investigation.md` (2)
- docs/archive/ (history, kept): `docs/archive/structural/parity-0.md` (1)
- this run (docs/archive/structural/sunset-3/): `docs/archive/structural/sunset-3/P4/refs.md` (4)

### `slmos_pcie_keepalive`

```
$ git grep -n -F -- 'slmos_pcie_keepalive'
```

Hits outside the excluded paths: none.

Excluded hits (file: matching lines):

- this run (docs/archive/structural/sunset-3/): `docs/archive/structural/sunset-3/P4/refs.md` (3)

### `smmu_probe`

```
$ git grep -n -F -- 'smmu_probe'
```

Hits outside the excluded paths: none.

Excluded hits (file: matching lines):

- this run (docs/archive/structural/sunset-3/): `docs/archive/structural/sunset-3/P4/refs.md` (4)

### `verify.sh`

```
$ git grep -n -F -- 'verify.sh'
```

Hits outside the excluded paths: none.

Excluded hits (file: matching lines):

- this run (docs/archive/structural/sunset-3/): `docs/archive/structural/sunset-3/P4/refs.md` (5)

### `pcie_clk_keepalive`

```
$ git grep -n -F -- 'pcie_clk_keepalive'
```

Hits outside the excluded paths: none.

Excluded hits (file: matching lines):

- docs/ (P5): `docs/jetson-pcie-investigation.md` (1)
- this run (docs/archive/structural/sunset-3/): `docs/archive/structural/sunset-3/P4/refs.md` (5)

### `nvgpu-patches`

```
$ git grep -n -F -- 'nvgpu-patches'
```

Hits outside the excluded paths (2):

```
kernel/gpu/nvidia/ga10b_channel_handoff.h:328:     * `tools/nvgpu-patches/0001-expose-gr-ctx-phys-via-debugfs.patch`)
kernel/gpu/nvidia/ga10b_handoff_reserve.c:49: * `tools/nvgpu-patches/0001-expose-gr-ctx-phys-via-debugfs.patch`.
```

Excluded hits (file: matching lines):

- docs/ (P5): `docs/deploy/jetson-helper-setup.md` (2), `docs/deploy/jetson-kexec.md` (1), `docs/deploy/jetson-uefi-direct.md` (1)
- docs/archive/ (history, kept): `docs/archive/structural/parity-0.md` (1)
- this run (docs/archive/structural/sunset-3/): `docs/archive/structural/sunset-3/P4/refs.md` (12)

### `0001-expose-gr-ctx-phys-via-debugfs`

```
$ git grep -n -F -- '0001-expose-gr-ctx-phys-via-debugfs'
```

Hits outside the excluded paths (2):

```
kernel/gpu/nvidia/ga10b_channel_handoff.h:328:     * `tools/nvgpu-patches/0001-expose-gr-ctx-phys-via-debugfs.patch`)
kernel/gpu/nvidia/ga10b_handoff_reserve.c:49: * `tools/nvgpu-patches/0001-expose-gr-ctx-phys-via-debugfs.patch`.
```

Excluded hits (file: matching lines):

- this run (docs/archive/structural/sunset-3/): `docs/archive/structural/sunset-3/P4/refs.md` (9)

### `expose-gr-ctx-phys`

```
$ git grep -n -F -- 'expose-gr-ctx-phys'
```

Hits outside the excluded paths (2):

```
kernel/gpu/nvidia/ga10b_channel_handoff.h:328:     * `tools/nvgpu-patches/0001-expose-gr-ctx-phys-via-debugfs.patch`)
kernel/gpu/nvidia/ga10b_handoff_reserve.c:49: * `tools/nvgpu-patches/0001-expose-gr-ctx-phys-via-debugfs.patch`.
```

Excluded hits (file: matching lines):

- this run (docs/archive/structural/sunset-3/): `docs/archive/structural/sunset-3/P4/refs.md` (12)

### `build-mnist-shaders`

```
$ git grep -n -F -- 'build-mnist-shaders'
```

Hits outside the excluded paths: none.

Excluded hits (file: matching lines):

- docs/ (P5): `docs/deploy/jetson-helper-setup.md` (4)
- this run (docs/archive/structural/sunset-3/): `docs/archive/structural/sunset-3/P4/refs.md` (7)

### `test-build-mnist-shaders`

```
$ git grep -n -F -- 'test-build-mnist-shaders'
```

Hits outside the excluded paths: none.

Excluded hits (file: matching lines):

- this run (docs/archive/structural/sunset-3/): `docs/archive/structural/sunset-3/P4/refs.md` (3)

### `mnist-shaders`

```
$ git grep -n -F -- 'mnist-shaders'
```

Hits outside the excluded paths: none.

Excluded hits (file: matching lines):

- docs/ (P5): `docs/deploy/jetson-helper-setup.md` (8)
- docs/archive/ (history, kept): `docs/archive/structural/parity-0.md` (1)
- this run (docs/archive/structural/sunset-3/): `docs/archive/structural/sunset-3/P4/refs.md` (11)

