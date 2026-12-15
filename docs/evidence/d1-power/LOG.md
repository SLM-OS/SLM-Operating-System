# D1 power add-on: lab log

Times UTC. Lab host clock = labctl `server_time` (labctl's MCP server runs on the same host: `server_time` 02:58:29.544
against `date` 02:58:29.777 in the next call).

## Before the counted runs (2026-12-15)

- 02:50-03:20 Pilots on jetson-nano-1, not counted: SLM-OS main 2f211680 and D1's commit 602a5e55, both booted by a warm
  reset from SD Linux (the session slot's normal path). Both decoded slower than D1 and slowed as the board warmed.
  `warm-reset/`.
- 03:19 SD Linux on the same board, MAXN_SUPER with `jetson_clocks`: llama-server 45.25-45.28 tok/s over 11 runs, D1's
  figure (45.26); the SoC's over-current event counters stayed 0.
- 03:23 Cold power-on of the 602a5e55 image (BootNext set by hand, owner exception, #1539): 53.87-53.89 tok/s over 15
  runs while the GPU warmed from 53.6 to 66.7 C, D1's figure (53.92). So the slowdown follows the warm reset. Filed as
  #1541. All counted SLM-OS runs therefore follow a cold power-on.
- METHOD.md was changed at this point, before the first counted window: image 602a5e55 instead of main 2f211680, cold
  boots only, and SD Linux first in each cycle.

## Counted runs

- 03:27:01 Cycle 1 starts with an SD Linux cold boot. Every power action and boot is in `raw/calls.jsonl`
  (from the session's own log) and every BootNext set in `raw/cold-boots.log`.
- pi-5-2 runs overlap jetson-nano-1's Linux windows. The boards have separate outlets and labctl's poller is separate from its
  tool calls.
- 03:46 pi-5-2 cycle 1: the SmolLM2 upload timed out (#1425), so the idle-pre window that followed had no model loaded. Marked `void` in windows.jsonl and retried.
- 03:39 on: with both boards watched, labctl splits the HS300's query budget and each outlet gets about 1.5 readings/s
  instead of 3 (`rate_hz` 2.9 alone, 1.55 together). Windows taken while both were watched hold about half the readings;
  `windows.csv` has the count for each. Accepted: the windows are steady states and the coverage rule still holds.
- 04:12-04:22 pi-5-2 cycle 3: the SmolLM2 upload fell to 0.01 MB/s (#1425) and was stopped; no decode window in cycle 3. Its boot and idle windows were complete before the upload and count.
- 04:24-04:32 pi-5-2 cycle 4: the upload stalled at 88 % (#1425); no decode window. Boot and idle count.
- 04:37-04:42 pi-5-2 cycle 5: the upload collapsed again (#1425); no decode window. Boot and idle count.
- 04:42:29 jetson-nano-1 cycle 3 SD Linux boot: the board was off 42-44 s (to the power_off result and to its claim stamp), under METHOD.md's 45 s. It had been switched off while
  SLM-OS ran (no OS poweroff, so the #1329 rule was not involved) and it booted normally. Kept, with this note.
- 04:45 pi-5-2, Pi OS cycle 1: an ssh check of mine ran inside the idle window, which breaks METHOD.md's "nothing talks to
  the board". That window is marked `void`; a sixth Pi OS boot replaces it. The boot itself counts.
- 05:40 pi-5-2 SLM-OS cycle 6 (an extra boot for the decode window): upload collapsed again at 3 %. From cycle 7 the upload is paced to 0.45 MB/s (`tools/xload_paced.py`). Cycle 6 boot and idle are complete and count.
- 05:52:23 jetson-nano-1 cycle 5 SD Linux boot: off only 37-39 s, again under METHOD.md's 45 s and again from a running SLM-OS,
  not an OS poweroff. Booted normally. Kept, with this note. `raw/boots.jsonl` has the off time of every boot (`off_s`).
- 05:53 cycle 5: the Linux script was started with the wrong "next boot" argument, stopped during its settling time before
  any window, and restarted.
- 05:45-05:53 pi-5-2 SLM-OS cycle 7 (extra boot): the paced upload collapsed at 45 % as well.
- 05:54 on: extra pi-5-2 SLM-OS boots (cycle 8 up, `tools/pi_smol.sh`) upload the model straight after boot and take only the SmolLM2 decode windows.
- 06:26:39 Last jetson-nano-1 window (cycle 5 SLM-OS) complete.
- 06:27:43 jetson-nano-1 powered on to SD Linux after 49 s off; BootNext unset, BootOrder as found. The session entry and
  image were removed with `jetson-uefi-deploy.sh --session-clear`; `--check` output is identical to the one taken before
  the work (`boards/`). nvpmodel 25W, ollama active. This boot is not counted.
- Readings per second in the counted windows: see `windows.csv` (samples / seconds); below METHOD.md's "about 3" whenever
  both boards were watched (03:39 above).

## Review round 1 (after the runs; no new measurement)

- **Power drifts up within the Jetson decode windows**: +2.1 % from the first to the last third on SLM-OS, +1.0 % on Linux
  MAXN, +0.7 % on Linux 25W (`summary.txt`). Request 1 was too short a warm-up for the power to flatten. `analyze.py` now
  also requires a Jetson decode difference to hold in each third of the window. This is stricter than METHOD.md's rule and was
  added after the results were known; it withdraws one claim, that SLM-OS's idle-subtracted energy per token is 2 % lower
  than Linux's in 25W mode, and changes no other.
- **pi-5-2 SLM-OS decode window, a deviation from METHOD.md**: one request per boot (214 s), because SLM-OS needs 41 s of
  prompt processing and 173 s of decoding for it, so no request was discarded first, and `power_run.py` recorded only the decode
  part as the window. The Linux windows hold whole requests. `analyze.py` now takes the whole request for SLM-OS too: 3.120 J/token instead of
  2.528. The idle windows around it are 75 s, shorter than the request.
- **pi-5-2 Pi OS, 4 threads: thermal throttling.** 77 C and `throttled=0xe0000` after every 4-thread load. Decoding holds about
  83 tok/s and falls to 78-79 tok/s in the last requests of every window (per request in `summary.txt`). The row mixes both
  states.
- Boot windows start at the `power_on` stamp; the outlet's first non-zero reading follows 2-7 s later. Joules are
  unaffected; the windows' seconds and mean watts include that time.
- SLM-OS's power varies more between boots (sd 0.11 W idle, 0.21 W decoding) than Linux's (0.01-0.04 W). Not investigated.
- The order within a cycle was fixed: Linux 25W, Linux MAXN, then SLM-OS.
- The HS300's absolute accuracy was not checked against a reference.
- The SLM-OS CPU clock on the Pi 5 was not recorded; no Pi row is claimed as matched.
