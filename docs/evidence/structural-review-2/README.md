# Evidence for structural review 2 (2026-12-22)

Report: [`docs/archive/structural/review-2.md`](../../archive/structural/review-2.md). Reviewed commit: `505487179eb3494186fb8f64edf5e589f870851f`. All runs were on the host or in QEMU ARM64; no board was used.

| Directory | Contents | Findings |
|---|---|---|
| `sched/` | `repro.diff` (supervisor's Pi 5 `#if` widened to QEMU, plus a test), three run logs | SCHED-1 to SCHED-4 |
| `boot/` | `repro.diff`, runs with 2 and 4 CPUs and work stealing on and off, `bpmp/main.c` (BPMP model around the unmodified `mrq.c` and `ivc.c`), `host-repro.log` | BOOT-2, BOOT-3, BOOT-4 |
| `mem/` | `repro.diff` (host tests and a kernel test), `cargo2.log`, `double-free-kernel.log` | MEM-2, MEM-3, MEM-4 |
| `ipc/` | Scripts that drive the console and telnet sessions of a production kernel, and their output | IPC-1 to IPC-7 |
| `storage/` | Upload, `mv` and parallel `put` scripts with serial logs; `lfs/` and `fat/` are host harnesses around the unmodified sources | STOR-1 to STOR-7 |
| `net/` | Output of the lost-segment run (`r_gap.txt`) and its in-order control (`r_order.txt`) | NET-4 |
| `gpu/` | `repro.diff`, QEMU logs for the KV cache and the nested GGUF, `critic-host.out` (the critic's rerun) | GPU-1 to GPU-4 |
| `ci/` | `tlbi-local.diff` (the TLB mutation), the last lines of the failing links, and `suite-runs.txt` (counts and closing lines of five full suite runs; the logs are 0.4 to 1.7 MB each and are not kept) | CI-1, CI-3, CI-4, CI-5 |
| `verdicts/` | The critics' verdicts, one file per area | all |

The patches apply to the reviewed commit. The scripts hold paths of the review session's scratch directory and need them adjusted. The verdict files give the critic's own severity, which is the one the report uses.

The script and logs for NET-1 (HTTP client overflow) are left out on purpose; NET-2 and NET-3 came from the same runs.
