# P5 (docs) — touched files and remaining grep hits

Kexec sunset Phase 3 (#1252), branch `kexec-sunset/p5-docs`, base
`2d6d4d0193b18db9e38deb6b1190cb0f30959ee2`. Matches ADR 0018
(`docs/adr/0018-jetson-uefi-direct-only.md` on `kexec-sunset/p1-adr`).
`kexec-sunset/p2-kernel` was not on origin while this was written, so
the docs follow `step0-decisions.md` (D1-D7) and the base code for names.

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
| `docs/benchmarks.md:839-856`, `docs/cross-platform-inference-bench.md:126-131` | `<!-- P6(g) pending -->` markers, old figures kept (list below); cross-platform capture procedure (:126-131) rewritten for `jetson-uefi-deploy.sh --session` |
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
| `kernel/src/help.c` | Base lines :1191 (`gpu use` producers `gpu-kernel-sched-mlp.c` / `--preserve-for-kexec`), :1253 (IMX219 "held across kexec by slmos-kexec") and :1354 (`nvgpu prepare` "slmos-kexec helper" runtime-suspend) rewritten or removed; also model GPU decision, bpmp, `gpu use inference/sched`, hspdiag, imx219 prerequisites, `nvgpu cold` usage/footer, pcietrain/rtl/rtldiag -21 ("when not booted through UEFI (-21)"), xhci. Help entries of P2's E3 verbs untouched |
| `kernel/src/shell_sys.c` | `cmd_xhci` comment and string (base :5280 "check slmos-kexec" is gone): `xhci: not live (XUSB cold bring-up incomplete? see the xusb-cold boot lines)`; the `bpmp pcie` comment no longer names `slmos-kexec` |
| `docs/archive/setup/jetson-kexec.md`, `docs/archive/setup/jetson-helper-setup.md` | Moved, archive note |
| `docs/deploy/jetson-uefi-direct.md` | See §6.2; works table, RJ45/XUSB/camera/GA10B/sched/oplib sections describe the cold channel only; `nvgpu weights-pool smoke` row removed; findings 4/13/15/17 as history; troubleshooting rows for `unsupported entry`, EL3, -21 |
| `docs/deploy/README.md` | Jetson and x86 rows |
| `docs/jetson-boot.md` | Rewritten |
| `docs/lab-operations.md` | See §6.2 |
| `docs/architecture.md`, `docs/setup.md`, `docs/testing.md` | See §6.2 |
| `docs/fact-sheets/{boot,gpu-inference,README,testing,networking,shell,memory,components}.md` | UEFI-direct facts (§3.3); networking/shell guard codes; NC uses; EL0 row |
| `docs/gpu.md`, `docs/gpu-compute.md`, `docs/demo.md`, `docs/building.md`, `docs/getting-started.md` | §3.3 |
| `docs/benchmarks.md` | Platform status "Hardware verified (UEFI-direct boot)"; P6(g) markers; infer-stress heading and outlier note say kexec boot (removed); GPU fast-path sentence |
| `docs/cross-platform-inference-bench.md` | P6(g) markers on the Jetson TBD rows; capture procedure via `--session`; GPU/CBB sentence; energy note |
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
| `docs/archive/structural/sunset-3/P5/touched.md` | This file |

## P6 (g) pending rows

All measured on the kexec path at 1344 MHz CPU / 25 W (nvpmodel), on the
kernel of the time; P6 (g) re-measures them on the integrated production
image at the UEFI default clocks (CPU 1728 MHz, EMC floor 3199 MHz).

| Where | Command | Model / workload | Metric | Board |
|---|---|---|---|---|
| `docs/benchmarks.md:176` | `bench context` | — | context switch, ns (3,601) | Jetson |
| `docs/benchmarks.md:177` | `bench ipc` | — | IPC round trip, ns (60) | Jetson |
| `docs/benchmarks.md:178-179` | `bench shared` | — | shared-buffer write / read GB/s (35.1 / 68.8) | Jetson |
| `docs/benchmarks.md:180` | `bench irq` | — | IRQ latency, µs (3.7) | Jetson |
| `docs/benchmarks.md:181`, `:603`, `:906` | `model bench mnist` | MNIST FP32, CPU (Rust + NEON), pre-#56 build | mean latency, ms (0.746) | Jetson |
| `docs/benchmarks.md:396-401` | `bench sched-policy --workload mixed --all`, 3 runs, median | heuristic, ai_mlp synthetic/real, ai_ppo synthetic/real, ai_xgb | DL-miss %, latency p50/p99, fairness, throughput | jetson-nano-1 |
| `docs/benchmarks.md:756` block | `model profile on; model bench mnist 100; model profile show` | MNIST, PMU columns | per-op µs (Conv 1,990 etc.), total 4,181 µs | Jetson |
| `docs/benchmarks.md:841` block | `bench infer-stress N [iters]`, N=1..16, batching OFF/ON, batch_size 8, timeout 5000 µs | MNIST, CPU | per-iter min/avg/max, req/s (≈4.2 ms, ≈239 req/s) | jetson-nano-1 |
| `docs/benchmarks.md:902-904` | as rows 176-177; boot time to `slmos>` | — | CS 3.601 µs, IPC 60 ns, boot to shell ~3 s | Jetson |
| `docs/cross-platform-inference-bench.md:70-72` | the doc's capture procedure (`model bench`) | MNIST FP32 / FP16 / INT8 | latency (TBD; no old figure) | Jetson |
| `docs/cross-platform-inference-bench.md:99` | the doc's capture procedure | energy row | energy per inference (TBD) | Jetson |

## Grep at head

`grep -rniE 'kexec|slmos-kexec|helper channel|inherit' docs CLAUDE.md kernel/CLAUDE.md runtime/CLAUDE.md kernel/src/help.c --exclude-dir=archive`

Key:

- **X** (130 hits): x86 harness: the x86-64 kexec loader stays as a lab-only GPU research harness (ADR 0018, #185)
- **G** (40 hits): generic use (priority inheritance, inherited firmware/link state, the ~/slmos-ref kexec/ folder), not the Jetson kexec path
- **H** (158 hits): history of the removed Jetson kexec path, labelled as such (ADR 0018)
- **B** (244 hits): history: the doc carries a history banner naming ADR 0018 (investigation record / historical design)
- **E** (59 hits): evidence record (raw captures, measurement notes); not edited
- **A** (30 hits): docs/adr/ is P1's (ADR 0010 superseded by ADR 0018, other ADRs record history)
- **R** (5 hits): the D5 refusal: a kexec from Linux is named as an example of an unsupported entry
- **P3** (2 hits): testing.md known-failures table, owned by P3 (D6.1)

| Hit | Text | Why it stays |
|---|---|---|
| `docs/lab-operations.md:79` | **Board-side kexec leftovers.** The kexec path was removed from the tree | H |
| `docs/lab-operations.md:82` | to their recorded state): '/usr/local/bin/slmos-kexec*', the | H |
| `docs/lab-operations.md:83` | 'slmos-autokexec' systemd units (enabled), the extlinux entry | H |
| `docs/lab-operations.md:84` | "Linux -> auto-kexec SLM-OS" (and "SLM-OS" on 'jetson-nano-2'), | H |
| `docs/lab-operations.md:101` | \| microSD \| 64 GB, 15-partition JetPack layout, 'root=/dev/mmcblk0p1'. extlinux default: 'primary kernel' (other entries: kexec leftovers, above) \| | H |
| `docs/lab-operations.md:118` | \| microSD \| 238 GB, 15-partition JetPack layout, 'root=/dev/mmcblk0p1'. extlinux default: 'primary kernel' (other entries: kexec leftovers, above... | H |
| `docs/uart-hardware.md:238` | speculative MMIO reads can return stale values (first seen after a kexec | H |
| `docs/getting-started.md:67` | 'tegra-l4t/', 'linux/', 'rpi/', 'circle/', 'uboot/', 'kexec/', | G |
| `docs/getting-started.md:208` | - Priority inheritance mutexes | G |
| `docs/pi5-baremetal-status.md:61` | \| Priority Inheritance Mutex \| 7 \| 0 \| 0 \| 7 \| | G |
| `docs/jetson-boot.md:89` | kexec from Linux, prints | H |
| `docs/jetson-boot.md:227` | The image was not started through the EFI stub (for example a kexec from | R |
| `docs/jetson-boot.md:271` | - 'docs/archive/setup/jetson-kexec.md' — the kexec-from-Linux path used until ADR 0018 (history) | H |
| `docs/shell.md:152` | \| 'cpu ndiv <9-135>' \| Jetson only, diagnostic (#1204). Writes the same NDIV to every core's CPU clock request register (MHz = 12.8 x NDIV: 105 =... | H |
| `docs/shell.md:837` | 'model load', etc.) serialize on a priority-inheriting mutex so two | G |
| `docs/shell.md:957` | serialized with a priority-inheriting mutex so TCP clients can't race | G |
| `docs/jetson-cbb-report.md:14` | > reached Jetson through a kexec from Linux. Jetson now boots UEFI-direct | B |
| `docs/jetson-cbb-report.md:19` | > Statements about kexec, Linux helpers and inherited state below are | B |
| `docs/jetson-cbb-report.md:150` | a kexec from Linux, whose 'HVC_SOFT_RESTART' preserves EL2; that path | B |
| `docs/jetson-cbb-report.md:175` | \| Tegra XHCI host \| '0x03610000' \| ✅ Reachable once XUSB is powered \| Used by the Jetson USB CDC-ECM path (#266): SLM-OS powers XUSB through BP... | B |
| `docs/jetson-cbb-report.md:194` | the kexec teardown. The original text, kept as history: | B |
| `docs/jetson-cbb-report.md:197` | > Power Management Processor after kexec. Practical effects: | B |
| `docs/jetson-cbb-report.md:200` | GPU clock, etc.) — must inherit whatever Linux left enabled. | B |
| `docs/jetson-cbb-report.md:206` | up before kexec*, and any feature that needs dynamic clock or power | B |
| `docs/jetson-cbb-report.md:220` | \| **GPU inference** \| 🟢 Cold bring-up and SLM-OS's own channel on every boot (#1088); first shown post-kexec on a Linux-created channel (2026-04-... | B |
| `docs/jetson-cbb-report.md:224` | \| **USB** \| 🟢 Shipped for the validated Jetson USB networking path; broader follow-on work open (#384, #385, #386, #387) \| USB is not CBB-blocke... | B |
| `docs/jetson-cbb-report.md:242` | loaded and healthy (ga10b_bringup inherit path, PR #256). | B |
| `docs/jetson-cbb-report.md:266` | - **The doorbell isn't at '0x800000'.** GA10B inherits the TU104 | B |
| `docs/jetson-cbb-report.md:291` | AMPERE_COMPUTE_B subch 1 fix from NVK, the helper's pre-kexec | B |
| `docs/jetson-cbb-report.md:299` | ### Why the inherit approach was used (history) | B |
| `docs/jetson-cbb-report.md:301` | The inherit path (PR #256) was the pattern for Jetson until the cold | B |
| `docs/jetson-cbb-report.md:309` | in DRAM (wire v2). After kexec, SLM-OS writes GP_PUT in DRAM and | B |
| `docs/jetson-cbb-report.md:363` | kexec'd code" — it boots directly and gets whatever CBB permissions | B |
| `docs/jetson-cbb-report.md:368` | - Direct UEFI boot, eliminates the Linux-kexec indirection. | B |
| `docs/jetson-cbb-report.md:390` | permissions are inherited by the guest. | B |
| `docs/jetson-cbb-report.md:477` | NVIDIA's position is that kexec / bare-metal-on-Jetson is | B |
| `docs/jetson-cbb-report.md:513` | including the April 17 channel-inherit work. | B |
| `docs/jetson-cbb-report.md:521` | - [kexec on the Jetson not working (CBB errors)](https://forums.developer.nvidia.com/t/kexec-on-the-jetson-not-working-cbb-errors/275207) | B |
| `docs/jetson-pcie-investigation.md:4` | > Jetson booted through a kexec from Linux. ADR 0018 (#1252) removed that | B |
| `docs/jetson-pcie-investigation.md:6` | > names ('slmos-kexec', the GPU channel helpers, the noshutdown and | B |
| `docs/jetson-pcie-investigation.md:20` | "Onboard RJ45"). On a kexec boot the RJ45 is refused by design | B |
| `docs/jetson-pcie-investigation.md:21` | ('PCIE_C8_REFUSED_KEXEC', -21): SLM-OS does not bring C8 up after | B |
| `docs/jetson-pcie-investigation.md:24` | **What the cause was.** The April 2026 attempts (kexec path) stalled at | B |
| `docs/jetson-pcie-investigation.md:43` | clock gating during kexec, then an endpoint firmware wedge) were each | B |
| `docs/jetson-pcie-investigation.md:105` | kexec refusal). | B |
| `docs/jetson-pcie-investigation.md:175` | ### Guard, access bracket and kexec | B |
| `docs/jetson-pcie-investigation.md:187` | \| -21 \| 'PCIE_C8_REFUSED_KEXEC' \| not a UEFI-direct boot (every kexec boot) \| | B |
| `docs/jetson-pcie-investigation.md:201` | On a kexec boot the boot hook, 'c8 up', 'pcietrain', 'rtldiag' and | B |
| `docs/jetson-pcie-investigation.md:202` | 'rtl' all refuse with -21 before any register access (C4: 3 of 3 kexec | B |
| `docs/jetson-pcie-investigation.md:203` | boots refused cleanly, 'docs/evidence/nic-25/slmos/c4/raw/kexec_refusal.txt'). | B |
| `docs/jetson-pcie-investigation.md:280` | ## History: the kexec-path investigation (April 2026) | B |
| `docs/jetson-pcie-investigation.md:282` | Everything below describes the kexec path in April 2026: Linux booted, | B |
| `docs/jetson-pcie-investigation.md:283` | then 'slmos-kexec' into SLM-OS, which tried to use the root complex | B |
| `docs/jetson-pcie-investigation.md:289` | - "BPMP clock gating during kexec" (17-25 April): correct as an | B |
| `docs/jetson-pcie-investigation.md:290` | observation (C8 is torn down by the time SLM-OS runs after kexec), and | B |
| `docs/jetson-pcie-investigation.md:291` | the reason SLM-OS refuses the RJ45 on kexec boots. | B |
| `docs/jetson-pcie-investigation.md:299` | gating during kexec**, not the CBB firewall: Linux's 'pex2_c8_core' | B |
| `docs/jetson-pcie-investigation.md:301` | what SLM-OS saw post-kexec. User-space mitigations (refcount bumps, | B |
| `docs/jetson-pcie-investigation.md:302` | runtime-PM override, 'mrq_rate_locked') did not survive the kexec | B |
| `docs/jetson-pcie-investigation.md:342` | NULL, 'device_shutdown()' during kexec is a no-op for this driver. | B |
| `docs/jetson-pcie-investigation.md:343` | The RC hardware state therefore **survives** the kexec transition. | B |
| `docs/jetson-pcie-investigation.md:345` | #### 3. From SLM-OS at EL2 post-kexec, every PCIe MMIO read returns 0xFFFFFFFF | B |
| `docs/jetson-pcie-investigation.md:360` | Since (2) shows the RC state is preserved through kexec, and (1) | B |
| `docs/jetson-pcie-investigation.md:361` | shows the RC is alive in the moment before kexec, and (3) shows the | B |
| `docs/jetson-pcie-investigation.md:369` | - **The slmos-kexec '.shutdown'-skip hack** — the shutdown doesn't | B |
| `docs/jetson-pcie-investigation.md:425` | SLM-OS at EL2 post-kexec (same MMIO addresses): | B |
| `docs/jetson-pcie-investigation.md:443` | a kexec-based workflow. | B |
| `docs/jetson-pcie-investigation.md:458` | '0xffffffff'. The same symptom SLM-OS sees post-kexec. | B |
| `docs/jetson-pcie-investigation.md:464` | 3. **Pre-kexec clock ref bump does NOT survive.** Tested: | B |
| `docs/jetson-pcie-investigation.md:468` | - 'kexec -e' | B |
| `docs/jetson-pcie-investigation.md:469` | - SLM-OS post-kexec still reads APPL = '0xffffffff' | B |
| `docs/jetson-pcie-investigation.md:471` | Something in the kexec shutdown path (BPMP firmware or TF-A SMC | B |
| `docs/jetson-pcie-investigation.md:486` | Post-kexec, SLM-OS's 'rtldiag' still shows APPL = '0xffffffff', | B |
| `docs/jetson-pcie-investigation.md:496` | what gates the clock during the kexec transition. No Linux-side | B |
| `docs/jetson-pcie-investigation.md:530` | caps it there. Nothing in the kexec path needs to "retrain to Gen1" | B |
| `docs/jetson-pcie-investigation.md:545` | 5. 'slmos-kexec /root/slmos.elf'. | B |
| `docs/jetson-pcie-investigation.md:548` | post-kexec symptom. | B |
| `docs/jetson-pcie-investigation.md:551` | pre-kexec does not change anything about the post-kexec MMIO | B |
| `docs/jetson-pcie-investigation.md:569` | Inherited from #190 ('kernel/drivers/bpmp.c', 455 LOC, deleted in | B |
| `docs/jetson-pcie-investigation.md:579` | (which on some kexec boots escalated to a TF-A RAS Uncorrectable | B |
| `docs/jetson-pcie-investigation.md:594` | 'linux-tegra-ivc.c' was not implemented. A post-kexec BPMP keeps | B |
| `docs/jetson-pcie-investigation.md:596` | hot kexec; 11729 on a cold boot) and will silently discard frames | B |
| `docs/jetson-pcie-investigation.md:606` | SLM-OS boot log on jetson-nano-1 (after slmos-kexec from Linux, | B |
| `docs/jetson-pcie-investigation.md:765` | pre-kexec, then restoring. | B |
| `docs/jetson-pcie-investigation.md:811` | Separately, tested a **Linux pre-kexec unbind** to force a true | B |
| `docs/jetson-pcie-investigation.md:815` | # On jetson-nano-1 Linux, before kexec: | B |
| `docs/jetson-pcie-investigation.md:819` | slmos-kexec /root/slmos.elf | B |
| `docs/jetson-pcie-investigation.md:831` | state by Linux kexec" as the cause. The endpoint gets a true VDD | B |
| `docs/jetson-pcie-investigation.md:895` | - **Crash-kernel path ('kexec -p' + sysrq-c)** — skips | B |
| `docs/testing.md:211` | \| 'known-failures-jetson-1109.txt' \| Jetson, kexec \| 10 (11 in the 'test_slm_uptime_us' window, #1124) \| | P3 |
| `docs/testing.md:212` | \| 'known-failures-jetson-uefi-1109-1231.txt' \| Jetson, UEFI-direct \| 10 (11 in that window), the same entries as the kexec list \| | P3 |
| `docs/testing.md:345` | ('cmdline.txt'), but the Jetson boot paths of the time (kexec, removed | H |
| `docs/testing.md:347` | the board (the installed kexec helper and the ESP boot entry), which run | H |
| `docs/testing.md:579` | #### Unit Tests: Inherited Priority (#1103) | G |
| `docs/testing.md:583` | \| test_inherited_priority_is_floor_on_recompute \| 'pi_priority' is a floor on every recompute; a deadline boost above it still wins \| | G |
| `docs/testing.md:587` | \| test_ai_priority_action_skipped_while_inheriting \| An AI decision on a borrowed priority sets no level and traces log the task's own priority, ... | G |
| `docs/testing.md:690` | Validates the priority-inheriting mutex implementation. Tests run via Unity framework. | G |
| `docs/testing.md:872` | \| test_coalesce_with_lone_free_pages \| The first proof with eight free single pages on the order-0 list (the state Jetson kexec boots left, #1109... | H |
| `docs/testing.md:880` | merge with. A Jetson kexec boot (removed in ADR 0018) had about a hundred | H |
| `docs/testing.md:882` | inherited GPU state); QEMU has none and Pi 5 one. That is why both proofs | H |
| `docs/testing.md:883` | failed on every Jetson kexec suite boot (two of the #1109 known failures) | H |
| `docs/security.md:64` | firmware's DTB has none; kexec-tools wrote 8 B on the Jetson kexec | H |
| `docs/ssh.md:169` | kexec boot that ADR 0018 removed, + Pi 5 tryboot), proven by 'sshd fingerprint' returning the same value | H |
| `docs/platform-abstraction.md:229` | managed RAM (kexec-tools, on the Jetson kexec path removed in ADR 0018, | H |
| `docs/pi5-pcie1-registers.md:84` | **SLM-OS inherits a trained link** — VideoCore firmware performs reset, | G |
| `docs/pi5-pcie1-registers.md:86` | fine; writing to it is not part of the inherited model. | G |
| `docs/pi5-pcie1-registers.md:167` | overwriting them would break the inherited state. | G |
| `docs/building.md:260` | 'make check-braces' configures, the x86-64 kexec and bzImage variants, and | X |
| `docs/building.md:466` | Each kernel variant ('build/kernel', 'kernel-kexec', 'kernel-bzimage', | X |
| `docs/building.md:713` | entry, such as a kexec from Linux or an extlinux entry, halts at | R |
| `docs/demo.md:204` | instance inherits the '/sensors/data' subscription without any messages being | G |
| `docs/demo.md:278` | The demo was blocked on Jetson by a RAS Uncorrectable Error after kexec from | H |
| `docs/demo.md:280` | a property of the kexec path, which ADR 0018 removed; a UEFI-direct boot | H |
| `docs/gpu.md:10` | complete. Until ADR 0018 the channel was inherited from Linux through a | H |
| `docs/gpu.md:11` | kexec hand-off; the April 2026 notes below were written on that path. | H |
| `docs/gpu.md:15` | > after a kexec from Linux, now on the cold channel). The dispatch architecture uses 'REPORT_SEMAPHORE_EXECUTE' (Volta+ | H |
| `docs/future-work.md:209` | since ADR 0018), and first worked after kexec on channels Linux's nvgpu | H |
| `docs/future-work.md:215` | 3. pi_mutex sleep queue — replaces single-CPU contended livelock on the priority-inheritance path | G |
| `docs/work-stealing-bench.md:98` | Measured on the kexec boot from L4T (the Jetson boot path until ADR 0018). | H |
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
| `docs/jetson-tcu.md:11` | > (it was first shown to survive a kexec from Linux, the boot path removed in ADR 0018). | H |
| `docs/jetson-tcu.md:163` | (Original April 2026 hypothesis, later disproved: SPE keeps running.) When 'kexec' executes, Linux shutdown likely stops or resets SPE firmware, le... | H |
| `docs/jetson-tcu.md:240` | ### 2. Boot via U-Boot Instead of kexec | H |
| `docs/jetson-tcu.md:242` | U-Boot may preserve SPE state better than kexec. Worth investigating if TCU is needed. (Superseded: TCU works, and Jetson now boots UEFI-direct onl... | H |
| `docs/jetson-camera-nvcsi-driver-notes.md:4` | > kexec from Linux. ADR 0018 (#1252) removed that path; Jetson boots | B |
| `docs/jetson-camera-nvcsi-driver-notes.md:6` | > (#1235). Statements about post-kexec state are history. | B |
| `docs/jetson-camera-nvcsi-driver-notes.md:448` | - **Whether RTCPU firmware is already loaded post-kexec.** L4T | B |
| `docs/jetson-camera-nvcsi-driver-notes.md:450` | during Linux boot. If SLM-OS pursues Option B, it inherits a | B |
| `docs/jetson-camera-nvcsi-driver-notes.md:451` | running RTCPU only when kexec preserves it; otherwise SLM-OS | B |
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
| `docs/jetson-camera-imx219-driver-notes.md:143` | kexec path Linux had left XCLR low). | H |
| `docs/jetson-camera-imx219-driver-notes.md:149` | inherits an already-running sensor from Linux, this delay is | H |
| `docs/jetson-camera-imx219-driver-notes.md:368` | UEFI-direct boot, and also after the removed kexec boot); SLM-OS does not own a | H |
| `docs/jetson-camera-imx219-driver-notes.md:466` | belong to the controller at '0x0c240000'. That worked after kexec only | H |
| `docs/jetson-camera-imx219-driver-notes.md:517` | (On the removed kexec path it did nothing, because a cold run would have | H |
| `docs/jetson-camera-imx219-driver-notes.md:559` | edge (the removed kexec path found it low, left so by Linux). | H |
| `docs/jetson-camera-imx219-driver-notes.md:562` | the cold sequence above (on the removed kexec path it ran | H |
| `docs/jetson-camera-imx219-driver-notes.md:646` | after the removed kexec boot), and extperiph1, VI, NVCSI, NVCSILP and both power domains | H |
| `docs/jetson-camera-imx219-driver-notes.md:701` | **Locking.** The session carries a sleeping, priority-inheriting | G |
| `docs/jetson-camera-imx219-driver-notes.md:820` | if the regulators are board-strapped "always on" then the inherit- | G |
| `docs/jetson-camera-imx219-driver-notes.md:821` | from-Linux model is safe even after kexec. | H |
| `docs/jetson-camera-imx219-driver-notes.md:856` | 6. After Linux kexec hands off to SLM-OS with the camera *not* | H |
| `docs/jetson-camera-imx219-driver-notes.md:862` | which case applies requires either a kexec-time GPIO snapshot or | H |
| `docs/jetson-camera-imx219-driver-notes.md:865` | bring-up unconditionally (see "Bring-up order"), so the inherited | H |
| `docs/networking.md:862` | \| Guards, carrier contract, cable-absent boot \| ✅ (C4; the kexec refusal, -21, was also measured 3/3 before ADR 0018 removed the kexec boot) \| | H |
| `docs/networking.md:1113` | Before the fix the gap looked like a kexec/UEFI parity gap because | H |
| `docs/networking.md:1114` | UEFI runs CPU 0 at 1728 MHz and kexec at 1344 MHz: a faster pass more | H |
| `docs/networking.md:1308` | all succeed. (It first shipped on the kexec path, with Linux handing the | H |
| `docs/networking.md:1378` | \| SMMU blocker \| ✅ \| PR #303 — 'scripts/arm-smmu-noshutdown/' Linux kernel module suppresses arm-smmu's '.shutdown' callback and installs an ide... | H |
| `docs/networking.md:1382` | \| Post-kexec retained hub handoff (history, removed in ADR 0018) \| ✅ then \| On 'jetson-nano-2', the Linux helper deauthorized the USB2 root hub ... | H |
| `docs/pi5-ai-hat-plan.md:101` | **Earlier (wrong) version of this section said:** *"The Pi 5 VideoCore firmware brings up pcie1 and trains the link during early boot. SLM-OS inher... | G |
| `docs/pi5-ai-hat-plan.md:105` | - **'pcie2'/RP1** — firmware DOES train at boot. Status register '0x10_00124068' reads '0x3e0b0' (PHY + DL both set) before any OS runs. SLM-OS inh... | G |
| `docs/pi5-ai-hat-plan.md:180` | - Pi 5 BAR resource programming (currently inherited from VideoCore firmware). | G |
| `docs/benchmarks.md:355` | >    policies back-to-back in one invocation, so each inherits the prior | G |
| `docs/benchmarks.md:665` | > The 6.23× speedup below is therefore the CPU-baseline win. A similar treatment of the GPU path (e.g. tuning the GA10B MNIST pipeline on the cold ... | H |
| `docs/benchmarks.md:841` | <!-- P6(g) pending: the Jetson block below (heading, table, outlier note, and the ≈ 4.2 ms / ≈ 239 req/s Jetson figures quoted under "Interpretatio... | H |
| `docs/benchmarks.md:842` | ### Jetson Orin Nano (jetson-nano-1) — 'bench infer-stress', kexec boot (removed in ADR 0018), 6× Cortex-A78AE | H |
| `docs/benchmarks.md:859` | Jetson max-latency outliers (the seconds-long tails) came from L4T-side scheduling noise after the kexec hand-off (the boot path then; removed in A... | H |
| `docs/memory-map.md:336` | fixed (3 of 20 kexec suite boots, before ADR 0018 removed that path). | H |
| `docs/memory-map.md:358` | **Seen on hardware (#1207, kexec path removed in ADR 0018).** On jetson-nano-2 after kexec, 1 to 2 suite | H |
| `docs/design/gpu-slm-handoff.md:3` | > **Status (2026-12-04): historical design.** Written for the Jetson kexec | B |
| `docs/design/gpu-slm-handoff.md:5` | > The pre-kexec loader, 'slm_gpu_handoff_v1' and the Linux GPU helpers | B |
| `docs/design/gpu-slm-handoff.md:12` | M6.C SIMT siblings, M6.D element-wise) and the pre-kexec loader (M6.A-2) | B |
| `docs/design/gpu-slm-handoff.md:42` | tensor cores. SLM-OS reaches the GPU post-kexec via a handoff bridge: an | B |
| `docs/design/gpu-slm-handoff.md:44` | SASS kernel pool, a per-op plan) and SLM-OS reads it after kexec to | B |
| `docs/design/gpu-slm-handoff.md:66` | \| 'block_count' … 'vocab_size' \| Architecture dimensions, mirror of 'runtime/src/slm/gguf.rs::ArchInfo'. Avoids re-parsing GGUF post-kexec. \| | B |
| `docs/design/gpu-slm-handoff.md:67` | \| 'channel_id' \| nvgpu channel id inherited from L4T. \| | B |
| `docs/design/gpu-slm-handoff.md:173` | ## §5 Pre-kexec Loader (M6.A-2 — to be authored) | B |
| `docs/design/gpu-slm-handoff.md:196` | kexec_to_slmos() | B |
| `docs/design/gpu-slm-handoff.md:199` | The page is staged at a known PA (TBD — likely the same kexec-handoff | B |
| `docs/design/gpu-slm-handoff.md:301` | shipped pre-kexec. Per-op 'sass_kernel_offset' selects the entry | B |
| `docs/design/gpu-slm-handoff.md:333` | must rev together at kexec time. The magic check ensures a mismatched | B |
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
| `docs/jetson-camera-tegra-gpio-notes.md:4` | > kexec from Linux. ADR 0018 (#1252) removed that path; Jetson boots | B |
| `docs/jetson-camera-tegra-gpio-notes.md:6` | > (#1235). Statements about post-kexec state are history. | B |
| `docs/jetson-camera-tegra-gpio-notes.md:247` | 'pinctrl-tegra' for this. SLM-OS inherits the pinmux state set up by the | G |
| `docs/jetson-camera-tegra-gpio-notes.md:254` | from a kexec out of Linux, which has already validated access. The | B |
| `docs/jetson-camera-tegra-gpio-notes.md:263` | 1. **Post-kexec ENABLE / FLOATED state.** Linux's 'gpio-tegra186' sets up | B |
| `docs/jetson-camera-tegra-gpio-notes.md:264` | 'ENABLE_CONFIG.ENABLE' when a consumer claims a pin. After 'kexec' from a | B |
| `docs/jetson-camera-tegra-gpio-notes.md:268` | assume. (TODO: capture the pre-kexec values via 'devmem2' and confirm.) | B |
| `docs/jetson-camera-tegra-gpio-notes.md:285` | 4. **Debounce / drive-strength inheritance.** Neither matters for the camera | G |
| `docs/jetson-camera-tegra-gpio-notes.md:286` | path, but if any sensor signal turns out to be flaky after kexec, the | B |
| `docs/jetson-camera-imx219-plan.md:4` | > Jetson booted through a kexec from Linux. ADR 0018 (#1252) removed that | B |
| `docs/jetson-camera-imx219-plan.md:6` | > names ('slmos-kexec', the GPU channel helpers, the noshutdown and | B |
| `docs/jetson-camera-imx219-plan.md:12` | kexec (May 2026): first light in PR #813 (NVCSI port B, D-PHY CIL | B |
| `docs/jetson-camera-imx219-plan.md:27` | 44.0% / 44.4% (kexec bar from #836: about 41%), demo open 327 ms cold | B |
| `docs/jetson-camera-imx219-plan.md:28` | and 47 ms warm, capture 65 ms, preprocess 47 ms, inference 2 ms (kexec | B |
| `docs/jetson-camera-imx219-plan.md:30` | 10/10 on both boot paths. Capture after kexec is currently broken by an | B |
| `docs/jetson-camera-imx219-plan.md:132` | SLM-OS inherits that state via kexec. | B |
| `docs/jetson-camera-imx219-plan.md:194` | - Pinmux is inherited from Linux pre-kexec — no programming needed | B |
| `docs/jetson-camera-imx219-plan.md:388` | generally inherited at NS EL2-VHE, but with exceptions (UARTA is | B |
| `docs/jetson-camera-imx219-plan.md:396` | - **Option B** (Linux pre-kexec capture): Linux captures a frame | B |
| `docs/jetson-camera-imx219-plan.md:398` | address; SLM-OS reads the buffer post-kexec and runs inference. | B |
| `docs/jetson-camera-imx219-plan.md:402` | SMMU-at-kexec issue (#266 / #285) and writing a UVC class | B |
| `docs/jetson-camera-imx219-plan.md:438` | SLM-OS-supplied buffer post-kexec — either via inherited translation | B |
| `docs/jetson-camera-imx219-plan.md:443` | inherits whatever streams Linux had translated, and Linux's kexec | B |
| `docs/jetson-camera-imx219-plan.md:452` | leave a usable translation in place at kexec, the IOVAs SLM-OS | B |
| `docs/jetson-camera-imx219-plan.md:460` | '0x12000000' to confirm what's configured post-kexec (the L4T BSP | B |
| `docs/jetson-camera-imx219-plan.md:484` | ### Risk 5 — Linux pre-kexec camera state | B |
| `docs/jetson-camera-imx219-plan.md:491` | '/dev/video0' before kexec. Most Linux platform drivers | B |
| `docs/jetson-camera-imx219-plan.md:493` | camera subsystem is **probably gated** at kexec time. | B |
| `docs/jetson-camera-imx219-plan.md:499` | - Pre-kexec hold each required clock via a Linux script, the same | B |
| `docs/jetson-camera-imx219-plan.md:500` | pattern used for 'slmos-kexec' GPU-suspend | B |
| `docs/jetson-camera-imx219-plan.md:501` | ('scripts/jetson-kexec-slmos.sh'). | B |
| `docs/jetson-camera-imx219-plan.md:626` | - SLM-OS will inherit a live and quiescent RCE post-kexec — | B |
| `docs/jetson-camera-imx219-plan.md:646` | worked because Linux left I2C3 clocked before kexec). After a | B |
| `docs/jetson-camera-imx219-plan.md:657` | reset GPIO LOW) when no v4l2 client is streaming, and the kexec | B |
| `docs/jetson-camera-imx219-plan.md:677` | kexec-from-Linux, with no Linux-side keepalive (the kexec helper | B |
| `docs/jetson-camera-imx219-plan.md:684` | 0x19 std-mode clock divisor. Tegra194/234 inherits a different | B |
| `docs/jetson-camera-imx219-plan.md:714` | Linux's kexec teardown that asserted the RCE reset and | B |
| `docs/jetson-camera-imx219-plan.md:891` | kexec results above after a UEFI-direct boot. BPMP recon on | B |
| `docs/jetson-camera-imx219-plan.md:893` | after kexec Linux has left it on. extperiph1, VI, NVCSI, NVCSILP and the | B |
| `docs/jetson-camera-imx219-plan.md:948` | on kexec ('31c64b4d'). The Jetson test kernel on UEFI-direct at | B |
| `docs/jetson-camera-imx219-plan.md:956` | - ☐🎫 Capture after kexec: RCE rejects 'CH_SETUP' with status=130 | B |
| `docs/jetson-camera-imx219-plan.md:959` | after kexec at '31c64b4d' — #1296. | B |
| `docs/jetson-camera-imx219-plan.md:967` | ### Fallback A — Pre-kexec frame snapshot | B |
| `docs/jetson-camera-imx219-plan.md:970` | before kexec. | B |
| `docs/jetson-camera-imx219-plan.md:972` | kexec reserved-mem region, similar to how 'slmos-kexec' already | B |
| `docs/jetson-camera-imx219-plan.md:974` | - SLM-OS reads the buffer post-kexec, runs preprocessing + inference. | B |
| `docs/jetson-camera-imx219-plan.md:985` | XHCI DMA path to be working post-kexec — currently mothballed | B |
| `docs/jetson-camera-imx219-plan.md:986` | due to the SMMU-at-kexec blocker ('docs/jetson-usb-networking-plan.md' | B |
| `docs/design/gpu-weights-pool.md:3` | > **Status (2026-12-04): historical design.** Written for the Jetson kexec | B |
| `docs/design/gpu-weights-pool.md:6` | > helper, '--weights-pool-size', the kexec per-op staging) was removed | B |
| `docs/design/gpu-weights-pool.md:11` | Stage SLM model weight tensors into the inherited GA10B channel's address | B |
| `docs/design/gpu-weights-pool.md:81` | RAM — plenty of headroom even with the OS, Linux services pre-kexec, | B |
| `docs/design/gpu-weights-pool.md:86` | The pool is allocated by Linux's nvmap before kexec, so it survives the | B |
| `docs/design/gpu-weights-pool.md:107` | loses the channel (kexec or shutdown). One model per channel. | B |
| `docs/design/gpu-weights-pool.md:113` | kexec helper's default of no pool; fewer chunks if memory runs out) | B |
| `docs/design/gpu-weights-pool.md:156` | pool starts empty; SLM-OS populates it post-kexec. | B |
| `docs/design/gpu-weights-pool.md:286` | 1. **Pre-kexec window** (Linux running, helper allocating). Linux | B |
| `docs/design/gpu-weights-pool.md:290` | 2. **Post-kexec window** (SLM-OS owns RAM). Linux vacates; SLM-OS's | B |
| `docs/design/gpu-weights-pool.md:292` | ~150 MB kernel runtime) plus the inherited 1.5 GB pool ≈ 3.7 GB | B |
| `docs/reference/README.md:25` | 'tegra-l4t/', 'linux/', 'rpi/', 'circle/', 'uboot/', 'kexec/', 'tf-a/'. | G |
| `docs/testing/jetson-ws-reliability-2026-04-15.md:4` | > Jetson booted through a kexec from Linux. ADR 0018 (#1252) removed that | B |
| `docs/testing/jetson-ws-reliability-2026-04-15.md:6` | > names ('slmos-kexec', the GPU channel helpers, the noshutdown and | B |
| `docs/testing/jetson-ws-reliability-2026-04-15.md:23` | → SSH + 'slmos-kexec /home/john/slmos.elf' → wait for 'slmos>' → | B |
| `docs/testing/jetson-ws-reliability-2026-04-15.md:64` | - 'slmos-kexec' worked cleanly on all 10 boots. No RAS errors, no | B |
| `docs/testing/jetson-ws-reliability-2026-04-15.md:66` | prior Jetson kexec hazards (GPU DMA, DAIF mask, UARTC LSR DSB) | B |
| `docs/testing/jetson-ws-reliability-2026-04-15.md:75` | power-cycle → kexec → 'bench stealing' cycles all pass. Jetson with | B |
| `docs/adr/0011-two-language-lock-model.md:33` | - Stale text: the header comment of 'spinlock.h' still says Jetson skips locking after kexec, and 'docs/smp.md' lists a 'kernel/src/spinlock.c' tha... | A |
| `docs/ipc.md:352` | 2. **No priority inheritance for IPC** — Blocking on IPC can cause priority inversion. (Note: Priority-inheriting mutexes exist separately.) | G |
| `docs/adr/0007-cross-cpu-coherency.md:35` | 7, kexec 0 of 10; NC 0 of 6. Next: 10+ runs with per-CPU deltas per build | A |
| `docs/adr/0007-cross-cpu-coherency.md:83` | NC kernel over kexec and 0.397 and 0.556 over UEFI-direct, ending 63 to | A |
| `docs/adr/0007-cross-cpu-coherency.md:85` | under the removal they executed 0.990 and 1.000 (kexec) and 0.955 and | A |
| `docs/adr/0007-cross-cpu-coherency.md:102` | 'NC_AXIS=OFF' and removal; Jetson NC on kexec, 'NC_AXIS=OFF' and removal | A |
| `docs/adr/0007-cross-cpu-coherency.md:109` | Jetson 5456 to 84 ns (kexec), 18008 to 66-102 ns (UEFI); IPC Pi 5 812 to | A |
| `docs/testing/x86-gpu-sec2-unlock-trace-2026-04-17.md:223` | - **Linux→SLM-OS kexec.** Boot to Ubuntu, let nouveau probe and | X |
| `docs/testing/x86-gpu-sec2-unlock-trace-2026-04-17.md:224` | whatever deferred work unlocks SEC2 run, then kexec to SLM-OS with | X |
| `docs/testing/x86-gpu-sec2-unlock-trace-2026-04-17.md:226` | the only constraint. This inherits an *already-unlocked* SEC2 and | X |
| `docs/testing/x86-gpu-sec2-unlock-trace-2026-04-17.md:231` | 1. **Implement Linux→SLM-OS kexec handoff** on test-pc, reusing the | X |
| `docs/testing/x86-gpu-sec2-unlock-trace-2026-04-17.md:232` | Jetson 'slmos-kexec' pattern. Preserve GPU power across the | X |
| `docs/testing/x86-gpu-sec2-unlock-trace-2026-04-17.md:234` | immediately after kexec — that alone unblocks E3.4 Booter Load. | X |
| `docs/adr/0009-el2-vhe.md:7` | Until April 2026 SLM-OS could not run on Jetson Orin Nano: the Tegra234 CBB firewall answered peripheral accesses with a RAS error that EL3 turns i... | A |
| `docs/adr/0009-el2-vhe.md:15` | - Jetson primary: read-modify-write of 'HCR_EL2' (ORs in E2H\|RW\|TGE), after the UEFI path has turned the EL2 MMU off; then disables the inherited... | A |
| `docs/design/slm-integration.md:72` | \| GPU acceleration on the cold channel + GA10B v7 dispatch loop \| ❌ N/A \| ❌ N/A \| ✅ shipped — 'gpu use inference on' runs MNIST MLP through HMM... | H |
| `docs/design/slm-integration.md:73` | \| GPU acceleration via kexec-handoff bridge (legacy Option C) \| ❌ N/A \| ❌ N/A \| ❌ removed with the kexec path (ADR 0018) \| ❌ N/A \| | H |
| `docs/design/slm-integration.md:121` | │ memory + sched   │         │ + kexec-handoff bridge     │ | H |
| `docs/design/slm-integration.md:275` | \| 'slm gpu' \| Inherits Phase-5 'model gpu' semantics; reports backend chosen for the active session. \| | H |
| `docs/design/slm-integration.md:332` | ### Path A — kexec-handoff bridge (history: removed in ADR 0018) | H |
| `docs/design/slm-integration.md:334` | > Path A was the near-term plan while Jetson booted through kexec. Path B | H |
| `docs/design/slm-integration.md:336` | > ADR 0018 removed the kexec path and its Linux helpers. The text below is | H |
| `docs/design/slm-integration.md:339` | The MNIST kexec-handoff bridge ('scripts/gpu-kernel-launch.c' + post-kexec | H |
| `docs/design/slm-integration.md:346` | - Pre-kexec on L4T: build a SASS kernel library (see *Tensor-core | H |
| `docs/design/slm-integration.md:350` | - Post-kexec in SLM-OS: the 'slm' runtime submits each layer's pushbuffer | H |
| `docs/design/slm-integration.md:351` | using the inherited channel; the bare-metal driver only needs to drive the | H |
| `docs/design/slm-integration.md:364` | dispatchable without kexec dependence. The 'slm' runtime treats this as a | H |
| `docs/design/slm-integration.md:455` | \| **Cache miss / eviction events** \| inherits from registry counters \| 'slm status' \| | G |
| `docs/design/slm-integration.md:457` | \| **CPU cycle accounting** \| inherited per-task 'task_cycles_on_cpu' \| 'top', 'bench smp' \| | G |
| `docs/design/slm-integration.md:465` | \| **Deadline misses** \| inherits from Phase-5 deadline scheduler \| 'sched stats' \| | G |
| `docs/design/slm-integration.md:591` | \| SASS kernel library (Path A) \| 'gpu/sass/qwen2/{tier1,tier2}/*.sass.bin' \| Built pre-kexec on L4T, archived into the deployment image. Authore... | H |
| `docs/design/slm-integration.md:592` | \| kexec-handoff schema bump \| 'kernel/include/gpu_handoff.h', 'scripts/gpu-kernel-launch.c' \| 'slm_gpu_handoff_v1' extends MNIST handoff. \| | H |
| `docs/design/slm-integration.md:677` | inherits | G |
| `docs/design/slm-integration.md:690` | KV-cache allocator, decode loop, 'slm' shell family, kexec-handoff schema | H |
| `docs/design/admin-telemetry-suite.md:23` | - New GPU bringup work. The GA10B cold bring-up is the substrate (it was the inherit-from-Linux kexec path when this was written; ADR 0018 removed ... | H |
| `docs/design/admin-telemetry-suite.md:45` | \| GPU shell \| 'kernel/src/shell_sys.c:2641,2703' \| 'gpu', 'nvgpu prepare/run/info/cold' and the other 'nvgpu' verbs (the kexec-only 'inherit'/'c... | H |
| `docs/adr/0006-gpu-channel-recovery.md:28` | A step timeout costs the 5 s timeout plus about 0.13 s of recovery and replay, and about 1.5 s more on the first timeout of a boot, which prints th... | A |
| `docs/testing/jetson-ws-reliability-2026-04-15/runs.txt:3` | iter  1: PASS  Completed 16/16  Wall-clock 20ms  (kexec from fresh Linux) | E |
| `docs/design/slm-gpu-program.md:97` | was also the case after every kexec boot. | H |
| `docs/design/slm-gpu-program.md:158` | - A forced context reload left pending at the GR reset kept the TSG marked as on the engine (CHRAM 0xb8a, an MMU fault on an unbound instance block... | H |
| `docs/adr/0002-uefi-model-delivery.md:45` | - The kexec path is unchanged: its table is empty, so '/boot/models' is | A |
| `docs/plans/jetson-preemption-restoration-plan.md:4` | > Jetson booted through a kexec from Linux. ADR 0018 (#1252) removed that | B |
| `docs/plans/jetson-preemption-restoration-plan.md:6` | > names ('slmos-kexec', the GPU channel helpers, the noshutdown and | B |
| `docs/plans/jetson-preemption-restoration-plan.md:31` | jetson-orin-nano-devkit-super'). Linux boots cleanly, kexec to SLM-OS | B |
| `docs/plans/jetson-preemption-restoration-plan.md:64` | 2. **Jetson already runs at NS-EL2 with VHE post-kexec.** That was the | B |
| `docs/plans/jetson-preemption-restoration-plan.md:66` | from the kexec-from-Linux path. So the only delta needed for | B |
| `docs/plans/jetson-preemption-restoration-plan.md:174` | - ☐ **1.5** Reboot, kexec into SLM-OS, run 'timdiag' (existing | B |
| `docs/plans/jetson-preemption-restoration-plan.md:178` | prints during boot — check 'dmesg' from Linux pre-kexec). | B |
| `docs/plans/jetson-preemption-restoration-plan.md:217` | block: change 'TIMER_IRQ' from '30' to '26'. (Inherits from the | B |
| `docs/plans/jetson-preemption-restoration-plan.md:248` | 20/20 kexec boots; 'timer_handler_count' / per-CPU ticks even on all | B |
| `docs/design/gpu-policy-models.md:3` | > **Status (2026-12-04): historical design.** Written for the Jetson kexec | B |
| `docs/design/gpu-policy-models.md:26` | Add+ReLU, MaxPool, …, MatMul, AddBias) through the inherited | B |
| `docs/design/gpu-policy-models.md:28` | ~45 ms), the predictions are correct, the v6 channel-inherit story | B |
| `docs/design/gpu-policy-models.md:41` | across kexec. | B |
| `docs/design/gpu-policy-models.md:206` | Each producer takes '--preserve-for-kexec', runs the dispatch once | B |
| `docs/design/gpu-policy-models.md:234` | which channel handoff to inherit (the producer guarantees a unique | B |
| `docs/design/gpu-policy-models.md:308` | \| PR-3 \| ✅ **Sched dispatch — landed 2026-04-27. Dispatch-cliff fix landed 2026-05-06 (#651 + #653, commit 87849d5f).** Handoff struct gained a '... | B |
| `docs/design/gpu-policy-models.md:311` | \| PR-6 \| **Eviction dispatch — SLM-OS side landed, QEMU-verified; hardware criteria open.** Tracked as [#965](https://github.com/SLM-OS/SLM-Opera... | B |
| `docs/design/gpu-policy-models.md:320` | the channel-inherit path to work. This is occasionally flaky on | B |
| `docs/adr/0003-slm-gpu-graph.md:28` | A UEFI-direct session runs every token in the program. The CPU forward path stays as the reference for the goldens and as the fallback. After a ste... | A |
| `docs/deploy/x86-64-ssd.md:17` | \| x86-64 kexec from a running Linux \| [WIP, see 'docs/x86-64-gpu-inference-status.md' §4.2.k]; not yet a production deploy path \| | X |
| `docs/deploy/x86-64-ssd.md:177` | - 'docs/x86-64-gpu-inference-status.md': GPU / GSP / SEC2 bring-up on 'test-pc'; §4.2.k covers the WIP kexec path as an alternate deploy route | X |
| `docs/plans/slm-integration-plan.md:4` | > Jetson booted through a kexec from Linux. ADR 0018 (#1252) removed that | B |
| `docs/plans/slm-integration-plan.md:6` | > names ('slmos-kexec', the GPU channel helpers, the noshutdown and | B |
| `docs/plans/slm-integration-plan.md:65` | - ✅ Jetson EL2+VHE boot via kexec, 6-core SMP, BPMP IPC | B |
| `docs/plans/slm-integration-plan.md:67` | - ✅ kexec-handoff GPU bridge for MNIST (PR #376) | B |
| `docs/plans/slm-integration-plan.md:91` | └──► M6 (GPU: kexec-handoff bridge for transformers) | B |
| `docs/plans/slm-integration-plan.md:275` | ## M6 — GPU Acceleration with Tensor Cores (Jetson, kexec-handoff bridge) | B |
| `docs/plans/slm-integration-plan.md:277` | **Goal:** Extend the proven MNIST kexec-handoff bridge (PR #376) to run | B |
| `docs/plans/slm-integration-plan.md:296` | - ☐ **M6.A-2.** Pre-kexec L4T loader ('scripts/slm-gpu-bringup.c'): | B |
| `docs/plans/slm-integration-plan.md:302` | inherited channel and polls the completion semaphore. Reuses Phase-5 | B |
| `docs/plans/slm-integration-plan.md:523` | \| **kexec-handoff bridge breaks under SLM-sized weight pool (2 GB)** \| Medium \| High \| Bringup test on M6 entry. If GPU VA mapping doesn't scal... | B |
| `docs/adr/0010-kexec-vs-uefi-direct.md:1` | # ADR 0010: keep two Jetson boot paths, kexec from Linux and UEFI-direct, selected at run time | A |
| `docs/adr/0010-kexec-vs-uefi-direct.md:7` | SLM-OS first ran on Jetson Orin Nano by kexec from L4T Linux, which hands over at EL2 (ADR 0009, 'd37c1149' 2026-04-05). Linux has by then powered,... | A |
| `docs/adr/0010-kexec-vs-uefi-direct.md:9` | UEFI-direct boot was tracked as #26. April 2026 work (PRs #226, #239, #245) did not reach the shell; PR #1085 traced the remaining "RAS Uncorrectab... | A |
| `docs/adr/0010-kexec-vs-uefi-direct.md:13` | Both paths boot the same build: kexec loads 'slmos.elf', UEFI loads 'slmos.bin' ('docs/deploy/jetson-uefi-direct.md'). | A |
| `docs/adr/0010-kexec-vs-uefi-direct.md:15` | - **kexec:** 'scripts/jetson-kexec-slmos.sh', installed as 'slmos-kexec', holds GPU, XUSB and SMMU state across the handoff, starts the Linux GPU h... | A |
| `docs/adr/0010-kexec-vs-uefi-direct.md:19` | \| Consumer \| After kexec \| After UEFI-direct \| | A |
| `docs/adr/0010-kexec-vs-uefi-direct.md:22` | \| GPU MNIST, sched MLP, eviction Q-net, oplib ('slm_ffi.c ensure_bringup') \| Linux helper channels \| 'ga10b_cold_run()' from 'main.c', cold pipe... | A |
| `docs/adr/0010-kexec-vs-uefi-direct.md:28` | For x86-64, the bare-metal GRUB/multiboot2 build ('kernel/kernel-x86_64.ld', '0x100000') stays first-class. Two kexec variants link at '0x20000000'... | A |
| `docs/adr/0010-kexec-vs-uefi-direct.md:34` | - **Retire kexec once UEFI-direct worked.** Not done yet. Kexec is kept only as a fallback, and the intent is to retire it on Jetson and x86-64 (us... | A |
| `docs/adr/0010-kexec-vs-uefi-direct.md:35` | - **x86-64:** three kexec loaders were tried (multiboot2, elf-x86_64, bzImage); all were silent until '--console-serial' was added ('docs/x86-64-gp... | A |
| `docs/adr/0010-kexec-vs-uefi-direct.md:40` | - The two paths diverge in features: the SLM GPU program and cold-channel recovery exist only on UEFI-direct; a retest of the kexec SLM path was tr... | A |
| `docs/adr/0010-kexec-vs-uefi-direct.md:41` | - 'docs/deploy/jetson-uefi-direct.md' "What works" still says the sched and eviction GPU consumers need kexec helper channels; #1092 moved them to ... | A |
| `docs/adr/0010-kexec-vs-uefi-direct.md:42` | - 'docs/deploy/jetson-kexec.md' calls kexec the "primary deploy path". | A |
| `docs/adr/0010-kexec-vs-uefi-direct.md:46` | - 'eb094b73' PR #1085 (2026-11-03) "Jetson: boot SLM-OS directly from UEFI (#26)": 10/10 UEFI-direct boots on jetson-nano-2; kexec regression check... | A |
| `docs/adr/0010-kexec-vs-uefi-direct.md:49` | - x86-64: 'a91bc0e1' PR #264 (2026-04-17) "x86-64 kexec path: SEC2 unlock investigation + three-loader scaffolding + SLM-OS boots via kexec"; '2e06... | A |
| `docs/adr/0008-switch-in-window.md:78` | \| Reproducer \| QEMU (20 runs) \| Jetson kexec (x200, 3 boots) \| Jetson UEFI-direct (x200) \| pi-5-1 (x200, 3 boots) \| | A |
| `docs/adr/0008-switch-in-window.md:125` | fix head on kexec and UEFI-direct; if it still fails, #1238 splits from | A |
| `docs/deploy/README.md:54` | \| Jetson Orin Nano \| SD card holds the deploy host (SD Linux), not SLM-OS \| ['jetson-uefi-direct.md'](jetson-uefi-direct.md) (UEFI-direct, image... | R |
| `docs/deploy/README.md:55` | \| x86-64 (test-pc) \| — \| ['x86-64-ssd.md'](x86-64-ssd.md) \| **Gap** (#TBD) \| UEFI disk image written to an SD card via SDWire; kexec-from-Linu... | X |
| `docs/adr/0013-lua-in-the-kernel.md:26` | - Lua inherits the kernel's freestanding libc. Missing prototypes went unnoticed because upstream Lua was built with '-Wno-error': 'memchr' had no ... | A |
| `docs/perf/context-switch.md:12` | \| Jetson Orin Nano (jetson-nano-2) \| kexec \| **88.0 ns** \| | H |
| `docs/perf/context-switch.md:27` | The Jetson baseline, running total and rows below were measured on kexec | H |
| `docs/perf/context-switch.md:42` | \| Jetson kexec \| 88.0 ns \| 99.0 ns \| **+11.0 ns (+12.5%)** \| | H |
| `docs/perf/context-switch.md:52` | \| PR \| Change \| Jetson kexec before → after \| Pi 5 before → after \| Accepted by, and why \| | H |
| `docs/perf/context-switch.md:88` | are 'A-kexec-bench-{U-ae1399ba,P-c0612fa7}-{U,P}{1,2,3}-boot.txt'; | H |
| `docs/evidence/nic-25/PROGRESS.md:15` | \| kexec path \| Must not crash; refuses cleanly with a clear diagnostic (working is optional) \| | E |
| `docs/evidence/nic-25/PROGRESS.md:52` | \| C4 Robustness + boot paths \| ✅ PASSED 2026-12-01 (blind critic r2: SLM-OS >= Linux on every axis; operator flaps on 45909305 median 0.395 s vs ... | E |
| `docs/evidence/nic-25/PROGRESS.md:53` | \| C5 Tests + docs \| ✅ PASSED: regression audit (30 fixes fail on revert), all suites/builds green, docs complete. slmos-review R1-R3 findings all... | E |
| `docs/evidence/nic-25/PROGRESS.md:72` | - Real cause of the old POLLING.COMPLIANCE stall: **lead (3)**. With VDD_3V3_PCIE off ('c8 off supply', 'c8 up novreg') the link stops at LTSSM 0x0... | E |
| `docs/evidence/nic-25/PROGRESS.md:107` | - '/usr/local/bin/slmos-kexec' sha256 '3d5e1901...a245b'; backups '.pre-1029' '5ae4acb6...', '.pre-1057' 'bebe9e20...', '.prev' '34511c95...'. | E |
| `docs/evidence/nic-25/PROGRESS.md:108` | - systemd: 'slmos-autokexec.service', 'slmos-autokexec.target(.wants)'. extlinux labels 'primary', 'slmos' ('LINUX /boot/slmos.bin'), 'slmos-autoke... | E |
| `docs/evidence/nic-25/PROGRESS.md:115` | - 2026-11-30 (C4 iter 2): '\EFI\SLMOS\SLMOS.efi' now sha256 '44f5accb...0865fc' (2 writes, fsck clean); BootOrder changed from '0008,0001,0007,0009... | E |
| `docs/deploy/jetson-uefi-direct.md:11` | a kexec from Linux, prints 'unsupported entry: Jetson boots UEFI-direct | R |
| `docs/deploy/jetson-uefi-direct.md:13` | halts. The kexec path that preceded it is recorded in | H |
| `docs/deploy/jetson-uefi-direct.md:14` | ['docs/archive/setup/jetson-kexec.md'](../archive/setup/jetson-kexec.md). | H |
| `docs/deploy/jetson-uefi-direct.md:496` | \| 'make test-jetson-uefi-layout' \| Structural checks on the Jetson ELF: early VBAR table, MMU-off arms, VA cleaning (no set/way), ImageBase == li... | H |
| `docs/deploy/jetson-uefi-direct.md:547` | attempts (then made after a kexec from Linux). | H |
| `docs/deploy/jetson-uefi-direct.md:685` | SLM-OS used I2C2's ids until #1235 (the kexec boot used until ADR 0018 | H |
| `docs/deploy/jetson-uefi-direct.md:800` | pipelines on the cold channel (before ADR 0018 the kexec path built them | H |
| `docs/deploy/jetson-uefi-direct.md:839` | channel. Before ADR 0018 it ran on a Linux helper's channel after kexec, | H |
| `docs/deploy/jetson-uefi-direct.md:840` | through a page-table writer for that inherited channel; both are gone. | H |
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
| `docs/evidence/nic-25/slmos/c4/raw/kexec_refusal.txt:1` | kexec 1 | E |
| `docs/evidence/nic-25/slmos/c4/raw/kexec_refusal.txt:6` | [WARN] rtldiag: refused: kexec boot (C8 is brought up only after a UEFI-direct boot); no C8 register access made (rc=-21) | E |
| `docs/evidence/nic-25/slmos/c4/raw/kexec_refusal.txt:11` | [WARN] pcietrain: refused: kexec boot (C8 is brought up only after a UEFI-direct boot); no C8 register access made (rc=-21) | E |
| `docs/evidence/nic-25/slmos/c4/raw/kexec_refusal.txt:15` | kexec 2 | E |
| `docs/evidence/nic-25/slmos/c4/raw/kexec_refusal.txt:18` | [WARN] rj45: kexec boot: RJ45 (RTL8168 on PCIe C8) not started, it needs a UEFI-direct boot; no C8 access made (rc=-21) | E |
| `docs/evidence/nic-25/slmos/c4/raw/kexec_refusal.txt:32` | kexec 3 | E |
| `docs/evidence/nic-25/slmos/c4/raw/kexec_refusal.txt:35` | [WARN] rj45: kexec boot: RJ45 (RTL8168 on PCIe C8) not started, it needs a UEFI-direct boot; no C8 access made (rc=-21) | E |
| `docs/evidence/nic-25/slmos/c4/hw-plan.md:14` | \| 7 kexec ×3 \| ✅ 3/3 refused rc=-21, no EL3 exception, usb0 up \| 'raw/kexec_refusal.txt' \| | E |
| `docs/evidence/nic-25/slmos/c4/hw-plan.md:171` | ## 7. kexec-path regression check (count 3) | E |
| `docs/evidence/nic-25/slmos/c4/hw-plan.md:173` | Path A to SD Linux, then the standard kexec helper | E |
| `docs/evidence/nic-25/slmos/c4/hw-plan.md:174` | ('/usr/local/bin/slmos-kexec', after 'scp' of 'build/kernel/slmos.elf' to | E |
| `docs/evidence/nic-25/slmos/c4/hw-plan.md:177` | Per boot, log in 'raw/kexec.txt': the 'rj45:' boot line, 'rtldiag' and | E |
| `docs/evidence/nic-25/slmos/c5/regression-audit.md:28` | \| Distinct guard codes (-21 kexec vs -20 not powered; #1235 lesson) \| 'test_c8_guard.c' \| 'pcie_c8_mmio_check' returns 'REFUSED_NOT_POWERED' on ... | E |
| `docs/evidence/nic-25/slmos/c5/issue-25-body.md:3` | Native Ethernet on the Jetson Orin Nano Super Developer Kit under **UEFI-direct boot**: the onboard RJ45 carries DHCP, ping, the multi-session TCP ... | E |
| `docs/evidence/nic-25/slmos/c5/issue-25-body.md:9` | **Root cause of the old link-training stall (April, kexec path):** the endpoint was running without its supply. With 'VDD_3V3_PCIE' (AON GPIO PAA.0... | E |
| `docs/evidence/nic-25/slmos/c5/issue-25-body.md:56` | - ✅ kexec boot refuses the RJ45 cleanly (-21, 3/3); 'usb0' keeps working | E |
| `docs/evidence/nic-25/slmos/c5/issue-25-body.md:73` | - ⏸️ RJ45 after kexec (refused by design; working is optional) | E |
| `docs/evidence/nic-25/slmos/c4/bundle.json:28` | "kexec_refusal_clean": { | E |
| `docs/evidence/nic-25/slmos/c4/boot-config.md:14` | - '/usr/local/bin/slmos-kexec' sha256 '3d5e1901...a245b' (unchanged). | E |
| `docs/evidence/nic-25/slmos/c4/boot-config.md:50` | synced) for the kexec regression; '/root/kexec-25c4*.log' are its logs. | E |
| `docs/evidence/nic-25/slmos/c4/boot-config.md:60` | - kexec SLM-OS from SD Linux: 'slmos-kexec /root/slmos-25c4.elf' | E |
| `docs/net-dma-coherence.md:201` | 2. On Jetson, the kexec path (Linux → SLM-OS) could leave stale SMMU | H |
| `docs/fact-sheets/boot.md:52` | - **Jetson kexec boot** — removed (ADR 0018, #1252). Jetson boots UEFI-direct only, and USB and RJ45 networking, GPU compute and the camera are bro... | H |
| `docs/gpu-compute.md:8` | April 2026 on a channel inherited from Linux through a kexec hand-off, | H |
| `docs/jetson-camera-vi-driver-notes.md:4` | > kexec from Linux. ADR 0018 (#1252) removed that path; Jetson boots | B |
| `docs/jetson-camera-vi-driver-notes.md:6` | > (#1235). Statements about post-kexec state are history. | B |
| `docs/jetson-camera-vi-driver-notes.md:390` | latter, it survives kexec because the SMMU page tables are in DRAM | B |
| `docs/jetson-camera-vi-driver-notes.md:392` | post-kexec USB/SMMU work in #266 / #285 is directly relevant. | B |
| `docs/jetson-camera-vi-driver-notes.md:394` | If neither bypass nor an inherited identity mapping can be relied on, | B |
| `docs/jetson-camera-vi-driver-notes.md:399` | **Probe to run before committing:** at NS EL2 after kexec, check | B |
| `docs/jetson-camera-vi-driver-notes.md:529` | 1. **VI MMIO reachability from NS EL2 after kexec — moot.** The plan | B |
| `docs/jetson-camera-vi-driver-notes.md:536` | 2. **Camera RTCPU boot state after Linux kexec.** Linux brings up | B |
| `docs/jetson-camera-vi-driver-notes.md:538` | running across kexec because it's on a separate Cortex-R5 inside | B |
| `docs/jetson-camera-vi-driver-notes.md:539` | the SoC. SLM-OS inherits a running RCE. The IVC channels Linux | B |
| `docs/jetson-camera-vi-driver-notes.md:541` | send after kexec might receive a stale completion or fail silently. | B |
| `docs/eviction.md:596` | the kexec path, PR-5, #968, removed in ADR 0018) through the 'slm_gpu_run_eviction_batch' FFI (#1020), and | H |
| `docs/eviction.md:692` | **Batched dispatch on hardware (#1020, 2026-10-30; measured on the kexec path, removed in ADR 0018).** One | H |
| `docs/eviction.md:725` | **GPU dispatch latency (#965, 2026-10-30; measured on the kexec path, removed in ADR 0018).** 'eviction stats' reports | H |
| `docs/eviction.md:761` | breakdown (#1037) showed inherit 39 ms and channel 42 ms, almost all | H |
| `docs/eviction.md:766` | of a rescan, the first dispatch is 4.1 ms: inherit 2.1 ms, channel | H |
| `docs/eviction.md:774` | **Hardware status (kexec path, history: removed in ADR 0018).** On 2026-10-29, jetson-nano-2 ran 10 power-cycled | H |
| `docs/eviction.md:776` | producer with '--preserve-for-kexec', ran 'slmos-kexec', turned on | H |
| `docs/eviction.md:779` | every boot (\|gpu − cpu\| = 6e-8). After kexec: | H |
| `docs/eviction.md:784` | \| Handoff found and channel inherited, dispatch failed with the #844 'ctxsw_mb6=0x00' "no side effect" class \| 6 \| | H |
| `docs/eviction.md:785` | \| Handoff found and channel inherited, dispatch failed with FECS_ERROR_PENDING ('mb6=0x15' / '0x21') \| 2 \| | H |
| `docs/eviction.md:786` | \| Handoff not found after kexec \| 1 \| | H |
| `docs/eviction.md:788` | That is 1/10 end-to-end, and 1/9 given a successful inherit, well | H |
| `docs/eviction.md:789` | below the roughly 65% per-boot rate #844 records for channel inherit. | H |
| `docs/eviction.md:791` | A second 10-boot run the same day changed one variable: 'slmos-kexec | H |
| `docs/eviction.md:793` | preserved across kexec (the default also starts the MNIST and | H |
| `docs/eviction.md:798` | At the time this was read as multiple preserved channels at kexec | H |
| `docs/eviction.md:806` | not the inherited channel's GMMU page tables, nor the shaders, cbufs | H |
| `docs/eviction.md:822` | The fix enumerates each inherited channel's whole VM from its inst | H |
| `docs/eviction.md:830` | The kexec helper then no longer needed '--no-helper' for GPU eviction | H |
| `docs/eviction.md:841` | kind=EVICTION_QNET handoff and inherited the channel, but the compute | H |
| `docs/eviction.md:845` | #969 (post-kexec channel-inherit infrastructure) landed. A fix depends on | H |
| `docs/eviction.md:847` | [#844](https://github.com/SLM-OS/SLM-Operating-System/issues/844). Post-kexec | H |
| `docs/eviction.md:848` | channel inherit succeeded on about 65% of boots on either board before | H |
| `docs/eviction.md:947` | under the allocator 'LOCK'. Its cross-CPU visibility inherits from | G |
| `docs/design/README.md:24` | \| [gpu-slm-handoff.md](gpu-slm-handoff.md) \| Historical (kexec path removed in ADR 0018): pre-kexec SLM model staging + bare-metal pushbuffer dis... | H |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:4` | > Jetson booted through a kexec from Linux. ADR 0018 (#1252) removed that | B |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:6` | > names ('slmos-kexec', the GPU channel helpers, the noshutdown and | B |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:93` | not Linux. SLM-OS does not need to ship or load this file as long as kexec | B |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:94` | inherits a live RCE. | B |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:211` | L4T's flow when Linux is the AP. Steps marked **inherited** can be skipped | B |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:212` | by SLM-OS if it kexecs from a Linux that already had RCE fully online (see | B |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:213` | §"Post-kexec considerations"). | B |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:297` | For a minimal SLM-OS port targeting IMX219, steps 1–3 are inherited from | B |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:298` | kexec, steps 4 and 8 can be omitted, and steps 5–7 + 9–11 must be ported. | B |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:317` | \| Boot handshake \| Pi 5 / Jetson BPMP path inherits a live BPMP from kexec; SLM-OS does not re-handshake. \| RCE requires HELLO + PROTOCOL + RESU... | B |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:319` | \| SMMU / IOVA \| BPMP IVC ring lives in cacheable carveout; BPMP accesses it directly with no IOMMU translation. \| RCE goes through SMMU stream '... | B |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:336` | ## Post-kexec considerations | B |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:338` | **Does Linux leave RCE running after 'slmos-kexec'?** With high probability, | B |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:339` | **yes** — and SLM-OS would inherit a live RCE just like it inherits a live | B |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:345` | no camera workload is running at kexec time, the autosuspend has likely | B |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:349` | reboot/shutdown path but **not on kexec** unless the kexec sequence | B |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:350` | explicitly calls it. The current 'slmos-kexec' script only suspends GPU | B |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:351` | (per 'scripts/jetson-kexec-slmos.sh:1-30' — same pattern docs reference) | B |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:354` | SLM-OS does not zero those carveouts, the state survives kexec. | B |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:358` | \| Pre-kexec RCE state \| Post-kexec required action \| | B |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:361` | \| Suspended (idle 5+ s before kexec) \| (a) Set 'TEGRA_PM_FWLOADDONE' bit again on 'rce-pm + 0x40' if the autosuspend cleared it — defensive; the ... | B |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:363` | **GPU-suspend pattern as reference.** 'scripts/jetson-kexec-slmos.sh' already | B |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:364` | runtime-PM-suspends the GPU before kexec to drain stale DMA (see | B |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:367` | before kexec. **Recommended for Phase 0:** do NOT add this yet. Test the | B |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:368` | "naive kexec, RCE just works" path first; add a suspend step only if | B |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:369` | post-kexec HSP probes show stale traffic. The L4T HELLO loop (discard until | B |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:403` | kexec"). Decision: file an MRQ_CLK_ENABLE for the RCE HSP clock | B |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:412` | means RCE was running at kexec time and SLM-OS inherits a live R5; | B |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:419` | inherits. | B |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:433` | Verified live on jetson-nano-1 (kexec from Linux): | B |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:472` | handshake doesn't get a response** from the inherited RCE firmware. | B |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:484` | 'EMPTY_INT_IE = 0x1' on both — left configured by Linux pre-kexec. | B |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:501` | reconfigured by Linux's pre-kexec runtime suspend (camera | B |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:508` | the camera firmware's HSP-VM ISR is torn down by Linux's kexec | B |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:511` | state change firing before SLM-OS's CPU sees the kexec. Holding | B |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:525` | Also tried (Path A from the avenue list) — pre-kexec | B |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:527` | Linux holds tegra-camera-rtcpu fully active across the kexec | B |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:530` | at kexec time. **Same failure mode** — RCE still doesn't drain | B |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:532` | RCE held actively running, post-kexec SLM-OS can't get its mailbox | B |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:534` | when runtime PM is pinned on. Likely candidates: Linux's kexec | B |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:537` | state change that fires before SLM-OS's CPU sees the kexec. | B |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:542` | 1. ~~**Pre-kexec RCE keep-alive.**~~ **TRIED 2026-04-26 — DOES NOT | B |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:543` | FIX THE HELLO BLOCK.** 'scripts/jetson-kexec-slmos.sh' now writes | B |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:544` | 'power/control = on' to 'tegra-camera-rtcpu' before kexec (boot | B |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:549` | 2. **Force pre-kexec camera activity.** Run a quick | B |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:551` | before kexec so the autosuspend timer hasn't fired. If HELLO | B |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:588` | SLM-OS post-kexec story changes: SLM-OS would need to load the FW | B |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:589` | itself, or kexec would have to happen *after* user-space had brought | B |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:592` | 2. **RCE SMMU stream-id post-kexec.** The DT pins | B |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:595` | - Does Linux's SMMU configuration for the RCE stream survive kexec? | B |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:596` | (BPMP's MC SID programming is sticky across kexec on T234 — needs | B |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md:607` | 3. **Post-kexec liveness validation.** What's the cheapest "is RCE | B |
| `docs/fact-sheets/components.md:18` | \| EL0 hardware verification \| ✅ 'usertest', 'mmaptest', 'userelf' shell verbs \| ✅ verified on pi-5-2 (under both coop and HW preempt) \| ✅ verif... | H |
| `docs/adr/README.md:25` | \| [0010](0010-kexec-vs-uefi-direct.md) \| Keep two Jetson boot paths, kexec from Linux and UEFI-direct \| accepted (backfilled) \| | A |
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
| `docs/fact-sheets/gpu-inference.md:28` | \| Operator toggle surface \| — \| — \| 'gpu use inference on/off' (master), 'model use-gpu <name> on/off' (per-model), 'gpu use sched on/off' (ai_... | H |
| `docs/fact-sheets/gpu-inference.md:34` | - **Jetson kexec channel inherit** — removed (ADR 0018, #1252). SLM-OS brings GA10B up from cold and creates its own channel on every boot (#1088);... | H |
| `docs/fact-sheets/ipc.md:3` | Message routing, pub/sub, shared buffers, priority-inheritance mutexes. | G |
| `docs/fact-sheets/ipc.md:26` | \| Priority-inheritance mutex \| ✅ (mutex.h) \| Same \| Same \| Same \| | G |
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
