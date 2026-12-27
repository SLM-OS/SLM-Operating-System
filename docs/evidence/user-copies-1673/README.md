# User copies, PAN, closed kernel level-1 table, speculation set-up: evidence (#1673)

Captures for stage 1 part (a) of [ADR 0019](../../adr/0019-user-mode-isolation.md)
([#1673](https://github.com/SLM-OS/SLM-Operating-System/issues/1673)), taken on
2026-12-26 and 2026-12-27 (UTC). What the code does is in
[`security.md`](../../security.md#user-memory-and-speculation); the tests are listed in
[`testing.md`](../../testing.md#user-copies-pan-and-speculation-set-up-1673).

MAC addresses and home-directory paths in the captures are replaced
(`scripts/check-evidence-scrub.py --fix`; the user name in a `-home-<user>-` directory
name was replaced by hand before the files were copied in).

**Five rounds.** The boards ran five times. Round 5 is the one on the final code and
the one the pull request rests on; round 3 has the `bench context` comparisons, which
were not repeated; rounds 1, 2 and 4 are kept as a record.

| Round | Head | `main` merged in | When (UTC) | What ran | Files |
|---|---|---|---|---|---|
| 1 | `9d6c6c9fb` | `d2940fd4e` | 2026-12-26 | the whole set | [`jetson-nano-1/`](jetson-nano-1/), [`pi-5-2/`](pi-5-2/) |
| 2 | `3b0269c2d` | `ac0ead9d3` | 2026-12-26 11:52 to 2026-12-27 03:26 | the whole set; then one boot per board of `4be0e7309` | [`head-3b0269c2d/`](head-3b0269c2d/), [`merged-4be0e7309/`](merged-4be0e7309/) |
| 3 | `35c9c2625` | `02eaf7c81` | 2026-12-27 10:24 to 12:34 | the whole set after the review fixes, with the three-arm `bench context` comparison on the Jetson and the `main` pair on the Pi 5 | [`final-35c9c2625/`](final-35c9c2625/) |
| 4 | `a224899e3` | `c3f351a5b` | 2026-12-27 12:57 to 14:10 | test kernels, `ubench` and the 10-boot series again, on pi-5-2 and jetson-nano-2 | [`final-a224899e3/`](final-a224899e3/) |
| 5 | `56eec80eb` | `391ff154e` | 2026-12-27 14:40 to 16:02 | test kernels, `ubench` and the 10-boot series again, on jetson-nano-1 and pi-5-2; the host checks and every fix-proof again | [`final-56eec80eb/`](final-56eec80eb/), [`fix-proofs/on-56eec80eb/`](fix-proofs/on-56eec80eb/) |

Rounds 4 and 5 exist because `main` moved twice while the boards were running:

- **Round 4.** #1897 (`c3f351a5b`) was merged into `main` at 12:22:47, after the
  Jetson's round-3 series had ended (12:16) and while the Pi 5's was running; `git log
  HEAD..origin/main` had been empty at the fetch before the round (12:06). #1897
  changes code in the image (`kernel/src/dtb.c`, `main.c`, `panic.c`, `kprintf.c`,
  `kernel/sched/smp.c`, `cpu_supervisor.c`), so it was merged into the branch as
  `a224899e3` and the test kernels, `ubench` and the series were run again on that
  head, with `HEAD..origin/main` empty at a fetch before each series (13:35:37 for the
  Jetson, 13:03:19 for the Pi 5). The Jetson of this round is jetson-nano-2:
  jetson-nano-1 was claimed by another session.
- **Round 5.** #1902 (`391ff154e`) was merged into `main` at 13:39:50, during the
  jetson-nano-2 series of round 4. It changes code in the image too
  (`kernel/src/component_runtime.c`, `kill_defer.c`, `model_preload.c`, `bg_task.c`,
  `shell_sys.c`, `lua_slm.c`, and `runtime/src/lib.rs` and `loader/registry.rs`), so it was merged into the branch as
  `31a8f602d`, and the whole set except the `bench context` comparisons ran again.
  The images are built from `56eec80eb`, which is `31a8f602d` plus the evidence files
  of rounds 3 and 4 (`docs/` only): the build stamp marks an image `-dirty` when any
  file of the tree is uncommitted, so the evidence was committed first.
  `HEAD..origin/main` was empty at each fetch of the round: 14:56:37, 15:15:23 (before
  the Jetson series), 15:45:01 (after it), 15:54:52 (before the Pi 5 series) and
  16:00:44 (after it) ([`jetson-nano-1/fetch-records.txt`](final-56eec80eb/jetson-nano-1/fetch-records.txt),
  [`pi-5-2/fetch-records.txt`](final-56eec80eb/pi-5-2/fetch-records.txt)).

`a224899e3` differs from `35c9c2625`, and `31a8f602d` from `a224899e3`, only by the
merge of `main`: the branch changed no code of its own in between. **The `bench
context` comparisons were not repeated in rounds 4 and 5**: the three Jetson arms and
the Pi 5 pair are round 3's, each side built from `35c9c2625` or the `main` it had
merged. Rounds 4 and 5 each ran `bench context` twice on the first series boot of the
head, as a check that the figure had not moved.

Board runs made between rounds 2 and 3 that count for nothing:

- pi-5-2 ran the whole set on `afb2e0a85` and again on `0b2d75678` (2026-12-27, both
  10 of 10, `ubench` within the limits: one-CPU round trip with 256 bytes 3718.9,
  3644.7 and 3720.1 ns on `0b2d75678`). The first was made before a check that `main`
  had moved; CI then failed on `afb2e0a85` (two `BUILD_TYPE=Debug` jobs, the checker
  fix `e432fbb35`), and `main` moved again after the second. Their captures are not
  committed.
- jetson-nano-1 booted test kernel A of `53dffc76d` once (round 3's first boot). Two
  tests failed, both faults of the tests after #1901 (`02eaf7c81`) had come in with the
  merge: two filler tasks had the same name, which #1876 no longer allows, and a
  blocked state was read once instead of between ticks. `35c9c2625` fixes the tests
  (no kernel code); the boot is kept as
  [`superseded-53dffc76d-testA.txt`](final-35c9c2625/jetson-nano-1/boots/superseded-53dffc76d-testA.txt).
  That merge had not been followed by a `make test` before the board was used, which
  would have shown both.

The sections from [Images](#images) on describe round 2 and were written for it; they
are superseded by the next sections where the two overlap.

## Final rounds: what ran and where the files are

Round 3 ([`final-35c9c2625/`](final-35c9c2625/)), round 4
([`final-a224899e3/`](final-a224899e3/)) and round 5
([`final-56eec80eb/`](final-56eec80eb/)) have the same layout (the Jetson directory
of round 4 is `jetson-nano-2/`):

- `images.sha256`: the sha256 of every board image of the round.
- `jetson-nano-1/boots/`: the console of each SLM-OS boot, cut out of one background
  capture of the whole session (`serial_capture_start`; the SD Linux boots in between
  are left out), from the first line of the firmware (`MB1`) to the last line before
  the next power-on. The shell commands and their output are in it, `kernel status`
  included. `jetson-nano-1/deploy/` has the output of the staging script for the same
  boot, each line with its UTC time: `nvpmodel -q`, then
  `scripts/jetson-uefi-deploy.sh --session --no-reboot`, then the wait for ping to
  stop. `check-before.txt`, `session-clear.txt` and `check-after.txt` are the board's
  boot state before the first staging and after the last clean-up.
- `pi-5-2/console.txt`: the whole session's console from one background capture.
  `boot_test-call1/` to `-call3/` hold the file `boot_test` wrote for each of its runs
  and its result lines.
- `labctl-calls.txt` in each board directory: every labctl call on the board and every
  shell command that named the board, in order, with the result as the session
  recorded it. Claims, `record_change`, power calls, card writes and hashes, `boot_test`
  and the release statement are in full; console text returned by `serial_capture`
  and `serial_send` is cut after 700 characters, because the capture files have it.
  Calls issued in one message have the same two times (the message's), so the log
  gives the order of the calls and not the time of each.
- `final-a224899e3/host/` and `final-56eec80eb/host/`: the output of `make test`,
  `make test-user-copies`, `make test-sched-wake`, `make check-braces` and `make test
  PLATFORM=X86_64` on that head, and the lines of the QEMU console that name the tests
  of this change.
- `final-56eec80eb/jetson-nano-1/uncounted-dirty-image/`: two boots of round 5 that do
  not count (see [Boards of the final rounds](#boards-of-the-final-rounds)).

### Images of the final rounds

| Image | Round 3 commit | Rounds 4 and 5 | Build |
|---|---|---|---|
| default image ("head") | `35c9c2625` | `a224899e3`, `56eec80eb` | `make kernel PLATFORM=<board>` |
| `ubench` | `35c9c2625` | `a224899e3`, `56eec80eb` | the same with `USER_BENCH=ON` |
| test kernel A | `35c9c2625` | `a224899e3`, `56eec80eb` | `make kernel-test PLATFORM=<board> TEST_FILTER=<the first 16 tests> TEST_REPEAT=1` |
| test kernel B | `35c9c2625` | `a224899e3`, `56eec80eb` | the same with the last 4 tests |
| `main` | `02eaf7c81` | not run | `make kernel PLATFORM=<board>` in a worktree of `main` |
| arm 3 (Jetson) | `8b0175b8a` | not run | `35c9c2625` with [`arm3-no-kernel-ssbs-clear.diff`](final-35c9c2625/arm3-no-kernel-ssbs-clear.diff): a local commit, never pushed |

A test filter holds 16 names, and the suite has 20 tests, hence two test kernels. The
digests are in [`final-35c9c2625/images.sha256`](final-35c9c2625/images.sha256),
[`final-a224899e3/images.sha256`](final-a224899e3/images.sha256) and
[`final-56eec80eb/images.sha256`](final-56eec80eb/images.sha256). On the Pi 5 every
image was hashed on the card (`sdwire_hash`) after it was written and before it was
booted, and the digest equals the file's (`labctl-calls.txt`). On the Jetson the
staging script compares the file on the ESP with the image before it sets BootNext
(`esp: EFI/SLMOS/SESSION.efi sha256=` in each `deploy/` file), and `kernel status` gave
the commit on every boot.

### Boards of the final rounds

- **jetson-nano-1** (rounds 3 and 5): every SLM-OS boot is a cold power-on boot of a session image:
  staged from SD Linux with `scripts/jetson-uefi-deploy.sh --session --no-reboot`
  (which shuts SD Linux down), then `power_off`, a 48 s `serial_capture` with no
  pattern as the wait, `power_on`, and a capture to `slmos>`. The off time is
  therefore at least 48 s on every boot; the exact figure is not in the log (see
  `labctl-calls.txt` above). The firmware prints `Boot-mode : Coldboot` on each. The
  prompt came 34 or 35 s after `power_on` (the capture's own figure). After each boot
  the board went back to SD Linux with `power_cycle` from the running SLM-OS.
  - Round 3: one claim, 10:24:35 to 12:16:59. 22 SLM-OS boots: the superseded test
    kernel A, test kernels A and B, 3 `ubench`, 9 for the three arms, 7 more of the
    head. `nvpmodel -q` read `25W` (mode 1) at each of the 22 stagings (one reading in
    each `deploy/` file) and once more at the end (`check-after.txt`): 23 readings.
    `check-before.txt` and `check-after.txt` are equal: `SLMOS.efi`
    `2344cca7bd49a259`, BootOrder `0002,0001,0008,0007,000A,0009,0000,000B,000C`,
    `Boot000D* SLM-OS NVMe`, no BootNext, no session file or entry.
  - Round 5: one claim, 14:40:30 to 15:45. Custody showed three other holders since
    round 3; the board matched the last fingerprint. 17 SLM-OS boots: two that do not
    count (next item), then test kernels A and B, 3 `ubench` and the 10 of the series.
    The wait between `power_off` and `power_on` was a 48 s capture again; 49.6 to
    53.6 s passed from the `power_off` result to the `power_on` call on the 15 counted
    boots, by the call log's times (the strict lower bound, from the result of
    `power_off` to the start of the wait's end, is 48.1 s; an earlier version of this
    file said "46 to 53 s", which the log does not support). The prompt came
    33.6 to 33.8 s after `power_on` on the series boots. `nvpmodel -q` read `25W` at
    each of the 17 stagings and in `check-before.txt` and `check-after.txt`: 19
    readings. The two check files are equal (14:40:36 and 15:44:56) and equal to
    round 3's: `SLMOS.efi` `2344cca7bd49a259`, the same BootOrder and entry, no
    BootNext, no session file or entry (`session-clear.txt`, 15:44:52).
  - **Two boots of round 5 that do not count.** The first images of the round were
    built while the evidence files of rounds 3 and 4 were still uncommitted, so their
    stamp read `31a8f602d-dirty`. Test kernels A and B of that build were booted once
    each (16 of 16 and 4 of 4) before the stamp was noticed in `kernel status`. The
    code is the same as `56eec80eb`'s, but a `-dirty` image does not name a commit, so
    the evidence was committed, all eight images were built again and the round
    started over. The two boots are kept in
    [`uncounted-dirty-image/`](final-56eec80eb/jetson-nano-1/uncounted-dirty-image/).
    The second of them was powered on about 29 s after SD Linux had shut down, under
    the 45 s the project asks for after an OS poweroff; it booted.
- **jetson-nano-2** (round 4): the same cold boots of a session image, 15 of them:
  SD Linux reached through the firmware's boot menu (F11), the image staged with
  `--session --no-reboot`, `power_off`, a capture of at least 45 s as the wait,
  `power_on`, capture to `slmos>` (41.2 to 43 s after `power_on`). One claim,
  13:18:26 to 14:10. `nvpmodel -q` read `25W` at each of the 15 stagings and in the
  two check files: 17 readings. The board's own image was not replaced. Its boot
  state differs from the deploy skill's table in two accepted ways (owner,
  2026-12-27): a 10-entry BootOrder `0009,0001,0008,0007,0003,0005,0002,0004,0000,0006`
  and an `SLMOS.efi.prev` on the ESP. Both were found so, left so and named in the
  release statement (`SLMOS.efi` `96acf75bb19ad09e`, `SLMOS.efi.prev`
  `b56eb010c6ec4785`); `check-before.txt` and `check-after.txt` are equal. The board
  was used before the owner's acceptance of that state had arrived; it was found off
  and left off.
- **pi-5-2**: official 27 W supply, active cooler, fan at full speed (#1859). Images
  were written with `sdwire_update`; the card's kernel was kept under the name
  `kernel_2712.img.adr0019` and put back at the end
  (`26495c0bdb1f38ff054e98a876f6b16b9267183346d51242c69c3bc8abb89090`, hashed after the
  rename; `config.txt` `b72050f2…68b4` unchanged). The first boot of each image is a
  `power_on`; later boots of the same image are `power_cycle` or `boot_test` runs.
  **Off times:** a `power_cycle` and a `boot_test` run keep the plug off for 5 s,
  labctl's value for this board. Before the first boot of an image the board was off
  for the card write, the hash and, in round 4, a 22 s wait (about 40 s in all); in
  round 3 test kernel A was powered on about 17 s after its card write. The 45 s rule
  is the Jetson's (after an OS poweroff); nothing in the project sets an off time for
  a Pi 5, and none of these boots is claimed to have had 45 s. In round 4 SLM-OS was
  shut down with `shutdown` before every card write; in round 3 the test kernels were
  cut off without it.
  - Round 3: claim 12:17:17 to 12:34. Custody showed another holder since this task's
    last claim (`claude-code-sshd-prereq-1518`); the card matched the last fingerprint.
  - Round 4: claim 12:57:54 to 13:09:43; custody showed no activity since round 3.
  - Round 5: claim 15:45:29 to 16:02; custody showed no activity since round 4. The
    card's kernel and `config.txt` hashed as above before and after. Off times of
    this round: at least 45 s before the first boot of each of the four images (the
    card write, a 40 s wait and the hash; 22 s, the hash and 20 s for the first), 20
    and 21 s for the second and third `ubench` boots (`power_cycle` with that delay),
    5 s for the nine `boot_test` runs. SLM-OS was shut down with `shutdown` before
    every card write. `kernel_2712.img.prev` and `kernel_2712.img.pre-stab`, two older
    files on the card that are not this task's, were left as found (accepted by the
    owner, 2026-12-27) and are named with their hashes in the release statement.

### The tests on QEMU and on both boards

`test_suite_uaccess` has 20 tests since the review fixes (14 before).

| Where | How | Result | Capture |
|---|---|---|---|
| QEMU `virt` | full `make test` of `a224899e3`, 2026-12-27 12:57:45 to 13:08:08, exit status 0 | 20 of 20 pass, `All test suites passed!` | [`make-test.log`](final-a224899e3/host/make-test.log), [`qemu-make-test-console-excerpt.txt`](final-a224899e3/host/qemu-make-test-console-excerpt.txt) |
| QEMU `virt` | full `make test` of `56eec80eb`, 15:04:27 to 15:18:54, exit status 0 | 20 of 20 pass, `All test suites passed!` | [`make-test.log`](final-56eec80eb/host/make-test.log) |
| QEMU `virt` | full `make test` of `725ddacc1` ([after `main` moved again](#after-main-moved-again-725ddacc1)), 16:29:08 to 16:42:53, exit status 0 | 20 of 20 pass, `All test suites passed!` | [`make-test.log`](merged-725ddacc1/host/make-test.log), [`qemu-make-test-console-excerpt.txt`](merged-725ddacc1/host/qemu-make-test-console-excerpt.txt) |
| jetson-nano-1, round 3 | test kernels A and B, one cold boot each | 16 of 16 and 4 of 4 | [`b01-testA.txt`](final-35c9c2625/jetson-nano-1/boots/b01-testA.txt), [`b02-testB.txt`](final-35c9c2625/jetson-nano-1/boots/b02-testB.txt) |
| jetson-nano-2, round 4 | the same | 16 of 16 and 4 of 4 | [`b01-testA.txt`](final-a224899e3/jetson-nano-2/boots/b01-testA.txt), [`b02-testB.txt`](final-a224899e3/jetson-nano-2/boots/b02-testB.txt) |
| jetson-nano-1, round 5 | the same | 16 of 16 and 4 of 4, `All test suites passed!` twice | [`b01-testA.txt`](final-56eec80eb/jetson-nano-1/boots/b01-testA.txt), [`b02-testB.txt`](final-56eec80eb/jetson-nano-1/boots/b02-testB.txt) |
| pi-5-2, round 3 | test kernels A and B, one cold boot each | 16 of 16 and 4 of 4 | [`console.txt`](final-35c9c2625/pi-5-2/console.txt) |
| pi-5-2, round 4 | the same | 16 of 16 and 4 of 4, `All test suites passed!` twice | [`console.txt`](final-a224899e3/pi-5-2/console.txt) |
| pi-5-2, round 5 | the same | 16 of 16 and 4 of 4, `All test suites passed!` twice | [`console.txt`](final-56eec80eb/pi-5-2/console.txt) |

On the boards the tests ran from a test kernel at boot, not from a shell command. The
`[ERROR]` lines in those boots are the ones the tests cause on purpose, listed in
[`testing.md`](../../testing.md#user-copies-pan-and-speculation-set-up-1673) and in the
deploy skill's known-errors list (`refused, a CPU is not fit for user processes`, twice
per constructor test), plus the Pi 5's known `pcie1: link training timeout` (#1622).
Test kernel A prints no `[ERROR]` line on the Jetson; test kernel B prints 20 on the
Jetson and 16 on the Pi 5 (plus `pcie1`), the same lines in rounds 4 and 5.

Lines of the default images that show the set-up (every series boot prints them):

| | jetson-nano-1 | pi-5-2 | QEMU test kernel |
|---|---|---|---|
| `cpu-security:` per CPU | 6 of 6: `CSV3=1 CSV2=1 PAN=2 SSBS=1 history 32 rounds` | 4 of 4: `MIDR 0x414fd0b1 (part 0xd0b r4p1) CSV3=1 CSV2=1 PAN=2 SSBS=1 history 24 rounds` | |
| Kernel level-1 slots in use before the first user process | 43 of 256 | 40 of 256 | 37 of 256 |
| Late mappings named in that block | firmware DTB (slot 9), boot models (slots 7 and 8), PCIe C8 configuration window at `0x2a000000` (slot 0), PCIe C8 BAR window at `0x3528000000` (slot 212) | firmware DTB (slot 0), PCIe root complex at `0x1000120000` (slot 64) | firmware DTB (slot 1), PCIe configuration window alias (slot 255) |

### `ubench`: system call and round trip (final rounds)

`USER_BENCH=ON` images, three cold boots per board and round, one `ubench` per boot.
On the Jetson `clocks fixed` was set before the run and `clocks` read before and after
it: mode `fixed`, 1728 MHz on every core, `emc` 3199 MHz, `gpc0clk` 1020 MHz, `0 clock
changes since it was set` (in each boot file). The Pi 5's `ubench` prints its own
clock line, `CPU 1 runs at 1499 MHz` or `1500 MHz`. Means in ns; the lines in bold
decide the stop rule.

Round 5, `56eec80eb`, the final code (jetson-nano-1 and pi-5-2):

| Line | Limit | Jetson boot 1 | 2 | 3 | Pi 5 boot 1 | 2 | 3 |
|---|---|---|---|---|---|---|---|
| `null` | | 135.4 | 135.0 | 134.8 | 381.4 | 381.5 | 382.4 |
| **`+ handle, 16 bytes in`** | 600 | 161.9 | 162.3 | 161.9 | 424.8 | 424.9 | 424.9 |
| **`+ handle, 256 bytes in`** | 600 | 166.4 | 166.7 | 166.1 | 437.7 | 446.6 | 440.4 |
| `SYS_YIELD, none ready` | | 332.7 | 347.7 | 268.0 | 592.1 | 592.1 | 593.0 |
| **one CPU, 8 bytes, `receive + reply`** | 4000 | 1464.4 | 1449.5 | 1429.9 | 2429.6 | 2439.1 | 2433.3 |
| one CPU, 8 bytes, `reply_wait` | | 1272.7 | 1266.8 | 1259.7 | 2016.1 | 2001.8 | 1999.1 |
| **one CPU, 64 bytes, `receive + reply`** | 4000 | 1596.6 | 1604.2 | 1604.5 | 2717.9 | 2729.0 | 2728.1 |
| one CPU, 64 bytes, `reply_wait` | | 1443.5 | 1434.0 | 1437.7 | 2286.9 | 2287.7 | 2287.7 |
| **one CPU, 256 bytes, `receive + reply`** | 4000 | 2158.5 | 2180.8 | 2151.2 | 3641.2 | 3703.3 | 3660.2 |
| one CPU, 256 bytes, `reply_wait` | | 2000.0 | 1999.4 | 2003.1 | 3206.6 | 3249.7 | 3244.4 |
| two CPUs, 8 bytes, `receive + reply` | | 2780.8 | 2780.2 | 2776.6 | 4080.6 | 4092.2 | 4077.9 |
| two CPUs, 8 bytes, `reply_wait` | | 2770.3 | 2774.8 | 2772.8 | 4101.8 | 4107.2 | 4108.0 |
| two CPUs, 64 bytes, `receive + reply` | | 3043.0 | 3047.7 | 3037.8 | 4392.3 | 4407.0 | 4402.0 |
| two CPUs, 64 bytes, `reply_wait` | | 3033.9 | 3037.6 | 3037.1 | 4429.2 | 4422.6 | 4435.5 |
| two CPUs, 256 bytes, `receive + reply` | | 3761.6 | 3770.6 | 3785.1 | 5524.0 | 5548.2 | 5538.3 |
| two CPUs, 256 bytes, `reply_wait` | | 3687.1 | 3687.0 | 3687.8 | 5591.5 | 5590.5 | 5591.8 |

Round 4, `a224899e3` (jetson-nano-2 and pi-5-2):

| Line | Limit | Jetson boot 1 | 2 | 3 | Pi 5 boot 1 | 2 | 3 |
|---|---|---|---|---|---|---|---|
| `null` | | 135.2 | 135.7 | 135.4 | 381.6 | 381.5 | 381.5 |
| **`+ handle, 16 bytes in`** | 600 | 161.6 | 161.9 | 161.4 | 424.9 | 424.8 | 424.9 |
| **`+ handle, 256 bytes in`** | 600 | 166.5 | 166.7 | 166.8 | 446.6 | 438.2 | 439.7 |
| `SYS_YIELD, none ready` | | 347.9 | 348.4 | 347.8 | 589.4 | 589.1 | 588.0 |
| **one CPU, 8 bytes, `receive + reply`** | 4000 | 1482.3 | 1455.5 | 1451.8 | 2428.0 | 2428.1 | 2429.1 |
| one CPU, 8 bytes, `reply_wait` | | 1271.9 | 1274.1 | 1274.0 | 2019.4 | 2015.7 | 2016.4 |
| **one CPU, 64 bytes, `receive + reply`** | 4000 | 1622.3 | 1607.8 | 1615.4 | 2727.9 | 2673.5 | 2720.4 |
| one CPU, 64 bytes, `reply_wait` | | 1443.3 | 1436.2 | 1448.3 | 2287.7 | 2287.8 | 2234.7 |
| **one CPU, 256 bytes, `receive + reply`** | 4000 | 2189.4 | 2172.4 | 2169.7 | 3663.3 | 3695.8 | 3695.6 |
| one CPU, 256 bytes, `reply_wait` | | 2004.9 | 2002.4 | 2017.7 | 3247.3 | 3253.6 | 3205.6 |
| two CPUs, 8 bytes, `receive + reply` | | 2782.6 | 2779.0 | 2776.8 | 4087.5 | 4085.1 | 4091.0 |
| two CPUs, 8 bytes, `reply_wait` | | 2772.0 | 2771.0 | 2775.2 | 4106.8 | 4110.2 | 4109.9 |
| two CPUs, 64 bytes, `receive + reply` | | 3049.3 | 3034.3 | 3034.3 | 4399.1 | 4399.9 | 4406.5 |
| two CPUs, 64 bytes, `reply_wait` | | 3039.4 | 3031.0 | 3026.6 | 4424.7 | 4423.2 | 4425.4 |
| two CPUs, 256 bytes, `receive + reply` | | 3709.0 | 3722.8 | 3772.6 | 5545.4 | 5531.6 | 5534.7 |
| two CPUs, 256 bytes, `reply_wait` | | 3684.4 | 3679.4 | 3683.6 | 5589.0 | 5582.4 | 5583.0 |

Round 3, `35c9c2625`:

| Line | Limit | Jetson boot 1 | 2 | 3 | Pi 5 boot 1 | 2 | 3 |
|---|---|---|---|---|---|---|---|
| `null` | | 135.8 | 135.1 | 135.1 | 380.4 | 380.2 | 382.7 |
| **`+ handle, 16 bytes in`** | 600 | 161.3 | 161.2 | 161.6 | 413.7 | 413.7 | 413.7 |
| **`+ handle, 256 bytes in`** | 600 | 165.1 | 166.4 | 166.6 | 425.7 | 428.3 | 425.1 |
| `SYS_YIELD, none ready` | | 347.7 | 265.6 | 199.9 | 587.4 | 587.3 | 585.9 |
| **one CPU, 8 bytes, `receive + reply`** | 4000 | 1464.3 | 1484.4 | 1460.4 | 2453.7 | 2453.6 | 2453.6 |
| one CPU, 8 bytes, `reply_wait` | | 1264.6 | 1284.0 | 1299.1 | 2038.0 | 2036.7 | 2035.4 |
| **one CPU, 64 bytes, `receive + reply`** | 4000 | 1620.4 | 1646.9 | 1621.4 | 2731.3 | 2735.1 | 2733.9 |
| one CPU, 64 bytes, `reply_wait` | | 1429.4 | 1441.6 | 1470.5 | 2303.2 | 2307.8 | 2307.2 |
| **one CPU, 256 bytes, `receive + reply`** | 4000 | 2187.9 | 2200.3 | 2171.3 | 3710.2 | 3684.7 | 3636.4 |
| one CPU, 256 bytes, `reply_wait` | | 1998.7 | 2008.7 | 2037.9 | 3268.3 | 3269.7 | 3268.4 |
| two CPUs, 8 bytes, `receive + reply` | | 2783.2 | 2780.7 | 2777.8 | 4088.5 | 4072.7 | 4069.1 |
| two CPUs, 8 bytes, `reply_wait` | | 2785.2 | 2780.5 | 2778.6 | 4105.7 | 4101.4 | 4101.7 |
| two CPUs, 64 bytes, `receive + reply` | | 3044.8 | 3045.4 | 3055.9 | 4410.2 | 4390.4 | 4390.8 |
| two CPUs, 64 bytes, `reply_wait` | | 3046.9 | 3048.4 | 3043.3 | 4430.2 | 4429.5 | 4421.3 |
| two CPUs, 256 bytes, `receive + reply` | | 3735.1 | 3722.4 | 3735.3 | 5544.2 | 5517.6 | 5517.9 |
| two CPUs, 256 bytes, `reply_wait` | | 3694.7 | 3688.6 | 3681.9 | 5579.5 | 5575.5 | 5573.6 |

**Stop rule.** Every deciding line of the three rounds is within its limit (0.6 µs
for a system call, 4 µs for a one-CPU round trip), and none is within 5 % of it (570 ns
and 3800 ns); `ubench` printed `[stop rule] limit ...: within` on all five deciding
lines of all 18 runs. The nearest is the Pi 5's round trip with 256 bytes: 3641.2 to
3703.3 ns in round 5 (7.4 to 9.0 % under the limit, 97 to 159 ns under the 5 % line),
3663.3 to 3695.8 ns in round 4 and 3636.4 to 3710.2 ns in round 3. The Jetson's
largest deciding figure is 2200.3 ns (round 3; 2180.8 ns in round 5). The two-CPU
round trips have no limit.

**Planning values.** The stop rule's limits are not the ADR's planning values, and
the Pi 5 does not keep to all of those. The Pi 5 against the planning values of
[ADR 0019](../../adr/0019-user-mode-isolation.md#cost-basis):

| Figure | Planning value | Pi 5, round 5 (final code) | Pi 5, round 4 | Pi 5, round 3 |
|---|---|---|---|---|
| System call, 16 / 256 bytes | 0.4 µs | 0.425 / 0.438 to 0.447 µs: above | 0.425 / 0.438 to 0.447 µs: above | 0.414 / 0.425 to 0.428 µs: above |
| Round trip, one CPU, 64 bytes | 2.7 µs | 2.718 to 2.729 µs: above | 2.674 to 2.728 µs: above on two boots of three | 2.731 to 2.735 µs: above |
| Round trip, one CPU, 256 bytes | 3.6 µs | 3.641 to 3.703 µs: above | 3.663 to 3.696 µs: above | 3.636 to 3.710 µs: above |
| Round trip, two CPUs, 64 bytes | 4.4 µs | 4.392 to 4.407 µs: above on two boots of three | 4.399 to 4.407 µs: at the value, above on one boot | 4.390 to 4.410 µs: above on one boot |
| Round trip, two CPUs, 256 bytes | 5.6 µs | 5.524 to 5.548 µs: within | 5.532 to 5.545 µs: within | 5.518 to 5.544 µs: within |

Whether the costs the ADR derives from the planning values stand is with the owner;
the ADR has two dated notes with the round-5 figures (under the stop rule and under
its cost table) and is otherwise unchanged. The Jetson at `clocks fixed` is under every
planning value in all three rounds (its largest figures: 0.167 µs for a system call,
1.647 and 2.200 µs on one CPU, 3.056 and 3.785 µs across CPUs).

The Pi 5's system call with 16 bytes reads 413.7 ns on all three boots of round 3 and
424.8 to 424.9 ns on all six boots of rounds 4 and 5. Round 3's image and round 4's
differ only by #1897, which does not touch the system-call path; no cause was looked
for. A changed code layout has moved benchmark figures by this much before
([`context-switch.md`](../../perf/context-switch.md)).

Captures: round 5 [`b03-ubench1.txt`](final-56eec80eb/jetson-nano-1/boots/b03-ubench1.txt),
[`b04-ubench2.txt`](final-56eec80eb/jetson-nano-1/boots/b04-ubench2.txt),
[`b05-ubench3.txt`](final-56eec80eb/jetson-nano-1/boots/b05-ubench3.txt) and
[`pi-5-2/console.txt`](final-56eec80eb/pi-5-2/console.txt); round 4
[`b03-ubench1.txt`](final-a224899e3/jetson-nano-2/boots/b03-ubench1.txt),
[`b04-ubench2.txt`](final-a224899e3/jetson-nano-2/boots/b04-ubench2.txt),
[`b05-ubench3.txt`](final-a224899e3/jetson-nano-2/boots/b05-ubench3.txt) and
[`pi-5-2/console.txt`](final-a224899e3/pi-5-2/console.txt); round 3 [`b03-ubench1.txt`](final-35c9c2625/jetson-nano-1/boots/b03-ubench1.txt),
[`b04-ubench2.txt`](final-35c9c2625/jetson-nano-1/boots/b04-ubench2.txt),
[`b05-ubench3.txt`](final-35c9c2625/jetson-nano-1/boots/b05-ubench3.txt) and
[`pi-5-2/console.txt`](final-35c9c2625/pi-5-2/console.txt).

### `bench context` on the Jetson: three arms (round 3)

Round 2 read the branch 2.2 ns above `main` on the Jetson and gave no cause. Round 3
measured three images in one session on jetson-nano-1, interleaved: one cold boot of
each arm, then the next round of three, three times. On each boot: `clocks fixed`,
`clocks`, `bench context` twice, `clocks` again (mode `fixed`, 1728 MHz on every core,
`0 clock changes since it was set`, in each boot file). Mean per run, ns:

| Arm | Image | Boot 1 (runs 1, 2) | Boot 2 | Boot 3 | Mean of 6 | Range |
|---|---|---|---|---|---|---|
| 1 | `main` `02eaf7c81` | 162, 160 | 166, 162 | 162, 161 | 162.2 | 160 to 166 |
| 2 | head `35c9c2625` | 162, 161 | 162, 161 | 163, 163 | 162.0 | 161 to 163 |
| 3 | head without the `PSTATE.SSBS` clearing for kernel code (`8b0175b8a`) | 163, 161 | 161, 162 | 160, 160 | 161.2 | 160 to 163 |

Boot order: `main` 1, head 1, arm 3 1, `main` 2, head 2, arm 3 2, `main` 3, head 3,
arm 3 3 (files `b06` to `b14`, in that order).

What it shows: the three arms overlap. The head is 0.2 ns under `main`, and arm 3 is
0.8 ns under the head, with every arm's range inside 160 to 166 ns. Round 2's +2.2 ns
is not reproduced with interleaved boots. What 6 runs on 3 boots per arm support: the
difference between the head and `main` is −0.2 ns, with a 95 % interval of roughly
±2 to ±3 ns (the tool prints whole nanoseconds, and the largest difference between
two runs of one arm is 6 ns, in `main`). So the arms are not told apart, and a cost
of 2 to 3 ns, of turning speculative store bypass off for kernel code or of the
branch as a whole, is not excluded by this measurement. Round 2 had run all
branch boots first and all `main` boots after them, with the first run after `clocks
fixed` reading high on each branch boot; that order is the likeliest source of its
difference, and it is not shown. The design is unchanged.

### `bench context` on the Pi 5: `main` against the head (round 3)

Default images, alternating cold boots (`main` 1, head 1, `main` 2, head 2, `main` 3,
head 3), two runs per boot. The default image prints no clock line; the board runs at
1500 MHz when idle (the `ubench` image's line above). Mean per run, ns:

| Side | Boot 1 | Boot 2 | Boot 3 | Mean of 6 |
|---|---|---|---|---|
| `main` `02eaf7c81` | 234, 235 | 236, 236 | 235, 235 | 235.2 |
| head `35c9c2625` | 238, 236 | 237, 236 | 235, 235 | 236.2 |

The head reads 1.0 ns (0.4 %) above `main`; the ranges are 234 to 236 and 235 to 238.
`main` was not run in rounds 4 and 5. The first series boot of the head read, in two
runs each: on the Pi 5 235 and 235 ns in round 4 and 235 and 235 ns in round 5
([`console.txt`](final-56eec80eb/pi-5-2/console.txt)); on the Jetson, under `clocks
fixed`, 160 and 159 ns on jetson-nano-2 in round 4 and 161 and 159 ns on jetson-nano-1
in round 5 ([`b06-series1.txt`](final-56eec80eb/jetson-nano-1/boots/b06-series1.txt)).

### Cold-boot series of the head (final rounds)

| Board | Round | Boots that passed | How |
|---|---|---|---|
| jetson-nano-1 | 5, `56eec80eb` | 10 of 10 | 2026-12-27 15:16 to 15:45: ten session images staged one after the other (`b06` to `b15`; staging at 15:16:09, 15:19:11, 15:22:01, 15:24:52, 15:27:42, 15:30:35, 15:33:25, 15:36:17, 15:39:09 and 15:41:59 in the `deploy/` files), each `power_off`, a 48 s wait, `power_on`, capture to `slmos>` (33.6 to 33.8 s after `power_on`), `kernel status`, `power_cycle` back to SD Linux; boot 1 also ran `clocks fixed` and `bench context` twice |
| pi-5-2 | 5, `56eec80eb` | 10 of 10 | 2026-12-27 15:55 to 16:00: boot 1 by `power_on` after the card write (`kernel status`, `bench context` twice), then `boot_test` with `runs=3` and `stop_on_failure`, three calls (15.6, 15.8, 16.0; 15.5, 16.2, 15.5; 15.8, 15.8, 15.7 s to the prompt), each call's files scanned before the next; `kernel status` again after boot 10 |
| jetson-nano-2 | 4, `a224899e3` | 10 of 10 | 2026-12-27 13:36 to 14:06: as on jetson-nano-1, with SD Linux reached through the boot menu between boots (`b06` to `b15`); the prompt came 41.2 to 43 s after `power_on`; `kernel status` on each |
| pi-5-2 | 4, `a224899e3` | 10 of 10 | 2026-12-27 13:04 to 13:09: boot 1 by `power_on` after the card write, then `boot_test` with `runs=3` and `stop_on_failure`, three calls (15.8, 16.0, 15.6; 15.5, 15.4, 15.5; 15.6, 15.7, 16.5 s to the prompt), each call's files scanned before the next; `kernel status` on boot 1 and after boot 10 |
| jetson-nano-1 | 3, `35c9c2625` | 10 of 10 | 11:27 to 12:16: the head's three boots of the comparison above (`b07`, `b10`, `b13`) and seven more (`b15` to `b21`), each staged, powered off, at least 48 s off, powered on; `kernel status` on each |
| pi-5-2 | 3, `35c9c2625` | 10 of 10 | 12:24 to 12:33: the head's three boots of the pair above, then `boot_test` 3 + 3 + 1 |

Every boot reached `slmos>`. On the Jetsons `kernel status` ran on every boot and gave
the round's commit. On pi-5-2 it ran on boot 1 and after boot 10; boots 2 to 9 are
identified by the banner's sha in each `boot_test` run file and by the hash of the
kernel on the card, taken before boot 1. The Jetson
boots print `Boot-mode : Coldboot`, bring up 5 of 5 secondary CPUs and print no
`[ERROR]` line. The Pi 5 boots bring up 3 of 3 secondary CPUs and print one `[ERROR]`
line each, `pcie1: link training timeout`, which is on the deploy skill's known-errors
list (#1622). In round 5 `git log HEAD..origin/main` was empty at the fetch before and
at the fetch after each board's series (times in the table of rounds above), so the
series ran on a head with the latest `main` merged in. In round 4 it was empty before
each series and `main` moved during the Jetson's; in round 3 it was empty before the
round and `main` moved during the Pi 5's. That is why rounds 4 and 5 exist.

### Host checks on the final code

Each command ran through a login shell, one after the other, on 2026-12-27 (UTC). Round
5, on `56eec80eb` with an unchanged tree
([`gates-summary.txt`](final-56eec80eb/host/gates-summary.txt)); every command passed on
its first run:

| Command | Result | Output |
|---|---|---|
| `make test` | exit status 0, 15:04:27 to 15:18:54 | [`make-test.log`](final-56eec80eb/host/make-test.log) |
| `make test-user-copies` | exit status 0, ended 15:25:43 | [`test-user-copies.log`](final-56eec80eb/host/test-user-copies.log) |
| `make test-sched-wake` | exit status 0, ended 15:34:26 | [`test-sched-wake.log`](final-56eec80eb/host/test-sched-wake.log) |
| `make check-braces` | exit status 0, ended 15:36:29 | [`check-braces.log`](final-56eec80eb/host/check-braces.log) |
| `make test PLATFORM=X86_64` | exit status 0, ended 15:49:16 | [`test-PLATFORM-X86_64.log`](final-56eec80eb/host/test-PLATFORM-X86_64.log) |

Round 4, on `a224899e3` ([`gates-summary.txt`](final-a224899e3/host/gates-summary.txt));
two commands failed on their first run and passed on the second:

| Command | Result | Output |
|---|---|---|
| `make test` | exit status 0, 12:57:45 to 13:08:08 | [`make-test.log`](final-a224899e3/host/make-test.log) |
| `make test-user-copies` | exit status 0, ended 13:17:10 | [`test-user-copies.log`](final-a224899e3/host/test-user-copies.log) |
| `make test-sched-wake` | run 1 exit status 2, ended 13:19:25: `test_wake_in_idle_pre_wfi_window` passed 3 of 5 tries (the loaded-host failure of #1583; a Jetson image build and board calls ran beside it). Run 2 exit status 0, ended 13:35:01 | [`test-sched-wake.log`](final-a224899e3/host/test-sched-wake.log), [`test-sched-wake-run2.log`](final-a224899e3/host/test-sched-wake-run2.log) |
| `make check-braces` | exit status 0, ended 13:20:58 | [`check-braces.log`](final-a224899e3/host/check-braces.log) |
| `make test PLATFORM=X86_64` | run 1 exit status 2, ended 13:23:12: `check-evidence-scrub` stopped on this round's own evidence files, which were in the tree and not yet scrubbed; no kernel test had run. Run 2, after the scrub, exit status 0, ended 13:44:08 | [`test-PLATFORM-X86_64.log`](final-a224899e3/host/test-PLATFORM-X86_64.log), [`test-PLATFORM-X86_64-run2.log`](final-a224899e3/host/test-PLATFORM-X86_64-run2.log) |

The commit after `56eec80eb`, `ee852981f`, changes files under `docs/` only (this page,
the round-5 captures, the dated notes in the ADR, `docs/benchmarks.md`, `docs/mmu.md`,
the ledger row).

### After `main` moved again: `725ddacc1`

At the fetch after that commit (16:24:35) `origin/main` had moved to `7d639d1b8`
(#1918, "Sessions: release everything after a kill"); #1918 landed 16 minutes after
the Pi 5's series ended (an earlier version of this file said 23). It was merged in as `725ddacc1`. What #1918 changes: 34 files, among them
code that is in the default board images (`kernel/src/shell.c`, `shell_fs.c`,
`shell_session.c`, `tcp_shell_server.c`, `lua_slm.c`, the new `session_reap.c`, four
lines in `kill_defer.c`, `kernel/net/lwip_slm.c`, `kernel/fs/littlefs_slm.c`), the SSH
daemon (not in the default images) and tests. It changes no file under `kernel/arch/`,
`kernel/sched/`, `kernel/mm/` or `kernel/drivers/`, and none this pull request changes
except `CMakeLists.txt` and the test harness, where the merge was automatic.

What was run on `725ddacc1`:

| Check | Result | Files |
|---|---|---|
| `bash -lc 'make test'` | exit status 0, 16:29:08 to 16:42:53; the 20 tests of `test_suite_uaccess` pass, QEMU prints 37 of 256 level-1 slots | [`make-test.log`](merged-725ddacc1/host/make-test.log), [`qemu-make-test-console-excerpt.txt`](merged-725ddacc1/host/qemu-make-test-console-excerpt.txt) |
| jetson-nano-1, one cold boot of the default image (sha256 `b12b8062…`) | staged 16:27:16, `power_off` 16:27:31, 53 s off, `slmos>` 33.8 s after `power_on`; `Boot-mode : Coldboot`, 5 of 5 secondaries, 43 of 256 level-1 slots, no `[ERROR]` line, `kernel status` `sha 725ddacc1`; `nvpmodel -q` `25W` twice; `--check` after equals `--check` before | [`b01-merged-head.txt`](merged-725ddacc1/jetson-nano-1/boots/b01-merged-head.txt), [`deploy/`](merged-725ddacc1/jetson-nano-1/deploy/b01-merged-head.txt), [`labctl-calls.txt`](merged-725ddacc1/jetson-nano-1/labctl-calls.txt) |
| pi-5-2, one cold boot of the default image (sha256 `1fcf09d6…`) | pi-5-2 was held by another task's session from 16:21 to 16:43:55, so this boot came after the push of `367db6a56`. Claimed 16:44:22; card as at the last release (kernel `26495c0b…`, `config.txt` `b72050f2…`, `.prev` and `.pre-stab` present); image written and hashed on the card; `power_on` 16:45:47 with the board off since 16:43:55 or earlier; `slmos>` after 17.0 s; 3 of 3 secondaries, 40 of 256 level-1 slots, one `[ERROR]` line (the known `pcie1` one, #1622), `kernel status` `sha 725ddacc1`; `shutdown`, card's kernel put back and hashed (`26495c0b…`) | [`console.txt`](merged-725ddacc1/pi-5-2/console.txt) (as the tool calls returned it), [`labctl-calls.txt`](merged-725ddacc1/pi-5-2/labctl-calls.txt) |

The whole board set (tests from a test kernel, `ubench`, the ten-boot series) was not
repeated on `725ddacc1`: it ran on `56eec80eb`, with `git log HEAD..origin/main` empty
before and after each series. One cold boot per board is the rule the owner gave for
#1714 for an incoming change that is in the image but touches no boot, platform, timer,
interrupt, scheduler or SMP code. **Whether that rule applies here, or the set is owed
again, is the owner's decision.** Between `56eec80eb` and `725ddacc1` this pull
request's own code is unchanged. The fix-proofs and the host checks other than
`make test` were not repeated on `725ddacc1` either. (The orchestrator ruled in review
round 2 that one cold boot per board on the merged head was sufficient.)

**Two custody records are wrong and cannot be rewritten** (labctl keeps them as
written), so they are corrected here:

- pi-5-2, the release after the `725ddacc1` boot: its statement does not declare that
  the boot's `shutdown` wrote `slmstore/files.lfs` on the card (it saves `/mnt/files`).
  The round-5 change record on the same board (16:01:01) did declare that write. The file was not read
  or hashed in either claim.
- jetson-nano-1, round 5, change record 734 (`record_change` at 14:40:46): it names the
  head `31a8f602d`. The images of that claim's counted boots were built from
  `56eec80eb`; `31a8f602d` was the head of the two boots that do not count (the
  `-dirty` images, above). The record was written before the mistake was noticed.

### An earlier boot explained: round 2, series boot 1

The round-2 Jetson series ([below](#cold-boot-series-of-the-branch-head)) started with a
`power_off` 13 s after `claim_sbc` (2026-12-27 02:19:34 and 02:19:47), with no staging
in between. What happened, from the session's record:

- The image for that boot was staged on 2026-12-26 from 12:24:41 to 12:26:01, under
  the claim the session then held. The script shut SD Linux down, as it does.
- At 12:26 the session stopped (the interruption described under
  [Boards](#boards)). The claim ran out with no statement. The board stayed as the
  script had left it: SD Linux shut down, the plug on, BootNext set.
- On 2026-12-27 at 02:19:34 the board was claimed again. The custody block said that
  nothing had been recorded on the board since the claim ran out, and warned that the
  last claim had ended without a statement. At 02:19:47 the plug was switched off; it
  stayed off 58 s; the boot that followed ran the staged image (`kernel status`
  `3b0269c2d`).

So the SSH deploy did not run before a claim, and power was not cut on a running SD
Linux. Two things were not as they should have been. The board's state was not read
(`--check`) between the new claim and that boot, although the resume instruction asked
for it and the round-2 text said it had been; the first `--check` of that session came
after the series. And the boot ran an image staged 14 hours earlier under another
claim, on the strength of the custody block alone.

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

**All 24 again on the final code** ([`fix-proofs/on-56eec80eb/`](fix-proofs/on-56eec80eb/),
2026-12-27 15:49 to 16:24). After the last merge of `origin/main` every diff file of
`fix-proofs/final/` was applied in turn to a tree at `56eec80eb` (no change under `kernel/`, `runtime/`,
`scripts/` or the `Makefile`; files under `docs/` were being edited) with
`git apply` (all 24 apply), its check was run the same way as before, and the diff was
taken out again with `git apply -R`. Each capture's first line names the diff, the head
and the time. Every proof fails the way the table below says: the same tests or the same
check, on the code the boards of round 5 ran. The numbers in the captures differ from
the table's where the code moved (page counts in c2, the count of `check-ubench-code`
lines). After the last proof `git status` showed no change under `kernel/`, `runtime/`,
`scripts/` or the `Makefile`. The c1 and c9 captures of that directory hold the output
of `make test-user-copies` only (`[FILTER] [FAIL] test_el0_copy_fault_keeps_the_thread_pointer`;
`[FAIL] test-l1-panic`): the console lines the table quotes for them (`-c-c-c`,
`L1-PANIC-TEST: RETURNED -1`) are in the captures of `fix-proofs/final/`, and again,
with the console's lines appended, in the round-6 captures
([`fix-proofs/round2/`](fix-proofs/round2/), below).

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
