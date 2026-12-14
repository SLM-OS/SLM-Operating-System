# sched-1 S3 round 4: the `bench context` path, instruction by instruction (#1241, #1147, epic #1365)

Round 3's ledger row said the only change on the `bench context` path was one release store. The QEMU icount means (468 to 470 against 480) seemed to show about 10 more instructions. These files settle it.

## Method

`tools/qtrace.py` boots a production QEMU_VIRT image (`make kernel`, or `make kernel WORK_STEALING=ON` for the `-ws` files) with `-icount shift=0` and a gdbstub, sends `bench context`, and runs `tools/gdbswitch.py` in gdb. That script stops at the bench task's `bl yield` after a timestamp and single-steps (no interrupts or timer while stepping) until the partner task reaches `bl slm_get_time_ns`: one complete switch. It records every PC, 5 samples per image. `tools/symtrace.py` maps the PCs to `function+offset` and the instruction (`*.sym.txt`). Images: fbbd0ebf (base), 731bf2ce (round 3) and 6f513042 (round 4). The round-4 images were built from local commit c81b2148, which was rewritten before the push as 6f513042 to drop a build directory committed by mistake; `git diff c81b2148 6f513042` lists only `build-r4mov/` files (both commits are kept in the builder's scratch worktrees).

## Results

| Image | Instructions per switch, QEMU_VIRT | With WORK_STEALING=ON |
|---|---|---|
| fbbd0ebf | 444 (5 of 5 samples) | 661 |
| 731bf2ce (round 3) | 446 | 663 (one sample 1358: a timer interrupt inside it) |
| 6f513042 (round 4) | 446 | 663 (one sample 1358, the same) |

- Round 3 against the base (`trace-switch-qemu.base-vs-r3.diff.txt`): the only new instructions are `add x1, x0, #N` and `stlrb wzr, [x1]` in `add_to_cpu_queue_locked`, the release store of `in_transit = 0`.
- Round 4 against the base (`trace-switch-qemu*.base-vs-r4.diff.txt`): `ldrb w0, [x0, #905]` and `cbnz w0` (the test of `in_transit`, which is 0 for the task `schedule()` re-queues); the rest of the diff is register renaming (`x0` → `x20`) in the same function. No store.
- In the `-ws` traces `sched_try_steal` does not run (`schedule()` steals only from an empty queue); the extra 217 instructions against the plain build are mostly `steal_pdwin_set` and `steal_pdwin_clear`, the same in all three images. Each `*.sym.txt` holds the first sample of its image.
- The icount means of `bench context` are means of samples that QEMU's 62.5 MHz counter quantizes to 16 ns: every sample reads 464 or 480 ns. A mean of 468 to 480 therefore reflects how often a switch crosses a tick, not the instruction count.

## Static listings

`objdump-ctxpath-{qemu,pi}-{base-fbbd0ebf,r3-731bf2ce,r4-6f513042}.txt` hold the same 11 functions in the same order in every file (regenerated in round 5; the round-4 files had different function sets on the two sides, so their diffs counted listing differences): `yield`, `schedule`, `pick_next_task`, `pick_ready_locked`, `add_to_cpu_queue_locked`, `switch_to`, `ctx_task`, `cpu_logical_id`, `task_current`, `task_set_current`, `sched_trace_record_switch`, from the production images (QEMU_VIRT and RASPI5) of fbbd0ebf, 731bf2ce and 1594e5d2 (production source = 6f513042). The `*.base-vs-r3.diff.txt` and `*.base-vs-r4.diff.txt` files compare them with addresses, `<symbol+offset>` and `#0x` immediates masked. Instruction counts, base / round 3 / round 4, and the number of differing lines against base (round 3, round 4):

| Function | QEMU_VIRT | RASPI5 |
|---|---|---|
| yield | 1 / 1 / 1 (0, 0) | 1 / 1 / 1 (0, 0) |
| schedule | 246 / 246 / 246 (0, 0) | 901 / 906 / 906 (127, 127) |
| pick_next_task | 25 / 25 / 25 (0, 0) | 25 / 25 / 25 (0, 0) |
| pick_ready_locked | 37 / 37 / 37 (0, 0) | 37 / 37 / 37 (0, 0) |
| add_to_cpu_queue_locked | 65 / 67 / 71 (4, 18) | 52 / 54 / 65 (34, 51) |
| switch_to | 66 / 66 / 66 (0, 0) | 66 / 66 / 66 (0, 0) |
| ctx_task | 80 / 80 / 80 (0, 0) | 80 / 80 / 80 (0, 0) |
| cpu_logical_id | 19 / 19 / 19 (0, 0) | 17 / 17 / 17 (0, 0) |
| task_current | 18 / 18 / 18 (0, 0) | 18 / 18 / 18 (0, 0) |
| task_set_current | 15 / 15 / 15 (0, 0) | 15 / 15 / 15 (0, 0) |
| sched_trace_record_switch | 52 / 52 / 52 (0, 0) | 52 / 52 / 52 (0, 0) |

`add_to_cpu_queue_locked` grows by the out-of-line store block, which the path does not run. On RASPI5 `sched_try_steal` is inlined into `schedule()`; every differing hunk of `schedule()` lies in that inlined code or its lock inlines (`objdump-pi-schedule-hunks-r3.txt`, from `sched.c` recompiled with the image's flags plus `-g`, `tools/cc_g.sh`; its mnemonics match the image). Round 3 → round 4 `schedule()` and `pick_next_task` differ only in string addresses.

## Round-4 hardware (`hw/`)

The sched-1 gauntlet orchestrator captured these on 2026-12-14 through labctl, on pi-5-1 and jetson-nano-2 (UEFI-direct). The images were built from a clean checkout of 1594e5d2; the base images are fbbd0ebf (`hw/PROVENANCE.txt`).

| File | What |
|---|---|
| `hw/pi-ledger-raw.txt`, `hw/jet-ledger-raw.txt` | Raw serial output of every `kernel status`, `bench context` and `bench ipc same 1000` run. 8 boots per board, alternating S3 and base, 3 runs per verb per boot. The Jetson file holds raw console bytes (`grep -a`). |
| `hw/ctmap.tsv` | Maps each `capture_timeout` tag to its boot. |
| `hw/quick.tsv` | Run values per boot, with the sha `kernel status` reported. |
| `hw/NOTES.txt` | The orchestrator's summary, including the FM, FK and FN test-kernel results on both boards (all pass). |
| `hw/PROVENANCE.txt` | Image builds and hashes. |

Statistic: the mean of the 4 boot means per side, with Welch t on the boot means (n = 4 + 4). The figures are in the S3 row of `docs/perf/context-switch.md`.

`jetson-ipc-r3-vs-r4-note.md` compares the Jetson images of round 3 and round 4 on the `bench ipc same` path. Its code-layout explanation of the 10 ns difference is a hypothesis, not a finding. `qemu-icount-ipc-*.txt` hold the QEMU icount runs it cites.
