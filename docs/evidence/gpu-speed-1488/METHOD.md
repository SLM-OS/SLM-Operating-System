# GPU inference speed on the Jetson (#1488, #1541): method

Written on 2026-12-22 (UTC), before any counted run. Deviations are in
`LOG.md`, dated, with the reason.

## Board and software

- jetson-nano-2 only (D1 and #1543 used jetson-nano-1, so their figures are not
  mixed with these).
- SLM-OS: `main` `50548717`, `NET_SSHD=ON AI_WEIGHTS=real EVICTION_MODELS=ON`,
  unmodified. The profile and #1541 boots use images of this branch, named in
  `LOG.md`; no baseline figure comes from them.
- SD Linux: JetPack 6.2.1 (L4T R36.4.7), llama.cpp `1579b025` built with CUDA
  12.6 for sm_87, Ollama 0.40.21 with its JetPack 6 build. The same GGUF files
  as D1: Qwen2.5-1.5B `6a1a2eb6...`, Llama-3.2-1B `6f85a640...`.
- Clocks: GPC 1020 MHz, EMC 3199 MHz, CPU 1728 MHz on both sides. Linux in
  MAXN_SUPER with `jetson_clocks`. The power mode survives power cycles, so it
  is read at every Linux boot before it is set. Clocks and temperatures are
  recorded on every boot.

## Baseline: five cycles

One cycle is two cold power-on boots, each after at least 45 s with the outlet
off:

1. SD Linux: for each model, llama-server and Ollama.
2. SLM-OS from the session slot (`scripts/jetson-uefi-deploy.sh --session
   --no-reboot`), both models.

The run order is the same on all five boots of a side, so that drift within a
boot is not mixed with differences between boots: Qwen then Llama; on Linux
llama-server then Ollama for each model; p1, L512, L2048, then the energy
window. Every request is logged in order with the GPU temperature before and
after it.

Per model and runtime:

- **Speed.** Greedy, context 4096, 256 output tokens, six requests each for the
  64-token prompt p1, L512 and L2048 of `scripts/bench/prompts` (`llama32/` for
  Llama; the `.nobos` files on Linux, which adds the BOS token itself). The first
  request of each series is discarded (D1's rule), so n = 5 per boot. Time to
  first token is SLM-OS's own timestamp and, on Linux, the client's wall time.
  Decode is the rate after the first token. SLM-OS and Ollama stop at end of
  sequence, llama-server does not, so the token counts are given.
- **Energy.** Wall power at the plug, as in #1543: p1 with 256 tokens back to
  back for at least 60 s, the first request discarded, with a 60 s idle window
  before and after, model loaded, 20 s of settling before each window. Energy
  per token is window energy over generated tokens. A window with coverage
  below 90 % (gaps over 2 s count as lost) is discarded, redone and logged.
- **Output.** `slm outcheck` once per model on each SLM-OS boot.

A boot's figure is the median of its warm runs. The tables give the median over
the five boots with [min-max]. A difference between two runtimes is claimed only
if the per-boot values do not overlap.

## Final measurement (2026-12-23), after the speed changes

Written before its SLM-OS boots, after its first Linux control boot. As the
baseline, on the same board, except:

- SLM-OS image `2f58a9ae` (sha256 `53b0797a...`). It has the clock governor
  (#39), so `clocks fixed` comes first on every boot, and `clocks` is read
  before and after every series and energy run. A series without the matched
  read-back (CPU 1728, GPU 1020, EMC 3199 MHz, 0 changes) is void and reported.
- Five cold SLM-OS boots, with a Linux control boot before and one after. The
  five Linux boots of the baseline are the comparison. No figure is corrected.
- SD Linux is booted before SLM-OS boots 2 to 5 only to stage the image, so
  those start without the baseline's half hour of load before them.
- Coverage of every energy window comes from `power-1543/tools/analyze.py`
  (`tools/coverage.py`), for the baseline too. A window under 90 % is void and
  repeated on the same boot, whatever its value; both stay in the raw files.
- No energy difference to llama.cpp or Ollama below 1 % is claimed, and no
  speed difference below 0.5 %.
- If an SLM-OS energy figure is within 1 % of a Linux one, or the second
  control boot differs from the first by more than 0.5 % on any energy figure,
  four more Linux boots follow in the same session.
- At the end of the last boot, in the default clock mode: p1 and L512 on both
  models, each request after 10 s idle, three each. Reported separately.

## Profile

- SLM-OS: `slm gpu opts wfi lean profile` before `slm launch`, then
  `slm gpu profile`. It drains the GPU and writes a timestamp after every
  launch, so launches that otherwise overlap run one after the other; the
  step's total under the profile is compared with the unprofiled one. The
  profile needs the diagnostic image; its unprofiled decode and prefill times
  are compared with the baseline image's, and a difference beyond the
  run-to-run spread is stated beside the table.
- llama.cpp: CUPTI kernel records from an injected library
  (`tools/cupti_kernels.c`), no change to llama.cpp. The speed with and without
  it is reported.
- Work: one decode step at short context and one near position 2048; one
  64-row prefill step at position 0 and the last one of L2048. llama.cpp runs
  with a 64-token micro-batch for the like-for-like step and with its default
  of 512.

## #1541

One image, cold power-on boots against warm resets from SD Linux, several each,
alternating. One variable is changed at a time. A cause is claimed only if
setting it slows a cold boot or clearing it speeds up a warm one.

The measured GPC rate and the GPU rail's ADC come from BPMP's debug tree. On
SLM-OS only the diagnostic image can read it, so those readings are taken on
separate boots, never on a baseline boot; on Linux they are read outside the
timed runs. The debug tree is only read. Interventions are limited to clock
rates in the stock table and to clock and power-domain sequences the kernel
already uses: no rail voltage, ADC, NAFLL or regulator node is written.
