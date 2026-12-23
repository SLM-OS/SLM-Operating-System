# Testing / CI — Fact Sheet

Test infrastructure: the in-kernel Unity suites, host tests, CI and the
hardware suite runs. Narrative: [`testing.md`](../testing.md); build side:
[`building.md`](../building.md#what-make-test-runs).

## Matrix

| Sub-capability | QEMU (ARM64) | Pi 5 | Jetson | x86-64 |
|---|---|---|---|---|
| `make test` (run as `bash -lc 'make test'`) | ✅ about 5 min (296.5 s mean, PR #1487) | build + deploy the test kernel | build + deploy the test kernel | ✅ QEMU, GRUB ISO + `isa-debug-exit` (174.1 s mean, PR #1487) |
| Suite size ([results.md](../results.md#code-size-and-test-suite), at `602a5e55`) | 119 suites, 2870 tests | same kernel suites, platform-gated | same, platform-gated | 76 suites, 1771 tests |
| `make test NET_SSHD=ON` (SSH suites, 62 cases) | ✅ | in a `NET_SSHD=ON` test kernel | in a `NET_SSHD=ON` test kernel | — not built |
| Test kernel gate | `ENABLE_BOOT_TESTS=ON`, lockdep-lite on (#1365) | same | same | same |
| Exit / verdict | semihosting exit code | ends at the shell; capture read by `classify.sh` | ends at the shell; capture read by `classify.sh` | `isa-debug-exit` (code 1 = pass) |
| Known failures | none | `scripts/hw-suite/known-failures-pi5-1109.txt` (3 tests) | `scripts/hw-suite/known-failures-jetson.txt` (13 tests; #1519, #1506) | none |
| Network requirement (#1347): DHCP bind + loopback TCP round trip | ✅ | ✅, named skip on pi-5-1 (#1393) | ✅ | ✅ |
| Safety wrapper | `systemd-run` `MemoryMax=3G` `CPUQuota=200%` + `timeout` (240 s; 400 s with `NET_SSHD=ON`) | hardware | hardware | same wrapper (240 s) |
| Host tests in every `make test` | `make host-unit-tests` (#1471, #1482), `runtime-test` (ARM64), deploy- and lab-script tests with stub boards, the `check-*` guards, `test-oplib-shaders-if-nvcc` | — | — | same, without `runtime-test` by default |
| Hardware test loop | — | labctl `boot_test` via `/deploy-and-test`; `make hw-test-pi5` not built (#251) | `scripts/jetson-uefi-loop.sh`, `scripts/jetson-uefi-deploy.sh`, `--net-smoke` | `make x86-hw-validate PLATFORM=X86_64 SLMOS_LABCTL=1` |
| CI | `.github/workflows/build-matrix.yml`: gating `qemu-test-default`, `qemu-test-NET_SSHD=ON`, `qemu-test-steal-races`, `qemu-test-board-config` (`AI_SCHED=ON WORK_STEALING=ON`, as both boards ship, #1702), `qemu-test-el0-preempt` (EL0 preemption with `SECONDARY_PREEMPT=ON`, #1673), `test-sched-wake-QEMU_VIRT`, `test-sched-wake-X86_64`, `host-test`, and the `build` matrix through `summary` (except its `ALLOWED_TO_FAIL` cells) | build matrix only | build matrix only | gating `qemu-test-X86_64` (`make test PLATFORM=X86_64` with `TEST_TIMEOUT=600`, #1616), `test-sched-wake-X86_64`, and the build matrix |
| Local full sweep | `/ci` command (`.claude/commands/ci.md`) | — | — | included |

## Open flakes and gaps

- **#1445** — `slm_task_create` Rust FFI test can fail when the task has
  already exited.
- **#1492** — `test_runner_parks_without_a_lock` failed once under host load.
- **#1506** — 10 Jetson suite failures at `fbbd0ebf` not in the known list.
- **#1463** — `classify.sh` misses a failure that prints no `[FAIL]` line.
- **#1519** — the Jetson known-failures header count and two closed-issue
  entries.
- **#251** — no `make hw-test-pi5` target.
- **Not wired:** code coverage, fuzzing, property-based tests.

## See also

- [`testing.md`](../testing.md), [`building.md`](../building.md#ci)
- [`lockdep.md`](../lockdep.md)
- [`ssh.md`](../ssh.md#tests), [`networking.md`](../networking.md#testing)
- [`code-review-standards.md`](../code-review-standards.md) (`/slmos-review`)
- `kernel/tests/` (test source), `scripts/hw-suite/` (hardware lists)
- `docs/testing/` (test-PC Linux VFIO setup for the x86-64 GPU harness)

*Last updated: 14 December 2026*
