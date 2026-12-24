# Final benchmark of #1744: SLM-OS against llama.cpp and Ollama

Written on 2026-12-24 (UTC), before any run. Deviations go to `LOG.md`, dated, with
the reason. The method is that of the published comparison
([`gpu-speed-1488/METHOD.md`](../../gpu-speed-1488/METHOD.md), with its energy
windows from D1); this file states everything that decides a figure and marks what
differs.

## Board and software

- jetson-nano-2 only, wall power from its plug outlet.
- SD Linux: JetPack 6.2.1, llama.cpp `1579b025` with CUDA, Ollama 0.40.21. Both were
  removed after the published runs and installed again on 2026-12-23 for the #1744
  profile, so the builds are of the same versions but not the same files.
- GGUF files as published: Qwen2.5-1.5B Q4_K_M `6a1a2eb6...`, Llama-3.2-1B Q4_K_M
  `6f85a640...`. A preparation boot, which is not counted, checks their sha256,
  Ollama's blobs, the prompts, the client script and both versions, and sends one
  request to each server.
- SLM-OS: `main` with #1823 and #1824, built with `NET_SSHD=ON AI_WEIGHTS=real
  EVICTION_MODELS=ON`. The commit and the image's sha256 go into `LOG.md` before its
  first boot. All five boots use one image.
- Clocks on both sides: CPU 1728, GPU 1020, EMC 3199 MHz. Linux: the power mode is
  read and noted at every boot before anything else, then MAXN_SUPER and
  `jetson_clocks`; read back before and after every series and energy run; 25W is
  set again at the end of the boot. SLM-OS: `clocks fixed`, with `clocks` read before
  and after every series and energy run.

## Boots

Five cold power-on boots per side, each after at least 45 s with the outlet off.

- **Linux**: Qwen, then Llama. For each model both runtimes. Odd boots run llama.cpp
  first, even boots Ollama first. *Differs*: the published boots always ran llama.cpp
  first.
- Both servers are stopped and the page cache is emptied before each server start.
  *Differs*: not done before. With a full page cache llama-server's first CUDA
  allocation has failed on this board (#1744 profile).
- **SLM-OS**: Qwen, then Llama, from the session slot, as published. SD Linux runs
  before each boot only to stage the image.

## Per model and runtime, on every boot

- **Speed.** Greedy, context 4096, 256 output tokens, six requests each for the
  prompts of 64 (Qwen) or 66 (Llama), 512 and 2048 tokens in `scripts/bench/prompts`.
  The first request of each series is left out, so five count. The first token is
  SLM-OS's own timestamp, and on Linux the client's wall time on the same board. The
  server's own prompt time is kept beside it. Decode is the rate after the first
  token.
- **Energy.** The short prompt with 256 tokens back to back for at least 65 s after
  the first request, which is left out, with a 60 s idle window before and after and
  20 s of settling before each. Energy per token is the window's energy at the
  outlet over the tokens generated in it, prompt processing included. The readings
  come from labctl's `power_samples` with `power_watch` on (D1's method).
- **SLM-OS output.** `slm outcheck` once per model and boot.

## Statistics

A boot's figure is the median of its counted requests, or its one energy window. A
runtime's figure is the median of the five boots with [min-max].

A difference between SLM-OS and a Linux runtime is claimed only if the per-boot values
of the two do not overlap and the medians differ by at least:

- **first token 1.5 %, decode 0.5 %, energy per token 1 %** (the published limits, set
  above the largest movement of the control boots then).

**A first-token lead** has to meet more, because the two sides are timed differently.
SLM-OS's timestamp is cut to whole milliseconds, so up to 1 ms is added to it; the
Linux client's time includes HTTP and tokenizing. A lead is claimed only if SLM-OS's
median plus 1 ms is below the server's **own** prompt time (the median of the boots) by
at least 1.5 %. A figure between that and the client's time is "not claimed". The
percentages in the tables are against the client's time, as published, with those
against the server's own time beside them.

## Void runs

Nothing is made void because of its value. Void are:

- a boot that was not a cold power-on boot, an SLM-OS boot of another image, or a boot
  whose script did not finish: the whole boot is repeated under the next free number;
- a series or energy run with a clock or power mode read-back other than the ones
  above, or during which a throttle or over-current counter of the board went up: that
  runtime's results of the boot are void, and the boot is repeated;
- a power window with coverage below 90 % (gaps over 2 s count as lost) or during
  which something else used the board: the window is repeated on the same boot, up to
  three attempts, and the first good one counts.

All void data stay in the raw files and are listed in `LOG.md`.

## The two sides are hours apart

In the baseline of 2026-12-22 Linux and SLM-OS boots took turns; in the published
final measurement SLM-OS's five boots had one Linux control boot before and one after.
Here all Linux boots run first and SLM-OS's follow about ten hours later. What
that can change:

- the room's temperature, and with it leakage power, the fan's power and possibly the
  GPU's temperature (energy; speed only if the board throttles);
- the supply voltage and the power supply's temperature, so its loss (energy);
- the meter: another board watched on the same strip takes readings away (coverage,
  not the level);
- background work of SD Linux, which depends on the time of day (Linux figures).

Neither the clocks nor the software change, so speed is expected to stay the same.

**Check.** One complete Linux boot, llama.cpp first, runs in the SLM-OS session between
SLM-OS boots 2 and 3. Each of its 28 figures (12 first tokens, 12 decode rates, 4
energies) is compared with the median of the five Linux boots.

- All within 1.5 % (first token), 0.5 % (decode) and 1 % (energy): the five Linux
  boots are the comparison, and nothing is corrected.
- Any figure outside: four more Linux boots follow in the SLM-OS session. The five
  Linux boots of that session, the control included, then replace the earlier five for
  **all** figures. Both sets are published.

The control boot is not added to the five in the first case.

## Linux now against the published Linux figures

Reported with the same three limits, figure by figure. A figure beyond its limit is
reported as such; it changes nothing in which boots count.

## Added on 2026-12-24 at 05:20, during the Linux boots and before any SLM-OS run

The lab host's own network link became slow during Linux boot 5 (`LOG.md`). On Linux
the load loop runs on the board, so only the power readings suffer, and the coverage
rule covers that. SLM-OS's requests are sent from the lab host, so a slow link would
put idle time between them, into the energy window. Therefore:

- An SLM-OS energy window is also void when the time in it that no request accounts
  for (window length minus the sum of the requests' own total times) is above 0.12 s
  per request. The ten published windows of each set had at most 0.114 s.
- A boot of either side starts only after the lab host's gateway has answered in under
  40 ms on average for a minute.

## Added on 2026-12-24 at 08:00, after the Linux boots and before any SLM-OS run

Decided by the lead, with the Linux figures known.

**The over-current counter on the SLM-OS side.** SLM-OS cannot read the `oc3` event
count without new image code (read from the sources, not tried on the board):

- The BPMP firmware has a call that returns the count per alarm (`MRQ_OC_STATUS`, 84, in
  Linux's `bpmp-abi.h`, marked for Tegra234). SLM-OS talks to the BPMP, but nothing in
  its kernel sends this call, and no shell command sends a call by number.
- The shell's `peek` reads physical addresses. The TRM gives only the address range of
  the block (`SOC_THERM`, `0x0d280000`), no registers, and the device tree copy at hand
  has none either. Where the count is, and whether the processor may read it, is
  unknown, and a refused read can crash the board. So it is not used.

Therefore no SLM-OS boot is void for this counter. **This is a difference between the
sides**: on Linux three complete boots were replaced for it (2, 8 and 10), on SLM-OS such
an event would go unseen. The write-up states it.

**Claims.** A claim, for or against SLM-OS, is made only if it holds both with the void
Linux boots left out (1, 3, 4, 5, 12) and with them counted (1, 2, 3, 4, 5, 8, 10, 12;
boot 6 did not finish). Where the two sets disagree the result is "not claimed". Both
sets are published. If the control boot leads to four more Linux boots, the same holds
for the new set and its void boots.

**One figure the limit does not resolve.** Ollama's first token with Llama at 512 tokens
moves more from boot to boot than the 1.5 % limit: 208.3 to 228.9 ms over the eight
complete boots here (median of the five counted ones 214.9), 208.7 to 212.8 ms in the
published five. Wherever this figure is quoted, its range between boots stands beside it.

## Not touched meanwhile

During a boot's measured windows nobody else sends commands to the board and this
session makes no labctl call. Power readings are fetched after the boot's last window.
