# User copies, PAN, closed kernel level-1 table, speculation set-up: evidence (#1673)

Captures for stage 1 part (a) of [ADR 0019](../../adr/0019-user-mode-isolation.md)
([#1673](https://github.com/SLM-OS/SLM-Operating-System/issues/1673)), taken on
2026-12-26. What the code does is in
[`security.md`](../../security.md#user-memory-and-speculation); the tests are listed in
[`testing.md`](../../testing.md#user-copies-pan-and-speculation-set-up-1673).

MAC addresses and home-directory paths in the captures are replaced
(`scripts/check-evidence-scrub.py --fix`). Lines that start with `# <time>` were added
when the captures were split into files: the time is that of the lab host's session
record, the rest names the labctl call whose output follows.

## Images

| Image | Commit | Build | sha256 of `slmos.bin` |
|---|---|---|---|
| Jetson, branch head | `9d6c6c9fb` | `make kernel PLATFORM=JETSON_ORIN_NANO` | `0ad70442f4d9083a52ab0722837a78822d0b1722aa0517de04137a656c508b59` |
| Jetson, `ubench` | `9d6c6c9fb` | the same with `USER_BENCH=ON` | `2f53b8a6aff891331ded844fe678269ef8a1cbe91c340b4ec679f39c0549b2ab` |
| Jetson, `main` | `d2940fd4e` | `make kernel PLATFORM=JETSON_ORIN_NANO` | `0d931ad3856f20fe971ef88437d6b1cb8f079f28cfed17084740f08e6d7ce953` |
| Jetson, test kernel | `9d6c6c9fb-dirty` | `make kernel-test PLATFORM=JETSON_ORIN_NANO TEST_FILTER=<the 14 tests>` | not recorded in full (`a0cf6bc8d64078d0...`) |
| Pi 5, branch head | `9d6c6c9fb` | `make kernel PLATFORM=RASPI5` | `994338495244f354f900e48bd3b1447cfc9aad2f415e122a292858ace6de08a5` |
| Pi 5, `ubench` | `3d8770440` | the same with `USER_BENCH=ON` | `44c4c1a562e2c76dc59ed082b7bd34437604c6ee0c41403a5b7bb9f4450a4c30` |
| Pi 5, `main` | `d2940fd4e` | `make kernel PLATFORM=RASPI5` | `ee83c13a503ca0b3e16ef304e036b7181705b8d695176c48e43df42cd189e664` |
| Pi 5, test kernel | `3d8770440` | `make kernel-test PLATFORM=RASPI5 TEST_FILTER=<the 14 tests>` | `636981d3bdcb1a5fa919bb330b6711a8bbe2b65e2c4a59287fe9ec56a6aba1f9` |

`9d6c6c9fb` is the branch with `origin/main` (`d2940fd4e`) merged in. The commits after
it up to `3d8770440` change files under `docs/` only, so the code of every branch image
is that of `9d6c6c9fb`. The Jetson test kernel was built while `docs/security.md` had an
uncommitted edit, which is why its banner says `-dirty`; no source file differed.

## Boards

- **jetson-nano-1** (Jetson Orin Nano Super, Cortex-A78AE r0p1, 6 cores): every SLM-OS
  boot is a cold power-on boot of a session image, staged with
  `scripts/jetson-uefi-deploy.sh --session --no-reboot` from SD Linux, then `power_off`
  and `power_on` through labctl. `nvpmodel -q` on SD Linux read 25W before every boot
  ([`sd-linux-before.txt`](jetson-nano-1/sd-linux-before.txt)); the session did not
  change it. State before the runs: [`check-before.txt`](jetson-nano-1/check-before.txt);
  the same `--check` output was read after `--session-clear` at the end. jetson-nano-2
  was claimed by another session.
- **pi-5-2** (Raspberry Pi 5, Cortex-A76 r4p1, 4 cores): official 27 W supply, active
  cooler, fan at full speed in every run (SLM-OS does not control it, #1859). Images were
  written with `sdwire_update`; each boot is a labctl `boot_test` run (power cycle of the
  plug) or `power_on` after `power_off`. The card's kernel was put back at the end
  (`kernel_2712.img` sha256 `26495c0bdb1f38ff054e98a876f6b16b9267183346d51242c69c3bc8abb89090`)
  and booted once: [`restored-kernel-boot.txt`](pi-5-2/restored-kernel-boot.txt).

Jetson boots in this session: 18 (1 test kernel, 3 `ubench`, 3 `main`, 11 branch head).
The release statement given to labctl says 19; 18 is the right count.

**Off times on the Jetson.** The time between `power_off` and `power_on`, from the
`# <time>` lines: test kernel 53 s; `ubench` boots 56, 66 and 66 s; `main` boots 64,
**31** and 57 s; the ten series boots 69 to 78 s. Two boots had less than the 45 s the
project asks for after an OS poweroff. The first branch-head boot had 17 s: it is kept
as [`head-short-off-not-counted.txt`](jetson-nano-1/head-short-off-not-counted.txt),
counts for nothing, and the series was started again after it. `main` boot 2 had 31 s;
its two `bench context` runs (162 and 161 ns) are in the table below and are marked.

## The tests on QEMU and on both boards

`test_suite_uaccess` (14 tests) ran three ways:

| Where | How | Result | Capture |
|---|---|---|---|
| QEMU `virt` | `make test` (full suite, and filtered) | 14 of 14 pass | CI and the local run named in the pull request |
| jetson-nano-1 | test kernel, cold boot, tests run at boot | 14 of 14 pass | [`jetson-nano-1/test-kernel-cold-boot.txt`](jetson-nano-1/test-kernel-cold-boot.txt) |
| pi-5-2 | test kernel, cold boot, tests run at boot | 14 of 14 pass, `All test suites passed!` | [`pi-5-2/test-kernel-cold-boot.txt`](pi-5-2/test-kernel-cold-boot.txt) |

On the boards the tests ran from a test kernel at boot, not from a shell command. The
Pi 5 test kernel starts no shell: it stops after `All test suites passed!`, so its
`boot_test` call timed out waiting for `slmos>` and the board was powered off without a
`shutdown`. The `[ERROR]` lines in the two captures are the known `pcie1: link training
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

Each run takes one group of changes out of the tree and runs the 14 tests in QEMU
(`make test RUNTIME_TEST=OFF TEST_TIMEOUT=60 TEST_FILTER=<the 14 tests>`). Runs 1 to 5
were made at `5e54e4e39`, run 6 at `3d8770440`; the code the reverts touch is the same
in both. Every revert was undone afterwards.

| Run | Taken out | Tests that fail | Capture |
|---|---|---|---|
| 1 | `array_index_nospec()` returns the index unmasked; `cpu_security_init_this_cpu()` sets `SCTLR.SPAN` and clears `PSTATE.PAN`; `vmm_l1_closed` stays false; the `CSV3` refusal in `task_create_user()` is skipped | `test_nospec_index_mask`, `test_direct_user_read_faults_under_pan` ("a handler read user memory without the copy routines: PAN is not on"), `test_el0_bad_pointers_return_errors`, `test_kernel_l1_is_closed_after_the_first_process`, `test_cpu_security_on_every_cpu` ("SCTLR.SPAN is set"), `test_no_user_process_when_csv3_is_zero` ("a user process was created with CSV3 = 0") | [`qemu-1`](fix-proofs/qemu-1-pan-l1-csv3-mask.txt) |
| 2 | no `cpu_security_init_this_cpu()` on secondary CPUs; `SYS_RECV` acknowledges the message when its copy fails; `copy_from_user()` copies the length rounded down to 8; `strncpy_from_user()` returns the limit for a missing NUL | `test_copy_user_copies_every_length`, `test_strncpy_from_user`, `test_syscalls_refuse_bad_pointers`, `test_sys_recv_keeps_the_message_when_the_copy_faults`, `test_direct_user_read_faults_under_pan`, `test_el0_bad_pointers_return_errors`, `test_cpu_security_on_every_cpu` | [`qemu-2`](fix-proofs/qemu-2-secondary-init-recv-ack-copy-length-strncpy.txt) |
| 3 | `user_range_ok()` returns true; `user_copy_fixup()` returns false | `test_user_range_ok_bounds` fails; in `test_copy_user_refuses_ranges_outside_the_window` the kernel stops with a page-fault dump (write to `0x4000000000`) | [`qemu-3`](fix-proofs/qemu-3-no-fixup-no-range-check.txt) |
| 4 | `user_range_ok()` returns true | `test_user_range_ok_bounds` and `test_copy_user_refuses_ranges_outside_the_window` fail by assertion (expected -1, was 0); the kernel then stops in a later test | [`qemu-4`](fix-proofs/qemu-4-no-range-check.txt) |
| 5 | `CLEAR_BRANCH_HISTORY` removed from `el0_irq` | the build stops at `check-ubench-code: FAIL` ([build log](fix-proofs/build-5-el0-irq-without-history-loop.txt)); with that check skipped too, `test_el0_vectors_clear_the_branch_history` fails ("an EL0 vector does not clear the branch history") | [`qemu-5`](fix-proofs/qemu-5-el0-irq-without-history-loop.txt) |
| 6 | `user_copy_fixup()` returns false | the first four tests pass; in `test_copy_user_fault_returns_an_error` the kernel stops with a page-fault dump (read of `0x6000000000`, translation fault, in the copy routine) | [`qemu-6`](fix-proofs/qemu-6-no-fixup.txt) |

Runs 3, 4 and 6 end when `timeout` stops QEMU, because the kernel halts after the dump.

## `ubench`: system call and round trip

`USER_BENCH=ON` images, three cold boots per board, one `ubench` per boot. Since this
change the bench calls copy with the kernel's own `copy_from_user()` /
`copy_to_user()`, and the history loop runs on every entry from EL0, so every line
includes both. On the Jetson `clocks fixed` was set and `clocks` was read before and
after each run: mode `fixed`, 1728 MHz on every core, `emc` 3199 MHz, `gpc0clk`
1020 MHz, `0 clock changes since it was set`. The Pi 5 lines say `runs at 1499 MHz`.
Means in ns; the lines in bold decide the stop rule.

| Line | Limit | Jetson boot 1 | 2 | 3 | Pi 5 boot 1 | 2 | 3 |
|---|---|---|---|---|---|---|---|
| `null` | | 136.0 | 142.2 | 136.1 | 380.8 | 380.8 | 380.7 |
| **`+ handle, 16 bytes in`** | 600 | 161.9 | 168.3 | 161.7 | 420.8 | 413.7 | 413.7 |
| **`+ handle, 256 bytes in`** | 600 | 166.2 | 173.0 | 166.1 | 436.5 | 424.9 | 424.9 |
| `SYS_YIELD, none ready` | | 419.1 | 338.4 | 418.9 | 631.0 | 631.2 | 631.6 |
| **one CPU, 8 bytes, `receive + reply`** | 4000 | 1423.3 | 1424.1 | 1420.4 | 2477.7 | 2479.4 | 2478.8 |
| one CPU, 8 bytes, `reply_wait` | | 1251.3 | 1245.6 | 1232.3 | 2067.8 | 2085.0 | 2072.2 |
| **one CPU, 64 bytes, `receive + reply`** | 4000 | 1578.5 | 1580.2 | 1576.6 | 2771.2 | 2771.0 | 2771.2 |
| one CPU, 64 bytes, `reply_wait` | | 1407.3 | 1420.4 | 1410.4 | 2344.9 | 2342.7 | 2347.7 |
| **one CPU, 256 bytes, `receive + reply`** | 4000 | 2153.0 | 2150.7 | 2150.3 | 3738.7 | 3755.1 | 3752.7 |
| one CPU, 256 bytes, `reply_wait` | | 1970.0 | 1994.7 | 1973.9 | 3312.1 | 3325.7 | 3331.5 |
| two CPUs, 8 bytes, `receive + reply` | | 2841.7 | 2847.9 | 2840.7 | 4177.8 | 4176.4 | 4172.5 |
| two CPUs, 8 bytes, `reply_wait` | | 2861.0 | 2860.8 | 2861.9 | 4224.0 | 4233.3 | 4223.6 |
| two CPUs, 64 bytes, `receive + reply` | | 3111.3 | 3121.6 | 3104.0 | 4492.3 | 4494.4 | 4495.5 |
| two CPUs, 64 bytes, `reply_wait` | | 3098.4 | 3107.0 | 3098.6 | 4542.0 | 4541.2 | 4544.5 |
| two CPUs, 256 bytes, `receive + reply` | | 3744.9 | 3764.5 | 3769.9 | 5625.4 | 5624.5 | 5629.3 |
| two CPUs, 256 bytes, `reply_wait` | | 3753.9 | 3757.8 | 3752.0 | 5703.6 | 5698.7 | 5702.0 |

Every deciding line is within its limit, and none is within 5 % of it (570 ns and
3800 ns). The nearest is the Pi 5's round trip with 256 bytes: 3738.7 to 3755.1 ns,
6.1 to 6.5 % under the limit and 45 to 61 ns under the 5 % line. The same line was
3.53 µs in the [earlier series](../user-bench-1673/README.md), which modelled the
calls.

Captures: [`jetson-nano-1/ubench-boot-1.txt`](jetson-nano-1/ubench-boot-1.txt),
[`-2`](jetson-nano-1/ubench-boot-2.txt), [`-3`](jetson-nano-1/ubench-boot-3.txt);
[`pi-5-2/ubench-boot-1.txt`](pi-5-2/ubench-boot-1.txt),
[`-2`](pi-5-2/ubench-boot-2.txt), [`-3`](pi-5-2/ubench-boot-3.txt).

## `bench context`: `main` against the branch

Production images, two runs on each of three cold boots per side, same session, same
boards. Jetson with `clocks fixed` confirmed before and after as above; Pi 5 at
1500 MHz. Mean per run, ns:

| Board | Side | Boot 1 | Boot 2 | Boot 3 | Mean of 6 |
|---|---|---|---|---|---|
| jetson-nano-1 | `main` `d2940fd4e` | 164, 160 | 162, 161 (31 s off) | 161, 160 | 161.3 |
| jetson-nano-1 | branch `9d6c6c9fb` | 162, 162 | 161, 162 | 161, 161 | 161.5 |
| pi-5-2 | `main` `d2940fd4e` | 233, 233 | 233, 233 | 233, 232 | 232.8 |
| pi-5-2 | branch `9d6c6c9fb` | 234, 233 | 233, 233 | 233, 232 | 233.0 |

The branch runs are the first three boots of each board's series below. The two sides
overlap on both boards (Jetson 160 to 164 against 161 to 162; Pi 5 232 to 233 against
232 to 234).

Captures: `jetson-nano-1/main-bench-boot-{1,2,3}.txt`,
`jetson-nano-1/head-series-boot-{01,02,03}.txt`, `pi-5-2/main-bench-boot-{1,2,3}.txt`,
`pi-5-2/head-series-boot-{01,02,03}.txt`.

## Cold-boot series of the branch head

| Board | Boots that passed | How | Captures |
|---|---|---|---|
| jetson-nano-1 | 10 of 10 | session image, `--session --no-reboot`, `power_off`, 69 to 78 s off, `power_on`, `serial_capture` to `slmos>`, then `kernel status` | `jetson-nano-1/head-series-boot-01.txt` to `-10.txt` |
| pi-5-2 | 10 of 10 | `boot_test` with `runs=1`, ten calls, 15.0 to 16.4 s to the prompt, then `kernel status`, `shutdown`, `power_off` | `pi-5-2/head-series-boot-01.txt` to `-10.txt` |

Every boot reached `slmos>`, and `kernel status` gave `9d6c6c9fb` each time. The Jetson
boots print `Boot-mode : Coldboot`, bring up 5 of 5 secondary CPUs and print no
`[ERROR]` line. The Pi 5 boots print one `[ERROR]` line each, `pcie1: link training
timeout`, which is on the deploy skill's known-errors list. The pi-5-2 card held an
older `kernel_2712.img.prev` from before this session; it was left as found, and this
session's backup of the card's kernel used the name `kernel_2712.img.a19`, removed at
the end.
