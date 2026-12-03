# C3 critic, round 1 (blind)

Component C3: capability re-check, jetson-nano-2, UEFI-direct (#1252).
Inputs read: the pre-run checklist (`git show 8c79c730:.../C3/checklist.md`),
`tables.md`, `power-ups.tsv`, `esp-*.txt`, `esp-transactions.tsv`,
`after-check.txt`, `C1/before-check.txt`, the raw captures under
`~/slmos-ref/derivatives/parity-2/C3/`, `parity-0.md` §3-§4, and
`images/PROVENANCE.md`. Source and docs at 23786ed9 were read only to check
a command or a method. Not read: `parity-2.md`, any `brief.md`.

`bN:L` = line L of `boot-0N.txt`; `pN:L` = line L of `boot-0N-power-on.txt`.

## Verdict

**C3 does not pass.** Two rows fail on the board's output and are not
covered by parity-0 §4 (E1-E7):

1. **G5, eviction Q-net on the GPU (S27):** 0 GPU attempts on both boots.
2. **G6, `nvgpu oplib smoke` (S23):** `smoke 0` failed on its first send on
   boot 1 (1 of 2 boots).

Four more rows fail on method or evidence (MNIST command, B13 on boot 4,
the usb0 from-board bulk leg, and the "5 cold boots" layout). Everything
else passes, including Qwen (all six runs 53.6-53.8 tok/s) and the usb0
iperf3 bar on all three boots.

## Method and identity checks

| Check | Verdict | Evidence |
|---|---|---|
| Checklist committed before the captures | PASS | 8c79c730 committed 2026-12-02T23:22:25-08:00 (07:22:25Z); first capture 10:00Z (`power-ups.tsv` row 1) |
| Original checklist rows unchanged afterwards | PASS | `git diff 8c79c730 HEAD -- C3/checklist.md` only adds dated `>` notes; no table row changed |
| Image, boots 1-2 | PASS | banner `build 20261203065925 (23786ed9)` at p1:1066, p2:1066; `kernel status` b1:1427, b2:1428; `strings production.bin` has the same stamp; file sha256 recomputed `d4f4b915...0a994`. No deploy line in C3 (installed by C2: `C2/esp-02-deploy.txt:5`, `sha256=d4f4b91589f93531`) |
| Image, boots 3-5 | PASS | banner `build 20261203070115 (23786ed9-dirty)` at p3/p4/p5:1081; `kernel status` b3/b4/b5:1451; `esp-01/02/03-session.txt:1` `sha256=3d2c48c8f939d1b4`; file sha256 recomputed `3d2c48c8...10314` |
| Board | PASS | every capture: `Running at EL2 (VHE) on Jetson Orin Nano`, MAC `3c:6d:66:b5:49:08`, 192.168.4.5 / .93 |
| SLM-OS `[WARN]`/`[ERROR]`/`[FAIL]`/PANIC/exception in the five power-on captures | PASS (0) | grep after the banner: only two `[INFO] DHCP auto-start ... (timeout 10000 ms)` lines per boot. Boots 3-5 also hold Linux `nvgpu ... [ERR]` lines from the SD Linux shutdown before the reboot (p3-p5:8), not SLM-OS |
| Reruns reported | PASS | four reruns found, all in the tables: b1 S4 batch (1478), b1 S15 (1842/1847), b1 S23 `smoke 0` (2156/2211), boot 3 smoke attempt 1 |
| Board restored | PASS | `after-check.txt` equals `C1/before-check.txt` on every non-comment line (SLMOS.efi `e639471193f089e7`, BootOrder, Boot0009, Boot000E; BootCurrent 0001 in both) |

## Row table

| Row | Verdict | Kind | Evidence (file:line) | Fix |
|---|---|---|---|---|
| Layout: "5 cold boots" | **FAIL** | method/evidence | Boots 1-2 are power cycles (`rst_source: 0x0`, p1:8, p2:8). Boots 3-5 are warm reboots out of SD Linux (`reboot: Restarting system` p3/p4/p5:12; `rst_source: 0xb, rst_level: 0x1` p3/p4/p5:22). The networking smoke and iperf3 therefore never ran on a power-on boot | Orchestrator: either reword the bar to "2 power-cycle boots + 3 session-image reboots" (the pre-run checklist already describes that path), or add `ifconfig` (both `DHCP(bound)`) and one iperf3 pass on a power-cycle boot |
| S1 B1 boot to shell | PASS | | `slmos>` in all five (p1-p5); no exception or halt. 42.9 / 43.0 s (boots 1-2) are in the file headers only (b1:2, b2:2), recorded, no bar. Captured with `boot_test(runs=1)` instead of `power_cycle` + `serial_capture`: same action, capture starts at MB1 line 1 | |
| S1 B2 EL2 + VHE | PASS | | b1/b2:1075, 1078; b3-b5:1093, 1096 | |
| S1 B3 6 CPUs, NDIV | PASS | | `5/5 secondary` b1/b2:1194, b3-b5:1212; five `NDIV 157 -> 135` lines per boot (count 5 in each); `[PASS] All 6 CPUs online` b1/b2:1203, b3-b5:1221 | |
| S1 B5 memory | PASS | | VMM b1/b2:1125; DTB clear 1134; PMM 1135; NC memory 1167 (b3-b5: +18). "3 PMM regions" is not printed, as the checklist said | |
| S1 B6 BPMP at boot | PASS | | `BPMP init: rc=0` b1/b2:1240, `MRQ_PING round-trip OK` 1242 (b3-b5:1258, 1260) | |
| S1 B7 EMC floor at boot | PASS | | b1/b2:1243, 1384; b3-b5:1261, 1402 | |
| S1 B8 fan at boot | PASS | | b1/b2:1245; b3-b5:1263 | |
| S1 B12 boot model | PASS | | `Boot model ... 1065 MiB` b1/b2:1132, b3-b5:1150; `1 boot model(s)` b1/b2:1214, b3-b5:1232; no `failed its check` | |
| S1 B14 RNG | PASS | | `[RNG] init: source=jitter rng_seed=0B kaslr_seed=0B efi_rng=32B` b1/b2:1178, b3-b5:1196; stub line b1/b2:1046, b3-b5:1064; `RNG firmware seed absent`: 0 in all five | |
| S1 G1 cold bring-up | PASS | | step 13 b1/b2:1299; complete 1305; golden 1294 (b3-b5: +18) | |
| S1 G2 channel | PASS | | b1/b2:1296, b3-b5:1314 | |
| S1 G3-G6 pipelines | PASS | | b1/b2:1298, 1300, 1301, 1304; b3-b5:1316, 1318, 1319, 1322 | |
| S1 N1 usb0 boot lines | PASS | | b1/b2:1311, 1382, 1405; b3-b5:1329, 1400, 1423 | |
| S1 N2 eth0 boot lines | PASS | | b1/b2:1250, 1309, 1410, 1412; b3-b5:1268, 1327, 1428, 1430 | |
| S2 image identity | PASS | | b1:1427, b2:1428, b3-b5:1451 (sshd reads `23786ed9-dirty`, explained in PROVENANCE.md) | |
| S3 `cpu` | PASS | | `6 online / 6 total` b1:1433, b2:1440; six `EL2h` rows; NDIV line all `135/1728` b1:1457, b2:1464 | |
| S4 preemption | PASS | | Boot 1: CPU 0 17545 -> 17935 (b1:1550, 1609), CPUs 1-5 +389/+390, `spun 2000` b1:1583. Boot 2: CPU 0 6107 -> 6456 (b2:1507, 1565), `spun 2000` b2:1539. CPU 0 advanced in step with CPUs 1-5 across a 2 s non-yielding loop. The elapsed times (4.0 / 3.5 s) are builder notes, not in the labctl output; cross-check over the longer S3 -> S4 gap gives 98.9 Hz (boot 1, 14985 ticks / 151.5 s) and 100.1 Hz (boot 2, 1961 / 19.6 s) | |
| S5 SCTLR | PASS | | CPU 0 `0x0000000030c5183d`, CPUs 1-5 `0x0000000030c51835`; `6 of 6 CPUs reported` b1:1740, b2:1676 | |
| S6 `bpmp ping` | PASS | | b1:1647, b2:1686-1688 | |
| S7 `thermal` | PASS | | b1:1655, b2:1696; six values, no `=err` | |
| S8 fan control | PASS | | b1:1748 auto, 1755 `manual pwm=128/255`, 1762 `2789 rpm`, 1767 auto; b2:1703, 1710, 1717 `2783 rpm`, 1722. The second read was 14 s / 19 s after the 128, not 5 s | |
| S9 `clocks` | PASS | | b1:1787 (`226 checks, 0 drops (`, tail cut), b2:1738-1742 | |
| S10 `usertest` | PASS | | `[USERTEST] hello`, `usertest: ok` b1:1796, b2:1750, 1753 | |
| S11 `mmaptest` | PASS | | b1:1807, b2:1761, 1764 | |
| S12 `userelf` | PASS | | b1:1818, b2:1772, 1775 | |
| S13 / N0b `ls /boot/models` | PASS | | b1:1827, b2:1784, b3:1458 | |
| S14 `nvgpu cold` | PASS | | `cold: rc=0 done=policies` b1:1834, b2:1791 | |
| S15 `slm gpu smoke` | PASS | | b1:1847 (resent; first reply cut at 1842, same numbers), b2:1799 | |
| S16 clocks before | PASS | | b1:1860, b2:1808-1812 | |
| S17 zero-copy load | PASS | | b1:1868-1869 (`345 ms`); b2:1820 `loaded handle=0`, b2:1821 `[slm] zero-copy from boot me` (cut: the ms figure for boot 2 was not recorded) | |
| S18 GPU program built | PASS | | `backend=GPU program(launches=423 barriers=310 batch=64 arena=19MB weights=64KB)` b1:1878, b2:1827 | |
| S19 Qwen decode | PASS | | six runs, 53.647-53.752 tok/s, all `tokens=256 stop=max`, all `last prefill 64 rows`; table below. Sent one command per `serial_send` instead of one three-line send; same commands | |
| S20 after the runs | PASS | | `clocks : EMC 3199 MHz, GPC 1020 MHz` b2:1979; `0 drops` b1:2070, b2:2016; `session 0: GPU program, gpu_tokens=957 cpu_tokens=0` b1:2079, b2:2025 (957 = 3 x (64 + 255)) | |
| S21 close | PASS | | b1:2096, b2:2040 | |
| S22 oplib on the cold channel | PASS | | b1:2104-2107, 2149; b2:2047-2050, 2090 (walk = phys for pool and cbuf on both) | |
| **S23 `nvgpu oplib smoke` (G6)** | **FAIL** | **data** (boot 1); evidence (boot 2) | b1:2156 `smoke: op_kind=0 dispatched: FAIL: first non-zero at out[0]=0xfe`, output all `0xcafe` (the sentinel), `Command returned error: -1`. Kinds 2/3/5/6/12 and rmsnorm PASS (b1:2165-2203); `smoke 0` PASS only on a second send 90 s later (b1:2211). Boot 2: all six start `PASS` (b2:2098-2123) but every line is cut before `(N output bytes verified zero)`, kind 12 at `PA` | Known open defect #1145, not in E1-E7: a parity blocker unless the orchestrator rules otherwise (kexec has no working oplib, G6 K = ❌). Evidence fix: re-capture the six lines whole on 2 boots, `smoke 0` first, with `capture_until="slmos>"` |
| **S24 / S28 / S31 MNIST (G3)** | **FAIL** | method/evidence | The checklist command returns `attempt to call a nil value (field 'gpu_run_mnist')` (b1:2218). The builder ran `lua-admin -e` with the same script: `3	40` at b1:2262, 2432, 2499 and b2:2140, 2328, 2393. Source agrees the function is admin-only (`kernel/src/lua_slm.c:4853`, `:4958` at 23786ed9) | No board time. The expected literal was met six times; the checklist command was wrong. Orchestrator accepts the dated note as the corrected command |
| S25 `nvgpu cold check` | PASS | | sched b1:2228, b2:2148; eviction `0x3f2c7335` b1:2230, b2:2150 | |
| S26 sched MLP on the GPU (G4) | PASS | | before `Attempts: 0` b1:2253, b2:2173; after `Attempts: 2933, ok 1934` b1:2336 and `1245, ok 245` b2:2237 | |
| **S27 eviction Q-net on the GPU (G5)** | **FAIL** | **data** for `production.bin`; method for G5 as a capability | `Models: stubs` b1:2401, b2:2299; `Decisions: 0` b2:2305; `GPU dispatch: attempts 0, ok 0` b1:2410, b2:2308. Expected `ok > 0`. `gpu use eviction on` itself says `scaffold only — active eviction policy has no GPU backend` (b2:2263). Cause: `production.bin` is built without `EVICTION_MODELS=ON` (`images/build-production.log:55`), which `help gpu` names as required (`kernel/src/help.c:1183-1185`). The kexec reference was an `EVICTION_MODELS=ON` kernel (`docs/eviction.md:692-704`) | Build 23786ed9 + `EVICTION_MODELS=ON`, boot it as a session image on 2 boots, repeat S27 (`bench eviction`, or `bench eviction-e2e --policy mlp`), expect `ok > 0, scores rejected 0`. The kind-2 pipeline itself does run on the GPU and matches the CPU (S25, four times), but that is not the pre-run expectation |
| S29 submits | PASS | | `rc=0, state=7` b1:2441, 2449; b2:2336, 2344 | |
| S30 weights pool | PASS | | b1:2465, b2:2359 | |
| S31 `nvgpu cold recover` (G9) | PASS | | `nvgpu cold recover: ok` b1:2473, b2:2367; `recoveries: 1, channel up, epoch 1` b1:2480, b2:2374; `0: epoch 1 why 3 level 1 rc 0` b1:2481, b2:2375; checks PASS after b1:2489-2491, b2:2383-2385. (Its MNIST step is graded under S24) | |
| S32 end of boot | PASS | | `0 drops` b1:2512, b2:2406; `fan: auto` b1:2519, b2:2413 | |
| N1 both interfaces bound | PASS | | first try on all three: b3:1466, 1470; b4/b5:1460, 1464 | |
| N2 adduser, iperf3d | PASS | | `adduser root: ok` b3:1480, b4/b5:1474 | |
| N3 networking smoke x3 (N5) | PASS | | 12 PASS lines + `net-smoke: PASS` in `smoke/boot-03-smoke.txt`, `boot-04-smoke.txt`, `boot-05-smoke.txt`. Boot 3 attempt 1 failed both iperf3 checks on the host wrapper's `Permission denied` (kept, not a board result) | |
| N4 iperf3, usb0 bar | PASS | | recomputed medians: rx 316.75 / 307.13 / 309.78 (bar 275.6), tx 326.91 / 326.62 / 326.49 (bar 294.1). Lowest single run rx 304.16, tx 326.39. Client 192.168.4.136 (test-pc) in every JSON | |
| N4 iperf3, eth0 | PASS (no bar) | | rx 941.34 / 941.34 / 941.33, tx 940.36 / 940.36 / 940.37 | |
| **N3b xload (B13)** | **FAIL** | method/evidence | Boot 3 clean (`SLM-XLOAD done received=773280`, `loaded handle=0`, b3:1516-1535). Boot 4: the script printed `kernel: slmos>` and was killed by `timeout 300` (`xload/boot-04-xload.txt`); the expected `done` and `loaded` lines are absent, and only `slm list` shows the model (b4:1519). One clean boot of the two required. `model load` (the other half of B13) was not checked | One more boot with the expected lines captured (fix #1339 first, or capture the telnet stream) |
| **N4b bulk, usb0 from board** | **FAIL** | method/evidence | `bulk/boot-03-usb0-from-board.json` and `boot-04-...`: 9.129 s, 941.0 Mbit/s, three times usb0's rate; `bulk send` has no interface option, so the leg left on eth0. No usb0 from-board bulk measurement on any boot | Measure with eth0 not the default route (cable out or interface down), or the orchestrator records the leg as not measurable and relies on iperf3 `-R` (326 Mbit/s) |
| N4b bulk, other legs | PASS | | to board usb0 27.481 / 27.419 s, `sha_match: true`; eth0 9.140 / 9.140 s to, 9.131 / 9.130 s from, sha256 equal | |
| N5 clean up | PASS | | `iperf3d: stopped` b3:1633, b4:1620, b5:1510 | |
| Board restored | PASS | | see method table | |

## Recomputed numbers

### Qwen2.5-1.5B, GPU program (baseline 53.0, flag below 47.7)

| Boot | Prompt | decode tok/s | TTFT ms | prefill us | tokens / bytes | Line |
|---|---|---|---|---|---|---|
| 1 | p1 | 53.750 | 70 | 68054 | 256 / 1376 | b1:1906, 1913 |
| 1 | p2 | 53.752 | 70 | 67846 | 256 / 1221 | b1:1950, 1957 |
| 1 | p3 | 53.747 | 70 | 67907 | 256 / 1277 | b1:1994, 2001 |
| 2 | p1 | 53.665 | 71 | 68175 | 256 / 1376 | b2:1855, 1862 |
| 2 | p2 | 53.648 | 70 | 67950 | 256 / 1221 | b2:1899, 1906 |
| 2 | p3 | 53.647 | 70 | 67976 | 256 / 1277 | b2:1942, 1949 |

Lowest 53.647 tok/s, 1.2 % above 53.0. No run is flagged. These match the
builder's table.

### iperf3 from test-pc (`end.sum_received.bits_per_second`, Mbit/s)

| Boot | If | Dir | Run 1 | Run 2 | Run 3 | Median |
|---|---|---|---|---|---|---|
| 3 | usb0 | rx | 309.34 | 316.75 | 319.89 | 316.75 |
| 3 | usb0 | tx | 327.02 | 326.81 | 326.91 | 326.91 |
| 3 | eth0 | rx | 941.34 | 941.34 | 941.37 | 941.34 |
| 3 | eth0 | tx | 940.36 | 940.37 | 940.36 | 940.36 |
| 4 | usb0 | rx | 304.16 | 307.13 | 314.56 | 307.13 |
| 4 | usb0 | tx | 326.62 | 326.39 | 327.23 | 326.62 |
| 4 | eth0 | rx | 941.33 | 941.34 | 941.34 | 941.34 |
| 4 | eth0 | tx | 940.36 | 940.36 | 940.36 | 940.36 |
| 5 | usb0 | rx | 314.64 | 309.78 | 309.40 | 309.78 |
| 5 | usb0 | tx | 327.01 | 326.49 | 326.39 | 326.49 |
| 5 | eth0 | rx | 941.33 | 941.33 | 941.31 | 941.33 |
| 5 | eth0 | tx | 940.36 | 940.36 | 940.47 | 940.37 |

All 36 JSON files: TCP, 10 s, no `error` key. These match the builder's
table to one decimal. usb0 rx runs carry 5380-6654 retransmits each
(the baseline shows the same order, `docs/evidence/usb0-1318/README.md:80`).
The baseline was taken on a cold boot of an installed image; these are
session-image reboots (see the Layout row).

### Counts

- Boots reaching `slmos>`: 5 of 5.
- Networking smoke: 3 of 3 PASS, 12 of 12 checks each (plus one host-side failed attempt on boot 3).
- `nvgpu oplib smoke`: boot 1, 5 of 6 on the first send (kind 0 FAIL); boot 2, 6 of 6 start with PASS, all truncated.
- MNIST `3	40`: 6 of 6 with `lua-admin`; 0 of 1 with the checklist's `lua`.
- Eviction GPU dispatch `ok`: 0 on both boots.
- Sched GPU dispatch `ok`: 1934 (boot 1), 245 (boot 2).
- No count differs from the builder's tables.

## U = ✅ matrix rows the checklist left without a board check

| Row | Checklist's reason | Valid? |
|---|---|---|
| B11 | entry code, no shell view | yes |
| B17 | an assumption; covered by N1, N2, G1-G9 | yes |
| G20 | build property | yes |
| T6, T7 | tooling, another component | yes, if that component covers them (not checked here) |
| C1-C4 | camera, another board and component | yes (given in the bar) |
| N3 (part): telnet client, `telnetd` control, `telemetryd` | "not in the smoke script; no shell verb" | **no**. `telemetryd` has Lua bindings and could have been checked with `lua`; only the autostart banner `[TELNETD] autostart: listening on port 2323` (p1:1414, p3:1429) and the `tsh` check touch this part |
| B13 (part): `model load` | none given; only `slm xload` was planned | **no** |
| G13 (part): `slm gpu golden`, `slm golden` | neither image is built with `SLM_GPU_GOLDEN=ON` | reason is true, but the part stays unverified on this run |
| B5 (part): "3 PMM regions" | not printed on the console | yes; `Free pages:` recorded instead |

## Final table

| Row | Verdict | Kind | Evidence | Fix |
|---|---|---|---|---|
| S27 eviction Q-net on the GPU (G5) | FAIL | data (production.bin); method (G5) | b1:2401, 2410; b2:2299, 2308: `Models: stubs`, `attempts 0, ok 0` | 2 boots of a 23786ed9 + `EVICTION_MODELS=ON` image, expect `ok > 0` |
| S23 `nvgpu oplib smoke` (G6) | FAIL | data (boot 1); evidence (boot 2) | b1:2156 `smoke 0` FAIL on first send; b2:2098-2123 truncated | #1145 is not exempt; ruling needed. Re-capture whole lines on 2 boots |
| S24/S28/S31 MNIST (G3) | FAIL | method/evidence | b1:2218 checklist command errors; `lua-admin` gives `3	40` six times | ruling on the corrected command, no board time |
| N3b xload (B13) | FAIL | method/evidence | boot 4 `xload/boot-04-xload.txt`: no `done`/`loaded` line, tool killed | one more clean boot; `model load` unchecked |
| N4b bulk, usb0 from board | FAIL | method/evidence | 941.0 Mbit/s on the "usb0" leg, boots 3 and 4 | measure without eth0 as default route, or record as not measurable |
| Layout "5 cold boots" | FAIL | method/evidence | p3/p4/p5:12, 22: warm reboots from SD Linux | reword the bar or add a power-cycle networking check |
| All other rows (S1 boot lines x5, S2-S22, S25, S26, S29-S32, N1, N2, N3 smoke x3, N4 iperf3, N4b other legs, N5, restore) | PASS | | see the row table | |
