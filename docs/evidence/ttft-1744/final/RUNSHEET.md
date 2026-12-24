# Run sheet of the SLM-OS side

What decides a figure is in [`METHOD.md`](METHOD.md); this file lists the steps, so
that only the image is missing. `IP` is the board's address, `RAW` a directory outside
the repository, copied into `slmos/raw/` (or `control/raw/`) after the last boot.

## Once, before the first boot

1. `main` with #1823 and #1824 is checked out, committed and clean. Build:
   `make kernel PLATFORM=JETSON_ORIN_NANO NET_SSHD=ON AI_WEIGHTS=real EVICTION_MODELS=ON KERNEL_BUILD_DIR=build/kernel-jetson-nano-2`
2. Copy the image away from the build directory; write its commit and sha256 into
   `LOG.md` and commit that.
3. An uncounted boot checks that the image starts, that both models load from
   `/boot/models` and that `slm outcheck` passes.

## Each SLM-OS boot (1, 2, control, 3, 4, 5)

1. The lab host's gateway answers in under 40 ms on average for a minute.
2. SD Linux up; `scripts/jetson-uefi-deploy.sh --session --no-reboot IP <image>`; wait
   until the board is down; `power_off`; at least 45 s; `power_on`.
3. `power_watch` for 60 minutes. No other labctl call until step 5.
4. `HOLD_1488=<dir> tools/run_final.py slmos IP <boot> RAW <sha>`. After each model's
   energy windows it prints `HOLD <file>` and waits up to 25 minutes.
5. At a HOLD: `power_samples` over the three windows (`include_samples`, pieces of at
   most 10 minutes), `tools/collect.py`, `gpu-speed-1488/tools/coverage.py RAW` and
   `tools/run_final.py overhead <boot> RAW`. Write `go` into the file, or the names of
   the void windows (`idle-pre`, `decode`, `idle-post`) to repeat them.
6. The log must show every clock check as `ok` and both `outcheck` results as `PASS`.
7. `power_off`.

## The control boot, between SLM-OS boots 2 and 3

As the Linux boots: SD Linux from the F11 menu after a cold power-on, `power_watch`,
`tools/run_final.py linux IP 1 RAW-CONTROL` (boot 1: llama.cpp first), readings,
repeats with `again`, `nvpmodel -m 1`, clean shutdown. Then `baseline_tables.py` and
`tools/final_tables.py control`. Exit 0: go on. Otherwise four more Linux boots follow
in the same session (`METHOD.md`).

## Afterwards

`baseline_tables.py slmos/raw`, then `tools/final_tables.py result` twice: on `linux/`,
and on a copy of it without `void-boots.txt`, so that the void boots count. Only what
both runs claim is claimed (`METHOD.md`, addition of 08:00). Scrub, commit.
