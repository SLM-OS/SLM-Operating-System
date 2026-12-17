# #1558 board runs (2026-12-16)

`bench context 1 1000` and `bench idle-wakes 5000` with the idle loop's
run-queue test (`idle_may_wait()`). The files are transcripts of the labctl
captures, written by the session that ran the boards. They are not raw
console logs.

| File | Board | Build |
|---|---|---|
| `../el0-regs-1562/jetson-nano-2-before.md` | jetson-nano-2 | c441bb0e (head of PR #1577; same tree as main 2879f7dd) |
| `jetson-nano-2-after.md` | jetson-nano-2 | cee2d888 (PR #1591) |
| `../el0-regs-1562/pi-5-2-before.md` | pi-5-2 | main 2879f7dd |
| `pi-5-2-after.md` | pi-5-2 | cee2d888 (PR #1591) |

3 cold boots x 3 runs per side. The "before" files are the ones recorded for
#1562. Each side was measured in its own session, so before and after are not
interleaved. The Jetson's CPU frequency (NDIV) was not read in the "after"
session; it was 135 on all CPUs in the "before" session. Neither build
contains #1562. `bench idle-wakes` has no "before" run.

The ledger row that uses them: `docs/perf/context-switch.md`.
