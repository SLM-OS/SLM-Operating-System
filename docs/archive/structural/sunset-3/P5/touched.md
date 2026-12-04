# P5 (docs) — touched files and remaining grep hits

Kexec sunset Phase 3 (#1252), branch `kexec-sunset/p5-docs`, base
`2d6d4d0193b18db9e38deb6b1190cb0f30959ee2`.

**Checked against (round 3):** P2 `eecec332` (`origin/kexec-sunset/p2-kernel`,
round 2; round 2 of P5 checked `daa54b58`), P1 `19ab5e05` (`origin/kexec-sunset/p1-adr`,
`docs/adr/0018-jetson-uefi-direct-only.md`), P4 `1844aea4`, P3 `e826416c`.
Names and behaviour in the docs follow those heads: the refusal is
`jetson_refuse_unsupported_entry()` right after `uart_init()`, before
`dtb_parse`, printing the banner only in the refusal arm; -21 is
`PCIE_C8_REFUSED_NOT_UEFI` (QEMU DIRECT only); `nvgpu run` is deleted (ADR 0018 section 5, P2 round 2);
`tegra_i2c_cam_boot_hook` still checks the boot source (always UEFI on
Jetson). Round 1 (heads before `ab44def7`) followed `step0-decisions.md`
because P2 was not on origin then.

## Round 2: critic P5-r1 findings

| Finding | What changed |
|---|---|
| F1 `troubleshooting.md` Jetson entries | "No serial output" (USB-C debug port, UARTC via TCU, UARTA blocked) and "Kernel doesn't boot" (`unsupported entry`, `--check`, UEFI entries, `EFI_LOAD_ERROR`) rewritten for UEFI-direct, pointing at `jetson-boot.md` and `jetson-uefi-direct.md` |
| F2 root `CLAUDE.md` fan | "drives the fan on both boot paths" -> "drives the fan" |
| F3 `jetson-uefi-direct.md` `camstate` | "safe before the camera blocks are powered" |
| F4 `jetson-camera-imx219-driver-notes.md` | six "both paths" phrases now describe the UEFI-direct boot, kexec observations as "(also seen after the removed kexec boot)" |
| F5 / F10 banners | see the per-doc choice table below |
| F6 `testing.md:244` | "tested on Jetson as well as on the boots without a channel"; `:219-220` restored to the benchmark text so P3's version merges |
| F7 refusal order | root `CLAUDE.md`, `architecture.md`, `jetson-boot.md`, `jetson-uefi-direct.md`: `jetson_refuse_unsupported_entry()` right after `uart_init()`, before `dtb_parse`; banner printed only on refusal |
| F8 `nvgpu run` | help line removed from `help.c`; `admin-telemetry-suite.md:45, 495` say channels come only from `nvgpu cold` |
| F9 "UART LSR Barrier" | heading kept (P2 cites it, orchestrator ruling) |
| F11 Jetson clock | `benchmarks.md:16` 1728 MHz (UEFI default), the kexec rows at `:603`, `:754` and `work-stealing-bench.md` labelled (corrected in round 3: CPU clock not recorded) |
| F12 `fact-sheets/gpu-inference.md:28` | latencies labelled as kexec-path (2026-10-30) and marked pending; "producer `--batch 64`" -> "fixed batch of 64 in the cold pipeline" |
| F13 / O1 | markers added (P6 (g) list below); `performance.md` dated as an April 2026 kexec-boot snapshot with markers on its Jetson rows |
| O4 | empty lines removed in `fact-sheets/boot.md`, `fact-sheets/networking.md` table, `jetson-uefi-direct.md` (two double blanks) |
| N1 | every marker was made the exact P6 (g) pending comment; notes moved to separate comments (all markers replaced in round 5) |
| O2, O3 | left (orchestrator ruling) |

### Per-doc choice for the former banner docs

| Doc | Choice | Result |
|---|---|---|
| `docs/plans/slm-integration-plan.md` | (a) archive | `docs/archive/plans/slm-integration-plan.md`, archive note; inbound links repointed in `tutorials/slm-models.md`, `slm-prompt.md`, `slm-component.md`, `design/slm-integration.md`, `runtime/src/slm/{kv_cache,tokenizer,decoder,sampler,session,forward}.rs`, `host-tools/gguf-inspect/README.md`; relative links inside fixed. Not repointed: ADR 0004:21, ADR 0015:37 (P1's) |
| `docs/plans/jetson-preemption-restoration-plan.md` | (a) archive | `docs/archive/plans/`; `Makefile:91` comment and `fact-sheets/preemption.md:84` repointed (`docs/plans/` is now empty, `design/README.md:32` points at `../archive/plans/`) |
| `docs/testing/jetson-ws-reliability-2026-04-15.md` (+ `runs.txt`) | (a) archive | `docs/archive/test-runs/`; its own path reference updated |
| `docs/design/gpu-slm-handoff.md` | (a) archive | `docs/archive/plans/gpu-slm-handoff.md` (the archive has no design folder); `design/README.md:24` and `runtime/src/inference/gpu_slm.rs` repointed. Not repointed: `kernel/include/gpu_handoff.h:23, 56`, inside hunks P2 rewrites |
| `docs/jetson-pcie-investigation.md` | (b) live | banner removed; status (December 2026, UEFI-direct only), -21 as `PCIE_C8_REFUSED_NOT_UEFI` in the status and guard table (QEMU DIRECT only, kexec-era 3/3 refusal labelled), section renamed "Guard and access bracket"; the April section stays "History: the kexec-path investigation"; script names -> "the Linux kexec helper (removed in #1252)" or a 2d6d4d01 citation |
| `docs/jetson-camera-imx219-plan.md` | (b) live | banner removed; status after UEFI-direct, kexec results labelled; "Capture after kexec" task closed as moot (✅, counts 3 open); UEFI section and `camstate` wording; script names replaced |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md` | (b) live | banner -> status line; firmware/bring-up paragraphs for UEFI; kexec sections titled "(kexec boot)" / "(history ...)"; open questions marked moot; script names replaced or cited at 2d6d4d01 |
| `docs/jetson-camera-vi-driver-notes.md`, `-tegra-gpio-notes.md`, `-nvcsi-driver-notes.md` | (b) live | banner -> status line; SMMU paragraph, pinmux (PH.06/PCC.03 forced to GPIO after UEFI), EL2 access and RTCPU-firmware items rewritten or marked "(kexec boot; moot since ADR 0018)" |
| `docs/design/gpu-policy-models.md` | (b) live | banner -> status: implemented by `ga10b_cold_pipelines.c` on every boot (#1092); section B titled kexec path; producer names -> "the Linux ... producer (removed in #1252)" |
| `docs/design/gpu-weights-pool.md` | (b) live | banner -> status: implemented on the cold channel (`nvgpu oplib wpool`, 64 MB chunks, memcpy + cache clean, `oplib_cold.c`); wire-format, helper and memory-cost sections titled kexec path; helper names replaced or cited at 2d6d4d01 |
| `docs/jetson-cbb-report.md` | (b) live | kept as edited in round 1 (status note, BPMP correction, current rows); its kexec lines are labelled history |
| `design/slm-integration.md:339, 592`, `eviction.md:776, 791`, `networking.md:1378`, `testing/x86-gpu-sec2-unlock-trace-2026-04-17.md:232`, `design/gpu-policy-models.md` PR-6 row | (c) reword | script names -> "the Linux launcher / kexec helper / kernel module (removed in #1252)" |

After round 2, `grep -rnE` for the deleted script names over `docs` minus
`archive`, `evidence` and `adr` leaves: `lab-operations.md:82-86` (the one
allowed board-side statement) and three citations at 2d6d4d01
(`jetson-pcie-investigation.md:475-477`, `jetson-camera-rtcpu-ivc-driver-notes.md:351`,
`design/gpu-weights-pool.md:148`).

## Round 5: P6 (g) figures (orchestrator, final round)

See "P6 (g) results (round 5)" below for the per-row list. Branch
`kexec-sunset/p5-docs-r4` from `origin/kexec-sunset/phase-3` (`a26cb4e2`),
docs only. A grep for the marker string over `docs/` and `CLAUDE.md` outside `docs/archive/`
returns nothing; inside `docs/archive/` the string remains only in the
orchestrator's and critic's records (`sunset-3.md`, `P5/brief.md`,
`critic/P5-*.md`), which are not P5's files.

## Round 4: orchestrator items

| Item | What changed |
|---|---|
| R8 | `jetson-pcie-investigation.md:183` no longer says `PCIE_C8_REFUSED_KEXEC` stays as an alias (P2 round 2 deleted both aliases) |
| `testing.md` lone-free-pages notes | already past tense since round 1 (P3 e826416c does not touch :311-349 or :872-885); the table row now says "the former Jetson kexec boot" |
| Per-op pipeline timing (P2 round 3 `ae667e94` deleted it) | `shell.md`: the `Last ops:` bullet of `sched stats` removed; `eviction.md:732-734` and `design/gpu-policy-models.md:312` say `Last pipeline ops:` existed then and was removed in #1252; `help.c` never named either line |
| "UART LSR Barrier" | root `CLAUDE.md:227` keeps the bold label `**UART LSR Barrier:**` that P2 cites (`camrtc.c:120` at `ae667e94`) |

## Round 3: critic P5-r2 findings

| Finding | What changed |
|---|---|
| R1 `design/gpu-policy-models.md` | "Why this matters" titled "(April 2026 motivation, kexec path removed in #1252)" and opened "As written in April 2026"; "Prerequisites / blockers" titled kexec path with a line that the cold channel has no Linux prerequisite; status line names both sections |
| R2 `design/gpu-weights-pool.md:80-87, 108` | pool-size sentence no longer counts Linux services; "Lifecycle" opens "**Kexec path (removed in #1252).**" and its kexec paragraphs end with a note that they describe the kexec-path design |
| R3 `jetson-camera-rtcpu-ivc-driver-notes.md:317` | "Boot handshake" row: BPMP IVC handshake runs on every boot (ADR 0018 section 7), HELLO on every boot, kexec state in parentheses as history; SMMU row's "kexec advantage" put in the past tense |
| R4 `jetson-camera-imx219-plan.md:1015-1016` | "off after a UEFI-direct boot (and after the removed kexec boot)" |
| R5 root `CLAUDE.md:229` | "five instructions" (P2 `boot.S:899-903`, ADR 0018 section 6 D3) |
| R6 clock figures | `benchmarks.md:16, :603, :754`, the `:841` note and `work-stealing-bench.md:97` now say "CPU clock not recorded (before the #1053 pin it varied with the governor)"; no capture in the record shows the clock for these figures (all predate `54945d05`, 2026-11-01). 1344 MHz is kept only in `networking.md:1114` (base text, post-pin iperf comparison) and `shell.md:152` (the NDIV the helper pinned) |
| R7 `performance.md:5-7` | "will hold the re-measured figures after P6 (g)" |
| P3 critic: `networking.md:1768, 1769, 1773` | rows for the three deleted tests (`test_attach_stale_hides_connected_device`, `test_attach_stale_unplug_advances_to_wait`, `test_attach_full_replug_sequence`) removed; the other `test_attach_*` rows exist at P3 `e826416c` |
| `ga10b_handoff_reserve.c` / `ga10b_kexec_l2_flush_early` | P5's root `CLAUDE.md:243` and `kernel/CLAUDE.md:832-841` name the function only in the past tense ("flushed before `pmm_init`. Removed with the kexec path"; "ran ... until the kexec path was removed"); `ga10b_handoff_reserve.c` is not named. At P2 `eecec332` root `CLAUDE.md:230` and `kernel/CLAUDE.md:846` still carry the base text (present tense); P2 does not edit those lines, so P5's rewrite merges over them |
| Orchestrator: launch path (P2 `eecec332`) | `gpu-compute.md:18-25`: the `ga10b_build_launch_kernel_with_sema_pushbuffer` bullet is now history ("removed in #1252"), with the current v7 drain-then-release entry (`ga10b_build_compute_drain_sema_release_pushbuffer`, #1145). "v6 handoff" as the current GPU path reworded to the cold channel's v7 MNIST pipeline in `demo-admin.md:298`, `design/admin-telemetry-suite.md:337`, `jetson-camera-imx219-plan.md:68`, `design/gpu-per-op-dispatch.md:28, 218`; `design/gpu-policy-models.md:234-237, 348-349` say v7 only since #1252. No doc outside `docs/archive/` names `ga10b_bringup_run`. Still current at `eecec332` and left as is: `ga10b_build_launch_kernel_pushbuffer` and the PCAS2_B rule (`kernel/CLAUDE.md:678-708`), `ga10b_bringup_launch_kernel`, `ga10b_bringup_set_input`, `ga10b_bringup_read_pipeline_output`. `design/slm-integration.md:339-341` (`nvgpu launch-kernel`) sits in the section titled "history: removed in ADR 0018" |

## Parity-0 §3.3 rows

| §3.3 row | What changed |
|---|---|
| `docs/fact-sheets/boot.md:52` (UEFI lacks USB/GPU, kexec needed) | Replaced with a "Jetson kexec boot — removed (ADR 0018)" bullet: USB, RJ45, GPU compute and camera come up from cold (#1084, #25, #1088, #1092, #1235) |
| `docs/fact-sheets/boot.md:55` (BPMP IVC unreachable) | Row removed; BPMP drives every cold bring-up |
| `docs/fact-sheets/boot.md:9, 12-14, 22` (kexec load addr, `slmos-kexec`, ~45 s) | Jetson column: PE image via the EFI stub, `jetson-uefi-deploy.sh`, UEFI-direct boot time; Skipped section and date updated |
| `docs/fact-sheets/gpu-inference.md:17, 24, 34` (channels only inherited; creation hits CBB) | Boot phases and channel creation describe the cold bring-up and SLM-OS's own channel; GPU program row replaces kexec inherit; row 34 is now "Jetson kexec channel inherit — removed (ADR 0018)" |
| `docs/fact-sheets/README.md:39, 48` (networking USB only) | RJ45 + USB CDC-ECM |
| `docs/fact-sheets/testing.md:28-29` (GPU/network HW tests blocked) | Both run on hardware |
| `docs/deploy/README.md:54` (UEFI lacks USB/GPU) | Jetson row: SD card holds the deploy host; UEFI-direct only, everything from cold; kexec guides archived. x86 row says kexec stays a lab-only harness until #185 |
| `docs/jetson-boot.md:5, 108-110` (kexec primary) | Whole file rewritten for UEFI-direct only (boot chain box diagram, UEFI entries, PE format, "Unsupported entry" section, checklist with `--session`) |
| `docs/deploy/jetson-kexec.md:3` ("primary deploy path") | File archived to `docs/archive/setup/jetson-kexec.md` with the archive note |
| `docs/adr/0010-kexec-vs-uefi-direct.md:41` | P1's file, not edited (the `jetson-uefi-direct.md` row it cites already says #1092) |
| `docs/getting-started.md:17` ("EL2 via kexec") | "(EL2, UEFI-direct boot only, ADR 0018)" |
| `docs/gpu.md:5-10` | Status: GPU compute on SLM-OS's own channel after the cold bring-up; inherit stated as history |
| `docs/gpu-compute.md:5-6` | Same, April 2026 notes labelled as written on the kexec path |
| `docs/demo.md:278-283` (blocked by post-kexec RAS) | RAS error stated as a property of the removed kexec path; demo not yet re-run on UEFI-direct |
| `docs/building.md:765` (TCU does not work after kexec) | Serial section: UARTC TX, TCU HSP mailbox RX; platform table and deploy section UEFI-direct |
| `docs/setup.md:330`; `docs/lab-operations.md:256` (power-cycle boots via kexec; deploy via SSH + kexec) | setup.md models section no longer assumes kexec; lab-operations deploy section is UEFI-direct (`jetson-uefi-deploy.sh`, `--check`, BootNext, nano-2 BootOrder) |
| `kernel/src/help.c:1247-1249` (IMX219 DT overlay pre-kexec, held by slmos-kexec) | IMX219 prerequisites: the driver programs pinmux/power itself, cam_i2c cold run |
| `docs/benchmarks.md:839-856`, `docs/cross-platform-inference-bench.md:126-131` | P6 (g) markers, old figures kept (replaced by the measured figures in round 5); cross-platform capture procedure (:126-131) rewritten for `jetson-uefi-deploy.sh --session` |
| `CMakeLists.txt:494`; `spinlock.h` | P2's, not edited |

## Parity-0 §6.2 doc rows

| §6.2 row | What changed |
|---|---|
| `docs/deploy/jetson-kexec.md`, `docs/deploy/jetson-helper-setup.md` | `git mv` to `docs/archive/setup/`, one-line archive note after the H1; links fixed in `jetson-boot.md`, `jetson-uefi-direct.md`, `deploy/README.md`. Remaining links: Makefile:1175 and the autokexec units (both gone on P4's branch), ADR 0010 (P1) |
| `docs/deploy/jetson-uefi-direct.md:8-10, 44, 98, 235-237` (setup step checks a kexec boot) | Intro: UEFI-direct only; step 4 makes the microSD install the deploy host; step 7 is the provisioning check: `jetson-uefi-deploy.sh --check` exit 0 with `esp: fsck clean`, listing/sha256 match, SLM-OS boot entries, then `kernel status` on the first UEFI boot printing `running kernel: SLM-OS <v> (build <stamp>, sha <short sha>)`; an `unsupported entry` line means the EFI stub did not run |
| `docs/lab-operations.md:72-110, 252-376` | Jetson intro and board tables (deploy host rows, extlinux default), one "Board-side kexec leftovers" paragraph (D6.3), "Deploying to Jetson (UEFI-direct)", recovery and troubleshooting rewritten; kexec helper/autokexec install steps removed |
| `docs/jetson-boot.md` | Rewritten (above) |
| `docs/architecture.md:88, 94-108` | Boot table: Jetson kexec row removed, x86 kexec rows labelled lab-only harness; "Jetson: UEFI direct only (ADR 0018)" paragraph; cpufreq line; scripts/tools tree; "Retire kexec" marked done on Jetson |
| `docs/setup.md:297-330` | Models section for UEFI-direct (ESP `\slmos\models\`) |
| `docs/testing.md:288-295` | Jetson test flow is UEFI-direct (#1231); filter recipe without kexec; test_pmm notes as history. Known-failures table (:211-212) left to P3 |
| Root `CLAUDE.md` Jetson section | Build comment, x86 kexec comment, status, Known Issues rewritten as boot invariants plus a "History (kexec, removed in ADR 0018)" list, CBB approach, SMP, "Boot: UEFI-direct only" with the refusal, cold bring-ups on every boot, RJ45 -21 wording, host checks (`check-jetson-entry-order`), TCU row; the stale "GPU CBB Firewall / stub GPU driver" known issue and "GPU remains blocked" CBB sentence now say BAR0 is reachable once GA10B is powered (#1088) |

## Files touched

| File | What changed |
|---|---|
| `CLAUDE.md` | See §6.2 |
| `kernel/CLAUDE.md` | Context-switch ledger is Jetson UEFI-direct; `slmos-kexec` reproducer removed; #1207 condensed to history; DTB/kexec-tools sentence and test_pmm note as history |
| `runtime/CLAUDE.md` | No hits; unchanged |
| `kernel/src/help.c` | Round 2: `nvgpu run` help line removed (F8). Base lines :1191 (`gpu use` producers `gpu-kernel-sched-mlp.c` / `--preserve-for-kexec`), :1253 (IMX219 "held across kexec by slmos-kexec") and :1354 (`nvgpu prepare` "slmos-kexec helper" runtime-suspend) rewritten or removed; also model GPU decision, bpmp, `gpu use inference/sched`, hspdiag, imx219 prerequisites, `nvgpu cold` usage/footer, pcietrain/rtl/rtldiag -21 ("when not booted through UEFI (-21)"), xhci. Help entries of P2's E3 verbs untouched |
| `kernel/src/shell_sys.c` | `cmd_xhci` comment and string (base :5280 "check slmos-kexec" is gone): `xhci: not live (XUSB cold bring-up incomplete? see the xusb-cold boot lines)`; the `bpmp pcie` comment no longer names `slmos-kexec` |
| `docs/archive/setup/jetson-kexec.md`, `docs/archive/setup/jetson-helper-setup.md` | Moved, archive note |
| `docs/deploy/jetson-uefi-direct.md` | See §6.2; works table, RJ45/XUSB/camera/GA10B/sched/oplib sections describe the cold channel only; `nvgpu weights-pool smoke` row removed; findings 4/13/15/17 as history; troubleshooting rows for `unsupported entry`, EL3, -21 |
| `docs/deploy/README.md` | Jetson and x86 rows |
| `docs/jetson-boot.md` | Rewritten |
| `docs/lab-operations.md` | See §6.2 |
| `docs/architecture.md`, `docs/setup.md`, `docs/testing.md` | See §6.2 |
| `docs/fact-sheets/{boot,gpu-inference,README,testing,networking,shell,memory,components}.md` | UEFI-direct facts (§3.3); networking/shell guard codes; NC uses; EL0 row |
| `docs/gpu.md`, `docs/gpu-compute.md`, `docs/demo.md`, `docs/building.md`, `docs/getting-started.md` | §3.3 |
| `docs/benchmarks.md` | Platform status "Hardware verified (UEFI-direct boot)"; P6 (g) markers (round 5: measured figures); infer-stress heading and outlier note say kexec boot (removed); GPU fast-path sentence |
| `docs/cross-platform-inference-bench.md` | P6 (g) markers on the Jetson TBD rows (round 5: measured figures); capture procedure via `--session`; GPU/CBB sentence; energy note |
| `docs/shell.md` | `cpu ndiv` note; `gpu use inference/sched` rows describe the cold channel |
| `docs/demo-admin.md` | Deploy prerequisite UEFI-direct; sched-MLP pipeline from the cold bring-up |
| `docs/platform-abstraction.md` | DTB-blob loaders; Jetson boot table (UEFI-direct, PE, DTB from configuration table); TCU sentence; hardware-testing tip |
| `docs/networking.md` | RJ45 on every boot, -21 only on QEMU DIRECT; C4 row; USB CDC-ECM from cold (#1084); SMMU and retained-hub rows labelled history |
| `docs/uart-hardware.md` | "MMIO Ordering Before LSR Reads"; CLAUDE.md section name |
| `docs/security.md` | kaslr-seed and RNG banner on Jetson UEFI-direct |
| `docs/tutorials/slm-prompt.md`, `docs/tutorials/slm-models.md` | Prerequisite UEFI-direct; `--gpu on` refusal reason; operator library on the cold channel |
| `docs/memory-map.md` | #1207 paragraphs labelled kexec history |
| `docs/ssh.md` | Host-key persistence measured on the removed kexec boot |
| `docs/net-dma-coherence.md` | SMMU question answered by ADR 0018 / cold NIC bring-up |
| `docs/future-work.md` | GA10B item; Jetson re-measurement deferral now P6 (g) |
| `docs/eviction-xgboost-graduation.md` | "fresh boot" instead of kexec |
| `docs/lua.md` | `imx219_session_reset` cold run; imx219-0 works after UEFI-direct (no post-kexec CH_SETUP note) |
| `docs/boot-sequence.md` | Initial EL and `.bin` format rows |
| `docs/design/slm-gpu-program.md` | `--gpu on` refusal reason; forced reload note as history |
| `docs/design/admin-telemetry-suite.md` | Substrate is the cold bring-up; verb list |
| `docs/design/README.md` | gpu-slm-handoff row marked historical |
| `docs/design/{gpu-slm-handoff,gpu-weights-pool,gpu-policy-models}.md` | Historical-design banner naming ADR 0018 and the current replacement |
| `docs/design/slm-integration.md` | GPU rows (cold channel; kexec bridge removed), `slm gpu`, `slm launch` refusal reason, Path A marked history |
| `docs/eviction.md` | Pipeline built by `ga10b_cold_pipelines.c`; 2026-10-29/30 hardware paragraphs labelled kexec-path measurements |
| `docs/jetson-cbb-report.md` | Status note; EL2 entry via UEFI; XHCI row; BPMP row removed and "BPMP is reachable" correction; GPU/networking/USB feature rows; inherit section as history |
| `docs/jetson-tcu.md` | SPE keeps running after the UEFI hand-off; old hypothesis and U-Boot idea marked superseded |
| `docs/perf/context-switch.md` | Rule asks for Jetson UEFI-direct; note that the existing Jetson rows are kexec measurements |
| `docs/work-stealing-bench.md` | Jetson section measured on the kexec boot |
| `docs/jetson-camera-imx219-driver-notes.md` | "As built" part describes the UEFI-direct boot; kexec branches marked removed |
| `docs/jetson-pcie-investigation.md`, `docs/jetson-camera-rtcpu-ivc-driver-notes.md`, `docs/jetson-camera-imx219-plan.md`, `docs/jetson-camera-vi-driver-notes.md`, `docs/jetson-camera-tegra-gpio-notes.md`, `docs/jetson-camera-nvcsi-driver-notes.md`, `docs/testing/jetson-ws-reliability-2026-04-15.md`, `docs/plans/slm-integration-plan.md`, `docs/plans/jetson-preemption-restoration-plan.md` | History banner after the H1 (investigation records and plans; body kept) |
| `docs/troubleshooting.md` | Jetson entries for UEFI-direct (F1) |
| `docs/performance.md`, `docs/tutorials/performance.md` | April 2026 snapshot dated as kexec boot; Jetson rows marked pending (O1) |
| `docs/tutorials/slm-component.md`, `docs/fact-sheets/preemption.md`, `Makefile` (comment at :91), `host-tools/gguf-inspect/README.md`, `runtime/src/slm/{kv_cache,tokenizer,decoder,sampler,session,forward}.rs`, `runtime/src/inference/gpu_slm.rs` | Links repointed to the archived plans / gpu-slm-handoff (comments only) |
| `docs/archive/plans/{slm-integration-plan,jetson-preemption-restoration-plan,gpu-slm-handoff}.md`, `docs/archive/test-runs/jetson-ws-reliability-2026-04-15{.md,/runs.txt}` | Moved (round 2), archive note, relative links fixed |
| `docs/archive/structural/sunset-3/P5/touched.md` | This file |

## P6 (g) results (round 5)

Branch `kexec-sunset/p5-docs-r4`, from `origin/kexec-sunset/phase-3` at
`a26cb4e2`. Source: `docs/archive/structural/sunset-3/P6/tables.md` cells (g)
and (b). Every P6 (g) marker in the live docs is replaced (no marker is left
outside `docs/archive/`). Each measured figure states 2026-12-04, jetson-nano-2, UEFI-direct, image I-jetson-prod cae637f7 (sha 6ccbc328), CPU NDIV 135 (1728 MHz), emc 3199 MHz, gpc0clk 1020 MHz, and
the command. Old kexec figures are kept as dated history where the doc
compares against them (ledger, profile PMU columns, infer-stress, sched
rows, Linux comparison footnote).

| Doc:line (before round 5) | Row | Result |
|---|---|---|
| `benchmarks.md:16` | — | clock 1728 MHz (NDIV 135); "Jetson re-baseline (2026-12-04)" paragraph with board, image, clocks, evidence path |
| `benchmarks.md:163` | g01 | 8,914 KB / text 8,753 KB / data 146 KB / bss 41.5 MB (bytes given below the table; not comparable with the older platform rows) |
| `benchmarks.md:176` | g02 | 77 ns (`bench context` × 6, mean of run means) |
| `benchmarks.md:177` | g03 | 90 ns (`bench ipc` × 3, median) |
| `benchmarks.md:178-179` | g04 | write 45.2 GB/s, read 88.6 GB/s (`bench shared` × 3, median) |
| `benchmarks.md:180` | g05 | 1.3 µs (`bench irq` × 3, median avg 1,308 ns) |
| `benchmarks.md:181`, `:603` | g06 | 2.058 ms (`model bench mnist 200` × 3, mean); slower than the kexec-era 0.746 ms, cause not investigated (`future-work.md`) |
| `benchmarks.md:182`, `:905` | g01 | 8,914 KB; Linux ratio now 4.6x |
| `benchmarks.md:396-401` | g08 | heuristic 81.2 % / 4795 / 7972 / 0.250 / 1324; ai_mlp 81.2 % / 6051 / 9334 / 0.250 / 1962; ai_ppo 93.7 % / 6724 / 10728 / 0.250 / 1806; ai_xgb 87.5 % / 6420 / 10914 / 0.250 / 1678; `real` rows empty (no real-weights build); kexec rows kept as history (2026-05-16) |
| `benchmarks.md:756` block | g07 | new table, latency columns only (PMU columns not recorded): Conv 941, Relu 16, MatMul 13, MaxPool 10, Add 3, Reshape 0 µs; total 1,974 µs; kexec PMU table kept as history for the Interpretation |
| `benchmarks.md:841` block | g09 | new nano-2 table (req/s, avg, dispatched/full/timeout/singleton; min/max not recorded); kexec nano-1 table kept as history; Interpretation updated (≈ 2.0 ms, ≈ 480-500 req/s; 3 batches formed) |
| `benchmarks.md:902` | g02 | 0.077 µs, 177x |
| `benchmarks.md:903` | g03 | 90 ns, 263x |
| `benchmarks.md:904` | g10 / (b) | 38.4 s power-on to `slmos>` (median of 20, firmware included); banner to prompt not measured; ratio "not comparable" |
| `benchmarks.md:906` | g06 | 2.058 ms, 17.6x slower than ONNX RT |
| `cross-platform-inference-bench.md:55` | — | 1728 MHz, captured 2026-12-04 |
| `cross-platform-inference-bench.md:70-72` | g11 | FP32 50 iters 1.022 ms 4.101 GFLOPS (`bench matmul 50`); FP16 16.756 ms 0.250 GFLOPS; INT8 2.516 ms 1.666 GOPS (`bench quant 50`) |
| `cross-platform-inference-bench.md:99` (the Conv2D row; round 2 to 4 called it the energy row, wrongly) | g12 | 200 iters, 0.632 ms, 0.714 GFLOPS (peak 0.738); the doc notes the shell prints the unit as `MFLOPS`; the QEMU row's unit corrected to GFLOPS with the same note; shell not changed |
| `perf/context-switch.md:12, 42` | g02 | UEFI-direct baseline 77.0 ns (6 runs 81/79/74/74/76/78, spread 74-81), running total 77.0 (0); kexec baseline 88.0 and total 99.0 kept as history |
| `performance.md:17` | g02 | 77 ns |
| `performance.md:18, 33, 47` | g22 | not re-measured: "measured on the former Jetson kexec boot (April 2026), not re-measured on UEFI-direct" |
| `performance.md:32` | g05 | 1,024 / 1,308 / 4,672 ns, jitter 3 µs |
| `performance.md:46` | g03 | 90 ns (~45 ns per op) |
| `performance.md:58` | g18 | 5,982 MB (`Free pages: 1531392 (6125568 KB)`) |
| `performance.md:72-75` | g19 | alloc 64 / sync_for_gpu 64 / sync_for_cpu 512 / free 480 ns (medians of 3), integrity PASS 3/3; April figures in parentheses |
| `performance.md:82` | g20 | PASS (`CPU 2 (isolated): PASS — no tasks dispatched`) |
| `performance.md:88` | g21 | 3/3 runs 5/5 COMPLETED; every task reported `ran on CPU 1` (placement report noted as unchecked) |
| `tutorials/performance.md:90` | g02 | ~77 ns |
| `work-stealing-bench.md:102-103` | g13 | not re-measured: "measured on the former Jetson kexec boot (2026-04-14), not re-measured on UEFI-direct" (needs a `WORK_STEALING=OFF` build) |
| `eviction.md:692` block | g14 | not re-measured: "measured on the former Jetson kexec boot (2026-10-30), not re-measured on UEFI-direct" |
| `eviction.md:727` block | g15 | not re-measured, same label; the per-op split was removed in #1252 (already stated in the block) |
| `fact-sheets/gpu-inference.md:28` | g16 | sched 0.154 ms per GPU-served pass (avg 154, min 143, max 191 µs over 77; first 556 µs); eviction per decision not re-measured (2026-10-30 kexec figure 0.25 ms, labelled) |
| `ssh.md:169` | g17 | Jetson: host key regenerated on every boot (`/mnt/files` RAM-backed; fingerprints differed across `reboot`); Pi 5 persists |
| `future-work.md:53` | g06 | item now records the measured 2.058 ms and the uninvestigated slowdown |

## Grep at head

`grep -rniE 'kexec|slmos-kexec|helper channel|inherit' docs CLAUDE.md kernel/CLAUDE.md runtime/CLAUDE.md kernel/src/help.c --exclude-dir=archive`


Key:

- **X** (130 hits): x86 harness: the x86-64 kexec loader stays as a lab-only GPU research harness (ADR 0018, #185)
- **G** (37 hits): generic use (priority inheritance, inherited firmware/link state, the ~/slmos-ref kexec/ folder), not the Jetson kexec path
- **H** (400 hits): history of the removed Jetson kexec path, labelled in place ("removed in ADR 0018", "kexec boot", a dated measurement or a section titled as history)
- **E** (58 hits): evidence record (raw captures, measurement notes); not edited
- **A** (99 hits): docs/adr/ is P1's (ADR 0010 superseded by ADR 0018, other ADRs record history)
- **R** (5 hits): the D5 refusal: a kexec from Linux is named as an example of an unsupported entry
- **P3** (0 hits): testing.md known-failures table and the :219-220 sentence, owned by P3 (D6.1; :219-220 restored to the base text by orchestrator ruling)

| Hit | Text | Why it stays |
|---|---|---|
| `docs/uart-hardware.md:238` | speculative MMIO reads can return stale values (first seen after a kexec | H |
| `docs/lab-operations.md:79` | **Board-side kexec leftovers.** The kexec path was removed from the tree | H |
| `docs/lab-operations.md:82` | to their recorded state): '/usr/local/bin/slmos-kexec*', the | H |
| `docs/lab-operations.md:83` | 'slmos-autokexec' systemd units (enabled), the extlinux entry | H |
| `docs/lab-operations.md:84` | "Linux -> auto-kexec SLM-OS" (and "SLM-OS" on 'jetson-nano-2'), | H |
| `docs/lab-operations.md:101` | \| microSD \| 64 GB, 15-partition JetPack layout, 'root=/dev/mmcblk0p1'. extlinux default: 'primary kernel' (other entries: kexec leftovers, above) \| | H |
| `docs/lab-operations.md:118` | \| microSD \| 238 GB, 15-partition JetPack layout, 'root=/dev/mmcblk0p1'. extlinux default: 'primary kernel' (other entries: kexec leftovers, above... | H |
| `docs/getting-started.md:67` | 'tegra-l4t/', 'linux/', 'rpi/', 'circle/', 'uboot/', 'kexec/', | G |
| `docs/getting-started.md:208` | - Priority inheritance mutexes | G |
| `docs/performance.md:9` | 1-core rows were measured on the former Jetson kexec boot (April 2026), not re-measured on UEFI-direct. | H |
| `docs/performance.md:20` | \| **Jetson Orin Nano** \| Cortex-A78AE @ EL2 \| 1 \| 471 ns (measured on the former Jetson kexec boot (April 2026), not re-measured on UEFI-direct... | H |
| `docs/performance.md:35` | \| **Jetson Orin Nano** (measured on the former Jetson kexec boot (April 2026), not re-measured on UEFI-direct) \| 1 \| 416 ns \| 595 ns \| 2,432 n... | H |
| `docs/performance.md:38` | The Jetson's average tick deviation is 1.3 µs on UEFI-direct (2026-12-04; 390 ns on the former kexec boot in April 2026), with 3 µs jitter. | H |
| `docs/performance.md:49` | \| **Jetson Orin Nano** (measured on the former Jetson kexec boot (April 2026), not re-measured on UEFI-direct) \| 1 \| 622 ns \| ~311 ns \| | H |
| `docs/performance.md:60` | \| **Jetson Orin Nano** \| 8 GB \| ~6.7 GB (3 regions, OP-TEE carveout skipped) \| 5,982 MB (2026-12-04 boot line 'Free pages: 1531392 (6125568 KB)... | H |
| `docs/performance.md:70` | Measures GPU buffer allocation, cache maintenance (DC CVAC/IVAC), and deallocation on a 4KB buffer (1024 uint32 values). Uses unified memory (CPU a... | H |
| `docs/performance.md:84` | 'bench isolate': CPU 2 isolated from GIC SPI routing, 8 tasks dispatched across remaining 5 CPUs. 0 tasks reached isolated CPU. **PASS** on 2026-12... | H |
| `docs/performance.md:90` | 'bench smp': dispatches tasks to CPUs 1-5, verifies each completes on the correct CPU. 3 consecutive runs, all 5/5 CPUs COMPLETED on 2026-12-04 (UE... | H |
| `docs/performance.md:109` | ### Jetson Orin Nano (Single-Core, April 2026, kexec boot; history) | H |
| `docs/jetson-cbb-report.md:14` | > reached Jetson through a kexec from Linux. Jetson now boots UEFI-direct | H |
| `docs/jetson-cbb-report.md:19` | > Statements about kexec, Linux helpers and inherited state below are | H |
| `docs/jetson-cbb-report.md:150` | a kexec from Linux, whose 'HVC_SOFT_RESTART' preserves EL2; that path | H |
| `docs/jetson-cbb-report.md:175` | \| Tegra XHCI host \| '0x03610000' \| ✅ Reachable once XUSB is powered \| Used by the Jetson USB CDC-ECM path (#266): SLM-OS powers XUSB through BP... | H |
| `docs/jetson-cbb-report.md:194` | the kexec teardown. The original text, kept as history: | H |
| `docs/jetson-cbb-report.md:197` | > Power Management Processor after kexec. Practical effects: | H |
| `docs/jetson-cbb-report.md:200` | GPU clock, etc.) — must inherit whatever Linux left enabled. | H |
| `docs/jetson-cbb-report.md:206` | up before kexec*, and any feature that needs dynamic clock or power | H |
| `docs/jetson-cbb-report.md:220` | \| **GPU inference** \| 🟢 Cold bring-up and SLM-OS's own channel on every boot (#1088); first shown post-kexec on a Linux-created channel (2026-04-... | H |
| `docs/jetson-cbb-report.md:224` | \| **USB** \| 🟢 Shipped for the validated Jetson USB networking path; broader follow-on work open (#384, #385, #386, #387) \| USB is not CBB-blocke... | H |
| `docs/jetson-cbb-report.md:242` | loaded and healthy (ga10b_bringup inherit path, PR #256). | H |
| `docs/jetson-cbb-report.md:266` | - **The doorbell isn't at '0x800000'.** GA10B inherits the TU104 | H |
| `docs/jetson-cbb-report.md:291` | AMPERE_COMPUTE_B subch 1 fix from NVK, the helper's pre-kexec | H |
| `docs/jetson-cbb-report.md:299` | ### Why the inherit approach was used (history) | H |
| `docs/jetson-cbb-report.md:301` | The inherit path (PR #256) was the pattern for Jetson until the cold | H |
| `docs/jetson-cbb-report.md:309` | in DRAM (wire v2). After kexec, SLM-OS writes GP_PUT in DRAM and | H |
| `docs/jetson-cbb-report.md:363` | kexec'd code" — it boots directly and gets whatever CBB permissions | H |
| `docs/jetson-cbb-report.md:368` | - Direct UEFI boot, eliminates the Linux-kexec indirection. | H |
| `docs/jetson-cbb-report.md:390` | permissions are inherited by the guest. | H |
| `docs/jetson-cbb-report.md:477` | NVIDIA's position is that kexec / bare-metal-on-Jetson is | H |
| `docs/jetson-cbb-report.md:513` | including the April 17 channel-inherit work. | H |
| `docs/jetson-cbb-report.md:521` | - [kexec on the Jetson not working (CBB errors)](https://forums.developer.nvidia.com/t/kexec-on-the-jetson-not-working-cbb-errors/275207) | H |
| `docs/testing.md:353` | ('cmdline.txt'), but the Jetson boot paths of the time (kexec, removed | H |
| `docs/testing.md:355` | the board (the installed kexec helper and the ESP boot entry), which run | H |
| `docs/testing.md:587` | #### Unit Tests: Inherited Priority (#1103) | G |
| `docs/testing.md:591` | \| test_inherited_priority_is_floor_on_recompute \| 'pi_priority' is a floor on every recompute; a deadline boost above it still wins \| | G |
| `docs/testing.md:595` | \| test_ai_priority_action_skipped_while_inheriting \| An AI decision on a borrowed priority sets no level and traces log the task's own priority, ... | G |
| `docs/testing.md:698` | Validates the priority-inheriting mutex implementation. Tests run via Unity framework. | G |
| `docs/testing.md:880` | \| test_coalesce_with_lone_free_pages \| The first proof with eight free single pages on the order-0 list (the state the former Jetson kexec boot l... | H |
| `docs/testing.md:888` | merge with. A Jetson kexec boot (removed in ADR 0018) had about a hundred | H |
| `docs/testing.md:890` | inherited GPU state); QEMU has none and Pi 5 one. That is why both proofs | H |
| `docs/testing.md:891` | failed on every Jetson kexec suite boot (two of the #1109 known failures) | H |
| `docs/pi5-baremetal-status.md:61` | \| Priority Inheritance Mutex \| 7 \| 0 \| 0 \| 7 \| | G |
| `docs/jetson-boot.md:90` | kexec from Linux, prints the boot banner (so the build sha is on the | H |
| `docs/jetson-boot.md:229` | The image was not started through the EFI stub (for example a kexec from | R |
| `docs/jetson-boot.md:273` | - 'docs/archive/setup/jetson-kexec.md' — the kexec-from-Linux path used until ADR 0018 (history) | H |
| `docs/jetson-pcie-investigation.md:17` | kexec boot existed, -21 refused the RJ45 there, because Linux had torn | H |
| `docs/jetson-pcie-investigation.md:20` | **What the cause was.** The April 2026 attempts (kexec path) stalled at | H |
| `docs/jetson-pcie-investigation.md:39` | clock gating during kexec, then an endpoint firmware wedge) were each | H |
| `docs/jetson-pcie-investigation.md:101` | and the -21 refusal measured on the kexec boot that ADR 0018 removed). | H |
| `docs/jetson-pcie-investigation.md:200` | before ADR 0018, on kexec boots: 3 of 3 refused cleanly (C4, | H |
| `docs/jetson-pcie-investigation.md:201` | 'docs/evidence/nic-25/slmos/c4/raw/kexec_refusal.txt'). | H |
| `docs/jetson-pcie-investigation.md:278` | ## History: the kexec-path investigation (April 2026) | H |
| `docs/jetson-pcie-investigation.md:280` | Everything below describes the kexec path in April 2026: Linux booted, | H |
| `docs/jetson-pcie-investigation.md:281` | then the Linux kexec helper (removed in #1252) into SLM-OS, which tried to use the root complex | H |
| `docs/jetson-pcie-investigation.md:287` | - "BPMP clock gating during kexec" (17-25 April): correct as an | H |
| `docs/jetson-pcie-investigation.md:288` | observation (C8 is torn down by the time SLM-OS runs after kexec), and | H |
| `docs/jetson-pcie-investigation.md:289` | the reason SLM-OS refuses the RJ45 on kexec boots. | H |
| `docs/jetson-pcie-investigation.md:297` | gating during kexec**, not the CBB firewall: Linux's 'pex2_c8_core' | H |
| `docs/jetson-pcie-investigation.md:299` | what SLM-OS saw post-kexec. User-space mitigations (refcount bumps, | H |
| `docs/jetson-pcie-investigation.md:300` | runtime-PM override, 'mrq_rate_locked') did not survive the kexec | H |
| `docs/jetson-pcie-investigation.md:340` | NULL, 'device_shutdown()' during kexec is a no-op for this driver. | H |
| `docs/jetson-pcie-investigation.md:341` | The RC hardware state therefore **survives** the kexec transition. | H |
| `docs/jetson-pcie-investigation.md:343` | #### 3. From SLM-OS at EL2 post-kexec, every PCIe MMIO read returns 0xFFFFFFFF | H |
| `docs/jetson-pcie-investigation.md:358` | Since (2) shows the RC state is preserved through kexec, and (1) | H |
| `docs/jetson-pcie-investigation.md:359` | shows the RC is alive in the moment before kexec, and (3) shows the | H |
| `docs/jetson-pcie-investigation.md:367` | - **The kexec helper's '.shutdown'-skip hack** — the shutdown doesn't | H |
| `docs/jetson-pcie-investigation.md:423` | SLM-OS at EL2 post-kexec (same MMIO addresses): | H |
| `docs/jetson-pcie-investigation.md:441` | a kexec-based workflow. | H |
| `docs/jetson-pcie-investigation.md:456` | '0xffffffff'. The same symptom SLM-OS sees post-kexec. | H |
| `docs/jetson-pcie-investigation.md:462` | 3. **Pre-kexec clock ref bump does NOT survive.** Tested: | H |
| `docs/jetson-pcie-investigation.md:466` | - 'kexec -e' | H |
| `docs/jetson-pcie-investigation.md:467` | - SLM-OS post-kexec still reads APPL = '0xffffffff' | H |
| `docs/jetson-pcie-investigation.md:469` | Something in the kexec shutdown path (BPMP firmware or TF-A SMC | H |
| `docs/jetson-pcie-investigation.md:484` | Post-kexec, SLM-OS's 'rtldiag' still shows APPL = '0xffffffff', | H |
| `docs/jetson-pcie-investigation.md:494` | what gates the clock during the kexec transition. No Linux-side | H |
| `docs/jetson-pcie-investigation.md:528` | caps it there. Nothing in the kexec path needs to "retrain to Gen1" | H |
| `docs/jetson-pcie-investigation.md:543` | 5. Kexec SLM-OS with the Linux kexec helper (removed in #1252). | H |
| `docs/jetson-pcie-investigation.md:546` | post-kexec symptom. | H |
| `docs/jetson-pcie-investigation.md:549` | pre-kexec does not change anything about the post-kexec MMIO | H |
| `docs/jetson-pcie-investigation.md:567` | Inherited from #190 ('kernel/drivers/bpmp.c', 455 LOC, deleted in | H |
| `docs/jetson-pcie-investigation.md:577` | (which on some kexec boots escalated to a TF-A RAS Uncorrectable | H |
| `docs/jetson-pcie-investigation.md:592` | 'linux-tegra-ivc.c' was not implemented. A post-kexec BPMP keeps | H |
| `docs/jetson-pcie-investigation.md:594` | hot kexec; 11729 on a cold boot) and will silently discard frames | H |
| `docs/jetson-pcie-investigation.md:604` | SLM-OS boot log on jetson-nano-1 (after the kexec from Linux, | H |
| `docs/jetson-pcie-investigation.md:763` | pre-kexec, then restoring. | H |
| `docs/jetson-pcie-investigation.md:809` | Separately, tested a **Linux pre-kexec unbind** to force a true | H |
| `docs/jetson-pcie-investigation.md:813` | # On jetson-nano-1 Linux, before kexec: | H |
| `docs/jetson-pcie-investigation.md:817` | # kexec SLM-OS (Linux kexec helper, removed in #1252) | H |
| `docs/jetson-pcie-investigation.md:829` | state by Linux kexec" as the cause. The endpoint gets a true VDD | H |
| `docs/jetson-pcie-investigation.md:893` | - **Crash-kernel path ('kexec -p' + sysrq-c)** — skips | H |
| `docs/shell.md:152` | \| 'cpu ndiv <9-135>' \| Jetson only, diagnostic (#1204). Writes the same NDIV to every core's CPU clock request register (MHz = 12.8 x NDIV: 105 =... | H |
| `docs/shell.md:836` | 'model load', etc.) serialize on a priority-inheriting mutex so two | G |
| `docs/shell.md:956` | serialized with a priority-inheriting mutex so TCP clients can't race | G |
| `docs/gpu.md:10` | complete. Until ADR 0018 the channel was inherited from Linux through a | H |
| `docs/gpu.md:11` | kexec hand-off; the April 2026 notes below were written on that path. | H |
| `docs/gpu.md:15` | > after a kexec from Linux, now on the cold channel). The dispatch architecture uses 'REPORT_SEMAPHORE_EXECUTE' (Volta+ | H |
| `docs/ipc.md:352` | 2. **No priority inheritance for IPC** — Blocking on IPC can cause priority inversion. (Note: Priority-inheriting mutexes exist separately.) | G |
| `docs/platform-abstraction.md:229` | managed RAM (kexec-tools, on the Jetson kexec path removed in ADR 0018, | H |
| `docs/security.md:64` | firmware's DTB has none; kexec-tools wrote 8 B on the Jetson kexec | H |
| `docs/ssh.md:174` | after). The persistence seen on Jetson earlier was on the former kexec boot. | H |
| `docs/building.md:260` | 'make check-braces' configures, the x86-64 kexec and bzImage variants, and | X |
| `docs/building.md:466` | Each kernel variant ('build/kernel', 'kernel-kexec', 'kernel-bzimage', | X |
| `docs/building.md:713` | entry, such as a kexec from Linux or an extlinux entry, halts at | R |
| `docs/demo.md:204` | instance inherits the '/sensors/data' subscription without any messages being | G |
| `docs/demo.md:278` | The demo was blocked on Jetson by a RAS Uncorrectable Error after kexec from | H |
| `docs/demo.md:280` | a property of the kexec path, which ADR 0018 removed; a UEFI-direct boot | H |
| `docs/networking.md:862` | \| Guards, carrier contract, cable-absent boot \| ✅ (C4; the kexec refusal, -21, was also measured 3/3 before ADR 0018 removed the kexec boot) \| | H |
| `docs/networking.md:1113` | Before the fix the gap looked like a kexec/UEFI parity gap because | H |
| `docs/networking.md:1114` | UEFI runs CPU 0 at 1728 MHz and kexec at 1344 MHz: a faster pass more | H |
| `docs/networking.md:1308` | all succeed. (It first shipped on the kexec path, with Linux handing the | H |
| `docs/networking.md:1378` | \| SMMU blocker \| ✅ \| PR #303 — a Linux kernel module (removed in #1252) suppressed arm-smmu's '.shutdown' callback and installed an identity IOM... | H |
| `docs/networking.md:1382` | \| Post-kexec retained hub handoff (history, removed in ADR 0018) \| ✅ then \| On 'jetson-nano-2', the Linux helper deauthorized the USB2 root hub ... | H |
| `docs/future-work.md:53` | - **Jetson MNIST slower than expected** — Jetson's post-#56 MNIST latency was measured on 2026-12-04 (UEFI-direct, jetson-nano-2, CPU 1728 MHz): 2.... | H |
| `docs/future-work.md:209` | since ADR 0018), and first worked after kexec on channels Linux's nvgpu | H |
| `docs/future-work.md:215` | 3. pi_mutex sleep queue — replaces single-CPU contended livelock on the priority-inheritance path | G |
| `docs/pi5-pcie1-registers.md:84` | **SLM-OS inherits a trained link** — VideoCore firmware performs reset, | G |
| `docs/pi5-pcie1-registers.md:86` | fine; writing to it is not part of the inherited model. | G |
| `docs/pi5-pcie1-registers.md:167` | overwriting them would break the inherited state. | G |
| `docs/eviction.md:596` | the kexec path, PR-5, #968, removed in ADR 0018) through the 'slm_gpu_run_eviction_batch' FFI (#1020), and | H |
| `docs/eviction.md:692` | **Batched dispatch on hardware (#1020, 2026-10-30; measured on the former Jetson kexec boot (2026-10-30), not re-measured on UEFI-direct).** One | H |
| `docs/eviction.md:725` | **GPU dispatch latency (#965, 2026-10-30; measured on the former Jetson kexec boot (2026-10-30), not re-measured on UEFI-direct).** 'eviction stats... | H |
| `docs/eviction.md:762` | breakdown (#1037) showed inherit 39 ms and channel 42 ms, almost all | H |
| `docs/eviction.md:767` | of a rescan, the first dispatch is 4.1 ms: inherit 2.1 ms, channel | H |
| `docs/eviction.md:775` | **Hardware status (kexec path, history: removed in ADR 0018).** On 2026-10-29, jetson-nano-2 ran 10 power-cycled | H |
| `docs/eviction.md:777` | producer on Linux, ran the Linux kexec helper (both removed in #1252), turned on | H |
| `docs/eviction.md:780` | every boot (\|gpu − cpu\| = 6e-8). After kexec: | H |
| `docs/eviction.md:785` | \| Handoff found and channel inherited, dispatch failed with the #844 'ctxsw_mb6=0x00' "no side effect" class \| 6 \| | H |
| `docs/eviction.md:786` | \| Handoff found and channel inherited, dispatch failed with FECS_ERROR_PENDING ('mb6=0x15' / '0x21') \| 2 \| | H |
| `docs/eviction.md:787` | \| Handoff not found after kexec \| 1 \| | H |
| `docs/eviction.md:789` | That is 1/10 end-to-end, and 1/9 given a successful inherit, well | H |
| `docs/eviction.md:790` | below the roughly 65% per-boot rate #844 records for channel inherit. | H |
| `docs/eviction.md:792` | A second 10-boot run the same day changed one variable: the kexec helper's | H |
| `docs/eviction.md:794` | preserved across kexec (the default also starts the MNIST and | H |
| `docs/eviction.md:799` | At the time this was read as multiple preserved channels at kexec | H |
| `docs/eviction.md:807` | not the inherited channel's GMMU page tables, nor the shaders, cbufs | H |
| `docs/eviction.md:823` | The fix enumerates each inherited channel's whole VM from its inst | H |
| `docs/eviction.md:831` | The kexec helper then no longer needed '--no-helper' for GPU eviction | H |
| `docs/eviction.md:842` | kind=EVICTION_QNET handoff and inherited the channel, but the compute | H |
| `docs/eviction.md:846` | #969 (post-kexec channel-inherit infrastructure) landed. A fix depends on | H |
| `docs/eviction.md:848` | [#844](https://github.com/SLM-OS/SLM-Operating-System/issues/844). Post-kexec | H |
| `docs/eviction.md:849` | channel inherit succeeded on about 65% of boots on either board before | H |
| `docs/eviction.md:948` | under the allocator 'LOCK'. Its cross-CPU visibility inherits from | H |
| `docs/architecture.md:58` | \| 'X86_64' \| generic x86-64, '-mno-sse' in kernel C \| long mode \| LAPIC timer \| OFF \| 'kernel-x86_64.ld' (and kexec variants) \| | X |
| `docs/architecture.md:91` | \| X86_64 \| kexec, Multiboot2 ('make kernel-kexec'), lab-only GPU research harness \| as above \| linked at '0x20000000' ('kernel-x86_64-kexec.ld'... | X |
| `docs/architecture.md:92` | \| X86_64 \| kexec, bzImage wrapper ('make kernel-bzimage'), lab-only GPU research harness \| 'bzimage_entry.S' \| linked at '0x20000000' ('kernel-... | X |
| `docs/architecture.md:111` | keeps the check there). The kexec-from-Linux path that ADR 0010 kept | H |
| `docs/architecture.md:114` | **x86-64 kexec.** The kexec variants exist so that SLM-OS inherits GPU | X |
| `docs/architecture.md:115` | state from a Linux boot: after a Linux-to-SLM-OS kexec, SEC2 is | X |
| `docs/architecture.md:200` | - **Priority inheritance:** 'kernel/ipc/pi_mutex.c'. | G |
| `docs/architecture.md:478` | scripts/           deploy (Jetson UEFI, x86-64 kexec harness), checks run by make test, Lua demos, CUDA kernel sources | X |
| `docs/architecture.md:521` | - **Retire kexec.** Done on Jetson: UEFI-direct is its only boot path | H |
| `docs/architecture.md:523` | the two kexec loader variants stay as a lab-only GPU research harness | X |
| `docs/scheduler.md:247` | /* Never below a priority inherited through a pi_mutex (#1103). */ | G |
| `docs/scheduler.md:528` | Priority inversion occurs when a high-priority task waits on a lock held by a low-priority task, effectively running at the lower priority. SLM-OS ... | G |
| `docs/scheduler.md:552` | ### Priority Inheritance Behavior | G |
| `docs/scheduler.md:598` | inherited priority if this was the last PI mutex it held, picks the | G |
| `docs/scheduler.md:613` | priority it inherited until it releases the last one. It can stay boosted | G |
| `docs/scheduler.md:615` | - **One level of inheritance:** a boosted holder that blocks on a second | G |
| `docs/scheduler.md:993` | - **Per-CPU**: 'running_ticks' / 'total_ticks' in 'cpu_runqueue' (incremented in 'scheduler_tick()'). 'scheduler_init' zeroes each run queue whole ... | H |
| `docs/scheduler.md:1201` | a prelude or lock wait over 1 ms in 1.3% of iterations on kexec and 4.5% | H |
| `docs/scheduler.md:1206` | 'A-kexec-r3w-*' and 'A-uefi-r3w-*', 'A-r3w-summary.txt' and | H |
| `docs/scheduler.md:1214` | the two lock arrays alone are enough rests on two kexec boots of an | H |
| `docs/scheduler.md:1289` | Jetson UEFI-direct, 1 of 3 on Pi 5, 0 of 1 on Jetson kexec), and the | H |
| `docs/scheduler.md:1295` | 0.85 against 0.64 to 0.76, kexec 0.77 against 0.65). The raw steal | H |
| `docs/jetson-tcu.md:11` | > (it was first shown to survive a kexec from Linux, the boot path removed in ADR 0018). | H |
| `docs/jetson-tcu.md:163` | (Original April 2026 hypothesis, later disproved: SPE keeps running.) When 'kexec' executes, Linux shutdown likely stops or resets SPE firmware, le... | H |
| `docs/jetson-tcu.md:240` | ### 2. Boot via U-Boot Instead of kexec | H |
| `docs/jetson-tcu.md:242` | U-Boot may preserve SPE state better than kexec. Worth investigating if TCU is needed. (Superseded: TCU works, and Jetson now boots UEFI-direct onl... | H |
| `docs/work-stealing-bench.md:98` | Both rows were measured on the former Jetson kexec boot (2026-04-14), not re-measured on UEFI-direct (the Jetson boot path until ADR 0018). The kex... | H |
| `docs/net-dma-coherence.md:201` | 2. On Jetson, the kexec path (Linux → SLM-OS) could leave stale SMMU | H |
| `docs/jetson-camera-nvcsi-driver-notes.md:6` | written for the kexec boot are marked so. | H |
| `docs/jetson-camera-nvcsi-driver-notes.md:448` | - **Whether RTCPU firmware is already loaded post-kexec (kexec boot; | H |
| `docs/jetson-camera-nvcsi-driver-notes.md:452` | during Linux boot. If SLM-OS pursues Option B, it inherits a | H |
| `docs/jetson-camera-nvcsi-driver-notes.md:453` | running RTCPU only when kexec preserves it; otherwise SLM-OS | H |
| `docs/x86-64-gpu-inference-status.md:27` | (PR #289, 2026-04-18).** Linux→SLM-OS kexec inheritance brings | X |
| `docs/x86-64-gpu-inference-status.md:48` | for any non-kexec boot path. Tracked as **issue #185**. | X |
| `docs/x86-64-gpu-inference-status.md:153` | Post-kexec LAPIC / CPUID calibration regression tests — verify the | X |
| `docs/x86-64-gpu-inference-status.md:169` | ### 1.6 Build-infrastructure test coverage (kexec scaffolding) | X |
| `docs/x86-64-gpu-inference-status.md:172` | required. Invoked via 'make kexec-verify PLATFORM=X86_64'. | X |
| `docs/x86-64-gpu-inference-status.md:173` | Backing script: 'scripts/tests/verify-kexec-build.sh'. | X |
| `docs/x86-64-gpu-inference-status.md:175` | Validates all three x86-64 build variants (bare-metal, kexec, | X |
| `docs/x86-64-gpu-inference-status.md:181` | \| 'kexec' (6 checks) \| Same 6 checks but for the 0x20000000 link address \| | X |
| `docs/x86-64-gpu-inference-status.md:183` | \| 'bzImage wrapper file' (8 checks) \| Setup header fields kexec-tools' bzImage64 loader validates: 'setup_sects' at 0x1F1, 'boot_flag' 0xAA55, 'H... | X |
| `docs/x86-64-gpu-inference-status.md:184` | \| Helper scripts (4 checks) \| 'bash -n' parse + 'shellcheck -S warning' clean for 'scripts/x86-kexec-slmos.sh' and 'x86-kexec-deploy.sh' \| | X |
| `docs/x86-64-gpu-inference-status.md:527` | ### 4.2.k Option B-kexec — **Linux→SLM-OS kexec handoff** (NEW 2026-04-17) | X |
| `docs/x86-64-gpu-inference-status.md:532` | 'docs/testing/x86-gpu-sec2-unlock-trace-2026-04-17.md'), then kexec into | X |
| `docs/x86-64-gpu-inference-status.md:541` | remains first-class. kexec is a second route specifically for the | X |
| `docs/x86-64-gpu-inference-status.md:547` | - 'scripts/x86-kexec-slmos.sh' — runs on test-pc; preflights nouveau | X |
| `docs/x86-64-gpu-inference-status.md:548` | + SEC2 state + GPU runtime-PM, then 'kexec -l --type=multiboot2-x86' | X |
| `docs/x86-64-gpu-inference-status.md:549` | and 'kexec -e'. kexec-tools ≥ 2.0.28 is on Ubuntu 24.04 and supports | X |
| `docs/x86-64-gpu-inference-status.md:553` | - 'scripts/x86-kexec-deploy.sh' — runs on the dev host; scp's | X |
| `docs/x86-64-gpu-inference-status.md:555` | - 'make kexec-deploy PLATFORM=X86_64' — build + deploy + exec. Set | X |
| `docs/x86-64-gpu-inference-status.md:556` | 'KEXEC_NO_EXEC=1' to stage only. Set 'KEXEC_HOST=user@ip' to | X |
| `docs/x86-64-gpu-inference-status.md:560` | - kexec-tools installed with multiboot2-x86 support | X |
| `docs/x86-64-gpu-inference-status.md:564` | clobbering SEC2 across the kexec | X |
| `docs/x86-64-gpu-inference-status.md:566` | firing kexec | X |
| `docs/x86-64-gpu-inference-status.md:579` | kexec-tools' default 'kexec_file_load' / auto-detect syscall | X |
| `docs/x86-64-gpu-inference-status.md:580` | refusing the image. The older 'kexec_load' syscall ('-c' flag) | X |
| `docs/x86-64-gpu-inference-status.md:581` | accepts it cleanly: 'kexec -c --load --type=multiboot2-x86 | X |
| `docs/x86-64-gpu-inference-status.md:583` | '/sys/kernel/kexec_loaded=1'. Fix committed in | X |
| `docs/x86-64-gpu-inference-status.md:584` | 'scripts/x86-kexec-slmos.sh'. Also fixed a 'set -o pipefail' + | X |
| `docs/x86-64-gpu-inference-status.md:588` | 2. ❌ **New blocker — silent handoff.** 'kexec -c --exec' fires | X |
| `docs/x86-64-gpu-inference-status.md:595` | CPU is reaching some state (Linux is gone, so kexec executed), | X |
| `docs/x86-64-gpu-inference-status.md:603` | - kexec-tools multiboot2-x86 loader is jumping to the wrong | X |
| `docs/x86-64-gpu-inference-status.md:605` | been relocated by kexec despite '-c'/non-PIE). Purgatory | X |
| `docs/x86-64-gpu-inference-status.md:619` | \| Multiboot v1 header alongside MB2 + 'kexec --type=multiboot-x86' \| kexec rejects: *"Wrong file type multiboot-x86, file matches type multiboot2... | X |
| `docs/x86-64-gpu-inference-status.md:620` | \| 'kexec -c --load --type=elf-x86_64' (different loader) \| Loads successfully (rc=0, kexec_loaded=1), but same silent handoff \| | X |
| `docs/x86-64-gpu-inference-status.md:633` | 'kernel/arch/x86_64/bzimage_entry.S'). Setup header passes kexec's | X |
| `docs/x86-64-gpu-inference-status.md:634` | bzImage64 probe, and 'kexec --load --type=bzImage' succeeds via the | X |
| `docs/x86-64-gpu-inference-status.md:635` | default kexec_file_load syscall in <2 seconds. But 'kexec --exec' | X |
| `docs/x86-64-gpu-inference-status.md:641` | Three kexec loaders, three silent handoffs. The blocker is now | X |
| `docs/x86-64-gpu-inference-status.md:642` | definitively **upstream of kexec-tools' loader choice** — either in | X |
| `docs/x86-64-gpu-inference-status.md:643` | kexec purgatory's 64-bit setup on this specific (Ubuntu 24.04 + | X |
| `docs/x86-64-gpu-inference-status.md:644` | kexec-tools 2.0.28 + H610M UEFI) combination, or in Linux's kexec | X |
| `docs/x86-64-gpu-inference-status.md:647` | debugging kexec-tools/kernel source with instrumentation. | X |
| `docs/x86-64-gpu-inference-status.md:652` | 'kexec --load' command was the missing piece. With it, kexec | X |
| `docs/x86-64-gpu-inference-status.md:677` | inherited from Linux doesn't match what SLM-OS's 'lapic.c' | X |
| `docs/x86-64-gpu-inference-status.md:679` | future session; independent of the kexec path itself. | X |
| `docs/x86-64-gpu-inference-status.md:682` | kexec-tools flag that selects a purgatory build with UART setup | X |
| `docs/x86-64-gpu-inference-status.md:690` | **Helper script now enables the flag by default.** 'kexec -l' is | X |
| `docs/x86-64-gpu-inference-status.md:691` | invoked as 'kexec -c --load --console-serial --serial=0x3f8 | X |
| `docs/x86-64-gpu-inference-status.md:693` | same without '-c' for bzImage. See 'scripts/x86-kexec-slmos.sh'. | X |
| `docs/x86-64-gpu-inference-status.md:697` | - mb2 kexec path: 'make kexec-deploy PLATFORM=X86_64' boots SLM-OS | X |
| `docs/x86-64-gpu-inference-status.md:698` | via kexec → **reaches 'slmos>' shell prompt**. Verified by | X |
| `docs/x86-64-gpu-inference-status.md:699` | running 'peek 0x53840100' → '0x00000020' (SEC2 CPUCTL inherited | X |
| `docs/x86-64-gpu-inference-status.md:701` | - bzImage path: 'make kexec-deploy PLATFORM=X86_64 --mode bzimage' | X |
| `docs/x86-64-gpu-inference-status.md:709` | Two bugs were in the way between kexec handoff and the shell | X |
| `docs/x86-64-gpu-inference-status.md:728` | reset APIC_BASE per §10.12.1, so x2APIC-inherited APs would | X |
| `docs/x86-64-gpu-inference-status.md:731` | After the fix on test-pc post-kexec: | X |
| `docs/x86-64-gpu-inference-status.md:734` | channel 2 disabled after Linux's kexec; our busy-wait | X |
| `docs/x86-64-gpu-inference-status.md:743` | The kexec path is now **fully unblocked** for the capstone | X |
| `docs/x86-64-gpu-inference-status.md:744` | GSP-bringup work. 'gpu init' on test-pc post-kexec can now | X |
| `docs/x86-64-gpu-inference-status.md:750` | Kexec path is live. Candidate follow-ups, in order of expected | X |
| `docs/x86-64-gpu-inference-status.md:753` | - Run 'gpu init' on a kexec'd SLM-OS on test-pc and observe | X |
| `docs/x86-64-gpu-inference-status.md:755` | nouveau-unlocked SEC2. This is the payoff of the whole kexec | X |
| `docs/x86-64-gpu-inference-status.md:764` | - ACPI tables are not propagated across kexec handoff (see | X |
| `docs/x86-64-gpu-inference-status.md:766` | log). SMP is currently limited to BSP on the kexec path. | X |
| `docs/x86-64-gpu-inference-status.md:767` | Parse the multiboot2 / kexec-provided ACPI RSDP pointer if | X |
| `docs/x86-64-gpu-inference-status.md:768` | needed, or accept single-CPU post-kexec as a known limitation | X |
| `docs/x86-64-gpu-inference-status.md:773` | Initial 'kexec --load --type=multiboot2-x86' (and | X |
| `docs/x86-64-gpu-inference-status.md:780` | 2. Added a parallel linker script 'kernel-x86_64-kexec.ld' that links | X |
| `docs/x86-64-gpu-inference-status.md:789` | The rejection is from kexec-tools' internal 'valid_memory_segment' | X |
| `docs/x86-64-gpu-inference-status.md:792` | ('kexec-tools 2.0.28') in particular appears to not honour the | X |
| `docs/x86-64-gpu-inference-status.md:795` | loader-specific address limit. Needs further kexec-tools source | X |
| `docs/x86-64-gpu-inference-status.md:800` | - 'kernel/kernel-x86_64-kexec.ld' — alternate linker script. | X |
| `docs/x86-64-gpu-inference-status.md:801` | - CMake option 'KEXEC_BUILD=1' that swaps in the alt script. | X |
| `docs/x86-64-gpu-inference-status.md:802` | - 'make kernel-kexec PLATFORM=X86_64' — produces | X |
| `docs/x86-64-gpu-inference-status.md:803` | 'build/kernel-kexec/slmos.elf' linked at 0x20000000. Verified: the | X |
| `docs/x86-64-gpu-inference-status.md:806` | - 'make kexec-deploy PLATFORM=X86_64' — scp's the ELF + helper to | X |
| `docs/x86-64-gpu-inference-status.md:807` | test-pc and (would) fire kexec. Currently fires but is rejected at | X |
| `docs/x86-64-gpu-inference-status.md:808` | 'kexec --load'. | X |
| `docs/x86-64-gpu-inference-status.md:809` | - 'scripts/x86-kexec-slmos.sh' — test-pc helper; preflights nouveau | X |
| `docs/x86-64-gpu-inference-status.md:810` | + SEC2 state + GPU runpm, then does 'kexec -l && kexec -e'. | X |
| `docs/x86-64-gpu-inference-status.md:811` | - 'scripts/x86-kexec-deploy.sh' — dev-host wrapper; scp + invoke. | X |
| `docs/x86-64-gpu-inference-status.md:812` | - 'scripts/tests/verify-kexec-build.sh' + 'make kexec-verify | X |
| `docs/x86-64-gpu-inference-status.md:814` | bare-metal ELF (0x100000) and the kexec ELF (0x20000000) link at the | X |
| `docs/x86-64-gpu-inference-status.md:821` | 'make kernel' + 'make kernel-kexec'. | X |
| `docs/x86-64-gpu-inference-status.md:825` | 1. Root-cause the kexec-tools rejection. Build kexec-tools from | X |
| `docs/x86-64-gpu-inference-status.md:833` | linked as a Linux-compatible bzImage (well-tested kexec path) | X |
| `docs/x86-64-gpu-inference-status.md:836` | 3. Alternative: use 'kexec -p' (panic kernel) with a | X |
| `docs/x86-64-gpu-inference-status.md:845` | ### 4.2.l Option B-kexec — **'gpu init' end-to-end via kexec** (NEW 2026-04-18) | X |
| `docs/x86-64-gpu-inference-status.md:847` | Direct continuation of §4.2.k. With kexec inheritance proven to | X |
| `docs/x86-64-gpu-inference-status.md:850` | machine against the inherited-unlocked SEC2. | X |
| `docs/x86-64-gpu-inference-status.md:885` | [GPU] SEC2 CPUCTL = 0x00000000  HWCFG2 = 0x000047f7   ← inherited unlocked | X |
| `docs/x86-64-gpu-inference-status.md:920` | **Subsidiary observation — inherited scrub state:** SEC2 HWCFG2 = | X |
| `docs/x86-64-gpu-inference-status.md:921` | '0x47f7' under both nouveau-direct and SLM-OS-post-kexec. The | X |
| `docs/x86-64-gpu-inference-status.md:923` | Inheritance preserves scrub completion in addition to CPUCTL — this | X |
| `docs/x86-64-gpu-inference-status.md:930` | \| Linux→SLM-OS kexec inheritance \| ✅ proven on hardware (twice in 2026-04-18 session) \| | X |
| `docs/x86-64-gpu-inference-status.md:931` | \| LAPIC post-kexec \| ✅ working (PR #268) \| | X |
| `docs/x86-64-gpu-inference-status.md:932` | \| SEC2 CPUCTL inherited unlock \| ✅ confirmed '0x00000020' \| | X |
| `docs/x86-64-gpu-inference-status.md:934` | \| FWSEC-FRTS Phase 1 post-kexec \| ✅ WPR2 populated, identical to bare-metal \| | X |
| `docs/x86-64-gpu-inference-status.md:935` | \| Booter Load Phase 2 post-kexec \| ⚠ Stage A in flight — Falcon executes booter (CPUCTL=0x00); WprMeta now populated with magic/revision/radix3-c... | X |
| `docs/x86-64-gpu-inference-status.md:959` | post-kexec attempt — Falcon is executing booter code, no longer | X |
| `docs/x86-64-gpu-inference-status.md:997` | ### 4.2.m Option B-kexec — **Stage A: minimum WprMeta + radix3** (NEW 2026-04-18) | X |
| `docs/x86-64-gpu-inference-status.md:1034` | 1. Claim test-pc, build kexec ELF, run 'gpu init' post-kexec. | X |
| `docs/jetson-camera-imx219-driver-notes.md:7` | does on Jetson (UEFI-direct only since ADR 0018; notes on the removed kexec | H |
| `docs/jetson-camera-imx219-driver-notes.md:32` | sequence without needing to inherit GPL-2.0. However, **verbatim | G |
| `docs/jetson-camera-imx219-driver-notes.md:132` | boot (also seen after the removed kexec boot; see "SLM-OS driver (as built)"). Steps below are the Linux | H |
| `docs/jetson-camera-imx219-driver-notes.md:143` | kexec path Linux had left XCLR low). | H |
| `docs/jetson-camera-imx219-driver-notes.md:149` | inherits an already-running sensor from Linux, this delay is | H |
| `docs/jetson-camera-imx219-driver-notes.md:368` | UEFI-direct boot, and also after the removed kexec boot); SLM-OS does not own a | H |
| `docs/jetson-camera-imx219-driver-notes.md:398` | UEFI; also seen after the removed kexec boot), so this doesn't matter today, but if SLM-OS ever | H |
| `docs/jetson-camera-imx219-driver-notes.md:466` | belong to the controller at '0x0c240000'. That worked after kexec only | H |
| `docs/jetson-camera-imx219-driver-notes.md:517` | (On the removed kexec path it did nothing, because a cold run would have | H |
| `docs/jetson-camera-imx219-driver-notes.md:553` | after a UEFI-direct boot (also seen after the removed kexec boot and | H |
| `docs/jetson-camera-imx219-driver-notes.md:559` | edge (the removed kexec path found it low, left so by Linux). | H |
| `docs/jetson-camera-imx219-driver-notes.md:562` | the cold sequence above (on the removed kexec path it ran | H |
| `docs/jetson-camera-imx219-driver-notes.md:574` | action after a UEFI-direct boot (also seen after the removed kexec boot). | H |
| `docs/jetson-camera-imx219-driver-notes.md:646` | after the removed kexec boot), and extperiph1, VI, NVCSI, NVCSILP and both power domains | H |
| `docs/jetson-camera-imx219-driver-notes.md:647` | off after UEFI-direct (also after the removed kexec boot and under idle Linux). | H |
| `docs/jetson-camera-imx219-driver-notes.md:701` | **Locking.** The session carries a sleeping, priority-inheriting | G |
| `docs/jetson-camera-imx219-driver-notes.md:820` | if the regulators are board-strapped "always on" then the inherit- | G |
| `docs/jetson-camera-imx219-driver-notes.md:821` | from-Linux model is safe even after kexec. | H |
| `docs/jetson-camera-imx219-driver-notes.md:856` | 6. After Linux kexec hands off to SLM-OS with the camera *not* | H |
| `docs/jetson-camera-imx219-driver-notes.md:862` | which case applies requires either a kexec-time GPIO snapshot or | H |
| `docs/jetson-camera-imx219-driver-notes.md:865` | bring-up unconditionally (see "Bring-up order"), so the inherited | H |
| `docs/jetson-camera-vi-driver-notes.md:6` | written for the kexec boot are marked so. | H |
| `docs/jetson-camera-vi-driver-notes.md:389` | 1:1 (identity) translation covering the carveout. (On the kexec boot, | H |
| `docs/jetson-camera-vi-driver-notes.md:391` | kexec; the USB/SMMU work in #266 / #285 was the precedent.) After a | H |
| `docs/jetson-camera-vi-driver-notes.md:394` | If neither bypass nor an inherited identity mapping can be relied on, | H |
| `docs/jetson-camera-vi-driver-notes.md:399` | **Probe to run before committing (kexec boot, history):** at NS EL2 after kexec, check | H |
| `docs/jetson-camera-vi-driver-notes.md:529` | 1. **VI MMIO reachability from NS EL2 after kexec — moot.** The plan | H |
| `docs/jetson-camera-vi-driver-notes.md:536` | 2. **Camera RTCPU boot state after Linux kexec (kexec boot; moot since | H |
| `docs/jetson-camera-vi-driver-notes.md:539` | running across kexec because it's on a separate Cortex-R5 inside | H |
| `docs/jetson-camera-vi-driver-notes.md:540` | the SoC. SLM-OS inherits a running RCE. The IVC channels Linux | H |
| `docs/jetson-camera-vi-driver-notes.md:542` | send after kexec might receive a stale completion or fail silently. | H |
| `docs/memory-map.md:336` | fixed (3 of 20 kexec suite boots, before ADR 0018 removed that path). | H |
| `docs/memory-map.md:358` | **Seen on hardware (#1207, kexec path removed in ADR 0018).** On jetson-nano-2 after kexec, 1 to 2 suite | H |
| `docs/design/README.md:24` | \| [gpu-slm-handoff.md](../archive/plans/gpu-slm-handoff.md) (archived) \| Historical (kexec path removed in ADR 0018): pre-kexec SLM model staging... | H |
| `docs/pi5-ai-hat-plan.md:101` | **Earlier (wrong) version of this section said:** *"The Pi 5 VideoCore firmware brings up pcie1 and trains the link during early boot. SLM-OS inher... | G |
| `docs/pi5-ai-hat-plan.md:105` | - **'pcie2'/RP1** — firmware DOES train at boot. Status register '0x10_00124068' reads '0x3e0b0' (PHY + DL both set) before any OS runs. SLM-OS inh... | G |
| `docs/pi5-ai-hat-plan.md:180` | - Pi 5 BAR resource programming (currently inherited from VideoCore firmware). | G |
| `docs/gpu-compute.md:8` | April 2026 on a channel inherited from Linux through a kexec hand-off, | H |
| `docs/benchmarks.md:168` | The Jetson row is the production image of 2026-12-04 ('make kernel PLATFORM=JETSON_ORIN_NANO' at sha 6ccbc328; 'stat -c %s build/kernel/slmos.bin' ... | H |
| `docs/benchmarks.md:192` | ¹ Jetson MNIST was re-measured on 2026-12-04 ('model bench mnist 200' × 3: 2,038 / 2,064 / 2,071 µs, mean 2.058 ms, min 1,934-1,941 µs). That is sl... | H |
| `docs/benchmarks.md:194` | ² Jetson column re-measured 2026-12-04 (see "Jetson re-baseline" above): 'bench context' × 6, mean of the run means 77.0 ns (spread 74-81 ns); 'ben... | H |
| `docs/benchmarks.md:361` | >    policies back-to-back in one invocation, so each inherits the prior | H |
| `docs/benchmarks.md:411` | Former kexec-boot Jetson rows (history, 2026-05-16, CPU clock not recorded (before the #1053 pin it varied with the governor)): | H |
| `docs/benchmarks.md:426` | † Jetson ai_ppo (kexec-boot rows): 24/24 decisions out-of-range → 24 heuristic fallbacks. | H |
| `docs/benchmarks.md:430` | ‡ Jetson ai_xgb (kexec-boot rows): same heuristic-fallback story as Pi 5. | H |
| `docs/benchmarks.md:620` | \| MNIST \| Jetson Orin Nano (Cortex-A78AE @ 1728 MHz, UEFI-direct) \| FP32 \| **2.058 ms** \| Rust + NEON (4×4 micro-kernel, #56) \| Measured 2026... | H |
| `docs/benchmarks.md:682` | > The 6.23× speedup below is therefore the CPU-baseline win. A similar treatment of the GPU path (e.g. tuning the GA10B MNIST pipeline on the cold ... | H |
| `docs/benchmarks.md:786` | ##### Jetson Orin Nano, former kexec boot (history: 2026-05-15, CPU clock not recorded (before the #1053 pin it varied with the governor), 100 iter) | H |
| `docs/benchmarks.md:817` | Cortex-A76 on Conv2D (3.63 vs 2.46, the former kexec-boot capture), but | H |
| `docs/benchmarks.md:893` | ### Jetson Orin Nano (jetson-nano-1) — 'bench infer-stress', former kexec boot (history: 2026-05-15, CPU clock not recorded (before the #1053 pin i... | H |
| `docs/benchmarks.md:910` | Jetson max-latency outliers (the seconds-long tails) came from L4T-side scheduling noise after the kexec hand-off (the boot path then; removed in A... | H |
| `docs/benchmarks.md:916` | **Batched dispatch almost never fires on this workload.** The 'batches_full' and 'batches_timeout' columns are zero across every row of the Pi 5 an... | H |
| `docs/benchmarks.md:919` | 2. Concurrent workers serialise on 'EngineGuard' (the engine lock that has always protected 'run_inference'). With per-inference cost ≈ 3 ms on Pi ... | H |
| `docs/benchmarks.md:922` | Together these mean batched dispatch is **structurally bounded by the engine lock** in the small-model + CPU regime. Throughput peaks at the single... | H |
| `docs/benchmarks.md:960` | ³ SLM-OS (Jetson) measured 2026-12-04 ("Jetson re-baseline" near the top: CPU NDIV 135 (1728 MHz, all 6 CPUs), emc 3199 MHz, gpc0clk 1020 MHz; 'ben... | H |
| `docs/benchmarks.md:962` | ⁴ 38.4 s is the median of 20 'boot_test' runs from power-on to 'slmos>', UEFI firmware included (2026-12-04, jetson-nano-2, image I-jetson-prod cae... | H |
| `docs/troubleshooting.md:163` | stub (for example an extlinux 'LINUX /boot/slmos.elf' entry or a kexec | H |
| `docs/design/slm-integration.md:72` | \| GPU acceleration on the cold channel + GA10B v7 dispatch loop \| ❌ N/A \| ❌ N/A \| ✅ shipped — 'gpu use inference on' runs MNIST MLP through HMM... | H |
| `docs/design/slm-integration.md:73` | \| GPU acceleration via kexec-handoff bridge (legacy Option C) \| ❌ N/A \| ❌ N/A \| ❌ removed with the kexec path (ADR 0018) \| ❌ N/A \| | H |
| `docs/design/slm-integration.md:121` | │ memory + sched   │         │ + kexec-handoff bridge     │ | H |
| `docs/design/slm-integration.md:275` | \| 'slm gpu' \| Inherits Phase-5 'model gpu' semantics; reports backend chosen for the active session. \| | H |
| `docs/design/slm-integration.md:332` | ### Path A — kexec-handoff bridge (history: removed in ADR 0018) | H |
| `docs/design/slm-integration.md:334` | > Path A was the near-term plan while Jetson booted through kexec. Path B | H |
| `docs/design/slm-integration.md:336` | > ADR 0018 removed the kexec path and its Linux helpers. The text below is | H |
| `docs/design/slm-integration.md:339` | The MNIST kexec-handoff bridge (a Linux launcher, removed in #1252, + post-kexec | H |
| `docs/design/slm-integration.md:346` | - Pre-kexec on L4T: build a SASS kernel library (see *Tensor-core | H |
| `docs/design/slm-integration.md:350` | - Post-kexec in SLM-OS: the 'slm' runtime submits each layer's pushbuffer | H |
| `docs/design/slm-integration.md:351` | using the inherited channel; the bare-metal driver only needs to drive the | H |
| `docs/design/slm-integration.md:364` | dispatchable without kexec dependence. The 'slm' runtime treats this as a | H |
| `docs/design/slm-integration.md:455` | \| **Cache miss / eviction events** \| inherits from registry counters \| 'slm status' \| | G |
| `docs/design/slm-integration.md:457` | \| **CPU cycle accounting** \| inherited per-task 'task_cycles_on_cpu' \| 'top', 'bench smp' \| | G |
| `docs/design/slm-integration.md:465` | \| **Deadline misses** \| inherits from Phase-5 deadline scheduler \| 'sched stats' \| | G |
| `docs/design/slm-integration.md:591` | \| SASS kernel library (Path A) \| 'gpu/sass/qwen2/{tier1,tier2}/*.sass.bin' \| Built pre-kexec on L4T, archived into the deployment image. Authore... | H |
| `docs/design/slm-integration.md:592` | \| kexec-handoff schema bump \| 'kernel/include/gpu_handoff.h', the Linux launcher (removed in #1252) \| 'slm_gpu_handoff_v1' extends MNIST handoff... | H |
| `docs/design/slm-integration.md:677` | inherits | G |
| `docs/design/slm-integration.md:690` | KV-cache allocator, decode loop, 'slm' shell family, kexec-handoff schema | H |
| `docs/design/admin-telemetry-suite.md:23` | - New GPU bringup work. The GA10B cold bring-up is the substrate (it was the inherit-from-Linux kexec path when this was written; ADR 0018 removed ... | H |
| `docs/design/admin-telemetry-suite.md:45` | \| GPU shell \| 'kernel/src/shell_sys.c:2641,2703' \| 'gpu', 'nvgpu prepare/info/cold' and the other 'nvgpu' verbs; GPU channels come only from 'nv... | H |
| `docs/jetson-camera-tegra-gpio-notes.md:6` | written for the kexec boot are marked so. | H |
| `docs/jetson-camera-tegra-gpio-notes.md:264` | 1. **Post-kexec ENABLE / FLOATED state (kexec boot; moot since ADR 0018: | H |
| `docs/jetson-camera-tegra-gpio-notes.md:266` | 'ENABLE_CONFIG.ENABLE' when a consumer claims a pin. After 'kexec' from a | H |
| `docs/jetson-camera-tegra-gpio-notes.md:270` | assume. (TODO: capture the pre-kexec values via 'devmem2' and confirm.) | H |
| `docs/jetson-camera-tegra-gpio-notes.md:287` | 4. **Debounce / drive-strength inheritance.** Neither matters for the camera | G |
| `docs/adr/0006-gpu-channel-recovery.md:28` | A step timeout costs the 5 s timeout plus about 0.13 s of recovery and replay, and about 1.5 s more on the first timeout of a boot, which prints th... | A |
| `docs/adr/0006-gpu-channel-recovery.md:30` | *Note (2026-12-04, #1252):* Jetson kexec boot and the inherited channel were removed ([ADR 0018](0018-jetson-uefi-direct-only.md)); the cold channe... | A |
| `docs/testing/x86-gpu-sec2-unlock-trace-2026-04-17.md:223` | - **Linux→SLM-OS kexec.** Boot to Ubuntu, let nouveau probe and | X |
| `docs/testing/x86-gpu-sec2-unlock-trace-2026-04-17.md:224` | whatever deferred work unlocks SEC2 run, then kexec to SLM-OS with | X |
| `docs/testing/x86-gpu-sec2-unlock-trace-2026-04-17.md:226` | the only constraint. This inherits an *already-unlocked* SEC2 and | X |
| `docs/testing/x86-gpu-sec2-unlock-trace-2026-04-17.md:231` | 1. **Implement Linux→SLM-OS kexec handoff** on test-pc, reusing the | X |
| `docs/testing/x86-gpu-sec2-unlock-trace-2026-04-17.md:232` | Jetson kexec helper's pattern (that helper was removed in #1252). | X |
| `docs/testing/x86-gpu-sec2-unlock-trace-2026-04-17.md:235` | immediately after kexec — that alone unblocks E3.4 Booter Load. | X |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:13` | UEFI-direct boot (#1235). Sections written for the kexec boot say so in | H |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:14` | their titles and are kept as history; the Linux kexec helper they | H |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:211` | L4T's flow when Linux is the AP. Steps marked **inherited** are done by | H |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:212` | the boot firmware before SLM-OS runs. (The kexec-era analysis of which | H |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:213` | steps Linux left done is in §"Post-kexec considerations", history.) | H |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:298` | SLM-OS runs (by Linux on the removed kexec boot), steps 4 and 8 can be omitted, and steps 5–7 + 9–11 must be ported. | H |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:317` | \| Boot handshake \| SLM-OS runs the BPMP IVC Sync/Ack/Established handshake on every boot (UEFI-direct, ADR 0018). \| RCE requires HELLO + PROTOCO... | H |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:319` | \| SMMU / IOVA \| BPMP IVC ring lives in cacheable carveout; BPMP accesses it directly with no IOMMU translation. \| RCE goes through SMMU stream '... | H |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:336` | ## Post-kexec considerations (history: kexec boot removed in ADR 0018) | H |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:338` | **Does Linux leave RCE running after the kexec helper (removed in #1252) runs?** With high probability, | H |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:339` | **yes** — and SLM-OS would inherit a live RCE just like it inherits a live | H |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:345` | no camera workload is running at kexec time, the autosuspend has likely | H |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:349` | reboot/shutdown path but **not on kexec** unless the kexec sequence | H |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:350` | explicitly calls it. The Linux kexec helper of the time only suspended the | H |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:351` | GPU ('scripts/jetson-kexec-slmos.sh:1-30' at 2d6d4d01; removed in #1252) | H |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:354` | SLM-OS does not zero those carveouts, the state survives kexec. | H |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:358` | \| Pre-kexec RCE state \| Post-kexec required action \| | H |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:361` | \| Suspended (idle 5+ s before kexec) \| (a) Set 'TEGRA_PM_FWLOADDONE' bit again on 'rce-pm + 0x40' if the autosuspend cleared it — defensive; the ... | H |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:363` | **GPU-suspend pattern as reference.** The Linux kexec helper (removed in #1252) | H |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:364` | runtime-PM-suspended the GPU before kexec to drain stale DMA (see | H |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:367` | before kexec. **Recommended for Phase 0:** do NOT add this yet. Test the | H |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:368` | "naive kexec, RCE just works" path first; add a suspend step only if | H |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:369` | post-kexec HSP probes show stale traffic. The L4T HELLO loop (discard until | H |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:375` | ## What to peek at Phase 0 (kexec boot, history) | H |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:403` | kexec"). Decision: file an MRQ_CLK_ENABLE for the RCE HSP clock | H |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:412` | means RCE was running at kexec time and SLM-OS inherits a live R5; | H |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:419` | inherits. | H |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:423` | ## Hardware Task 3 Option B — RESOLVED (2026-04-26, issue #438; kexec boot) | H |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:433` | Verified live on jetson-nano-1 (kexec from Linux): | H |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:460` | Linux SMMU no-shutdown module used for tegra-xusb on the kexec path (#285; | H |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:469` | ## Hardware Task 3 Option B — Phase 0 + HELLO findings (2026-04-26, kexec boot) | H |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:473` | handshake doesn't get a response** from the inherited RCE firmware. | H |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:485` | 'EMPTY_INT_IE = 0x1' on both — left configured by Linux pre-kexec. | H |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:502` | reconfigured by Linux's pre-kexec runtime suspend (camera | H |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:509` | the camera firmware's HSP-VM ISR is torn down by Linux's kexec | H |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:512` | state change firing before SLM-OS's CPU sees the kexec. Holding | H |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:526` | Also tried (Path A from the avenue list) — pre-kexec | H |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:528` | Linux holds tegra-camera-rtcpu fully active across the kexec | H |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:531` | at kexec time. **Same failure mode** — RCE still doesn't drain | H |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:533` | RCE held actively running, post-kexec SLM-OS can't get its mailbox | H |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:535` | when runtime PM is pinned on. Likely candidates: Linux's kexec | H |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:538` | state change that fires before SLM-OS's CPU sees the kexec. | H |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:543` | 1. ~~**Pre-kexec RCE keep-alive.**~~ **TRIED 2026-04-26 — DOES NOT | H |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:544` | FIX THE HELLO BLOCK.** The Linux kexec helper (removed in #1252) wrote | H |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:545` | 'power/control = on' to 'tegra-camera-rtcpu' before kexec (boot | H |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:550` | 2. **Force pre-kexec camera activity.** Run a quick | H |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:552` | before kexec so the autosuspend timer hasn't fired. If HELLO | H |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:582` | Asked for the kexec boot (April 2026). The post-kexec questions are moot | H |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:593` | SLM-OS post-kexec story changes: SLM-OS would need to load the FW | H |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:594` | itself, or kexec would have to happen *after* user-space had brought | H |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:597` | 2. **RCE SMMU stream-id post-kexec.** The DT pins | H |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:600` | - Does Linux's SMMU configuration for the RCE stream survive kexec? | H |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:601` | (BPMP's MC SID programming is sticky across kexec on T234 — needs | H |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:612` | 3. **Post-kexec liveness validation.** What's the cheapest "is RCE | H |
| `docs/adr/0011-two-language-lock-model.md:33` | - Stale text: the header comment of 'spinlock.h' still says Jetson skips locking after kexec, and 'docs/smp.md' lists a 'kernel/src/spinlock.c' tha... | A |
| `docs/adr/0011-two-language-lock-model.md:34` | *Note (2026-12-04, #1252):* the 'spinlock.h' header comment was rewritten when Jetson kexec boot was removed ([ADR 0018](0018-jetson-uefi-direct-on... | A |
| `docs/design/gpu-weights-pool.md:18` | published through the channel handoff on the kexec path, was removed | H |
| `docs/design/gpu-weights-pool.md:19` | in #1252 (exemption E1); the sections marked "kexec path" describe it. | H |
| `docs/design/gpu-weights-pool.md:82` | RAM — plenty of headroom with SLM-OS itself (the kexec-path estimate | H |
| `docs/design/gpu-weights-pool.md:83` | also counted the Linux services left before the kexec). | H |
| `docs/design/gpu-weights-pool.md:87` | **Kexec path (removed in #1252).** The pool was allocated by Linux's nvmap before kexec, so it survives the | H |
| `docs/design/gpu-weights-pool.md:108` | loses the channel (kexec or shutdown). One model per channel. (The | H |
| `docs/design/gpu-weights-pool.md:109` | paragraphs above describe the kexec-path design.) | H |
| `docs/design/gpu-weights-pool.md:115` | kexec helper's default of no pool; fewer chunks if memory runs out) | H |
| `docs/design/gpu-weights-pool.md:124` | ### Wire-format extension: handoff 'weights_pool_*' fields (kexec path, removed in #1252) | H |
| `docs/design/gpu-weights-pool.md:146` | ### Helper extension (kexec path, removed in #1252) | H |
| `docs/design/gpu-weights-pool.md:158` | pool starts empty; SLM-OS populates it post-kexec. | H |
| `docs/design/gpu-weights-pool.md:283` | ## Memory cost (kexec path, removed in #1252) | H |
| `docs/design/gpu-weights-pool.md:287` | an inherited pool. The original kexec-path analysis: | H |
| `docs/design/gpu-weights-pool.md:292` | 1. **Pre-kexec window** (Linux running, helper allocating). Linux | H |
| `docs/design/gpu-weights-pool.md:296` | 2. **Post-kexec window** (SLM-OS owns RAM). Linux vacates; SLM-OS's | H |
| `docs/design/gpu-weights-pool.md:298` | ~150 MB kernel runtime) plus the inherited 1.5 GB pool ≈ 3.7 GB | H |
| `docs/evidence/usb0-1318/README.md:15` | UEFI-direct was booted as a session image, kexec through 'slmos-kexec' | E |
| `docs/evidence/usb0-1318/README.md:21` | \| kexec \| **292.0** (292.0 / 294.2 / 88.7) \| **4.0** (4.0 / 4.0 / 4.3) \| n/a (RJ45 refused after kexec) \| n/a \| | E |
| `docs/evidence/usb0-1318/README.md:23` | usb0 rx retransmits per run: UEFI 812 / 726 / 2199, kexec 6571 / 4225 / 2948. | E |
| `docs/evidence/usb0-1318/README.md:25` | burst); kexec run 3 collapsed the same way. tx: 0 retransmits, paced. | E |
| `docs/evidence/usb0-1318/README.md:29` | \| Item \| UEFI-direct \| kexec \| | E |
| `docs/evidence/usb0-1318/README.md:63` | Why it looked like a kexec/UEFI gap (inference, not measured directly): | E |
| `docs/evidence/usb0-1318/README.md:64` | UEFI runs CPU 0 at 1728 MHz, kexec at 1344 MHz, so on UEFI a pass more | E |
| `docs/evidence/usb0-1318/README.md:71` | 'SLMOS.efi'; kexec: 'slmos-kexec' from SD Linux. Same host, link and | E |
| `docs/evidence/usb0-1318/README.md:77` | \| kexec \| **291.4** (290.0 / 291.4 / 292.7) \| **323.4** (323.3 / 323.4 / 323.6) \| n/a \| n/a \| | E |
| `docs/evidence/usb0-1318/README.md:79` | Bar (UEFI >= 90 % of the kexec baseline): rx 306.2 >= 262.8, tx 326.8 >= | E |
| `docs/evidence/usb0-1318/README.md:81` | kexec 8655 / 7119 / 6024; the 4-deep RX ring, #1335), without the | E |
| `docs/evidence/usb0-1318/README.md:104` | 'uefi-base', 'kexec-base', 'uefi-fix1-grace0', 'uefi-fix1-grace2', | E |
| `docs/evidence/usb0-1318/README.md:105` | 'uefi-fix1-eth0', 'uefi-after', 'kexec-after'. | E |
| `docs/jetson-camera-imx219-plan.md:7` | first built on the kexec boot (May 2026, removed in ADR 0018): first light in PR #813 (NVCSI port B, D-PHY CIL | H |
| `docs/jetson-camera-imx219-plan.md:22` | 44.0% / 44.4% (kexec bar from #836: about 41%), demo open 327 ms cold | H |
| `docs/jetson-camera-imx219-plan.md:23` | and 47 ms warm, capture 65 ms, preprocess 47 ms, inference 2 ms (kexec | H |
| `docs/jetson-camera-imx219-plan.md:25` | 10/10 on UEFI-direct (and 10/10 on the kexec boot, before ADR 0018). | H |
| `docs/jetson-camera-imx219-plan.md:26` | The RCE 'CH_SETUP' rejection seen only after kexec (#1296) went with | H |
| `docs/jetson-camera-imx219-plan.md:129` | SLM-OS inherits that state via kexec. | H |
| `docs/jetson-camera-imx219-plan.md:191` | - Pinmux is inherited from Linux pre-kexec — no programming needed | H |
| `docs/jetson-camera-imx219-plan.md:385` | generally inherited at NS EL2-VHE, but with exceptions (UARTA is | H |
| `docs/jetson-camera-imx219-plan.md:393` | - **Option B** (Linux pre-kexec capture): Linux captures a frame | H |
| `docs/jetson-camera-imx219-plan.md:395` | address; SLM-OS reads the buffer post-kexec and runs inference. | H |
| `docs/jetson-camera-imx219-plan.md:399` | SMMU-at-kexec issue (#266 / #285) and writing a UVC class | H |
| `docs/jetson-camera-imx219-plan.md:435` | SLM-OS-supplied buffer post-kexec — either via inherited translation | H |
| `docs/jetson-camera-imx219-plan.md:440` | inherits whatever streams Linux had translated, and Linux's kexec | H |
| `docs/jetson-camera-imx219-plan.md:449` | leave a usable translation in place at kexec, the IOVAs SLM-OS | H |
| `docs/jetson-camera-imx219-plan.md:457` | '0x12000000' to confirm what's configured post-kexec (the L4T BSP | H |
| `docs/jetson-camera-imx219-plan.md:481` | ### Risk 5 — Linux pre-kexec camera state | H |
| `docs/jetson-camera-imx219-plan.md:488` | '/dev/video0' before kexec. Most Linux platform drivers | H |
| `docs/jetson-camera-imx219-plan.md:490` | camera subsystem is **probably gated** at kexec time. | H |
| `docs/jetson-camera-imx219-plan.md:496` | - Pre-kexec hold each required clock via a Linux script, the same | H |
| `docs/jetson-camera-imx219-plan.md:497` | pattern the Linux kexec helper used for its GPU suspend (that | H |
| `docs/jetson-camera-imx219-plan.md:623` | - SLM-OS will inherit a live and quiescent RCE post-kexec — | H |
| `docs/jetson-camera-imx219-plan.md:643` | worked because Linux left I2C3 clocked before kexec). After a | H |
| `docs/jetson-camera-imx219-plan.md:654` | reset GPIO LOW) when no v4l2 client is streaming, and the kexec | H |
| `docs/jetson-camera-imx219-plan.md:674` | kexec-from-Linux, with no Linux-side keepalive (the kexec helper | H |
| `docs/jetson-camera-imx219-plan.md:681` | 0x19 std-mode clock divisor. Tegra194/234 inherits a different | H |
| `docs/jetson-camera-imx219-plan.md:711` | Linux's kexec teardown that asserted the RCE reset and | H |
| `docs/jetson-camera-imx219-plan.md:888` | the kexec-era results above after a UEFI-direct boot. BPMP recon on | H |
| `docs/jetson-camera-imx219-plan.md:890` | removed kexec boot found it on, left so by Linux). extperiph1, VI, | H |
| `docs/jetson-camera-imx219-plan.md:892` | were also off after kexec and under idle Linux), and SLM-OS powers them | H |
| `docs/jetson-camera-imx219-plan.md:946` | on the kexec boot that ADR 0018 later removed) ('31c64b4d'). The Jetson test kernel on UEFI-direct at | H |
| `docs/jetson-camera-imx219-plan.md:954` | - ✅ Capture after kexec — moot: ADR 0018 (#1252) removed the kexec | H |
| `docs/jetson-camera-imx219-plan.md:966` | ### Fallback A — Pre-kexec frame snapshot | H |
| `docs/jetson-camera-imx219-plan.md:969` | before kexec. | H |
| `docs/jetson-camera-imx219-plan.md:971` | kexec reserved-mem region, similar to how the Linux kexec helper | H |
| `docs/jetson-camera-imx219-plan.md:973` | - SLM-OS reads the buffer post-kexec, runs preprocessing + inference. | H |
| `docs/jetson-camera-imx219-plan.md:984` | XHCI DMA path to be working post-kexec — currently mothballed | H |
| `docs/jetson-camera-imx219-plan.md:985` | due to the SMMU-at-kexec blocker ('docs/jetson-usb-networking-plan.md' | H |
| `docs/jetson-camera-imx219-plan.md:1018` | UEFI-direct boot (and after the removed kexec boot), and SLM-OS | H |
| `docs/design/gpu-policy-models.md:14` | by Linux-side producers on the kexec path; those producers and the | H |
| `docs/design/gpu-policy-models.md:15` | kexec path were removed in #1252. "Why this matters", section B, the | H |
| `docs/design/gpu-policy-models.md:21` | ## Why this matters (April 2026 motivation, kexec path removed in #1252) | H |
| `docs/design/gpu-policy-models.md:26` | Add+ReLU, MaxPool, …, MatMul, AddBias) through the inherited | H |
| `docs/design/gpu-policy-models.md:28` | ~45 ms), the predictions are correct, the v6 channel-inherit story | H |
| `docs/design/gpu-policy-models.md:41` | across kexec. | H |
| `docs/design/gpu-policy-models.md:194` | ### B. Channel-handoff producer (kexec path, removed in #1252) | H |
| `docs/design/gpu-policy-models.md:209` | Each producer takes '--preserve-for-kexec', runs the dispatch once | H |
| `docs/design/gpu-policy-models.md:237` | the per-kind pipeline: on the kexec path, which channel handoff to | H |
| `docs/design/gpu-policy-models.md:238` | inherit (the producer guaranteed a unique magic per kind); since | H |
| `docs/design/gpu-policy-models.md:312` | \| PR-3 \| ✅ **Sched dispatch — landed 2026-04-27. Dispatch-cliff fix landed 2026-05-06 (#651 + #653, commit 87849d5f).** Handoff struct gained a '... | H |
| `docs/design/gpu-policy-models.md:315` | \| PR-6 \| **Eviction dispatch — SLM-OS side landed, QEMU-verified; hardware criteria open.** Tracked as [#965](https://github.com/SLM-OS/SLM-Opera... | H |
| `docs/design/gpu-policy-models.md:321` | ## Prerequisites / blockers (kexec path, removed in #1252) | H |
| `docs/design/gpu-policy-models.md:324` | kexec path's: | H |
| `docs/design/gpu-policy-models.md:327` | the channel-inherit path to work. This is occasionally flaky on | H |
| `docs/adr/0018-jetson-uefi-direct-only.md:3` | Status: accepted (2026-12-04, kexec sunset Phase 3, #1252). Supersedes | A |
| `docs/adr/0018-jetson-uefi-direct-only.md:4` | [ADR 0010](0010-kexec-vs-uefi-direct.md). | A |
| `docs/adr/0018-jetson-uefi-direct-only.md:8` | ADR 0010 kept two Jetson Orin Nano boot paths in one build, kexec from L4T | A |
| `docs/adr/0018-jetson-uefi-direct-only.md:11` | the intent to retire kexec (user, 2026-11-14); the epic is #1252. | A |
| `docs/adr/0018-jetson-uefi-direct-only.md:14` | §1, 2026-12-02): every capability that works under kexec works under | A |
| `docs/adr/0018-jetson-uefi-direct-only.md:15` | UEFI-direct, and the UEFI known-failures list has no entry the kexec list | A |
| `docs/adr/0018-jetson-uefi-direct-only.md:23` | channel-preserving inherit and the Linux GPU helpers, the 'nvgpu' | A |
| `docs/adr/0018-jetson-uefi-direct-only.md:24` | inherit diagnostics, xHCI adoption, and the kexec mitigations. | A |
| `docs/adr/0018-jetson-uefi-direct-only.md:31` | - x86-64: GRUB Multiboot2 becomes the supported path; x86 kexec stays as | A |
| `docs/adr/0018-jetson-uefi-direct-only.md:39` | capabilities that kexec fails. | A |
| `docs/adr/0018-jetson-uefi-direct-only.md:42` | - The C1 (e) clock caveat is accepted (UEFI 1728 MHz vs kexec 1344 MHz). | A |
| `docs/adr/0018-jetson-uefi-direct-only.md:47` | slowdown does not reproduce. At matched clocks kexec is the slower path | A |
| `docs/adr/0018-jetson-uefi-direct-only.md:48` | (K1: cross-cluster ratio UEFI/kexec 0.763 at 1344 MHz; 0.679 with UEFI at | A |
| `docs/adr/0018-jetson-uefi-direct-only.md:59` | The Jetson kexec path is removed: the 'slmos-kexec' helper | A |
| `docs/adr/0018-jetson-uefi-direct-only.md:60` | ('scripts/jetson-kexec-slmos.sh'), the Linux GPU helpers | A |
| `docs/adr/0018-jetson-uefi-direct-only.md:63` | '!boot_source_is_uefi()' arms in Jetson drivers that served a kexec boot. | A |
| `docs/adr/0018-jetson-uefi-direct-only.md:68` | 'ga10b_bringup_inherit' / handoff-scan / 'ga10b_bringup_channel*' family, | A |
| `docs/adr/0018-jetson-uefi-direct-only.md:69` | the inherit arm of 'ensure_bringup' and the weak | A |
| `docs/adr/0018-jetson-uefi-direct-only.md:81` | of the #844 recovery, which ran only on an inherited channel), the CHRAM | A |
| `docs/adr/0018-jetson-uefi-direct-only.md:94` | 'oplib_pool_stage_to_gpu' takes no argument (the inherited channel's | A |
| `docs/adr/0018-jetson-uefi-direct-only.md:107` | with the inherit arm gone its cold arm is a plain 'else'). The refusal | A |
| `docs/adr/0018-jetson-uefi-direct-only.md:120` | refusal. They are relabelled from "kexec" to "not a UEFI boot (QEMU | A |
| `docs/adr/0018-jetson-uefi-direct-only.md:127` | 'PCIE_C8_REFUSED_KEXEC' and 'SLM_PROG_WHY_KEXEC' are deleted; the tests | A |
| `docs/adr/0018-jetson-uefi-direct-only.md:137` | 'kexec-sunset/p2-kernel'). | A |
| `docs/adr/0018-jetson-uefi-direct-only.md:158` | kexec-era 'JETSON_REBOOT_CHECKPOINT' build option, a PSCI SYSTEM_RESET | A |
| `docs/adr/0018-jetson-uefi-direct-only.md:191` | firmware, x86-64 Multiboot2, and the x86-64 kexec lab harness. | A |
| `docs/adr/0018-jetson-uefi-direct-only.md:200` | x86-64 path. 'make kernel-kexec', 'make kernel-bzimage', 'make | A |
| `docs/adr/0018-jetson-uefi-direct-only.md:201` | kexec-verify', 'make kexec-deploy', their linker scripts | A |
| `docs/adr/0018-jetson-uefi-direct-only.md:202` | ('kernel/kernel-x86_64-kexec.ld', 'kernel/kernel-x86_64-bzimage.ld'), | A |
| `docs/adr/0018-jetson-uefi-direct-only.md:204` | ('scripts/x86-kexec-slmos.sh', 'scripts/x86-kexec-deploy.sh', | A |
| `docs/adr/0018-jetson-uefi-direct-only.md:205` | 'scripts/make-bzimage.py', 'scripts/tests/verify-kexec-build.sh') and the | A |
| `docs/adr/0018-jetson-uefi-direct-only.md:206` | CI cells 'kexec' and 'bzimage' stay as a lab-only GPU research harness | A |
| `docs/adr/0018-jetson-uefi-direct-only.md:214` | \| E1 \| The kexec per-op weights pool and its staging \| Deleted: the helper-published (v8 handoff) weights pool and its Copy Engine bounce stagin... | A |
| `docs/adr/0018-jetson-uefi-direct-only.md:215` | \| E2 \| Channel-preserving inherit and the Linux GPU helpers \| Deleted (section 1). \| | A |
| `docs/adr/0018-jetson-uefi-direct-only.md:216` | \| E3 \| 'nvgpu inherit', 'channel', 'instdump', 'rebuild-gmmu', 'runlist-dump', 'fecs-stop-restart', 'fecs-newctx', 'fecs-forcectx', 'gmmu *', 'ce... | A |
| `docs/adr/0018-jetson-uefi-direct-only.md:217` | \| E4 \| xHCI slot-1/slot-3 adoption, DCBAA inherit, STALE state (#309) \| Deleted, with the BSR=1 path of 'device_open': 'ADDRESS_DEVICE' always u... | A |
| `docs/adr/0018-jetson-uefi-direct-only.md:218` | \| E5 \| Kexec mitigations \| The L2 early flush ('ga10b_kexec_l2_flush_early') and the GPU handoff reserves ('ga10b_kexec_handoff_register_reserve... | A |
| `docs/adr/0018-jetson-uefi-direct-only.md:224` | only the kexec staging is. | A |
| `docs/adr/0018-jetson-uefi-direct-only.md:235` | the inherit arm is deleted, and the names lose "post-inherit". Reason: Bug | A |
| `docs/adr/0018-jetson-uefi-direct-only.md:237` | be specific to an inherited channel, and the cold channel has never run | A |
| `docs/adr/0018-jetson-uefi-direct-only.md:241` | inherit evict) goes with the inherit arm. | A |
| `docs/adr/0018-jetson-uefi-direct-only.md:252` | "inherited". The 'else' branch's Jetson block (the | A |
| `docs/adr/0018-jetson-uefi-direct-only.md:257` | its comment no longer cites kexec. | A |
| `docs/adr/0018-jetson-uefi-direct-only.md:275` | enters on. With the check restored, a kexec issued from Linux on a CPU | A |
| `docs/adr/0018-jetson-uefi-direct-only.md:285` | comments that cited kexec are reworded, code is unchanged: | A |
| `docs/adr/0018-jetson-uefi-direct-only.md:320` | API: 'boot_models.c' uses the API; the cap was sized for the kexec | A |
| `docs/adr/0018-jetson-uefi-direct-only.md:348` | 'ga10b_bringup_run' (section 1); the '*_KEXEC' aliases (section 1). | A |
| `docs/adr/0018-jetson-uefi-direct-only.md:353` | Linux-initialised hardware needed a boot-source branch, two inherited | A |
| `docs/adr/0018-jetson-uefi-direct-only.md:372` | - **Remove x86-64 kexec too.** Rejected (user, 2026-12-02): it is the only | A |
| `docs/adr/0018-jetson-uefi-direct-only.md:388` | '[ga10b-l2-early] UEFI-direct boot: no inherited GPU L2, ...' skip line | A |
| `docs/adr/0018-jetson-uefi-direct-only.md:393` | UEFI boot ..." and "rj45: not a UEFI boot: ..." in place of "kexec | A |
| `docs/adr/0018-jetson-uefi-direct-only.md:397` | no longer blame "stale cache from kexec": they read "free-list pointers | A |
| `docs/adr/0018-jetson-uefi-direct-only.md:400` | - A Jetson loaded any other way (kexec from SD Linux, for example) prints | A |
| `docs/adr/0018-jetson-uefi-direct-only.md:403` | - Board-side kexec leftovers are outside the tree and stay on the lab | A |
| `docs/adr/0018-jetson-uefi-direct-only.md:404` | boards until the owner removes them: '/usr/local/bin/slmos-kexec*', the | A |
| `docs/adr/0018-jetson-uefi-direct-only.md:405` | 'slmos-autokexec' units, and the extlinux entries "SLM-OS" and "Linux | A |
| `docs/adr/0018-jetson-uefi-direct-only.md:406` | -> auto-kexec SLM-OS" (seen on jetson-nano-2, Phase 3 Step 1b). | A |
| `docs/adr/0018-jetson-uefi-direct-only.md:410` | - Comments that record a measurement or root cause found on the kexec | A |
| `docs/adr/0018-jetson-uefi-direct-only.md:413` | marked as references at '2d6d4d01'. Every remaining kexec mention in | A |
| `docs/adr/0018-jetson-uefi-direct-only.md:416` | - Kexec can no longer be measured. K1-K3 of #1352 were the last kexec | A |
| `docs/adr/0018-jetson-uefi-direct-only.md:418` | - Kexec-only issues labelled 'kexec-sunset' (#564, #583, #657, #819, | A |
| `docs/adr/0018-jetson-uefi-direct-only.md:432` | section "Phase 2b"; R4 suite 10 UEFI + 10 kexec boots, golden tests 80 | A |
| `docs/adr/0018-jetson-uefi-direct-only.md:439` | - Removal: branch 'kexec-sunset/p2-kernel' (kernel and runtime), base | A |
| `docs/adr/0013-lua-in-the-kernel.md:26` | - Lua inherits the kernel's freestanding libc. Missing prototypes went unnoticed because upstream Lua was built with '-Wno-error': 'memchr' had no ... | A |
| `docs/adr/0002-uefi-model-delivery.md:45` | - The kexec path is unchanged: its table is empty, so '/boot/models' is | A |
| `docs/adr/0002-uefi-model-delivery.md:47` | *Note (2026-12-04, #1252):* Jetson kexec boot was removed | A |
| `docs/adr/0003-slm-gpu-graph.md:28` | A UEFI-direct session runs every token in the program. The CPU forward path stays as the reference for the goldens and as the fallback. After a ste... | A |
| `docs/adr/0003-slm-gpu-graph.md:30` | *Note (2026-12-04, #1252):* Jetson kexec boot was removed ([ADR 0018](0018-jetson-uefi-direct-only.md)), and the sentence about the per-op hybrid p... | A |
| `docs/reference/README.md:25` | 'tegra-l4t/', 'linux/', 'rpi/', 'circle/', 'uboot/', 'kexec/', 'tf-a/'. | G |
| `docs/perf/context-switch.md:13` | \| Jetson Orin Nano (jetson-nano-2) \| kexec (history) \| 88.0 ns \| | H |
| `docs/perf/context-switch.md:31` | raw files in '~/slmos-ref/derivatives/sunset-3/P6/g/' (kexec sunset P6, cell (g) row g02). It is the | H |
| `docs/perf/context-switch.md:32` | first UEFI-direct entry and starts the UEFI-direct series. The kexec | H |
| `docs/perf/context-switch.md:33` | baseline, its running total and the rows below were measured on kexec | H |
| `docs/perf/context-switch.md:47` | \| Jetson kexec (history) \| 88.0 ns \| 99.0 ns \| +11.0 ns (+12.5%) \| | H |
| `docs/perf/context-switch.md:57` | \| PR \| Change \| Jetson kexec before → after \| Pi 5 before → after \| Accepted by, and why \| | H |
| `docs/perf/context-switch.md:93` | are 'A-kexec-bench-{U-ae1399ba,P-c0612fa7}-{U,P}{1,2,3}-boot.txt'; | H |
| `docs/adr/0008-switch-in-window.md:78` | \| Reproducer \| QEMU (20 runs) \| Jetson kexec (x200, 3 boots) \| Jetson UEFI-direct (x200) \| pi-5-1 (x200, 3 boots) \| | A |
| `docs/adr/0008-switch-in-window.md:125` | fix head on kexec and UEFI-direct; if it still fails, #1238 splits from | A |
| `docs/adr/0009-el2-vhe.md:7` | Until April 2026 SLM-OS could not run on Jetson Orin Nano: the Tegra234 CBB firewall answered peripheral accesses with a RAS error that EL3 turns i... | A |
| `docs/adr/0009-el2-vhe.md:15` | - Jetson primary: read-modify-write of 'HCR_EL2' (ORs in E2H\|RW\|TGE), after the UEFI path has turned the EL2 MMU off; then disables the inherited... | A |
| `docs/design/slm-gpu-program.md:97` | was also the case after every kexec boot. | H |
| `docs/design/slm-gpu-program.md:158` | - A forced context reload left pending at the GR reset kept the TSG marked as on the engine (CHRAM 0xb8a, an MMU fault on an unbound instance block... | H |
| `docs/adr/README.md:25` | \| [0010](0010-kexec-vs-uefi-direct.md) \| Keep two Jetson boot paths, kexec from Linux and UEFI-direct \| superseded by [0018](0018-jetson-uefi-di... | A |
| `docs/adr/README.md:33` | \| [0018](0018-jetson-uefi-direct-only.md) \| Jetson boots UEFI-direct only; any other entry is refused (supersedes 0010; x86-64 kexec stays as a l... | A |
| `docs/deploy/x86-64-ssd.md:17` | \| x86-64 kexec from a running Linux \| [WIP, see 'docs/x86-64-gpu-inference-status.md' §4.2.k]; not yet a production deploy path \| | X |
| `docs/deploy/x86-64-ssd.md:177` | - 'docs/x86-64-gpu-inference-status.md': GPU / GSP / SEC2 bring-up on 'test-pc'; §4.2.k covers the WIP kexec path as an alternate deploy route | X |
| `docs/adr/0010-kexec-vs-uefi-direct.md:1` | # ADR 0010: keep two Jetson boot paths, kexec from Linux and UEFI-direct, selected at run time | A |
| `docs/adr/0010-kexec-vs-uefi-direct.md:5` | Superseded: Jetson now boots UEFI-direct only and refuses any other entry; x86-64 kexec stays as a lab-only harness. See [ADR 0018](0018-jetson-uef... | A |
| `docs/adr/0010-kexec-vs-uefi-direct.md:9` | SLM-OS first ran on Jetson Orin Nano by kexec from L4T Linux, which hands over at EL2 (ADR 0009, 'd37c1149' 2026-04-05). Linux has by then powered,... | A |
| `docs/adr/0010-kexec-vs-uefi-direct.md:11` | UEFI-direct boot was tracked as #26. April 2026 work (PRs #226, #239, #245) did not reach the shell; PR #1085 traced the remaining "RAS Uncorrectab... | A |
| `docs/adr/0010-kexec-vs-uefi-direct.md:15` | Both paths boot the same build: kexec loads 'slmos.elf', UEFI loads 'slmos.bin' ('docs/deploy/jetson-uefi-direct.md'). | A |
| `docs/adr/0010-kexec-vs-uefi-direct.md:17` | - **kexec:** 'scripts/jetson-kexec-slmos.sh', installed as 'slmos-kexec', holds GPU, XUSB and SMMU state across the handoff, starts the Linux GPU h... | A |
| `docs/adr/0010-kexec-vs-uefi-direct.md:21` | \| Consumer \| After kexec \| After UEFI-direct \| | A |
| `docs/adr/0010-kexec-vs-uefi-direct.md:24` | \| GPU MNIST, sched MLP, eviction Q-net, oplib ('slm_ffi.c ensure_bringup') \| Linux helper channels \| 'ga10b_cold_run()' from 'main.c', cold pipe... | A |
| `docs/adr/0010-kexec-vs-uefi-direct.md:30` | For x86-64, the bare-metal GRUB/multiboot2 build ('kernel/kernel-x86_64.ld', '0x100000') stays first-class. Two kexec variants link at '0x20000000'... | A |
| `docs/adr/0010-kexec-vs-uefi-direct.md:36` | - **Retire kexec once UEFI-direct worked.** Not done yet. Kexec is kept only as a fallback, and the intent is to retire it on Jetson and x86-64 (us... | A |
| `docs/adr/0010-kexec-vs-uefi-direct.md:37` | - **x86-64:** three kexec loaders were tried (multiboot2, elf-x86_64, bzImage); all were silent until '--console-serial' was added ('docs/x86-64-gp... | A |
| `docs/adr/0010-kexec-vs-uefi-direct.md:42` | - The two paths diverge in features: the SLM GPU program and cold-channel recovery exist only on UEFI-direct; a retest of the kexec SLM path was tr... | A |
| `docs/adr/0010-kexec-vs-uefi-direct.md:43` | - 'docs/deploy/jetson-uefi-direct.md' "What works" still says the sched and eviction GPU consumers need kexec helper channels; #1092 moved them to ... | A |
| `docs/adr/0010-kexec-vs-uefi-direct.md:44` | - 'docs/archive/setup/jetson-kexec.md' calls kexec the "primary deploy path". | A |
| `docs/adr/0010-kexec-vs-uefi-direct.md:48` | - 'eb094b73' PR #1085 (2026-11-03) "Jetson: boot SLM-OS directly from UEFI (#26)": 10/10 UEFI-direct boots on jetson-nano-2; kexec regression check... | A |
| `docs/adr/0010-kexec-vs-uefi-direct.md:51` | - x86-64: 'a91bc0e1' PR #264 (2026-04-17) "x86-64 kexec path: SEC2 unlock investigation + three-loader scaffolding + SLM-OS boots via kexec"; '2e06... | A |
| `docs/adr/0007-cross-cpu-coherency.md:35` | 7, kexec 0 of 10; NC 0 of 6. Next: 10+ runs with per-CPU deltas per build | A |
| `docs/adr/0007-cross-cpu-coherency.md:83` | NC kernel over kexec and 0.397 and 0.556 over UEFI-direct, ending 63 to | A |
| `docs/adr/0007-cross-cpu-coherency.md:85` | under the removal they executed 0.990 and 1.000 (kexec) and 0.955 and | A |
| `docs/adr/0007-cross-cpu-coherency.md:102` | 'NC_AXIS=OFF' and removal; Jetson NC on kexec, 'NC_AXIS=OFF' and removal | A |
| `docs/adr/0007-cross-cpu-coherency.md:109` | Jetson 5456 to 84 ns (kexec), 18008 to 66-102 ns (UEFI); IPC Pi 5 812 to | A |
| `docs/deploy/README.md:54` | \| Jetson Orin Nano \| SD card holds the deploy host (SD Linux), not SLM-OS \| ['jetson-uefi-direct.md'](jetson-uefi-direct.md) (UEFI-direct, image... | R |
| `docs/deploy/README.md:55` | \| x86-64 (test-pc) \| — \| ['x86-64-ssd.md'](x86-64-ssd.md) \| **Gap** (#TBD) \| UEFI disk image written to an SD card via SDWire; kexec-from-Linu... | X |
| `docs/deploy/jetson-uefi-direct.md:11` | a kexec from Linux, prints 'unsupported entry: Jetson boots UEFI-direct | R |
| `docs/deploy/jetson-uefi-direct.md:13` | halts. The kexec path that preceded it is recorded in | H |
| `docs/deploy/jetson-uefi-direct.md:14` | ['docs/archive/setup/jetson-kexec.md'](../archive/setup/jetson-kexec.md). | H |
| `docs/deploy/jetson-uefi-direct.md:498` | \| 'make test-jetson-uefi-layout' \| Structural checks on the Jetson ELF: early VBAR table, MMU-off arms, VA cleaning (no set/way), ImageBase == li... | H |
| `docs/deploy/jetson-uefi-direct.md:549` | attempts (then made after a kexec from Linux). | H |
| `docs/deploy/jetson-uefi-direct.md:687` | SLM-OS used I2C2's ids until #1235 (the kexec boot used until ADR 0018 | H |
| `docs/deploy/jetson-uefi-direct.md:801` | pipelines on the cold channel (before ADR 0018 the kexec path built them | H |
| `docs/deploy/jetson-uefi-direct.md:840` | channel. Before ADR 0018 it ran on a Linux helper's channel after kexec, | H |
| `docs/deploy/jetson-uefi-direct.md:841` | through a page-table writer for that inherited channel; both are gone. | H |
| `docs/deploy/jetson-uefi-direct.md:1050` | kexec and the UEFI path. The failure came from | H |
| `docs/deploy/jetson-uefi-direct.md:1070` | both read "off" from SLM-OS after kexec (the boot path used until | H |
| `docs/deploy/jetson-uefi-direct.md:1094` | ('xhci_portsc_neutral'). The kexec path ran the same code, which is | H |
| `docs/deploy/jetson-uefi-direct.md:1097` | port reports CCS=1, PED=0, speed 0 and PLS=Polling, so the kexec | H |
| `docs/deploy/jetson-uefi-direct.md:1119` | kexec path (removed in ADR 0018) the same change took it from 154 ms | H |
| `docs/deploy/jetson-uefi-direct.md:1120` | to 0.30 ms. The kexec sched and eviction helpers published v6 | H |
| `docs/deploy/jetson-uefi-direct.md:1128` | sentinel. It passed on kexec only because those slots sat in the | H |
| `docs/deploy/jetson-uefi-direct.md:1135` | kexec pool, removed in ADR 0018, was used only when the SASS fit | H |
| `docs/deploy/jetson-uefi-direct.md:1150` | The same code ran after kexec; nothing about it was UEFI-specific. | H |
| `docs/deploy/jetson-uefi-direct.md:1155` | the fan PWM (PWM3, '0x032a0000') has no clock (and after the kexec | H |
| `docs/deploy/jetson-uefi-direct.md:1168` | after UEFI (Linux's 11.03 MHz was seen after kexec); both need PFM 0. | H |
| `docs/deploy/jetson-uefi-direct.md:1202` | it as an orphan right after '__data_end'. The kexec path loaded it | H |
| `docs/deploy/jetson-uefi-direct.md:1221` | \| 'unsupported entry: Jetson boots UEFI-direct only (boot source: ...); halting' right after the banner \| The image was not started by UEFI throu... | R |
| `docs/evidence/nic-25/README.md:15` | \| ['slmos/c4/'](slmos/c4/) \| Robustness and boot paths: 10 cold and 10 warm boots, kexec refusal, operator link flaps, cable-absent boot, 'boot-c... | E |
| `docs/evidence/nic-25/PROGRESS.md:15` | \| kexec path \| Must not crash; refuses cleanly with a clear diagnostic (working is optional) \| | E |
| `docs/evidence/nic-25/PROGRESS.md:52` | \| C4 Robustness + boot paths \| ✅ PASSED 2026-12-01 (blind critic r2: SLM-OS >= Linux on every axis; operator flaps on 45909305 median 0.395 s vs ... | E |
| `docs/evidence/nic-25/PROGRESS.md:53` | \| C5 Tests + docs \| ✅ PASSED: regression audit (30 fixes fail on revert), all suites/builds green, docs complete. slmos-review R1-R3 findings all... | E |
| `docs/evidence/nic-25/PROGRESS.md:72` | - Real cause of the old POLLING.COMPLIANCE stall: **lead (3)**. With VDD_3V3_PCIE off ('c8 off supply', 'c8 up novreg') the link stops at LTSSM 0x0... | E |
| `docs/evidence/nic-25/PROGRESS.md:107` | - '/usr/local/bin/slmos-kexec' sha256 '3d5e1901...a245b'; backups '.pre-1029' '5ae4acb6...', '.pre-1057' 'bebe9e20...', '.prev' '34511c95...'. | E |
| `docs/evidence/nic-25/PROGRESS.md:108` | - systemd: 'slmos-autokexec.service', 'slmos-autokexec.target(.wants)'. extlinux labels 'primary', 'slmos' ('LINUX /boot/slmos.bin'), 'slmos-autoke... | E |
| `docs/evidence/nic-25/PROGRESS.md:115` | - 2026-11-30 (C4 iter 2): '\EFI\SLMOS\SLMOS.efi' now sha256 '44f5accb...0865fc' (2 writes, fsck clean); BootOrder changed from '0008,0001,0007,0009... | E |
| `docs/evidence/nic-25/final/slmos/final_image_c5e1e44e/raw/boot_console_slmos.txt:1122` | [ga10b-l2-early] UEFI-direct boot: no inherited GPU L2, flush before pmm_init skipped (#1207) | E |
| `docs/evidence/nic-25/final/slmos/final_image_c5e1e44e/raw/boot_console_slmos.txt:1328` | [INFO] xhci: inherited DCBAA probe skipped (ptr=0x0) | E |
| `docs/evidence/nic-25/final/slmos/final_image_c5e1e44e/raw/boot_console_slmos.txt:1333` | [INFO] xhci: inherited-slot probe leaving slot 1 EP0 untouched for adoption | E |
| `docs/evidence/nic-25/final/slmos/final_image_c5e1e44e/raw/boot_console_slmos.txt:1334` | [INFO] xhci: inherited-slot probe leaving slot 3 EP0 untouched for adoption | E |
| `docs/evidence/nic-25/final/slmos/final_image_c5e1e44e/raw/boot_console_slmos.txt:1335` | [INFO] xhci: inherited-slot scrub found no live slots | E |
| `docs/evidence/nic-25/final/slmos/final_image_c5e1e44e/raw/boot_console_slmos.txt:1350` | [INFO] usb_core: reusing inherited device address 1 after initial descriptor | E |
| `docs/evidence/nic-25/final/slmos/final_image_c5e1e44e/raw/boot_console_slmos.txt:1367` | [INFO] usb_core: reusing inherited device address 2 after initial descriptor | E |
| `docs/evidence/nic-25/final/slmos/final_image_c5e1e44e/raw/boot_console_slmos.txt:1380` | [INFO] xhci: hot-plug ready — waiting for USB device attach (see #309 for the re-plug requirement on kexec boots) | E |
| `docs/evidence/nic-25/final/slmos/final_image_45909305/raw/boot_console_slmos.txt:62` | [ga10b-l2-early] UEFI-direct boot: no inherited GPU L2, flush before pmm_init skipped (#1207) | E |
| `docs/evidence/nic-25/final/slmos/final_image_45909305/raw/boot_console_slmos.txt:268` | [INFO] xhci: inherited DCBAA probe skipped (ptr=0x0) | E |
| `docs/evidence/nic-25/final/slmos/final_image_45909305/raw/boot_console_slmos.txt:273` | [INFO] xhci: inherited-slot probe leaving slot 1 EP0 untouched for adoption | E |
| `docs/evidence/nic-25/final/slmos/final_image_45909305/raw/boot_console_slmos.txt:274` | [INFO] xhci: inherited-slot probe leaving slot 3 EP0 untouched for adoption | E |
| `docs/evidence/nic-25/final/slmos/final_image_45909305/raw/boot_console_slmos.txt:275` | [INFO] xhci: inherited-slot scrub found no live slots | E |
| `docs/evidence/nic-25/final/slmos/final_image_45909305/raw/boot_console_slmos.txt:290` | [INFO] usb_core: reusing inherited device address 1 after initial descriptor | E |
| `docs/evidence/nic-25/final/slmos/final_image_45909305/raw/boot_console_slmos.txt:307` | [INFO] usb_core: reusing inherited device address 2 after initial descriptor | E |
| `docs/evidence/nic-25/final/slmos/final_image_45909305/raw/boot_console_slmos.txt:320` | [INFO] xhci: hot-plug ready — waiting for USB device attach (see #309 for the re-plug requirement on kexec boots) | E |
| `docs/evidence/nic-25/slmos/c4/hw-plan.md:14` | \| 7 kexec ×3 \| ✅ 3/3 refused rc=-21, no EL3 exception, usb0 up \| 'raw/kexec_refusal.txt' \| | E |
| `docs/evidence/nic-25/slmos/c4/hw-plan.md:171` | ## 7. kexec-path regression check (count 3) | E |
| `docs/evidence/nic-25/slmos/c4/hw-plan.md:173` | Path A to SD Linux, then the standard kexec helper | E |
| `docs/evidence/nic-25/slmos/c4/hw-plan.md:174` | ('/usr/local/bin/slmos-kexec', after 'scp' of 'build/kernel/slmos.elf' to | E |
| `docs/evidence/nic-25/slmos/c4/hw-plan.md:177` | Per boot, log in 'raw/kexec.txt': the 'rj45:' boot line, 'rtldiag' and | E |
| `docs/evidence/nic-25/slmos/c4/boot-config.md:14` | - '/usr/local/bin/slmos-kexec' sha256 '3d5e1901...a245b' (unchanged). | E |
| `docs/evidence/nic-25/slmos/c4/boot-config.md:50` | synced) for the kexec regression; '/root/kexec-25c4*.log' are its logs. | E |
| `docs/evidence/nic-25/slmos/c4/boot-config.md:60` | - kexec SLM-OS from SD Linux: 'slmos-kexec /root/slmos-25c4.elf' | E |
| `docs/evidence/nic-25/slmos/c5/regression-audit.md:28` | \| Distinct guard codes (-21 kexec vs -20 not powered; #1235 lesson) \| 'test_c8_guard.c' \| 'pcie_c8_mmio_check' returns 'REFUSED_NOT_POWERED' on ... | E |
| `docs/evidence/nic-25/slmos/c5/issue-25-body.md:3` | Native Ethernet on the Jetson Orin Nano Super Developer Kit under **UEFI-direct boot**: the onboard RJ45 carries DHCP, ping, the multi-session TCP ... | E |
| `docs/evidence/nic-25/slmos/c5/issue-25-body.md:9` | **Root cause of the old link-training stall (April, kexec path):** the endpoint was running without its supply. With 'VDD_3V3_PCIE' (AON GPIO PAA.0... | E |
| `docs/evidence/nic-25/slmos/c5/issue-25-body.md:56` | - ✅ kexec boot refuses the RJ45 cleanly (-21, 3/3); 'usb0' keeps working | E |
| `docs/evidence/nic-25/slmos/c5/issue-25-body.md:73` | - ⏸️ RJ45 after kexec (refused by design; working is optional) | E |
| `docs/fact-sheets/boot.md:52` | - **Jetson kexec boot** — removed (ADR 0018, #1252). Jetson boots UEFI-direct only, and USB and RJ45 networking, GPU compute and the camera are bro... | H |
| `docs/fact-sheets/components.md:18` | \| EL0 hardware verification \| ✅ 'usertest', 'mmaptest', 'userelf' shell verbs \| ✅ verified on pi-5-2 (under both coop and HW preempt) \| ✅ verif... | H |
| `docs/fact-sheets/gpu-inference.md:28` | \| Operator toggle surface \| — \| — \| 'gpu use inference on/off' (master), 'model use-gpu <name> on/off' (per-model), 'gpu use sched on/off' (ai_... | H |
| `docs/fact-sheets/gpu-inference.md:34` | - **Jetson kexec channel inherit** — removed (ADR 0018, #1252). SLM-OS brings GA10B up from cold and creates its own channel on every boot (#1088);... | H |
| `docs/fact-sheets/ipc.md:3` | Message routing, pub/sub, shared buffers, priority-inheritance mutexes. | G |
| `docs/fact-sheets/ipc.md:26` | \| Priority-inheritance mutex \| ✅ (mutex.h) \| Same \| Same \| Same \| | G |
| `CLAUDE.md:134` | # x86-64 kexec paths (lab-only GPU research harness until #185, ADR 0018; | X |
| `CLAUDE.md:135` | # Linux→SLM-OS handoff — for SEC2 unlock inheritance; not used on Jetson): | X |
| `CLAUDE.md:136` | make kernel-kexec PLATFORM=X86_64     # Multiboot2 kexec build (linked at 0x20000000) | X |
| `CLAUDE.md:138` | make kexec-verify PLATFORM=X86_64     # 29-check structural validator for all 3 x86 builds | X |
| `CLAUDE.md:139` | make kexec-deploy PLATFORM=X86_64     # scp ELF to test-pc + fire kexec (mb2 mode) | X |
| `CLAUDE.md:140` | # See docs/x86-64-gpu-inference-status.md §4.2.k for kexec investigation trail. | X |
| `CLAUDE.md:225` | **Exceptions Masked at Entry:** 'boot.S' masks all exceptions ('msr daifset, #0xF') as the first instruction at 'primary_cpu', before stack setup o... | H |
| `CLAUDE.md:227` | **UART LSR Barrier:** 'uart_tegra.c' issues 'dsb sy' before each UARTC LSR (Line Status Register) read. Without it a speculative MMIO read returned... | H |
| `CLAUDE.md:229` | **SPAN/PAN Boot Invariant (#1079, #29):** The Jetson block in 'boot.S' sets SCTLR.SPAN and clears PSTATE.PAN on the boot CPU. UEFI-direct already e... | H |
| `CLAUDE.md:237` | ### History (kexec, removed in ADR 0018) | H |
| `CLAUDE.md:239` | Jetson booted by kexec from L4T Linux until ADR 0018 (#1252). Issues specific to that path, kept as one-line history: | H |
| `CLAUDE.md:241` | - **nvgpu RAS error (#9):** stale GPU DMA left by Linux's nvgpu made TF-A power off the CPU core; the kexec helper runtime-PM suspended the GPU fir... | H |
| `CLAUDE.md:242` | - **Stale interrupts, UART LSR, SPAN/PAN (#1079):** first seen after kexec; the fixes stay as the boot invariants above. | H |
| `CLAUDE.md:243` | - **GPU L2 stale dirty lines (#1207):** nvgpu's dirty GA10B L2 lines were written back over PMM free-list heads at the first L2 flush; 'ga10b_kexec... | H |
| `CLAUDE.md:244` | - **Cluster 1 at 115.2 MHz (#1053):** kexec offlined CPUs 1-5 and cluster 1 dropped to the NDIV floor (~12x slower); the NDIV sync above came from it. | H |
| `CLAUDE.md:245` | - **Camera and RJ45 after kexec:** RCE rejected 'CH_SETUP' with status=130 (#1296, cause never established), and the RJ45 was always refused (-21). | H |
| `CLAUDE.md:251` | **Working approach (first reached in April 2026 through a kexec from Linux; UEFI-direct since #26):** | H |
| `CLAUDE.md:389` | In-tree citations use the form '~/slmos-ref/<vendor>/<filename>:<line>'. Vendor folders: 'nvidia/', 'nouveau/', 'mesa/', 'hailo/', 'tegra-l4t/', 'l... | G |
| `docs/evidence/nic-25/slmos/c4/bundle.json:28` | "kexec_refusal_clean": { | E |
| `docs/evidence/nic-25/slmos/c4/raw/kexec_refusal.txt:1` | kexec 1 | E |
| `docs/evidence/nic-25/slmos/c4/raw/kexec_refusal.txt:6` | [WARN] rtldiag: refused: kexec boot (C8 is brought up only after a UEFI-direct boot); no C8 register access made (rc=-21) | E |
| `docs/evidence/nic-25/slmos/c4/raw/kexec_refusal.txt:11` | [WARN] pcietrain: refused: kexec boot (C8 is brought up only after a UEFI-direct boot); no C8 register access made (rc=-21) | E |
| `docs/evidence/nic-25/slmos/c4/raw/kexec_refusal.txt:15` | kexec 2 | E |
| `docs/evidence/nic-25/slmos/c4/raw/kexec_refusal.txt:18` | [WARN] rj45: kexec boot: RJ45 (RTL8168 on PCIe C8) not started, it needs a UEFI-direct boot; no C8 access made (rc=-21) | E |
| `docs/evidence/nic-25/slmos/c4/raw/kexec_refusal.txt:32` | kexec 3 | E |
| `docs/evidence/nic-25/slmos/c4/raw/kexec_refusal.txt:35` | [WARN] rj45: kexec boot: RJ45 (RTL8168 on PCIe C8) not started, it needs a UEFI-direct boot; no C8 access made (rc=-21) | E |
| `kernel/CLAUDE.md:151` | **Context-switch cost ledger:** a change to 'kernel/sched/', the context switch or the task lifecycle adds a row to 'docs/perf/context-switch.md' (... | H |
| `kernel/CLAUDE.md:492` | ## x86-64 LAPIC post-kexec gotcha (April 2026) | X |
| `kernel/CLAUDE.md:501` | - **Kexec from Linux with x2APIC enabled:** Linux's | X |
| `kernel/CLAUDE.md:520` | PCH on recent Intel boards disables PIT channel 2 post-kexec and | X |
| `kernel/CLAUDE.md:570` | and SLM-OS post-kexec. That conclusion was based on **reading the | X |
| `kernel/CLAUDE.md:610` | the next post-kexec attempt — CPUCTL drops from 0x20 to 0x00. The | X |
| `kernel/CLAUDE.md:822` | the halt persisted with it fixed (3 of 20 Jetson kexec suite boots, before | H |
| `kernel/CLAUDE.md:832` | tick. **#1207 on Jetson kexec (history, path removed in ADR 0018).** On | H |
| `kernel/CLAUDE.md:833` | jetson-nano-2 kexec suite boots, listed free heads were zeroed 0x100000 | H |
| `kernel/CLAUDE.md:835` | where the inherited channel's first L2 flush ran. The inference (not | H |
| `kernel/CLAUDE.md:837` | Linux's nvgpu freed before the kexec; 'ga10b_kexec_l2_flush_early()' ran | H |
| `kernel/CLAUDE.md:838` | that flush before 'pmm_init' until the kexec path was removed. A | H |
| `kernel/CLAUDE.md:879` | heap (kexec-tools placed it in the first free pages after the image on | H |
| `kernel/CLAUDE.md:880` | the Jetson kexec path that ADR 0018 removed; UEFI leaves the Jetson DTB | H |
| `kernel/CLAUDE.md:913` | - Coalescing enables larger allocations (run with the order-0 list drained; a Jetson kexec boot, removed in ADR 0018, had ~100 free single pages, w... | H |
