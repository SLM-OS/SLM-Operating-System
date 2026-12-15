# sched-1 integration evidence (2026-12-15)

Raw results behind "Integration" in `docs/archive/structural/sched-1.md`. Absolute paths are
replaced by `$REPO` and `$SCRATCH`, and the power plug's address by `<plug>`.

| Path | Content |
|---|---|
| `fix-proof/fp.py`, `fp2.py`, `fp3.py`, `fp4.py` | The matrix: each entry's reverted lines, build options, tests, repeat count and expected failures |
| `fix-proof/run1.out.txt` … `run6.out.txt` | One result line per entry, in the order run |
| `fix-proof/reverts.patch.txt` | The diff actually built for each entry |
| `fix-proof/serial-logs.tar.xz` | QEMU serial log of each entry (last run of a re-run entry) |
| `fix-proof/aba-experiment.diff` | Debug edits on ffbbd767 used to find why the recycled-slot steal test failed on the Jetson (6 CPUs in QEMU, steal counters printed); not merged |
| `gates/gate-logs.tar.xz` | `make test` (ARM64, x86-64, `AI_SCHED=ON`), `test-sched-wake`, `test-task-current-ri`, `check-braces` at b19d8114 |
| `hw/suite-boots.tar.xz` | Captures of the full suite: `sched1-int2-jet-*`, `sched1-int2-pi5-*` (10 boots each, 2a2ba085), `sched1-main-jet-suite` (c4890b0e), `sched1-base-pi5-suite` (fbbd0ebf), and the superseded 8c322b34 boots `sched1-int-*` |
| `hw/suitecmp.sh` | Compares the failing tests of two captures |
| `hw/nano2-timing.tsv`, `hw/pi51-timing.tsv` | Run means of `bench context`, `bench ipc same`, `bench ipc cross`, per boot |
| `hw/idle-power.tsv` | The ten idle-power windows |
| `hw/*-timing-session.txt` | Console and power-reading output of the timing and idle-power session (unprintable bytes as `?`) |
| `hw/m4c-jetson-nano-2.txt`, `fix-proof/M4c-mutation.patch` | M4c on the merged code: console output from the SLM-OS banner on, of the deliberately broken image 6fb54a8e (sha256 prefix 68c92d3fea320781, `make kernel-test PLATFORM=JETSON_ORIN_NANO TEST_FILTER=test_preempt_flag_follows_migrated_task TEST_REPEAT=20`), and the mutation |
| `hw/PROVENANCE.txt` | Head, command, clean-tree check and sha256 prefix of every image |

In `fix-proof/`, `CHECK` means the driver's automatic verdict needed a look, not a failure. Entries
replaced by a corrected one: `head-kill`, `head-fence` (over the 16-name filter limit; `.1` to `.3`),
`S0-release` and `R-S0-release-*` (`P-S0-release-*`, with the changed test), `S4-taskcurrent`
(`R-S4-chain-no1505`), `S1-M3-pin` (`R-S1-M3`), `S3-1241` (`R-S3-1241-mainbody`),
`S4-exit`, `S4-unlinks` (`R-S4-*`), `S6-1260-stall-old` (`Q-S6-1260-stall-old`).
