# sched-1 integration evidence (2026-12-15)

Raw results behind "Integration" in `docs/archive/structural/sched-1.md`. Absolute paths are
replaced by `$REPO` and `$SCRATCH`, and the power plug's address by `<plug>`.

| Path | Content |
|---|---|
| `fix-proof/fp.py`, `fp2.py`, `fp3.py`, `fp4.py` | The matrix: each entry's reverted lines, build options, tests, repeat count and expected failures |
| `fix-proof/run1.out.txt` … `run6.out.txt` | One result line per entry, in the order run |
| `fix-proof/reverts.patch.txt` | The diff actually built for each entry |
| `fix-proof/serial-logs.tar.xz` | QEMU serial log of each entry (last run of a re-run entry) |
| `fix-proof/run7.out.txt`, `S6-1233-ctx-*` | `test_benchmark_context_switch` with and without its #1233 fix, run after the merge (see below) |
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

## #1233: `test_benchmark_context_switch` (run after the merge)

The fence reverts (`S6-nofence`) do not cover this test: its #1233 fix pins both tasks to CPU 0
instead of using the fence. It was run on its own on 2026-12-15, at commit
`d3d0ff1581345665276a68f0a85fb6639c3093a9` (`main` after PR #1547; it differs from the gauntlet's
merge fb9adae1 only under `docs/`), on QEMU ARM64 with 4 CPUs.

| Tree | Result | Files |
|---|---|---|
| d3d0ff15 as merged (banner `d3d0ff15`) | passes 20 of 20 | `fix-proof/S6-1233-ctx-head.log.txt` |
| d3d0ff15 with the two `task_set_affinity(.., 0)` calls removed (banner `d3d0ff15-dirty`) | fails 20 of 20: 26 to 49 of the 100 increments ran on a CPU other than 0 (`test_scheduler.c:5533`, expected 0) | `fix-proof/S6-1233-ctx-nopin.patch`, `fix-proof/S6-1233-ctx-nopin.log.txt` |

Build, the same for both (for the second, after `git apply` of the patch):

```bash
bash -lc 'make kernel-test KERNEL_TEST_BUILD_DIR=build/fp-riai RACE_INJECT=ON WORK_STEALING=ON \
    AI_SCHED=ON TEST_FILTER=test_benchmark_context_switch TEST_REPEAT=20'
```

Run (`sd.img` is an empty 4 GiB sparse file, recreated for each run):

```bash
systemd-run --user --scope -q -p MemoryMax=3G -p CPUQuota=200% timeout 900 \
    qemu-system-aarch64 -machine virt -cpu cortex-a76 -smp cores=4 -m 1G -nographic \
    -accel tcg,tb-size=128 -global virtio-mmio.force-legacy=false \
    -device virtio-net-device,netdev=net0 -netdev user,id=net0 \
    -device virtio-rng-pci,bus=pcie.0 \
    -drive id=slmos-sd,if=none,format=raw,file=sd.img -device sdhci-pci \
    -device sd-card,drive=slmos-sd -semihosting -kernel build/fp-riai/slmos.elf
```

`RACE_INJECT=ON` holds each task for 200 us between its loop test and the lock, so the failure
shows on every run. The two commands were issued by `fp4.py` with two entries added (`riai`
options, 20 repeats, 900 s limit); `run7.out.txt` holds its result lines, where `OK` on the
reverted entry means it failed as required.
