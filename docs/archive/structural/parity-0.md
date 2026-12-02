# Kexec sunset, Phase 0: parity inventory (2026-12-02)

Read-only measurement of how far UEFI-direct boot on Jetson Orin Nano, and
GRUB Multiboot2 on x86-64, are from doing everything the kexec paths do.
Epic: #1252. Repository, GitHub and existing captures only: no lab, no
labctl, no QEMU, no builds, no kernel or test changes. Code references are
main 90bb8063 (#1307 merged). Statements that are not a direct quote from a
source line, a capture or an issue are marked as a *reading*.

## 1. The parity bar

> Parity holds when every capability that works under kexec works under
> UEFI-direct, and the UEFI known-failures list contains no entry that the
> kexec list doesn't.

Measured against that bar, Jetson **does not hold parity today**: §3 has
12 gap rows (S 6, M 5, L 1), §2 has the five list entries.

Proposed exemptions are in §4; none is applied.

## 2. Known-failures lists (source 2)

`scripts/hw-suite/known-failures-jetson-1109.txt` (kexec, 11 entries + one
check line) against `scripts/hw-suite/known-failures-jetson-uefi-1109-1231.txt`
(UEFI-direct, 16 entries + the same check line). The 11 kexec entries are all
on the UEFI list. The UEFI list has **5 entries the kexec list does not**,
all owned by #1231 (open):

| Entry | Issue | Still failing? | Really UEFI-only? | Class (known-failures-1 §4) | Size |
|---|---|---|---|---|---|
| `test_no_models_means_no_mount` | #1231 | yes, on the list, 5/5 UEFI boots | yes: a real `/boot/models` mount exists only after the EFI stub read models (ADR 0002) | test defect, zeroes the live `slmos_boot_models` | S |
| `test_session_open_failures` | #1231 | yes | yes: `slm_prog_backend_set(NULL)` falls back to the real cold channel, which only a UEFI boot has (`slm_prog.c:501-503`) | test defect, leaves a session open on the real channel | S |
| `test_slm_launch_defaults_to_gpu_auto` | #1231 | yes | yes: with a cold channel `slm launch` builds a GPU program instead of the per-op tier | test defect | S |
| `test_slm_launch_gpu_on_requires_a_program` | #1231 | yes | yes: expects `SLM_PROG_WHY_KEXEC`, which `slm_prog_reason_for(uefi=true, ...)` never returns | test defect | S |
| `test_unavailable_reason_names_the_cause` | #1231 | yes | yes: `slm_prog_available()` is 1 after a UEFI boot | test defect | S |

None of the five is a missing capability: each test asserts the kexec boot's
state (no cold channel, no `/boot/models`), and the capability it probes
works better after UEFI. They still break the second half of the bar, so they
count as one gap (row T1), owned by #1231, size S. The other four #1231
tests (`test_boot_source_*` and the three oplib "unstaged" tests) are no
longer failures (0a4693f9). The oplib "unstaged" tests skip, with a reason,
when the cold bring-up staged the pool; they are skips, not list entries, and
pass the bar.

The 11 shared entries (#1124, #1267, #1268, #1269, #1270, #1271, #1273) are
boot-agnostic and do not affect parity.

## 3. Jetson parity matrix (Part A)

Columns: **K** = works under kexec, **U** = works under UEFI-direct.
✅ works, ❌ does not, 🟡 partial, — not applicable, ❓ not measured.
**Src** = which of the five sources the row came from: 1 fact sheets,
2 known-failures lists, 3 boot-source branches in kernel code, 4 verbs /
targets / scripts / docs, 5 open issues; **C** = added after the blind
critic (§8). Size: S under a day, M a session, L needs a gauntlet.

| ID | Capability | K | U | Evidence | Gap? | Size | Src | Notes |
|---|---|---|---|---|---|---|---|---|
| **Boot and platform** | | | | | | | | |
| B1 | Boot to shell | ✅ | ✅ | `boot.md:9`; UEFI 10/10 on jetson-nano-2 (#26, PR #1085); `boot_test --count 10` 10/10, 56.6 s each (`docs/deploy/jetson-uefi-direct.md:634`); nano-1 kexec + UEFI 10/10 after its restore (#1043) | no | | 1, 4 | Boot time to `slmos>`: UEFI 56.6 s, kexec 150.2 s including the Linux boot (same table, `:634`); `boot.md:22`'s "~45 s" is stale |
| B2 | Entry at EL2 + VHE; console (UARTC TX, TCU HSP RX) | ✅ | ✅ | `boot.S:217-249` (x1 = EFI system table vs `.Lnot_efi`); UEFI "What works" Console row (`jetson-uefi-direct.md:409`) | no | | 1, 3 | `boot.S:775-813` comments say "after kexec" for code both paths run |
| B3 | 6 CPUs online, NDIVs equalised | ✅ (raise from NDIV 9; relies on the `slmos-kexec` cpufreq pin) | ✅ (lower from NDIV 157) | `tegra_cpufreq.h:15-26`, `smp.c:704-711`, #1053, #26 | no | | 1, 3 | same function, both directions |
| B4 | HW timer preemption (patched BL31) | ✅ | ✅ | `preemption.md:9-28`; UEFI "What works" Preemption row | no | | 1 | depends on BL31, not on the boot path |
| B5 | Memory: 3 PMM regions, NC block, page tables | ✅ (needs GPU handoff reserves and the early L2 flush before `pmm_init`, `main.c:446-447`) | ✅ | `memory.md:11-13, 29`; `ga10b_handoff_reserve.c:1192` (flush skipped on UEFI); #1207, #1244 (closed) | no | | 1, 3 | `ga10b_kexec_handoff_register_reserves` is not gated: on UEFI it reads FECS_CURRENT_CTX (poison, skipped) and still runs the ~50 ms DRAM handoff scan (`ga10b_handoff_reserve.c:146-162`, `:1219`) |
| B6 | BPMP IVC + MRQ | ✅ | ✅ | `bpmp/ivc.c:99-165`; UEFI "What works" BPMP row | no | | 1, 3 | `boot.md:55` ("unreachable post-kexec") is stale |
| B7 | EMC 3199 MHz floor | — (Linux's rate kept) | ✅ (#1161) | `main.c:758-760` | no | | 3 | UEFI-only by need |
| B8 | Fan control, thermal | ✅ | ✅ | `main.c:764`, #1105 | no | | 3 | |
| B9 | EL0 tasks: `usertest`, `mmaptest`, `userelf` | ✅ all three (#1079) | 🟡 `mmaptest` + `userelf` verified; `usertest` never run after UEFI | `components.md:18`; #1079 closing comment (one boot each) | **yes**, #1313 (evidence) | S | 1 | expected to pass (*reading*: UEFI CPU 0 already has SPAN=1, PAN=0, #1128 table) |
| B10 | EL0-visible SCTLR controls (nTWE/nTWI/SA0) | 🟡 CPU 0 differs from CPUs 1-5 | ✅ uniform | #1128 | no | | 5 | UEFI is the consistent path; #1128 survives for Pi 5 |
| B11 | Watchdog disable, CLREX/SEVL, DAIF mask at entry | ✅ | ✅ | `main.c:158-197`, `boot.S:930-945` | no | | 3 | kexec-motivated, harmless on UEFI; keep |
| B12 | Models at `/boot/models` from the ESP | ❌ (empty) | ✅ (ADR 0002) | `boot_models.c`, `efi_model.c` | no | | 4 | UEFI-only |
| B13 | Model upload over VFS (`slm xload`, `model load`) | ✅ | ✅ | `slm-integration.md:11` | no | | 1 | |
| B14 | Boot entropy seed (`/chosen/kaslr-seed`, `rng-seed`) | ✅ kexec-tools supplies 8 bytes: `[RNG] init: source=jitter rng_seed=0B kaslr_seed=8B` (`~/slmos-ref/derivatives/475-followups/1169/serial-00-kexec-boot.txt:151`) | ❌ `rng_seed=0B kaslr_seed=0B`, `[WARN] RNG firmware seed absent — boot entropy is jitter-only` (`docs/evidence/nic-25/final/slmos/final_image_45909305/raw/boot_console_slmos.txt:114-115`); `efi_stub.c` has no RNG code | consumer: `main.c:352-368` (lwIP ISNs and ephemeral ports); the SSH RNG per the critic (*reading*) | **yes**, #1308 | S (M if the firmware has no `EFI_RNG_PROTOCOL`) | C | no `boot_source` check guards it, so a code grep for boot-path branches cannot find it |
| B15 | Choice of power mode (capped operating point) | ✅ nvpmodel chosen in Linux before kexec (`docs/deploy/jetson-kexec.md:393`: 25 W, EMC 2133, GPC 918 MHz) | ❌ always uncapped (CPU 1728, GPC 1020, EMC 3199 MHz); only `clocks emc` and `thermal fan` | `jetson-uefi-direct.md` "What works" CPUs and Memory clock rows | **yes**, #1316 unless exempted (E6) | M | C | no requirement for a capped mode found; benchmark docs were measured at the kexec clocks (critic row 40) |
| B16 | Per-boot kernel command line | ❌ (`slmos-kexec` passes Linux's `/proc/cmdline` only) | ❌ (firmware DTB) | `docs/testing.md:287-290` | no | | C | absent on both as deployed |
| B17 | SMMU left in bypass for XUSB, RCE, GPU and NIC DMA | ✅ (`arm_smmu_noshutdown.ko`) | ✅ in effect (all four DMA paths work); no code checks it | `camrtc.h:183`, `pmm.c:1662` | no | | C | assumption, not a capability; comments say "post-kexec" |
| **Networking** | | | | | | | | |
| N1 | USB CDC-ECM `usb0` | ✅ (retained root hub; slot handoffs written by `slmos-kexec`) | ✅ (XUSB cold bring-up, #1084; USB2 only) | `xhci.c:1404-1413` (handoff loaders skipped on UEFI), `xhci.c:2018-2023` (cold), `xhci_device.c:826` (FRESH attach); `networking.md:9, 35` | no | | 1, 3 | Slot-3 adoption (`xhci_device.c:1531-1558`) and the retained-address probes (`:1918`, `:2217`) are gated by a once-flag only, not by boot source: they can run on UEFI for an FS device on root port 7 / HS on port 6 (*reading*, not seen on hardware) |
| N2 | Onboard RJ45 `eth0` (RTL8168H, PCIe C8) | ❌ refused -21 | ✅ **done** (#25, PR #1307) | `pcie_c8_guard.c:75-133`; `networking.md:44-70` (10/10 cold boots, 941 Mbit/s) | no | | 1, 3, 5 | UEFI-only by design; the -21 refusal is dead after removal |
| N3 | DHCP, ping, TCP shell, telnet, telnetd, SSH, telemetryd | ✅ (usb0) | ✅ (usb0, eth0) | `networking.md:14-30`; `shell.md:24, 32-40` | no | | 1 | |
| N4 | iperf3, bulk transfer | ✅ (usb0) | ✅ | `networking.md:58-60` | no | | 1 | |
| N5 | Scripted network smoke test | ✅ `scripts/tests/test-jetson-kexec-networking-smoke.sh` (+ `-local.sh`) | ❌ no script; UEFI networking verified by hand | `docs/lab-operations.md:340-365` | **yes**, #1312 | S | 4 | the kexec script talks to ser2net directly; a replacement must go through labctl (CLAUDE.md) |
| **GPU (GA10B)** | | | | | | | | |
| G1 | GA10B bring-up (ACR, LS PMU, FECS/GPCCS, golden context) | ✅ inherited (`ga10b_bringup_inherit`, `ga10b_bringup.c:1042-1213`) | ✅ cold (`ga10b_cold_run`, #1088, PR #1091) | `main.c:813-845` | no | | 1, 3 | |
| G2 | Channel create and submit | ✅ Linux helper channel, found by DRAM magic scan | ✅ SLM-OS-created channel | `ga10b_bringup.c:1370-1740` vs `ga10b_bringup_install_handoff` (`:1744`) | no | | 1, 3 | `gpu-inference.md:17, 24, 34` are stale |
| G3 | MNIST GPU pipeline (v7 + HMMA) | ✅ | ✅ | `slm_ffi.c:1130-1165` (`ensure_bringup`: local, cold and inherit arms) | no | | 1, 3 | |
| G4 | Scheduler MLP on the GPU (`gpu use sched on`) | 🟡 falls back once another kind ran (#1094) | ✅ (#1092, PR #1095) | `ai-scheduler.md:24`; #1094 | no | | 1, 5 | |
| G5 | Eviction Q-net on the GPU | 🟡 same #1094 limit | ✅ (#1092) | `ga10b_cold_pipelines.c` | no | | 3, 5 | |
| G6 | Operator-library dispatch (`nvgpu oplib`, RMSNorm/GQA/embedding) | ❌ PBDMA timeout on the inherited channel (#1189) | ✅ (`oplib_cold.c`) | `oplib_pool.c:405-571` (kexec staging) vs `:537` (cold) | no | | 3, 5 | |
| G7 | SLM per-op hybrid GPU tier (weights pool + per-op dispatch) | 🟡 exists by design; its dispatches time out (#1189), so SLM runs on the CPU | ❌ by design: no per-op weights pool; the GPU program replaces it (ADR 0003) | `registry.rs:1136-1160` (`gpu_load_message`); ADR 0003 line 28; `session.rs:373` | **yes**, #1314 unless exempted (E1) | M | 3, 5 | if the GPU program cannot be built on UEFI, the session falls to the CPU, not to per-op GPU |
| G8 | SLM GPU program (whole forward pass, ADR 0003) | ❌ (`SLM_PROG_WHY_KEXEC`) | ✅ | `slm_prog.c:818-826` | no | | 3 | UEFI-only |
| G9 | GPU channel recovery (ADR 0006) | ❌ (-2) | ✅ | `slm_ffi.c:1305` | no | | 3 | UEFI-only |
| G10 | Channel-preserving inherit and the Linux GPU helpers (`gpu-channel-helper`, `gpu-kernel-*`, `--preserve-for-kexec`) | ✅ | — | `scripts/jetson-kexec-slmos.sh`; `ga10b_handoff_reserve.c` | no (mechanism) | | 1, 4 | proposed exemption E2 |
| G11 | Inherit diagnostics: `nvgpu inherit`, `channel`, `instdump`, `rebuild-gmmu`, `runlist-dump`, `fecs-stop-restart/newctx/forcectx`, `gmmu *`, `ce smoke`, `weights-pool smoke`, non-cold `oplib stage` | ✅ | ❌ (need a helper handoff or the Linux-layout GMMU) | `shell_sys.c:7370-8990`; `ga10b_gmmu.c:609` (`refuse_local_vm`) | no (mechanism) | | 3, 4 | proposed exemption E3; UEFI has `nvgpu cold [step\|recover\|race\|check]` |
| G12 | Early GPU L2 write-back before `pmm_init` (#1207) | ✅ needed | — skipped | `ga10b_handoff_reserve.c:1184-1202` | no | | 3 | kexec mitigation, dead after removal (#1294) |
| G13 | `nvgpu cold`, `nvgpu oplib wpool`, `slm gpu golden/smoke/profile` | ❌ refused | ✅ | `shell_sys.c:7283`, `:7911`; `slm_shell.c:1700-1870` | no | | 3 | UEFI-only |
| G14 | Legacy phase verbs `nvgpu prepare/acr/fecs/gpccs/pmu/run/test` | ❓ | ❓ | `shell_sys.c:7349-7408`, not gated | no | | 3 | not boot-specific |
| G15 | TensorRT / CUDA | ❌ | ❌ | #28 | no | | 5 | absent on both |
| G16 | MNIST FC layer on the HMMA tensor-core tier | ✅ `SLMOS_GEMM_TIER=hmma` is the helper default (`scripts/jetson-kexec-slmos.sh:139-143`); 0.30 ms per run | 🟡 SIMT GEMM only (`ga10b_mnist_pipeline.h:7, 25`); 0.41 ms per run | `jetson-uefi-direct.md:989-990` (that HMMA explains the 0.11 ms is a *reading*) | **yes**, #1315 unless exempted (E7) | M | C | the SLM GPU program already runs HMMA on the cold channel |
| G17 | GPU pipeline weights loaded from files, no kernel rebuild | ✅ helpers read `mnist-weights/`, `sched-weights/`, `eviction-weights/` from the Linux filesystem | ❌ embedded at build (`jetson-uefi-direct.md:679-704`) | #1253 (runtime weight loading, user decision 2026-11-14) | **yes**, #1253 | L | C | existing issue #1253 |
| G18 | Eviction producer batch other than 64 | 🟡 helper `--batch` exists, but `slmos-kexec` passes none (`ga10b_cold_pipelines.h:23-24`) | 64 fixed (`ga10b_cold_pipelines.h:146`) | | no | | C | Dissent D2 |
| G19 | Arbitrary CUDA kernel staged by a Linux launcher (`nvgpu launch-kernel`; `scripts/gpu-kernel-{launch,dot4,matmul*,gemm,conv2d}.c`) | ✅ | ❓ `launch-kernel` on the cold channel not tried; kernels embedded in the operator library instead (`nvgpu oplib smoke/dispatch-*`, `slm gpu opcheck`) | `shell_sys.c:7530` | no (part of E2) | | C | Dissent D3 |
| G20 | GA10B firmware blobs | ✅ embedded (`GA10B_FIRMWARE_DIR`) | ✅ embedded | `scripts/tools/fetch-ga10b-firmware.sh` needs a Linux rootfs once, at build time | no | | C | Linux stays a build-time tool |
| **Camera** | | | | | | | | |
| C1 | Camera RCE: HELLO, PING (`rcediag`) | ✅ | ✅ | `camrtc.c:263-300` (powers RCE through BPMP on both; no boot-source gate) | no | | 1, 3 | |
| C2 | RCE `CH_SETUP` for capture | ❌ status 130 (#1296) | ✅ | `jetson-uefi-direct.md` "What works" camera rows | no | | 5 | kexec-only defect |
| C3 | Camera I2C3 + IMX219 CHIP_ID | ✅ (Linux left I2C3 clocked) | ✅ **done**, cold run (#1235, PR #1299) | `i2c_tegra_cold.c:218, 242`; `main.c:767-781` | no | | 3, 5 | |
| C4 | IMX219 capture, `csidiag`, Lua capture, sweep, flat-field, MNIST demo | ❌ (#1296) | ✅ **done** (#1235, PR #1299) | `jetson-uefi-direct.md:566-652` | no | | 4, 5 | #1298 (zero band) seen on UEFI; unknown on kexec because capture fails there |
| C5 | Direct NVCSI MMIO | ❌ | ❌ | RTCPU-exclusive on T234 | no | | — | absent on both |
| **Storage and other** | | | | | | | | |
| X1 | Persistent storage (eMMC / block device) | ❌ | ❌ | `storage.md:11, 30` | no | | 1 | RAM disk on both |
| X2 | UARTA (40-pin header) | ❌ | ❌ | CBB-blocked | no | | — | |
| X3 | Generic PCIe layer | ❓ | ❌ "no backend" | `jetson-uefi-direct.md` "What works" PCIe row | no | | 1 | not used on Jetson; C8 has its own cold run |
| X4 | Energy measurement (INA3221) | ❌ (baseline read from Linux sysfs before kexec) | ❌ | `docs/cross-platform-inference-bench.md:144-149` (INA3221 is behind the CBB) | no | | C | SD Linux still gives a baseline on either path |
| **Test and lab tooling (gate b)** | | | | | | | | |
| T1 | Known-failures list parity | — | ❌ 5 extra entries | §2; #1231 | **yes**, #1231 | S | 2, 5 | existing issue #1231 |
| T2 | Jetson deploy in `/deploy-and-test` | ✅ scp + `sync` + `slmos-kexec` (SKILL.md:88-115) | ❌ the skill has no UEFI deploy step; `scripts/jetson-uefi-deploy.sh` exists | `.claude/skills/deploy-and-test/SKILL.md:3, 16, 34-36, 88-115, 139` | **yes**, #1309 | M | 4, C | on jetson-nano-2, Step 2.1 leaves UEFI SLM-OS via F11 to reach SD Linux so it can kexec. The UEFI deploy still needs SD Linux over SSH for the ESP write, fsck and `efibootmgr` (`jetson-uefi-deploy.sh:13-19`); on jetson-nano-2 SD Linux is reached only through the F11 boot manager over serial, which is verified but has a 5 s window and one unverified detail (extra F11s after the menu opens, `jetson-uefi-direct.md:493-512`). Removing kexec does not remove Linux from the lab |
| T3 | Kernel image management: restore the previous kernel; one image per session | ✅ `/root/slmos.elf.prev` (SKILL.md:150-160); any `/root/slmos-<issue>.elf` kexecs without a boot-media write | ❌ no `SLMOS.efi.prev` restore; one `\EFI\SLMOS\SLMOS.efi` shared by every session, a FAT write per deploy | SKILL.md:150-160; `jetson-uefi-deploy.sh` | **yes**, #1310 | S | 4, C | per-session images added after the critic (its row 36) |
| T4 | Unattended boot to SLM-OS at power-on (`boot_test` loops) | 🟡 `slmos-autokexec` service; `boot_test` cannot kexec, so loops are by hand (SKILL.md:187-190) | 🟡 jetson-nano-2 ✅ (BootOrder `0009,...`, `boot_test` 10/10); jetson-nano-1 ❌ (cold boot reaches SD Linux) | CLAUDE.md UEFI paragraph; `scripts/systemd/jetson/slmos-autokexec.*` | **yes**, #1311 | S | 4 | nano-1 needs a BootOrder change or per-run BootNext |
| T5 | Deploy writes survive (target filesystem integrity) | ✅ ext4 + `sync` | 🟡 ESP FAT corruption during repeated deploys (#1187) | #1187 | **yes**, #1187 | M | 5 | existing issue #1187 |
| T6 | Host and QEMU coverage of the boot path | — (`test-jetson-kexec.sh` not wired into make) | ✅ `make test-qemu-uefi`, `make test-jetson-uefi-layout` | Makefile; `test_efi_reloc.c` | no | | 4 | |
| T7 | Hardware integration suite runs to the summary | ✅ 5/5 (close-out); 3/10 in run 5 1262-1244 | ✅ 5/5 | `known-failures-1.md` §2 | no | | 2 | gate (c) (N ≥ 10, both boards) is a separate measurement, not a parity row |

### 3.1 Gap summary

12 gap rows: **S 6, M 5, L 1**. Three of the M rows are proposed for
exemption (E1, E6, E7); if all three were accepted the count would be 9
(S 6, M 2, L 1).

| Row | Gap | Size | Issue | Kind |
|---|---|---|---|---|
| T1 | 5 UEFI-only known-failures entries | S | #1231 (existing, commented) | bar, list half |
| B14 | Boot entropy seed (`kaslr-seed` / `rng-seed`) | S (M without `EFI_RNG_PROTOCOL`) | #1308 | kernel |
| B9 | `usertest` never run after UEFI | S | #1313 | evidence |
| N5 | Scripted networking smoke test | S | #1312 | tooling (gate b) |
| T3 | Kernel rollback and per-session images on the ESP | S | #1310 | tooling (gate b) |
| T4 | Unattended UEFI boot on jetson-nano-1 (`boot_test` loops) | S | #1311 | tooling (gate b) |
| T2 | Jetson UEFI deploy in `/deploy-and-test` | M | #1309 | tooling (gate b) |
| T5 | ESP FAT corruption during UEFI deploys | M | #1187 (existing, commented) | tooling (gate b) |
| G7 | SLM per-op hybrid GPU tier | M | #1314 | kernel/runtime, exemption E1 proposed |
| G16 | MNIST FC layer on HMMA in the cold pipeline | M | #1315 | kernel, exemption E7 proposed |
| B15 | Selectable power mode (capped operating point) | M | #1316 | kernel, exemption E6 proposed |
| G17 | GPU pipeline weights loaded from files, no rebuild | L | #1253 (existing, commented) | runtime loading (ADR 0016) |

All twelve are on #1252's task list (comment of 2026-12-02).

What the matrix shows besides the gaps: every hardware block Linux used to
initialise for SLM-OS (XUSB, PCIe C8, GA10B, camera I2C, RCE, EMC) now has a
cold bring-up, and on four rows UEFI is ahead of kexec (operator library
G6, multi-kind GPU switching G4/G5, camera capture C2/C4, models on disk
B12), because of kexec-only defects (#1189, #1094, #1296). The remaining
gaps are small kernel items, lab tooling, and three performance or
flexibility items that only the user can call required or not.

**Kexec code that also runs on UEFI boots** (not gaps, found by the kernel
sweep, both confirmed in the code): `ga10b_kexec_handoff_register_reserves`
is ungated and runs a ~50 ms DRAM handoff scan on every UEFI boot (B5); the
xHCI slot-3 adoption and retained-address probes are gated by a once-flag,
not by boot source, and can run on UEFI for an FS device on root port 7 or
an HS device on port 6 (N1; hardware effect not observed). Both go away with
the §6.1 deletions; they are recorded here rather than filed, since Phase 0
files gaps only.

### 3.2 Rows from the fact sheets that name no boot path

Every Jetson cell in `docs/fact-sheets/*.md` was read: 303 table rows with a
Jetson column across 16 files, plus the 20-row RJ45 table in
`networking.md:48-70`. The rows below are covered by one matrix row each; the rest are
path-agnostic by construction (algorithm, data structure, build option or
API with no hardware dependency) and are listed here so the count is
auditable, not repeated in the matrix:

- `ai-eviction.md:9-21` (13 rows, "Same"), `ai-scheduler.md:12-30` (19 rows
  except `:24`, GPU backend, matrix row G4), `ipc.md:9-30` (22 rows),
  `lua.md:9-23` (15 rows), `components.md:9-24` (16 rows except `:18`, row
  B9), `memory.md:9-36` (28 rows except `:29`, NC uses, row B5),
  `preemption.md:9-28` (20 rows, all depend only on the patched BL31, row
  B4), `smp.md:9-24` (16 rows, row B3), `storage.md:9-25` (17 rows:
  RAM disk only on Jetson, eMMC untested on both, row X1),
  `shell.md:9-40` (32 rows, boot-path rows in N and G), `slm-integration.md:11-27`
  (17 rows; GPU rows in G), `testing.md:9-22` (14 rows, rows T6, T7),
  `networking.md:9-70` (wire interface N1/N2, the rest ride either NIC),
  `gpu-inference.md:9-28` (row by row in G), `boot.md:9-23` (B1, B2, B5, B6),
  `README.md:35-51` (summary of the above).

### 3.3 Stale fact-sheet and doc claims found on the way (not fixed)

These contradict the matrix; recorded for the docs pass in Phase 3, not
edited here:

| Where | Claim | Now |
|---|---|---|
| `docs/fact-sheets/boot.md:52` | UEFI path has "no USB networking or GPU compute ... kexec remains the path for them" | USB (#1084), GPU (#1088, #1092), RJ45 (#25), camera (#1235) all work after UEFI |
| `docs/fact-sheets/boot.md:55` | BPMP IVC "unreachable post-kexec ... no dynamic re-configuration" | IVC and MRQ work on both paths and drive every cold bring-up |
| `docs/fact-sheets/boot.md:9, 12-14, 22` | entry "(kexec load addr)", hand-off "`slmos-kexec` script", boot time ~45 s | UEFI: PE image, `jetson-uefi-deploy.sh`, 55.6-56.6 s |
| `docs/fact-sheets/gpu-inference.md:17, 24, 34` | channels only inherited from L4T; creation from scratch "hits the CBB firewall" | SLM-OS creates its own channel after UEFI (#1088) |
| `docs/fact-sheets/README.md:39, 48` | networking "(USB CDC-ECM)" only | RJ45 on UEFI (#25) |
| `docs/fact-sheets/testing.md:28-29` | GPU end-to-end and Jetson networking HW tests "blocked on #258 / #25 / #266" | both run on hardware |
| `docs/deploy/README.md:54` | UEFI-direct lacks USB networking and GPU compute | as above |
| `docs/jetson-boot.md:5, 108-110` | kexec is the primary path because USB, GPU and camera need Linux state | as above |
| `docs/deploy/jetson-kexec.md:3` | "primary deploy path" | — |
| `docs/adr/0010-kexec-vs-uefi-direct.md:41` | `jetson-uefi-direct.md` still says sched/eviction need kexec helpers | that row now cites #1092; the ADR's note is itself stale |
| `docs/getting-started.md:17`; `docs/gpu.md:5-10`; `docs/gpu-compute.md:5-6` | "EL2 via kexec"; GPU compute "via inherit-from-Linux kexec handoff" | — |
| `docs/demo.md:278-283` | demo blocked on Jetson by the post-kexec RAS error | #9 solved; UEFI avoids it |
| `docs/building.md:765` | TCU "does not work after kexec or for bare-metal code" | UEFI console input goes through the TCU HSP mailbox |
| `docs/setup.md:330`; `docs/lab-operations.md:256` | power-cycle boots SLM-OS via kexec; "all deployment is via SSH + kexec" | jetson-nano-2 boots UEFI SLM-OS on power-up |
| `kernel/src/help.c:1247-1249` | IMX219 prerequisites: "DT overlay loaded by Linux pre-kexec", sensor "held across kexec by slmos-kexec" | the driver programs pinmux and power itself; capture works after UEFI (#1235) |
| `docs/benchmarks.md:839-856`, `docs/cross-platform-inference-bench.md:126-131` (critic row 40) | Jetson numbers measured on the kexec path at the 1344 MHz CPU / 25 W clocks | UEFI runs 1728 / 1020 / 3199 MHz; re-baseline at the sunset |
| `CMakeLists.txt:494`; `kernel/include/spinlock.h:16, 135-140` | "canonical kexec workflow"; "exclusive monitor broken after kexec, skip locking" | telnetd default needs another justification; SKIP_LOCKING removed (#166) |

## 4. Proposed exemptions (not applied)

Each of these works only after kexec. Proposed for the user's decision; the
gap counts in §3.1 do **not** assume any of them.

| ID | Row | What would be exempt | Reason |
|---|---|---|---|
| E1 | G7 | The SLM per-op hybrid GPU tier (weights pool + per-op dispatch) | ADR 0003 replaced it with the whole-forward GPU program ("the per-op hybrid path remains only for kexec boots, which have no cold channel"), and on kexec it does not reach the GPU today (#1189). Porting it to the cold channel would build a slower path the ADR rejected ("46 us per op leaves no room"). If not exempted: size M. |
| E2 | G10 | Channel-preserving inherit and the Linux GPU helpers | a mechanism, not a capability: every consumer it feeds (MNIST, sched, eviction, operator library) runs on the cold channel (G3-G6). |
| E3 | G11 | The inherit diagnostics in `nvgpu` (`inherit`, `channel`, `instdump`, `rebuild-gmmu`, `runlist-dump`, `fecs-*`, `gmmu *`, `ce smoke`, `weights-pool smoke`, non-cold `oplib stage`) | they inspect Linux's GPU state, which a UEFI boot does not have; `nvgpu cold [step\|recover\|race\|check]` is the UEFI diagnostic surface. |
| E4 | N1 (mechanism) | xHCI slot-1/slot-3 adoption, DCBAA inherit, the STALE hide-until-replug state (#309) | mechanism for adopting Linux's USB state; UEFI enumerates the same hub and NIC fresh. |
| E5 | B11, G12, B5 | kexec mitigations (L2 early flush, GPU handoff reserves, SPAN/PAN fix-up, watchdog-from-Linux note) | they undo Linux residue; nothing to provide on UEFI. |
| E6 | B15 | Selecting a capped power mode | no requirement for a 15 W / 25 W operating point found; UEFI runs uncapped and the fan control handles thermals on both paths. If not exempted: M (#1316). |
| E7 | G16 | HMMA for the MNIST FC layer | the SLM GPU program already runs HMMA on the cold channel; the MNIST difference is 0.11 ms per run. If not exempted: M (#1315). |

Not proposed: the RJ45 refusal (UEFI-only, no exemption needed) and anything in the tooling rows T2-T5, which the lab
needs.

## 5. Open issues mentioning kexec or UEFI (source 5)

`gh issue list --state open --search kexec` ∪ `--search UEFI`, 71 issues on
2026-12-02. Classes: **UEFI gap** (UEFI lacks something kexec has),
**kexec-only** (a defect in kexec-only code or behaviour; dies with the
sunset), **agnostic** (survives the sunset, whatever path it was seen on).

**kexec-only (11, labelled `kexec-sunset`, none closed):**

| # | Title (short) | Why it dies with the sunset |
|---|---|---|
| #564 | `slmos-kexec --help` | the script goes |
| #583 | host test for `gpu_write_handoff_v7` / `gpu_alloc_qmd_pool` | Linux-side helper producer (`scripts/gpu-launch-common.c`), kexec only |
| #657 | eliminate the per-model pre-kexec launcher | the launchers exist only to feed kexec handoffs; UEFI builds pipelines in-kernel (`ga10b_cold_pipelines.c`) |
| #819 | replace the kexec retry orchestrator | `scripts/jetson-deploy-retry.sh` goes |
| #1031 | `reserve_runlist` reads a hardcoded BAR0 offset | in `ga10b_handoff_reserve.c`, dead after removal |
| #1090 | `ga10b_gmmu.c` dual-PDE0 stride, runlist entry | Linux-layout GMMU used only on the kexec path; the cold path uses `ga10b_chan.c` (the issue says so) |
| #1094 | a kexec GPU consumer falls back after another kind ran | inherit handoffs only; UEFI's per-kind store works |
| #1189 | operator-library dispatch on the inherited channel times out | inherited channel only |
| #1291 | 64-byte device write into a PMM-free page on kexec | not seen on UEFI (issue body) |
| #1294 | early L2 flush can write Linux's dirty lines over the image | `ga10b_kexec_l2_flush_early` goes |
| #1296 | camera `CH_SETUP` rejected (status 130) after kexec | UEFI passes `CH_SETUP` |

**UEFI gap (2, both linked from #1252 in §3.1):** #1231 (five UEFI-only
list entries, row T1), #1187 (ESP FAT corruption during UEFI-direct
deploys, row T5).

**x86 dGPU (1):** #185 (SEC2 priv-lock; the only x86 capability kexec
provides, §7). Not labelled: it is not a defect in kexec code, and the user
asked for no x86 child issues.

**Agnostic (56):** #28, #241, #384, #385, #387, #573, #669, #702, #741,
#946, #977, #1025, #1100, #1107, #1112, #1124, #1128, #1132, #1139, #1140,
#1145, #1159, #1160, #1166, #1180, #1185, #1186, #1191, #1201, #1204,
#1210, #1228, #1240, #1247, #1253, #1259, #1261, #1262, #1267, #1268,
#1269, #1270, #1271, #1273, #1278, #1284, #1288, #1290, #1292, #1297,
#1298, #1301, #1302, #1304, #1305, #1306. #1252 is the epic itself.

Notes on borderline ones:

- **#1139** (secondary CPU stopped after a kexec from a 7.4 h Linux) and
  **#1228** (page fault in `pmm_alloc_pages`, kexec suite): seen only on
  kexec, cause unknown. #1228 has the shape of the #1207 / #1291 GPU-write
  class, and #1139's only lead is Linux uptime, but neither is shown to be
  kexec-specific, so both stay agnostic and unlabelled. Phase 3 should
  re-check them on UEFI before closing them as moot.
- **#702** (`compute_ready` hardcoded): the issue cites suspend-mode kexec,
  but the flag is equally static after a failed cold bring-up. Agnostic.
- **#1128**: the Jetson kexec CPU 0 row dies; the Pi 5 row survives.
- **#1145, #1185, #1186, #1112**: defects in UEFI-only GPU code, not parity
  gaps (kexec has no working equivalent, row G6).
- **#1301, #1302, #1306**: RJ45 follow-ups; the RJ45 is UEFI-only.
- **#1191**: one of its two points (the ramdisk size claim) is boot-agnostic.

## 6. What removal deletes (input for Phase 3)

**Dead** = can be deleted as soon as kexec boot is removed; **Replace
first** = something on the UEFI side must exist before the kexec item goes.

One structural point first: `slmos_boot_source` has two values,
`BOOT_SOURCE_DIRECT` and `BOOT_SOURCE_UEFI` (`boot_source.h:33-39`), and
DIRECT also means QEMU `-kernel`, Pi 5 and x86 Multiboot2. Every
`!boot_source_is_uefi()` arm is a kexec arm **only on a Jetson build**; on
QEMU the same arms are what `test_c8_guard.c`, `test_camera.c` and
`test_slm_prog.c` exercise. Removal therefore needs a decision on what a
Jetson boot with DIRECT does afterwards (refuse or panic as "unsupported
entry" is the obvious choice), and the QEMU tests keep their DIRECT rows,
relabelled.

### 6.1 Jetson kernel and runtime

| Item | Status |
|---|---|
| `kernel/gpu/nvidia/ga10b_handoff_reserve.c` + `.h` (early L2 flush, inherited-GPU PMM reserves); calls at `main.c:446-447` | Dead (also removes the ungated ~50 ms DRAM scan on UEFI boots, B5) |
| `kernel/gpu/nvidia/ga10b_gmmu_enum.c` | Dead (only caller is `ga10b_handoff_reserve.c:896`) |
| `kernel/gpu/nvidia/ga10b_ce.c` + `.h` (helper-bounce copy engine) | Dead; callers `oplib_weights_pool.c:193`, `shell_sys.c:6575, 6610, 8939` go with it |
| `kernel/gpu/nvidia/ga10b_gmmu.c` (Linux-layout walker / mapper / rebuild / dumps) | Dead except `ga10b_phys_in_dram` (used by `ga10b_bringup.c:2235`); move that first |
| `ga10b_bringup.c`: `ga10b_bringup_inherit`, `ga10b_find_handoff_in_range`, `ga10b_find_handoff_of_kind_in_range`, `ga10b_resolve_handoff_of_kind`, `find_handoff_scan_kind`, `ga10b_bringup_channel`, `ga10b_bringup_channel_kind`, the `!local` ctxsw kick (`:3115-3125`), FECS probe helpers | Dead. **Keep** `struct ga10b_channel_handoff`, `ga10b_validate_handoff`, `ga10b_v7_validate_handoff`, `ga10b_bringup_install_handoff`, `ga10b_bringup_handoff`, `ga10b_bringup_handoff_is_local` (the cold path builds local handoffs) |
| `slm_ffi.c`: inherit arm of `ensure_bringup` (`:1151-1165`); weak `slm_gpu_get_handoff_phys`; `slm_gpu_handoff_v1_t` in `gpu_handoff.h` | Dead (keep the `SLM_GPU_OP_*` / tier / dtype enums) |
| `slm_ffi.c:793-810, 1177-1213` post-inherit double dispatch | Re-evaluate: kexec rationale ("Bug A", Linux L2 residue) but it is also armed on the cold path |
| `oplib_pool.c:405-571` (`kexec_as_*`, `stage_into_helper_region`), `oplib_weights_pool.c:138-200`, `oplib_dispatch.c:107-140, 273-290` | Dead branches |
| `slm_prog.c:818-826` `SLM_PROG_WHY_KEXEC` | Dead on Jetson; keep a reason for QEMU / Pi 5 |
| `runtime/src/inference/gpu_slm.rs` `Handoff`, `HandoffHeader`, `try_from_kernel` (called only from tests) | Dead |
| `runtime/src/slm/registry.rs:1136-1160` per-op staging messages; `ForwardPath::PerOp` | Dead if E1 is accepted; otherwise **replace first** (per-op tier on the cold channel) |
| `xhci.c`: `xhci_log_inherited_dcbaa`, slot-1/slot-3 handoff loaders (`:251-339, 568-816`), `xhci_scrub_inherited_slots`, `xhci_log_inherited_slot_ep0`, globals `:111-122`; `xhci_slot3_handoff.h` | Dead |
| `xhci_device.c`: `xhci_stale_*`, `xhci_inherited_slot1_matches_active_port`, `xhci_patch_inherited_address`, `xhci_prepare_slot3_fixed_mirror`, `xhci_try_adopt_inherited_slot{,1}`, `xhci_debug_reprime_adopted_ep0`, `xhci_probe_*` one-shots, BSR=1 path; `xhci_xfer.c` `adopted_inherited` branches; `xhci_attach.h` STALE state | Dead (removes the once-flag-gated adoption that can run on UEFI, N1) |
| `ncmem.h:37`, `ncmem.c:145-192` slot-3 NC prefix (`0x5000`) | Shrink to `0x1000`; `test_vmm.c:1010-1160` pins the prefix |
| `usb_core.c:896-901, 990-1010` inherited-address reuse, child BSR0 sync | Re-evaluate (reachable from the UEFI `cold_address` flow) |
| `i2c_tegra_cold.c` `!uefi_boot` arms (`:167`, `:232`), `imx219.c:146-210` kexec arm, `pcie_c8_guard.c:73-121` -21 arm | Dead on Jetson; keep for QEMU DIRECT |
| `main.c:758` EMC floor gate, `main.c:813` GA10B cold gate, `xhci.c:2018` XUSB cold gate | Become unconditional on Jetson |
| `boot.S:879-897` SPAN/PAN fix-up | Dead in effect (UEFI already has SPAN=1, PAN=0); keep as a cheap invariant or drop |
| `boot.S:907-926` MPIDR boot-CPU check skipped on Jetson | Can be restored (UEFI boots on CPU 0, *reading*) |
| `tegra_cpufreq` NDIV sync, `camrtc_init` RCE power-up, BPMP IVC resync, `uart_tegra.c` raw mode, watchdog disable, CLREX, DAIF mask | Keep (both paths use them; comments need rewording) |
| `pmm.c:1262-1290` `PMM_MAX_USER_RESERVES=2048` (sized for kexec weights extents) | Keep the API (`boot_models.c:117` uses it); the cap can shrink |
| `CMakeLists.txt:461-466` `JETSON_XHCI_REBOOT_ON_NOOP` (+ `scripts/ci/build_matrix.py:139`) | Dead |

Shell verbs and help: `nvgpu inherit`, `channel`, `instdump`,
`rebuild-gmmu`, `runlist-dump`, `fecs-stop-restart`, `fecs-newctx`,
`fecs-forcectx`, `gmmu *`, `ce smoke`, `weights-pool smoke`, non-cold
`oplib stage` (dead, E3); help text naming kexec at `help.c:738-740, 1121,
1180-1188, 1231, 1247-1249, 1330-1331, 1349-1351, 1776` and
`shell_sys.c:5230, 5250` (rewrite).

Tests: `host-tools/gsp-harness/test_ga10b_bringup.c` `test_inherit_*`
(`:889-950`), `test_scanner_*` (`:2849-3040`), `test_reserve_*` and
`test_resolve_handoff_prefers_boot_record` (`:2287-2830`),
`test_l2_flush_early_*` (`:3884-4030`); all of `test_ga10b_ce.c` and
`ce_stubs.c`; `kernel/tests/test_gpu.c:847-880`
(`test_l2_flush_early_ran_before_pmm_init`); `test_xhci_device.c:241, 313`
(STALE timeline); runtime `registry.rs:1455`
(`kexec_reports_per_op_staging`), `gpu_slm.rs:887-890, 1028-1037`. Dead.
The DIRECT rows of `test_c8_guard.c` and `test_camera.c` stay (QEMU).

### 6.2 Jetson scripts, tooling, lists, docs

| Item | Status |
|---|---|
| `scripts/jetson-kexec-slmos.sh` (`slmos-kexec`) | **Replace first**: T2-T4 must be done before the lab can stop using it |
| `scripts/systemd/jetson/slmos-autokexec.{service,target,env}`; extlinux auto-kexec entries on the boards | **Replace first** (T4, nano-1 BootOrder), then dead |
| `scripts/jetson-deploy-retry.sh`, `scripts/tests/test-jetson-deploy-retry-matcher.sh` | Dead |
| `scripts/tests/test-jetson-kexec.sh` | Dead |
| `scripts/tests/test-jetson-kexec-networking-smoke.sh` (+ `-local.sh`) | **Replace first** (N5) |
| `scripts/tests/jetson-gpu-lockdown-probe.sh` | Dead |
| `scripts/gpu-channel-helper.c`, `scripts/gpu-kernel-*.c`, `scripts/gpu-launch-common.{c,h}`, `scripts/jetson-channel-helper-rollback.md`, Makefile `mnist-shaders` helper copy (`:1129-1145`) | Dead (E2) |
| `scripts/arm-smmu-noshutdown/`, `scripts/tegra-xusb-noshutdown/`, `scripts/slmos-pcie-keepalive/`, `tools/nvgpu-patches/` | Dead |
| `scripts/hw-suite/known-failures-jetson-1109.txt` | Dead after T1 (the UEFI list becomes the only Jetson list); edit `docs/testing.md:211` |
| `.claude/skills/deploy-and-test/SKILL.md` Jetson steps (`:3, 16, 34-36, 88-115, 139, 150-160, 187-190`) | **Replace first** (T2, T3) |
| `.claude/skills/slmos-review/SKILL.md:77` boot-path rule | Doc edit |
| `docs/deploy/jetson-kexec.md`, `docs/deploy/jetson-helper-setup.md` | Archive |
| `docs/deploy/jetson-uefi-direct.md:8-10, 44, 98, 235-237` (setup step 4 checks a kexec boot) | Doc edit, needs a non-kexec provisioning check |
| `docs/lab-operations.md:72-110, 252-376`; `docs/jetson-boot.md`; `docs/architecture.md:88, 94-108`; `docs/setup.md:297-330`; `docs/testing.md:288-295`; root `CLAUDE.md` Jetson section | Doc edits |
| ADR 0010 | Superseded by a new ADR at removal |

Build matrix, Jetson: **no kexec-only build cell exists**. Both paths boot
the same `make kernel PLATFORM=JETSON_ORIN_NANO` (kexec loads `slmos.elf`,
UEFI loads `slmos.bin`). The only kexec-specific build switch is
`JETSON_XHCI_REBOOT_ON_NOOP`.

### 6.3 x86-64

| Item | Status |
|---|---|
| Makefile `kernel-kexec`, `_kernel-kexec-build`, `kernel-kexec-config-check`, `kernel-kexec-clean` (`:655-690`); `kernel-bzimage` (+ config-check, clean, `:758-800`); `kexec-verify` (`:720-732`); `kexec-deploy`, `KEXEC_MODE`, `KEXEC_HOST`, `KEXEC_NO_EXEC` (`:802-846`); lock files and signatures (`:216-217, 325-326, 340-341, 1643-1644`) | Dead, **but** removing them gives up the only route to an unlocked SEC2 (#185, §7) |
| `CMakeLists.txt:587-612, 1495-1505` `KEXEC_BUILD`, `BZIMAGE_BUILD` | Dead (same caveat) |
| `kernel/kernel-x86_64-kexec.ld`, `kernel/kernel-x86_64-bzimage.ld`, `kernel/arch/x86_64/bzimage_entry.S`; Multiboot v1 header in `trampoline32.S:18-50` (kept for kexec-tools) | Dead |
| `scripts/x86-kexec-slmos.sh`, `scripts/x86-kexec-deploy.sh`, `scripts/make-bzimage.py`, `scripts/tests/verify-kexec-build.sh` | Dead; the bare-metal half of `verify-kexec-build.sh` (MB2 header, entry address) has no other home (`x86-disk-verify` covers the disk image only) — **replace first** if those checks are wanted |
| `scripts/check-build-signatures.sh:6, 69` (in `make test`), `scripts/tests/test-build-order.sh:121-122` | Edit (drop two variants) |
| CI: `.github/workflows/build-matrix.yml` cells `kexec`, `bzimage` (`scripts/ci/build_matrix.py:12, 168, 185, 209-210`), `scripts/ci/build_cell.sh:9-10` | Dead (two build-matrix cells) |
| `lapic.c:117-439`, `timer_x86.c:111-131` x2APIC / PIT recovery and `test_x86_boot.c:2089-2403` | Keep: harmless on GRUB and protects against firmware that leaves x2APIC on |
| `docs/x86-64-gpu-inference-status.md` §1.6, §4.2.k-m; `docs/deploy/README.md:55`; `docs/deploy/x86-64-ssd.md:17, 177`; `docs/building.md:260, 466`; root `CLAUDE.md:134-139` | Doc edits |

## 7. Part B: x86-64 without Linux

Sources: `docs/architecture.md:88-111` (boot table), `docs/x86-64-gpu-inference-status.md` §0, §2, §4.2.k-m, `kernel/arch/x86_64/`, `kernel/tests/test_x86_boot.c`, ADR 0010, #185 and its comments, open `platform:x86-64` issues (#73, #110, #147, #172, #185, #188, #238, #241, #243, #847, #870, #1246, #1247, #1248, #1304).

Paths: **K-mb2** = kexec from Ubuntu, Multiboot2 loader, linked at `0x20000000` (`make kernel-kexec`, `kernel-x86_64-kexec.ld`); **K-bz** = kexec, Linux-bzImage wrapper (`make kernel-bzimage`, `bzimage_entry.S`); **GRUB** = GRUB Multiboot2, ISO or UEFI disk image, linked at `0x100000` (`make kernel`, `make x86-disk`). No native x86 UEFI stub exists today; "UEFI" on x86 means GRUB-EFI loading the Multiboot2 ELF.

| Capability | K-mb2 / K-bz | GRUB Multiboot2 | Evidence | Gap? |
|---|---|---|---|---|
| Boot to shell, Ring 0, long mode | ✅ (both loaders; silent until `--console-serial`, §4.2.k) | ✅ | ADR 0010 x86 bullet; `docs/architecture.md:90-92`; `make test PLATFORM=X86_64` boots the GRUB ISO | no |
| LAPIC timer, preemption, SMP | ✅, with extra code to undo Linux state: x2APIC left on (`lapic.c:117`, `:252`), PIT channel 2 disabled by the chipset (`lapic.c:386-439`, `timer_x86.c:111-131`) | ✅ (no inherited state to undo) | `test_x86_boot.c:2089-2403` (x2APIC / PIT recovery tests, PR #268) | no; the recovery code is kexec-motivated but harmless and also covers firmware that leaves x2APIC on |
| Memory map, PMM | ✅ (Multiboot2 info from kexec-tools; bzImage path clears `multiboot_ptr`, `bzimage_entry.S:77`, and relies on defaults) | ✅ (Multiboot2 info from GRUB) | `bzimage_entry.S`, `platform_x86.c:139` | no (GRUB is the better-described path) |
| Networking | QEMU virtio-pci only on every path; test-pc RTL8168 not written (#243) | same | `docs/fact-sheets/networking.md:9` | no (absent on both) |
| Storage, shell, Lua, IPC, schedulers, eviction, SSH (QEMU) | path-agnostic | path-agnostic | fact sheets, x86-64 column | no |
| Test suite | not run as a suite on kexec | `make test PLATFORM=X86_64` (GRUB ISO, `isa-debug-exit`); test-pc SD recipe (#237, PR #1023) | `CLAUDE.md` build section | no; GRUB is the tested path |
| dGPU (GA107): VBIOS parse, FWSEC-FRTS (GSP Falcon) | ✅ | ✅ (FWSEC-FRTS succeeds on bare metal, §2.5) | §1.2, §2.5 | no |
| dGPU: SEC2 accessible (CPUCTL not `0xbadf5620`) | ✅ after `modprobe nouveau modeset=1` + ~3.4 s, `peek 0x53840100` = `0x00000020` | ❌ locked from UEFI POST on (865 of 1024 SEC2 offsets) | #185 comment 1; §2.5; memory note on #185 | **yes (the only one)** |
| dGPU: Booter Load on SEC2 | 🟡 runs after the BOOTVEC fix (PR #289), then hangs / rejects on incomplete `GspFwWprMeta`; Stage A (minimum WprMeta) landed, its MAILBOX0 reading never taken | ❌ phase 106, STARTCPU has no effect through the lock | §0, §4.2.l, §4.2.m | yes (follows from SEC2) |
| dGPU: GSP-RM RISC-V start, RPC, compute | ❌ | ❌ | §0 ("Stages B+C ... stay on the E4 boundary") | no (absent on both) |
| Build variants, CI cells, checks | `kernel-kexec`, `kernel-bzimage`, `kexec-verify`, `kexec-deploy`; CI matrix cells `kexec`, `bzimage`; `check-build-signatures` | `kernel`, `x86-disk`, `x86-disk-verify` | Makefile:655-846; `scripts/ci/build_matrix.py:209-210` | n/a (removal inventory, §6) |

### Answers

**(a) Apart from the dGPU, does anything work under x86 kexec that does not work under GRUB Multiboot2?** No. Every non-GPU capability in the matrix works under GRUB, and GRUB is the path the x86 test suite and the test-pc SD recipe use. The kexec-specific x86 code (x2APIC and PIT recovery in `lapic.c` / `timer_x86.c`, the bzImage entry stub, the Multiboot v1 header kept for kexec-tools in `trampoline32.S:18-50`) exists to survive Linux's leftovers, not to provide a capability. Open x86 issues (#73, #110, #147, #172, #238, #243, #847, #870, #1246-#1248, #1304) are path-agnostic; #241 is a lab-infrastructure problem on the Ubuntu SSD that the kexec workflow depends on.

**(b) What does the dGPU path get from Linux, and how far does bring-up get under kexec?** From Linux it gets exactly one thing that matters: SEC2 with its priv-level masks relaxed, which nouveau's on-GPU firmware does about 3.4 s after `modprobe nouveau modeset=1` (CPUCTL `0xbadf5620` → `0x00000020`), with no CPU MMIO write to the SEC2 aperture in a 142k-event mmiotrace and no ACR or FWSEC-SB call in bpftrace. As side effects it also inherits SEC2's scrub-complete state (HWCFG2 `0x47f7`, SCRUBBING clear) and a GPU kept out of runtime PM (`power/control = on`). DEVINIT itself is not something kexec adds: UEFI POST has already run it on both paths (the display is on the dGPU's HDMI). Under kexec, bring-up gets to Phase 2: firmware load ✅, FWSEC-FRTS ✅ (WPR2 populated), Booter Load starts executing after the BOOTVEC fix (CPUCTL `0x00`), then hangs or rejects on the incomplete `GspFwWprMeta`; Stage A (minimum WprMeta + radix3 chain) is in tree and its hardware MAILBOX0 reading was never taken, so the furthest measured point is "booter running, waiting on WprMeta" (2026-04-18). GSP-RM never starts on any path.

**(c) What would a cold dGPU feasibility spike (#185) need to answer, and what evidence exists?** It needs to answer, in order: (1) what relaxes SEC2's PLM: which nouveau / GSP step (deferred workqueue or DRM-init trigger, ~3.4 s after modprobe) arms the on-GPU firmware, found by widening the bpftrace probe set (`nouveau_drm_*`, `r535_gsp_*`, `*booter*`) as #185 proposes; (2) whether that step needs anything only a Linux driver stack has (for example a GSP-RM instance already running, in which case cold bring-up is circular), or can be replayed from SLM-OS; (3) whether a VBIOS DEVINIT or init-script replay is required at all, given that UEFI POST already ran DEVINIT and the lock is present after it; (4) independently of the lock, whether Booter Load gets past WprMeta with Stage A + B on the kexec path, since a cold path is worth nothing if the downstream stages fail anyway. Evidence against cheap feasibility: the lock is present on bare metal after POST (§2.5), CPU writes cannot reach the PLMs (they read as poison), NVIDIA publishes no PLM offsets, and the obvious triggers (ACR, FWSEC-SB, CPU MMIO) are ruled out. Evidence for: the unlock is reproducible and deterministic under nouveau, it is done by firmware (so a firmware-side trigger exists and can in principle be issued by any driver that reproduces nouveau's sequence), GSP Falcon and SEC2's mailbox tier are reachable from bare metal, and FWSEC-FRTS already succeeds there. No measurement since 2026-04-18 exists; the investigation has been parked since GPU work moved to Jetson.

## 8. Blind critic and Dissent

**Method.** After the matrix was drafted (its rows as in §3 without the
rows marked C), one critic ran on Fable, in the background, with only the
parity bar, the repository and read-only `gh` access; it was told to ignore
`docs/archive/` and did not read this file. Its task: independently list
every Jetson capability or behaviour that depends on Linux having booted
first. It returned 43 rows and a list of genuine gaps. Its rows were diffed
against the matrix by hand, and every new row was checked against the code
or the cited file before it went in.

**Rows the critic found that the matrix had missed (added, Src C):**

| Critic row | Matrix row | Result |
|---|---|---|
| 21 boot entropy seed | B14 | **new gap**, #1308. Confirmed: 8 B `kaslr-seed` on kexec, 0 B and a WARN on UEFI. It has no boot-source branch, which is why the code grep missed it |
| 4 MNIST HMMA tier | G16 | **new gap**, #1315 (E7 proposed). Confirmed: cold pipeline is SIMT; 0.30 vs 0.41 ms |
| 7 weights swappable without rebuild | G17 | **new gap**, tracked by #1253 |
| 26 power-mode selection | B15 | **new gap**, #1316 (E6 proposed) |
| 36 per-session kernel image | T3 (widened) | folded into #1310 |
| 35 deploy still needs SD Linux; F11 path | T2 (note) | folded into #1309's done criteria; the critic's "not verified on hardware" is narrower than it reads: path A is verified, only the extra-F11 detail is not (`jetson-uefi-direct.md:493-512`) |
| 6 eviction batch | G18 | not a gap (D2) |
| 8 arbitrary CUDA launcher | G19 | not a gap (D3) |
| 11 firmware fetch | G20 | not a gap; Linux stays a build tool |
| 17 SMMU bypass | B17 | not a gap; unchecked assumption, noted |
| 22 per-boot command line | B16 | absent on both |
| 33 INA3221 energy | X4 | absent on both |
| 16 help text "IMX219 DT overlay loaded by Linux pre-kexec" | §3.3 | stale doc (`help.c:1247-1249`) |
| 40 kexec-clock baselines | §3.3, B15 note | docs re-baseline item |

**Rows the matrix had that the critic did not list:** B9 (`usertest` on
UEFI, #1313), T4 as a gap on jetson-nano-1 (the critic has it as row 37,
"TOOL GAP on nano-1": agreement), the boot-time reading (B1), and the two
"kexec code runs on UEFI" findings in §3.1. No disagreement there: the
critic was not asked about evidence depth or code hygiene.

**Agreement.** Both lists put the five #1231 entries as the only list-half
violations, classify every Linux-initialised hardware block as having a
UEFI equivalent, call camera, operator library, multi-kind GPU switching and
model delivery better on UEFI today, and put #1296, #1189, #1094 down as
kexec defects. Both find the lab tooling (gate b) to be the largest block
of remaining work.

### Dissent

**D1. The SLM per-op GPU tier (G7).**
- *Critic (row 9):* EQ, "UEFI ahead": the operator library works on the
  cold channel through `oplib_cold_attach` and `nvgpu oplib wpool`, and on
  kexec the per-op path is broken (#1189).
- *Matrix:* gap unless exempted. Operator-library dispatch (G6) and the SLM
  per-op tier (G7) are separate capabilities: `gpu_load_message`
  (`registry.rs:1136-1160`) says a UEFI boot has no per-op weights pool,
  and a UEFI session falls to the CPU, not to per-op GPU, when the program
  cannot be built (`session.rs:373`). That the tier is broken on kexec too
  (#1189) is a defect in a capability the kexec path still claims, so under
  the bar as written it counts; E1 proposes exempting it.

**D2. Eviction producer batch other than 64 (G18).**
- *Critic (row 6):* "GAP (niche) / KO": the helper accepts `--batch` 1-256;
  the cold pipeline is fixed at 64.
- *Matrix:* not a gap. The deployed kexec path passes no `--batch`
  (`ga10b_cold_pipelines.h:23-24`), so both paths run 64; other sizes were
  only reachable by hand-running the Linux helper.

**D3. Launching an arbitrary CUDA kernel staged by a Linux launcher (G19).**
- *Critic (row 8):* "KO / EQ", unknown whether `nvgpu launch-kernel` works
  on the cold channel.
- *Matrix:* not counted, folded into E2 (the Linux helpers are a mechanism;
  UEFI's equivalent is kernels embedded in the operator library). Close to
  agreement; the difference is only whether to call it out separately.

**D4. Gate (c) evidence and UEFI-only intermittents.**
- *Critic (gap 7):* a gap of size L: #1262, #1284, #1292, #1204 are open on
  UEFI and uncounted by the bar; RJ45 evidence is jetson-nano-2 only and
  camera evidence jetson-nano-1 only.
- *Matrix:* outside the bar as stated (the bar counts capabilities and list
  entries, not intermittent rates). Recorded as row T7 and §9: gate (c) of
  #1252 owes a both-board, N ≥ 10 measurement, and that measurement is
  where these four issues and the one-board evidence belong.

**D5. Linux still in the lab (critic row 35).**
- *Critic:* "TOOL GAP: removing kexec does not remove Linux from the lab";
  the UEFI deploy needs SD Linux over SSH.
- *Matrix:* true, and recorded in T2, but not a separate parity gap: the
  kexec path needs the same Linux, so nothing that works under kexec stops
  working. A Linux-free deploy (network or self-update) would be new work
  (the critic sizes it L, no Jetson block driver) and is a scope decision
  for the user, not a parity item.

**D6. Count of the kexec list.** The critic reads the kexec list as "10
tests + 1 check line"; §2 counts 11 entries. Both are right: the file's
header says "10 tests, 11 when `test_slm_uptime_us` (#1124) falls in its
failing window". No effect on the diff.

## 9. Recommendation for Phase 1

**Recommendation: individual sessions, not a gauntlet, for Phase 1, with
one gauntlet at the end for gate (c).**

- The gaps are independent and small. Six are S, and the M items split into
  one lab-tooling block (T2, T3, T5 belong together: one session on the
  skill and `jetson-uefi-deploy.sh`) and three items proposed for exemption.
  Nothing needs coordinated multi-board work until the tooling exists.
- Order: decide E1, E6, E7 first (it removes up to three M items); then the
  tooling session (#1309 with #1310, #1187 hygiene), the nano-1 boot order
  (#1311), and the smoke script (#1312), since every later hardware check
  depends on UEFI deploys working from the skill. The kernel items (#1308
  entropy, #1231 tests, #1313 `usertest`) can run in parallel, one session
  each, with no lab dependency beyond a final boot. #1253 (L) follows its
  own ADR and does not block the sunset unless G17 is held to the bar.
- A gauntlet fits gate (c), not the gaps: once the tooling works, a
  both-board UEFI suite and `boot_test` campaign (N ≥ 10 each) measures
  reliability against kexec and settles D4. Running it before the tooling
  exists would spend board time on by-hand deploys and the #1187 FAT risk.
