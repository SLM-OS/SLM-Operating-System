# P2 residue: kexec words left in kernel/, runtime/, host-tools/ (#1252)

Scan (run from the worktree root at the P2 head):

```
grep -rniE 'kexec|inherit|handoff_v1|helper channel|slmos-kexec' kernel/ runtime/ host-tools/
```

562 hits, one row each below. Classes: **x86 harness** (the x86-64
kexec and bzImage builds, out of scope), **local handoff** (the
`ga10b_channel_handoff` records the cold path installs), **QEMU DIRECT**
(the non-UEFI arm kept for the QEMU tests, or an old `*_KEXEC` name kept
as an alias), **comment history** (a comment that records the removed
path, or a measurement or root cause found on it), **other** (explained
per row: vendored libraries, priority inheritance and other generic uses
of "inherit", files owned by another builder).

Counts: QEMU DIRECT 29, comment history 307, other 174, x86 harness 52.

No hit is live kexec code on ARM64. The aliases kept for tests:
`PCIE_C8_REFUSED_KEXEC` (= `PCIE_C8_REFUSED_NOT_UEFI`, used by
`kernel/tests/test_c8_guard.c`) and `SLM_PROG_WHY_KEXEC`
(= `SLM_PROG_WHY_NOT_UEFI`, used by `kernel/tests/test_slm_prog.c`).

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
are omitted. 57 lines:

| file:line | text | why it stays |
|---|---|---|
| kernel/CLAUDE.md:258 | `on serial after a fresh slmos-kexec. Telnet "fixes" it because` | P5's (docs) |
| kernel/tests/test_ga10b_mnist_pipeline.c:5 | `* Expected values are written out from scripts/gpu-kernel-mnist.c` | test or harness comment (P3's files) |
| kernel/tests/test_ga10b_mnist_pipeline.c:7 | `* gpu-launch-common.c (gpu_write_handoff_v7 :1155), independently of` | test or harness comment (P3's files) |
| kernel/tests/test_syscall.c:705 | `* which QEMU can't produce, so mmaptest after slmos-kexec on hardware` | test or harness comment (P3's files) |
| kernel/tests/test_ga10b_cold_pipelines.c:6 | `* Expected values are written out from scripts/gpu-kernel-sched-mlp.c` | test or harness comment (P3's files) |
| kernel/tests/test_ga10b_cold_pipelines.c:7 | `* and scripts/gpu-kernel-eviction-qnet.c (buffer sizes, cbuf layouts,` | test or harness comment (P3's files) |
| kernel/tests/test_ga10b_cold_pipelines.c:143 | `/* gpu-kernel-sched-mlp.c: GEMM 16x16 / ceil(N/16) x 1, Add+ReLU 32` | test or harness comment (P3's files) |
| kernel/tests/test_ga10b_cold_pipelines.c:167 | `/* gpu-kernel-eviction-qnet.c at --batch 64: GEMM grid ceil(N/16) x 4,` | test or harness comment (P3's files) |
| kernel/gpu/operator_dispatch.c:147 | `* gpu-kernel-mnist.c sets 3 for its HMMA WMMA shaders` | provenance citation of the deleted helper, marked "removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01" at the file or block head, or a historical struct-field note |
| kernel/gpu/nvidia/ga10b_chan.h:5 | `* Reproduces kernel-side what scripts/gpu-launch-common.c (a Linux GPU` | provenance citation of the deleted helper, marked "removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01" at the file or block head, or a historical struct-field note |
| kernel/gpu/nvidia/ga10b_chan.h:180 | `* gpu-launch-common.c:300); context buffers go in the kernel range` | provenance citation of the deleted helper, marked "removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01" at the file or block head, or a historical struct-field note |
| kernel/gpu/nvidia/ga10b_cold_pipelines.c:6 | `* "sched.c:N" is scripts/gpu-kernel-sched-mlp.c, "evict.c:N" is` | provenance citation of the deleted helper, marked "removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01" at the file or block head, or a historical struct-field note |
| kernel/gpu/nvidia/ga10b_cold_pipelines.c:7 | `* scripts/gpu-kernel-eviction-qnet.c, "common.c:N" is` | provenance citation of the deleted helper, marked "removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01" at the file or block head, or a historical struct-field note |
| kernel/gpu/nvidia/ga10b_cold_pipelines.c:8 | `* scripts/gpu-launch-common.c: the Linux GPU helpers, removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01.` | provenance citation of the deleted helper, marked "removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01" at the file or block head, or a historical struct-field note |
| kernel/src/help.c:1191 | `"(scripts/gpu-kernel-sched-mlp.c / gpu-kernel-eviction-qnet.c,\n"` | user-facing help text, P5's |
| kernel/src/help.c:1253 | `"     Task 2 sensor driver, or held across kexec by slmos-kexec).\n"` | user-facing help text, P5's |
| kernel/src/help.c:1354 | `"GPU runtime-suspend (slmos-kexec helper) is required for the\n"` | user-facing help text, P5's |
| kernel/src/shell_sys.c:5281 | `shell_puts("xhci: not live (clocks gated? check slmos-kexec)\r\n");` | cmd_xhci string, reworded on P5's branch |
| kernel/gpu/nvidia/ga10b_cold_pipelines.h:9 | `* scripts/gpu-kernel-sched-mlp.c and scripts/gpu-kernel-eviction-qnet.c` | provenance citation of the deleted helper, marked "removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01" at the file or block head, or a historical struct-field note |
| kernel/gpu/nvidia/ga10b_cold_pipelines.h:16 | `*   SCHED_MLP (kind 1), gpu-kernel-sched-mlp.c, 8 ops:` | provenance citation of the deleted helper, marked "removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01" at the file or block head, or a historical struct-field note |
| kernel/gpu/nvidia/ga10b_cold_pipelines.h:22 | `*   EVICTION_QNET (kind 2), gpu-kernel-eviction-qnet.c, 9 ops over a` | provenance citation of the deleted helper, marked "removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01" at the file or block head, or a historical struct-field note |
| kernel/gpu/nvidia/ga10b_cold_pipelines.h:79 | `* gpu-launch-common.c:542; gpu_launch_setup's ctx shader). */` | provenance citation of the deleted helper, marked "removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01" at the file or block head, or a historical struct-field note |
| kernel/gpu/nvidia/ga10b_cold_pipelines.h:82 | `/* QMD pool: the cold MNIST pipeline's size (gpu-kernel-mnist.c` | provenance citation of the deleted helper, marked "removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01" at the file or block head, or a historical struct-field note |
| kernel/gpu/nvidia/ga10b_cold_pipelines.h:86 | `/* GPU_LAUNCH_REGISTER_COUNT_V_DEFAULT (gpu-launch-common.h). */` | provenance citation of the deleted helper, marked "removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01" at the file or block head, or a historical struct-field note |
| kernel/gpu/nvidia/ga10b_bringup.c:1247 | `* via gpu_read_fecs_inst_block_phys() in gpu-launch-common.c;` | provenance citation of the deleted helper, marked "removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01" at the file or block head, or a historical struct-field note |
| kernel/gpu/nvidia/ga10b_bringup.c:1439 | `/* Matches the Linux helper scripts/gpu-kernel-launch.c's dispatch` | provenance citation of the deleted helper, marked "removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01" at the file or block head, or a historical struct-field note |
| kernel/gpu/nvidia/ga10b_bringup.c:2290 | `* blocker; subsequent investigation (Linux gpu-compute-smoke` | provenance citation of the deleted helper, marked "removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01" at the file or block head, or a historical struct-field note |
| kernel/tests/test_eviction.c:1264 | `* handoff staged by scripts/gpu-kernel-eviction-qnet` | test or harness comment (P3's files) |
| kernel/gpu/nvidia/ga10b_qmd.c:4 | `* Mirror of scripts/gpu-launch-common.c:gpu_populate_qmd_at (a Linux` | provenance citation of the deleted helper, marked "removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01" at the file or block head, or a historical struct-field note |
| kernel/gpu/nvidia/ga10b_qmd.c:231 | `* its per-op QMD bytes (gpu-kernel-mnist.c sets BARRIER_COUNT=3` | provenance citation of the deleted helper, marked "removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01" at the file or block head, or a historical struct-field note |
| kernel/tests/test_gpu.c:850 | `* here. (Jetson-side coverage is in scripts/gpu-kernel-mnist` | test or harness comment (P3's files) |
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
| kernel/gpu/nvidia/ga10b_channel_handoff.h:127 | `* Zero on v2. Populated by scripts/gpu-kernel-launch.c when` | provenance citation of the deleted helper, marked "removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01" at the file or block head, or a historical struct-field note |
| kernel/gpu/nvidia/ga10b_channel_handoff.h:228 | `* Zero on v2..v7. Populated by gpu-channel-helper` | provenance citation of the deleted helper, marked "removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01" at the file or block head, or a historical struct-field note |
| kernel/gpu/nvidia/ga10b_channel_handoff.h:322 | `* tools/nvgpu-patches/0001-expose-gr-ctx-phys-via-debugfs.patch)` | provenance citation of the deleted helper, marked "removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01" at the file or block head, or a historical struct-field note |
| kernel/gpu/nvidia/ga10b_qmd.h:7 | `* the Linux-side helper at scripts/gpu-launch-common.c — both produce` | provenance citation of the deleted helper, marked "removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01" at the file or block head, or a historical struct-field note |
| kernel/gpu/nvidia/ga10b_qmd.h:39 | `* Mirrored from scripts/gpu-launch-common.h:104-148 — same encoder,` | provenance citation of the deleted helper, marked "removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01" at the file or block head, or a historical struct-field note |
| kernel/gpu/nvidia/ga10b_qmd.h:228 | `* SHARED_MEMORY_SIZE = 2048 and BARRIER_COUNT = 3 — gpu-kernel-mnist` | provenance citation of the deleted helper, marked "removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01" at the file or block head, or a historical struct-field note |
| kernel/gpu/oplib_dispatch.c:34 | `* scripts/gpu-launch-common.h (a Linux GPU helper, removed with Jetson` | provenance citation of the deleted helper, marked "removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01" at the file or block head, or a historical struct-field note |
| host-tools/gsp-harness/README.md:108 | `# handoff block written by scripts/gpu-channel-helper.c, including` | test or harness comment (P3's files) |
| host-tools/gsp-harness/test_ga10b_bringup.c:2127 | `* (gpu_submit_and_poll in scripts/gpu-launch-common.c) call this` | test or harness comment (P3's files) |
| host-tools/gsp-harness/test_ga10b_bringup.c:2293 | `* call-site (scripts/gpu-launch-common.c) only runs on Jetson and` | test or harness comment (P3's files) |
| host-tools/gsp-harness/test_ga10b_bringup.c:2536 | `* (observed empirically — gpu-kernel-mnist.c §"BARRIER_COUNT=3` | test or harness comment (P3's files) |

## Every hit

| file:line | text | class | justification |
|---|---|---|---|
| kernel/kernel.ld:14 | `* Entry point for ELF loaders (QEMU, kexec).` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/kernel.ld:87 | `* .data store faulted. Also satisfies kexec page alignment. */` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/kernel.ld:93 | `* orphan, ld put it after __data_end: kexec loaded it (it is in` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/kernel.ld:117 | `* IMPORTANT: The stack must be part of the data segment so that kexec` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/kernel.ld:119 | `* any section, which meant kexec's segment allocation didn't include it.` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/kernel-jetson.ld:74 | `* PE/COFF .data section layout. Also satisfies kexec page-alignment. */` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/kernel-jetson.ld:80 | `* orphan, ld put it after __data_end: kexec loaded it (it is in` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/kernel-jetson.ld:104 | `* IMPORTANT: The stack must be part of the data segment so that kexec` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/kernel-jetson.ld:106 | `* any section, which meant kexec's segment allocation didn't include it.` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/kernel-x86_64-kexec.ld:2 | `* kernel-x86_64-kexec.ld — SLM-OS x86-64 linker script, kexec variant.` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/kernel-x86_64-kexec.ld:7 | `* a kexec target — kexec-tools refuses to stage an ELF whose load` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/kernel-x86_64-kexec.ld:12 | `* KEXEC_BUILD=1 is passed to CMake.` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/kernel-x86_64-kexec.ld:24 | `/* Kernel loads at 512 MB (kexec destination well above running Linux). */` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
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
| kernel/net/lwip_slm.c:1935 | `* 40.8 Mbit/s (UEFI) / 292 (kexec), board->host 3.6 / 4.0, with 700-6500` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/net/sys_arch.c:111 | `* lwIP entrypoints (cmd_ping, cmd_telnetd, cmd_net) inherit the` | other | generic use of "inherit" (priority inheritance, firmware or register-layout inheritance), not the kexec path |
| kernel/ai_accel/hailo/hailo_control.c:113 | `* mutex's wait queue and get priority inheritance for free.` | other | generic use of "inherit" (priority inheritance, firmware or register-layout inheritance), not the kexec path |
| kernel/ai_accel/hailo/hailo_control.c:999 | `* RPC callers FIFO; priority inheritance is automatic.` | other | generic use of "inherit" (priority inheritance, firmware or register-layout inheritance), not the kexec path |
| kernel/sched/smp.c:708 | `* kexec entry, #1252, the cores Linux offlined sat at the 115.2 MHz` | comment history | marks the removed kexec path as history (#1252) |
| kernel/sched/preempt.c:170 | `* delivered in that window (a pending xudc IRQ 198 inherited from` | other | priority inheritance (pi_mutex, #1103) or generic "inherit"; unrelated to kexec |
| kernel/sched/preempt.c:181 | `* because Linux leaves xudc enabled across kexec. Pi 5 boots` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/sched/sched.c:769 | `* a fresh kexec. Telnet "fixes" it because lwIP/net_pump` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/sched/sched.c:889 | `* placement after the inheritance ends. A floor at or below the task's` | other | priority inheritance (pi_mutex, #1103) or generic "inherit"; unrelated to kexec |
| kernel/sched/sched.c:915 | `* inherited through a pi_mutex (#1103).` | other | priority inheritance (pi_mutex, #1103) or generic "inherit"; unrelated to kexec |
| kernel/sched/sched.c:928 | `* inherited through a pi_mutex is a floor on the result (#1103).` | other | priority inheritance (pi_mutex, #1103) or generic "inherit"; unrelated to kexec |
| kernel/sched/sched.c:939 | `/* No deadline: the base priority, or the inherited floor if higher */` | other | priority inheritance (pi_mutex, #1103) or generic "inherit"; unrelated to kexec |
| kernel/lib/lwip/test/unit/api/test_sockets.c:331 | `/* set s2 to non-blocking, not inherited from listener */` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/lwip/CHANGELOG:564 | `* snmp_structs.h, mib_structs.c, mib2.c: snmp: fixed ugly inheritance` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/lua/doc/lua.css:157 | `background-color: inherit ;` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/sched/ai/ai_inference.c:285 | `* themselves. The first call also inherits the channel (~2.8 ms` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/lib/lua/doc/manual.css:2 | `font-family: inherit ;` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/lua/doc/manual.css:3 | `font-size: inherit ;` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/lua/doc/manual.css:13 | `font-family: inherit ;` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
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
| kernel/lib/lwip/src/core/tcp_in.c:703 | `/* inherit socket options */` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/lwip/src/core/tcp_in.c:704 | `npcb->so_options = pcb->so_options & SOF_INHERITED;` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/lwip/src/include/lwip/apps/snmp_core.h:228 | `/** inherited "base class" members */` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/lwip/src/include/lwip/apps/snmp_core.h:245 | `/** inherited "base class" members */` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/lwip/src/include/lwip/apps/snmp_threadsync.h:87 | `/* inherited "base class" members */` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/lwip/src/include/lwip/apps/snmp_scalar.h:53 | `/** inherited "base class" members */` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/lwip/src/include/lwip/apps/snmp_scalar.h:89 | `/** inherited "base class" members */` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/wolfcrypt/include/wolfssl/quic.h:86 | `* SSL instances derived from it will inherit this. Provides all callbacks` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/wolfssh/VENDOR.md:51 | `wolfcrypt/ directory (wolfSSH inherits the same user_settings` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/wolfssh/include/wolfssh/internal.h:1108 | `MSGID_KEXECDH_INIT = 30,` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/wolfssh/include/wolfssh/internal.h:1114 | `MSGID_KEXECDH_REPLY = 31,` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/wolfssh/src/internal.c:4288 | `* This function also works as MSGID_KEXECDH_INIT (30). That message` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/wolfssh/src/internal.c:11286 | `* It is also the funciton used for MSGID_KEXECDH_REPLY. The parameters` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/wolfssh/src/internal.c:11289 | `* MSGID_KEXECDH_REPLY has K_S, the server'e ephemeral public key (Q_S),` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/wolfssh/src/internal.c:11291 | `* H is calculated the same for KEXDH and KEXECDH, and has some exceptions` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/wolfssh/src/internal.c:11955 | `msgId = MSGID_KEXECDH_INIT;` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/wolfssh/src/internal.c:11961 | `msgId = MSGID_KEXECDH_INIT;` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/wolfssh/src/internal.c:11967 | `msgId = MSGID_KEXECDH_INIT;` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/wolfssh/src/internal.c:11973 | `msgId = MSGID_KEXECDH_INIT;` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/usb/core/usb_core.c:893 | `* on the former Jetson kexec path, #1252). Mirror Linux's more` | comment history | marks the removed kexec path as history (#1252) |
| kernel/drivers/uart_tegra.c:110 | `* The firmware that ran before SLM-OS (UEFI; on the removed kexec` | comment history | marks the removed kexec path as history (#1252) |
| kernel/drivers/uart_tegra.c:193 | `* removed kexec entry, #1252).` | comment history | marks the removed kexec path as history (#1252) |
| kernel/drivers/uart_tegra.c:294 | `* returned stale data (measured on the removed kexec entry, #1252) — the same failure mode` | comment history | marks the removed kexec path as history (#1252) |
| kernel/drivers/uart_tegra.c:295 | `* documented for uart_putc (see the "UART LSR Read After Kexec" note` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/drivers/bpmp/ivc.c:100 | `* from the boot firmware; written for the removed kexec entry, #1252):` | comment history | marks the removed kexec path as history (#1252) |
| kernel/drivers/bpmp/ivc.c:117 | `* removed kexec entry, Linux).` | comment history | marks the removed kexec path as history (#1252) |
| kernel/drivers/bpmp/ivc.c:163 | `* (it shouldn't post-kexec but the protocol allows it), we need` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/drivers/pcie/pcie_c8_guard.h:44 | `/* The old name of -21, from when the non-UEFI Jetson boot was kexec` | comment history | marks the removed kexec path as history (#1252) |
| kernel/drivers/pcie/pcie_c8_guard.h:46 | `#define PCIE_C8_REFUSED_KEXEC        PCIE_C8_REFUSED_NOT_UEFI` | QEMU DIRECT | old name kept as an alias of the NOT_UEFI name for the QEMU tests that use it |
| kernel/mm/pmm.c:638 | `* On jetson-nano-2 after kexec, 1 to 2 suite boots in 10 end with a count` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/mm/pmm.c:1035 | `* jetson-nano-2, and the halt persists with it fixed (3 of 20 kexec suite` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/mm/pmm.c:1262 | `* extents that survived kexec but live in physical pages SLM-OS` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/mm/pmm.c:1422 | `/* User-registered reserves (e.g. GPU kexec handoff state — see` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/mm/pmm.c:1433 | `* the loader decides where it sits: kexec-tools puts it in the first` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/mm/pmm.c:1663 | `* bypass post-kexec means IOVA == phys for the camera path.` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/mm/pmm.c:1678 | `* On Jetson kexec, if pmm_init has run BEFORE vmm_init while` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/mm/pmm.c:1693 | `"from kexec; ensure vmm_init runs before pmm_init",` | other | pmm_init panic text naming the stale-cache cause first seen after kexec; pmm.c is outside the P2 brief, so not edited (flagged for integration) |
| kernel/mm/pmm.c:1707 | `"stale cache from kexec; ensure vmm_init runs "` | other | pmm_init panic text naming the stale-cache cause first seen after kexec; pmm.c is outside the P2 brief, so not edited (flagged for integration) |
| kernel/mm/kbuf.c:133 | `* slow path without needing the post-kexec PMM-fragmentation that` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/drivers/timer.c:74 | `* Jetson runs at NS-EL2/VHE post-kexec exactly like Pi 5 — the same` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/lib/wolfcrypt/src/wc_port.c:2145 | `if (tx_mutex_create(m, "wolfSSL Mutex", TX_NO_INHERIT) == 0)` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/wolfcrypt/src/wc_port.c:2968 | `UINT32                  inheritVal = 1;` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/wolfcrypt/src/wc_port.c:2974 | `M2MB_OS_MTX_SEL_CMD_INHERIT, inheritVal` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/wolfcrypt/src/wc_port.c:3071 | `if (tx_mutex_create(&ready->mutex, "wolfSSL Lock", TX_INHERIT)` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/include/oplib_weights_pool.h:19 | `* a v8 channel handoff before kexec, staged through a Copy Engine` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/include/oplib_weights_pool.h:20 | `* bounce; that path was removed with Jetson kexec boot.` | comment history | marks the removed kexec path as history (#1252) |
| kernel/drivers/usb/xhci/xusb_t234_cold.c:4 | `* The kexec path inherits a running controller from Linux. After a` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/drivers/usb/xhci/xusb_t234_cold.c:31 | `* kexec path never needed, and the CDC-ECM adapter on the lab topology` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/drivers/bpmp/hsp.c:52 | `* Read After Kexec") is to issue dsb sy *before* every read so a` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/drivers/bpmp/hsp.c:56 | `* reliable post-kexec on Jetson.` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/include/kbuf.h:8 | `* after the post-kexec memory layout settles (especially on Jetson` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/include/kbuf.h:127 | `* slow path without needing the post-kexec PMM-fragmentation pattern` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/drivers/usb/xhci/xhci_tegra.h:57 | `* post-kexec to confirm the wrapper aperture is reachable before the` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/drivers/usb/xhci/xhci_attach.h:19 | `* kexec until it was re-plugged. It was removed with Jetson kexec boot` | comment history | marks the removed kexec path as history (#1252) |
| kernel/drivers/usb/xhci/xhci_device.c:48 | `* the former kexec path, #1252).` | comment history | marks the removed kexec path as history (#1252) |
| kernel/drivers/usb/xhci/xhci_device.c:905 | `* On the former kexec path (#1252) the first read` | comment history | marks the removed kexec path as history (#1252) |
| kernel/drivers/usb/xhci/xhci_device.c:1169 | `* On the former kexec path (#1252), after a Linux authorized=0,` | comment history | marks the removed kexec path as history (#1252) |
| kernel/drivers/usb/xhci/xhci_device.c:1170 | `* Tegra sometimes inherited the USB2 root port still enabled but` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/drivers/usb/xhci/xhci_device.c:1212 | `* On Tegra234 (measured on the former kexec path, #1252), the` | comment history | marks the removed kexec path as history (#1252) |
| kernel/drivers/usb/xhci/xhci_device.c:1273 | `* Linux had enumerated before a kexec; it was removed with Jetson` | comment history | marks the removed kexec path as history (#1252) |
| kernel/drivers/usb/xhci/xhci_device.c:1274 | `* kexec boot (#1252).` | comment history | marks the removed kexec path as history (#1252) |
| kernel/include/camrtc.h:7 | `* kexec. This module is the prerequisite for everything camera-RTCPU` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/include/camrtc.h:29 | `* RCE state inheritance from kexec (verified live on jetson-nano-1,` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/include/camrtc.h:37 | `* Linux's kexec .shutdown callback for tegra-camera-rtcpu` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/include/camrtc.h:183 | `* On Tegra234 post-kexec, Linux disables SMMU translation as part` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/include/camrtc.h:238 | `* aperture (no SMMU translation post-kexec). The geometry` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/include/bpmp.h:6 | `* processor. The BPMP survives kexec transitions because it's a` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/include/slm_prog.h:141 | `/* The old name, from when the non-UEFI Jetson boot was kexec (#1252);` | comment history | marks the removed kexec path as history (#1252) |
| kernel/include/slm_prog.h:143 | `#define SLM_PROG_WHY_KEXEC  SLM_PROG_WHY_NOT_UEFI` | QEMU DIRECT | old name kept as an alias of the NOT_UEFI name for the QEMU tests that use it |
| kernel/include/camrtc_layout.h:65 | `* post-kexec means IOVA == phys for the camera path. */` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/tests/test_passwd.c:51 | `* inheriting prior-test state. */` | other | generic use of "inherit" (priority inheritance, firmware or register-layout inheritance), not the kexec path |
| kernel/include/imx219_session.h:25 | `* inheriting mutex (pi_mutex). Every caller that reads or changes the` | other | generic use of "inherit" (priority inheritance, firmware or register-layout inheritance), not the kexec path |
| kernel/include/oplib_pool.h:28 | `* kexec path, #1252). Slot 0 holds the staged SASS bytes (more than` | comment history | marks the removed kexec path as history (#1252) |
| kernel/include/oplib_pool.h:50 | `* and the kexec fallback) are sized to the library instead: SASS takes` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/usb/class/cdc_ecm.c:789 | `* after boot (e.g. Jetson post-kexec re-plug, see #309) gets` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/drivers/macb.c:672 | `* any stale upper-32-bit state left over from firmware / kexec` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/drivers/macb.c:880 | `* any stale upper-32-bit state left over from firmware / kexec` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/include/vmm.h:391 | `* so it inherits that contract — torn reads if a concurrent writer` | other | generic use of "inherit" (priority inheritance, firmware or register-layout inheritance), not the kexec path |
| kernel/tests/test_harness.h:70 | `/* Priority inheritance mutex tests */` | other | generic use of "inherit" (priority inheritance, firmware or register-layout inheritance), not the kexec path |
| kernel/drivers/sdhci.c:1125 | `* sdhci driver inherits a powered card. For SLM-OS bare-metal handoff` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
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
| kernel/drivers/bpmp/bpmp.c:7 | `* MRQ round-trip post-kexec (root causes: wrong IVC struct layout,` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/drivers/bpmp/mrq.c:30 | `/* How long to wait for the handshake — can be longer post-kexec when` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/tests/test_eviction.c:1233 | `* has been inherited from Linux pre-kexec. Only mlp is affected` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_eviction.c:1265 | `* --preserve-for-kexec. */` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/lib/lwip/src/include/lwip/ip.h:114 | `/* These flags are inherited (e.g. from a listen-pcb to a connection-pcb): */` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/lwip/src/include/lwip/ip.h:115 | `#define SOF_INHERITED   (SOF_REUSEADDR\|SOF_KEEPALIVE)` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/drivers/pcie/pcie_tegra234_c8_cold.c:1557 | `* (from SoC reset); 0.000 when a stamp was not recorded (kexec). */` | comment history | marks the removed kexec path as history (#1252) |
| kernel/drivers/usb/xhci/xhci.c:277 | `* domains are up. Post-kexec, first-hardware testing (jetson-nano-1,` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/drivers/usb/xhci/xhci.c:287 | `* bits on kexec teardown, we'll set it here before RUN=1 runs. The` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/drivers/usb/xhci/xhci.c:333 | `* the bit we most expect to have been cleared by Linux's kexec` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/drivers/usb/xhci/xhci.c:412 | `* OS post-kexec.` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/drivers/usb/xhci/xhci.c:415 | `* is strong evidence the Falcon didn't survive the kexec handoff.` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/drivers/usb/xhci/xhci.c:461 | `* DANGEROUS ON SLM-OS AT NS EL2 POST-KEXEC: the BAR2+0x1000 write` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/drivers/usb/xhci/xhci.c:530 | `* (That result was measured on the former kexec path, #1252.) It is` | comment history | marks the removed kexec path as history (#1252) |
| kernel/drivers/usb/xhci/xhci.c:723 | `* (On the former kexec path these were Linux's leftover pointers,` | comment history | marks the removed kexec path as history (#1252) |
| kernel/drivers/usb/xhci/xhci.c:1343 | `* kexec path (#1252, not retested after UEFI-direct boot):` | comment history | marks the removed kexec path as history (#1252) |
| kernel/drivers/usb/xhci/xhci.c:1356 | `*   same failure class as the nvgpu post-kexec RAS error that` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/drivers/usb/xhci/xhci.c:1357 | `*   the Linux kexec helper worked around with runtime_pm_suspend.` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/drivers/usb/xhci/xhci.c:1358 | `*   No equivalent pre-kexec path exists for xusb yet.` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/drivers/usb/xhci/xhci.c:1363 | `*   finished before our kexec-inherited code runs. From NS EL2` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/drivers/usb/xhci/xhci.c:1364 | `*   post-kexec the aperture appears readable at offset 0 but` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/drivers/usb/xhci/xhci.c:1496 | `* xhci_hcd_port_status call. (On the former kexec path, #1252, the` | comment history | marks the removed kexec path as history (#1252) |
| kernel/drivers/usb/xhci/xhci.c:1545 | `* register at BAR2+0x01c or from BAR2[0]. Three post-kexec` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/tests/test_syscall.c:704 | `* The #1079 failure came from state a kexec from Linux leaves on Jetson,` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_syscall.c:705 | `* which QEMU can't produce, so mmaptest after slmos-kexec on hardware` | comment history | test-file comment (P3's) naming the deleted helper as past context |
| kernel/mm/ncmem.c:146 | `* there now: it held the Linux -> SLM-OS kexec handoff blocks, and` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/mm/ncmem.c:148 | `* (devctx, input ctx, EP0 ring), all removed with Jetson kexec boot` | comment history | marks the removed kexec path as history (#1252) |
| kernel/mm/ncmem.c:165 | `* is allocated from it. On Jetson CPU 0 is not reset across kexec or` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/mm/ncmem.c:180 | `* former kexec path, #1252, it was the only pass).` | comment history | marks the removed kexec path as history (#1252) |
| kernel/mm/ncmem.c:185 | `* kexec handoff, Linux wrote it only through ioremap_wc, which arm64` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/tests/test_pmm.c:245 | `* kexec boot has about a hundred such pages, left by the carve-outs for` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_pmm.c:246 | `* the GPU state it inherits, so both proofs failed on every Jetson kexec` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_pmm.c:405 | `* The state the two tests above meet after a Jetson kexec boot (#1109,` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_pmm.c:435 | `* list (the Jetson kexec state; regression test for the #1109 failures` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_pmm.c:1322 | `* init that no free block overlaps it. On Jetson kexec the loader puts the` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_pmm.c:1356 | `/* The kexec layout of #1244: blob starts below the (64 KB aligned) end of` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_pmm.c:1395 | `* kexec, Pi 5). */` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_pmm.c:1561 | `* production caller is ga10b_kexec_handoff_register_reserves in` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_pmm.c:1640 | `/* Clean up so a later test doesn't inherit a full table — defensive` | other | generic use of "inherit" (priority inheritance, firmware or register-layout inheritance), not the kexec path |
| kernel/tests/test_slm_prog.c:1099 | `/* The boot's own backend (#1231). kexec, QEMU, Pi 5 and x86-64 have` | QEMU DIRECT | test of the non-UEFI (QEMU DIRECT) arm; test files are P3's |
| kernel/tests/test_slm_prog.c:1188 | `TEST_ASSERT_EQUAL_STRING(SLM_PROG_WHY_KEXEC, slm_prog_reason_for(false, true, false, false));` | QEMU DIRECT | old name kept as an alias of the NOT_UEFI name for the QEMU tests that use it |
| kernel/tests/test_slm_prog.c:1202 | `/* This boot's own state (#1231). kexec, QEMU, Pi 5 and x86-64 have no` | QEMU DIRECT | test of the non-UEFI (QEMU DIRECT) arm; test files are P3's |
| kernel/tests/test_slm_prog.c:1205 | `* and no reason, in particular not the kexec one. */` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_slm_prog.c:1212 | `TEST_ASSERT_EQUAL_STRING(SLM_PROG_WHY_KEXEC, slm_prog_unavailable_reason());` | QEMU DIRECT | old name kept as an alias of the NOT_UEFI name for the QEMU tests that use it |
| kernel/tests/test_xhci_tegra.c:138 | `* silently mask itself until a future kexec variant exposed it.` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_boot_models.c:1173 | `* boot whose stub read models has both; kexec, QEMU and a UEFI boot with no` | QEMU DIRECT | test of the non-UEFI (QEMU DIRECT) arm; test files are P3's |
| kernel/drivers/i2c/i2c_tegra.c:76 | `* clock running, which is the normal post-kexec state for cam_i2c.` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/include/slm_ffi.h:1225 | `* channel inherit failed, dispatch timed out, etc.). On non-Jetson` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/lib/lwip/src/include/lwip/apps/snmp_table.h:61 | `/** inherited "base class" members */` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/lwip/src/include/lwip/apps/snmp_table.h:107 | `/* inherited "base class" members */` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/drivers/camrtc/camrtc.c:120 | `* for LSR polling (see "UART LSR Read After Kexec" in the root` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/drivers/camrtc/camrtc.c:268 | `* kexec entry (#1252), where Linux's kexec` | comment history | marks the removed kexec path as history (#1252) |
| kernel/drivers/camrtc/camrtc.c:274 | `* kexec, R5 stops executing (clock-gated) even though` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/drivers/camrtc/camrtc.c:281 | `* kexec. Verified live on jetson-nano-1: after this sequence` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/drivers/camrtc/camrtc.c:352 | `* pre-handshake state from kexec usually has FULL clear, but` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/drivers/camrtc/camrtc.c:638 | `*     With SMMU translation disabled by Linux pre-kexec, RCE sees` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/drivers/camrtc/camrtc.c:972 | `* through the (post-kexec, bypass) SMMU, so a DSB is sufficient` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/include/pcie.h:179 | `* Optional — backends that inherit programmed BARs from firmware` | other | generic use of "inherit" (priority inheritance, firmware or register-layout inheritance), not the kexec path |
| kernel/include/sched.h:68 | `* data after a Jetson kexec). Exposed only so tests can run it on a` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/include/sched.h:117 | `* Recompute task->effective_priority from its base, deadline and inherited` | other | priority inheritance (pi_mutex, #1103) or generic "inherit"; unrelated to kexec |
| kernel/mm/vmm.c:1444 | `* After kexec Linux puts the DTB in low RAM, which is mapped; UEFI` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/mm/vmm.c:1615 | `* per-core CPU frequency (NDIV) registers. Linux's kexec offlines` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/tests/test_boot_path.h:5 | `* kexec boot, QEMU -kernel and x86-64 have no SLM-OS-built GPU channel` | QEMU DIRECT | test of the non-UEFI (QEMU DIRECT) arm; test files are P3's |
| kernel/tests/test_boot_path.h:11 | `* of assuming the kexec boot's state.` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_boot_path.h:22 | `* must then be 1. On every other boot (kexec, QEMU, Pi 5, x86-64) it must` | QEMU DIRECT | test of the non-UEFI (QEMU DIRECT) arm; test files are P3's |
| kernel/include/boot_entropy.h:4 | `* A kexec boot gets an 8-byte /chosen/kaslr-seed from kexec-tools and Pi 5` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/tests/test_blob_autoload.c:1814 | `* runs later inherited it: test_proactive_load_balance_redirect saw S5` | other | generic use of "inherit" (priority inheritance, firmware or register-layout inheritance), not the kexec path |
| kernel/lib/wolfcrypt/src/hmac.c:304 | `* generated from that password can claim to inherit the needed security` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/wolfcrypt/src/hmac.c:312 | `* passwords shall inherit a security strength of zero` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/drivers/bpmp/hsp.h:98 | `* at its own boot time; the wait may block post-kexec while BPMP re-arms.` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/gpu/nvidia/ga10b_prog.h:9 | `* nothing can stay queued. Each call also runs the post-kexec FECS` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/drivers/bpmp/ivc.h:84 | `* sides' counters during this handshake, which is how a post-kexec` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/tests/test_efi_reloc.c:219 | `* object). A QEMU -kernel or kexec boot leaves both at their` | QEMU DIRECT | test of the non-UEFI (QEMU DIRECT) arm; test files are P3's |
| kernel/tests/test_efi_reloc.c:374 | `/* A -kernel / kexec boot (this suite) never ran the stub's fast path. */` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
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
| kernel/include/platform.h:94 | `*   - SLM-OS runs at EL2 after kexec (confirmed via PSCI probe)` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/include/platform.h:154 | `* SLM-OS boots at EL2/VHE on Jetson (kexec-from-Linux entry path` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/include/platform.h:226 | `* After kexec, the watchdog continues running and will reset the` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/include/platform.h:281 | `* on the removed kexec path, #1252.)` | comment history | marks the removed kexec path as history (#1252) |
| kernel/include/platform.h:364 | `* alive across kexec, so SLM-OS has no reason to touch the EVP/AST` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/include/eth_rtl8169.h:9 | `* A kexec boot never touches C8.` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/include/eth_rtl8169.h:37 | `* on a kexec boot, or before C8 is powered after a UEFI-direct boot,` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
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
| kernel/include/ncmem.h:71 | `* On Jetson, CPU 0 is not reset across kexec or the UEFI hand-off, so` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/drivers/usb/xhci/xusb_t234_padctl.h:5 | `* After a kexec from Linux the pads are already programmed; after a` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/include/oplib_gpu_as.h:11 | `* Linux helper built before kexec, with mappings added to Linux's page` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/include/oplib_gpu_as.h:12 | `* tables, went with Jetson kexec boot, #1252.)` | comment history | marks the removed kexec path as history (#1252) |
| kernel/include/oplib_gpu_as.h:36 | `const char *name;           /* "kexec-gmmu" / "cold-vm", for logs */` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/include/oplib_gpu_as.h:147 | `* chunks. Unlike the kexec pool (IOVMM-stitched, phys unknown, filled` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/arch/x86_64/rng.c:12 | `* is QEMU + test-pc for SEC2 inheritance experiments. RDRAND is wired` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/include/gpio_tegra.h:18 | `* derivation and the open-question list around post-kexec ENABLE` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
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
| kernel/include/imx219.h:15 | `*      at boot, but the assignment can revert across kexec.` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/include/imx219.h:24 | `*      boot, tegra_i2c_init after kexec), unless it is already powered.` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/include/imx219.h:137 | `* tegra_i2c_cam_bus. Otherwise, on the kexec path (Linux left the` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/include/imx219.h:189 | `* controller up again (tegra_i2c_init after kexec, the cold run after` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/arch/arm64/boot.S:54 | `* kexec-tools places the DTB at the first` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/arch/arm64/boot.S:342 | `* The kernel is linked to run with PA == link address (kexec` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/arch/arm64/boot.S:419 | `* kexec entry because peripheral clocks/power were not configured` | comment history | marks the removed kexec path as history (#1252) |
| kernel/arch/arm64/boot.S:500 | `* inheriting the firmware default.` | other | generic use of "inherit" (priority inheritance, firmware or register-layout inheritance), not the kexec path |
| kernel/arch/arm64/boot.S:777 | `*   - SLM-OS enters at EL2 after kexec (via PSCI SYSTEM_OFF probe)` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/arch/arm64/boot.S:787 | `* UART clocks: UARTA needs /dev/ttyTHS1 open before kexec.` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/arch/arm64/boot.S:811 | `* Gated on CurrentEL == EL2. Kexec-from-Linux enters at EL2 from` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/arch/arm64/boot.S:856 | `* vectors. (Added for stale Linux timer IRQs on the removed kexec` | comment history | marks the removed kexec path as history (#1252) |
| kernel/arch/arm64/boot.S:892 | `* History (#1079): the removed Linux kexec entry (#1252) reached here` | comment history | marks the removed kexec path as history (#1252) |
| kernel/arch/arm64/boot.S:943 | `* kexec entry, stale Linux timers and peripherals, #1252) must not be` | comment history | marks the removed kexec path as history (#1252) |
| kernel/arch/arm64/boot.S:1130 | `*     in DRAM directly. A follow-up reader (kexec-from-Linux,` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/include/tegra_cpufreq.h:15 | `* Why SLM-OS touches this (#1053): Linux's kexec offlines every CPU but` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/include/tegra_cpufreq.h:19 | `* and runs ~12x slower than CPUs 0-3 after kexec.` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/include/tegra_cpufreq.h:62 | `* it at (on the removed kexec path, the cpufreq policy max that the` | comment history | marks the removed kexec path as history (#1252) |
| kernel/include/tegra_cpufreq.h:73 | `* up (kexec: offlined core at the floor) or down (UEFI: PSCI-booted` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/include/tegra_cpufreq.h:79 | `* NDIV for cpu ndiv <n> (#1204 diagnostic, kexec-sunset Phase 3 entry):` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/include/tegra_cpufreq.h:92 | `* after kexec, #26 lowers it after UEFI-direct boot). Call after the` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/include/tegra_cpufreq.h:101 | `* UEFI-direct boots at the kexec clock (1344 MHz, NDIV 105). Returns the` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/include/task.h:185 | `/* Priority inherited through a pi_mutex (#1103), 0 when none. Kept` | other | priority inheritance (pi_mutex, #1103) or generic "inherit"; unrelated to kexec |
| kernel/include/task.h:189 | `/* PI mutexes this task holds. The inherited priority is dropped only` | other | priority inheritance (pi_mutex, #1103) or generic "inherit"; unrelated to kexec |
| kernel/include/oplib_cold.h:21 | `* (On the removed kexec path the library was mapped into the channel a` | comment history | marks the removed kexec path as history (#1252) |
| kernel/include/oplib_cold.h:31 | `* the same instance block); otherwise every consumer keeps the kexec` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/gpu/oplib_cold.c:311 | `/* Same static probe nvgpu oplib stage runs on the kexec path. */` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/gpu/nvidia/ga10b_mnist_pipeline.h:6 | `* helper, removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01) built before` | comment history | marks the removed kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_mnist_pipeline.h:7 | `* kexec when run with --preserve-for-kexec --qmd-pool (the v7` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/gpu/oplib_dispatch.c:35 | `* kexec boot, #1252):` | comment history | marks the removed kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_mnist_pipeline.c:6 | `* is named: the Linux GPU helpers, removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01.` | comment history | marks the removed kexec path as history (#1252) |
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
| kernel/src/shell_clocks.c:92 | `* state query, so reset lines are not shown. Run it on a kexec and a` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/include/i2c_tegra.h:29 | `* after kexec), which imx219_cam_bus_ensure_powered and the other` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/include/i2c_tegra.h:131 | `* controller (tegra_i2c_init after kexec, the cold run after UEFI) and` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/include/i2c_tegra.h:236 | `bool     ran;            /* false: never run (kexec boot, or off Jetson) */` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/include/i2c_tegra.h:250 | `* otherwise (kexec boot, where Linux left the controller clocked, or a` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/include/i2c_tegra.h:264 | `* (after kexec Linux has left cam_i2c clocked). On a cold run it returns` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/include/i2c_tegra.h:292 | `* timings, flush FIFOs. Idempotent — Linux's pre-kexec configuration` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/gpu/nvidia/ga10b_channel_handoff.h:9 | `* find after a kexec; that path was removed with Jetson kexec boot` | comment history | marks the removed kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_channel_handoff.h:51 | `*    classification post-kexec).` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/gpu/nvidia/ga10b_channel_handoff.h:65 | `* SLM-OS channel inherit accepts any of` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/gpu/nvidia/ga10b_channel_handoff.h:128 | `* called with --preserve-for-kexec. SLM-OS's nvgpu launch-kernel` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/gpu/nvidia/ga10b_channel_handoff.h:167 | `* pre-kexec). input_buf_phys is the CPU-physical address of` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/gpu/nvidia/ga10b_channel_handoff.h:207 | `* that isn't formally guaranteed across kexec. The` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/gpu/nvidia/ga10b_channel_handoff.h:280 | `* PTEs covering the entire pool post-kexec (#788 Stage 4),` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/gpu/nvidia/ga10b_channel_handoff.h:335 | `* Jetson kexec boot, #1252).` | comment history | marks the removed kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_channel_handoff.h:339 | `* GR ctx state in DRAM that FECS may try to load post-kexec` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/gpu/nvidia/ga10b_cold_pipelines.h:10 | `* built on Linux (the Linux GPU helpers, removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01) kernel-side, in the VM` | comment history | marks the removed kexec path as history (#1252) |
| kernel/lib/wolfcrypt/include/wolfssl/ssl.h:635 | `unsigned int   inherit_flags;` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/lib/wolfcrypt/include/wolfssl/ssl.h:2173 | `WOLFSSL_API int wolfSSL_X509_VERIFY_PARAM_inherit(WOLFSSL_X509_VERIFY_PARAM *to,` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua); generic English "inherit", not SLM-OS kexec |
| kernel/gpu/nvidia/ga10b_qmd.h:9 | `* removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01.)` | comment history | marks the removed kexec path as history (#1252) |
| kernel/include/oplib_dispatch.h:80 | `* inherited GPU channel.` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/include/oplib_dispatch.h:86 | `* completion). The dispatcher reuses the inherited handoff's` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/tests/test_mpidr_lookup.c:141 | `* IRQs to NS-EL2, an inherited xudc IRQ delivered between the boot IRQ` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/include/boot_source.h:9 | `* GPU via ga10b_cold.c #1088). Until the kexec sunset (#1252, ADR 0018)` | comment history | marks the removed kexec path as history (#1252) |
| kernel/include/boot_source.h:10 | `* Jetson could also be entered by kexec from Linux, with peripherals` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/include/boot_source.h:24 | `* firmware, x86-64 Multiboot2 and the x86 kexec lab harness) or UEFI` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/include/boot_source.h:40 | `* firmware, x86-64 multiboot2 (and the x86 kexec lab harness).` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/include/boot_source.h:56 | `* Supported entries (kexec sunset, #1252, ADR 0018). Jetson boots` | comment history | marks the removed kexec path as history (#1252) |
| kernel/include/boot_source.h:58 | `* be a kexec from Linux, or a value that is neither) is refused.` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/include/boot_source.h:60 | `* Pi 5 firmware and x86-64 Multiboot2 (including the x86 kexec lab` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/include/gpu_handoff.h:12 | `* slm_gpu_handoff_v1_t, a descriptor a pre-kexec L4T loader was to` | comment history | marks the removed kexec path as history (#1252) |
| kernel/include/gpu_handoff.h:13 | `* stage across the Linux -> SLM-OS kexec. That loader was never` | comment history | marks the removed kexec path as history (#1252) |
| kernel/include/gpu_handoff.h:14 | `* written, and the struct went with the Jetson kexec path (#1252).` | comment history | marks the removed kexec path as history (#1252) |
| kernel/arch/arm64/exceptions.c:392 | `* 166 / INTID 198 — inherited from Linux's pre-kexec state)` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/arch/arm64/exceptions.c:397 | `* it on, SLM-OS doesn't claim it" inheritance case.` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/gpu/nvidia/ga10b_bringup.h:420 | `* Jetson kexec boot, #1252). */` | comment history | marks the removed kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_bringup.h:582 | `* a Linux launcher wrote went with Jetson kexec boot, #1252.)` | comment history | marks the removed kexec path as history (#1252) |
| kernel/arch/x86_64/bzimage_entry.S:6 | `* at phys KERNEL_PHYS + 0x200 = 0x20000200 — kexec-tools'` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/arch/x86_64/bzimage_entry.S:12 | `*   CS     : 0x10 — flat 4 GB exec/read, L=1 (kexec boot GDT)` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/arch/x86_64/bzimage_entry.S:13 | `*   DS/ES/SS: 0x18 — flat 4 GB r/w (kexec boot GDT)` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/arch/x86_64/bzimage_entry.S:19 | `* uses trampoline32.S to transition to long mode), kexec hands us a` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/arch/x86_64/bzimage_entry.S:33 | `* entry64 keeps the kexec and GRUB paths converged at the earliest` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/arch/x86_64/bzimage_entry.S:77 | `/* Clear multiboot_ptr — no Multiboot info in kexec handoff. */` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/tests/test_oplib_pool.c:73 | `* Both halves are needed: a kexec or QEMU boot with a staged pool is a` | QEMU DIRECT | test of the non-UEFI (QEMU DIRECT) arm; test files are P3's |
| kernel/arch/arm64/efi_stub.c:643 | `* as the kexec path provides. Copying the image to the link address` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/arch/arm64/efi_stub.c:884 | `* Kexec path doesn't pass through here (it jumps straight to` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/tests/test_tegra_cpufreq.c:13 | `*     87 = 1113.6, 105 = 1344; post-kexec CPUs 4-5 read NDIV 9 = 115.2.` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_tegra_cpufreq.c:78 | `/* kexec (#1053): offlined core at the floor is raised to CPU 0.` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_tegra_cpufreq.c:91 | `* kexec clock (1344 MHz). Above the table (157, the PSCI request) and the` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_kernel_cmd.c:130 | `* test gets a fresh acquire path rather than inheriting a cached` | other | generic use of "inherit" (priority inheritance, firmware or register-layout inheritance), not the kexec path |
| kernel/src/coherency.c:1102 | `* docs/archive/coherency-gauntlet/c2-hw/jetson-kexec-neg-run1-contaminated.txt).` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/tests/test_vmm.c:1160 | `* (0x5000) while the xHCI slot-3 kexec handoff lived at +0x1000..+0x5000;` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_vmm.c:1161 | `* that handoff was removed with Jetson kexec boot (#1252), so a value` | comment history | test comment recording what was removed (#1252) |
| kernel/tests/test_camera.c:955 | `* kexec and the UEFI-direct boot source, imx219_cam_bus_ensure_powered` | QEMU DIRECT | test of the non-UEFI (QEMU DIRECT) arm; test files are P3's |
| kernel/tests/test_camera.c:1557 | `* runs the cold sequence (set_parent before init); kexec, or a bus` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_camera.c:1579 | `/* kexec, bus unpowered: init only (Linux left the clock running). */` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_camera.c:1591 | `* or controller call (after kexec Linux has left the controller` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_camera.c:3320 | `* post-kexec — see kernel/drivers/camrtc/camrtc.c + closed` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_net.c:2581 | `* netif and reset state. A wedge required a full kexec.` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/gpu/oplib_weights_pool.c:10 | `* + clean into the chunks. The kexec path's helper-published pool and` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/gpu/oplib_weights_pool.c:11 | `* its Copy Engine bounce staging were removed with Jetson kexec boot` | comment history | marks the removed kexec path as history (#1252) |
| kernel/src/shell_sys.c:302 | `* cpu ndiv 105 for the old kexec-boot clock (1344 MHz).` | comment history | marks the removed kexec path as history (#1252) |
| kernel/src/shell_sys.c:5261 | `* the xusb clocks weren't held through kexec).` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/src/shell_sys.c:5281 | `shell_puts("xhci: not live (clocks gated? check slmos-kexec)\r\n");` | other | cmd_xhci string, already reworded on P5's branch; left untouched here per the coordinator |
| kernel/src/shell_sys.c:7370 | `* through Linux's page tables after a kexec, was removed` | comment history | marks the removed kexec path as history (#1252) |
| kernel/src/shell_sys.c:10768 | `*      0x10DE:0x229c if the RC survived kexec).` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/src/shell_sys.c:11105 | `* state (originally clocks a Linux kexec helper had held, #1252). */` | comment history | marks the removed kexec path as history (#1252) |
| kernel/src/shell_sys.c:11140 | `*                   pre-kexec link survives — if so, the problem` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/src/shell_sys.c:11475 | `*   2. The IMX219-A DT overlay loaded by Linux pre-kexec (configure` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/src/shell_sys.c:11479 | `*      regulator topology is set up. SLM-OS inherits all of that.` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/src/shell_sys.c:11730 | `* post-kexec, then runs the HELLO + PROTOCOL + RESUME handshake to` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/src/shell_sys.c:11737 | `* Expected output on a working setup (kexec from Linux with no` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/gpu/nvidia/ga10b_chan.h:6 | `* helper, removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01) made nvgpu` | comment history | marks the removed kexec path as history (#1252) |
| kernel/tests/test_slm_shell.c:401 | `* boot (#1231). With no SLM-OS-built channel (kexec, QEMU) it is the` | QEMU DIRECT | test of the non-UEFI (QEMU DIRECT) arm; test files are P3's |
| kernel/tests/test_slm_shell.c:451 | `* --gpu on needs a GPU program (#1231). With no channel (kexec, QEMU)` | QEMU DIRECT | test of the non-UEFI (QEMU DIRECT) arm; test files are P3's |
| kernel/tests/test_slm_shell.c:484 | `TEST_ASSERT_NOT_NULL(strstr(cap.buf, SLM_PROG_WHY_KEXEC));` | QEMU DIRECT | old name kept as an alias of the NOT_UEFI name for the QEMU tests that use it |
| kernel/gpu/nvidia/ga10b_cold.c:1177 | `* Jetson kexec boot, #1252): shaders from the embedded operator library, weights from` | comment history | marks the removed kexec path as history (#1252) |
| kernel/src/main.c:209 | `* any spinlock is used (cheap and CPU-local; kept from the kexec` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/src/main.c:229 | `* a kexec from Linux) stays halted instead of being reset.` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/src/main.c:454 | `* maintenance can't reach it. After kexec it still holds` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/src/main.c:523 | `* owner (#750 was Linux's xudc IRQ 198 on the old Jetson kexec path) is taken` | comment history | marks the removed kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_cold_pipelines.c:8 | `* scripts/gpu-launch-common.c: the Linux GPU helpers, removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01.` | comment history | marks the removed kexec path as history (#1252) |
| kernel/arch/x86_64/x86_lapic_consts.h:23 | `* but short enough that a kexec-disabled PIT can't hang boot. Used` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/src/slm_ffi.c:697 | `*   ~300 ms one-time on first call (measured on the old kexec` | comment history | marks the removed kexec path as history (#1252) |
| kernel/src/slm_ffi.c:698 | `*           inherit path: inherit + channel scan + uart_printf).` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/src/slm_ffi.c:797 | `* inherited from Linux (where #644's L2 evict also went); it was` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/src/slm_ffi.c:1010 | `* inherited from Linux; kept on the cold channel (#1252, D1). Cost:` | comment history | marks the removed kexec path as history (#1252) |
| kernel/src/slm_ffi.c:1987 | `* kexec handoff was the other source; it went with Jetson kexec boot,` | comment history | marks the removed kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_cold.h:6 | `* has run on the GSP and FECS/GPCCS hold no ucode. The kexec path` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/gpu/nvidia/ga10b_cold.h:7 | `* inherits all of that from Linux; this module rebuilds it, following` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/arch/x86_64/trampoline32.S:18 | `/* Multiboot v1 (the older format) — added for kexec-tools which has` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/arch/x86_64/trampoline32.S:40 | `* Explicit MULTIBOOT_HEADER_TAG_ENTRY_ADDRESS (type=3) points kexec` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/arch/x86_64/trampoline32.S:41 | `* at _start. Without it, kexec-tools' multiboot2-x86 loader falls` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/arch/x86_64/trampoline32.S:43 | `* paths (purgatory, older kexec-tools builds) reportedly ignore` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/arch/x86_64/trampoline32.S:48 | `/* Multiboot v1 header comes first so kexec's multiboot-x86 loader` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/arch/x86_64/trampoline32.S:50 | `* KiB). GRUB and kexec --type=multiboot2-x86 continue to find the` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/arch/x86_64/trampoline32.S:95 | `* left in a usable state by the previous bootloader (kexec may` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/arch/arm64/mmu.S:50 | `* loader-side clean (Pi 5 cold reset, the kexec segment flush, the EFI` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/arch/arm64/mmu.S:62 | `* remap (NC region change, kexec teardown, etc.) the dsb nsh is` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/arch/x86_64/lapic.c:117 | `* kexec'd from a Linux that had x2APIC enabled — Linux's` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/arch/x86_64/lapic.c:174 | `* Mask every LVT entry that could carry a stale vector inherited from` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/arch/x86_64/lapic.c:252 | `* kexec time (Linux enables x2APIC on all CPUs) stays there` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/arch/x86_64/lapic.c:386 | `* works across kexec handoffs); falls back to a PIT-based busy-wait` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/arch/x86_64/lapic.c:389 | `* channel 2 (seen on recent Intel PCHs post-kexec) can't hang the` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/arch/x86_64/lapic.c:426 | `* Without this cap, a kexec-inherited disabled PIT hangs the` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/arch/x86_64/lapic.c:439 | `"(likely disabled by chipset post-kexec)\n");` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/arch/arm64/efi_rng.c:5 | `* UEFI-direct boot receives has no /chosen/rng-seed or kaslr-seed (a kexec` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/arch/arm64/efi_rng.c:6 | `* boot gets an 8-byte kaslr-seed from kexec-tools), so the seed comes from` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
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
| kernel/gpu/nvidia/ga10b_bringup.c:307 | `* GA10B inherits the TU104 usermode register layout, so the doorbell` | other | generic use of "inherit" (priority inheritance, firmware or register-layout inheritance), not the kexec path |
| kernel/gpu/nvidia/ga10b_bringup.c:987 | `* 3-point evict; #723 narrowed to post-launch only). The post-kexec` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/gpu/nvidia/ga10b_bringup.c:989 | `* with Jetson kexec boot (#1252).` | comment history | marks the removed kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_bringup.c:1135 | `* the DRAM scan that found it after a kexec were removed with Jetson` | comment history | marks the removed kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_bringup.c:1136 | `* kexec boot (#1252).` | comment history | marks the removed kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_bringup.c:1223 | `*      match — the bug that blocked end-to-end v7 inherit on` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/gpu/nvidia/ga10b_bringup.c:1233 | `*      IOVMM-stitched weights pool post-kexec instead of just` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/gpu/nvidia/ga10b_bringup.c:1237 | `* Phase 6 inherit accepts all eight; launch_kernel version-gates` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/gpu/nvidia/ga10b_bringup.c:1340 | `* the inherited channel is live and PBDMA is consuming our work.` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/gpu/nvidia/ga10b_bringup.c:1349 | `* class binding / SET_OBJECT is required for the inherit path.` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/gpu/nvidia/ga10b_bringup.c:1444 | `* because channel state resets across kexec cycles are` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/gpu/nvidia/ga10b_bringup.c:1537 | `/* Copy a freshly-built pushbuffer into the inherited pb_phys region,` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/gpu/nvidia/ga10b_bringup.c:1604 | `* inherits the trail.` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/gpu/nvidia/ga10b_bringup.c:1744 | `* fb_mmu_fault_inst — both of which can hold garbage post-kexec or` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/gpu/nvidia/ga10b_bringup.c:1769 | `* MMIO apertures or unmapped regions post-kexec; reading those` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/gpu/nvidia/ga10b_bringup.c:1858 | `* or stale post-kexec garbage; print but skip the dump if 0. */` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/gpu/nvidia/ga10b_bringup.c:1991 | `* access — stale inherited TLB), distinct from the <=0xf` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/gpu/nvidia/ga10b_bringup.c:2042 | `/* Bound pb_dwords against the inherited pushbuffer size before any` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/gpu/nvidia/ga10b_bringup.c:2077 | `* from a prior run or from the Linux helper's pre-kexec` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/gpu/nvidia/ga10b_bringup.c:2277 | `* channel that's either fresh-inherited or has already passed the` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/gpu/nvidia/ga10b_bringup.c:2379 | `* from the inherited handoff's pipeline_ops_phys) and the new` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/gpu/nvidia/ga10b_bringup.c:3137 | `* helper's channel went with Jetson kexec boot (#1252). */` | comment history | marks the removed kexec path as history (#1252) |
| kernel/arch/x86_64/cpuid.h:4 | `* Both lapic.c and timer_x86.c need CPUID for their post-kexec` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/src/lua_slm.c:4140 | `* connector J17 (#1235). After a kexec boot its capture currently fails` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/src/tcp_telemetry_server.c:863 | `* known baseline rather than inheriting drift from earlier tests` | other | generic use of "inherit" (priority inheritance, firmware or register-layout inheritance), not the kexec path |
| kernel/src/shell.c:179 | `* gpu init from PR #268's kexec-inheritance experiment until` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/src/shell.c:246 | `* priority-inheriting mutex is correct here because (a) a slow mutating` | other | generic use of "inherit" (priority inheritance, firmware or register-layout inheritance), not the kexec path |
| runtime/src/ml/xgb_tree.rs:637 | `/// graphs (e.g. the cyclic-tree fallback test inherited from` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| runtime/src/ml/xgb_tree.rs:690 | `/// Inherited from runtime_xgboost.rs (PR #465). A` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/src/dtb_x86_stub.c:5 | `* via Multiboot2 / Linux kexec and gets memory + boot info from the GRUB` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| runtime/src/slm/registry.rs:1140 | `/// "staged in the weights pool" messages were for the kexec per-op weights` | comment history | marks the removed kexec path as history (#1252) |
| runtime/src/slm/registry.rs:1141 | `/// pool, removed with Jetson kexec boot, #1252.)` | comment history | marks the removed kexec path as history (#1252) |
| runtime/src/slm/registry.rs:1566 | `/// messages went with the kexec weights pool (#1252).` | comment history | marks the removed kexec path as history (#1252) |
| runtime/src/slm/output_check.rs:4 | `//! Phase 2 of the kexec sunset (#1252) measured the GPU program's speed` | comment history | marks the removed kexec path as history (#1252) |
| kernel/drivers/pcie/pcie_tegra194.h:88 | `* past the core-reset deassert. A kexec boot starts false too: Linux's` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/include/pmm.h:82 | `* Linux's nvgpu left in DRAM across a Jetson kexec; that caller went` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/include/pmm.h:83 | `* with Jetson kexec boot, #1252.)` | comment history | marks the removed kexec path as history (#1252) |
| kernel/include/tegra234_clocks.h:111 | `* post-kexec — Linux's .shutdown() callback for` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| host-tools/gsp-harness/README.md:105 | `# machine, ACR HS load sequence, FECS/GPCCS/PMU phases, inherit` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| host-tools/hailort-vm/guest-scripts/00-determinism.sh:46 | `# Pin every default IRQ to CPU 0. New IRQs created post-boot also inherit this.` | other | generic use of "inherit" (priority inheritance, firmware or register-layout inheritance), not the kexec path |
| kernel/include/tegra_fan.h:7 | `* driven: after a UEFI-direct boot PWM3 is unclocked, and after kexec` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/tests/test_c8_guard.c:11 | `* asked at all (it must not be on a kexec boot).` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_c8_guard.c:51 | `PCIE_C8_OK, PCIE_C8_REFUSED_NOT_POWERED, PCIE_C8_REFUSED_KEXEC,` | QEMU DIRECT | old name kept as an alias of the NOT_UEFI name for the QEMU tests that use it |
| kernel/tests/test_c8_guard.c:65 | `TEST_ASSERT_TRUE(pcie_c8_rc_is_refusal(PCIE_C8_REFUSED_KEXEC));` | QEMU DIRECT | old name kept as an alias of the NOT_UEFI name for the QEMU tests that use it |
| kernel/tests/test_c8_guard.c:72 | `TEST_ASSERT_FALSE(pcie_c8_rc_is_failure(PCIE_C8_REFUSED_KEXEC));` | QEMU DIRECT | old name kept as an alias of the NOT_UEFI name for the QEMU tests that use it |
| kernel/tests/test_c8_guard.c:94 | `{ false, false, false, PCIE_C8_REFUSED_KEXEC,       false },` | QEMU DIRECT | old name kept as an alias of the NOT_UEFI name for the QEMU tests that use it |
| kernel/tests/test_c8_guard.c:95 | `{ false, true,  true,  PCIE_C8_REFUSED_KEXEC,       false },` | QEMU DIRECT | old name kept as an alias of the NOT_UEFI name for the QEMU tests that use it |
| kernel/tests/test_c8_guard.c:113 | `/* ---- kexec boot: refuse without asking ---- */` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_c8_guard.c:115 | `static void test_kexec_refuses_without_power_query_body(void)` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_c8_guard.c:122 | `TEST_ASSERT_EQUAL_INT(PCIE_C8_REFUSED_KEXEC, pcie_c8_mmio_check());` | QEMU DIRECT | old name kept as an alias of the NOT_UEFI name for the QEMU tests that use it |
| kernel/tests/test_c8_guard.c:124 | `TEST_ASSERT_EQUAL_INT(PCIE_C8_REFUSED_KEXEC, pcie_c8_mmio_guard("test"));` | QEMU DIRECT | old name kept as an alias of the NOT_UEFI name for the QEMU tests that use it |
| kernel/tests/test_c8_guard.c:126 | `TEST_ASSERT_EQUAL_INT(PCIE_C8_REFUSED_KEXEC, pcie_c8_bringup_guard("test"));` | QEMU DIRECT | old name kept as an alias of the NOT_UEFI name for the QEMU tests that use it |
| kernel/tests/test_c8_guard.c:128 | `TEST_ASSERT_EQUAL_INT(PCIE_C8_REFUSED_KEXEC, pcie_c8_nic_boot_hook(true));` | QEMU DIRECT | old name kept as an alias of the NOT_UEFI name for the QEMU tests that use it |
| kernel/tests/test_c8_guard.c:129 | `TEST_ASSERT_EQUAL_INT(PCIE_C8_REFUSED_KEXEC, pcie_c8_nic_boot_result());` | QEMU DIRECT | old name kept as an alias of the NOT_UEFI name for the QEMU tests that use it |
| kernel/tests/test_c8_guard.c:174 | `* x86-64, which builds no C8. A kexec boot is refused either way.` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_c8_guard.c:188 | `TEST_ASSERT_EQUAL_INT(PCIE_C8_REFUSED_KEXEC, pcie_c8_mmio_check());` | QEMU DIRECT | old name kept as an alias of the NOT_UEFI name for the QEMU tests that use it |
| kernel/tests/test_c8_guard.c:196 | `* UEFI boot source (on a kexec boot every Jetson driver would believe` | QEMU DIRECT | test of the non-UEFI (QEMU DIRECT) arm; test files are P3's |
| kernel/tests/test_c8_guard.c:201 | `WITH_BOOT(test_kexec_refuses_without_power_query, BOOT_SOURCE_DIRECT)` | QEMU DIRECT | test of the non-UEFI (QEMU DIRECT) arm; test files are P3's |
| kernel/tests/test_c8_guard.c:213 | `RUN_TEST(test_kexec_refuses_without_power_query);` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| host-tools/gsp-harness/test_ga10b_bringup.c:817 | `* the kexec inherit step, removed with Jetson kexec boot, #1252;` | comment history | test comment recording what was removed (#1252) |
| host-tools/gsp-harness/test_ga10b_bringup.c:981 | `* the QMD-pool path unreachable from a real kexec — the bug` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| host-tools/gsp-harness/test_ga10b_bringup.c:1353 | `* inheriting a v3 channel handoff. The crucial Ampere-vs-Turing split` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| host-tools/gsp-harness/test_ga10b_bringup.c:1812 | `* addressable buffer in without simulating the full Phase-6 inherit.` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| host-tools/gsp-harness/test_ga10b_bringup.c:2041 | `/* Both v2 and v3 are valid channel-inherit handoffs. Phase 8` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| host-tools/gsp-harness/test_ga10b_bringup.c:2937 | `* the redundant set_input + pre-launch evicts; the inherit call` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| host-tools/gsp-harness/test_ga10b_bringup.c:2938 | `* (ga10b_bringup_inherit, #596 race) went with Jetson kexec boot` | comment history | test comment recording what was removed (#1252) |
| host-tools/gsp-harness/test_ga10b_bringup.c:3004 | `* went with Jetson kexec boot, #1252.) */` | comment history | test comment recording what was removed (#1252) |
| runtime/src/lib.rs:3086 | `// FirstCandidatePolicy — it inherits the default impl.` | other | generic use of "inherit" (priority inheritance, firmware or register-layout inheritance), not the kexec path |
| kernel/tests/test_gpu.c:666 | `* Regression for: Phase 5 Jetson kexec crash (syndrome 0x92000410).` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_gpu.c:688 | `* Regression for: Phase 5 Jetson kexec crash (originally used barrier-only` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_gpu.c:703 | `* Regression Tests: Jetson kexec boot fixes (April 2026)` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_gpu.c:705 | `* Three issues were discovered when booting SLM-OS via kexec on the Jetson` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_gpu.c:717 | `* After kexec, Linux timers and peripheral interrupts remain pending. Without` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_gpu.c:732 | `* without crashing (proves the register access works after kexec). */` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_gpu.c:746 | `* Regression for: UARTC LSR reads returning stale data after kexec.` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_gpu.c:854 | `/* On Jetson the FFI walks inherit + channel; without a real` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/tests/test_gpu.c:908 | `/* Regression tests: Jetson kexec boot fixes */` | comment history | test-file text (P3 owns the test files); describes past kexec behaviour or test provenance |
| kernel/gpu/oplib_pool.c:12 | `* ga10b_vm). The kexec backend (Linux's page tables via ga10b_gmmu.c)` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/gpu/oplib_pool.c:13 | `* was removed with Jetson kexec boot (#1252).` | comment history | marks the removed kexec path as history (#1252) |
| runtime/src/inference/gpu.rs:146 | `/// the entire MNIST pipeline pre-kexec), this can call into it.` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/gpu/nvidia/ga10b_qmd.c:5 | `* GPU helper, removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01), ported` | comment history | marks the removed kexec path as history (#1252) |
| kernel/arch/x86_64/platform_x86.c:139 | `* The bzImage kexec entry (bzimage_entry.S) is the first such` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/arch/arm64/rng.c:10 | `* QEMU TCG does not implement FEAT_RNG either; QEMU KVM inherits the` | other | generic use of "inherit" (priority inheritance, firmware or register-layout inheritance), not the kexec path |
| kernel/arch/arm64/rng.c:26 | `* runtime EL post-kexec) without HCR_EL2.{RW,E2H} requirements; the` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| kernel/arch/x86_64/timer_x86.c:111 | `* kexec handoffs); fall back to PIT with a bounded timeout` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| kernel/arch/x86_64/timer_x86.c:131 | `* ch2 never fires (kexec-inherited disabled PIT). */` | x86 harness | x86-64 kexec / bzImage build path, out of scope (x86 kexec stays) |
| runtime/src/mm/eviction/tracker.rs:23 | `//! visibility inherits from that lock, which uses Acquire/Release` | other | generic use of "inherit" (priority inheritance, firmware or register-layout inheritance), not the kexec path |
| runtime/src/inference/gpu_slm.rs:5 | `//! first read a channel handoff staged by a Linux helper before kexec;` | comment history | historical investigation note (measurement or root cause found on the kexec path); kept as provenance |
| runtime/src/inference/gpu_slm.rs:6 | `//! that parser went with Jetson kexec boot, #1252.)` | comment history | marks the removed kexec path as history (#1252) |
| runtime/src/inference/gpu_slm.rs:74 | `/// staged handoff page of the removed kexec path, #1252.)` | comment history | marks the removed kexec path as history (#1252) |
