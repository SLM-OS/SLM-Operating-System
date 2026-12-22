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
- `slm unload 0` took 57 s for Qwen on that boot. Not looked into.
- 11:06 A cold power-on meant for SD Linux missed the F11 menu (the key presses
  were not sent) and booted `SLMOS.efi`. Powered off, nothing measured.
- 11:07 Before any counted run, `METHOD.md` changed: a fixed run order on every
  boot instead of alternating orders, and the GPU temperature around every
  request.
