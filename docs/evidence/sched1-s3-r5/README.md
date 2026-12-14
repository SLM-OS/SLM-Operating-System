# sched-1 S3 round 5: the `in_transit` clear, conditional against unconditional (#1241, epic #1365)

Round 4 made `add_to_cpu_queue_locked` store `in_transit = 0` only when the flag was set, to take a store-release off the `bench context` path. Round 4's hardware then showed Jetson `bench ipc same` about 10 ns above round 3, across two sessions. This A/B measures the change alone, in one session.

- (a) 1594e5d2: conditional clear (round 4 production).
- (b) cd00dfea (branch `sched/S3-r5-uncond-clear`): 1594e5d2 with the unconditional release store restored; one source change.

The sched-1 gauntlet orchestrator captured these on 2026-12-14 (about 11:40 to 12:02Z) through labctl, on jetson-nano-2, UEFI-direct. There were 8 boots in the order a b a b a b a b. Each boot ran `kernel status` (sha checked), `bench context` x3 and `bench ipc same 1000` x3.

| | (a) conditional | (b) unconditional | b − a | Welch t (boot means, n = 4 + 4) | boot spread a / b |
|---|---|---|---|---|---|
| `bench context` | 161.42 ns | 162.08 ns | +0.67 ns | 1.89 | 1.33 / 0.67 |
| `bench ipc same 1000` | 682.83 ns | 675.67 ns | −7.17 ns | −13.4 | 1.67 / 1.67 |

The rule was set by the round-4 critic: keep whichever is faster on `bench ipc same`, unless `bench context` differs by more than its boot spread. (b) is 7.17 ns faster per round trip, and the `bench context` difference (0.67 ns) is inside (a)'s spread (1.33 ns). The final code therefore stores unconditionally (comment at `add_to_cpu_queue_locked`). This change accounts for most of the round-3 → round-4 Jetson rise. The code-layout explanation in `../sched1-s3-r4/jetson-ipc-r3-vs-r4-note.md` is superseded for that part.

| File | What |
|---|---|
| `jet-ab-raw.txt` | Raw serial of every run (console bytes: `grep -a`). |
| `quick.tsv` | Run values per boot, with the sha `kernel status` reported. |
| `ctmap.tsv` | `capture_timeout` tag to boot. |
| `NOTES.txt` | The orchestrator's summary. |
| `PROVENANCE.txt` | Image builds and hashes. |

The means and t values were recomputed from `quick.tsv`.
