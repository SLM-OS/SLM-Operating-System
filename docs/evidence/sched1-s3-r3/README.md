# sched-1 S3 round 3: hardware captures (#1241, #1147, epic #1365)

The sched-1 gauntlet orchestrator captured these on 2026-12-14, through labctl, on pi-5-1 and on jetson-nano-2 (UEFI-direct). The S3 images were built at 1db0da4e. Its scheduler, task and IPC code is the same as the branch head's: later commits change only tests and add one test-only helper.

| File | What |
|---|---|
| `pi-ledger-raw.txt`, `jet-ledger-raw.txt` | Raw serial output of every `bench context` and `bench ipc same 1000` run. Each board had 4 interleaved boots (S3 and base fbbd0ebf), 3 runs per verb per boot. Each run is headed by its `capture_timeout` tag. |
| `ctmap.tsv` | Maps each `capture_timeout` tag to its boot and that boot's image sha. Jetson boot order: base, S3, base, S3. Pi boot order: S3, base, S3, base. |
| `quick.tsv` | Run means per boot, taken from the raw files. |
| `pi-pifast.log`, `jet-pifast.log` | `test_pi_mutex_fast_path_cost` (LOCKDEP=OFF) at the S3 head. |
| `pi-pifast-old3.log`, `jet-pifast-old3.log` | The same test on the old tree: e04acd24 plus test-only hooks, with the benchmark's `pi_mutex` fast path. |

The figures are in the S3 row of `docs/perf/context-switch.md`.
