# User copies, PAN, closed kernel level-1 table, speculation set-up: evidence (#1673)

Captures for stage 1 part (a) of [ADR 0019](../../adr/0019-user-mode-isolation.md)
([#1673](https://github.com/SLM-OS/SLM-Operating-System/issues/1673)), taken on
2026-12-26 and 2026-12-27 (UTC). What the code does is in
[`security.md`](../../security.md#user-memory-and-speculation); the tests are listed in
[`testing.md`](../../testing.md#user-copies-pan-and-speculation-set-up-1673).

MAC addresses and home-directory paths in the captures are replaced
(`scripts/check-evidence-scrub.py --fix`; the user name in a `-home-<user>-` directory
name was replaced by hand before the files were copied in).

**Two rounds.** The boards ran twice. The first round, on 2026-12-26, ran `9d6c6c9fb`.
A self-review then found that `PSTATE.SSBS` was not cleared for code already running,
and `3b0269c2d` changed the kernel for it, so every board run was repeated on
`3b0269c2d`: the second round, 2026-12-26 11:52 to 2026-12-27 03:26 UTC. **The figures
and series in the sections below are the second round's;** its files are under
[`head-3b0269c2d/`](head-3b0269c2d/). The first round's files stay in `jetson-nano-1/`
and `pi-5-2/` beside this page and are described in
[the last section](#first-round-9d6c6c9fb). After the second round `main` moved; what
was done about it is in [its own section](#after-main-moved-4be0e7309), with files
under [`merged-4be0e7309/`](merged-4be0e7309/).

Second-round files: each `*-boot-*.txt` file is the console of one SLM-OS boot, cut out
of a capture that ran in the background for the whole session (`serial_capture_start`).
The times are in `labctl-calls.txt` in each board's directory: one line per labctl call
on the board, with the time the session recorded its result. Two files were not in
a background capture and hold the output of the labctl calls themselves, with `# <time>`
lines in between: the Jetson's `test-kernel-cold-boot.txt` and `ubench-boot-1.txt`. The
Jetson captures leave out the SD Linux boots between the SLM-OS boots. On the Pi 5 each
series boot also has the file `boot_test` wrote (`*-boot_test-run.txt`) and its result
line (`*-boot_test-result.jsonl`).

## Images

Second round. Every branch image is a build of the committed head `3b0269c2d`, which
has `origin/main` (`ac0ead9d3`) merged in.

| Image | Commit | Build | sha256 of `slmos.bin` |
|---|---|---|---|
| Jetson, branch head | `3b0269c2d` | `make kernel PLATFORM=JETSON_ORIN_NANO` | `3475730bf5769b90af1aad0aa4dd550c16a4919e258dd2d38543a0b7ae6bb322` |
| Jetson, `ubench` | `3b0269c2d` | the same with `USER_BENCH=ON` | `eb031af0ff562846f35d6ba9b0fa2865fcea30b75ef31564d4cfc3b72e1e3a11` |
| Jetson, `main` | `ac0ead9d3` | `make kernel PLATFORM=JETSON_ORIN_NANO` | `1642b8c27e09d806ff8935f5ccac84a327f4b9876766d447a18ac395eee51325` |
| Jetson, test kernel | `3b0269c2d` | `make kernel-test PLATFORM=JETSON_ORIN_NANO TEST_FILTER=<the 14 tests>` | `3627b8944d84e7320ec5579cca888ab012961b22e5bdb244e70f0363f0f7a749` |
| Pi 5, branch head | `3b0269c2d` | `make kernel PLATFORM=RASPI5` | `de466122c76f21fd46b981d38e52bb5df97f4b1676cedd76907614843c2ccdb7` |
| Pi 5, `ubench` | `3b0269c2d` | the same with `USER_BENCH=ON` | `c1e2fa60ab96068ac4fac2a315d4b817798094ab4be65683684c2c22c07993bd` |
| Pi 5, `main` | `ac0ead9d3` | `make kernel PLATFORM=RASPI5` | `3821c39d48f8da7554661ae647632caeb11d996d3a5946f152290d7d7ecc4f81` |
| Pi 5, test kernel | `3b0269c2d` | `make kernel-test PLATFORM=RASPI5 TEST_FILTER=<the 14 tests>` | `e7d4025959acfdc42b46e1961552e9c23191c2daec30bc963b9d35906fb1b2d0` |

The Pi 5 digests are in full in
[`pi-5-2/labctl-calls.txt`](head-3b0269c2d/pi-5-2/labctl-calls.txt): each image was
hashed on the card (`sdwire_hash`) after it was written and before it was booted. On
the Jetson `kernel status` gave the commit on every boot.

## Boards

- **jetson-nano-1** (Jetson Orin Nano Super, Cortex-A78AE r0p1, 6 cores): every SLM-OS
  boot is a cold power-on boot of a session image, staged with
  `scripts/jetson-uefi-deploy.sh --session --no-reboot` from SD Linux, then `power_off`
  and `power_on` through labctl. `nvpmodel -q` on SD Linux read 25W before every boot
  ([`sd-linux-before.txt`](head-3b0269c2d/jetson-nano-1/sd-linux-before.txt) has the
  first reading); the session did not change it. State before the runs:
  [`check-before.txt`](head-3b0269c2d/jetson-nano-1/check-before.txt); after
  `--session-clear` at the end:
  [`check-after.txt`](head-3b0269c2d/jetson-nano-1/check-after.txt), the same.
  jetson-nano-2 was claimed by another session.
- **pi-5-2** (Raspberry Pi 5, Cortex-A76 r4p1, 4 cores): official 27 W supply, active
  cooler, fan at full speed in every run (SLM-OS does not control it, #1859). Images were
  written with `sdwire_update`; each boot is a labctl `boot_test` run (power cycle of the
  plug) or `power_on` after `power_off`. The card's kernel was put back at the end
  (`kernel_2712.img` sha256 `26495c0bdb1f38ff054e98a876f6b16b9267183346d51242c69c3bc8abb89090`)
  and booted once:
  [`restored-kernel-boot.txt`](head-3b0269c2d/pi-5-2/restored-kernel-boot.txt).

**The Jetson session was interrupted.** On 2026-12-26 at 12:26 UTC the session that
drove the boards stopped (a sign-in failure on the development host), six boots into
the Jetson's series, and the board's claim ran out. The six boots are kept as
`interrupted-series-boot-01.txt` to `-06.txt` and count for nothing. The series was run
again from boot 1 on 2026-12-27, after the board's state was checked against
`check-before.txt`.

**Off times.** Jetson, between `power_off` and `power_on` before each SLM-OS boot, from
`labctl-calls.txt`: 53 to 75 s on all 23 boots (the counted series: 58, 53, 58, 55, 58,
58, 58, 58, 59 and 58 s). Pi 5: the board is shut down with the `shutdown` command and
then switched off at the plug. Its `ubench` boots 2 and 3, `main` boots 2 and 3 and all
ten series boots had 47 to 50 s off. Three had less: `ubench` boot 1 followed the test
kernel (which has no shell, so no shutdown) after 30 s off; `main` boot 1 came 50 s
after the `shutdown` of the boot before it, with the plug off for 39 s of that; the
test-kernel boot came 8 s after the card was written, the board having been off since
before the session.

## The tests on QEMU and on both boards

`test_suite_uaccess` (14 tests) ran three ways:

| Where | How | Result | Capture |
|---|---|---|---|
| QEMU `virt` | `make test` (full suite, and filtered) | 14 of 14 pass | CI and the local run named in the pull request |
| jetson-nano-1 | test kernel, cold boot, tests run at boot | 14 of 14 pass, `All test suites passed!` | [`test-kernel-cold-boot.txt`](head-3b0269c2d/jetson-nano-1/test-kernel-cold-boot.txt) |
| pi-5-2 | test kernel, cold boot, tests run at boot | 14 of 14 pass, `All test suites passed!` | [`test-kernel-cold-boot.txt`](head-3b0269c2d/pi-5-2/test-kernel-cold-boot.txt) |

On the boards the tests ran from a test kernel at boot, not from a shell command. The
Pi 5 test kernel starts no shell: it stops after `All test suites passed!`, and the
board was powered off without a `shutdown`. Since `3b0269c2d`
`test_cpu_security_on_every_cpu` also checks, on every CPU, that `PSTATE.SSBS` is 0 in
running kernel code, and prints one line per CPU: `PSTATE.SSBS in a task 0, after a
firmware that allows bypass 1, after the CPU's set-up 0`, on all 6 and all 4 CPUs.
The `[ERROR]` lines in the two captures are the known `pcie1: link training
timeout` (Pi 5) and the two `refused, a CPU is not fit for user processes` lines that
`test_no_user_process_when_csv3_is_zero` causes.

Lines of the same boots that show the set-up on each board:

| | jetson-nano-1 | pi-5-2 |
|---|---|---|
| `cpu-security:` per CPU | 6 of 6: `MIDR 0x410fd421 (part 0xd42 r0p1) CSV3=1 CSV2=1 PAN=2 SSBS=1 history 32 rounds` | 4 of 4: `MIDR 0x414fd0b1 (part 0xd0b r4p1) CSV3=1 CSV2=1 PAN=2 SSBS=1 history 24 rounds` |
| Summary line | `PAN on (SPAN=0); ... DSSBS=0; history loop 32 rounds ...; user processes allowed` | the same with 24 rounds |
| Kernel level-1 slots before the first user process (production image) | 43 of 256 | 40 of 256 |
| Late mappings in place by then | firmware DTB (slot 9), boot models, PCIe C8 configuration space and BAR window (slot 212) | firmware DTB (slot 0), PCIe root complex at `0x1000120000` (slot 64) |

The production images print the same lines on every boot of the two series below.

## Fix-proofs

**Final round** ([`fix-proofs/final/`](fix-proofs/final/)). One revert per proof. Each
has two files: `<name>.diff`, the revert as `git diff` printed it, and `<name>.txt`,
the capture of the check that fails with only that revert in the tree. The first line
of a capture names the commit the revert was applied to. The reverts were made with the
tree at `9161ae846` (c10a at `597fd934f`); after `origin/main` (`dd5f61f2b`, #1894) was
merged in, all 23 diff files were checked against the merged head with
`git apply --check` (all apply), and the six proofs whose code the merge or a later
commit touched were run again: c3c and c4 on `59c4802e2`, c2, c6, c9 and p1b on
`0d1c1c15d`. Their diff files are the ones made at `9161ae846`; the same lines were
reverted again. The checker changed once more in `e432fbb35` (c10c), so c10a and c10b
were made again on it, diff files included. Every revert was undone afterwards
(`git diff` empty).

How a proof was run: QEMU proofs build a test kernel with a `TEST_FILTER` of 11 or 13
tests of the suite (the filter holds 16 names at most) and boot it once; "build" proofs
stop at `check-ubench-code`, which runs when the kernel is linked; c1 and c9 run
`make test-user-copies`; c10a and c10b run the checker's self-test
(`scripts/tests/test-check-ubench-code.sh`).

| Proof | Finding or property | Revert (file) | What fails |
|---|---|---|---|
| c1 | C1: thread pointer after a fault in the kernel | `vectors.S`: the `SLOT_TRACE` write of SP to `TPIDR_EL0` back before the stack check | `test_el0_copy_fault_keeps_the_thread_pointer` in the `SLOT_TRACE=ON` run: report `-c-c-c`, expected `-k-k-k` |
| c2 | C2: buffers of a killed `SYS_INFER` caller | `task.c`: `task_destroy` does not free `sys_buf[]` | `test_sys_infer_killed_caller_leaks_nothing`: 143533 free pages before, 143531 after the kill |
| c3a | C3: `SYS_SEND` index | `syscall.c`: no mask before `data[len - 1]` | build: `sys_send_handler: the masked index ... is not there` |
| c3b | C3: model index in Rust | `registry.rs`: no `index_nospec` in `with_entry` | build: `rust_infer: no masked index ... loader8registry` |
| c3c | C3: block id in Rust | `model_mem.rs`: no `index_nospec` in `slot_mut` | build: `rust_model_touch: no masked index ... model_mem` |
| c4 | C4: failed level-1 preparation | `vmm.c`: `vmm_create_user_l1` ignores `vmm_l1_prepared` | `test_no_user_table_after_a_failed_l1_prepare`: "a user table was made from an incomplete kernel table" |
| c5 | C5: late CPU | `cpu_security.c`: `cpu_security_go_online` always says yes | `test_late_unfit_cpu_stays_offline`: "an unfit CPU that reports late would go online and run user tasks" |
| c6 | C6: set-up on every CPU | `smp.c`: no `cpu_security_init_this_cpu()` in `secondary_init` | `test_cpu_security_on_every_cpu` ("a CPU did not read its CSV3"), and the two EL0 tests whose program ran on such a CPU: its direct-read call succeeded (`+` in the reports) |
| c7 | C7: CSV3 in the decision | `cpu_security.c`: CSV3 left out of the per-CPU rule | `test_no_user_process_when_csv3_is_zero` ("the rule allowed user processes with CSV3 = 0"), `test_late_unfit_cpu_stays_offline` |
| c8 | C8: `SYS_INFER` output copy | `syscall.c`: the result of the output `copy_to_user` is ignored | `test_sys_infer_copies_its_output`: report `+vu!!!+vu`, expected `+vu---+vu` |
| c9 | C9: the panic itself | `vmm.c`: `ERROR` and `return -1` in the panic's place | `make test-user-copies`: `[FAIL] test-l1-panic`, console `L1-PANIC-TEST: RETURNED -1 ... there was no panic` |
| c10a | C10: whole mask sequence | checker: a `csdb` alone counts as a mask | self-test: `csdb-and-ret was not flagged` |
| c10b | C10: word and byte accesses | checker: `ldtr`/`ldtrb` counted together, no plain-load rule | self-test: `plain-byte-in was not flagged` |
| c10c | the check on an unoptimised kernel (found by CI on `afb2e0a85`: both `BUILD_TYPE=Debug` jobs failed at the check written for C10) | checker: a mask stored to the stack is not followed | self-test: `the unoptimised good image was rejected` |
| p1a | PAN | `cpu_security.c`: SPAN set, PAN cleared | `test_cpu_security_on_every_cpu` ("SCTLR.SPAN is set"), `test_el0_bad_pointers_return_errors` |
| p1b | closed level-1 table | `vmm.c`: `vmm_l1_closed` stays false | `test_kernel_l1_is_closed_after_the_first_process` |
| p1c | index mask | `nospec.h`: `array_index_nospec()` returns the index | build: 22 `check-ubench-code` lines (no masked index in the copies and handlers) |
| p2b | `SYS_RECV` keeps the message | `syscall.c`: acknowledges when its copy fails | `test_sys_recv_keeps_the_message_when_the_copy_faults` |
| p2c | copy length | `uaccess.c`: `copy_from_user()` copies the length rounded down to 8 | six tests, `test_copy_user_copies_every_length` first |
| p2d | `strncpy_from_user` | `uaccess.c`: returns the limit for a missing NUL | `test_strncpy_from_user`, `test_syscalls_refuse_bad_pointers` |
| p4 | range check | `uaccess.c`: `user_range_ok()` returns true | `test_user_range_ok_bounds` and `test_copy_user_refuses_ranges_outside_the_window` fail by assertion; only these two tests are in the run, and the kernel takes an instruction abort after them |
| p5 | history loop on `el0_irq` | `vectors.S`: `CLEAR_BRANCH_HISTORY` removed from `el0_irq` | build: `check-ubench-code` |
| p6 | fixup | `uaccess.c`: `user_copy_fixup()` returns false | two tests pass, then a translation fault in the copy routine in the third; the kernel halts |
| p7 | store bypass off for running code | `cpu_security.c`: no `pstate_set_ssbs(false, ...)` | `test_cpu_setup_clears_store_bypass` ("the CPU's set-up left speculative store bypass allowed") |

Three things the captures show that the table does not:

- p1a: `test_direct_user_read_faults_under_pan` still passes. `pstate_set_ssbs()`
  returns through an exception return whose saved state has PAN set, so the task that
  runs the test has PAN on although the CPU's set-up cleared it. The per-CPU test
  catches the revert.
- p7: `test_cpu_security_on_every_cpu` passes on QEMU with the call removed; the test
  added for it, `test_cpu_setup_clears_store_bypass`, fails.
- c2, first repeat: with p1b's revert in the tree `test_sys_infer_killed_caller_leaks_nothing`
  failed too, on a page count read before an earlier test's task was reaped (143464
  before, 143533 after). That was a fault of the test, fixed in `0d1c1c15d` (the count
  is read once it has settled); c2, c6 and p1b were run again after it, and the c6
  capture made at `9161ae846`, which showed the same extra failure, was replaced.

**Earlier rounds.** The runs below were made before the review; each took a group of
changes out at once, which is why the final round repeats them one at a time.

Each run takes one group of changes out of the tree and runs the 14 tests in QEMU
(`make test RUNTIME_TEST=OFF TEST_TIMEOUT=60 TEST_FILTER=<the 14 tests>`). Runs 1 to 5
were made at `5e54e4e39`, run 6 at `3d8770440`, run 7 on the tree that became
`3b0269c2d`. The code that runs 1 to 6 revert is the same at `5e54e4e39` and
`3d8770440`; the review fixes in `3b0269c2d` changed some of those files again, and
runs 1 to 6 were not repeated after it. Every revert was undone afterwards.

| Run | Taken out | Tests that fail | Capture |
|---|---|---|---|
| 1 | `array_index_nospec()` returns the index unmasked; `cpu_security_init_this_cpu()` sets `SCTLR.SPAN` and clears `PSTATE.PAN`; `vmm_l1_closed` stays false; the `CSV3` refusal in `task_create_user()` is skipped | `test_nospec_index_mask`, `test_direct_user_read_faults_under_pan` ("a handler read user memory without the copy routines: PAN is not on"), `test_el0_bad_pointers_return_errors`, `test_kernel_l1_is_closed_after_the_first_process`, `test_cpu_security_on_every_cpu` ("SCTLR.SPAN is set"), `test_no_user_process_when_csv3_is_zero` ("a user process was created with CSV3 = 0") | [`qemu-1`](fix-proofs/qemu-1-pan-l1-csv3-mask.txt) |
| 2 | no `cpu_security_init_this_cpu()` on secondary CPUs; `SYS_RECV` acknowledges the message when its copy fails; `copy_from_user()` copies the length rounded down to 8; `strncpy_from_user()` returns the limit for a missing NUL | `test_copy_user_copies_every_length`, `test_strncpy_from_user`, `test_syscalls_refuse_bad_pointers`, `test_sys_recv_keeps_the_message_when_the_copy_faults`, `test_direct_user_read_faults_under_pan`, `test_el0_bad_pointers_return_errors`, `test_cpu_security_on_every_cpu` | [`qemu-2`](fix-proofs/qemu-2-secondary-init-recv-ack-copy-length-strncpy.txt) |
| 3 | `user_range_ok()` returns true; `user_copy_fixup()` returns false | `test_user_range_ok_bounds` fails; in `test_copy_user_refuses_ranges_outside_the_window` the kernel stops with a page-fault dump (write to `0x4000000000`) | [`qemu-3`](fix-proofs/qemu-3-no-fixup-no-range-check.txt) |
| 4 | `user_range_ok()` returns true | `test_user_range_ok_bounds` and `test_copy_user_refuses_ranges_outside_the_window` fail by assertion (expected -1, was 0); the kernel then stops in a later test | [`qemu-4`](fix-proofs/qemu-4-no-range-check.txt) |
| 5 | `CLEAR_BRANCH_HISTORY` removed from `el0_irq` | the build stops at `check-ubench-code: FAIL` ([build log](fix-proofs/build-5-el0-irq-without-history-loop.txt)); with that check skipped too, `test_el0_vectors_clear_the_branch_history` fails ("an EL0 vector does not clear the branch history") | [`qemu-5`](fix-proofs/qemu-5-el0-irq-without-history-loop.txt) |
| 6 | `user_copy_fixup()` returns false | the first four tests pass; in `test_copy_user_fault_returns_an_error` the kernel stops with a page-fault dump (read of `0x6000000000`, translation fault, in the copy routine) | [`qemu-6`](fix-proofs/qemu-6-no-fixup.txt) |
| 7 | the `pstate_set_ssbs(false, ...)` call in `cpu_security_init_this_cpu()` | `test_cpu_security_on_every_cpu` fails; the other 13 pass (`1 total failure(s)`) | [`qemu-7`](fix-proofs/qemu-7-ssbs-not-cleared.txt) |

Runs 3, 4 and 6 end when `timeout` stops QEMU, because the kernel halts after the dump.

## `ubench`: system call and round trip

`USER_BENCH=ON` images, three cold boots per board, one `ubench` per boot. Since this
change the bench calls copy with the kernel's own `copy_from_user()` /
`copy_to_user()`, and the history loop runs on every entry from EL0, so every line
includes both. On the Jetson `clocks fixed` was set and `clocks` was read before and
after each run: mode `fixed`, 1728 MHz on every core, `emc` 3199 MHz, `gpc0clk`
1020 MHz, `0 clock changes since it was set`. The Pi 5 lines say `runs at 1499 MHz` or `1500 MHz`.
Means in ns; the lines in bold decide the stop rule.

| Line | Limit | Jetson boot 1 | 2 | 3 | Pi 5 boot 1 | 2 | 3 |
|---|---|---|---|---|---|---|---|
| `null` | | 135.9 | 135.9 | 136.1 | 383.4 | 383.4 | 380.8 |
| **`+ handle, 16 bytes in`** | 600 | 161.8 | 161.3 | 160.9 | 413.7 | 413.7 | 413.7 |
| **`+ handle, 256 bytes in`** | 600 | 165.7 | 165.2 | 165.5 | 424.9 | 431.7 | 424.9 |
| `SYS_YIELD, none ready` | | 404.9 | 337.6 | 411.3 | 630.6 | 631.1 | 630.6 |
| **one CPU, 8 bytes, `receive + reply`** | 4000 | 1427.5 | 1438.5 | 1437.1 | 2466.5 | 2479.5 | 2469.0 |
| one CPU, 8 bytes, `reply_wait` | | 1248.6 | 1269.8 | 1263.6 | 2069.7 | 2108.1 | 2082.5 |
| **one CPU, 64 bytes, `receive + reply`** | 4000 | 1585.5 | 1583.7 | 1587.7 | 2754.4 | 2770.9 | 2771.1 |
| one CPU, 64 bytes, `reply_wait` | | 1420.6 | 1420.1 | 1426.0 | 2313.4 | 2320.6 | 2327.6 |
| **one CPU, 256 bytes, `receive + reply`** | 4000 | 2160.7 | 2146.5 | 2148.3 | 3754.2 | 3761.6 | 3758.3 |
| one CPU, 256 bytes, `reply_wait` | | 1997.7 | 1985.0 | 1988.9 | 3306.7 | 3299.7 | 3314.9 |
| two CPUs, 8 bytes, `receive + reply` | | 2839.8 | 2835.7 | 2840.0 | 4170.8 | 4183.6 | 4169.5 |
| two CPUs, 8 bytes, `reply_wait` | | 2853.2 | 2853.1 | 2855.2 | 4230.4 | 4227.2 | 4235.2 |
| two CPUs, 64 bytes, `receive + reply` | | 3095.0 | 3099.0 | 3097.6 | 4497.6 | 4486.5 | 4488.9 |
| two CPUs, 64 bytes, `reply_wait` | | 3093.1 | 3099.3 | 3097.8 | 4549.8 | 4543.3 | 4551.0 |
| two CPUs, 256 bytes, `receive + reply` | | 3757.6 | 3764.5 | 3747.1 | 5585.6 | 5621.1 | 5618.9 |
| two CPUs, 256 bytes, `reply_wait` | | 3752.6 | 3747.6 | 3750.8 | 5705.5 | 5701.7 | 5716.4 |

Every deciding line is within its limit, and none is within 5 % of it (570 ns and
3800 ns). The nearest is the Pi 5's round trip with 256 bytes: 3754.2 to 3761.6 ns,
6.0 to 6.1 % under the limit and 38 to 46 ns under the 5 % line. The same line was
3.53 µs in the [earlier series](../user-bench-1673/README.md), which modelled the
calls.

Captures: [`jetson-nano-1/ubench-boot-1.txt`](head-3b0269c2d/jetson-nano-1/ubench-boot-1.txt),
[`-2`](head-3b0269c2d/jetson-nano-1/ubench-boot-2.txt),
[`-3`](head-3b0269c2d/jetson-nano-1/ubench-boot-3.txt);
[`pi-5-2/ubench-boot-1.txt`](head-3b0269c2d/pi-5-2/ubench-boot-1.txt),
[`-2`](head-3b0269c2d/pi-5-2/ubench-boot-2.txt),
[`-3`](head-3b0269c2d/pi-5-2/ubench-boot-3.txt).

## `bench context`: `main` against the branch

Production images, two runs on each of three cold boots per side, same session, same
boards. Jetson with `clocks fixed` confirmed before and after as above; Pi 5 at
1500 MHz. Mean per run, ns:

| Board | Side | Boot 1 | Boot 2 | Boot 3 | Mean of 6 |
|---|---|---|---|---|---|
| jetson-nano-1 | `main` `ac0ead9d3` | 161, 160 | 162, 160 | 161, 162 | 161.0 |
| jetson-nano-1 | branch `3b0269c2d` | 164, 161 | 167, 162 | 163, 162 | 163.2 |
| pi-5-2 | `main` `ac0ead9d3` | 234, 232 | 235, 234 | 234, 234 | 233.8 |
| pi-5-2 | branch `3b0269c2d` | 233, 233 | 234, 233 | 233, 233 | 233.2 |

The branch runs are the first three boots of each board's series below; on the Jetson
the `main` boots followed the series in the same session.

**Pi 5:** the two sides overlap (232 to 235 against 233 to 234).

**Jetson: the branch reads 2.2 ns (1.3 %) above `main`.** The ranges are 160 to 162 for
`main` and 161 to 167 for the branch. On each of the three boots the first run after
`clocks fixed` is the higher one (164, 167, 163); the second runs (161, 162, 162)
overlap `main`. The first three boots of the interrupted series, the same image a day
earlier, read 164 and 162, 164 and 161, 163 and 163 ns (mean 162.8). In the first
round the branch at `9d6c6c9fb` read 161.5 ns against 161.3 ns for `main`
(`d2940fd4e`). No cause is established. Two candidates were not tested: `3b0269c2d`
clears `PSTATE.SSBS` for all running kernel code, the tasks the benchmark switches
between included, which the first round's image did not do (the value the Jetson's
firmware leaves was not read on a production image); and a moved code layout alone
has shifted a Jetson benchmark by about 0.5 % before. Six runs a side do not separate
the two. The difference is recorded as measured in
[`docs/perf/context-switch.md`](../../perf/context-switch.md).

Captures, under `head-3b0269c2d/`: `jetson-nano-1/main-bench-boot-{1,2,3}.txt`,
`jetson-nano-1/head-series-boot-{01,02,03}.txt`,
`jetson-nano-1/interrupted-series-boot-{01,02,03}.txt`,
`pi-5-2/main-bench-boot-{1,2,3}.txt`, `pi-5-2/head-series-boot-{01,02,03}.txt`.

## Cold-boot series of the branch head

| Board | Boots that passed | How | Captures |
|---|---|---|---|
| jetson-nano-1 | 10 of 10 | 2026-12-27 02:20 to 02:49 UTC: session image, `--session --no-reboot`, `power_off`, 53 to 59 s off, `power_on`, `serial_capture` to `slmos>` (about 34 s), then `kernel status` | `head-3b0269c2d/jetson-nano-1/head-series-boot-01.txt` to `-10.txt` |
| pi-5-2 | 10 of 10 | 2026-12-27 03:10 to 03:24 UTC: `boot_test` with `runs=1`, ten calls, 14.8 to 16.0 s to the prompt, then `kernel status`, `shutdown`, `power_off`, 47 s off | `head-3b0269c2d/pi-5-2/head-series-boot-01.txt` to `-10.txt`, and `boot_test`'s own file and result line for each |

Every boot reached `slmos>`, and `kernel status` gave `3b0269c2d` each time. The Jetson
boots print `Boot-mode : Coldboot`, bring up 5 of 5 secondary CPUs and print no
`[ERROR]` line. The Pi 5 boots bring up 3 of 3 secondary CPUs and print one `[ERROR]`
line each, `pcie1: link training timeout`, which is on the deploy skill's known-errors
list (#1622). The pi-5-2 card held an older `kernel_2712.img.prev` from before this
session; it was left as found, and this session's backup of the card's kernel used the
name `kernel_2712.img.a19`, removed at the end.

`3b0269c2d` is the head the series, the `ubench` boots and the test kernels ran.

## After `main` moved: `4be0e7309`

After the series, `main` moved to `e6f928ae5` (#1863, QEMU guests sleep at an idle
prompt) and was merged into the branch as `4be0e7309`. Between `3b0269c2d` and
`4be0e7309` the branch itself changed files under `docs/` only. What #1863 changes in
the board images was measured by comparing every object file of the two production
builds of each board ([`objects-compare.txt`](merged-4be0e7309/objects-compare.txt)):

- 2 of 436 objects differ on the Jetson and 2 of 413 on the Pi 5, the same two:
  `kernel/tests/test_scheduler.c` (the test `test_idle_task_daif` is gone; tests are
  linked into the image and run only on request) and `kernel/sched/task.c`, where the
  13 differing instructions each load a source line number for a log call (comment
  edits moved the lines by 3).
- Every other object has the same instructions and relocations, and every other
  function the same size. Code linked after `test_scheduler.c` sits 128 bytes lower.
  The Rust runtime library is not among the objects compared; #1863 changes no file
  under `runtime/`.

So no boot, platform, timer, interrupt, scheduler or SMP instruction changed. Under
the rule the owner gave for #1714 (a change in the image, but not in that code: one
cold boot) one cold boot of the merged head was run on each board, 2026-12-27:

| Board | Result | Capture |
|---|---|---|
| jetson-nano-1 | session image of `4be0e7309` (sha256 `9a0d72c1681804fee05040db2f3387b8e959cde52d9266b7d356602f054c5367`), 56 s off, `Boot-mode : Coldboot`, `slmos>` after 34 s, 5 of 5 secondary CPUs, no `[ERROR]` line, `kernel status` `4be0e7309` | [`merged-head-cold-boot.txt`](merged-4be0e7309/jetson-nano-1/merged-head-cold-boot.txt), `check-before.txt` and `check-after.txt` (equal) |
| pi-5-2 | image of `4be0e7309` (sha256 `2e16954ae0e230730f34d4b462e71dc0632c2263bc2187415169874dbac3a865`, hashed on the card), `boot_test` 1 of 1 in 15.4 s, 3 of 3 secondary CPUs, only the known `pcie1` `[ERROR]` line, `kernel status` `4be0e7309`; card's kernel restored (`26495c0b...9090`) and booted once | [`merged-head-cold-boot-boot_test-run.txt`](merged-4be0e7309/pi-5-2/merged-head-cold-boot-boot_test-run.txt) |

The ten-boot series, `ubench` and `bench context` were not repeated on `4be0e7309`.
Whether the rule given for #1714 applies to this pull request is the owner's decision.
The commits after `4be0e7309` on the branch change files under `docs/` only.

## First round: `9d6c6c9fb`

The first round ran on 2026-12-26 before `3b0269c2d` existed, with `main` at
`d2940fd4e`. Its captures are in [`jetson-nano-1/`](jetson-nano-1/) and
[`pi-5-2/`](pi-5-2/) beside this page; lines in them that start with `# <time>` name
the labctl call whose output follows. It is superseded by the sections above and is
kept as a record:

- Tests: 14 of 14 on both boards from test kernels (the test did not yet check
  `PSTATE.SSBS`).
- `ubench`, three cold boots per board: system call 161.7 to 173.0 ns (Jetson) and
  413.7 to 436.5 ns (Pi 5); one-CPU round trip with 256 bytes 2150.3 to 2153.0 ns and
  3738.7 to 3755.1 ns.
- `bench context`, mean of 6: Jetson `main` 161.3 ns, branch 161.5 ns; Pi 5 `main`
  232.8 ns, branch 233.0 ns.
- Series: 10 of 10 on each board.
- Jetson boots: 18 (1 test kernel, 3 `ubench`, 3 `main`, 11 branch head). The release
  statement given to labctl said 19; 18 is the right count.
- Off times on the Jetson: two boots had less than the 45 s the project asks for after
  an OS poweroff. The first branch-head boot had 17 s; it is kept as
  [`head-short-off-not-counted.txt`](jetson-nano-1/head-short-off-not-counted.txt),
  counts for nothing, and that series was started again after it. `main` boot 2 had
  31 s; its two `bench context` runs were 162 and 161 ns.
- The Jetson test kernel was built while `docs/security.md` had an uncommitted edit,
  so its banner says `9d6c6c9fb-dirty`; no source file differed. The Pi 5 `ubench`
  image and test kernel were built at `3d8770440`, which differs from `9d6c6c9fb` in
  files under `docs/` only.
