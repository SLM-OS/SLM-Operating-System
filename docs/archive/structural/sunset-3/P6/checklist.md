# P6 checklist: hardware validation, kexec sunset Phase 3 (#1252)

Written 2026-12-04 by the P6 builder in Phase A, before any lab time, from
the brief (`P6/brief.md`) and the method sources it names. It is committed
to the integration branch before the first boot and not edited afterwards.
A row found wrong during the lab run gets a dated note under it, and the
original text stays.

## Conventions

- **Images.** "I-…" is an image built from the integration branch at the sha
  the orchestrator gives (`6ccbc328ce6329b3d7a38d593a87c0d44c2e12c7`, short `6ccbc328`; code head a8ebc124); "B-…" is an image
  built from the benchmark sha `2d6d4d0193b18db9e38deb6b1190cb0f30959ee2`
  (short `2d6d4d01`). Files, sha256 and build stamps: `P6/images.md`.
  Names: `jetson-prod` (`make kernel PLATFORM=JETSON_ORIN_NANO`),
  `jetson-test` (`make kernel-test PLATFORM=JETSON_ORIN_NANO`),
  `jetson-netsshd` (`... NET_SSHD=ON`), `pi5-test`, `pi5-prod`.
- **Identity on every boot.** The banner
  `/SLM-OS v0\.4\.0 build (\d{14}) \(([0-9a-f]{8})\)/` and, on a shell boot,
  `kernel status` →
  `/running kernel: SLM-OS \S+ \(build (\d{14}), sha ([0-9a-f]{8})\)/` must
  show the stamp and short sha of the image the row names (`images.md`). A
  `-dirty` suffix is recorded as such. Every capture file starts with the
  image name and its sha256 prefix.
- **Skill per row.** Benchmark images: the deploy skill and scripts as on
  `origin/main` (`git show origin/main:.claude/skills/deploy-and-test/SKILL.md`;
  scripts from the benchmark tree `/tmp/claude-1000/s/616464702231/scratchpad/bench`).
  Integrated images: the skill and scripts of the integration tree
  (`/tmp/claude-1000/s/616464702231/scratchpad/integ-wt`). Each row in
  `tables.md` names which one it used.
- **Commands.** Serial: `serial_send(..., capture_until="slmos>")`, each
  command in its own send starting with `"\n"` (TCU first-byte garble, C3
  note 2026-12-03; #1160). Where a row says "TCP shell", the command goes
  through the sunset-entry K4 method: `shellcmd.py <ip> <out> <timeout> <cmd>...`
  (`~/slmos-ref/derivatives/sunset-entry/methods/shellcmd.py`, copied to the
  scratchpad with `PROMPTS` pointed at the tree's `bench/475/prompts`),
  which writes one `===== <UTC> cmd:` block per command.
- **Expected.** A literal is in `"..."`, a regex in `/.../`. `N` is any
  number and is recorded. Where no source gives an expected value, the row
  says "record only".
- **Suite captures.** `serial_capture(timeout<=540, until_pattern="total failure|All test suites passed")`,
  no "panic"/"PANIC" in any pattern (test names contain it; a pattern word
  repeated in labctl's header line was counted as a halt in K5). The result
  is extracted with `jq -r .result` to a file, never pasted.
- **Boot captures (shell images).** From `power_cycle`/`power_on` return
  (or the deploy script's reboot) to `slmos>`:
  `until_pattern="slmos>|Unhandled Exception|ABORT"`, timeout 180 s
  (240 s on jetson-nano-1).
- **Power.** After any SD Linux `systemctl poweroff`: wait for ping to
  stop, `power_off`, at least 45 s (measured with `date`), `power_on`;
  never `power_cycle` (#1329). From a running SLM-OS, `power_cycle` is fine.
  jetson-nano-2 reaches SD Linux only through F11 (skill Step 2J.1).
- Every ESP change goes through `jetson-uefi-deploy.sh`; every invocation
  (including `--check`) is logged in `P6/<cell>/esp-transactions.tsv` with
  its fsck before/after; every power-on in `power-ups.tsv`.

## Boot lines read on every Jetson boot of a shell image (rows J1-J9)

Read from the boot capture. "I only" rows check a change made in this run;
on benchmark boots they are recorded for comparison.

| Row | What | Expected (pass) | Source |
|---|---|---|---|
| J1 | Boot to prompt | `slmos>` reached; no `Unhandled Exception`, `ABORT`, `KERNEL PANIC` | C3 S1 |
| J2 | Entry | `"[INFO] Boot source: UEFI-direct (EFI stub)"`, `"[INFO] Running at EL2 (VHE) on Jetson Orin Nano"`; **no** `unsupported entry` line | C3 B2; D5 |
| J3 | Identity | banner and `kernel status` as in Conventions | common-rules |
| J4 | RNG | `/\[RNG\] init: source=\S+ rng_seed=0B kaslr_seed=0B efi_rng=32B/` and **no** `"[WARN] RNG firmware seed absent"` | C3 B14; `kernel/src/rng.c:310`, `main.c:539`; R3 boots (`efi_rng=32B`) |
| J5 | NC block (I only: P2 moved the NC allocator start to +0x1000 on Jetson) | `"[INFO] NC memory: 0xbde00000 - 0xbe000000 (2048 KB)"` and `/\[INFO\] NC memory: clean\+invalidate by VA, 32768 lines of 64 B, N us; 0 changed, 0 restored in the first 20 KB/`; record the first NC address in the xHCI lines (`/post-address local devctx=0x(bde[0-9a-f]+)/`, slot 1): it should sit below the benchmark's (0xbde09980 at 94f8d160, R3 boot-01:1346) | C3 B5; R3 `boot-01.txt:1164-1165`; P2 diff (`ncmem`) |
| J6 | xHCI cold bring-up and USB enumeration (I only: P2 removed the inherited-slot scrub, the slot probe and the address-3 handoff) | `"[INFO] xhci: UEFI-direct boot — bringing XUSB up from cold"`; `/xhci: slot 1 addressed \(speed=3, port=6, BSR=0, address 1\)/`; `/xhci: slot 2 addressed \(speed=3, port=6, BSR=0, address 2\)/`; `/usb_core: using HCD-assigned device address [12] after initial descriptor/` (benchmark text: `reusing inherited device address`, D2); `/usb_core: hub port 3: CDC-ECM device — binding \(vid=0x0bda pid=0x8153\)/`; `"[INFO] xhci: hot-plug ready — waiting for USB device attach"`; `"[INFO] Network interface initialized: usb0 (usb-cdc-ecm)"`. **Fail if** any `xhci:` or `usb_core:` `WARN`/`ERROR` line (`ADDRESS_DEVICE(BSR=0) cc=`, `SET_ADDRESS failed`, `XUSB cold bring-up failed`). Recorded: on I boots no line contains `inherited-slot`, `slot3 handoff`, `slot1 fdt-node` or `inherited DCBAA` | C3 N1; R3 `boot-01.txt:1308-1402`; P2 diff (`xhci*.c`, `usb_core.c`) |
| J7 | eth0 | `/\[INFO\] pcie-c8: link up: LTSSM 0x11 Gen1 x1/`, `"[INFO] rj45: PCIe C8 powered; RTL8168 driver may register"`, `/\[INFO\] rtl8168: up, MAC 3c:6d:66:b5:49:08/`, `"[INFO] Network interface initialized: eth0 (rtl8168)"` | C3 N2 |
| J8 | GPU cold bring-up | `"[INFO] GA10B cold bring-up complete — GPU compute available"`; `/mnist-gpu: 8-op pipeline installed \(v7\)/`, `/sched-mlp-gpu: 8-op pipeline built \(v7, kind 1, stored\)/`, `/eviction-qnet-gpu: 9-op pipeline built \(v7, kind 2, stored\)/`, `/\[oplib-cold\] attached to channel 1 .* 6 ops at Simt/` | C3 G1-G6 |
| J9 | Models and clocks | `/\[INFO\] Boot model qwen2\.5-1\.5b-instruct-q4_k_m\.gguf: 1065 MiB/` and `"[INFO]   1 boot model(s) at /boot/models"` (nano-2); `/\[INFO\] EMC: 3199 MHz at the end of boot \(N checks, 0 drops\)/`; five `/cpufreq: CPU [1-5] NDIV 157 \(2009 MHz\) -> 135 \(1728 MHz\)/` | C3 B3, B7, B12 |

## Cell (a): jetson-nano-2 suite, 10 I + 3 B, interleaved

Order: **I I B I I I B I I I B I I** (13 boots). Each boot starts from
SD Linux with a session deploy of that boot's test image, so the board's
default image is never replaced:
`scripts/jetson-uefi-deploy.sh --session <ip> <image>` from the matching
tree (the script reboots into it once). Capture from the script's return.

| Step | Command | Expected (pass) | Source |
|---|---|---|---|
| a0 | Before state: `run_health_check`, `bindings_list` + `actuation_status(recovery_mode)`, F11 → SD Linux, `--check` → `P6/a/before-check.txt` | `SLMOS.efi` `e639471193f089e7`, BootOrder `0009,...`, no BootNext, no `.prev`/session leftovers (Step 1b record) | brief "Lab rules"; skill Step 1b.7 |
| a1 | Per boot: F11 → SD Linux; `--session` deploy of I-jetson-test or B-jetson-test; suite capture as in Conventions; save `~/slmos-ref/derivatives/sunset-3/P6/a/{integ,bench}-NN.txt` | `esp: EFI/SLMOS/SESSION.efi sha256=<image prefix>`; capture shows `Boot source: UEFI-direct` and the image's banner | C1 brief step 3; skill 2J.3 |
| a2 | Summary reached | `/\[(PASS|FAIL)\] .*total failure|All test suites passed/` present; per-suite `Failed:` counts add up to the summary total | R4 brief step 4 |
| a3 | Classify I boots: `<integ>/scripts/hw-suite/classify.sh <integ>/scripts/hw-suite/known-failures-jetson.txt <I captures>`; B boots: the same merged list on the B captures, run separately → `classify-integ.txt`, `classify-bench.txt` with exit codes | **I: exit 0 on every boot**, except a failure of #1262 `test_wake_during_switch_out` or #1284 `test_preempt_flag_follows_migrated_task`, which is allowed and reported (C1 / R4 named intermittents). B: reported separately, no bar | brief (a); R4 Amendment 1 |
| a4 | Launch path, every boot: `grep -a -o 'slm-launch-path\] [a-z_]*: rc=[0-9-]* path=[a-z]*'` | two lines per boot, `test_slm_launch_defaults_to_gpu_auto: rc=0 path=program` and `test_slm_launch_gpu_on_requires_a_program: rc=0 path=program` | C1 (c) |
| a5 | Entry assertion, every I boot | `/boot-entry: boot source 2 \(UEFI-direct\), jetson build 1/` (`kernel/tests/test_boot_entry.c:86` at P3); its suite has no failure. B boots do not have this test | brief (a); P3 critic F1 |
| a6 | Halts (board lines only, excluding the labctl header line) | 0 lines matching `/System halted|PAGE FAULT|KERNEL PANIC/` | K5 method note |
| a7 | J5, J6 boot lines on I boots (the test kernel prints the same boot log before the suite) | as J5, J6 | orchestrator message |
| a8 | Recorded, not graded: every `coherency litmus scale N: R rows in X ms` line; #1124 occurrences with time since power-on; `boot model(s)` line | record only | C1 (d), (e) |
| a8b | #1139 and #1228 on every UEFI suite boot (cells (a) and (d), I and B counted separately; orchestrator item, 2026-12-04) | record only: #1139 = a line `/task never ran/` (`daif_probe task never ran`, `PAN check task never ran`) or a failure of `test_task_entry_unmasks_irq` / `test_kernel_pan_not_armed` together with `test_multicore_basic`; #1228 = a `PAGE FAULT` block whose `ELR (PC)` line names `pmm_alloc_pages` (and `x30` `task_create*`). Count per boot and per arm | issues #1139, #1228 (bodies) |
| a9 | After: F11 → SD Linux; `--check` → `after-check.txt` | identical to a0 (no `SESSION.efi` left: `--session-clear` if the script left one) | brief |

## Cell (b): jetson-nano-2 boot_test, production image as the default

| Step | Command | Expected (pass) | Source |
|---|---|---|---|
| b1 | From SD Linux: `BOOT=none <bench>/scripts/jetson-uefi-deploy.sh <ip> <B-jetson-prod.bin>` (replacing deploy, `SLMOS.efi.prev` = e639…), `systemctl poweroff`, `power_off` ≥ 45 s | `esp: EFI/SLMOS/SLMOS.efi sha256=<B prefix>`, `.prev` `e639471193f089e7`, fsck clean | skill `--runs` form |
| b2 | `boot_test(jetson-nano-2, runs=3, timeout=180, pattern="slmos>", output_dir=/var/lib/labctl/output/sunset3-P6-b-bench-K)` × 4 (12 runs) | every run reaches `slmos>`; per-run seconds recorded (benchmark arm, at least 10 runs) | brief (b); C3 S1 note (boot_test reports seconds to `slmos>`) |
| b3 | One serial `kernel status` after the last benchmark run | B stamp, sha 2d6d4d01 | J3 |
| b4 | F11 → SD Linux; `--restore`; `BOOT=none <integ>/scripts/jetson-uefi-deploy.sh <ip> <I-jetson-prod.bin>` | `.prev` `e639…` again, `SLMOS.efi` = I prefix | skill |
| b5 | `boot_test(..., runs=3, ...)` × 6 and `runs=2` × 1 (20 runs, seven calls), output dirs `sunset3-P6-b-integ-K` | **20/20 reach `slmos>`**; seconds per run recorded | brief (b) |
| b6 | `kernel status` after the last run | I stamp, `<integ8>` | J3 |
| b7 | Medians | **pass: median(I, 20 runs) ≤ median(B, 12 runs) + 2 s**; both medians and every run in `tables.md` | brief (b) |
| b8 | F11 → SD Linux; `<integ>/scripts/jetson-uefi-deploy.sh --restore <ip>`; `--check` | `SLMOS.efi` `e639471193f089e7`, no `.prev` | brief "Lab rules" |

The boot_test pattern is `slmos>` only (no PANIC word, lab gotchas note).
Benchmark runs first and integrated second, back to back on the same day;
the order is recorded.

## Cell (c): jetson-nano-2 production rows, 2 boots per image

Order: **B I B I** (cold `power_cycle` per boot, image as a session image:
`--session` from SD Linux; boots by the script's reboot). Row commands on
the TCP shell (K4 method) at the eth0 or usb0 address read from
`ifconfig`; `kernel status` and the boot lines from serial. Files
`~/slmos-ref/derivatives/sunset-3/P6/c/{bench,integ}-0N.txt`.

| Step | Command | Expected (pass) | Source |
|---|---|---|---|
| c1 | J1-J9 | as J1-J9 | — |
| c2 | `kernel status`; `cpu`; `clocks` | J3; NDIV line all six `135/1728`; `/emc\s+3199 MHz/`, `/gpc0clk\s+1020 MHz/`, `0 drops` | K4 file head; C3 S3, S9 |
| c3 | `lua-admin -e "local b,a=slm.gpu_run_mnist() print(a, b and #b)"` | `"3	40"` | K4; C3 note (lua-admin) |
| c4 | `nvgpu cold check` | `/check sched: PASS - argmax 8/` and `/check eviction: PASS - row 0 score bits 0x3f2c733./` | K4; C3 S25 |
| c5 | `sched stats` (record `Policy:`); `gpu use inference on`; `gpu use sched on`; `sched policy ai_mlp`; `bench sched-policy`; `sched stats`; restore `sched policy <recorded>`, `gpu use sched off`, `gpu use inference off` | after the bench, under `GPU dispatch (ai_mlp):` `/Attempts:\s+N, ok N, fallback N/` with **ok > 0** | K4 (ok 1 / 2 of 1001); C3 S26 |
| c6 | `nvgpu oplib smoke 0`, `2`, `3`, `5`, `6`, `12` (six sends) | each `/smoke: op_kind=N dispatched: PASS \(N output bytes verified zero\)/` | brief (c); C3 S23 |
| c7 | `slm load /boot/models/qwen2.5-1.5b-instruct-q4_k_m.gguf` | `/\[slm\] zero-copy from boot memory, N ms/`, `/\[slm\] loaded handle=0/` | K4; C3 S17 |
| c8 | `slm launch 0 --ctx 512 --sampler greedy --gpu on` | `/backend=GPU program\(launches=N barriers=N batch=64 arena=NMB weights=64KB\)/` (K4: `launches=423 barriers=310 batch=64 arena=19MB`); a `backend=CPU` or `GPU+CPU` line is a fail | K4; C3 S18 |
| c9 | `@p1`, `slm gpu profile 0`, `@p2`, `slm gpu profile 0`, `@p3`, `slm gpu profile 0` (shellcmd.py; `@pN` = `slm reset 0` + `slm prompt 0 --raw --max 256 "<bench/475/prompts/pN.txt>"`) | `/\[slm\] ttft=N ms  decode=N\.NNN tok\/s  total=N ms tokens=256 bytes=N stop=max/` per prompt; decode recorded. **Pass: mean of the six I decode values (3 prompts × 2 boots) within ±2 % of the mean of the six B values from this run.** Reply bytes recorded (K4: 1376 / 1221 / 1277) | brief (c); K4 |
| c10 | `slm outcheck 0` | `/slm outcheck: PASS \(identical\), N prompt tokens, 16 steps, first difference at step -1/` | K4 |
| c11 | `slm close 0`; `ls /boot/models` | `"Closed session 0"`; listing contains `qwen2.5-1.5b-instruct-q4_k_m.gguf` | C3 S13, S21 |
| c12 | `usertest`; `mmaptest`; `userelf` | `"[USERTEST] hello"` + `"usertest: ok"`; `"[MMAPTEST] mmap+write+read+munmap ok"` + `"mmaptest: ok"`; `"[ELFTEST] hello from EL0 ELF"` + `"userelf: ok"` | C3 S10-S12 |
| c13 | RNG boot line | J4 | brief (c) |

prompt files: `bench/475/prompts/p{1,2,3}.txt`, sha256 p1 `d182eeb3…cbaea0`,
p2 `52f9851f…fe11f3`, p3 `9c4d95b6…b9ad0` (same in both trees).

### Networking (NET_SSHD images, at least one boot each; R3 method)

Order: **B then I**, each by replacing deploy + `power_off`/≥ 45 s/`power_on`
(replacing, so that `reboot` in row g18 comes back to the same image),
restored with `--restore` after each.

| Step | Command | Expected (pass) | Source |
|---|---|---|---|
| n1 | J1-J9 boot lines; `kernel status` | as J; the NET_SSHD image's stamp; `[SSHD] listening on port 2222` | R3 |
| n2 | `ifconfig` until both bound (≤ 60 s), saved to a file | `eth0: flags=UP,DHCP(bound)` and `usb0: flags=UP,DHCP(bound)`, each with `ether` and `inet` | R3.1; skill smoke step 2 |
| n3 | `adduser root <random pw>`; `iperf3d start` | `"adduser root: ok"`; `/iperf3d: listening on port 5201/` | R3.2 |
| n4 | host: `IPERF3=<scratch>/iperf3-wrap.sh <tree>/scripts/tests/jetson-uefi-net-smoke.sh --ifconfig <file> --require eth0,usb0 --password <pw>` (wrapper: `exec ssh -o BatchMode=yes root@192.168.4.136 iperf3 "$@"`, as `2b/scripts/iperf3-wrap.sh`) | **12** lines `/net-smoke: (eth0|usb0)\s+(dhcp|ping|arp|tsh|ssh|iperf3)\s+PASS/` and `"net-smoke: PASS"`, exit 0 | R3.3; skill "Networking smoke mode" |
| n5 | eth0 iperf3: `docs/evidence/usb0-1318/bench.sh <dir> eth0:<eth0 ip>` (3 × 10 s each direction from test-pc, `-J`) | medians of `end.sum_received.bits_per_second`, rx (test-pc → board) and tx (`-R`). **Pass: I median within 10 % of B median, each direction** (R3 reference 941.3 / 940.4) | R3.4; brief (c) |
| n6 | `ifconfig eth0 down`; usb0 iperf3: `bench.sh <dir> usb0:<usb0 ip>`; `ifconfig eth0 up` | as n5 for usb0 (R3 reference rx 310.7-310.9, tx 326.6-326.9); eth0 down during the usb0 runs so the traffic is on usb0 | R3.5-R3.8 |
| n7 | `iperf3d stop` | reply recorded | R3.12 |

## Cell (d): jetson-nano-1 via the #1311 loop (I images only)

nano-1's BootOrder and `SLMOS.efi` are not changed. All scripts from the
integration tree.

| Step | Command | Expected (pass) | Source |
|---|---|---|---|
| d0 | `power_cycle` → SD Linux (cold boot falls through), `--check` → `before-check.txt`; `jetson-uefi-loop.sh <ip> status` → `before-loop-status.txt` | `SLMOS.efi` `2344cca7bd49a259`, BootOrder `0002,0001,...`, `loop: not armed`, ESP has no models (Step 1b) | K5; brief |
| d1 | `--put <ip> /home/john/models/SmolLM2-135M-Instruct.Q4_K_M.gguf slmos/models/SmolLM2-135M-Instruct.Q4_K_M.gguf` | `esp: slmos/models/SmolLM2-135M-Instruct.Q4_K_M.gguf sha256=8030f04528538d47`, fsck clean | K5 (`state/nano1-esp-01-put-model.txt`) |
| d2 | Suite: `--session <ip> <I-jetson-test.bin>` (boot 1), then `power_cycle` → SD Linux, `ENTRY_LABEL="SLM-OS Session" jetson-uefi-loop.sh <ip> arm 2` (boots 2-3); suite capture per boot (timeout ≤ 540) | `Boot source: UEFI-direct`, I banner; `"[INFO]   1 boot model(s) at /boot/models"` | K5 |
| d3 | Classify each against `<integ>/scripts/hw-suite/known-failures-jetson.txt` | **exit 0**; `test_net_driver_registered` (#1273) may fail only when the same capture has `/pcie-c8: .*msi.*rc=-35/` (#1340); a5 entry line present; a4 two `path=program`; 0 halts | brief (d); K5 |
| d4 | Camera: production image as session (`--session` boot 1, then `arm 2`), 3 boots; per boot the five C4 steps: `imx219`; `csidiag`; `csidiag`; `lua-admin /mnt/files/camera_metrics.lua 20 imx219-0`; `lua-admin /mnt/files/demo_imx219_mnist.lua` | exactly the C4 checklist's "Expected" and "Fail if" cells, steps 1-5 (`CHIP_ID:\s+0x0219 \(expect 0x0219\)`, `CAPTURE SUCCESS — 1640x1232 T_R16`, `capture_status: status=1`, `metrics summary phase=b2b n=20 success=20 status_hist=1:20 frame_id_monotonic=yes`, `Predicted digit: [0-9]`, `Demo Complete`); boot log `cam_i2c cold: I2C3 parent=102 rate=136000000 Hz, clock on, reset pulsed, controller programmed` | C4 checklist; brief (d) |
| d5 | On camera boots also: `ls /boot/models` | lists `SmolLM2-135M-Instruct.Q4_K_M.gguf` | K5 |
| d6 | Compare with K5 (same board, benchmark sha): any failure on a d-boot that K5 did not show is reported | record | brief (d) |
| d7 | Restore: `jetson-uefi-loop.sh <ip> disarm` (until `loop: disarmed`, hook removed); `--session-clear`; `--rm <ip> slmos/models/SmolLM2-135M-Instruct.Q4_K_M.gguf`; remove the `slmos/` folder if the script leaves it (K5 removed it); `--check`, loop `status` → `after-*.txt`; `systemctl poweroff`, ping stops, `power_off` | `--check` and loop status identical to d0; ESP tree `EFI/SLMOS/SLMOS.efi`, `EFI/L4T/l4t.efi`; board off | brief; K5 board states |

## Cell (e): pi-5-1

Pi 5 images copied to the main checkout's `build/kernel/` as
`sunset3-{integ,bench}-pi5-{test,prod}.img` (labctl allowed read path;
deleted at the end). Card checks first: `sdwire_info` (one FAT partition
`SLMOS`), `sdwire_cat config.txt` (`kernel=kernel_2712.img`), `sdwire_ls`
(no `.prev`) → `before-ls.txt`.

| Step | Command | Expected (pass) | Source |
|---|---|---|---|
| e1 | Suite boots, order **I I B I I B I**: `sdwire_update(pi-5-1, partition=1, copies=["<img>:kernel_2712.img.new"], renames=[...], reboot=true)` (first deploy: rename `kernel_2712.img:kernel_2712.img.prev`, then `.new` → `kernel_2712.img`; later deploys replace `kernel_2712.img` and keep `.prev`); suite capture as in Conventions → `P6/e/{integ,bench}-NN.txt` | I or B banner; summary reached | skill Step 2 (Pi 5) |
| e2 | Classify: `classify.sh <tree>/scripts/hw-suite/known-failures-pi5-1109.txt <captures>` (I and B separately) | **pass: no failure on an I boot that is neither on the list nor seen on a B boot of this run** | brief (e) |
| e3 | Entry line on I boots | `/boot-entry: boot source 1 \(direct load\), jetson build 0/` | `test_boot_entry.c` (P3) |
| e4 | boot_test: deploy I-pi5-prod the same way; `boot_test(pi-5-1, runs=3, timeout=120, pattern="slmos>")` × 3 and `runs=1` × 1 | **10/10 reach `slmos>`**; seconds recorded | brief (e) |
| e5 | Network at boot (from the I-pi5-prod boot capture) | record every `Network interface initialized:` / `DHCP` line, or note that none appears | brief (e) |
| e6 | `kernel status` on the last boot | I-pi5-prod stamp, `<integ8>` | J3 |
| e7 | Restore: `sdwire_update(..., deletes=["kernel_2712.img"], renames=["kernel_2712.img.prev:kernel_2712.img"])`; `sdwire_ls` → `after-ls.txt`; `kernel8.img` untouched; if `slmstore/` changed, record it and put the listing back; power off | `kernel_2712.img` 6935256 B, mtime 2026-10-29T04:54:04Z; no `.prev`; listing matches `before-ls.txt` | brief; Step 1b record |

## Cell (f): refusal, jetson-nano-2 (I-jetson-prod ELF)

| Step | Command | Expected (pass) | Source |
|---|---|---|---|
| f1 | F11 → SD Linux; `ls -la /root` → `before-root.txt`; `scp I-jetson-prod.elf root@<ip>:/root/slmos-sunset3-integ-prod.elf`; `ssh … 'sync; sha256sum /root/slmos-sunset3-integ-prod.elf; ls -la /usr/local/bin/slmos-kexec; sha256sum /usr/local/bin/slmos-kexec'` | sha256 equals `images.md`; `slmos-kexec` is the board's installed one (Step 1b) | brief (f) |
| f2 | `ssh -o ServerAliveInterval=2 -o ServerAliveCountMax=2 root@<ip> 'setsid nohup sh -c "sleep 20; slmos-kexec --helpers=none /root/slmos-sunset3-integ-prod.elf" > /tmp/slmos-kexec.log 2>&1 < /dev/null &'`, then at once `serial_capture(jetson-nano-2, timeout=170, until_pattern="P6F-NEVER-MATCHES")` → `P6/f/refusal.txt` (the capture starts before the kexec fires and runs ≥ 120 s after it) | the capture contains Linux's kexec tail, then the I banner, then exactly `"unsupported entry: Jetson boots UEFI-direct only (boot source: direct load); halting"` | D5; D6.4; `--helpers=none` = `--no-helper` (`scripts/jetson-kexec-slmos.sh:98`), no Linux GPU helper starts; the GPU suspend (#9) stays on |
| f3 | Lines after the refusal line | **none** matching `/PMM|GIC|smp|SMP|bpmp|BPMP|slmos>/` | D6.4 |
| f4 | Liveness: host `ping -c 5 -W 1 <ip>`; `serial_send(jetson-nano-2, data="\n", capture_until="slmos>", capture_timeout=10)` | ping 100 % loss; serial reply contains nothing but the echoed newline (no prompt, no line) | D6.4 |
| f5 | `power_off`, ≥ 45 s, `power_on`; boot capture | UEFI-direct boot to `slmos>`; `kernel status` = the board's own `SLMOS.efi` image (`e639471193f089e7`; its stamp recorded), not the I stamp | brief (f) |
| f6 | F11 → SD Linux; `rm -f /root/slmos-sunset3-integ-prod.elf /tmp/slmos-kexec.log && sync`; `ls -la /root` → `after-root.txt`; `--check` | `/root` listing equals f1's; `--check` equals the Step 1b record | brief (f) |

## Cell (g): benchmark re-baseline on I-jetson-prod at UEFI default clocks

Board jetson-nano-2, I-jetson-prod (no `cpu ndiv`, no clock pinning). Every
block below starts and ends with `cpu` (NDIV line) and `clocks` (`emc`,
`gpc0clk`, `emc hold`), recorded with the values. Commands on serial unless
marked TCP shell; one capture file per block
`~/slmos-ref/derivatives/sunset-3/P6/g/gNN-<name>.txt`. Rows come from
`P5/touched.md` "P6 (g) pending rows" on `origin/kexec-sunset/p5-docs`
(c7dc7382); the method column is what the target doc states.

| Row | Doc and line (P5 c7dc7382) | Command | Method the doc states | Recorded value |
|---|---|---|---|---|
| g01 | `benchmarks.md:163`, `:182`, `:905` | build host, integrated tree after the I-jetson-prod build: `stat -c %s build/kernel/slmos.bin`; `aarch64-none-elf-size build/kernel/slmos.elf` (Berkeley) and `-A` | table "Binary (.bin), ELF text, ELF data, ELF bss" in KB (no method line; KB taken as bytes / 1024, rounded, raw bytes recorded too) | bin KB, text, data, bss |
| g02 | `benchmarks.md:176`, `:902`; `perf/context-switch.md:12, 42`; `performance.md:17`; `tutorials/performance.md:90` | `bench context`, 6 runs | 99 round trips per measurement, average (`benchmarks.md` "Context Switch Latency"); ledger rule: ≥ 5 raw runs, mean of the run means, spread stated, counter 32 ns per sample (`perf/context-switch.md` "Rule") | every run's printed lines; mean of run means; sd |
| g03 | `benchmarks.md:177`, `:903`; `performance.md:46` | `bench ipc`, 3 runs | 100 iterations, send+receive round trip, total and average | average per run, median |
| g04 | `benchmarks.md:178-179` | `bench shared`, 3 runs | 4 KB buffer, 1000 iterations, 64-byte stride; write and read GB/s | write / read per run, median |
| g05 | `benchmarks.md:180`; `performance.md:32` | `bench irq`, 3 runs | deviation from the 10 ms tick over 20 consecutive samples; min / avg / max / jitter | per run, median avg |
| g06 | `benchmarks.md:181`, `:603`, `:906` | `model bench mnist 200`, 3 runs | `model bench mnist 200` average (the Pi 5 row's method, `benchmarks.md:602`, `:641`) | mean latency ms |
| g07 | `benchmarks.md:756` block | `model profile on`; `model bench mnist 100`; `model profile show` | "Captured via `model profile on; model bench mnist {200\|100}; model profile show`", Jetson 100 iterations | per-op table, total/inf |
| g08 | `benchmarks.md:396-401` | `bench sched-policy --workload mixed --all`, 3 runs (synthetic weights, the build default); median by DL-miss % | "Three `bench sched-policy --workload mixed --all` runs per build; median (by DL-miss%) reported" | per policy: DL-miss %, p50, p99, CPU-cov, tasks/s. `real` rows need an `AI_WEIGHTS=real` build: stay "—" unless the orchestrator adds one |
| g09 | `benchmarks.md:841` block | `infer batch status`; for N in 1, 2, 4, 8, 16 and mode in off, on: `infer batch <mode>`; `bench infer-stress N 50` (25 for N = 16) | `bench infer-stress N [iters]`, iters 50 for N ≤ 8 and 25 for N = 16, `batch_size = 8`, `timeout_us = 5000` (defaults) | req/s, min/avg/max µs, batches_full / timeout / singleton per row |
| g10 | `benchmarks.md:904` | from cell (b): median seconds power-on → `slmos>` of the 20 I runs; and, if the capture has per-line times, banner → `slmos>` | "measured from first serial output to shell prompt" (`benchmarks.md:155`); the boot_test figure includes firmware, so both are given and labelled | s |
| g11 | `cross-platform-inference-bench.md:70-72` | `bench matmul 50`; `bench quant 50` | the doc's Jetson capture procedure (`bench matmul 50`, `bench conv 200`, `bench quant 50`); FP32 row from `bench matmul`, FP16 and INT8 rows from `bench quant` | iters, avg latency, GFLOPS / GOPS |
| g12 | `cross-platform-inference-bench.md:99` | `bench conv 200` | same procedure. Note: P5's list calls `:99` the energy row; at c7dc7382 `:99` is the Conv2D Jetson row, and the energy section (`:143-150`) says energy under SLM-OS is not measured | iters, avg latency, MFLOPS |
| g13 | `work-stealing-bench.md:102-103` | `bench stealing 16` × 3 on I-jetson-prod (Jetson default `ENABLE_WORK_STEALING=ON`, `CMakeLists.txt:2491-2493`) and on an I build with `WORK_STEALING=OFF` | `bench stealing 16` at the shell, wall-clock ms and per-CPU distribution; ON "3 consecutive runs" | needs an extra I image (`make kernel PLATFORM=JETSON_ORIN_NANO WORK_STEALING=OFF`): **orchestrator to confirm** |
| g14 | `eviction.md:692` block | `eviction policy mlp`; `gpu use inference on`; `gpu use eviction on`; `bench eviction`; `eviction stats`; `bench eviction-e2e --policy mlp`; `eviction stats`; then `gpu use eviction off` and `bench eviction-e2e --policy mlp` again (CPU-only fault rates) | as the block: attempts / ok / rate-limited / errors / oversize, fault rates GPU vs CPU-only, average select latency | needs `EVICTION_MODELS=ON` (C3 S27 note: the default image reports `Models: stubs`, 0 GPU dispatch): **orchestrator to confirm an I `EVICTION_MODELS=ON` image**. The producer self-check and `--batch 256` bullets came from the Linux producer (removed); the cold pipeline is fixed at 64 rows (`fact-sheets/gpu-inference.md:28`): not re-measurable, reported as such |
| g15 | `eviction.md:727` block | `eviction stats gpu-reset`; `bench eviction-e2e --policy mlp`; `eviction stats` | `GPU dispatch time: avg … us, min … us, max … us over N (avg R rows); first … us incl. bring-up` | same image as g14. The per-op split (`Last pipeline ops:`) was removed in #1252: not measurable |
| g16 | `fact-sheets/gpu-inference.md:28` | sched: `gpu use inference on`; `gpu use sched on`; `sched policy ai_mlp`; `bench sched-policy` five times, ≥ 1 s apart (one GPU-served pass per 50 ms window); `sched stats`. Eviction: g15's `GPU dispatch time` | per GPU-served pass time from the `GPU dispatch (ai_mlp):` `Time:` line; eviction per decision from g15 | ms; if the line says `no steady-state samples`, that is the value recorded |
| g17 | `ssh.md:169` | NET_SSHD I boot (cell (c) networking, replacing deploy): `sshd fingerprint`; `reboot`; boot capture; `sshd fingerprint` | "proven by `sshd fingerprint` returning the same value" | both fingerprints; same / different. Recorded fact: `/mnt/files` is RAM-backed on Jetson (skill smoke step 6), so a change is possible and is reported, not judged |
| g18 | `performance.md:58` | boot line `/Free pages:\s+N \(N KB\)/` from the I-jetson-prod boot capture | "Free at Boot" in MB | MB = KB / 1024 |
| g19 | `performance.md:72-75` | `bench gpu`, 3 runs | 4 KB buffer, alloc / sync_for_gpu / sync_for_cpu / free ns, data integrity | per run, median |
| g20 | `performance.md:82` | `bench isolate` | CPU 2 isolated, 8 tasks on the other 5, 0 reach CPU 2: PASS | PASS/FAIL line |
| g21 | `performance.md:88` | `bench smp`, 3 runs | 3 consecutive runs, all 5/5 CPUs COMPLETED | per run |
| g22 | `performance.md:18, 33, 47` (1-core rows) | none | "the 1-core rows were an April 2026 single-core build" | not re-measured unless the orchestrator asks for a single-core build; reported as not done |

## Board states (`P6/board-states.md`)

Before and after on each board, side by side: `run_health_check`,
`bindings_list` + `actuation_status`, claim, and

- jetson-nano-2: `--check` (expect `SLMOS.efi 9193472 e639471193f089e7`,
  BootOrder `0009,0001,0008,0007,000D,000C,000B,000A,0003,0005,0002,0004,0000,0006`,
  no BootNext, no `.prev`/`SESSION.efi`), `/root` listing; ends off.
- jetson-nano-1: `--check` (`SLMOS.efi 8930304 2344cca7bd49a259`, BootOrder
  `0002,...`), loop `status` (`not armed`), ESP tree without models; #1311
  hook disarmed, `--session-clear` run; ends off.
- pi-5-1: `sdwire_ls` (root and `slmstore/`), `kernel_2712.img` restored
  from `.prev`; ends off.

## Things the brief does not settle (for the orchestrator before Phase B)

1. **Extra integrated images for (g):** g13 needs `WORK_STEALING=OFF`; g14/g15
   need `EVICTION_MODELS=ON`; g08's `real` rows need `AI_WEIGHTS=real`;
   g22 needs a single-core build. Without them those rows are reported as
   not measured.
2. **Board for g08 and g09:** the docs measured them on jetson-nano-1; the
   brief puts (g) on jetson-nano-2. Planned on nano-2 (the same production
   image and clocks as the rest of (g)); the board is recorded in the table.
3. **g10 kernel-init time:** labctl captures may carry no per-line times;
   then only power-on → `slmos>` is available, labelled as such.
4. **(b) arm order:** the benchmark's 12 runs first, then the 20 integrated
   runs, on the same day (switching images per call would add an F11 round
   trip per switch).
5. **(c) TCP shell:** the row commands use the K4 TCP-shell method (the
   benchmark reference for these rows); boot lines and `kernel status` are
   read on serial. `coherency litmus` is not run on these boots (#1351).

Status at commit (2026-12-04): the orchestrator's go message gave no ruling
on items 1-5, so the plan above applies as written: no extra images are
built (g08 `real`, g13 OFF, g14, g15, g22 are reported as not measured),
g08 and g09 run on jetson-nano-2, (b) runs benchmark first, (c) uses the
TCP shell.
