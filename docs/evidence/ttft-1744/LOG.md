# Log of the #1744 profile (deviations from METHOD.md, and what happened)

Times are UTC.

- 2026-12-23 12:3x: before-check of jetson-nano-2 (`boards/nano2-check-before.txt`)
  equals the last fingerprint of #1488. The board was found off; its power mode
  on SD Linux was 25W.
- 12:38-12:41: MAXN_SUPER and `jetson_clocks` set on SD Linux for the builds and
  the llama.cpp runs. llama.cpp and Ollama installed with
  `tools/install_linux.sh`. They stay for the final benchmark.
- 13:14: first llama.cpp run. The two `-ub 512` servers did not start
  (`cudaMalloc failed: out of memory`, 774 MB free and 5.4 GB in the page cache
  after the installs); `-ub 64` ran. The script now empties the page cache first
  and stops if a server does not start. All four servers were run again, and only
  the second run is kept and used. First tokens of the discarded `-ub 64` run
  without CUPTI: 366 ms at 512 tokens, 1485 ms at 2048.
- 13:17-13:20: second llama.cpp run complete; SD Linux put back to 25W, `jetson_clocks --restore`.
- The image is SLM-OS `f9b2a390a` (sha256 `4a86df16ac06438d`), not `7083c76e8` as
  METHOD.md says: the commit with METHOD.md itself (documents and tools only) was
  made while the kernel was building.
- 13:21: boot 1 (cold, 60 s off), `slmos>` after 39 s, no `[ERROR]` line, `kernel
  status` sha f9b2a390a. `clocks` 13:25: matched.
- 13:24: phase A1 of boot 1 ran without the serial capture (started one after the
  other), so its step logs are lost. Its first tokens are in
  `profile/slmos/runs-boot1-uncaptured.jsonl` and agree with the repeat, which is
  the one used.
- 13:3x: boot 1 finished: 79 profile blocks for 79 runs, clocks right before and
  after every phase.
- 13:34: boot 2 (cold, at least 55 s off, same image staged again), `slmos>` after
  39 s, no `[ERROR]` line. All phases ran in the planned order, 79 blocks for 79
  runs. The console captures of the two boots themselves are not kept here.
- 13:40: an `slm gpu opcheck 0` was run on boot 2 without a serial capture. It
  printed `0 failed`; its times went to the serial console and are lost. Nothing
  uses it.
- 13:43: `SESSION.efi`, its boot entry and BootNext removed.
  `boards/nano2-check-after.txt` equals the before-check (which also has the
  power mode appended: 25W then and now). The board was left powered off, as
  found. llama.cpp and Ollama (service disabled) stay on SD Linux.
- Reduction: the CUPTI files are stored gzipped. In llama.cpp the last layer's
  FFN runs on one row (or none, in a pass without logits), so its class totals
  hold 27 layers of FFN at full rows, where SLM-OS's hold 28. The tables keep
  that difference and give its size in their own section.
- METHOD.md takes the final norm out of the steps without logits by dividing by
  the number of steps; `gap_table.py` does it by count: 56 of 57 norms run in
  every step.
- A full `make test` was not run on this branch. `make runtime-test` (453 and 483
  passed) and `make test-ga10b-bringup` were, with the diagnostic edits.
