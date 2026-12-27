# #1400: SSH host key and users on the Jetson boot partition

Hardware record and fix-proof logs for the pull request that closes #1400
(PR #1891). There are two records:

- **Round 2** (this section and `round2/`): the current one. Images built
  from commit `3ffa10bbc` (`fix/1400-jetson-ssh-persist` with `origin/main`
  `ac0ead9d3`, #1889, merged in), clean tree, `NET_SSHD=ON`. Jetson series
  2026-12-26 11:51 to 12:22 UTC, Pi 5 pair 2026-12-27 02:24 to 02:26 UTC,
  the Jetson damaged-key boot and restore 2026-12-27 03:02 to 03:09 UTC.
- **Round 1** (the sections after "Round 1" below and the directories beside
  this file): the earlier record, image `0bb627ae9`, kept as it was made.

The commits of this pull request after `3ffa10bbc` change documentation
and evidence only. The branch head `64c9c4f69` also has `origin/main`
`e6f928ae5` (#1863) merged in, which no board has run (see "Round 2: local
gates").

## Round 2: images

| Board | Command (through a login shell, after `make kernel-clean` with the same `KERNEL_BUILD_DIR`) | Size | sha256 |
|---|---|---|---|
| jetson-nano-2 | `make kernel PLATFORM=JETSON_ORIN_NANO NET_SSHD=ON KERNEL_BUILD_DIR=build/kernel-jetson-1400` | 10,250,240 B | `680c2e6063f0bef683de07aa75f850adadc3633f04d37ac9356d01863f6e40a6` |
| pi-5-1 | `make kernel PLATFORM=RASPI5 NET_SSHD=ON KERNEL_BUILD_DIR=build/kernel-pi5-1400` | 9,067,728 B | `d6fa09ec9d476de002f2eea8fdb2d566b1380ab398bb207043bb29f571220b91` |

Both report `sha 3ffa10bbc` in `kernel status`; the build output with both
sha256 lines is `round2/gates/board-image-builds.log`. The Pi 5 image is
larger than the board's own 7,998,064 B kernel because that one is an older
build without `NET_SSHD=ON`.

The size also depends on the host. CMake embeds the GPU operator library
when `scripts/cuda/operator_library/*_shader.sass` exist (the build log's
`Embedding operator library: auto-detected ...` line; the boot console's
`[oplib] embedded blob: 529920 B`). Those files are not tracked: `make
oplib-shaders` builds them with `nvcc`, and this host has them.

Measured for the round-1 Pi 5 image (2026-12-27, `round2/image-size/`): a
new checkout of `0bb627ae9` on this host, `make kernel PLATFORM=RASPI5
NET_SSHD=ON`, gives 8,547,536 B without the 54 shader files
(`Embedding operator library: stub`) and 9,080,016 B with them copied in
(`auto-detected`), the size of the image the board ran in round 1. The
shaders therefore account for 532,480 B of the difference between that
image and the 8,535,248 B rebuild reported in the review. The other
12,288 B, between this host's build without shaders and that rebuild, are
not explained: that rebuild was not made on this host, and nothing here
reproduces its size.

The Pi 5 image does contain the SSH sources this
change touched (`host_key.c`, `passwd.c`, `passwd_shell.c`, the `sshd`
files); "unchanged" for the Pi 5 means its behaviour (key and users on
LittleFS), which the boot pair below shows, not that its image has none of
the changed code.

## Round 2: test key, test user, password

Made on the development host with `scripts/slmos-ssh-state.py`; none of it
is in the repository.

- Host key: a throw-away Ed25519 key, fingerprint
  `SHA256:YAV6eHrQ/U81p5yF+VFYNefH5FYgBhWUuZOWSar1twY` (`state-keygen.txt`,
  `state-show.txt`).
- User: `r2test1400`. Password: 24 random hex digits made for the run,
  shown as `<password>` wherever it was typed (the `adduser` line in
  `round2/labctl-calls-round2.txt`); the clients read it from a file outside
  the repository (`round2/../tools/ssh-login-check.sh`).
- The Pi 5 generated its own key (that is what its test checks); its
  fingerprint was `SHA256:Jr4nvA7ELajHNwGA21AM4evXjqbbfXxwlK8tCcZyNH8`.
- In these files `<scratch>` stands for the session's scratch directory,
  `<session>` for its tool-result directory, `<ip>` is not used (addresses
  are the lab's private ones), MAC addresses are `<mac>` and the owner
  columns of `ls -l` output are `<user>`.

## Round 2: jetson-nano-2, 10 cold boots, 10 passed

Files in `round2/jetson-nano-2/`. The board's own `SLMOS.efi`,
`SLMOS.efi.prev` and BootOrder were not touched.

- `nano2-check-before.txt`: `--check` before any change.
- `nano2-ssh-state-install.txt`: `--ssh-state` installing the two files;
  `nano2-check-installed.txt`: `--check` afterwards (sizes, sha256,
  fingerprint and user names; no contents).
- Per boot `NN`: `bootNN-check-before.txt` (`--check` from SD Linux: the SSH
  files unchanged, the previous BootNext consumed), `bootNN-deploy.txt`
  (`scripts/jetson-uefi-deploy.sh --session --no-reboot`: session image
  sha256 `680c2e6063f0bef6`, BootNext set, SD Linux powered off),
  `bootNN-console.txt` (the whole console from power-on to `slmos>`, 1411
  lines), `bootNN-ssh.txt` (output of `tools/ssh-login-check.sh`).
- `round2/labctl-calls-round2.txt`: every labctl call of the round with its
  input and result, in order (247 calls). The time on a `=== call` line is
  when the call was issued; the times inside the results (`server_time`,
  `measured_at`, and `expires_at` minus the `claim_expires_in` beside it)
  are labctl's clock. A result that reads `Output too large ... saved to` is a
  console capture whose full text is the `bootNN-console.txt` file.

One cycle, as the call log shows it for each boot: from SD Linux, `--check`
and the session deploy; ping stops; `power_read`, `power_off`, at least 50 s,
`power_read`, `power_on`; console capture to `slmos>`; the client check;
then back to SD Linux for the next boot: `power_cycle` (15 s off, from the
running SLM-OS), the firmware's prompt, F11 five times, Down, Enter on
"UEFI SD Device", and `L4TLauncher: Attempting Direct Boot` in the reply.

| Boot | Outlet off to on (labctl clock, UTC) | Firmware boot mode | `slmos>` | `[ERROR]`, `[FAIL]`, panic lines | Console: host key | Client fingerprint | Password login |
|---|---|---|---|---|---|---|---|
| 1 | 11:51:15.8 to 11:52:07.3 | Coldboot | yes | none | from the boot partition, `SHA256:YAV6eHrQ...` | same | `Authenticated ... using "password"`; a wrong password: `Permission denied (password)` |
| 2 | 11:54:42.6 to 11:55:38.0 | Coldboot | yes | none | same | same | authenticated |
| 3 | 11:58:01.7 to 11:58:57.4 | Coldboot | yes | none | same | same | authenticated |
| 4 | 12:01:15.5 to 12:02:11.0 | Coldboot | yes | none | same | same | authenticated |
| 5 | 12:04:32 to 12:05:28.4 | Coldboot | yes | none | same | same | authenticated |
| 6 | 12:07:46.5 to 12:08:42.0 | Coldboot | yes | none | same | same | authenticated |
| 7 | 12:11:02.7 to 12:11:57.8 | Coldboot | yes | none | same | same | authenticated |
| 8 | 12:14:21.6 to 12:15:17.3 | Coldboot | yes | none | same | same | authenticated |
| 9 | 12:17:40.2 to 12:18:36.0 | Coldboot | yes | none | same | same | authenticated |
| 10 | 12:20:57.0 to 12:21:52.4 | Coldboot | yes | none | same | same | authenticated |

Each console has the stub lines `[slmos] ssh host key: read 112 bytes` and
`[slmos] ssh user file: read 151 bytes`, `prerelocated flag: 2` (the stub's
own copy), `ssh: the loaded image's host key and user file bytes at 0x...
are zero`, then
`[SSHD] host key: from the boot partition (\slmos\ssh\host_ed25519_key), SHA256:YAV6eHrQ/U81p5yF+VFYNefH5FYgBhWUuZOWSar1twY`
and `[SSHD] users: 1 from the boot partition (\slmos\ssh\passwd). adduser,
passwd and deluser change them until the next reboot only`. `kernel status`
in each SSH session reads `sha 3ffa10bbc`. Each boot printed the same 4
SLM-OS `[WARN]` lines (the RAM-disk notice and the three #1852 USB lines)
and no `[ERROR]`, `[FAIL]` or panic line; the only match for those words in
a console file is the capture header's own pattern. In each SSH session
`ls /mnt/files/etc` and `ls /boot` show no key or user file.

Each `bootNN-ssh.txt` ends `ssh exit status 255` after a good session:
SLM-OS's sshd closes the connection when the client's input ends and sends
no exit-status message. The login is shown by ssh's own `Authenticated to
192.168.4.5 ... using "password"` line (public-key authentication off, one
password prompt) and the shell output after it.

## Round 2: jetson-nano-2, a damaged key file is refused (boot 11, not counted)

The damaged file is the test key with bit 0 of the byte at offset 70
flipped (a payload byte: the header is bytes 0 to 47); sha256
`1923911c2924db6b`.

The first attempt, right after boot 10, was cut off by a failure of the
session on the development host (2026-12-26 12:25 UTC) after `power_off` and
before `power_on`; its three files are kept as `interrupted-boot11-*.txt`.
The board stayed off with the damaged key, the test user, the session image
and BootNext in place. Another task then used the board (2026-12-27 02:19 to
03:01 UTC, custody record in the call log): it replaced and later cleared
the session image and left `\slmos\ssh` alone. The boot was then run again
from the start, 2026-12-27 03:02 to 03:07 UTC:

- `resume-check-found.txt`: `--check` as found: the damaged key and the test
  user on the ESP, no session image, BootOrder as before.
- `boot11-damaged-install.txt`: `--ssh-state` refuses the damaged file
  (`SSH_STATE_REFUSED`, exit 7); with `SSH_STATE_UNCHECKED=1` it is copied.
- `boot11-check-before.txt`: `--check` marks it
  `SHA-256 mismatch (damaged): the boot will refuse it`.
- `boot11-deploy.txt`: the session deploy (`680c2e6063f0bef6`).
- `boot11-console.txt`: the whole cold boot (outlet off 03:03:33 to
  03:04:28, firmware `Boot-mode : Coldboot`, 1410 lines):
  `[SSHD] host key: \slmos\ssh\host_ed25519_key on the boot partition REFUSED: SHA-256 mismatch (damaged). Not replaced and not used: sshd does not start ...`,
  then `[SSHD] autostart: sshd_start failed (-3)`. The user file, which was
  intact, was still read. The boot reached `slmos>` with no `[ERROR]`,
  `[FAIL]` or panic line.
- On the console (call log, 03:05): `kernel status` reads `sha 3ffa10bbc`,
  `sshd status` reads `sshd: stopped port=0 ...`, `sshd fingerprint` reads
  `sshd: no host key loaded`.
- `boot11-ssh.txt`: the board answers ping; `ssh-keyscan` gets no key and
  the client's connection to port 2222 is refused.
- `boot11-check-after.txt`: after the boot the file on the ESP is the same
  damaged file (`1923911c2924db6b`): not replaced.

## Round 2: jetson-nano-2, state left

`nano2-ssh-state-clear.txt` and `nano2-session-clear.txt` remove the SSH
files, the session image and its boot entry. `nano2-check-after.txt` is
identical to `nano2-check-before.txt` (`SLMOS.efi` `96acf75bb19ad09e`,
`SLMOS.efi.prev` `b56eb010c6ec4785`, no `slmos/ssh`, no BootNext, the same
BootOrder). After a clean SD Linux poweroff and 54 s off, one cold boot of
the board's own `SLMOS.efi` reached `slmos>`
(`nano2-own-image-boot-console.txt`, 1400 lines, no `[ERROR]` line;
`kernel status` sha `bfb238db` in the call log), then `shutdown` and the
outlet off, as found. Nothing of the test is left on the board; SD Linux's
power mode was 25W before and after.

## Round 2: pi-5-1, the Pi 5 still keeps the key and users on LittleFS

Files in `round2/pi-5-1/`; the card operations and their results are in
`round2/labctl-calls-round2.txt` from 2026-12-27T02:20.

- Before: `kernel_2712.img` `69e8db9418f540e0` (7,998,064 B), `kernel8.img`
  `8498d98b67e2dec7`, `config.txt` `97646aacc19d4a6f`, `slmstore/files.lfs`
  `15527759604968c6` (8,388,608 B), the values round 1 released with: the
  round-1 restore held and the round-1 test user is not on the card.
- The test kernel replaced `kernel_2712.img` (`config.txt` names that file;
  `sdwire_hash` of the deployed file: `d6fa09ec...`, the build's), and
  `slmstore/files.lfs` was renamed aside so the store started empty.
- `pi5-boot1-console.txt`: the whole cold boot 1 (233 lines):
  `/mnt/files: no store on the SD card, starting a new, EMPTY one`, then
  `[SSHD] host key: generated + persisted to /mnt/files/etc/ssh/host_ed25519_key`.
  `adduser r2test1400 <password>` on the console replied
  `adduser r2test1400: ok`.
- `pi5-boot1-ssh.txt`: fingerprint `SHA256:Jr4nvA7E...`, password login
  authenticated, `kernel status` sha `3ffa10bbc`,
  `active kernel: kernel_2712.img (9067728 bytes)`.
- `shutdown` (`/mnt/files is saved on the SD card`), outlet off 02:24:50 to
  02:25:23 (33 s).
- `pi5-boot2-console.txt`: the whole cold boot 2 (229 lines):
  `[SSHD] host key: loaded from /mnt/files/etc/ssh/host_ed25519_key`.
- `pi5-boot2-ssh.txt`: the same fingerprint, password login authenticated,
  and a wrong password refused (`Permission denied (password)`).
- After: the board's kernel and store renamed back, the test kernel and the
  test store deleted; the four hashes equal the ones before; no `.prev`
  file. The board was found off and left off.

Neither Pi 5 boot printed an `[ERROR]`, `[FAIL]` or panic line. The board
had an Ethernet link in this run, so the two #1393 lines did not appear.

## Round 2: fix-proofs

Every test added or changed in the pull request was run against the code
with the fix taken out. `round2/fix-proofs/` has, for each mutant, the diff
that was applied (`.diff`) and the raw output (`.log`; for the kernel sets
`-make.log` and `-test-output.log`). The kernel mutants were applied to
commit `1a7541258` and the script and UEFI mutants to `5ea0348e3`.

What changed in the covered code after those commits, and what was run
again (2026-12-27, `round2/fix-proofs-64c9c4f69/`, on the branch head
`64c9c4f69` in a scratch worktree):

- `covered-code-diffstat.txt` is the `git diff --stat` record from the
  commit each set ran on to `3ffa10bbc` and to `64c9c4f69`.
- **Kernel sets kA, kB, kC1, kC2:** no file they mutate or test changed
  (empty diff), so they were not run again.
- **T1 to T5, X1, W1:** no change (empty diff), not run again.
- **V1, U1 to U5, C11:** the only change is three comment lines in
  `scripts/test-qemu-uefi-ssh.sh` (the whole diff is in the record) and,
  from `origin/main`, a comment in `context.S`; not run again.
- **D1 to D6, X2, E3:** the deploy script and its test changed in
  `3ffa10bbc` (the staging `rmdir` and the `--check` note), so all eight
  were run again on `64c9c4f69`, with the unmutated script first
  (`baseline-deploy.log`, PASS). The results are the same as in the table:
  5, 1, 4, 4, 1, 1, 3 and 34 FAILED. D1 and D3 were applied with `patch`
  because their context lines had changed; the `.diff` beside each log is
  what was applied.
- **D7 and D8** are new, for the two changes of `3ffa10bbc` itself (rows
  below). D8 shows a gap: no test fails when the staging `rmdir` is made
  unconditional again.
- **H1** is new: the harness step `test_boot_ssh_detach_live_record()`
  (below the tables).

| Set | What was taken out | Test run | Result |
|---|---|---|---|
| kA | `boot_ssh.c`: the envelope checks (magic, kind, length, checksum), the record's initial "not a UEFI boot" state, the take-once hand-over, the wipe, the loaded-copy check | `make test NET_SSHD=ON RUNTIME_TEST=OFF TEST_FILTER=<the boot_ssh tests>` | 13 tests fail (`13 total failure(s)`) |
| kB | `efi_ssh.c`: a missing file told from a read error, size bounds, the wipe after a failed read, volume and directory error handling, volume order | same | 12 tests fail (`14 total failure(s)`) |
| kC1 | `host_key.c`, `passwd.c`: the record as the source, a refused key not replaced, the key store's lock, a refused user file not read as absent, the wipe behind a shorter user list | same | 9 tests fail (`14 total failure(s)`) |
| kC2 | `passwd.c`: content checks, the strict cost grammar, a refused file kept refused, run-time changes kept in memory, the scratch copy wiped | same | 5 tests fail (`11 total failure(s)`) |
| D1 | deploy script: clean-up traps | `scripts/tests/test-jetson-uefi-deploy.sh` | 5 FAILED |
| D2 | deploy script: `SSH_STATE_UNCHECKED=1` has no effect (a damaged file is always refused, so the refusal test cannot install one) | same | 1 FAILED |
| D3 | deploy script: `--check` prints a file it did not validate | same | 4 FAILED |
| D4 | deploy script: an odd local file counts as absent | same | 4 FAILED |
| D5 | deploy script: fixed staging name | same | 1 FAILED |
| D6 | deploy script: no warning for files left behind | same | 1 FAILED |
| D7 | deploy script: `--check` does not say what it leaves unchecked (run on `64c9c4f69`) | same | 1 FAILED (`--check: slmos/ssh listing`) |
| D8 | deploy script: `unstage` removes the directory of any staged file, not only the run's own `slmos-ssh.*` directory (run on `64c9c4f69`) | same | **PASS: no test covers this change** |
| X2 | the deploy test's own bit-flip helper changes nothing | same | 3 FAILED |
| E3 | the whole feature: `origin/main`'s `scripts/jetson-uefi-deploy.sh` | same | 34 FAILED |
| T1 | `slmos-ssh-state.py`: lax cost grammar | `scripts/tests/test-slmos-ssh-state.sh` | 5 FAILED |
| T2 | `slmos-ssh-state.py`: `r` and `p` not checked | same | 1 FAILED |
| T3 | `slmos-ssh-state.py`: the key's two halves not compared | same | 1 FAILED |
| T4 | `slmos-ssh-state.py`: a group- or world-readable directory accepted | same | 3 FAILED |
| T5 | `slmos-ssh-state.py`: checksum not checked | same | 2 FAILED |
| X1 | the tool test's own bit-flip helper changes nothing | same | 3 FAILED |
| W1 | the stub's `efi_ssh_load()` call removed | `make check-efi-ssh-wired` | `FAIL ... efi_ssh_load() is called 0 times` |
| V1 | the UEFI test's earlier login checks | `make test-qemu-uefi-ssh` | stops at `selfcheck: 'refused' counted as a rejected login`, before any boot |
| U1 | the fallback relocation does not wipe the loaded copy | same | fails at `fallback: ... are zero' not in ...` |
| U2 | a missing `\slmos\ssh` directory is an error | same | fails at `missing-1: ... no .slmos.ssh on any volume` |
| U3 | the stub does not compare the header length with the file size | same | fails at `damaged: ... its header length and its size disagree` |
| U4 | an oversized file is cut to fit | same | fails at `oversized: ... larger than 112 bytes, refused` |
| U5 | the user file's checksum is not checked | same | fails at `bad-users: ... REFUSED: .*SHA-256` |
| C11 | the UEFI test's scratch directory (old script against new) | by hand, `fp-C11-caller-directory.log` | the old script deleted a file in the directory it was given; the new one left it and made `run.XXXXXX` beside it |

Each of the 38 tests in `kernel/tests/test_boot_ssh.c` fails in at least one
kernel set (`[ITER 1/1]  [FAIL]` lines of the `-test-output.log` files):

| Set | Tests that fail |
|---|---|
| kA | `test_live_record_is_the_boots_and_in_data`, `test_envelope_matches_the_host_tool`, `test_envelope_refuses_every_truncation`, `test_envelope_refuses_a_longer_file`, `test_envelope_refuses_every_bit_flip`, `test_envelope_refuses_the_other_kind`, `test_envelope_bounds_the_payload`, `test_take_hands_over_once_and_wipes`, `test_take_refuses_what_the_stub_could_not_read`, `test_take_refuses_bad_files_and_bad_lengths`, `test_take_without_the_stub`, `test_wipe_leaves_nothing_to_take`, `test_loaded_copy_check_counts_what_is_left` |
| kB | `test_envelope_accepts_good_files`, `test_stub_delivers_both_files`, `test_stub_prefers_nvme`, `test_stub_no_fallback_to_another_volume`, `test_stub_visits_every_volume`, `test_stub_volume_that_will_not_open_is_not_skipped`, `test_stub_locate_failure_is_not_absent`, `test_stub_no_volume_or_no_directory_is_absent`, `test_stub_one_file_missing`, `test_stub_bounds_the_sizes`, `test_stub_reads_in_short_pieces`, `test_stub_read_error_is_recorded_and_wiped` |
| kC1 | `test_files_store_is_untouched_without_the_stub`, `test_host_key_comes_from_the_record`, `test_host_key_damaged_is_refused_not_replaced`, `test_host_key_missing_is_one_key_per_boot`, `test_host_key_regenerate_lasts_this_boot`, `test_host_key_store_runs_under_its_lock`, `test_users_come_from_the_record`, `test_users_missing_file`, `test_users_check_and_shrink_leave_no_copy` |
| kC2 | `test_users_bad_content_is_refused` (with its `r=16` and `p=2` cases), `test_users_cost_grammar_is_strict`, `test_users_damaged_is_refused_not_half_used`, `test_users_run_time_changes_stay_in_memory`, `test_users_check_and_shrink_leave_no_copy` |

The `total failure(s)` figure of kB, kC1 and kC2 is higher than the number
of tests because it counts failed assertions; no test outside
`test_boot_ssh.c` failed in any set.

**H1: `test_boot_ssh_detach_live_record()`**, the harness step that sets a
UEFI-booted test kernel's real record aside before the suites run. QEMU's
direct boot of the test kernel (`make test`, CI) has no record to set
aside, so the proof boots the test kernel through UEFI, by hand, on
`64c9c4f69` (`round2/fix-proofs-64c9c4f69/fp-H1-*`):

- Build: `make kernel-test NET_SSHD=ON
  TEST_FILTER=test_live_record_is_the_boots_and_in_data`. Boot:
  `scripts/qemu-uefi-boot.sh build/kernel-test/slmos.bin 300 'Exiting via
  semihosting'` with `SSH_FILES` naming a throw-away key and user file made
  by `scripts/slmos-ssh-state.py` in the scratch directory.
- Unchanged code (`fp-H1-baseline.log`, `-console.log`): the stub prints
  `[slmos] ssh host key: read 112 bytes` and `ssh user file: read 146
  bytes`, and the test passes (`[PASS] All test suites passed!`).
- With the call in `test_harness_init()` removed
  (`fp-H1-detach-call-removed.diff`, `.log`, `-console.log`): the same two
  stub lines, then `FAILED at .../test_boot_ssh.c:530 - BOOT_SSH_NOT_UEFI
  should not equal g_boot_key_status`, `[FAIL]
  test_live_record_is_the_boots_and_in_data`, `[FAIL] 1 total failure(s)`.

This boot is not part of `make test`, `make test-qemu-uefi` or CI: nothing
automated fails when the call is removed. The proof shows that the test
detects it on a UEFI boot with the files present, not that such a boot is
run routinely.

## Round 2: local gates

Raw outputs in `round2/gates/`, each with its command, head and start and
end times. All ran at `3ffa10bbc` through a login shell.

| Gate | Result | File |
|---|---|---|
| `make test` | failed once (1 failure, `test_fault_dump_lock_owner_reenters_as_nested`, a 5 ms timing bound in a file this branch does not touch, while other sessions loaded the host; #1895), then passed | `make-test-run1-failed.log`, `make-test.log` |
| `make test NET_SSHD=ON` | passed | `make-test-net-sshd.log` |
| `make test-qemu-uefi` (with `test-qemu-uefi-ssh`) | passed | `make-test-qemu-uefi.log` |
| `make test-jetson-uefi-layout` | passed | `make-test-jetson-uefi-layout.log` |
| `make check-jetson-entry-order` | passed | `make-check-jetson-entry-order.log` |
| `make check-braces` | passed, 0 violations | `make-check-braces.log` |
| `make kernel` | passed | `make-kernel.log` |

After `origin/main` `e6f928ae5` (#1863) was merged in as `64c9c4f69`,
`make test` was run again on that head and passed (2026-12-27 04:08 to
04:25 UTC, `make-test-64c9c4f69.log`). The boards have not run
`64c9c4f69`: its image differs from `3ffa10bbc`'s in three test files
(`kernel/tests/` is built into the board images) and in comments.

## Round 1 (earlier record, image `0bb627ae9`)

Everything below was written for round 1 and describes the files beside
this one (`jetson-nano-2/`, `pi-5-1/`, `fix-proofs/`). All runs: 2026-12-26
UTC, images built from commit `0bb627ae9` (`origin/main` `d2940fd4e` merged
in) with `NET_SSHD=ON`.

| Image | sha256 |
|---|---|
| `make kernel PLATFORM=JETSON_ORIN_NANO NET_SSHD=ON` | `8a23a68f954af2830412a8e01b4fceaa3e2c71d3488894f1ce86ceda2a393432` |
| `make kernel PLATFORM=RASPI5 NET_SSHD=ON` | `c255980e9c269991ecebc2101fd99735c73930daed301bec17b22080ff766960` |

### Test key and test user

The key and the user file were made for that run with
`scripts/slmos-ssh-state.py` on the development host and are not in the
repository.

- Host key: a throw-away Ed25519 key, fingerprint
  `SHA256:dZZQh+lwvnzDxnNhpQKQjVkRGK3+6OxElTcOe/dfpaU`.
- User: `persist1400`, with a fixed test password that the round-1 files
  show in clear. It was valid only on the two test stores, both removed:
  jetson-nano-2's ESP files with `--ssh-state-clear`, pi-5-1's test store
  deleted (the round-2 Pi 5 hashes above confirm it).

## jetson-nano-2: 10 cold boots, 10 passed

Files in `jetson-nano-2/`. The board's own `SLMOS.efi`, `SLMOS.efi.prev` and
BootOrder were not touched: every boot used a session image
(`scripts/jetson-uefi-deploy.sh --session --no-reboot` from SD Linux, then
`power_off`, the time off below, `power_on`).

- `nano2-check-before.txt`: `--check` before any change.
- `nano2-ssh-state-install.txt`: `--ssh-state` installing the two files;
  `nano2-check-installed.txt`: `--check` afterwards (sizes, sha256,
  fingerprint and user names; no contents).
- Per boot `NN`: `bootNN-check-before.txt` (`--check` from SD Linux before
  the boot: the SSH files unchanged, the previous BootNext consumed),
  `bootNN-deploy.txt` (the session deploy), `bootNN-console.txt` (the whole
  console from power-on to `slmos>`), `bootNN-ssh.txt` (from the host:
  `ssh-keyscan` fingerprint, then a password login as `persist1400` running
  `kernel status`, `sshd fingerprint`, `ls /mnt/files/etc`, `ls /boot`).

| Boot | Time off (labctl clock) | Firmware boot mode | `slmos>` | `[ERROR]` lines | Console: host key | Client fingerprint | Login |
|---|---|---|---|---|---|---|---|
| 1 | 09:17:06 to 09:17:59 | Coldboot | yes | none | from the boot partition, `SHA256:dZZQh+lw...` | same | ok |
| 2 | 09:20:36 to 09:21:34 | Coldboot | yes | none | same | same | ok |
| 3 | 09:23:59 to 09:24:57 | Coldboot | yes | none | same | same | ok |
| 4 | 09:27:22 to 09:28:20 | Coldboot | yes | none | same | same | ok |
| 5 | 09:30:45 to 09:31:43 | Coldboot | yes | none | same | same | ok |
| 6 | 09:34:05 to 09:35:02 | Coldboot | yes | none | same | same | ok |
| 7 | 09:37:25 to 09:38:22 | Coldboot | yes | none | same | same | ok |
| 8 | 09:42:18 to 09:43:15 | Coldboot | yes | none | same | same | ok |
| 9 | 09:45:43 to 09:46:42 | Coldboot | yes | none | same | same | ok |
| 10 | 09:49:03 to 09:50:01 | Coldboot | yes | none | same | same | ok |

Each console has the stub lines `[slmos] ssh host key: read 112 bytes` and
`[slmos] ssh user file: read 152 bytes`, then
`[SSHD] host key: from the boot partition (\slmos\ssh\host_ed25519_key), SHA256:dZZQh+lwvnzDxnNhpQKQjVkRGK3+6OxElTcOe/dfpaU`
and `[SSHD] users: 1 from the boot partition (\slmos\ssh\passwd). adduser,
passwd and deluser change them until the next reboot only`. `kernel status`
in each SSH session reads `sha 0bb627ae9`. Each boot printed 4 `[WARN]`
lines and no `[ERROR]`, `[FAIL]` or panic line. In each SSH session
`ls /mnt/files/etc` and `ls /boot` show no key or user file.

## jetson-nano-2: a damaged key file is refused (boot 11, not counted)

- `boot11-damaged-install.txt`: the key file with one byte changed, copied
  with `SSH_STATE_UNCHECKED=1 scripts/jetson-uefi-deploy.sh --ssh-state`
  (the script's own check refuses it without that variable).
- `boot11-check-before.txt`: `--check` marks it
  `SHA-256 mismatch (damaged): the boot will refuse it` (sha256
  `d18eb80873360b32`).
- `boot11-console.txt` (cold boot, 09:52:38 to 09:53:36 off):
  `[SSHD] host key: \slmos\ssh\host_ed25519_key on the boot partition REFUSED: SHA-256 mismatch (damaged). Not replaced and not used: sshd does not start ...`,
  then `[SSHD] autostart: sshd_start failed (-3)`. The user file, which was
  intact, was still read. The boot reached `slmos>` with no `[ERROR]` line.
- `boot11-shell.txt`: `sshd status` reads `stopped`, `sshd fingerprint`
  reads `no host key loaded`.
- `boot11-ssh.txt`: the client's connection to port 2222 is refused. (The
  helper's last line, `login exit 0`, is the exit status of its output
  filter, not of `ssh`.)
- `boot11-check-after.txt`: after the boot the file on the ESP is the same
  damaged file (`d18eb80873360b32`): not replaced.

## jetson-nano-2: state left

`nano2-ssh-state-clear.txt` and `nano2-session-clear.txt` remove the SSH
files and the session image. `nano2-check-after.txt` is identical to
`nano2-check-before.txt`. After that one cold boot of the board's own
`SLMOS.efi` reached `slmos>` (`kernel status` sha `bfb238db`), the board was
shut down and its outlet switched off, as found.

## pi-5-1: the Pi 5 still keeps the key and users on LittleFS

Files in `pi-5-1/`. The test kernel replaced `kernel_2712.img` and the
board's `slmstore/files.lfs` was set aside, so the test started from an
empty store; both were put back afterwards (hashes equal to the ones read
before: kernel `69e8db9418f540e0`, store `15527759604968c6`).

- `pi5-boot1-console.txt`: cold boot 1, new store,
  `[SSHD] host key: generated + persisted to /mnt/files/etc/ssh/host_ed25519_key`.
  Then `adduser persist1400 <the round-1 test password>` on the console replied
  `adduser persist1400: ok` (no "until the next reboot" note on a Pi 5).
- `pi5-boot1-ssh.txt`: fingerprint
  `SHA256:A1szCuGI5wPYpWIh4G5XKJJJALr4qOZHWdC8uxJ8e+M`, login ok.
- `shutdown` (`/mnt/files is saved on the SD card`), power off 20 s, power on.
- `pi5-boot2-console-tail.txt`: cold boot 2 (last 45 lines),
  `[SSHD] host key: loaded from /mnt/files/etc/ssh/host_ed25519_key`.
- `pi5-boot2-ssh.txt`: the same fingerprint, login as `persist1400` ok.

## Fix-proofs

Each new test was run against the change reverted or broken. Logs in
`fix-proofs/` (`<scratch>` stands for the session's scratch directory).

| Test | How the change was reverted | Result | Log |
|---|---|---|---|
| `scripts/tests/test-jetson-uefi-deploy.sh` | run against `origin/main`'s `scripts/jetson-uefi-deploy.sh` | 14 FAILED (every `--ssh-state` and `--check slmos/ssh` check) | `fp-deploy.log` |
| `scripts/tests/test-slmos-ssh-state.sh` | checksum comparison in `scripts/slmos-ssh-state.py` disabled | 2 FAILED (`a key with one byte changed: accepted`, `a key with its checksum changed: accepted`) | `fp-tool.log` |
| `kernel/tests/test_boot_ssh.c`, run A | `boot_ssh.c`: SHA-256 comparison disabled | `test_envelope_refuses_every_bit_flip`, `test_take_refuses_bad_files_and_bad_lengths` FAIL | `fp-ka-out.log`, `fp-ka.log` |
| `kernel/tests/test_boot_ssh.c`, run B | a refused key generates a new one; a refused user file reads as empty; the stub's size bound off; the NVMe preference reversed | `test_stub_prefers_nvme`, `test_stub_no_fallback_to_another_volume`, `test_stub_bounds_the_sizes`, `test_host_key_damaged_is_refused_not_replaced`, `test_host_key_regenerate_lasts_this_boot`, `test_users_damaged_is_refused_not_half_used`, `test_users_bad_content_is_refused` FAIL | `fp-kb-out.log`, `fp-kb.log` |
| `make test-qemu-uefi-ssh` | the same kernel changes as runs A and B | fails at `damaged: '[SSHD] autostart: listening on port' must not appear` | `fp-uefi-m1.log` |
| `make test-qemu-uefi-ssh` | the stub's `efi_ssh_load()` call removed | fails at `good-1: '[slmos] ssh host key: read 112 bytes' not in ... console.log` | `fp-uefi-m2.log` |

Not fix-proofed: the `r=16` and `p=2` refusal cases added to
`test_users_bad_content_is_refused` after the run above, and the test
harness's handling of a UEFI-booted `NET_SSHD=ON` test kernel
(`test_boot_ssh_detach_live_record`), which QEMU's direct boot does not
reach.
