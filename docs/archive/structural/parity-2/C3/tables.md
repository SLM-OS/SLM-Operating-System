# C3 tables: capability re-check, jetson-nano-2, UEFI-direct (kexec-sunset Phase 2 parity run, #1252)

Builder's record of what was typed and what came back. No grading: the
critic compares these lines with `checklist.md` (committed 8c79c730, dated
Phase B notes added under the tables 2026-12-03).

## Images and captures

| Key | Image | How it booted | Banner / `kernel status` (verbatim) | ESP sha256 (16 hex) |
|---|---|---|---|---|
| P | `production.bin` | installed `\EFI\SLMOS\SLMOS.efi` (put there by C2), cold `power_cycle` through BootOrder `0009` | `SLM-OS v0.4.0 build 20261203065925 (23786ed9)` / `running kernel: SLM-OS 0.4.0 (build 20261203065925, sha 23786ed9)` | `d4f4b91589f93531` (C2 deploy line; C3 did not write it) |
| S | `sshd.bin` | session image `\EFI\SLMOS\SESSION.efi`, BootNext `000F` "SLM-OS Session", set by `scripts/jetson-uefi-deploy.sh --session` | `SLM-OS v0.4.0 build 20261203070115 (23786ed9-dirty)` / `running kernel: SLM-OS 0.4.0 (build 20261203070115, sha 23786ed9-dirty)` | `3d2c48c8f939d1b4` (deploy lines in `esp-01/02/03-session.txt`) |

Boots: 1 and 2 = P, 3, 4 and 5 = S. Captures (dev host, not in the repo):
`~/slmos-ref/derivatives/parity-2/C3/boot-0N.txt`. Each file holds a header,
the whole power-on capture, then every shell reply as returned by labctl,
in `===== <time> <label> =====` blocks. Line numbers below are `grep -n` lines
of those files (`bN:L` = `boot-0N.txt` line L). Host-side outputs are in `smoke/`,
`iperf3/`, `xload/` and `bulk/` beside them. Console echo bytes are often
garbled (TCU input path); the reply lines are not.

## Row table

### Boot lines (S1), every boot

| Step / row | Capability | Boot | Observed line (verbatim) | Capture |
|---|---|---|---|---|
| S1 B1 | Boot to shell | 1 / 2 | `boot_test` PASS, `slmos>` 42.9 s / 43.0 s after power-on | b1:2, b2:2 |
| S1 B1 | Boot to shell | 3 / 4 / 5 | `slmos>` reached; captures 47.5 / 49.6 / 49.5 s from the deploy script's return (warm reboot, includes Linux shutdown) | b3, b4, b5 header line 5 |
| S1 B2 | EL2 + VHE | 1, 2 | `[INFO] Running at EL2 (VHE) on Jetson Orin Nano` | b1:1078, b2:1078 |
| S1 B3 | 6 CPUs, NDIV | 1, 2 | `[INFO] SMP: 5/5 secondary CPUs online`; `[INFO] cpufreq: CPU 5 NDIV 157 (2009 MHz) -> 135 (1728 MHz), matching CPU 0`; `[PASS] All 6 CPUs online` | b1:1194, 1200, 1203; b2 same lines |
| S1 B5 | PMM | 1, 2 | `[INFO] PMM initialized (buddy allocator)` | b1:1135, b2:1135 |
| S1 B6 | BPMP | 1, 2 | `[INFO] BPMP: MRQ_PING round-trip OK` | b1:1242, b2:1242 |
| S1 B7 | EMC floor | 1, 2 | `[INFO] EMC: 204 MHz (rc=0) -> floor 3199 MHz, BPMP chose 3199, reads 3199 MHz (rc=0)`; `[INFO] EMC: 3199 MHz at the end of boot (65 checks, 0 drops)` | b1:1243, 1384; b2:1243, 1384 |
| S1 B8 | Fan | 1 / 2 / 3 / 4 / 5 | `[INFO] fan: PWM3 at 9600000 Hz (pfm 0), level 73/255, tachometer on` (levels 73 / 76 / 68 / 69 / 69) | b1:1245, b2:1245, b3:1263, b4:1263, b5:1263 |
| S1 B12 | Boot model | 1 / 2 / 3 / 4 / 5 | `[INFO] Boot model qwen2.5-1.5b-instruct-q4_k_m.gguf: 1065 MiB at 0x1fd600000 (stub read 6456 ms, ...)`; stub read 6456 / 6469 / 7713 / 9906 / 10119 ms | b1:1132, b2:1132, b3:1150, b4:1150, b5:1150 |
| S1 B14 | Entropy seed | 1-5 | `[slmos] rng: EFI_RNG_PROTOCOL seed, 32 bytes`; `[RNG] init: source=jitter rng_seed=0B kaslr_seed=0B efi_rng=32B` | b1:1046, 1178; b2 same; b3/b4/b5:1064, 1196 |
| S1 G1 | GA10B cold | 1, 2 | `[INFO] GA10B cold bring-up complete — GPU compute available` | b1:1305, b2:1305 |
| S1 G2 | Channel | 1, 2 | `[INFO] ga10b-cold: channel 1 (TSG 1) on the runlist, doorbell token 0x1, inst 0x23ffa9000` | b1:1296, b2:1296 |
| S1 G3-G6 | Pipelines | 1, 2 | `[INFO] mnist-gpu: 8-op pipeline installed (v7) ...`; `[INFO] sched-mlp-gpu: 8-op pipeline built (v7, kind 1, stored) ...`; `[INFO] eviction-qnet-gpu: 9-op pipeline built (v7, kind 2, stored) ...`; `[oplib-cold] attached to channel 1 ...` | b1:1298, 1300, 1301, 1304; b2 same |
| S1 N1/N2 | usb0, eth0 | 1 / 2 / 3 / 4 / 5 | `[INFO] Network interface initialized: usb0 (usb-cdc-ecm)`, `... eth0 (rtl8168)`; `[INFO] pcie-c8: link up: LTSSM 0x11 Gen1 x1, 100 ms after PERST# release, t=40.449789 s` (t = 40.45 / 40.61 / 40.73 / 42.89 / 43.12 s) | b1:1405, 1412, 1250; b2:1405, 1412, 1250; b3/b4/b5:1423, 1430, 1268 |

Error/warning scan of every power-on capture: only firmware `WARNING` lines,
no SLM-OS `[WARN]`, `[ERROR]`, `PANIC` or `Unhandled Exception`.

### Shell rows, boots 1 and 2 (image P)

| Step | Capability | Command | Boot 1: observed (verbatim) | b1 line | Boot 2: observed (verbatim) | b2 line |
|---|---|---|---|---|---|---|
| S2 | Image identity | `kernel status` | `running kernel: SLM-OS 0.4.0 (build 20261203065925, sha 23786ed9)` | 1427 | same | 1428 |
| S3 | EL, NDIV, ticks | `cpu` | `0  online   EL2h     no        shell` (all 6 EL2h); `cpu0=135/1728 ... cpu5=135/1728`; CPU 0 ticks `2560` | 1437, 1457, 1448 | same EL and NDIV; CPU 0 ticks `4146` | 1444, 1464, 1455 |
| S4 | Tick rate under a spin | `cpu`; `lua -e "...<2000..."`; `cpu` | `spun	2000`; CPU 0 ticks 17545 -> 17935, CPU 1 17554 -> 17943 between replies ~10:03:51.5Z and ~10:03:55.5Z (390 in ~4.0 s) | 1550, 1583, 1609 | `spun	2000`; CPU 0 6107 -> 6456, CPU 1 6117 -> 6466 between ~10:25:41.6Z and ~10:25:45.1Z (349 in ~3.5 s) | 1507, 1539, 1565 |
| S5 | SCTLR uniform | `coherency regs` | `SCTLR_EL2  0x0000000030c5183d (M=1 C=1 I=1)` on CPU 0, `0x0000000030c51835` on CPUs 1-5; `coherency regs: 6 of 6 CPUs reported` | 1663, 1740 | same values; `coherency regs: 6 of 6 CPUs reported` | 1599, 1676 |
| S6 | BPMP from shell | `bpmp ping` | `MRQ_PING round-trip:  OK` | 1647 | same | 1688 |
| S7 | Thermal | `thermal` | `thermal (C): cpu=51.5 gpu=54.1 soc0=51.3 soc1=50.7 soc2=51.3 tj=54.1` | 1655 | `thermal (C): cpu=51.3 gpu=53.8 soc0=51.0 soc1=50.5 soc2=51.0 tj=53.8` | 1696 |
| S8 | Fan control | `thermal fan`, `thermal fan 128`, (5 s) `thermal fan`, `thermal fan auto`, `thermal fan` | `fan: auto pwm=92/255 target=92 hottest=54.2 C`; after 128: `fan: 2789 rpm  CSR=0x80810000  pwm3 clk=9600000 Hz`; `fan: auto pwm=128/255 target=91 hottest=53.9 C` (auto restored, ramping) | 1748, 1762, 1773 | `fan: auto pwm=90/255 target=90 hottest=53.7 C`; after 128: `fan: 2783 rpm ...`; `fan: auto pwm=118/255 target=85 ...` (ramping down) | 1703, 1717, 1728 |
| S9 | EMC floor held | `clocks` | `emc hold   floor 3199 MHz: 226 checks, 0 drops (` (tail cut by `capture_until`) | 1787 | `emc hold   floor 3199 MHz: 129 checks, 0 drops (first after -, last after -), 0 restored` | 1742 |
| S10 | EL0 task | `usertest` | `usertest: ok` | 1796 | `usertest: ok` | 1753 |
| S11 | EL0 mmap | `mmaptest` | `[MMAPTEST] mmap+write+read+munmap ok`; `mmaptest: ok` | 1804, 1807 | same | 1761, 1764 |
| S12 | EL0 ELF | `userelf` | `[ELFTEST] hello from EL0 ELF`; `userelf: ok` | 1815, 1818 | same | 1772, 1775 |
| S13 | `/boot/models` | `ls /boot/models` | `qwen2.5-1.5b-instruct-q4_k_m.gguf  (1117320736 bytes)` | 1827 | same | 1784 |
| S14 | Cold state | `nvgpu cold` | `cold: rc=0 done=policies` | 1834 | same | 1791 |
| S15 | GPU program smoke | `slm gpu smoke` | `slm gpu smoke: PASS, 400 launches, 0 bad elements, gpu 2471 us (6179 ns/launch), wait 2493 us, evict 6 us` (resent: first reply cut at b1:1842) | 1847 | `slm gpu smoke: PASS, 400 launches, 0 bad elements, gpu 2479 us (6197 ns/launch), wait 2617 us, evict 7 us` | 1799 |
| S16 | Clocks before | `clocks` | `emc hold   floor 3199 MHz: 255 checks, 0 drops ...` (emc 3199, gpc0clk 1020) | 1860 | `emc hold   floor 3199 MHz: 154 checks, 0 drops ...` | 1812 |
| S17 | Zero-copy load | `slm load /boot/models/qwen2.5-1.5b-instruct-q4_k_m.gguf` | `[slm] loaded handle=0  arch=qwen2  blocks=28 ...`; `[slm] zero-copy from boot memory, 345 ms` | 1868, 1869 | same load line; `[slm] zero-copy from boot me` (cut by `capture_until`) | 1820, 1821 |
| S18 | GPU program built | `slm launch 0 --ctx 512 --sampler greedy --gpu on` | `[slm] session=0 backend=GPU program(launches=423 barriers=310 batch=64 arena=19MB weights=64KB) ...` | 1878 | same | 1827 |
| S19 | Decode p1-p3 | see Qwen table | `[slm] ttft=70 ms  decode=53.750 tok/s ...` | 1906, 1950, 1994 | `[slm] ttft=71 ms  decode=53.665 tok/s ...` | 1855, 1899, 1942 |
| S20 | Stats, clocks, path | `slm stats 0 --gpu`; `clocks`; `slm gpu` | `clocks   : EMC 3199 MHz, GPC 1020 MHz`; `emc hold ... 362 checks, 0 drops`; `session 0: GPU program, gpu_tokens=957 cpu_tokens=0 gpu_us/token=14599 ...` | 2031, 2070, 2079 | `clocks   : EMC 3199 MHz, GPC 1020 MHz`; `... 205 checks, 0 drops`; `... gpu_us/token=14626 ...` | 1979, 2016, 2025 |
| S21 | Close | `slm close 0` | `Closed session 0` | 2096 | same | 2040 |
| S22 | oplib on cold channel | `nvgpu oplib cold`; `nvgpu oplib status` | `[oplib-cold] attached: channel 1 inst 0x23ffa9000, active=yes, ...`; `[oplib] op_count=33, sass_region_len=307456` | 2104, 2115 | same | 2047, 2056 |
| S23 | oplib smokes | `nvgpu oplib smoke 0/2/3/5/6/12`; `nvgpu oplib dispatch-rmsnorm` | `smoke: op_kind=0 dispatched: FAIL: first non-zero at out[0]=0xfe (expected 0x00).`; kinds 2, 3, 5, 6, 12 `... dispatched: PASS (... verified zero)`; `dispatch-rmsnorm: PASS — GPU wrote output`; smoke 0 sent again: `smoke: op_kind=0 dispatched: PASS (512 output bytes verified zero)` | 2156, 2165-2193, 2203, 2211 | `smoke: op_kind=0 dispatched: PASS` (first send) and 2, 3, 5, 6 PASS; `smoke: op_kind=12 dispatched: PA` (cut by `capture_until`); `dispatch-rmsnorm: PASS — GPU wrote output` | 2098-2123, 2131 |
| S24 | MNIST GPU | `lua-admin -e "local b,a=slm.gpu_run_mnist() print(a, b and #b)"` (deviation) | `3	40` | 2262 | `3	40` | 2140 |
| S25 | sched/eviction vs CPU | `nvgpu cold check` | `check sched: PASS - argmax 8 (want 8), 0/42 logits outside 1e-3`; `check eviction: PASS - row 0 score bits 0x3f2c7335 (want 0x3f2c7334, 1e-4)` | 2228, 2230 | same | 2148, 2150 |
| S26 | Sched MLP on GPU | `sched stats`; `gpu use inference on`; `gpu use sched on`; `sched policy ai_mlp`; `bench sched-policy`; `sched stats`; restore | before `Policy:           heuristic`, `Attempts:     0, ok 0, fallback 0`; after `Attempts:     2933, ok 1934, fallback 999 (rate-limited 999)` | 2238, 2253, 2336 | before `heuristic`, `Attempts: 0`; after `Attempts:     1245, ok 245, fallback 1000 (rate-limited 1000)` | 2158, 2173, 2237 |
| S27 | Eviction Q-net on GPU | `gpu use eviction on`; `eviction policy mlp`; `bench eviction`; `eviction stats`; restore | `Best: lfu (97 faults)`; `Models:              stubs`; `GPU dispatch:        attempts 0, ok 0 (scores rejected 0), fallback 0 (rate-limited 0, oversize 0)`; restore `Switched weight pool to: LRU (workspace reset to LRU)` | 2392, 2401, 2410, 2425 | same four lines | 2290, 2299, 2308, 2321 |
| S28 | MNIST after kind switch | `lua-admin -e ...` (deviation) | `3	40` | 2432 | `3	40` | 2328 |
| S29 | Submits | `nvgpu submit`; `nvgpu submit-compute` | `submit: rc=0, state=7`; `submit-compute: rc=0, state=7` | 2441, 2449 | same | 2336, 2344 |
| S30 | Weights pool | `nvgpu oplib wpool 64`; `nvgpu weights-pool smoke 0x1000` | `oplib wpool: gpu_va=0x48600000 size=64 MB`; `[weights-pool] smoke PASS — 4096 B byte-exact via GPU page-table walk of gpu_va=0x48600000 (cold channel)` | 2457, 2465 | same | 2352, 2359 |
| S31 | Recovery by hand | `nvgpu cold recover`; `... recover status`; `nvgpu cold check`; `lua-admin -e ...` | `[gpu] channel recovered: level 1 (L1 0, L2 0), 567 us after the failure (recovery 567 us), epoch 1; ...`; `recoveries: 1, channel up, epoch 1`; both checks PASS (as S25); `3	40` | 2472, 2480, 2489-2491, 2499 | `... 574 us after the failure (recovery 573 us), epoch 1; ...`; `recoveries: 1, channel up, epoch 1`; both checks PASS; `3	40` | 2366, 2374, 2383-2385, 2393 |
| S32 | End of boot | `clocks`; `thermal fan` | `emc hold   floor 3199 MHz: 706 checks, 0 drops (first after -, last after -), 0 restored`; `fan: auto pwm=92/255 target=92 hottest=54.2 C` | 2512, 2519 | `... 301 checks, 0 drops ...`; `fan: auto pwm=92/255 target=92 hottest=54.2 C` | 2406, 2413 |

### Networking rows, boots 3, 4 and 5 (image S)

| Step | Capability | Command | Boot 3 (b3 line) | Boot 4 (b4 line) | Boot 5 (b5 line) |
|---|---|---|---|---|---|
| N0 | Image | `kernel status`; deploy line | `running kernel: SLM-OS 0.4.0 (build 20261203070115, sha 23786ed9-dirty)` (1451); `esp: EFI/SLMOS/SESSION.efi sha256=3d2c48c8f939d1b4` | same (1451) | same (1451) |
| N0b | `/boot/models` | `ls /boot/models` | `qwen2.5-1.5b-instruct-q4_k_m.gguf  (1117320736 bytes)` (1458) | — | — |
| N1 | Both bound | `ifconfig` | `eth0: flags=UP,DHCP(bound),DEFAULT` 192.168.4.93, `usb0: flags=UP,DHCP(bound)` 192.168.4.5, first try (1466, 1470) | same (1460, 1464) | same (1460, 1464) |
| N2 | SSH user, iperf3d | `adduser root <pw>`; `iperf3d start` | `adduser root: ok`; `iperf3d: listening on port 5201` (1480, 1488) | same (1474, 1482) | same (1474, 1482) |
| N3 | Smoke, 12 checks | `IPERF3=<wrapper> scripts/tests/jetson-uefi-net-smoke.sh ...` | `net-smoke: PASS` (1505; second run, see deviations) | `net-smoke: PASS` (1499) | `net-smoke: PASS` (1499) |
| N4 | iperf3 bench | `docs/evidence/usb0-1318/bench.sh ...` | see iperf3 table (1508-1511) | (1502-1505) | (1502-1505) |
| N3b | xload | `python3 scripts/tools/slm-xload.py 192.168.4.93 tiny scripts/fixtures/slm/tiny_qwen2.gguf`; `slm list`; `slm unload 0` | `[slm-xload] kernel: SLM-XLOAD done received=773280`; `[slm] loaded handle=0  arch=qwen2  blocks=2 ...`; `Loaded SLMs (1):` with row `0    qwen2    266    0    tiny`; `Unloaded SLM handle 0` (1516, 1517, 1524, 1535) | `[slm-xload] kernel: slmos>` then killed by `timeout 300` (exit 124, #1339); `Loaded SLMs (1):` row `0 ... tiny`; `Unloaded SLM handle 0` (1510, 1519, 1530) | — |
| N4b | 1 GiB bulk | see bulk table | (1556-1620) | (1545-1611) | — |
| N5 | Clean up | `iperf3d stop` | `iperf3d: stopped` (1633) | `iperf3d: stopped` (1620) | `iperf3d: stopped` (1510) |

## Qwen2.5-1.5B, GPU program, per run (boots 1 and 2, image P)

Greedy, 256 tokens, `slm reset 0` before each prompt. Prefill = `slm gpu profile 0`
"last prefill 64 rows gpu". Generated text was identical between boots for each prompt.

| Boot | Prompt | Decode tok/s | TTFT (ms) | Prefill 64 rows gpu (us) | Capture |
|---|---|---|---|---|---|
| 1 | p1 | 53.750 | 70 | 68054 | b1:1906, 1913 |
| 1 | p2 | 53.752 | 70 | 67846 | b1:1950, 1957 |
| 1 | p3 | 53.747 | 70 | 67907 | b1:1994, 2001 |
| 2 | p1 | 53.665 | 71 | 68175 | b2:1855, 1862 |
| 2 | p2 | 53.648 | 70 | 67950 | b2:1899, 1906 |
| 2 | p3 | 53.647 | 70 | 67976 | b2:1942, 1949 |

After the runs (S20):

| Boot | `slm stats 0 --gpu` | `clocks` | `slm gpu` |
|---|---|---|---|
| 1 | `prefill  : 64 tokens, 68 ms, 935.5 tok/s`; `decode   : 256 tokens, 4744 ms total, 53.7 tok/s`; `clocks   : EMC 3199 MHz, GPC 1020 MHz` (b1:2024-2031) | emc 3199 MHz, gpc0clk 1020 MHz, 362 checks, 0 drops (b1:2066-2070) | `gpu_us/token=14599` (b1:2079) |
| 2 | `prefill  : 64 tokens, 68 ms, 934.5 tok/s`; `decode   : 256 tokens, 4753 ms total, 53.6 tok/s`; `clocks   : EMC 3199 MHz, GPC 1020 MHz` (b2:1972-1979) | emc 3199 MHz, gpc0clk 1020 MHz, 205 checks, 0 drops (b2:2016) | `gpu_us/token=14626` (b2:2025) |

## iperf3 from test-pc, 3 x 10 s TCP (Mbit/s, `end.sum_received.bits_per_second`)

`rx` = to the board (`iperf3 -c <board>`), `tx` = from the board (`-R`). JSON per
run in `~/slmos-ref/derivatives/parity-2/C3/iperf3/boot-0N/`.

| Boot | Interface | Direction | Run 1 | Run 2 | Run 3 | Median |
|---|---|---|---|---|---|---|
| 3 | usb0 | rx | 309.3 | 316.8 | 319.9 | 316.8 |
| 3 | usb0 | tx | 327.0 | 326.8 | 326.9 | 326.9 |
| 3 | eth0 | rx | 941.3 | 941.3 | 941.4 | 941.3 |
| 3 | eth0 | tx | 940.4 | 940.4 | 940.4 | 940.4 |
| 4 | usb0 | rx | 304.2 | 307.1 | 314.6 | 307.1 |
| 4 | usb0 | tx | 326.6 | 326.4 | 327.2 | 326.6 |
| 4 | eth0 | rx | 941.3 | 941.3 | 941.3 | 941.3 |
| 4 | eth0 | tx | 940.4 | 940.4 | 940.4 | 940.4 |
| 5 | usb0 | rx | 314.6 | 309.8 | 309.4 | 309.8 |
| 5 | usb0 | tx | 327.0 | 326.5 | 326.4 | 326.5 |
| 5 | eth0 | rx | 941.3 | 941.3 | 941.3 | 941.3 |
| 5 | eth0 | tx | 940.4 | 940.4 | 940.5 | 940.4 |

## 1 GiB bulk (boots 3 and 4)

File on test-pc `/tmp/parity2-1g.bin`, sha256 `47563a19068b0ba47a862800b27485a4e74cf4d88e9b398e303d3cdc0cf9b654`
(removed after boot 4). JSON in `~/slmos-ref/derivatives/parity-2/C3/bulk/`.

| Boot | Leg | Seconds | Mbit/s | Hash | Board `bulk status` |
|---|---|---|---|---|---|
| 3 | to board via usb0 (192.168.4.5) | 27.481 | 312.6 | `"sha_match": true` | `27480072 us (312.5 Mbit/s)`, `to-DUT CPU: cpu0 91.5%` |
| 3 | from board, `bulk send` after the usb0 leg | 9.129 | 941.0 | sha256 equal | `9128997 us (940.9 Mbit/s)` (probably eth0, see deviations) |
| 3 | to board via eth0 (192.168.4.93) | 9.140 | 939.8 | `"sha_match": true` | `9139673 us (939.8 Mbit/s)`, `cpu0 72.0%, all CPUs 150.6%` |
| 3 | from board after the eth0 leg | 9.131 | 940.7 | sha256 equal | `9131194 us (940.7 Mbit/s)` |
| 4 | to board via usb0 | 27.419 | 313.3 | `"sha_match": true` | `27418334 us (313.2 Mbit/s)`, `cpu0 91.4%` |
| 4 | from board after the usb0 leg | 9.129 | 941.0 | sha256 equal | `9128737 us (940.9 Mbit/s)` (probably eth0) |
| 4 | to board via eth0 | 9.140 | 939.9 | `"sha_match": true` | `9139089 us (939.9 Mbit/s)`, `cpu0 71.5%, all CPUs 150.4%` |
| 4 | from board after the eth0 leg | 9.130 | 940.9 | sha256 equal | `9129772 us (940.8 Mbit/s)` |

## Networking smoke, per check (boots 3, 4, 5)

Identical lines on all three boots except the iperf3 rates:

```
net-smoke: eth0  dhcp    PASS 192.168.4.93 (flags=UP,DHCP(bound),DEFAULT)
net-smoke: eth0  ping    PASS 3 received
net-smoke: eth0  arp     PASS 3c:6d:66:b5:49:08
net-smoke: eth0  tsh     PASS port 2323, net status: Network: UP
net-smoke: eth0  ssh     PASS port 2222: password login, net status: Network: UP
net-smoke: eth0  iperf3  PASS 941.4 Mbit/s TCP host->board, 5 s
net-smoke: usb0  dhcp    PASS 192.168.4.5 (flags=UP,DHCP(bound))
net-smoke: usb0  ping    PASS 3 received
net-smoke: usb0  arp     PASS a0:ce:c8:0e:9a:21
net-smoke: usb0  tsh     PASS port 2323, net status: Network: UP
net-smoke: usb0  ssh     PASS port 2222: password login, net status: Network: UP
net-smoke: usb0  iperf3  PASS 319.0 Mbit/s TCP host->board, 5 s
net-smoke: PASS
```

usb0 iperf3 line: 319.0 (boot 3), 305.5 (boot 4), 310.7 (boot 5) Mbit/s; eth0 941.4 on all three.
Boot 3's first smoke run (wrapper not executable) is kept as
`smoke/boot-03-smoke-attempt1-wrapper-not-executable.txt`: ten PASS, both iperf3 checks
`FAIL timeout: failed to run command '<wrapper>': Permission denied`.

## Power-ups and ESP transactions

`power-ups.tsv`: 9 rows. 5 power cycles from running SLM-OS with 15 s off
(boots 1 and 2, and the F11 paths for boots 3, 4 and 5), 1 more for the final
restore, and 3 warm reboots into the session image. Every power-up showed
firmware output. Every F11 menu opened on the first try, and every Down+Enter gave
`L4TLauncher: Attempting Direct Boot`. No power-up followed an SD Linux poweroff,
so the #1329 case did not arise. Board started off and was left off
(`systemctl poweroff` 11:10:28Z, ping stopped 11:10:38Z, `power_off` 11:10:55Z).

`esp-transactions.tsv`: 6 rows. 3 `--session` writes, 1 `--session-clear`,
1 `--restore`, 1 `--check`. All exit 0, fsck clean before and after, no exit-5 retry.

`--restore` put `SLMOS.efi.prev` (`e639471193f089e7`) back over the C2-installed
`production.bin`; `SLMOS.efi.prev` is now absent.

## After-check beside C1's before-check

`C1/before-check.txt`:

```
# 2026-12-03T07:09:35Z: scripts/jetson-uefi-deploy.sh --check 192.168.4.5
esp: fsck clean; fresh mount, caches dropped
esp:   SLMOS.efi           9193472  e639471193f089e7
efi: BootCurrent: 0001
efi: BootOrder: 0009,0001,0008,0007,000D,000C,000B,000A,0003,0005,0002,0004,0000,0006
efi: Boot0009* SLM-OS Direct
efi: Boot000E* SLM-OS NVMe
# exit=0
```

`C3/after-check.txt`:

```
# 2026-12-03T11:09:54Z: scripts/jetson-uefi-deploy.sh --check 192.168.4.5 e639471193f089e7
esp: fsck clean; fresh mount, caches dropped
esp:   SLMOS.efi           9193472  e639471193f089e7
efi: BootCurrent: 0001
efi: BootOrder: 0009,0001,0008,0007,000D,000C,000B,000A,0003,0005,0002,0004,0000,0006
efi: Boot0009* SLM-OS Direct
efi: Boot000E* SLM-OS NVMe
# exit=0
```

`diff` of the two files differs only in the comment lines (time, and the expected-hash argument).
BootCurrent is 0001 in both: both checks ran from SD Linux reached through F11.

## Deviations

1. **MNIST command (S24, S28, S31):** `lua -e` gives `attempt to call a nil value (field 'gpu_run_mnist')`.
   `slm.gpu_run_mnist` is only in the admin Lua library (`kernel/src/lua_slm.c:4853`, `:4958`), so the same script ran with `lua-admin -e`.
2. **Boots 1-2 power and capture** used `boot_test(runs=1)` (same 15 s power cycle, capture from power-on, seconds to `slmos>` reported) instead of `power_cycle` plus `serial_capture`.
3. **One command per `serial_send`**, S19 included, because a multi-line send garbled (boot 1 S4 attempt, b1:1478).
   Some replies were cut where `capture_until` matched mid-line: b1 S9 and the first S15 send, b2 S17, S22 and S23 kind 12. Each is noted in the log.
   b1 S15 was resent; its second reply has the same numbers and may be the first run's line arriving late.
4. **S26:** `bench sched-policy` prints no winner line. Boot 1's capture ran the full 180 s on a `capture_until` that never matched; boot 2 stopped on the last table row.
5. **S27:** `eviction stats` shows `Models: stubs` and GPU dispatch attempts 0 on both boots, so no eviction Q-net work reached the GPU in this step. This is recorded, not graded.
6. **N3 on boot 3:** the first smoke run failed both iperf3 checks because of the builder's own wrapper (not executable). It was rerun after `chmod +x`, and both outputs are kept.
7. **N3b on boot 4:** `slm-xload.py` hung after the kernel had loaded the model (`slm list` shows it). It was killed by `timeout 300` and not rerun; filed #1339.
8. **N4b "usb0 from board":** `bulk send` cannot pick an interface, and eth0 is the default route, so this leg probably went out on eth0 (941 Mbit/s). That is inferred, not measured. The usb0 from-board direction is not measured.
9. **Final restore** ran `--restore` after `--session-clear`, as the orchestrator listed. It restored C1's `SLMOS.efi` (`e639471193f089e7`) over C2's `production.bin`.

## Issues

- #1339 (new): `slm-xload.py hangs after a successful upload when done, loaded and prompt arrive in one recv` (bug, platform:jetson, sub:ai-runtime, P3-low, origin:hardware, Backlog).
- #1145 (comments): boot 1 S23 `smoke: op_kind=0` FAIL on the first send, then PASS on the resend; boot 2 PASS on the first send.
