# P6 results: integrated tree vs benchmark on hardware (#1252)

Run 2026-12-04 by the P6 builder. Arms:

- **I** is the integrated tree at `6ccbc328`.
- **B** is the benchmark, main at `2d6d4d01`.

Image names and shas are in `images.md`. The bars are in `checklist.md`. Evidence is in `~/slmos-ref/derivatives/sunset-3/P6/{a,b,c,d,e,f,g,state}/`. Every capture file starts with the image name and sha.

Board order: jetson-nano-2 (cells a, b, c, f, g), then jetson-nano-1 (d), then pi-5-1 (e).

## Summary

| Cell | Board | Result | Numbers |
|---|---|---|---|
| (a) suite, UEFI-direct | jetson-nano-2 | **pass** | I 10/10, B 3/3 classify exit 0; same 9 listed failures on every boot; 0 halts |
| (b) boot time | jetson-nano-2 | **pass** | median power-on → `slmos>`: I 38.4 s (20/20), B 38.6 s (12/12); bar ≤ B + 2 s |
| (c) production rows | jetson-nano-2 | **pass** | 2 I + 2 B boots; decode mean I 53.726 / B 53.687 tok/s (+0.07 %); outcheck identical |
| (c) networking | jetson-nano-2 | **pass** | smoke 12/12 both; eth0 iperf3 I 941.3/940.5, B 941.3/940.4 Mbit/s |
| (d) nano-1 via #1311 loop | jetson-nano-1 | **pass** | suite 3/3 classify exit 0; camera 3/3 boots, all five C4 steps on each |
| (e) Pi 5 | pi-5-1 | **pass** | suite I 5/5, B 2/2 classify exit 0, same 3 failures; boot_test 10/10 at 15.2 s |
| (f) kexec refusal | jetson-nano-2 | **pass** | banner then the exact refusal line, nothing after; no ping, no prompt |
| (g) re-baseline | jetson-nano-2 | recorded | g01-g12 and g16-g21 measured; g13, g14, g15, g22 not measured (see the g table) |

## #1139 and #1228 counts (UEFI suite boots)

Counting rules:

- **#1139:** a line containing `task never ran`, or a `[FAIL]` of `test_task_entry_unmasks_irq`, `test_kernel_pan_not_armed` or `test_multicore_basic`.
- **#1228:** a `PAGE FAULT` whose `ELR (PC)` is in `pmm_alloc_pages`.

| Cell | Arm | Boots | #1139 occurrences | #1228 occurrences |
|---|---|---|---|---|
| (a) nano-2 | I | 10 | 0 | 0 |
| (a) nano-2 | B | 3 | 0 | 0 |
| (d) nano-1 | I | 3 | 0 | 0 |
| (e) pi-5-1 (direct load, not UEFI; for completeness) | I | 5 | 0 | 0 |
| (e) pi-5-1 | B | 2 | 0 | 0 |

No boot in this run showed either issue: 13 UEFI suite boots on nano-2 and 3 on nano-1.

## Cell (a): suite, jetson-nano-2, UEFI-direct

Every boot below:

- Summary: `[FAIL] 9 total failure(s)`.
- By issue: #1267 x1, #1268 x1, #1269 x1, #1270 x3, #1271 x3.
- Not in the known list: none.
- Listed but not failing: #1124, #1273.
- Classify exit 0.
- Board halts: 0.
- `slm-launch-path`: 2× `path=program`.
- `pcie-c8 ... msi ... rc=-35`: 0.
- RNG: `efi_rng=32B`.

| Boot | Image | Entry line (a5) | Litmus, scale 10, 187 rows (ms) | J6 inherited-slot lines | First devctx |
|---|---|---|---|---|---|
| integ-01 | I-jetson-test | `boot source 2 (UEFI-direct), jetson build 1` | 3427 | 0 | 0xbde05980 |
| integ-02 | I-jetson-test | same | 3489 | 0 | 0xbde05980 |
| integ-03 | I-jetson-test | same | 3347 | 0 | 0xbde05980 |
| integ-04 | I-jetson-test | same | 3439 | 0 | 0xbde05980 |
| integ-05 | I-jetson-test | same | 3520 | 0 | 0xbde05980 |
| integ-06 | I-jetson-test | same | 3433 | 0 | 0xbde05980 |
| integ-07 | I-jetson-test | same | 3412 | 0 | 0xbde05980 |
| integ-08 | I-jetson-test | same | 3394 | 0 | 0xbde05980 |
| integ-09 | I-jetson-test | same | 3330 | 0 | 0xbde05980 |
| integ-10 | I-jetson-test | same | 3418 | 0 | 0xbde05980 |
| bench-01 | B-jetson-test | absent (B has no entry line) | 3279 | 4 | 0xbde09980 |
| bench-02 | B-jetson-test | absent | 3397 | 4 | 0xbde09980 |
| bench-03 | B-jetson-test | absent | 3380 | 4 | 0xbde09980 |

USB address lines differ by arm, as P2 intends:

- I boots: 2 `using HCD-assigned device address` lines.
- B boots: `reusing inherited device address`.

Each I boot has exactly 2 address lines. On I boots, no line contains `inherited-slot`, `slot3 handoff`, `slot1 fdt-node` or `inherited DCBAA`.

## Cell (b): boot time, jetson-nano-2

The measurement runs from power-on to `slmos>`, as `boot_test` reports it, firmware included. The bar is that the I median is at most the B median + 2 s.

| Arm | Runs | Seconds | Median |
|---|---|---|---|
| B | 12/12 PASS | 41.0, 40.7, 41.8 (first call after a cold off), 38.6 ×6, 38.6, 38.6, 38.5 | 38.6 |
| I | 20/20 PASS | 39.0, 38.4, 38.3, 38.3, 38.4, 38.3, 38.4, 39.4, 38.3, 39.4, 38.4, 38.4, 38.4, 38.3, 38.3, 38.4, 39.5, 39.4, 39.4, 39.5 | 38.4 |

- Banner stamps: B 20261204140944, I 20261204153502.
- The raw rows are in `b/runs.tsv`.

## Cell (c): production rows, jetson-nano-2

Values that were the same on all four boots (c01 B, c02 I, c03 B, c04 I):

- **Clocks:** NDIV 135/1728 on all 6 CPUs; emc 3199 MHz; gpc0clk 1020 MHz; 0 emc-hold drops.
- **MNIST:** `3	40`.
- **Cold check:** sched and eviction PASS.
- **c5 sched dispatch:** ok counts 1 then 2 on both arms; policy heuristic.
- **Oplib smoke:** 6/6.
- **Load:** zero-copy, loaded.
- **Backend:** `GPU program(launches=423 barriers=310 batch=64 arena=19MB weights=64KB)`.
- **Bytes:** 1376 / 1221 / 1277.
- **outcheck:** PASS identical, 12 tokens, GPU about 17.9 ms/token.
- **close / ls:** ok.
- **User tests:** ok, with the `[USERTEST]`/`[MMAPTEST]`/`[ELFTEST]` UART lines present.
- **Boot:** 0 bad lines.
- **Free pages:** B 1531376, I 1531392.

Decode speed, c9, in tok/s:

| Boot | p1 | p2 | p3 |
|---|---|---|---|
| c01 B | 53.394 | 53.804 | 53.797 |
| c03 B | 53.507 | 53.808 | 53.811 |
| c02 I | 53.682 | 53.777 | 53.772 |
| c04 I | 53.559 | 53.781 | 53.785 |
| mean | B 53.687 | I 53.726 | I − B = +0.07 % (bar ±2 %) |

### Networking, NET_SSHD images

Each arm ran on a replacing deploy, which was restored afterwards.

| Row | B (NET_SSHD d55483…) | I (NET_SSHD d08591…) |
|---|---|---|
| smoke | 12 PASS | 12 PASS |
| eth0 iperf3 rx / tx, median Mbit/s | 941.3 / 940.4 | 941.3 / 940.5 |
| usb0 iperf3 rx / tx, median Mbit/s | 312.9 / 326.4 | 311.7 / 326.5 |
| `[SSHD] listening on port 2222` | yes | yes |
| n7 `iperf3d` stop | ok | ok |

## Cell (d): jetson-nano-1 via the #1311 loop (I only)

- Model put on the ESP: `slmos/models/SmolLM2-135M-Instruct.Q4_K_M.gguf`, sha256 `8030f04528538d47`.
- Boot 1 of each set used `--session`; boots 2-3 used `ENTRY_LABEL="SLM-OS Session" jetson-uefi-loop.sh arm 2`.

### Suite: I-jetson-test 4a31e1754d23f294

| Boot | Summary | By issue | Unlisted | `msi rc=-35` | Classify | Entry line | Models | Litmus (ms) |
|---|---|---|---|---|---|---|---|---|
| suite-01 (session) | `[FAIL] 10 total failure(s)` | #1267 x1, #1268 x1, #1269 x1, #1270 x3, #1271 x3, #1273 x1 | none | 1 | exit 0 | `boot source 2 (UEFI-direct), jetson build 1` | `1 boot model(s) at /boot/models` | 3417 |
| suite-02 (loop) | same | same | none | 1 | exit 0 | same | same | 3381 |
| suite-03 (loop) | same | same | none | 1 | exit 0 | same | same | 3458 |

All three boots also had:

- Halts 0; `path=program` ×2; J6 inherited-slot lines 0; devctx 0xbde05980.
- #1273 fails on every boot, and each capture has the #1340 `pcie-c8 ... msi ... rc=-35` line. The bar allows #1273 only in that case.

d6 comparison with K5 (same board, benchmark sha):

- K5 had 10 failures on boots 1-3 and 5, and 9 on boot 4. #1273 is the only difference between those counts.
- The d boots show the same set, with no new failure.

### Camera: I-jetson-prod cae637f7bfbfeb1b, serial console

Every camera boot logged `cam_i2c cold: I2C3 parent=102 rate=136000000 Hz, clock on, reset pulsed, controller programmed`. `kernel status` reported build 20261204153502, sha 6ccbc328.

| Boot | 1 `imx219` | 2 `csidiag` | 3 `csidiag` | 4 `camera_metrics.lua 20` | 5 MNIST demo | d5 `ls /boot/models` |
|---|---|---|---|---|---|---|
| cam-01 (session) | `CHIP_ID: 0x0219 (expect 0x0219)`, rc=0, GREEN | CAPTURE SUCCESS 1640x1232 T_R16, status=1 frame_id=2 | CAPTURE SUCCESS, status=1 frame_id=2 (plan=2 restream) | `n=20 success=20 status_hist=1:20 frame_id_monotonic=yes`; end 51/51 | open 44 ms, capture 65 ms, preprocess 47 ms, inference 2 ms, digit 6, Demo Complete | SmolLM2 105454144 B |
| cam-02 (loop) | same | same, frame_id=2 | same, frame_id=2 | same; 51/51 | open 46 ms, digit 6, Demo Complete | same |
| cam-03 (loop) | same | same, frame_id=2 | same, frame_id=2 | same; 51/51 | open 48 ms, digit 6, Demo Complete | same |

Step 3 note: `checklist.md` cites C4, which expects step 3's frame_id to differ from step 2's. Here both read `frame_id=2`, because step 3 restreams the sensor (`plan=2`). Phase 2 C4 recorded the same behaviour on all 3 of its boots (`parity-2/C4/tables.md:78-79`), so this matches the benchmark-era result.

## Cell (e): pi-5-1, direct load

Suite boots ran in the order I I B I I B I, with the known-failures list `known-failures-pi5-1109.txt`. Every boot had:

- Summary: `[FAIL] 3 total failure(s)`.
- Failures: #1267 x1 (`test_builtin_commands_grouped_and_sorted`), #1268 x1 (`test_every_command_has_help_entry`), #1269 x1 (`test_timer_irq_is_physical`).
- Unlisted: none.
- Classify exit 0.
- Halts 0.

| Boot | Arm | Image | Entry line (e3) | Litmus, scale 10, 77 rows (ms) |
|---|---|---|---|---|
| integ-01 | I | I-pi5-test 45e34d8372b2d5dd | `boot source 1 (direct load), jetson build 0` | 1256 |
| integ-02 | I | same | same | 1238 |
| bench-01 | B | B-pi5-test 08f6b249555c82d2 | absent | 1159 |
| integ-03 | I | same as integ-01 | same | 1200 |
| integ-04 | I | same | same | 1148 |
| bench-02 | B | same as bench-01 | absent | 1204 |
| integ-05 | I | same | same | 1174 |

- **e2:** no I failure is outside the list, and the I and B failure sets are identical. Pass.
- **e4:** I-pi5-prod 48083d2f590214ff, `boot_test` expect `slmos>`, timeout 120: 3/3, 3/3, 3/3 and 1/1, so **10/10**. Every boot took 15.2 s.
- **e5:** the I-pi5-prod boot printed no `Network interface initialized:` line and no `DHCP` line. The relevant lines were:
  - `macb.c:640: PHY auto-negotiate timed out — no link`
  - `Failed to initialize network driver: cdns-macb`
  - `[TELNETD] autostart: net_init failed — skipping`
  - `cdc_ecm: no USB device`
  - The B suite captures show the same two lines: `e/bench-01.txt:9333-9334` and `e/bench-02.txt:9347-9348` print `macb.c:640: PHY auto-negotiate timed out — no link` and `Failed to initialize network driver: cdns-macb`, as the I suite boots do (for example `e/integ-01.txt:9411-9412`). The arms agree; Pi 5 networking was exercised on neither.
- **e6:** `running kernel: SLM-OS 0.4.0 (build 20261204154052, sha 6ccbc328)`, `active kernel: kernel_2712.img (8029824 bytes)`.

## Cell (f): kexec refusal, jetson-nano-2

| Step | Result |
|---|---|
| f1 | `--session-clear` (deleted Boot000F); I-jetson-prod ELF copied to `/root/slmos-sunset3-integ-prod.elf`, board sha256 `a71004c95e0d9fb8…` = local; `slmos-kexec` 55806 B, sha `3d5e19018e77fbae…` |
| f2 | `slmos-kexec --helpers=none` armed 18:50:16Z (+20 s); capture 170 s |
| f3 | `kexec_core: Starting new kernel`, `EL2`, banner `build 20261204153502 (6ccbc328)`, then exactly `unsupported entry: Jetson boots UEFI-direct only (boot source: direct load); halting`; 0 later lines matching `PMM\|GIC\|smp\|SMP\|bpmp\|BPMP\|slmos>` |
| f4 | `ping -c 5 -W 1`: 100 % loss; Enter on serial: 0 lines in 10 s |
| f5 | power off 46 s, power on: default image, banner `build 20261201225356 (c5e1e44e)`, `Boot source: UEFI-direct`, 0 bad lines; `kernel status` `running kernel: SLM-OS 0.4.0 (build 20261201225356, sha c5e1e44e)` |
| f6 | SD Linux: ELF and `/tmp/slmos-kexec.log` removed; `/root` file list equal to f1's (only the `.` mtime moved); `--check`: `SLMOS.efi 9193472 e639471193f089e7`, BootOrder `0009,0001,...` |

## Cell (g): re-baseline on I-jetson-prod (cae637f7bfbfeb1b), jetson-nano-2, UEFI default clocks

Every block started and ended with `cpu` and `clocks`. The values were the same in every block:

- NDIV 135/1728 on all 6 CPUs.
- emc 3199 MHz.
- gpc0clk 1020 MHz.
- `emc hold` 0 drops.

Commands went over the TCP shell, not serial; see Deviations.

| Row | Recorded value |
|---|---|
| g01 | `.bin` I 9127936 B (8914 KB), B 9193472 B (8978 KB). ELF (Berkeley) I text 8962610 / data 149504 / bss 43534704; B 9031802 / 149504 / 43534704 |
| g02 | `bench context` × 6, average ns: 81, 79, 74, 74, 76, 78. Mean of run means 77.0 ns, spread 74-81. Min/max per run 32-160 ns; the counter step is 32 ns |
| g03 | `bench ipc` × 3, average: 103, 90, 88 ns (totals 10336, 9056, 8800 ns per 100). Median 90 ns |
| g04 | `bench shared` × 3, write / read MB/s: 45127 / 76967, 45227 / 88907, 45194 / 88649. Median write 45194 MB/s (45.2 GB/s), read 88649 MB/s (88.6 GB/s) |
| g05 | `bench irq` × 3, min / avg / max ns: 1024 / 1305 / 4672, 1024 / 1308 / 4736, 1024 / 1308 / 4672; jitter 3 µs each. Median avg 1308 ns |
| g06 | `model bench mnist 200` × 3, avg: 2038, 2064, 2071 µs (490, 484, 482 infer/s); min 1934-1941 µs, max 8886-8908 µs. Mean 2.058 ms |
| g07 | Profile, 100 iterations, avg 1974 µs (506 infer/s). Per-op count / avg / min / max µs: MatMul 100 / 13 / 13 / 14; Add 300 / 3 / 1 / 12; Relu 200 / 16 / 11 / 36; Reshape 200 / 0 / 0 / 1; Conv 200 / 941 / 385 / 1542; MaxPool 200 / 10 / 5 / 16 |
| g08 | `bench sched-policy --workload mixed --all` × 3. The median run by DL-miss % per policy is given below the table. `real` weights: —, no `AI_WEIGHTS=real` build |
| g09 | `infer batch` defaults. Each entry is req/s, avg µs, then dispatched / full / timeout / singleton. The table is below |
| g10 | Power-on → `slmos>` median 38.4 s (cell (b), 20 I runs, firmware included). Banner → `slmos>`: not available, because `boot_test` gives no per-line times |
| g11 | `bench matmul 50` FP32 128³: avg 1022 µs, 4.101 GFLOPS (peak 4.113). `bench quant 50`: FP32 1021 µs 4.105 GFLOPS; FP16 (B half) 16756 µs 0.250 GFLOPS; INT8 2516 µs 1.666 GOPS |
| g12 | `bench conv 200` 1x4x28x28 → 8 ch: avg 632 µs (min 611, max 687). The line reads `avg=0.713 MFLOPS peak=0.738 MFLOPS`, but 451584 FLOPs / 632 µs = 714 MFLOPS (0.714 GFLOPS). See Outside scope |
| g13 | Not measured: it needs an extra `WORK_STEALING=OFF` I image, which the orchestrator did not add |
| g14 | Not measured in this run |
| g15 | Not measured. The per-op split was removed in #1252 |
| g16 | sched: five `bench sched-policy` passes ≥ 1.5 s apart with `gpu use sched on`, policy ai_mlp. `GPU dispatch (ai_mlp): Attempts 5076, ok 78, fallback 4998 (rate-limited 4998); Time: avg 154 us, min 143 us, max 191 us over 77; first 556 us incl. bring-up`, so 0.154 ms per GPU-served pass. Eviction per decision: not measured (g15) |
| g17 | NET_SSHD I: `SHA256:lv7BzQIM9Ww+eM718wdnxwT7odxHjCI7t6AoZKUb4U0` before reboot, `SHA256:haXLnZwWK4AomHoTsrnVb7EmCR0LPPH9UhXZe8a8sC4` after. **Different**: the host key is generated again on the RAM-backed `/mnt/files` |
| g18 | `Free pages: 1531392 (6125568 KB)`, which is 5982 MB |
| g19 | `bench gpu` × 3, alloc / sync_for_gpu / sync_for_cpu / free ns: 448 / 160 / 544 / 384; 64 / 32 / 512 / 576; 64 / 64 / 512 / 480. Data integrity PASS ×3. Medians 64 / 64 / 512 / 480 |
| g20 | `CPU 2 (isolated): PASS — no tasks dispatched` |
| g21 | `bench smp` × 3: 5/5 COMPLETED on every run. Every task printed `ran on CPU 1` (first I boot). B shows the same kind of placement: c01 ran on CPUs 3/4/5 and I c02 on CPUs 3/5 |
| g22 | Not re-measured: no single-core build was requested |

g08, median run by DL-miss % per policy:

| Policy | DL-miss % (runs) | Median run: DL-miss % / p50 µs / p99 µs / CPU-cov / tasks/s |
|---|---|---|
| heuristic | 62.5, 81.2, 81.2 | 81.2 / 4795 / 7972 / 0.250 / 1324.309 |
| ai_mlp | 37.5, 81.2, 87.5 | 81.2 / 6051 / 9334 / 0.250 / 1961.943 |
| ai_ppo | 93.7, 87.5, 93.7 | 93.7 / 6724 / 10728 / 0.250 / 1806.119 (runs 1 and 3 tie; run 3 is shown) |
| ai_xgb | 87.5, 87.5, 87.5 | 87.5 / 6420 / 10914 / 0.250 / 1677.563 |
| ai_hailo | skipped | no HEF loaded |

g09, `bench infer-stress` (50 iterations; 25 for N = 16):

| N | off | on |
|---|---|---|
| 1 | 481 req/s, avg 1965 µs; 0 / 0 / 0 / 50 | 478, avg 1969; 0 / 0 / 0 / 50 |
| 2 | 492, avg 3928; 0 / 0 / 0 / 100 | 492, avg 3917; 0 / 0 / 0 / 100 |
| 4 | 500, avg 5886; 0 / 0 / 0 / 200 | 348, avg 9873; 1 / 0 / 1 / 196 |
| 8 | 307, avg 19352; 0 / 0 / 0 / 400 | 317, avg 22498; 2 / 2 / 0 / 384 |
| 16 | 278, avg 36735; 0 / 0 / 0 / 400 | 280, avg 37800; 0 / 0 / 0 / 400 |

## Deviations

- **TCP shell instead of serial on nano-2.** Board commands in cells (c) and (g) went over the TCP shell. Serial input to the nano-2 SLM-OS shell arrives garbled when sent as a burst, on both arms: `kernel status` echoed as `kusowl status`. Output that SLM-OS prints only to the UART was read with `serial_capture` while the TCP command ran: `[USERTEST]`/`[MMAPTEST]`/`[ELFTEST]`, `sshd fingerprint`, `sshd status`. nano-1 serial input was clean, so cell (d) used serial, as C4 did.
- **TCP-shell stall (#1351).** On both arms, new TCP connections stopped getting a banner after `bench sched-policy --workload mixed --all` ×3, and after about 24-31 connections in one boot. The remaining (g) rows of a boot therefore ran in one connection, with heavy commands last: `g09-g16-single-session.txt`. One g02..g21 replay on the c02 boot was stopped part-way (`g/g-incident-01-tcp-shell-after-smp.txt`).
- **F11 mis-select, 18:15:30Z.** Enter selected "SLM-OS Direct" while the menu was still drawing. The default e639 image booted with no commands sent, and the board was power-cycled away from it.
- **Capture timeout.** The (d) suite captures for boots 2-3 used a 600 s timeout, not ≤ 540 s, to cover the SD Linux leg of the loop. Both ended on the pattern.
- **(d) camera step files.** These hold key lines transcribed from each `serial_send` result. The boot logs are full captures.
- **(e) e7 restore.** It ran as two `sdwire_update` calls: delete, then rename. labctl applies renames before deletes, so the checklist's single call would have deleted the restored `kernel_2712.img`.
- **g13, g14, g15, g22 not measured.** g13 needs an extra image; g14/g15 (eviction GPU blocks) were not run in this session; g22 needs a single-core build. Left for the orchestrator's decision.
- **Dropbox ownership churn.** In `~/slmos-ref`, one transient EACCES occurred while saving the net-integ boot capture. It was re-saved, and the `board.txt` header notes it.

## Outside scope (filed here, not fixed)

- **#1351 / #1107 TCP-shell stall.** Reproduced on B and I with the same triggers, so it is not an integration regression. The session-close line shows `pool_delta= PBUF_POOL-1`.
- **Serial RX garbling on nano-2.** Burst input to the SLM-OS shell is garbled on both arms. nano-1 is clean.
- **UART-only replies.** `sshd fingerprint`, `sshd status` and `adduser` print to the UART only, not to the TCP shell that ran them.
- **`ssh.md:169`.** The doc states the fingerprint persists across reboot. On Jetson it does not (g17).
- **`bench conv` units.** The throughput is labelled `MFLOPS`, but the value is in GFLOPS (g12).
- **`bench smp` placement.** Tasks for "CPU n" report running on other CPUs, on both arms (g21).
- **P5 `touched.md`.** It calls `cross-platform-inference-bench.md:99` the energy row; it is the Conv2D row.
- **Makefile comment.** `Makefile:57-62` describes a Jetson WORK_STEALING default that differs from `CMakeLists.txt`.
- **pi-5-1 network.** `cdns-macb` PHY auto-negotiate timed out ("no link") on the I-pi5-prod boot. There is no B-pi5-prod boot, but the B suite captures (`e/bench-01.txt:9333-9334`, `e/bench-02.txt:9347-9348`) show the same `PHY auto-negotiate timed out` and `Failed to initialize network driver` lines as the I boots, so the arms agree; Pi 5 networking was exercised on neither.
