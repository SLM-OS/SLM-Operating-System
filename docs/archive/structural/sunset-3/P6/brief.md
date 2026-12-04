# P6 builder brief: hardware validation against the benchmark (kexec sunset Phase 3, #1252)

Read `../common-rules.md` and `../step0-decisions.md` first; the
"Branch and build" and "no hardware" rules there do **not** apply to you.
Your rules are below. You are the only agent using the lab while you run.

## Images (Phase A, before any lab time)

Two source trees, each built **sequentially** (never two builds at once in
one tree), each build under `nice -n 10`, in the background if it may
exceed 10 minutes:

- **Integrated:** a worktree of `origin/kexec-sunset/phase-3` at the sha
  given in your prompt, at
  `/tmp/claude-1000/s/616464702231/scratchpad/integ` (`git worktree add
  --detach`).
- **Benchmark:** the existing worktree
  `/tmp/claude-1000/s/616464702231/scratchpad/bench` (detached at
  `2d6d4d0193b18db9e38deb6b1190cb0f30959ee2`; check with `git -C ... rev-parse HEAD`).

Build in each tree, copying each artifact out under a unique name to
`~/slmos-ref/derivatives/sunset-3/images/<integ|bench>/` right after its
build (later builds overwrite `build/`):

| Image | Command | Jetson file | Used in |
|---|---|---|---|
| production | `make kernel PLATFORM=JETSON_ORIN_NANO` | `build/kernel/slmos.bin` (and `.elf` for (f)) | (b), (c), (f) |
| test kernel | `make kernel-test PLATFORM=JETSON_ORIN_NANO` | the test kernel's `.bin` | (a), (d) |
| NET_SSHD | `make kernel PLATFORM=JETSON_ORIN_NANO NET_SSHD=ON` | `slmos.bin` | (c) networking |
| Pi 5 test kernel | `make kernel-test PLATFORM=RASPI5` | the Pi 5 test image | (e) |
| Pi 5 production | `make kernel PLATFORM=RASPI5` | `slmos.bin` | (e) boot_test |

Record in `docs/archive/structural/sunset-3/P6/images.md`: image, tree, git
sha (`git rev-parse HEAD` of the tree), command, file sha256 (full and
16-hex prefix) and build stamp (from the build output or, after boot,
`kernel status`). For each Jetson image also record the sha256 of every
SASS blob under `scripts/cuda/operator_library/` that the build used (P4
critic F5: comment edits to `.cu` files trigger a shader rebuild). Pi 5 images for labctl must sit inside its allowed read
path: copy them to the main checkout's `build/kernel/` under a unique name
(for example `sunset3-integ-test.img`). `list_images` shows the allowed
paths. Delete those copies at the end.

## Lab rules

- labctl MCP tools only for power, serial and SD cards; ssh/scp only for
  what the deploy skill does on Jetson SD Linux (`scripts/jetson-uefi-deploy.sh`,
  `scripts/jetson-uefi-loop.sh`, waiting for ssh, `findmnt`,
  `systemctl poweroff`). For the **benchmark** image, use the deploy
  skill as written on `main`
  (`git -C <repo> show origin/main:.claude/skills/deploy-and-test/SKILL.md`).
  For the **integrated** image, use the skill on the integration branch
  (`<integ>/.claude/skills/deploy-and-test/SKILL.md`). Note which skill
  each row used. Use the scripts from the same tree as the skill.
- Boards: jetson-nano-2 for (a), (b), (c), (f), (g); jetson-nano-1 for
  (d); pi-5-1 for (e). Claim each with `hold="session"` while you use it,
  and release it before moving to the next. Run one board at a time
  (labctl serializes calls).
- **Before and after on each board:** the board states were recorded at
  Step 1b (`docs/archive/structural/sunset-3.md`, "Board states", and
  `/tmp/claude-1000/s/616464702231/scratchpad/state/`). Restore each board
  to that state, and show the after `--check` (Jetson) or `sdwire_ls`
  (Pi 5) next to the before. jetson-nano-2: `SLMOS.efi`
  `e639471193f089e7`, BootOrder `0009,...`, off. jetson-nano-1:
  `SLMOS.efi` `2344cca7bd49a259`, loop not armed, off; **disarm the #1311
  hook** at the end and run `--session-clear`; remove any model you put on
  its ESP. pi-5-1: restore the original `kernel_2712.img` (the rename
  backup, `kernel_2712.img.prev` → `kernel_2712.img`); `kernel8.img` is
  not loaded (`kernel=kernel_2712.img`), so don't touch it. If
  `slmstore/` changes, record it and restore the listing (sizes,
  mtimes).
- At least 45 s off after any OS poweroff (#1329). Never `power_cycle`
  right after `systemctl poweroff`: use `power_off`, 45 s, `power_on`.
- No BL31/TF-A flashing (#976). Don't read `files.lfs` through labctl.
  Don't `sdwire_cat` any file over 1 MB.
- `boot_test`: at most 3 runs per call. Foreground waits: at most 10
  minutes each. Pass `capture_until="slmos>"` on every `serial_send` for an
  SLM-OS shell.
- Kill only processes you started. File, don't fix: anything broken
  outside the run goes in your final message under "Outside scope".
- The cron/notification mechanics are the orchestrator's: you just run
  the cells.

## Method sources (reuse their commands, patterns and expected lines)

- Phase 2 C3 checklist (capability re-check):
  `docs/archive/structural/parity-2/C3/checklist.md`.
- Phase 2 C4 (camera on nano-1) and C1 (suite):
  `docs/archive/structural/parity-2/C4/`, `.../C1/`.
- Phase 2b R3 (networking, 12/12 smoke, iperf3) and R4 (suite, interleaved
  arms, classify): `docs/archive/structural/parity-2/2b/R3/`, `.../R4/`.
- Entry run K4 (production rows after #1345) and K5 (nano-1 via the #1311
  loop): `docs/archive/structural/sunset-entry.md` on `origin/main`.
- `scripts/hw-suite/classify.sh`, the deploy skill's "Networking smoke
  test" section, and `scripts/tests/jetson-uefi-net-smoke.sh`.

Write your own checklist `docs/archive/structural/sunset-3/P6/checklist.md`
in Phase A, before any lab time: every row's command and expected
literal or regex, taken from those sources. Commit it to the integration
branch before the first boot (the critic checks that the checklist's
commit time precedes the captures). A wrong row gets a dated note, and the
original text stays.

## Cells ("benchmark" = the benchmark image's result on the same board, in this run)

- **(a) jetson-nano-2 suite:** 10 UEFI suite boots of the integrated test
  kernel plus 3 of the benchmark's, interleaved (for example I I B I I I B
  I I I B I I). Classify each with `classify.sh` against
  `scripts/hw-suite/known-failures-jetson.txt` from the integrated tree
  (the merged list); benchmark boots also against the same merged list,
  and report them separately. Pass: exit 0 on every integrated boot, with
  the named intermittents #1262 and #1284 counted as in Phase 2's C1
  (allowed, reported). `path=program` on every boot (the suite's launch
  path lines). On every integrated boot also record the line
  `boot-entry: boot source 2 (...), jetson build 1` (D5's running-boot
  assertion on a UEFI boot; P3 critic F1).
- **(b) jetson-nano-2 boot_test** of the integrated production image:
  20/20 to `slmos>` (seven calls of at most 3). For this cell the image
  must be the power-on default: use the replacing deploy (`SLMOS.efi` with
  `SLMOS.efi.prev` backup), then `--restore` at the end. Record
  boot-to-prompt seconds per run for the integrated image, and for at
  least 10 runs of the benchmark production image measured the same way.
  Pass: integrated median ≤ benchmark median + 2 s. Report both medians
  and every run.
- **(c) jetson-nano-2 production rows:** 2 production boots of each image.
  On each: MNIST (`3 40`); `nvgpu cold check` PASS; `gpu use sched on` +
  `sched policy ai_mlp` + `bench sched-policy`, with GPU dispatch ok > 0;
  `nvgpu oplib smoke` PASS; `slm launch` of Qwen2.5-1.5B Q4_K_M with
  `--gpu on` (backend GPU program), decode tok/s, where the integrated
  mean is within 2 % of the benchmark's mean measured the same day;
  `slm outcheck` with 16 tokens identical; the boot's RNG line
  (`efi_rng=32B`, no WARN); `usertest`, `mmaptest`, `userelf`; and
  `/boot/models` listing the Qwen model. Plus the networking smoke test,
  12/12, on the NET_SSHD image of each tree (at least one boot each), with
  usb0 and eth0 iperf3 (both directions) where the integrated value is
  within 10 % of the benchmark's.
- **(d) jetson-nano-1** through the #1311 loop (session image; nano-1's
  BootOrder is not changed): 3 camera boots of the integrated production
  image (CHIP_ID, capture, `csidiag`, Lua capture, MNIST demo, as in C4)
  and 3 UEFI suite boots of the integrated test kernel, classified against
  the merged list (#1273 as re-scoped: it may fail on nano-1 only together
  with the #1340 `pcie-c8 ... msi ... rc=-35` line). nano-1's ESP has no
  room for Qwen; follow K5 (SmolLM2-135M added with `--put`, removed at
  restore). No benchmark arm is required here, but report any failure
  that the entry run's K5 (same board, benchmark sha) did not show.
- **(e) pi-5-1:** 5 suite boots of the integrated Pi 5 test kernel and 2
  of the benchmark's, classified against `known-failures-pi5-1109.txt`;
  `boot_test` 10/10 to `slmos>` on the integrated Pi 5 production image;
  network up if the Pi 5 build brings an interface up at boot (say which,
  from the boot lines). Pass: no failure on an integrated boot that is not
  on the list and not seen on a benchmark boot.
- **(f) refusal, jetson-nano-2:** from SD Linux, kexec the **integrated
  production ELF** once, using the board's installed
  `/usr/local/bin/slmos-kexec` (D6.3; it suspends the GPU first, #9), with
  options that start no Linux GPU helpers. Capture serial from before the
  kexec for 120 s. Pass (D6.4): the line `unsupported entry: Jetson boots
  UEFI-direct only (boot source: direct load); halting` appears; no later
  init line follows (`PMM`, `GIC`, `smp`/`SMP`, `bpmp`/`BPMP`, `slmos>`);
  and afterwards the board answers neither ping nor a serial newline. Then
  `power_off`, at least 45 s, `power_on`: the board boots UEFI-direct to
  `slmos>` with its own default image (`kernel status` = the image in
  `SLMOS.efi`). Leave `/root` on the board as it was (put the ELF under a
  unique name, delete it after).
- **(g) benchmark re-baseline (for the docs):** on the integrated
  production image at the UEFI default clocks (no `cpu ndiv`, no clock
  pinning), re-measure the rows the orchestrator lists in your prompt
  (from `docs/benchmarks.md` and `docs/cross-platform-inference-bench.md`),
  with the method each doc states. Record the clocks each run actually ran
  at (`cpu`, `clocks`). Deliver a table: doc | row | command | value |
  clocks | capture file.

## Evidence

- Raw captures: `~/slmos-ref/derivatives/sunset-3/P6/<cell>/` (whole
  serial captures, classify output, iperf3 `-J` JSON, boot_test output
  dirs, `--check` outputs, deploy logs). Every capture file starts with
  the image name and sha it ran.
- Tables: `docs/archive/structural/sunset-3/P6/tables.md` on the
  integration branch (one table per cell, integrated vs benchmark, each
  value with its capture file), plus `images.md`, `checklist.md` and
  `board-states.md` (before / after).
- A failure on real data is reported as it is: don't re-run a cell to
  replace a bad result without reporting both. Stop a cell at its first
  data failure and report it. The orchestrator routes it to the component
  that caused it.

## Final message

Per cell: pass/fail, with the numbers; every image sha; board states
before and after; every deviation from this brief; and outside-scope
findings.
