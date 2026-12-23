# Log and deviations (#1488, #1541)

Times are UTC, 2026-12-22.

- 10:19 jetson-nano-2 claimed, board as its last fingerprint says
  (`boards/nano2-check-before.txt`). This board, not D1's jetson-nano-1.
- 10:19-10:55 SD Linux: Ollama 0.40.21 installed (not enabled at boot),
  llama.cpp `1579b025` built with CUDA 12.6 in `/root/d1`. Power mode was 25W.
- Images. Baseline: `main` `50548717`, sha256 `331b8767d4b73f13...`.
  Diagnostic: `2890aaf4`, sha256 `8175e507c71317b3...`. The diagnostic image
  reports itself as `2890aaf4-dirty`: this evidence folder was untracked in the
  worktree when it was built; no tracked file was changed.
- SLM-OS boots use the session slot. `SLMOS.efi` is not replaced.
- 10:55 llama.cpp profile, one Linux boot (`profile/llamacpp/`). Two runs
  without the CUPTI library were slow and are kept:
  `llama-p1-ub512-off` 40.94 tok/s (its instrumented twin 64.86) and
  `qwen-L2048-ub512-off` 36.70 (twin 41.17). Not explained. Overcurrent and
  throttle counters read 0 afterwards, and eight more Llama p1 runs gave
  68.22-68.92 tok/s.
- 10:59 SLM-OS profile, one cold boot of the diagnostic image
  (`profile/slmos/`). No unlisted `[ERROR]` line.
- 11:00 `clocks debug`, the new BPMP debug-tree reader, failed: rc -4 (timeout)
  on the first path, -2 on the rest. From then on `thermal` and `clocks`
  printed wrong values on that boot, because BPMP's late reply was taken as the
  answer to the next request. All of the SLM-OS profile runs came after this.
- `profile/slmos/unprofiled-llama.txt` is misnamed. `slm gpu opts` persists
  across launches, so its runs still had the profile on, except the last one,
  which follows `slm gpu opts wfi lean`. Unprofiled Llama figures: that run and
  the first in `unprofiled-lean.txt`.
- `slm unload 0` took 57 s for Qwen on that boot, and again on baseline cycle
  1, where Llama's had not returned after 120 s and ended the script after its
  last measurement (#1682). From cycle 2 on the script leaves out the last
  model's unload: the board is powered off next. Cycle 1 therefore has no "end"
  entry in `state-slmos-1.txt`.
- 11:06 A cold power-on meant for SD Linux missed the F11 menu (the key presses
  were not sent) and booted `SLMOS.efi`. Powered off, nothing measured.
- 11:07 Before any counted run, `METHOD.md` changed: a fixed run order on every
  boot instead of alternating orders, and the GPU temperature around every
  request.
- 11:11 Cycle 1 starts. The board's clock is set over the network about 30 s
  after boot, so from cycle 2 on the Linux script starts after it is in sync.
- 11:33 and 11:43 `make test` on `5f885ead` stopped at its 240 s limit twice,
  at different tests and with no failed test; other sessions had the 8-core
  host at a load of 20-25. With `TEST_TIMEOUT=900` and nothing else changed it
  passed (rc 0).
- 12:33 Cycle 2: the BPMP readings for #1541
  (`warm-reset/linux-cold-bpmp-c2.txt`) were started too early and put a GPU
  load into the last idle window (Ollama, Llama). That window is void
  (`baseline/raw/void.txt`). The decode window had ended.
- 12:45 Cycle 2, SLM-OS: the idle window before the Llama energy run has 67 %
  coverage (gaps in the plug readings). Left out and not redone, because it
  was found after the boot; the idle window after the run is complete, and the
  decode window is unaffected.
- 13:43 Cycle 4, Linux: the plug was read about 3 times a second instead of
  about 2, so the first power queries held more than 2000 readings and came
  back averaged. They were asked again in shorter pieces; no reading is lost.
- 15:18 Cycle 5 ends. Board restored (`boards/nano2-check-after-baseline.txt`),
  powered off and released at 15:21.
- 15:21 `make test` with `main` merged in (`3563c53c`) passes within its normal
  time limit (rc 0).
- 15:22-15:49 #1541: three warm resets and one cold boot of the diagnostic
  image. No slowdown (`warm-reset/README.md`), so the comparison stopped there
  and the rate re-request was not run. Planned were several boots of each arm;
  the cold arm has one, next to the baseline's five. `clocks debug` answered
  every read on these boots, which is the first hardware run of the late-reply
  fix; no reply was late, so the fix's own path was not exercised. Board
  restored (`boards/nano2-check-after-1541.txt`), powered off and released.
- 15:51 A build of the next commit overwrote the diagnostic image `ee8b008d`.
  It was rebuilt from a clean checkout of the same commit for the last boot.
- 15:55-16:10 #1541, two more warm resets: December's source from 25W, and the
  diagnostic image after SD Linux at MAXN_SUPER with `jetson_clocks` and a
  llama.cpp run. Both hold the cold rate, so neither was repeated. 25W
  restored, session slot cleared (`boards/nano2-check-after-1541b.txt`),
  powered off and released.
- The BPMP late-reply defect was already filed as #1691, found by a review with
  a host model.

## Final measurement, 2026-12-23

- 03:24 jetson-nano-2 claimed, board as its last fingerprint says
  (`boards/nano2-check-before-after.txt`). SLM-OS image `2f58a9ae`, sha256
  `53b0797a6a851151...`; `main` at `87cbb3ea` has the same files outside
  `docs/`.
- 03:27-04:02 Linux control boot 1. All 4 energy figures and 7 of 24 speed
  figures (unrounded) are outside the baseline's range (`after/tables.md`). The
  five baseline boots stay the comparison.
- The plug's readings stop for a few seconds at times. Three windows were under
  90 % coverage, so void, and repeated on the same boot. Both attempts are in
  the raw files:

  | Boot | Window | Coverage | Gaps over 2 s | Repeat |
  |---|---|---|---|---|
  | Linux control 1 | Ollama, Llama, decode | 86.4 % | 03:57:15 2.1 s, 03:57:55 2.9 s, 03:58:01 2.3 s, 03:58:18 2.1 s | 91.4 %, same J/token (0.3805) |
  | SLM-OS 1 | Qwen, idle after | 84.2 % | 04:09:56 3.1 s, 04:10:10 4.4 s, 04:10:18 2.0 s | 100 % |
  | SLM-OS 2 | Llama, idle before | 89.8 % | 04:30:47 6.1 s | 100 % |

  The repeat of the last one was taken after the decode run, not before it.
- The same calculation on the baseline: 89 of 90 windows reach 90 %. The one
  below is cycle 2's idle window, already left out.
- 04:05-05:24 Five cold SLM-OS boots, all counted. Before boots 2 to 5 SD Linux
  ran for about a minute, only to stage the image, not half an hour under load
  as in the baseline. No `[ERROR]` line on any boot.
- 05:24-05:28 Default clock mode at the end of boot 5. One uncounted request per
  model came first (`run` 0 in `after/raw/slmos-auto.jsonl`).
- 05:30-06:03 Linux control boot 2. The rule for four more Linux boots was not
  met. The power watch was stopped at 06:03:49.
- 06:04 Board restored (`boards/nano2-check-after-final.txt`, identical to the
  check before), 25W, powered off and released.
- The board's Ethernet MAC address is replaced by `xx:xx:xx:xx:xx:xx` in every
  boot log of this directory's baseline, final, profile and warm-reset runs.
  Nothing else in the raw files is changed.
- After the measurement the limit for first-token claims was raised from the
  method's 0.5 % to 1.5 %: the control boots moved by up to 1.24 % on Ollama's
  first token. Decode moved by at most 0.13 %, so its limit stays 0.5 %.
- In the energy windows Ollama reuses part of the prompt from its cache from the
  second request on (its own prompt time falls from about 51 to 25 ms on Qwen and
  36 to 17 ms on Llama), about 0.5 % of a request's time in its favour. The speed
  requests are not affected: each followed an unload.
- 06:12 The llama.cpp build and Ollama were removed from the board's SD Linux
  after the last Linux boot.
