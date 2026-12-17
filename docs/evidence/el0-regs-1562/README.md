# #1562 board runs (2026-12-16)

`bench context 1 1000` before and after `switch_to` saves `SP_EL0` and
`TPIDR_EL0`, plus the EL0 tests on the boards. The files are transcripts
of the labctl captures, written by the session that ran the boards. They are
not raw console logs.

| File | Board | Build |
|---|---|---|
| `jetson-nano-2-before.md` | jetson-nano-2 | c441bb0e (head of PR #1577; kernel and runtime code identical to main 2879f7dd) |
| `jetson-nano-2-after.md` | jetson-nano-2 | 778302ba (PR #1586) |
| `pi-5-2-before.md` | pi-5-2 | main 2879f7dd |
| `pi-5-2-after.md` | pi-5-2 | 778302ba (PR #1586) |

3 cold boots x 3 runs per side. Each side was measured in its own session,
so before and after are not interleaved.

The ledger row that uses them: `docs/perf/context-switch.md`.
