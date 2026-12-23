# CPU clock and busy rule of the clock governor (#39): raw captures

jetson-nano-1, 2026-12-22, UEFI-direct, images built with `NET_SSHD=ON
AI_WEIGHTS=real EVICTION_MODELS=ON`, every boot a cold power-on (at least 45 s
off). Qwen2.5-1.5B Q4_K_M on the GPU program. The images, in order: `4c8620d2`
(GPU and memory clocks only), `0db2e349` (first image with the CPU clock),
`2d6c0cba` and `ccd36ae2` (busy rule), `ddcd37c5` (growing hold, main
`7939ef6f` merged in), `9a4f2ae4` (the tree that was tested for the merge).

| Directory | Contents |
|---|---|
| `series-9a4f2ae4/` | Ten cold boots of `9a4f2ae4`, 2026-12-23 UTC. `boot-N`: console from power-on to the prompt. `run-N`: the checks of `tools/gov_boot.py`. The MAC address is masked |
| `network/` | iperf3 from jetson-nano-2 over the wired port, client side per run, and nano-1's clocks during the runs. `nano1-clocks-*`: `4c8620d2`, auto and fixed. `setA/`: rates set by hand to CPU 729 and memory 204 MHz. `setB/`: `2d6c0cba`. `setC/`: `ccd36ae2`. `fwd` is towards nano-1, `rev` from it |
| `latency/` | `bench context 1 1000`, `bench ipc cross` and `bench irq` after `clocks fixed`, five runs per file. `merged-main-*`: main `7939ef6f`. `merged-idlebench-1`, `-2`: `ddcd37c5`, first boot; `-3` to `-5`: a second boot |
| `boards/` | Clocks around a model load, a busy CPU, prompts and every exit path; one directory per image (the sha is in each capture) |
| `pi-5-2/` | pi-5-2, 2026-12-23 UTC, one cold boot each of main `7939ef6f`, `ddcd37c5` and `9a4f2ae4`: six `bench context 1 1000`, then the CPU clock (`thermal`) before, during and after prompts on the CPU, one of them ended with `slm stop`. SmolLM2-135M Q4_K_M |
| `bpmp-1718-series/` | Ten cold boots of `e351bbdb`, the BPMP reply fix (#1718) that this change builds on |
| `tools/` | The scripts that made the captures, run from the repository root; they need `docs/evidence/d1-power/tools/power_run.py` |

## Results

Ten cold boots of `9a4f2ae4`: 10 of 10 passed, no `[ERROR]` line, no failed clock
change. On every boot:

| | Result |
|---|---|
| Clocks at the prompt | CPU 729, GPU 306, memory 204 MHz |
| After `clocks fixed` | CPU 1728, GPU 1020, memory 3199 MHz, unchanged by the benchmarks |
| 5 s after the last prompt | CPU 729, GPU 306, memory 204 MHz |
| Decode, auto mode | 62.435-62.477 tok/s (20 prompts) |
| Time to first token, auto mode | 70-72 ms for the first prompt, 64 ms for the second |
| `bench context 1 1000`, fixed | 160-164 ns, mean 161.6 (30 runs) |
| `bench ipc cross`, fixed | 2057-2107 ns (20 runs), and 2096-2333 ns for the first run after `clocks fixed` (10 runs) |

The first `bench ipc cross` after `clocks fixed` is often about 10 % slower than
the next ones. The cause is not known.

Network, Mbit/s at the receiver:

| Image and clocks | To nano-1 | From nano-1 |
|---|---|---|
| `4c8620d2`, auto (CPU 1728, memory 204 MHz) | 440-442 | 829-835 |
| `4c8620d2`, `clocks fixed` | 941 | 936-939 |
| CPU 729, memory 204 MHz, set by hand | 403 | 709-716 |
| `2d6c0cba`, auto, 10 s runs | 894-913 | 900-915 |
| `ccd36ae2`, auto, 10 s run | 897 | 930 |
| `ccd36ae2`, auto, 20 s run | 927 | 933 |

In auto mode the first second of a transfer runs at the low clocks. TCP held at
420 Mbit/s and UDP at 700 Mbit/s (0 of 1208539 lost) stayed at those rates.
iperf3d ignores a TCP rate limit when it is the sender (#1717), so
`rev-b720M` is an unlimited run.

Pi 5: `bench context` 233-235 ns on main, 233-234 ns on `ddcd37c5` and 234-235 ns
on `9a4f2ae4`. On all three, the CPU ran at 1500 MHz when idle, at 2400 MHz during a prompt, and at 1500 MHz
again after a prompt that ended and one that was stopped.

Latency on jetson-nano-1 after `clocks fixed`, range of the five-run files:

| | main `7939ef6f`, 10 runs | `ddcd37c5`, 25 runs, 2 boots |
|---|---|---|
| `bench context`, two switches | 322-326 ns | 318-328 ns |
| `bench ipc cross`, mean | 2059-2160 ns | 2047-2321 ns (second boot: 2047-2107 after its first run, 2288) |
| `bench irq`, mean | 257-288 ns | 184-337 ns, and two runs of 28733 and 60924 ns |

Each of the two long `bench irq` means comes from one late timer tick (12.1 and
5.7 ms), in the first run, which starts about 0.1 s after `clocks fixed`. The
likely cause, not proven, is the EMC change: it keeps interrupts off for 7-11 ms
on the CPU that asks for it and on one that waits for the same lock (#1729).
