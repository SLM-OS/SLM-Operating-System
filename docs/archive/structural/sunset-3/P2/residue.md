# P2 residue: kexec words left in kernel/, runtime/, host-tools/ (#1252)

> **Superseded.** This record describes the P2 head (`1ed399b7`), before
> the P3, P5 and integration commits changed kernel comments; its
> `file:line` keys and counts do not match the integrated tree. The
> record for the integrated tree is
> [`../residue-integrated.md`](../residue-integrated.md).

Scan (run from the worktree root at the P2 head):

```
grep -rniE 'kexec|inherit|handoff_v1|helper channel|slmos-kexec' kernel/ runtime/ host-tools/
```

451 hits, one row each below. Classes: **x86 harness** (the x86-64
kexec and bzImage builds, out of scope), **local handoff** (the
`ga10b_channel_handoff` records the cold path installs), **QEMU DIRECT**
(the non-UEFI arm kept for the QEMU tests), **comment history** (a comment that records the removed
path, or a measurement or root cause found on it), **other** (explained
per row: vendored libraries, priority inheritance and other generic uses
of "inherit", files owned by another builder).

Counts: QEMU DIRECT 13, comment history 211, other 175, x86 harness 52.

No hit is live kexec code on ARM64. The `PCIE_C8_REFUSED_KEXEC` and
`SLM_PROG_WHY_KEXEC` aliases are gone (round 2); the tests name
`PCIE_C8_REFUSED_NOT_UEFI` and `SLM_PROG_WHY_NOT_UEFI`.

## Kept: the QMD-pool placeholder in `slm_oplib_dispatch` (round 2, P2.1)

`kernel/gpu/oplib_dispatch.c:257-288` fills the per-op `qmd_gpu_va` /
`output_phys` fields of the one-element v7 op with the handoff's
`qmd_pool_gpu_va`, and refuses when that is 0. This is live on the
supported boot: after a UEFI-direct boot `oplib_cold_attach`
(`kernel/gpu/oplib_cold.c`, `attach_qmd_pool`) gives the cold channel's
channel-only handoff a QMD pool, so `qmd_pool_gpu_va` is non-zero and
the v7 loop (`ga10b_dispatch_v7_pipeline_inline`) uses the pool; the
per-op fields are filled for the pipeline builders but the loop does not
read them. The code stays; only its comment, which named the
"MNIST helper-published sentinels" of the kexec path, is reworded.

## Deleted in round 2

| what | where | why it could not run |
|---|---|---|
| host tests `test_launch_kernel_with_sema_pb_*` (4) and `test_pick_launch_payload_*` (4) | `host-tools/gsp-harness/test_ga10b_bringup.c` | they exercised only the builders below (commit 716f35a6) |
| `ga10b_build_launch_kernel_with_sema_pushbuffer`, `GA10B_LAUNCH_KERNEL_SEMA_PB_DWORDS`, `ga10b_pick_launch_payload` | `ga10b_bringup.c/.h`, `ga10b_channel_handoff.h` | only the v3/v4 single-shot launch called them |
| v3/v4 single-shot path and the `version < 3` check in `ga10b_bringup_launch_kernel` | `ga10b_bringup.c` | v3/v4 handoffs were published only by the Linux helpers before kexec; the cold path installs v2 and v7 handoffs, and only v7 launches |
| `nvgpu run` verb and `ga10b_bringup_run` (its only caller) | `shell_sys.c`, `ga10b_bringup.c/.h` | ran the single-shot launch above |
| `xhci_skip_next_port_reset`, `xhci_force_connected_disabled_reset`, `xhci_force_enabled_port_reset`, the branches they gated, and `xhci_try_power_cycle_port` (only the forced reset called it) | `xhci_device.c` | always false once the kexec reset hooks went; behaviour unchanged |
| non-UEFI refusal of `nvgpu cold`, the `!boot_source_is_uefi()` test in `slm_gpu_channel_recover`, the `c8` "direct (QEMU)" boot label | `shell_sys.c`, `slm_ffi.c` | Jetson-only code; a non-UEFI Jetson entry halts in `jetson_refuse_unsupported_entry()` before the shell |
| `JETSON_REBOOT_CHECKPOINT` | `main.c`, Makefile `TIDY_WIDE_CFLAGS` / `TIDY_WIDE_DEFINES` | a reboot-to-Linux probe for the kexec bring-up |
| `PCIE_C8_REFUSED_KEXEC`, `SLM_PROG_WHY_KEXEC` aliases | `pcie_c8_guard.h`, `slm_prog.h` | old names; the three tests now use the `*_NOT_UEFI` names |
| `oplib_pool_stage_to_gpu`'s ignored `inst_block_phys` parameter and its "not attached" branch; `stage [<inst_hex>]` usage | `oplib_pool.c/.h`, `shell_sys.c`, `test_oplib_pool.c` | the parameter located Linux's page tables on the kexec path; the only caller checks `oplib_cold_active()` first |

## Deleted in round 3

| what | where | why |
|---|---|---|
| `g_last_pipeline_op_ticks`, `g_last_pipeline_n_ops`, `ga10b_bringup_last_pipeline_op_ns`, `print_last_pipeline_ops` and its two call sites (`Last ops:` in `sched stats`, `Last pipeline ops:` in `eviction stats`) | `ga10b_bringup.c/.h`, `shell_sys.c` | the only writer was the v5/v6 pipeline loop removed in round 1, so the accessor always returned 0 and the lines never printed; no test referenced them |

## Kept: `BackendError::NoHandoff` (orchestrator's ruling)

`runtime/src/inference/gpu_slm.rs`. The variant now means "no GPU channel
is available to dispatch on", which is still a live condition (no cold
channel, or a non-Jetson build). Its name dates from the staged handoff
page of the removed kexec path; renaming it would only churn a public
error enum that every caller treats as "fall back to CPU". Its doc comment
says both things.

## Note: `ga10b_validate_handoff` accepts versions the tree no longer writes

`kernel/gpu/nvidia/ga10b_bringup.c`, `ga10b_validate_handoff` still accepts
handoff versions 2 to 9. The in-tree writers (`ga10b_chan.c` for v2,
`ga10b_mnist_pipeline.c` and `ga10b_cold_pipelines.c` for v7) write only
v2 (channel only) and v7 (pipelines),
and `ga10b_bringup_launch_kernel` launches only v7. The validator is kept
unchanged (parity-0 §6.1 keeps it); the v3-v6, v8 and v9 producers were the
Linux helpers of the removed kexec boot. Its comment says so.

## Helper/launcher sweep (round 4)

The residue grep cannot find comments that describe a deleted path
without a kexec word. Round 4 swept the GPU, operator-library, FFI,
PCIe, xHCI, BPMP and camera files for "helper", "launcher", "scanner",
"pre-kexec", "post-kexec", "inherit", "handoff v3-v6", "v5", "v6" and
"Linux left", read every hit, and reworded each one that described a
deleted path or a Linux-left state as present (the critic's eight
passages, the "v6 handoff" input-buffer docs, "no v5 handoff" in the
run-mnist message and the slm_gpu_run_mnist doc, the semaphore-page
offset rationale, the ops-array and pipeline-kind notes, the #832 and
W2 comments in slm_ffi.c, registry.rs's weights-pool notes). Accepted
and left: generic "helper" (helper functions), provenance notes in files
whose header records that the helpers were removed (`ga10b_chan.h`,
`ga10b_cold_pipelines.[ch]`, `ga10b_mnist_pipeline.[ch]`, `ga10b_qmd.[ch]`,
`oplib_gpu_as.h`, `oplib_pool.h`), and the `ga10b_channel_handoff.h`
field notes on what each version's producer wrote.

## Comment class review (round 3)

Every "comment history" row outside P3's test files and the vendored
libraries was read at this head. A comment that describes a kexec fact
now says where it was found ("on the former kexec boot", "removed with
Jetson kexec boot (#1252)") or was reworded to a fact true on the
UEFI-direct boot. Rows still in the class are history of that kind,
dated measurements, or `ga10b_channel_handoff.h` field notes about what
the Linux helpers wrote. P5's `help.c` strings and `kernel/CLAUDE.md`,
and P3's test comments, are not edited here.

## Deleted shell verb: `nvgpu oplib prep-rmsnorm`

Kexec-only. At 2d6d4d01 the verb refused on a local handoff
(`if (ga10b_bringup_handoff_is_local())`: "not on the SLM-OS-built channel
— use dispatch-rmsnorm") and otherwise mapped its buffers through
`ga10b_gmmu_alloc` into the channel a Linux helper built before kexec.
Every channel after a UEFI-direct boot is local, so it could never run on
a supported boot. It is deleted with its usage-string entry; help.c had
no entry for it. `dispatch-rmsnorm` is the cold-channel verb.

## Names of deleted Linux helpers still in kernel/, runtime/, host-tools/

Coordinator rule: no reference to a P4-deleted script may remain outside
docs/archive, and any that remains is listed here. Matches of NVIDIA's
`open-gpu-kernel-modules` repository name are not script references and
are omitted. 56 lines:

| file:line | text | why it stays |
|---|---|---|
| kernel/CLAUDE.md:258 | `on serial after a fresh slmos-kexec. Telnet "fixes" it because` | P5's (docs) |
| kernel/tests/test_eviction.c:1264 | `* handoff staged by scripts/gpu-kernel-eviction-qnet` | test or harness comment (P3's files) |
| kernel/tests/test_syscall.c:705 | `* which QEMU can't produce, so mmaptest after slmos-kexec on hardware` | test or harness comment (P3's files) |
| kernel/tests/test_gpu.c:850 | `* here. (Jetson-side coverage is in scripts/gpu-kernel-mnist` | test or harness comment (P3's files) |
| kernel/tests/test_ga10b_mnist_pipeline.c:5 | `* Expected values are written out from scripts/gpu-kernel-mnist.c` | test or harness comment (P3's files) |
| kernel/tests/test_ga10b_mnist_pipeline.c:7 | `* gpu-launch-common.c (gpu_write_handoff_v7 :1155), independently of` | test or harness comment (P3's files) |
| kernel/gpu/operator_dispatch.c:147 | `* gpu-kernel-mnist.c sets 3 for its HMMA WMMA shaders` | provenance citation of the deleted helper, marked "removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01" at the file or block head, or a historical struct-field note |
| kernel/gpu/nvidia/ga10b_mnist_pipeline.h:5 | `* Reproduces kernel-side what scripts/gpu-kernel-mnist.c (a Linux GPU` | provenance citation of the deleted helper, marked "removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01" at the file or block head, or a historical struct-field note |
| kernel/gpu/nvidia/ga10b_mnist_pipeline.h:50 | `/* ---- Fixed shape (gpu-kernel-mnist.c) ---- */` | provenance citation of the deleted helper, marked "removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01" at the file or block head, or a historical struct-field note |
| kernel/gpu/nvidia/ga10b_mnist_pipeline.h:56 | `* (gpu-launch-common.c:397 / :557), so instruction prefetch past the` | provenance citation of the deleted helper, marked "removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01" at the file or block head, or a historical struct-field note |
| kernel/gpu/nvidia/ga10b_mnist_pipeline.h:61 | `/* --qmd-pool-slots default (gpu-kernel-mnist.c:180) x 256 B. */` | provenance citation of the deleted helper, marked "removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01" at the file or block head, or a historical struct-field note |
| kernel/gpu/nvidia/ga10b_mnist_pipeline.h:64 | `/* GPU_LAUNCH_REGISTER_COUNT_V_DEFAULT (gpu-launch-common.h:191). */` | provenance citation of the deleted helper, marked "removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01" at the file or block head, or a historical struct-field note |
| kernel/gpu/nvidia/ga10b_mnist_pipeline.h:91 | `uint32_t buf_bytes;          /* allocation, gpu-kernel-mnist.c:298-303 */` | provenance citation of the deleted helper, marked "removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01" at the file or block head, or a historical struct-field note |
| kernel/gpu/nvidia/ga10b_mnist_pipeline.h:116 | `* this cell, as the helper's does (gpu-kernel-mnist.c:898). */` | provenance citation of the deleted helper, marked "removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01" at the file or block head, or a historical struct-field note |
| kernel/gpu/nvidia/ga10b_mnist_pipeline.h:122 | `* handoff's expected_payload (gpu-kernel-mnist.c:973). */` | provenance citation of the deleted helper, marked "removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01" at the file or block head, or a historical struct-field note |
| kernel/gpu/nvidia/ga10b_mnist_pipeline.h:125 | `/* Round up to 4 KB; 0 becomes one page (gpu-kernel-mnist.c:78). */` | provenance citation of the deleted helper, marked "removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01" at the file or block head, or a historical struct-field note |
| kernel/gpu/nvidia/ga10b_mnist_pipeline.h:235 | `* (gpu-launch-common.c:1196-1244). The semaphore stays the channel's` | provenance citation of the deleted helper, marked "removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01" at the file or block head, or a historical struct-field note |
| kernel/gpu/nvidia/ga10b_mnist_pipeline.c:5 | `* Line references are to scripts/gpu-kernel-mnist.c unless another file` | provenance citation of the deleted helper, marked "removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01" at the file or block head, or a historical struct-field note |
| kernel/gpu/nvidia/ga10b_mnist_pipeline.c:124 | `* (gpu-launch-common.c:671 gpu_write_builtin_dims). */` | provenance citation of the deleted helper, marked "removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01" at the file or block head, or a historical struct-field note |
| kernel/gpu/nvidia/ga10b_mnist_pipeline.c:354 | `/* MAP_BUFFER_EX without the CACHEABLE flag (gpu-launch-common.c:513):` | provenance citation of the deleted helper, marked "removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01" at the file or block head, or a historical struct-field note |
| kernel/gpu/nvidia/ga10b_mnist_pipeline.c:491 | `/* QMD pool (gpu_alloc_qmd_pool, gpu-launch-common.c:1092): zeroed. */` | provenance citation of the deleted helper, marked "removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01" at the file or block head, or a historical struct-field note |
| kernel/gpu/nvidia/ga10b_mnist_pipeline.c:531 | `/* gpu_write_handoff_v7 (gpu-launch-common.c:1196-1244). The v3` | provenance citation of the deleted helper, marked "removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01" at the file or block head, or a historical struct-field note |
| kernel/gpu/nvidia/ga10b_channel_handoff.h:127 | `* (scripts/gpu-kernel-launch.c, removed, #1252) for a single-shot` | provenance citation of the deleted helper, marked "removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01" at the file or block head, or a historical struct-field note |
| kernel/gpu/nvidia/ga10b_channel_handoff.h:225 | `* Zero on v2..v7. Populated by gpu-channel-helper` | provenance citation of the deleted helper, marked "removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01" at the file or block head, or a historical struct-field note |
| kernel/gpu/nvidia/ga10b_channel_handoff.h:319 | `* tools/nvgpu-patches/0001-expose-gr-ctx-phys-via-debugfs.patch)` | provenance citation of the deleted helper, marked "removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01" at the file or block head, or a historical struct-field note |
| kernel/gpu/oplib_dispatch.c:34 | `* scripts/gpu-launch-common.h (a Linux GPU helper, removed with Jetson` | provenance citation of the deleted helper, marked "removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01" at the file or block head, or a historical struct-field note |
| kernel/gpu/nvidia/ga10b_bringup.c:1384 | `/* Matches the removed Linux helper scripts/gpu-kernel-launch.c's dispatch` | provenance citation of the deleted helper, marked "removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01" at the file or block head, or a historical struct-field note |
| kernel/gpu/nvidia/ga10b_bringup.c:2200 | `* blocker; subsequent investigation (Linux gpu-compute-smoke` | provenance citation of the deleted helper, marked "removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01" at the file or block head, or a historical struct-field note |
| kernel/gpu/nvidia/ga10b_qmd.h:7 | `* the Linux-side helper at scripts/gpu-launch-common.c — both produce` | provenance citation of the deleted helper, marked "removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01" at the file or block head, or a historical struct-field note |
| kernel/gpu/nvidia/ga10b_qmd.h:39 | `* Mirrored from scripts/gpu-launch-common.h:104-148 — same encoder,` | provenance citation of the deleted helper, marked "removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01" at the file or block head, or a historical struct-field note |
| kernel/gpu/nvidia/ga10b_qmd.h:228 | `* SHARED_MEMORY_SIZE = 2048 and BARRIER_COUNT = 3 — gpu-kernel-mnist` | provenance citation of the deleted helper, marked "removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01" at the file or block head, or a historical struct-field note |
| kernel/gpu/nvidia/ga10b_qmd.c:4 | `* Mirror of scripts/gpu-launch-common.c:gpu_populate_qmd_at (a Linux` | provenance citation of the deleted helper, marked "removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01" at the file or block head, or a historical struct-field note |
| kernel/gpu/nvidia/ga10b_qmd.c:231 | `* its per-op QMD bytes (gpu-kernel-mnist.c sets BARRIER_COUNT=3` | provenance citation of the deleted helper, marked "removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01" at the file or block head, or a historical struct-field note |
| kernel/src/shell_sys.c:5281 | `shell_puts("xhci: not live (clocks gated? check slmos-kexec)\r\n");` | cmd_xhci string, reworded on P5's branch |
| kernel/tests/test_ga10b_cold_pipelines.c:6 | `* Expected values are written out from scripts/gpu-kernel-sched-mlp.c` | test or harness comment (P3's files) |
| kernel/tests/test_ga10b_cold_pipelines.c:7 | `* and scripts/gpu-kernel-eviction-qnet.c (buffer sizes, cbuf layouts,` | test or harness comment (P3's files) |
| kernel/tests/test_ga10b_cold_pipelines.c:143 | `/* gpu-kernel-sched-mlp.c: GEMM 16x16 / ceil(N/16) x 1, Add+ReLU 32` | test or harness comment (P3's files) |
| kernel/tests/test_ga10b_cold_pipelines.c:167 | `/* gpu-kernel-eviction-qnet.c at --batch 64: GEMM grid ceil(N/16) x 4,` | test or harness comment (P3's files) |
| kernel/gpu/nvidia/ga10b_cold_pipelines.h:9 | `* scripts/gpu-kernel-sched-mlp.c and scripts/gpu-kernel-eviction-qnet.c` | provenance citation of the deleted helper, marked "removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01" at the file or block head, or a historical struct-field note |
| kernel/gpu/nvidia/ga10b_cold_pipelines.h:16 | `*   SCHED_MLP (kind 1), gpu-kernel-sched-mlp.c, 8 ops:` | provenance citation of the deleted helper, marked "removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01" at the file or block head, or a historical struct-field note |
| kernel/gpu/nvidia/ga10b_cold_pipelines.h:22 | `*   EVICTION_QNET (kind 2), gpu-kernel-eviction-qnet.c, 9 ops over a` | provenance citation of the deleted helper, marked "removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01" at the file or block head, or a historical struct-field note |
| kernel/gpu/nvidia/ga10b_cold_pipelines.h:79 | `* gpu-launch-common.c:542; gpu_launch_setup's ctx shader). */` | provenance citation of the deleted helper, marked "removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01" at the file or block head, or a historical struct-field note |
| kernel/gpu/nvidia/ga10b_cold_pipelines.h:82 | `/* QMD pool: the cold MNIST pipeline's size (gpu-kernel-mnist.c` | provenance citation of the deleted helper, marked "removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01" at the file or block head, or a historical struct-field note |
| kernel/gpu/nvidia/ga10b_cold_pipelines.h:86 | `/* GPU_LAUNCH_REGISTER_COUNT_V_DEFAULT (gpu-launch-common.h). */` | provenance citation of the deleted helper, marked "removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01" at the file or block head, or a historical struct-field note |
| kernel/gpu/nvidia/ga10b_chan.h:5 | `* Reproduces kernel-side what scripts/gpu-launch-common.c (a Linux GPU` | provenance citation of the deleted helper, marked "removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01" at the file or block head, or a historical struct-field note |
| kernel/gpu/nvidia/ga10b_chan.h:180 | `* gpu-launch-common.c:300); context buffers go in the kernel range` | provenance citation of the deleted helper, marked "removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01" at the file or block head, or a historical struct-field note |
| kernel/gpu/nvidia/ga10b_cold_pipelines.c:6 | `* "sched.c:N" is scripts/gpu-kernel-sched-mlp.c, "evict.c:N" is` | provenance citation of the deleted helper, marked "removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01" at the file or block head, or a historical struct-field note |
| kernel/gpu/nvidia/ga10b_cold_pipelines.c:7 | `* scripts/gpu-kernel-eviction-qnet.c, "common.c:N" is` | provenance citation of the deleted helper, marked "removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01" at the file or block head, or a historical struct-field note |
| kernel/gpu/nvidia/ga10b_cold_pipelines.c:8 | `* scripts/gpu-launch-common.c: the Linux GPU helpers, removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01.` | provenance citation of the deleted helper, marked "removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01" at the file or block head, or a historical struct-field note |
| kernel/src/help.c:1191 | `"(scripts/gpu-kernel-sched-mlp.c / gpu-kernel-eviction-qnet.c,\n"` | user-facing help text, P5's |
| kernel/src/help.c:1253 | `"     Task 2 sensor driver, or held across kexec by slmos-kexec).\n"` | user-facing help text, P5's |
| kernel/src/help.c:1354 | `"GPU runtime-suspend (slmos-kexec helper) is required for the\n"` | user-facing help text, P5's |
| host-tools/gsp-harness/test_ga10b_bringup.c:1954 | `* (gpu_submit_and_poll in scripts/gpu-launch-common.c) call this` | test or harness comment (P3's files) |
| host-tools/gsp-harness/test_ga10b_bringup.c:2120 | `* call-site (scripts/gpu-launch-common.c) only runs on Jetson and` | test or harness comment (P3's files) |
| host-tools/gsp-harness/test_ga10b_bringup.c:2363 | `* (observed empirically — gpu-kernel-mnist.c §"BARRIER_COUNT=3` | test or harness comment (P3's files) |
| host-tools/gsp-harness/README.md:108 | `# handoff block written by scripts/gpu-channel-helper.c, including` | test or harness comment (P3's files) |

## Every hit

| file:line | text | class | justification |
|---|---|---|---|
| kernel/kernel.ld:93 | `* orphan, ld put it after __data_end: the former kexec boot loaded` | comment history | marks the removed kexec path as history (#1252) |
| kernel/kernel.ld:119 | `* once just symbols outside any section, and the former kexec boot's` | comment history | marks the removed kexec path as history (#1252) |
| kernel/kernel-x86_64-kexec.ld:2 | `* kernel-x86_64-kexec.ld — SLM-OS x86-64 linker script, kexec variant.` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/kernel-x86_64-kexec.ld:7 | `* a kexec target — kexec-tools refuses to stage an ELF whose load` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/kernel-x86_64-kexec.ld:12 | `* KEXEC_BUILD=1 is passed to CMake.` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/kernel-x86_64-kexec.ld:24 | `/* Kernel loads at 512 MB (kexec destination well above running Linux). */` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/kernel-x86_64-bzimage.ld:4 | `* Same memory layout as kernel-x86_64-kexec.ld (load at 0x20000000 —` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/kernel-x86_64-bzimage.ld:5 | `* clear of the running Ubuntu kernel at kexec time) but places a` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/kernel-x86_64-bzimage.ld:7 | `* base. kexec-tools' bzImage64 loader jumps to load_addr + 0x200` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/kernel-x86_64-bzimage.ld:13 | `* implication, KEXEC_BUILD=1 or compatible load address). Neither the` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/kernel-x86_64-bzimage.ld:14 | `* bare-metal UEFI path (kernel-x86_64.ld) nor the Multiboot2 kexec` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/kernel-x86_64-bzimage.ld:15 | `* path (kernel-x86_64-kexec.ld) is affected.` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/kernel-x86_64-bzimage.ld:22 | `/* Same as kexec: load high to clear running-Linux memory. */` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/kernel-x86_64-bzimage.ld:29 | `/* Multiboot header — unused by kexec (it reads the bzImage` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/kernel-x86_64-bzimage.ld:50 | `* the kexec / bare-metal builds. */` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/kernel-x86_64-bzimage.ld:102 | `* the first 0x200 bytes of the image, because kexec-tools'` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/CLAUDE.md:151 | `**Context-switch cost ledger:** a change to kernel/sched/, the context switch or the task lifecycle adds a row to docs/perf/context-switch.md (bench con...` | other | kernel/CLAUDE.md is P5's (docs) |
| kernel/CLAUDE.md:258 | `on serial after a fresh slmos-kexec. Telnet "fixes" it because` | other | kernel/CLAUDE.md is P5's (docs) |
| kernel/CLAUDE.md:304 | `NS-EL2 via VBAR_EL2 after kexec. **Default Jetson build now` | other | kernel/CLAUDE.md is P5's (docs) |
| kernel/CLAUDE.md:492 | `## x86-64 LAPIC post-kexec gotcha (April 2026)` | other | kernel/CLAUDE.md is P5's (docs) |
| kernel/CLAUDE.md:501 | `- **Kexec from Linux with x2APIC enabled:** Linux's` | other | kernel/CLAUDE.md is P5's (docs) |
| kernel/CLAUDE.md:520 | `PCH on recent Intel boards disables PIT channel 2 post-kexec and` | other | kernel/CLAUDE.md is P5's (docs) |
| kernel/CLAUDE.md:570 | `and SLM-OS post-kexec. That conclusion was based on **reading the` | other | kernel/CLAUDE.md is P5's (docs) |
| kernel/CLAUDE.md:610 | `the next post-kexec attempt — CPUCTL drops from 0x20 to 0x00. The` | other | kernel/CLAUDE.md is P5's (docs) |
| kernel/CLAUDE.md:822 | `the halt persists with it fixed (3 of 20 kexec suite boots). The head byte` | other | kernel/CLAUDE.md is P5's (docs) |
| kernel/CLAUDE.md:831 | `tick. **#1207 on Jetson kexec, cause and fix.** What the rows show (all` | other | kernel/CLAUDE.md is P5's (docs) |
| kernel/CLAUDE.md:832 | `on jetson-nano-2): 3 of 16 baseline kexec suite boots ended with a count` | other | kernel/CLAUDE.md is P5's (docs) |
| kernel/CLAUDE.md:837 | `first MNIST call, where the inherit runs ga10b_l2_evict_sysmem(). With` | other | kernel/CLAUDE.md is P5's (docs) |
| kernel/CLAUDE.md:839 | `seen in 6 of 6 kexec boots (diagnostic E3) nor in 27 of 27 kexec suite` | other | kernel/CLAUDE.md is P5's (docs) |
| kernel/CLAUDE.md:841 | `(halts with it off) and the inherited channel VMs (no mapping of the` | other | kernel/CLAUDE.md is P5's (docs) |
| kernel/CLAUDE.md:845 | `freed before the kexec, and that flush wrote them back over pages the PMM` | other | kernel/CLAUDE.md is P5's (docs) |
| kernel/CLAUDE.md:846 | `owned by then. ga10b_kexec_l2_flush_early() (ga10b_handoff_reserve.c)` | other | kernel/CLAUDE.md is P5's (docs) |
| kernel/CLAUDE.md:848 | `ga10b_kexec_handoff_register_reserves() and pmm_init; if it skips and` | other | kernel/CLAUDE.md is P5's (docs) |
| kernel/CLAUDE.md:849 | `the inherit later finds a live context, ga10b_bringup_inherit prints a` | other | kernel/CLAUDE.md is P5's (docs) |
| kernel/CLAUDE.md:892 | `covers the blob itself, and kexec-tools places it in the first free` | other | kernel/CLAUDE.md is P5's (docs) |
| kernel/CLAUDE.md:926 | `- Coalescing enables larger allocations (run with the order-0 list drained; a Jetson kexec boot has ~100 free single pages, which made the undrained proofs f...` | other | kernel/CLAUDE.md is P5's (docs) |
| kernel/net/lwip_slm.c:1935 | `* 40.8 Mbit/s (UEFI) / 292 (kexec), board->host 3.6 / 4.0, with 700-6500` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/net/sys_arch.c:111 | `* lwIP entrypoints (cmd_ping, cmd_telnetd, cmd_net) inherit the` | other | generic use of "inherit" (priority inheritance, firmware or register-layout inheritance), not the kexec path |
| kernel/ai_accel/hailo/hailo_control.c:113 | `* mutex's wait queue and get priority inheritance for free.` | other | generic use of "inherit" (priority inheritance, firmware or register-layout inheritance), not the kexec path |
| kernel/ai_accel/hailo/hailo_control.c:999 | `* RPC callers FIFO; priority inheritance is automatic.` | other | generic use of "inherit" (priority inheritance, firmware or register-layout inheritance), not the kexec path |
| kernel/sched/smp.c:708 | `* kexec entry, #1252, the cores Linux offlined sat at the 115.2 MHz` | comment history | marks the removed kexec path as history (#1252) |
| kernel/sched/preempt.c:170 | `* delivered in that window (found on the former Jetson kexec boot` | comment history | marks the removed kexec path as history (#1252) |
| kernel/sched/preempt.c:181 | `* enabled across the former kexec boot; Pi 5 boots via VC firmware` | comment history | marks the removed kexec path as history (#1252) |
| kernel/sched/sched.c:769 | `* a fresh boot (found on the former Jetson kexec boot). Telnet` | comment history | marks the removed kexec path as history (#1252) |
| kernel/sched/sched.c:889 | `* placement after the inheritance ends. A floor at or below the task's` | other | priority inheritance (pi_mutex, #1103) or generic "inherit"; unrelated to kexec |
| kernel/sched/sched.c:915 | `* inherited through a pi_mutex (#1103).` | other | priority inheritance (pi_mutex, #1103) or generic "inherit"; unrelated to kexec |
| kernel/sched/sched.c:928 | `* inherited through a pi_mutex is a floor on the result (#1103).` | other | priority inheritance (pi_mutex, #1103) or generic "inherit"; unrelated to kexec |
| kernel/sched/sched.c:939 | `/* No deadline: the base priority, or the inherited floor if higher */` | other | priority inheritance (pi_mutex, #1103) or generic "inherit"; unrelated to kexec |
| kernel/lib/lwip/test/unit/api/test_sockets.c:331 | `/* set s2 to non-blocking, not inherited from listener */` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/lwip/CHANGELOG:564 | `* snmp_structs.h, mib_structs.c, mib2.c: snmp: fixed ugly inheritance` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/kernel-jetson.ld:80 | `* orphan, ld put it after __data_end: the former kexec boot loaded` | comment history | marks the removed kexec path as history (#1252) |
| kernel/kernel-jetson.ld:106 | `* once just symbols outside any section, and the former kexec boot's` | comment history | marks the removed kexec path as history (#1252) |
| kernel/sched/ai/ai_inference.c:286 | `* in all; measured on the former kexec boot), then g_sched_bringup` | comment history | marks the removed kexec path as history (#1252) |
| kernel/lib/lua/doc/manual.css:2 | `font-family: inherit ;` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/lua/doc/manual.css:3 | `font-size: inherit ;` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/lua/doc/manual.css:13 | `font-family: inherit ;` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/lua/doc/lua.css:157 | `background-color: inherit ;` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/lwip/src/core/tcp_in.c:703 | `/* inherit socket options */` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/lwip/src/core/tcp_in.c:704 | `npcb->so_options = pcb->so_options & SOF_INHERITED;` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/lwip/doc/doxygen/lwip.Doxyfile:140 | `# If the INLINE_INHERITED_MEMB tag is set to YES, doxygen will show all` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/lwip/doc/doxygen/lwip.Doxyfile:141 | `# inherited members of a class in the documentation of that class as if those` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/lwip/doc/doxygen/lwip.Doxyfile:146 | `INLINE_INHERITED_MEMB  = NO` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/lwip/doc/doxygen/lwip.Doxyfile:212 | `# If the INHERIT_DOCS tag is set to YES then an undocumented member inherits the` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/lwip/doc/doxygen/lwip.Doxyfile:216 | `INHERIT_DOCS           = YES` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/lwip/doc/doxygen/lwip.Doxyfile:327 | `# versus func(std::string) {}). This also make the inheritance and collaboration` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/lwip/doc/doxygen/lwip.Doxyfile:342 | `# of private inheritance when no explicit protection keyword is present.` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/lwip/doc/doxygen/lwip.Doxyfile:2188 | `# the class index. If set to NO, only the inherited external classes will be` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/lwip/doc/doxygen/lwip.Doxyfile:2228 | `# If set to YES the inheritance and collaboration graphs will hide inheritance` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/lwip/doc/doxygen/lwip.Doxyfile:2278 | `# each documented class showing the direct and indirect inheritance relations.` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/lwip/doc/doxygen/lwip.Doxyfile:2287 | `# dependencies (inheritance, containment, and class references variables) of the` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/lwip/doc/doxygen/lwip.Doxyfile:2301 | `# If the UML_LOOK tag is set to YES, doxygen will generate inheritance and` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/lwip/doc/doxygen/lwip.Doxyfile:2322 | `# If the TEMPLATE_RELATIONS tag is set to YES then the inheritance and` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/lwip/src/include/lwip/apps/snmp_core.h:228 | `/** inherited "base class" members */` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/lwip/src/include/lwip/apps/snmp_core.h:245 | `/** inherited "base class" members */` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/lwip/doc/doxygen/lwip.Doxyfile.cmake.in:140 | `# If the INLINE_INHERITED_MEMB tag is set to YES, doxygen will show all` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/lwip/doc/doxygen/lwip.Doxyfile.cmake.in:141 | `# inherited members of a class in the documentation of that class as if those` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/lwip/doc/doxygen/lwip.Doxyfile.cmake.in:146 | `INLINE_INHERITED_MEMB  = NO` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/lwip/doc/doxygen/lwip.Doxyfile.cmake.in:212 | `# If the INHERIT_DOCS tag is set to YES then an undocumented member inherits the` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/lwip/doc/doxygen/lwip.Doxyfile.cmake.in:216 | `INHERIT_DOCS           = YES` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/lwip/doc/doxygen/lwip.Doxyfile.cmake.in:327 | `# versus func(std::string) {}). This also make the inheritance and collaboration` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/lwip/doc/doxygen/lwip.Doxyfile.cmake.in:342 | `# of private inheritance when no explicit protection keyword is present.` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/lwip/doc/doxygen/lwip.Doxyfile.cmake.in:2188 | `# the class index. If set to NO, only the inherited external classes will be` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/lwip/doc/doxygen/lwip.Doxyfile.cmake.in:2228 | `# If set to YES the inheritance and collaboration graphs will hide inheritance` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/lwip/doc/doxygen/lwip.Doxyfile.cmake.in:2278 | `# each documented class showing the direct and indirect inheritance relations.` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/lwip/doc/doxygen/lwip.Doxyfile.cmake.in:2287 | `# dependencies (inheritance, containment, and class references variables) of the` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/lwip/doc/doxygen/lwip.Doxyfile.cmake.in:2301 | `# If the UML_LOOK tag is set to YES, doxygen will generate inheritance and` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/lwip/doc/doxygen/lwip.Doxyfile.cmake.in:2322 | `# If the TEMPLATE_RELATIONS tag is set to YES then the inheritance and` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/lwip/src/include/lwip/ip.h:114 | `/* These flags are inherited (e.g. from a listen-pcb to a connection-pcb): */` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/lwip/src/include/lwip/ip.h:115 | `#define SOF_INHERITED   (SOF_REUSEADDR\|SOF_KEEPALIVE)` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/lwip/src/include/lwip/apps/snmp_table.h:61 | `/** inherited "base class" members */` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/lwip/src/include/lwip/apps/snmp_table.h:107 | `/* inherited "base class" members */` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/wolfcrypt/include/wolfssl/ssl.h:635 | `unsigned int   inherit_flags;` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/wolfcrypt/include/wolfssl/ssl.h:2173 | `WOLFSSL_API int wolfSSL_X509_VERIFY_PARAM_inherit(WOLFSSL_X509_VERIFY_PARAM *to,` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/include/oplib_weights_pool.h:19 | `* a v8 channel handoff before kexec, staged through a Copy Engine` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/include/oplib_weights_pool.h:20 | `* bounce; that path was removed with Jetson kexec boot.` | comment history | marks the removed kexec path as history (#1252) |
| kernel/tests/test_x86_boot.c:1060 | `* Before the fix, a new task inherited preempt_disabled=1 from the` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/tests/test_x86_boot.c:2087 | `* LAPIC x2APIC-inheritance + CPUID-based calibration tests` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/tests/test_x86_boot.c:2089 | `* Regression tests for the kexec post-handoff fixes:` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/tests/test_x86_boot.c:2092 | `*     state (fresh boot in xAPIC, kexec-inherited x2APIC, or fully` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/tests/test_x86_boot.c:2096 | `*     post-kexec can't hang the boot.` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/tests/test_x86_boot.c:2334 | `* after a synthetic x2APIC enable, exercising the kexec-recovery` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/tests/test_x86_boot.c:2354 | `* happen in real kexec. The idempotency case is the meaningful` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/tests/test_x86_boot.c:2403 | `* the exact "ID=255, version=0xff" symptom Linux's kexec-shutdown` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/tests/test_x86_boot.c:3108 | `* PR #268's post-kexec hardware experiment when gpu init returned` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/tests/test_x86_boot.c:3126 | `* shell has no way to drive gpu init and the kexec experiment` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/tests/test_x86_boot.c:3964 | `/* kexec x2APIC / CPUID calibration regression tests (PR #268) */` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/lib/wolfssh/src/internal.c:4288 | `* This function also works as MSGID_KEXECDH_INIT (30). That message` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/wolfssh/src/internal.c:11286 | `* It is also the funciton used for MSGID_KEXECDH_REPLY. The parameters` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/wolfssh/src/internal.c:11289 | `* MSGID_KEXECDH_REPLY has K_S, the server'e ephemeral public key (Q_S),` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/wolfssh/src/internal.c:11291 | `* H is calculated the same for KEXDH and KEXECDH, and has some exceptions` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/wolfssh/src/internal.c:11955 | `msgId = MSGID_KEXECDH_INIT;` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/wolfssh/src/internal.c:11961 | `msgId = MSGID_KEXECDH_INIT;` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/wolfssh/src/internal.c:11967 | `msgId = MSGID_KEXECDH_INIT;` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/wolfssh/src/internal.c:11973 | `msgId = MSGID_KEXECDH_INIT;` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/lwip/src/include/lwip/apps/snmp_threadsync.h:87 | `/* inherited "base class" members */` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/tests/test_syscall.c:704 | `* The #1079 failure came from state a kexec from Linux leaves on Jetson,` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_syscall.c:705 | `* which QEMU can't produce, so mmaptest after slmos-kexec on hardware` | comment history | test-file comment (P3's) naming the deleted helper as past context |
| kernel/tests/test_pmm.c:245 | `* kexec boot has about a hundred such pages, left by the carve-outs for` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_pmm.c:246 | `* the GPU state it inherits, so both proofs failed on every Jetson kexec` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_pmm.c:405 | `* The state the two tests above meet after a Jetson kexec boot (#1109,` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_pmm.c:435 | `* list (the Jetson kexec state; regression test for the #1109 failures` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_pmm.c:1322 | `* init that no free block overlaps it. On Jetson kexec the loader puts the` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_pmm.c:1356 | `/* The kexec layout of #1244: blob starts below the (64 KB aligned) end of` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_pmm.c:1395 | `* kexec, Pi 5). */` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_pmm.c:1561 | `* production caller is ga10b_kexec_handoff_register_reserves in` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_pmm.c:1640 | `/* Clean up so a later test doesn't inherit a full table — defensive` | other | generic use of "inherit" (priority inheritance, firmware or register-layout inheritance), not the kexec path |
| kernel/tests/test_xhci_tegra.c:138 | `* silently mask itself until a future kexec variant exposed it.` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/lib/lwip/src/include/lwip/apps/snmp_scalar.h:53 | `/** inherited "base class" members */` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/lwip/src/include/lwip/apps/snmp_scalar.h:89 | `/** inherited "base class" members */` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/wolfssh/VENDOR.md:51 | `wolfcrypt/ directory (wolfSSH inherits the same user_settings` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/tests/test_net.c:2581 | `* netif and reset state. A wedge required a full kexec.` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/usb/class/cdc_ecm.c:790 | `* kexec boot, #309) gets` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/lib/wolfcrypt/include/wolfssl/quic.h:86 | `* SSL instances derived from it will inherit this. Provides all callbacks` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/gpu/nvidia/ga10b_bringup.h:411 | `* Jetson kexec boot, #1252). */` | comment history | marks the removed kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_bringup.h:482 | `* (The offset was chosen when the former kexec boot's Linux launcher` | comment history | marks the removed kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_bringup.h:527 | `* handoffs a Linux helper wrote went with Jetson kexec boot, #1252.) */` | comment history | marks the removed kexec path as history (#1252) |
| kernel/drivers/sdhci.c:1125 | `* sdhci driver inherits a powered card. For SLM-OS bare-metal handoff` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/arch/x86_64/bzimage_entry.S:6 | `* at phys KERNEL_PHYS + 0x200 = 0x20000200 — kexec-tools'` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/arch/x86_64/bzimage_entry.S:12 | `*   CS     : 0x10 — flat 4 GB exec/read, L=1 (kexec boot GDT)` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/arch/x86_64/bzimage_entry.S:13 | `*   DS/ES/SS: 0x18 — flat 4 GB r/w (kexec boot GDT)` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/arch/x86_64/bzimage_entry.S:19 | `* uses trampoline32.S to transition to long mode), kexec hands us a` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/arch/x86_64/bzimage_entry.S:33 | `* entry64 keeps the kexec and GRUB paths converged at the earliest` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/arch/x86_64/bzimage_entry.S:77 | `/* Clear multiboot_ptr — no Multiboot info in kexec handoff. */` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/arch/arm64/rng.c:10 | `* QEMU TCG does not implement FEAT_RNG either; QEMU KVM inherits the` | other | generic use of "inherit" (priority inheritance, firmware or register-layout inheritance), not the kexec path |
| kernel/drivers/camrtc/camrtc.c:274 | `* Found on the former kexec boot (#438; removed, #1252): Linux's` | comment history | marks the removed kexec path as history (#1252) |
| kernel/lib/wolfssh/include/wolfssh/internal.h:1108 | `MSGID_KEXECDH_INIT = 30,` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/wolfssh/include/wolfssh/internal.h:1114 | `MSGID_KEXECDH_REPLY = 31,` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/usb/core/usb_core.c:893 | `* on the former Jetson kexec path, #1252). Mirror Linux's more` | comment history | marks the removed kexec path as history (#1252) |
| kernel/src/slm_ffi.c:697 | `*   ~300 ms one-time on first call (measured on the old kexec` | comment history | marks the removed kexec path as history (#1252) |
| kernel/src/slm_ffi.c:698 | `*           inherit path: inherit + channel scan + uart_printf).` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/src/slm_ffi.c:797 | `* inherited from Linux (where #644's L2 evict also went); it was` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/src/slm_ffi.c:1010 | `* inherited from Linux; kept on the cold channel (#1252, D1). Cost:` | comment history | marks the removed kexec path as history (#1252) |
| kernel/src/slm_ffi.c:1987 | `* kexec handoff was the other source; it went with Jetson kexec boot,` | comment history | marks the removed kexec path as history (#1252) |
| kernel/drivers/uart_tegra.c:110 | `* The firmware that ran before SLM-OS (UEFI; on the removed kexec` | comment history | marks the removed kexec path as history (#1252) |
| kernel/drivers/uart_tegra.c:193 | `* removed kexec entry, #1252).` | comment history | marks the removed kexec path as history (#1252) |
| kernel/drivers/uart_tegra.c:294 | `* returned stale data (measured on the removed kexec entry, #1252),` | comment history | marks the removed kexec path as history (#1252) |
| kernel/include/pcie.h:179 | `* Optional — backends that inherit programmed BARs from firmware` | other | generic use of "inherit" (priority inheritance, firmware or register-layout inheritance), not the kexec path |
| kernel/include/sched.h:68 | `* data after a Jetson kexec). Exposed only so tests can run it on a` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/include/sched.h:117 | `* Recompute task->effective_priority from its base, deadline and inherited` | other | priority inheritance (pi_mutex, #1103) or generic "inherit"; unrelated to kexec |
| kernel/include/boot_entropy.h:5 | `* /chosen/kaslr-seed (kexec-tools did on the former Jetson kexec boot);` | comment history | marks the removed kexec path as history (#1252) |
| kernel/drivers/bpmp/mrq.c:31 | `* transaction with its previous peer (on the former kexec boot, Linux). */` | comment history | marks the removed kexec path as history (#1252) |
| kernel/drivers/bpmp/ivc.c:100 | `* from the boot firmware; written for the removed kexec entry, #1252):` | comment history | marks the removed kexec path as history (#1252) |
| kernel/drivers/bpmp/ivc.c:117 | `* removed kexec entry, Linux).` | comment history | marks the removed kexec path as history (#1252) |
| kernel/drivers/usb/xhci/xhci_attach.h:19 | `* kexec until it was re-plugged. It was removed with Jetson kexec boot` | comment history | marks the removed kexec path as history (#1252) |
| kernel/include/platform.h:227 | `* removed kexec entry Linux's 120 s watchdog kept running, #1252.)` | comment history | marks the removed kexec path as history (#1252) |
| kernel/include/platform.h:281 | `* on the removed kexec path, #1252.)` | comment history | marks the removed kexec path as history (#1252) |
| kernel/drivers/usb/xhci/xhci_device.c:48 | `* the former kexec path, #1252).` | comment history | marks the removed kexec path as history (#1252) |
| kernel/drivers/usb/xhci/xhci_device.c:878 | `* On the former kexec path (#1252) the first read` | comment history | marks the removed kexec path as history (#1252) |
| kernel/drivers/usb/xhci/xhci_device.c:1111 | `* On the former kexec path (#1252), after a Linux authorized=0,` | comment history | marks the removed kexec path as history (#1252) |
| kernel/drivers/usb/xhci/xhci_device.c:1112 | `* Tegra sometimes inherited the USB2 root port still enabled but` | other | generic use of "inherit" (priority inheritance, firmware or register-layout inheritance), not the kexec path |
| kernel/drivers/usb/xhci/xhci_device.c:1154 | `* On Tegra234 (measured on the former kexec path, #1252), the` | comment history | marks the removed kexec path as history (#1252) |
| kernel/drivers/usb/xhci/xhci_device.c:1215 | `* Linux had enumerated before a kexec; it was removed with Jetson` | comment history | marks the removed kexec path as history (#1252) |
| kernel/drivers/usb/xhci/xhci_device.c:1216 | `* kexec boot (#1252).` | comment history | marks the removed kexec path as history (#1252) |
| kernel/include/camrtc.h:29 | `* RCE state found on the former kexec boot (verified live on` | comment history | marks the removed kexec path as history (#1252) |
| kernel/include/camrtc.h:37 | `* Linux's kexec .shutdown callback for tegra-camera-rtcpu` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/include/camrtc.h:184 | `* on the former kexec boot, where Linux disabled translation, and` | comment history | marks the removed kexec path as history (#1252) |
| kernel/mm/ncmem.c:146 | `* there now: it held the Linux -> SLM-OS kexec handoff blocks, and` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/mm/ncmem.c:148 | `* (devctx, input ctx, EP0 ring), all removed with Jetson kexec boot` | comment history | marks the removed kexec path as history (#1252) |
| kernel/mm/ncmem.c:167 | `* block from UEFI's identity map (on the former kexec boot, from` | comment history | marks the removed kexec path as history (#1252) |
| kernel/mm/ncmem.c:181 | `* former kexec path, #1252, it was the only pass).` | comment history | marks the removed kexec path as history (#1252) |
| kernel/mm/ncmem.c:186 | `* kexec handoff, Linux wrote it only through ioremap_wc, which arm64` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/include/oplib_pool.h:27 | `* kexec path, #1252). Slot 0 holds the staged SASS bytes (more than` | comment history | marks the removed kexec path as history (#1252) |
| kernel/include/task.h:185 | `/* Priority inherited through a pi_mutex (#1103), 0 when none. Kept` | other | priority inheritance (pi_mutex, #1103) or generic "inherit"; unrelated to kexec |
| kernel/include/task.h:189 | `/* PI mutexes this task holds. The inherited priority is dropped only` | other | priority inheritance (pi_mutex, #1103) or generic "inherit"; unrelated to kexec |
| kernel/lib/wolfcrypt/src/wc_port.c:2145 | `if (tx_mutex_create(m, "wolfSSL Mutex", TX_NO_INHERIT) == 0)` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/wolfcrypt/src/wc_port.c:2968 | `UINT32                  inheritVal = 1;` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/wolfcrypt/src/wc_port.c:2974 | `M2MB_OS_MTX_SEL_CMD_INHERIT, inheritVal` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/wolfcrypt/src/wc_port.c:3071 | `if (tx_mutex_create(&ready->mutex, "wolfSSL Lock", TX_INHERIT)` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/include/oplib_gpu_as.h:11 | `* Linux helper built before kexec, with mappings added to Linux's page` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/include/oplib_gpu_as.h:12 | `* tables, went with Jetson kexec boot, #1252.)` | comment history | marks the removed kexec path as history (#1252) |
| kernel/include/oplib_gpu_as.h:148 | `* clean. (The removed kexec pool was IOVMM-stitched and filled by the` | comment history | marks the removed kexec path as history (#1252) |
| kernel/include/gpio_tegra.h:19 | `* earlier boot software leaves (written for the former kexec boot).` | comment history | marks the removed kexec path as history (#1252) |
| kernel/include/gpu_handoff.h:12 | `* slm_gpu_handoff_v1_t, a descriptor a pre-kexec L4T loader was to` | comment history | marks the removed kexec path as history (#1252) |
| kernel/include/gpu_handoff.h:13 | `* stage across the Linux -> SLM-OS kexec. That loader was never` | comment history | marks the removed kexec path as history (#1252) |
| kernel/include/gpu_handoff.h:14 | `* written, and the struct went with the Jetson kexec path (#1252).` | comment history | marks the removed kexec path as history (#1252) |
| kernel/tests/test_mpidr_lookup.c:141 | `* IRQs to NS-EL2, an inherited xudc IRQ delivered between the boot IRQ` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/lib/wolfcrypt/src/hmac.c:304 | `* generated from that password can claim to inherit the needed security` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/wolfcrypt/src/hmac.c:312 | `* passwords shall inherit a security strength of zero` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/include/vmm.h:391 | `* so it inherits that contract — torn reads if a concurrent writer` | other | generic use of "inherit" (priority inheritance, firmware or register-layout inheritance), not the kexec path |
| kernel/drivers/bpmp/hsp.c:56 | `* reliable on Jetson (found on the former kexec boot, #1252).` | comment history | marks the removed kexec path as history (#1252) |
| kernel/tests/test_slm_shell.c:401 | `* boot (#1231). With no SLM-OS-built channel (kexec, QEMU) it is the` | QEMU DIRECT | test of the non-UEFI (QEMU DIRECT) arm; test files are P3's |
| kernel/tests/test_slm_shell.c:451 | `* --gpu on needs a GPU program (#1231). With no channel (kexec, QEMU)` | QEMU DIRECT | test of the non-UEFI (QEMU DIRECT) arm; test files are P3's |
| kernel/tests/test_pi_mutex.c:2 | `* test_pi_mutex.c - Priority Inheritance Mutex Tests` | other | priority inheritance (pi_mutex, #1103) or generic "inherit"; unrelated to kexec |
| kernel/tests/test_pi_mutex.c:4 | `* Tests for priority inversion prevention via priority inheritance.` | other | priority inheritance (pi_mutex, #1103) or generic "inherit"; unrelated to kexec |
| kernel/tests/test_pi_mutex.c:112 | `* Integration Tests: Priority Inheritance` | other | priority inheritance (pi_mutex, #1103) or generic "inherit"; unrelated to kexec |
| kernel/tests/test_pi_mutex.c:123 | `* mutex's guard spinlock. Contended waiters and the inherited priority` | other | priority inheritance (pi_mutex, #1103) or generic "inherit"; unrelated to kexec |
| kernel/tests/test_pi_mutex.c:147 | `* Regression tests: the inherited priority survives a re-queue (#1103)` | other | priority inheritance (pi_mutex, #1103) or generic "inherit"; unrelated to kexec |
| kernel/tests/test_pi_mutex.c:270 | `* The holder's inherited priority must still be in effect after it has been` | other | priority inheritance (pi_mutex, #1103) or generic "inherit"; unrelated to kexec |
| kernel/tests/test_pi_mutex.c:301 | `"inherited priority not dropped on unlock");` | other | priority inheritance (pi_mutex, #1103) or generic "inherit"; unrelated to kexec |
| kernel/tests/test_pi_mutex.c:345 | `* A holder of two mutexes keeps the priority it inherited through the outer` | other | priority inheritance (pi_mutex, #1103) or generic "inherit"; unrelated to kexec |
| kernel/tests/test_pi_mutex.c:400 | `"inherited priority not dropped on the last release");` | other | priority inheritance (pi_mutex, #1103) or generic "inherit"; unrelated to kexec |
| kernel/tests/test_pi_mutex.c:470 | `"inherited priority not dropped on unlock");` | other | priority inheritance (pi_mutex, #1103) or generic "inherit"; unrelated to kexec |
| kernel/tests/test_pi_mutex.c:474 | `* A new owner taking the mutex by hand-off inherits from the waiters still` | other | priority inheritance (pi_mutex, #1103) or generic "inherit"; unrelated to kexec |
| kernel/tests/test_pi_mutex.c:545 | `"inherited priority not dropped on unlock");` | other | priority inheritance (pi_mutex, #1103) or generic "inherit"; unrelated to kexec |
| kernel/tests/test_pi_mutex.c:634 | `UnityBegin("Priority Inheritance Mutex Tests");` | other | priority inheritance (pi_mutex, #1103) or generic "inherit"; unrelated to kexec |
| kernel/tests/test_slm_prog.c:1099 | `/* The boot's own backend (#1231). kexec, QEMU, Pi 5 and x86-64 have` | QEMU DIRECT | test of the non-UEFI (QEMU DIRECT) arm; test files are P3's |
| kernel/tests/test_slm_prog.c:1202 | `/* This boot's own state (#1231). kexec, QEMU, Pi 5 and x86-64 have no` | QEMU DIRECT | test of the non-UEFI (QEMU DIRECT) arm; test files are P3's |
| kernel/tests/test_slm_prog.c:1205 | `* and no reason, in particular not the kexec one. */` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/include/kbuf.h:9 | `* former Jetson kexec boot, with a multi-GB nvmap reservation) the` | comment history | marks the removed kexec path as history (#1252) |
| kernel/tests/test_oplib_pool.c:73 | `* Both halves are needed: a kexec or QEMU boot with a staged pool is a` | QEMU DIRECT | test of the non-UEFI (QEMU DIRECT) arm; test files are P3's |
| kernel/include/pi_mutex.h:2 | `* pi_mutex.h - Priority-Inheriting Mutex for SLM-OS` | other | priority inheritance (pi_mutex, #1103) or generic "inherit"; unrelated to kexec |
| kernel/include/pi_mutex.h:4 | `* Implements priority inheritance to prevent priority inversion.` | other | priority inheritance (pi_mutex, #1103) or generic "inherit"; unrelated to kexec |
| kernel/include/pi_mutex.h:9 | `* while waiting, making priority inheritance meaningful.` | other | priority inheritance (pi_mutex, #1103) or generic "inherit"; unrelated to kexec |
| kernel/include/pi_mutex.h:23 | `* Priority-inheriting mutex.` | other | priority inheritance (pi_mutex, #1103) or generic "inherit"; unrelated to kexec |
| kernel/include/pi_mutex.h:26 | `* locker blocks on the mutex's wait queue (#93). The inherited priority` | other | priority inheritance (pi_mutex, #1103) or generic "inherit"; unrelated to kexec |
| kernel/include/pi_mutex.h:29 | `* little longer than strictly needed, but never less. Inheritance is one` | other | priority inheritance (pi_mutex, #1103) or generic "inherit"; unrelated to kexec |
| kernel/include/pi_mutex.h:49 | `* Initialize a priority-inheriting mutex.` | other | priority inheritance (pi_mutex, #1103) or generic "inherit"; unrelated to kexec |
| kernel/include/pi_mutex.h:54 | `* Acquire a priority-inheriting mutex.` | other | priority inheritance (pi_mutex, #1103) or generic "inherit"; unrelated to kexec |
| kernel/include/pi_mutex.h:64 | `* Try to acquire a priority-inheriting mutex without blocking.` | other | priority inheritance (pi_mutex, #1103) or generic "inherit"; unrelated to kexec |
| kernel/include/pi_mutex.h:71 | `* Release a priority-inheriting mutex.` | other | priority inheritance (pi_mutex, #1103) or generic "inherit"; unrelated to kexec |
| kernel/include/pi_mutex.h:73 | `* If this was the last PI mutex the owner holds, drops its inherited priority` | other | priority inheritance (pi_mutex, #1103) or generic "inherit"; unrelated to kexec |
| kernel/include/pi_mutex.h:76 | `* inherited priority.` | other | priority inheritance (pi_mutex, #1103) or generic "inherit"; unrelated to kexec |
| kernel/include/pi_mutex.h:93 | `* Returns: 1 if priority inheritance was applied, 0 otherwise.` | other | priority inheritance (pi_mutex, #1103) or generic "inherit"; unrelated to kexec |
| kernel/include/ncmem.h:38 | `* ncmem_init). It once held the Linux -> SLM-OS kexec handoff blocks,` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/include/ncmem.h:40 | `* those went with Jetson kexec boot (#1252). One page stays reserved on` | comment history | marks the removed kexec path as history (#1252) |
| kernel/tests/test_camera.c:955 | `* kexec and the UEFI-direct boot source, imx219_cam_bus_ensure_powered` | QEMU DIRECT | test of the non-UEFI (QEMU DIRECT) arm; test files are P3's |
| kernel/tests/test_camera.c:1557 | `* runs the cold sequence (set_parent before init); kexec, or a bus` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_camera.c:1579 | `/* kexec, bus unpowered: init only (Linux left the clock running). */` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_camera.c:1591 | `* or controller call (after kexec Linux has left the controller` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_camera.c:3320 | `* post-kexec — see kernel/drivers/camrtc/camrtc.c + closed` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_boot_models.c:1173 | `* boot whose stub read models has both; kexec, QEMU and a UEFI boot with no` | QEMU DIRECT | test of the non-UEFI (QEMU DIRECT) arm; test files are P3's |
| kernel/include/oplib_cold.h:21 | `* (On the removed kexec path the library was mapped into the channel a` | comment history | marks the removed kexec path as history (#1252) |
| kernel/include/boot_source.h:9 | `* GPU via ga10b_cold.c #1088). Until the kexec sunset (#1252, ADR 0018)` | comment history | marks the removed kexec path as history (#1252) |
| kernel/include/boot_source.h:10 | `* Jetson could also be entered by kexec from Linux, with peripherals` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/include/boot_source.h:24 | `* firmware, x86-64 Multiboot2 and the x86 kexec lab harness) or UEFI` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/include/boot_source.h:40 | `* firmware, x86-64 multiboot2 (and the x86 kexec lab harness).` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/include/boot_source.h:56 | `* Supported entries (kexec sunset, #1252, ADR 0018). Jetson boots` | comment history | marks the removed kexec path as history (#1252) |
| kernel/include/boot_source.h:58 | `* the former kexec from Linux, or a value that is neither) is refused.` | comment history | marks the removed kexec path as history (#1252) |
| kernel/include/boot_source.h:60 | `* Pi 5 firmware and x86-64 Multiboot2 (including the x86 kexec lab` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/tests/test_scheduler.c:2362 | `*     capture taken for #1263 (Pi 5, Jetson UEFI-direct and kexec, QEMU;` | QEMU DIRECT | test of the non-UEFI (QEMU DIRECT) arm; test files are P3's |
| kernel/tests/test_scheduler.c:4498 | `* Test (#1103): an AI decision taken while a task inherits a priority sets no` | other | priority inheritance (pi_mutex, #1103) or generic "inherit"; unrelated to kexec |
| kernel/tests/test_scheduler.c:4502 | `static void test_ai_priority_action_skipped_while_inheriting(void)` | other | priority inheritance (pi_mutex, #1103) or generic "inherit"; unrelated to kexec |
| kernel/tests/test_scheduler.c:4554 | `* Test (#1103): an inherited priority is a floor on every recompute, and only` | other | priority inheritance (pi_mutex, #1103) or generic "inherit"; unrelated to kexec |
| kernel/tests/test_scheduler.c:4557 | `static void test_inherited_priority_is_floor_on_recompute(void)` | other | priority inheritance (pi_mutex, #1103) or generic "inherit"; unrelated to kexec |
| kernel/tests/test_scheduler.c:4577 | `/* Missed deadline: CRITICAL beats the inherited HIGH. */` | other | priority inheritance (pi_mutex, #1103) or generic "inherit"; unrelated to kexec |
| kernel/tests/test_scheduler.c:4583 | `/* Inheritance over: back to the base. */` | other | priority inheritance (pi_mutex, #1103) or generic "inherit"; unrelated to kexec |
| kernel/tests/test_scheduler.c:4587 | `uint8_t after_inheritance = t->effective_priority;` | other | priority inheritance (pi_mutex, #1103) or generic "inherit"; unrelated to kexec |
| kernel/tests/test_scheduler.c:4595 | `TEST_ASSERT_EQUAL_UINT8(TASK_PRIORITY_LOW, after_inheritance);` | other | priority inheritance (pi_mutex, #1103) or generic "inherit"; unrelated to kexec |
| kernel/tests/test_scheduler.c:6599 | `* counters, which then held leftover data after kexec (the queues lived` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_scheduler.c:7256 | `RUN_TEST(test_inherited_priority_is_floor_on_recompute);` | other | priority inheritance (pi_mutex, #1103) or generic "inherit"; unrelated to kexec |
| kernel/tests/test_scheduler.c:7325 | `RUN_TEST(test_ai_priority_action_skipped_while_inheriting);` | other | priority inheritance (pi_mutex, #1103) or generic "inherit"; unrelated to kexec |
| kernel/tests/test_c8_guard.c:11 | `* asked at all (it must not be on a kexec boot).` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_c8_guard.c:113 | `/* ---- kexec boot: refuse without asking ---- */` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_c8_guard.c:115 | `static void test_kexec_refuses_without_power_query_body(void)` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_c8_guard.c:174 | `* x86-64, which builds no C8. A kexec boot is refused either way.` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_c8_guard.c:196 | `* UEFI boot source (on a kexec boot every Jetson driver would believe` | QEMU DIRECT | test of the non-UEFI (QEMU DIRECT) arm; test files are P3's |
| kernel/tests/test_c8_guard.c:201 | `WITH_BOOT(test_kexec_refuses_without_power_query, BOOT_SOURCE_DIRECT)` | QEMU DIRECT | test of the non-UEFI (QEMU DIRECT) arm; test files are P3's |
| kernel/tests/test_c8_guard.c:213 | `RUN_TEST(test_kexec_refuses_without_power_query);` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_blob_autoload.c:1814 | `* runs later inherited it: test_proactive_load_balance_redirect saw S5` | other | generic use of "inherit" (priority inheritance, firmware or register-layout inheritance), not the kexec path |
| kernel/include/tegra_cpufreq.h:16 | `* the removed kexec entry, #1252, Linux had offlined every CPU but the` | comment history | marks the removed kexec path as history (#1252) |
| kernel/include/tegra_cpufreq.h:61 | `* it at (on the removed kexec path, the cpufreq policy max that the` | comment history | marks the removed kexec path as history (#1252) |
| kernel/include/tegra_cpufreq.h:78 | `* NDIV for cpu ndiv <n> (#1204 diagnostic, kexec-sunset Phase 3 entry):` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/include/tegra_cpufreq.h:91 | `* after UEFI-direct boot; #1053 raised it on the removed kexec entry). Call` | comment history | marks the removed kexec path as history (#1252) |
| kernel/include/tegra_cpufreq.h:100 | `* UEFI-direct boots at the clock the removed kexec entry ran at` | comment history | marks the removed kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_mnist_pipeline.h:6 | `* helper, removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01) built before` | comment history | marks the removed kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_mnist_pipeline.h:7 | `* kexec when run with --preserve-for-kexec --qmd-pool (the v7` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/tests/test_efi_reloc.c:219 | `* object). A QEMU -kernel or kexec boot leaves both at their` | QEMU DIRECT | test of the non-UEFI (QEMU DIRECT) arm; test files are P3's |
| kernel/tests/test_efi_reloc.c:374 | `/* A -kernel / kexec boot (this suite) never ran the stub's fast path. */` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_eviction.c:1233 | `* has been inherited from Linux pre-kexec. Only mlp is affected` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_eviction.c:1265 | `* --preserve-for-kexec. */` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_kernel_cmd.c:130 | `* test gets a fresh acquire path rather than inheriting a cached` | other | generic use of "inherit" (priority inheritance, firmware or register-layout inheritance), not the kexec path |
| kernel/gpu/oplib_weights_pool.c:10 | `* + clean into the chunks. The kexec path's helper-published pool and` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/gpu/oplib_weights_pool.c:11 | `* its Copy Engine bounce staging were removed with Jetson kexec boot` | comment history | marks the removed kexec path as history (#1252) |
| kernel/tests/test_boot_path.h:5 | `* kexec boot, QEMU -kernel and x86-64 have no SLM-OS-built GPU channel` | QEMU DIRECT | test of the non-UEFI (QEMU DIRECT) arm; test files are P3's |
| kernel/tests/test_boot_path.h:11 | `* of assuming the kexec boot's state.` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_boot_path.h:22 | `* must then be 1. On every other boot (kexec, QEMU, Pi 5, x86-64) it must` | QEMU DIRECT | test of the non-UEFI (QEMU DIRECT) arm; test files are P3's |
| kernel/gpu/nvidia/ga10b_bringup.c:307 | `* GA10B inherits the TU104 usermode register layout, so the doorbell` | other | generic use of "inherit" (priority inheritance, firmware or register-layout inheritance), not the kexec path |
| kernel/gpu/nvidia/ga10b_bringup.c:514 | `* (On the removed kexec path a GMMU page-table walker scanned for` | comment history | marks the removed kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_bringup.c:979 | `* the former kexec boot, went with that boot (#1252).` | comment history | marks the removed kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_bringup.c:1125 | `* the DRAM scan that found it after a kexec were removed with Jetson` | comment history | marks the removed kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_bringup.c:1126 | `* kexec boot (#1252).` | comment history | marks the removed kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_bringup.c:1188 | `*      kexec boot until 2026-05-07.)` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/gpu/nvidia/ga10b_bringup.c:1192 | `*      of the former kexec boot).` | comment history | marks the removed kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_bringup.c:1200 | `* producers went with Jetson kexec boot (#1252). */` | comment history | marks the removed kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_bringup.c:1211 | `* DRAM before kexec, found by a DRAM scan removed with Jetson kexec` | comment history | marks the removed kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_bringup.c:1390 | `* on the former kexec boot, where the channel outlived Linux);` | comment history | marks the removed kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_bringup.c:1466 | `* launch passed a per-kernel value (removed with Jetson kexec boot,` | comment history | marks the removed kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_bringup.c:1516 | `* inherits the trail.` | other | generic use of "inherit" (priority inheritance, firmware or register-layout inheritance), not the kexec path |
| kernel/gpu/nvidia/ga10b_bringup.c:1657 | `* former kexec boot) or a value from a non-channel fault. Without the` | comment history | marks the removed kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_bringup.c:1681 | `* MMIO apertures or unmapped regions (seen on the former kexec` | comment history | marks the removed kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_bringup.c:2435 | `* kexec boot). The bisect-E SM fault at PC =` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/gpu/nvidia/ga10b_bringup.c:2968 | `* kexec; they went with Jetson kexec boot, #1252.) */` | comment history | marks the removed kexec path as history (#1252) |
| kernel/gpu/oplib_dispatch.c:35 | `* kexec boot, #1252):` | comment history | marks the removed kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_chan.h:6 | `* helper, removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01) made nvgpu` | comment history | marks the removed kexec path as history (#1252) |
| kernel/gpu/oplib_pool.c:12 | `* ga10b_vm). The kexec backend (Linux's page tables via ga10b_gmmu.c)` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/gpu/oplib_pool.c:13 | `* was removed with Jetson kexec boot (#1252).` | comment history | marks the removed kexec path as history (#1252) |
| kernel/tests/test_vmm.c:1160 | `* (0x5000) while the xHCI slot-3 kexec handoff lived at +0x1000..+0x5000;` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_vmm.c:1161 | `* that handoff was removed with Jetson kexec boot (#1252), so a value` | comment history | test comment recording what was removed (#1252) |
| kernel/gpu/nvidia/ga10b_qmd.c:5 | `* GPU helper, removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01), ported` | comment history | marks the removed kexec path as history (#1252) |
| kernel/arch/x86_64/x86_lapic_consts.h:23 | `* but short enough that a kexec-disabled PIT can't hang boot. Used` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/gpu/nvidia/ga10b_mnist_pipeline.c:6 | `* is named: the Linux GPU helpers, removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01.` | comment history | marks the removed kexec path as history (#1252) |
| kernel/arch/x86_64/platform_x86.c:139 | `* The bzImage kexec entry (bzimage_entry.S) is the first such` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/tests/test_tegra_cpufreq.c:13 | `*     87 = 1113.6, 105 = 1344; post-kexec CPUs 4-5 read NDIV 9 = 115.2.` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_tegra_cpufreq.c:78 | `/* kexec (#1053): offlined core at the floor is raised to CPU 0.` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_tegra_cpufreq.c:91 | `* kexec clock (1344 MHz). Above the table (157, the PSCI request) and the` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/arch/x86_64/timer_x86.c:111 | `* kexec handoffs); fall back to PIT with a bounded timeout` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/arch/x86_64/timer_x86.c:131 | `* ch2 never fires (kexec-inherited disabled PIT). */` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/gpu/nvidia/ga10b_qmd.h:9 | `* removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01.)` | comment history | marks the removed kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_channel_handoff.h:9 | `* find after a kexec; that path was removed with Jetson kexec boot` | comment history | marks the removed kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_channel_handoff.h:69 | `* helpers of the former kexec boot` | comment history | marks the removed kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_channel_handoff.h:126 | `* Zero on v2. Written by the former kexec boot's Linux helper` | comment history | marks the removed kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_channel_handoff.h:145 | `* single-shot launch (removed with Jetson kexec boot, #1252). */` | comment history | marks the removed kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_channel_handoff.h:164 | `* pre-kexec). input_buf_phys is the CPU-physical address of` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/gpu/nvidia/ga10b_channel_handoff.h:204 | `* that isn't formally guaranteed across kexec. The` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/gpu/nvidia/ga10b_channel_handoff.h:277 | `* PTEs covering the entire pool post-kexec (#788 Stage 4),` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/gpu/nvidia/ga10b_channel_handoff.h:332 | `* Jetson kexec boot, #1252).` | comment history | marks the removed kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_channel_handoff.h:336 | `* GR ctx state in DRAM that FECS may try to load post-kexec` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/gpu/nvidia/ga10b_channel_handoff.h:375 | `* the former kexec boot's v6 helpers did) reads as MNIST. */` | comment history | marks the removed kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_channel_handoff.h:388 | `/* One entry per op in a v5/v6 pipeline (the layout the former kexec` | comment history | marks the removed kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_channel_handoff.h:634 | `*     single-shot dispatches, removed with Jetson kexec boot, #1252).` | comment history | marks the removed kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_channel_handoff.h:705 | `* with Jetson kexec boot, #1252.)` | comment history | marks the removed kexec path as history (#1252) |
| kernel/arch/arm64/exceptions.c:392 | `* cannot storm us (found on the former kexec boot: a stale` | comment history | marks the removed kexec path as history (#1252) |
| kernel/arch/arm64/boot.S:54 | `* kexec-tools, which the former Jetson kexec` | comment history | marks the removed kexec path as history (#1252) |
| kernel/arch/arm64/boot.S:420 | `* kexec entry because peripheral clocks/power were not configured` | comment history | marks the removed kexec path as history (#1252) |
| kernel/arch/arm64/boot.S:501 | `* inheriting the firmware default.` | other | generic use of "inherit" (priority inheritance, firmware or register-layout inheritance), not the kexec path |
| kernel/arch/arm64/boot.S:777 | `* Previous tests (on the removed kexec entry, #1252) confirmed:` | comment history | marks the removed kexec path as history (#1252) |
| kernel/arch/arm64/boot.S:856 | `* vectors. (Added for stale Linux timer IRQs on the removed kexec` | comment history | marks the removed kexec path as history (#1252) |
| kernel/arch/arm64/boot.S:892 | `* History (#1079): the removed Linux kexec entry (#1252) reached here` | comment history | marks the removed kexec path as history (#1252) |
| kernel/arch/arm64/boot.S:943 | `* kexec entry, stale Linux timers and peripherals, #1252) must not be` | comment history | marks the removed kexec path as history (#1252) |
| kernel/drivers/bpmp/bpmp.c:7 | `* MRQ round-trip on the former kexec boot (root causes: wrong IVC struct` | comment history | marks the removed kexec path as history (#1252) |
| kernel/src/shell.c:179 | `* gpu init from PR #268's kexec-inheritance experiment until` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/src/shell.c:246 | `* priority-inheriting mutex is correct here because (a) a slow mutating` | other | generic use of "inherit" (priority inheritance, firmware or register-layout inheritance), not the kexec path |
| kernel/gpu/nvidia/ga10b_cold.c:1177 | `* Jetson kexec boot, #1252): shaders from the embedded operator library, weights from` | comment history | marks the removed kexec path as history (#1252) |
| kernel/src/help.c:743 | `"(Jetson with --no-gpu-suspend kexec). Otherwise CPU NEON path. See\n"` | other | user-facing help text, P5's (D6) |
| kernel/src/help.c:1125 | `"post-kexec BPMP path is alive — required for downstream features\n"` | other | user-facing help text, P5's (D6) |
| kernel/src/help.c:1184 | `"MNIST GA10B fastpath (Jetson, with --no-gpu-suspend kexec). sched\n"` | other | user-facing help text, P5's (D6) |
| kernel/src/help.c:1192 | `"--preserve-for-kexec) ran pre-kexec, else falls back to CPU.\n"` | other | user-facing help text, P5's (D6) |
| kernel/src/help.c:1235 | `"when investigating BPMP IPC failure modes after kexec.\n"` | other | user-facing help text, P5's (D6) |
| kernel/src/help.c:1251 | `"  2. The IMX219-A DT overlay loaded by Linux pre-kexec.\n"` | other | user-facing help text, P5's (D6) |
| kernel/src/help.c:1253 | `"     Task 2 sensor driver, or held across kexec by slmos-kexec).\n"` | other | user-facing help text, P5's (D6) |
| kernel/src/help.c:1335 | `"                   kexec (the GPU is inherited from Linux).\n"` | other | user-facing help text, P5's (D6) |
| kernel/src/help.c:1353 | `"This command mutates GPU clock/power state via BPMP. Pre-kexec\n"` | other | user-facing help text, P5's (D6) |
| kernel/src/help.c:1354 | `"GPU runtime-suspend (slmos-kexec helper) is required for the\n"` | other | user-facing help text, P5's (D6) |
| kernel/src/help.c:1355 | `"post-kexec inheritance path to find a sane device.\n"` | other | user-facing help text, P5's (D6) |
| kernel/src/help.c:1395 | `"Refused on a kexec boot (-21) and without BPMP (-22); returns\n"` | other | user-facing help text, P5's (D6) |
| kernel/src/help.c:1454 | `"register read) on a kexec boot (-21), while PCIe C8 is not\n"` | other | user-facing help text, P5's (D6) |
| kernel/src/help.c:1469 | `"Refused (one line, return code, no register read) on a kexec\n"` | other | user-facing help text, P5's (D6) |
| kernel/src/help.c:1785 | `"USBSTS. Read-only diagnostic for the post-kexec USB networking\n"` | other | user-facing help text, P5's (D6) |
| kernel/gpu/nvidia/ga10b_cold_pipelines.c:8 | `* scripts/gpu-launch-common.c: the Linux GPU helpers, removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01.` | comment history | marks the removed kexec path as history (#1252) |
| kernel/drivers/usb/xhci/xhci.c:277 | `* domains are up. First-hardware testing on the former kexec boot` | comment history | marks the removed kexec path as history (#1252) |
| kernel/drivers/usb/xhci/xhci.c:460 | `* DANGEROUS ON SLM-OS AT NS EL2 (found on the former kexec boot,` | comment history | marks the removed kexec path as history (#1252) |
| kernel/drivers/usb/xhci/xhci.c:530 | `* (That result was measured on the former kexec path, #1252.) It is` | comment history | marks the removed kexec path as history (#1252) |
| kernel/drivers/usb/xhci/xhci.c:723 | `* (On the former kexec path these were Linux's leftover pointers,` | comment history | marks the removed kexec path as history (#1252) |
| kernel/drivers/usb/xhci/xhci.c:1343 | `* kexec path (#1252, not retested after UEFI-direct boot):` | comment history | marks the removed kexec path as history (#1252) |
| kernel/drivers/usb/xhci/xhci.c:1357 | `*   kexec boot's Linux helper worked around with` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/drivers/usb/xhci/xhci.c:1363 | `*   kexec boot, from NS EL2, the aperture appeared readable at` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/drivers/usb/xhci/xhci.c:1496 | `* xhci_hcd_port_status call. (On the former kexec path, #1252, the` | comment history | marks the removed kexec path as history (#1252) |
| kernel/drivers/usb/xhci/xhci.c:1546 | `* jetson-nano-1 (former kexec boot) confirmed these reads are` | comment history | marks the removed kexec path as history (#1252) |
| kernel/arch/x86_64/cpuid.h:4 | `* Both lapic.c and timer_x86.c need CPUID for their post-kexec` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/arch/x86_64/rng.c:12 | `* is QEMU + test-pc for SEC2 inheritance experiments. RDRAND is wired` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/mm/pmm.c:638 | `* On jetson-nano-2 after kexec, 1 to 2 suite boots in 10 end with a count` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/mm/pmm.c:1035 | `* jetson-nano-2, and the halt persists with it fixed (3 of 20 kexec suite` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/mm/pmm.c:1262 | `* state the former kexec boot kept from Linux, went with that boot,` | comment history | marks the removed kexec path as history (#1252) |
| kernel/mm/pmm.c:1432 | `* RAM; UEFI leaves it above the heap; kexec-tools (the former Jetson` | comment history | marks the removed kexec path as history (#1252) |
| kernel/mm/pmm.c:1433 | `* kexec boot) put it in the first free pages after the kernel image,` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/mm/pmm.c:1680 | `* after kexec from Linux, issue #608).` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/src/shell_sys.c:302 | `* cpu ndiv 105 for the old kexec-boot clock (1344 MHz).` | comment history | marks the removed kexec path as history (#1252) |
| kernel/src/shell_sys.c:5281 | `shell_puts("xhci: not live (clocks gated? check slmos-kexec)\r\n");` | other | cmd_xhci string, already reworded on P5's branch; left untouched here per the coordinator |
| kernel/src/shell_sys.c:7358 | `* through Linux's page tables after a kexec, was removed` | comment history | marks the removed kexec path as history (#1252) |
| kernel/src/shell_sys.c:11056 | `* state (originally clocks a Linux kexec helper had held, #1252). */` | comment history | marks the removed kexec path as history (#1252) |
| kernel/src/shell_sys.c:11093 | `*                   for Linux's link on the former kexec boot.)` | comment history | marks the removed kexec path as history (#1252) |
| kernel/src/shell_sys.c:11428 | `*      kexec boot instead needed Linux's IMX219-A DT overlay to have` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/src/shell_sys.c:11684 | `* Expected output on a working setup (captured on the former kexec` | comment history | marks the removed kexec path as history (#1252) |
| kernel/ipc/pi_mutex.c:2 | `* pi_mutex.c - Priority-Inheriting Mutex Implementation` | other | priority inheritance (pi_mutex, #1103) or generic "inherit"; unrelated to kexec |
| kernel/ipc/pi_mutex.c:4 | `* Implements priority inheritance to prevent unbounded priority inversion.` | other | priority inheritance (pi_mutex, #1103) or generic "inherit"; unrelated to kexec |
| kernel/ipc/pi_mutex.c:30 | `* Initialize a priority-inheriting mutex.` | other | priority inheritance (pi_mutex, #1103) or generic "inherit"; unrelated to kexec |
| kernel/ipc/pi_mutex.c:48 | `* Raise task's inherited priority to at least priority. Guard held.` | other | priority inheritance (pi_mutex, #1103) or generic "inherit"; unrelated to kexec |
| kernel/ipc/pi_mutex.c:57 | `static bool raise_inherited_priority(struct task *task, uint8_t priority)` | other | priority inheritance (pi_mutex, #1103) or generic "inherit"; unrelated to kexec |
| kernel/ipc/pi_mutex.c:87 | `bool changed = raise_inherited_priority(owner, caller->effective_priority);` | other | priority inheritance (pi_mutex, #1103) or generic "inherit"; unrelated to kexec |
| kernel/ipc/pi_mutex.c:106 | `* Acquire a priority-inheriting mutex.` | other | priority inheritance (pi_mutex, #1103) or generic "inherit"; unrelated to kexec |
| kernel/ipc/pi_mutex.c:199 | `* Release the mutex. The inherited priority is dropped only when this was` | other | priority inheritance (pi_mutex, #1103) or generic "inherit"; unrelated to kexec |
| kernel/ipc/pi_mutex.c:216 | `/* Drop the inherited priority with the last mutex held: what an` | other | priority inheritance (pi_mutex, #1103) or generic "inherit"; unrelated to kexec |
| kernel/ipc/pi_mutex.c:271 | `raise_inherited_priority(best, t->effective_priority);` | other | priority inheritance (pi_mutex, #1103) or generic "inherit"; unrelated to kexec |
| kernel/src/dtb_x86_stub.c:5 | `* via Multiboot2 / Linux kexec and gets memory + boot info from the GRUB` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/include/pmm.h:82 | `* Linux's nvgpu left in DRAM across a Jetson kexec; that caller went` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/include/pmm.h:83 | `* with Jetson kexec boot, #1252.)` | comment history | marks the removed kexec path as history (#1252) |
| kernel/src/tcp_telemetry_server.c:863 | `* known baseline rather than inheriting drift from earlier tests` | other | generic use of "inherit" (priority inheritance, firmware or register-layout inheritance), not the kexec path |
| kernel/src/coherency.c:1102 | `* docs/archive/coherency-gauntlet/c2-hw/jetson-kexec-neg-run1-contaminated.txt).` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/include/tegra234_clocks.h:113 | `* former kexec boot, where Linux's .shutdown() callback for` | comment history | marks the removed kexec path as history (#1252) |
| kernel/src/main.c:197 | `* kexec boot, where Linux left them in use):` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/src/main.c:216 | `* a kexec from Linux) stays halted instead of being reset.` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/src/main.c:443 | `* free-list block heads (seen after kexec from Linux, #608). With MMU` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/src/main.c:510 | `* owner (#750 was Linux's xudc IRQ 198 on the old Jetson kexec path) is taken` | comment history | marks the removed kexec path as history (#1252) |
| kernel/include/imx219_session.h:25 | `* inheriting mutex (pi_mutex). Every caller that reads or changes the` | other | generic use of "inherit" (priority inheritance, firmware or register-layout inheritance), not the kexec path |
| kernel/tests/test_passwd.c:51 | `* inheriting prior-test state. */` | other | generic use of "inherit" (priority inheritance, firmware or register-layout inheritance), not the kexec path |
| kernel/tests/test_harness.h:70 | `/* Priority inheritance mutex tests */` | other | generic use of "inherit" (priority inheritance, firmware or register-layout inheritance), not the kexec path |
| kernel/tests/test_gpu.c:666 | `* Regression for: Phase 5 Jetson kexec crash (syndrome 0x92000410).` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_gpu.c:688 | `* Regression for: Phase 5 Jetson kexec crash (originally used barrier-only` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_gpu.c:703 | `* Regression Tests: Jetson kexec boot fixes (April 2026)` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_gpu.c:705 | `* Three issues were discovered when booting SLM-OS via kexec on the Jetson` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_gpu.c:717 | `* After kexec, Linux timers and peripheral interrupts remain pending. Without` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_gpu.c:732 | `* without crashing (proves the register access works after kexec). */` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_gpu.c:746 | `* Regression for: UARTC LSR reads returning stale data after kexec.` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_gpu.c:854 | `/* On Jetson the FFI walks inherit + channel; without a real` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_gpu.c:908 | `/* Regression tests: Jetson kexec boot fixes */` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/gpu/nvidia/ga10b_cold_pipelines.h:10 | `* built on Linux (the Linux GPU helpers, removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01) kernel-side, in the VM` | comment history | marks the removed kexec path as history (#1252) |
| kernel/arch/x86_64/trampoline32.S:18 | `/* Multiboot v1 (the older format) — added for kexec-tools which has` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/arch/x86_64/trampoline32.S:40 | `* Explicit MULTIBOOT_HEADER_TAG_ENTRY_ADDRESS (type=3) points kexec` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/arch/x86_64/trampoline32.S:41 | `* at _start. Without it, kexec-tools' multiboot2-x86 loader falls` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/arch/x86_64/trampoline32.S:43 | `* paths (purgatory, older kexec-tools builds) reportedly ignore` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/arch/x86_64/trampoline32.S:48 | `/* Multiboot v1 header comes first so kexec's multiboot-x86 loader` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/arch/x86_64/trampoline32.S:50 | `* KiB). GRUB and kexec --type=multiboot2-x86 continue to find the` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/arch/x86_64/trampoline32.S:95 | `* left in a usable state by the previous bootloader (kexec may` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/arch/x86_64/lapic.c:117 | `* kexec'd from a Linux that had x2APIC enabled — Linux's` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/arch/x86_64/lapic.c:174 | `* Mask every LVT entry that could carry a stale vector inherited from` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/arch/x86_64/lapic.c:252 | `* kexec time (Linux enables x2APIC on all CPUs) stays there` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/arch/x86_64/lapic.c:386 | `* works across kexec handoffs); falls back to a PIT-based busy-wait` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/arch/x86_64/lapic.c:389 | `* channel 2 (seen on recent Intel PCHs post-kexec) can't hang the` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/arch/x86_64/lapic.c:426 | `* Without this cap, a kexec-inherited disabled PIT hangs the` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/arch/x86_64/lapic.c:439 | `"(likely disabled by chipset post-kexec)\n");` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| runtime/src/ml/xgb_tree.rs:637 | `/// graphs (e.g. the cyclic-tree fallback test inherited from` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| runtime/src/ml/xgb_tree.rs:690 | `/// Inherited from runtime_xgboost.rs (PR #465). A` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| runtime/src/inference/gpu_slm.rs:5 | `//! first read a channel handoff staged by a Linux helper before kexec;` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| runtime/src/inference/gpu_slm.rs:6 | `//! that parser went with Jetson kexec boot, #1252.)` | comment history | marks the removed kexec path as history (#1252) |
| runtime/src/inference/gpu_slm.rs:74 | `/// staged handoff page of the removed kexec path, #1252.)` | comment history | marks the removed kexec path as history (#1252) |
| host-tools/gsp-harness/test_ga10b_bringup.c:817 | `* the kexec inherit step, removed with Jetson kexec boot, #1252;` | comment history | test comment recording what was removed (#1252) |
| host-tools/gsp-harness/test_ga10b_bringup.c:981 | `* the QMD-pool path unreachable from a real kexec — the bug` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| host-tools/gsp-harness/test_ga10b_bringup.c:1353 | `* inheriting a v3 channel handoff. The crucial Ampere-vs-Turing split` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| host-tools/gsp-harness/test_ga10b_bringup.c:1702 | `* addressable buffer in without simulating the full Phase-6 inherit.` | other | generic use of "inherit" (priority inheritance, firmware or register-layout inheritance), not the kexec path |
| host-tools/gsp-harness/test_ga10b_bringup.c:1868 | `/* Both v2 and v3 are valid channel-inherit handoffs. Phase 8` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| host-tools/gsp-harness/test_ga10b_bringup.c:2764 | `* the redundant set_input + pre-launch evicts; the inherit call` | other | generic use of "inherit" (priority inheritance, firmware or register-layout inheritance), not the kexec path |
| host-tools/gsp-harness/test_ga10b_bringup.c:2765 | `* (ga10b_bringup_inherit, #596 race) went with Jetson kexec boot` | comment history | test comment recording what was removed (#1252) |
| host-tools/gsp-harness/test_ga10b_bringup.c:2831 | `* went with Jetson kexec boot, #1252.) */` | comment history | test comment recording what was removed (#1252) |
| runtime/src/lib.rs:3086 | `// FirstCandidatePolicy — it inherits the default impl.` | other | generic use of "inherit" (priority inheritance, firmware or register-layout inheritance), not the kexec path |
| runtime/src/mm/eviction/tracker.rs:23 | `//! visibility inherits from that lock, which uses Acquire/Release` | other | generic use of "inherit" (priority inheritance, firmware or register-layout inheritance), not the kexec path |
| host-tools/gsp-harness/README.md:105 | `# machine, ACR HS load sequence, FECS/GPCCS/PMU phases, inherit` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| runtime/src/slm/output_check.rs:4 | `//! Phase 2 of the kexec sunset (#1252) measured the GPU program's speed` | comment history | marks the removed kexec path as history (#1252) |
| host-tools/hailort-vm/guest-scripts/00-determinism.sh:46 | `# Pin every default IRQ to CPU 0. New IRQs created post-boot also inherit this.` | other | generic use of "inherit" (priority inheritance, firmware or register-layout inheritance), not the kexec path |
| runtime/src/slm/registry.rs:1140 | `/// "staged in the weights pool" messages were for the kexec per-op weights` | comment history | marks the removed kexec path as history (#1252) |
| runtime/src/slm/registry.rs:1141 | `/// pool, removed with Jetson kexec boot, #1252.)` | comment history | marks the removed kexec path as history (#1252) |
| runtime/src/slm/registry.rs:1566 | `/// messages went with the kexec weights pool (#1252).` | comment history | marks the removed kexec path as history (#1252) |
