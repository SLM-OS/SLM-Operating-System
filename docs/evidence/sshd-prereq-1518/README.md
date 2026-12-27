# Evidence: user management on the console only (#1518), bad names, host-key read retry (#1719 item 1)

Recorded 2026-12-26 and 2026-12-27 for the pull request of branch
`fix/1518-console-only-users` (#1886). Home paths are replaced by `~` and MAC
addresses by `<mac>` (`scripts/check-evidence-scrub.py --fix`; the bare
12-digit MACs of the UEFI boot menu were replaced before the copy).

## Round 1 fix-proofs (`fix-proofs/`)

Each run is `make test RUNTIME_TEST=OFF NET_SSHD=ON TEST_FILTER=<16 tests>` on
QEMU ARM64; the `.out.log` file is `build/test-output.log` of that run. The
mutations were made on commit `d387eed71` and reverted afterwards; each
`mutation-X.diff` is the `git diff` of the mutated tree.

| File | Tree | Result |
|------|------|--------|
| `fixed.out.log` | the change as committed | 16 of 16 pass |
| `mutation-A.out.log` | `mutation-A.diff`: the three commands never refuse, every name is accepted, one host-key attempt instead of three | 9 fail |
| `mutation-B.out.log` | `mutation-B.diff`: the console check is `shell_session_current()->id == 0`, and every failed start is retried | 4 fail |
| `mutation-C.out.log` | `mutation-C.diff`: the three commands always refuse, a wrong-size key reports a read failure, a missing key reports a read failure | 8 fail |

Which mutation makes each test fail (`-` = passes under that mutation):

| Test | A | B | C |
|------|---|---|---|
| `test_adduser_writes_to_session` (changed) | FAIL | - | FAIL |
| `test_user_mgmt_refused_in_network_session` | FAIL | - | - |
| `test_user_mgmt_refused_in_ssh_session` | FAIL | - | - |
| `test_user_mgmt_refused_for_task_without_session` | FAIL | FAIL | - |
| `test_user_mgmt_runs_on_console` | - | - | FAIL |
| `test_user_mgmt_bad_names_refused` | FAIL | - | FAIL |
| `test_bad_names_are_refused_and_not_written` | FAIL | - | - |
| `test_host_key_damaged_and_unreadable_have_own_codes` | - | - | FAIL |
| `test_autostart_one_failed_key_read_still_starts` | FAIL | - | - |
| `test_autostart_two_failed_key_reads_still_start` | FAIL | - | - |
| `test_autostart_three_failed_key_reads_refuse` | FAIL | - | - |
| `test_autostart_missing_key_is_generated_not_retried` | - | - | FAIL |
| `test_autostart_damaged_key_is_not_retried` | - | FAIL | FAIL |
| `test_autostart_jitter_only_refusal_is_not_retried` | - | FAIL | - |
| `test_autostart_entropy_refusal_from_key_load_is_not_retried` | - | FAIL | FAIL |
| `test_host_key_read_error_keeps_key` (existing, #1609) | - | - | FAIL |

Notes:

- `test_autostart_missing_key_is_generated_not_retried` passes with the retry
  simply removed (mutation A): a missing key never reached the retry before
  or after the change. It fails only when a missing key is reported as a read
  failure (mutation C), which is the regression it guards against.
- Under mutation C `test_user_mgmt_bad_names_refused` and
  `test_adduser_writes_to_session` fail because they run the commands on the
  console session, where the mutation refuses them.

## Round 2 fix-proofs (`fix-proofs/round-2/`)

Review round 2 added twelve tests. Each run is
`make test RUNTIME_TEST=OFF NET_SSHD=ON TEST_FILTER=<tests>` on QEMU ARM64.
The mutations were made on the round-2 tree (commit `0e6cb2827` with
`origin/main` merged in) and reverted afterwards. The self-review commit
`8528c10ed` that followed changed comments and wiped two key copies; the
mutation runs were not repeated on it.

| File | Tree | Tests that fail |
|------|------|-----------------|
| `fixed-new-tests.out.log` | as committed | none (12 of 12 pass) |
| `fixed-earlier-tests.out.log` | as committed | none (the 16 round-1 tests pass) |
| `mutation-D` | a short read of the host key file is reported as a wrong-size (damaged) key, and the size is not checked before the read | `test_host_key_short_read_is_a_read_failure`, `test_host_key_wrong_size_is_damaged_without_a_read`, `test_autostart_short_key_read_is_retried` |
| `mutation-E` | an autostart attempt does not take the shell mutation lock | `test_autostart_attempt_holds_shell_lock_wait_does_not` |
| `mutation-E2` | the lock is held over all attempts, the waits included | `test_autostart_attempt_holds_shell_lock_wait_does_not` |
| `mutation-F` | `ktest` puts back only a console binding (the round-1 code) | `test_ktest_keeps_network_session_binding`, `test_ktest_keeps_unbound_task_unbound` |
| `mutation-F2` | `ktest` does not put the binding back at all | the three `test_ktest_keeps_*` tests |
| `mutation-G` | the SSH-session test does not pause the caller's shell lock | `test_user_mgmt_refused_in_ssh_session_under_shell_lock` |
| `mutation-H` | `sshd_autostart()` calls `sshd_start()` once, without the retry | `test_autostart_entry_retries_key_read_then_listens`, `test_autostart_entry_reads_stored_key_without_waiting` |
| `mutation-I` | the retry fixture regenerates a key instead of putting the saved key and `.pub` back | `test_retry_fixture_puts_key_and_pub_back` |

## Board runs after the merge of #1894 (`round-2/merged-e8b1736e7/`), 2026-12-27

After the `f56e3e1c9` series below had passed, `origin/main` moved a third
time (#1894, which changes the page allocator, the virtual memory code, the
system calls and the ELF loader, all in the image). It merged into the
branch without conflicts as `e8b1736e7`. Both series were run again on clean
`NET_SSHD=ON` production builds of that commit (banner and `kernel status`
read `e8b1736e7`). The pass rule and the file layout are those of the
`8528c10ed` section. The symbol check and the `ktest` run were not repeated.
These are the runs the PR rests on.

### pi-5-2 (`round-2/merged-e8b1736e7/pi-5-2/`)

Image sha256 `6d9fd2d5da3519fc...`; the `sdwire_hash` after the
`sdwire_update` equals it. The card was checked against the last release
fingerprint before the first write.

- **Series: 10 of 10 boots passed.** Each capture is 221 or 222 lines (222
  on boots 1 and 4) and has one `[ERROR]` line, the known `pcie1: link
  training timeout` (#1622). Every boot printed `[SSHD] autostart: listening
  on port 2222` and `[TELNETD] autostart: listening on port 2323`.
- **Off time.** Each `power_on` result says it waited 4.4 to 4.7 s for
  labctl's 5.0 s cycle delay, so the outlet was off 5 s. No longer off time
  is claimed.
- **Host key (#1719 item 1).** Boot 1 printed `host key: generated +
  persisted`, boots 2 to 10 `host key: loaded from
  /mnt/files/etc/ssh/host_ed25519_key`, and `ssh-keyscan` returned the same
  key on all ten boots (`SHA256:3mCvDcc9...`). No boot needed a second read
  attempt.
- **Refusals, on boot 10.** `adduser t1518` on the serial console: `ok`.
  Over telnet and over SSH all three commands were refused with -13.
- **What was left on the card.** `kernel_2712.img` is again the kernel found
  at claim time (sha256 `26495c0bdb1f38ff...`), `config.txt` is unchanged,
  no extra kernel file remains. `/mnt/files/etc/passwd` and both host key
  files were removed with `rm`; `/mnt/files/etc/ssh/` remains, empty.

### jetson-nano-2 (`round-2/merged-e8b1736e7/jetson-nano-2/`)

Image sha256 `dda6c3d737ecf879...`, booted as a session image
(`jetson-nano-2-deploy.txt`).

- **Series: 10 of 10 boots passed.** Each capture is 1407 lines, starts with
  `Boot-mode : Coldboot`, has no `[ERROR]` line, prints `[SSHD] autostart:
  listening on port 2222` and `[TELNETD] autostart: listening on port 2323`,
  and `kernel status` reads `sha e8b1736e7`.
- **Off time.** Each `power_off` was followed by a wait of at least 45 s on
  the host and then `power_on`; by the times of the labctl calls the outlet
  was off 48 to 50 s on every boot. A `power_read` follows each `power_off`
  (0 W, outlet off); none precedes the `power_on`.
- **Host key.** A new key on every boot (RAM disk until #1400).
- **Refusals, on boot 1.** `adduser t1518` on the serial console: `ok`. Over
  telnet and over SSH all three commands were refused with -13. The test
  user was gone at the next power cycle.
- **Board state.** `jetson-nano-2-check-before.txt` and the `--check` in
  `jetson-nano-2-check-after.txt` are equal: `SLMOS.efi`, `SLMOS.efi.prev`
  and BootOrder unchanged, no session image, no `Boot000A`, no BootNext,
  `nvpmodel` 25W. The release summary names the revert as change 628; its
  labctl id is 634.

## Board runs after the merge of #1896 (`round-2/merged-f56e3e1c9/`), 2026-12-27, replaced

Replaced by the `e8b1736e7` series above. After the `74e6b073e` series below had passed, `origin/main` moved again
(#1896, which changes the shell, the shell sessions and the SSH shell I/O,
all in the image). It was merged into the branch as `f56e3e1c9`; two
add/add conflicts in `shell_session.h` and `shell_session.c` were resolved
by keeping both sides. Both series were run again on clean `NET_SSHD=ON`
production builds of that commit (banner and `kernel status` read
`f56e3e1c9`). The pass rule and the file layout are those of the
`8528c10ed` section. The symbol check and the `ktest` run were not repeated.

### pi-5-2 (`round-2/merged-f56e3e1c9/pi-5-2/`)

Image sha256 `01c4c735015aa16a...`; the `sdwire_hash` after the
`sdwire_update` equals it. The card was checked against the last release
fingerprint before the first write.

- **Series: 10 of 10 boots passed.** Each capture is 221 lines and has one
  `[ERROR]` line, the known `pcie1: link training timeout` (#1622). Every
  boot printed `[SSHD] autostart: listening on port 2222` and `[TELNETD]
  autostart: listening on port 2323`.
- **Off time.** As in the `74e6b073e` series: each `power_on` result says it
  waited 4.3 to 4.6 s for labctl's 5.0 s cycle delay, so the outlet was off
  5 s. No longer off time is claimed.
- **Host key (#1719 item 1).** Boot 1 printed `host key: generated +
  persisted`, boots 2 to 10 `host key: loaded from
  /mnt/files/etc/ssh/host_ed25519_key`, and `ssh-keyscan` returned the same
  key on all ten boots (`SHA256:gMwc0PXK...`). No boot needed a second read
  attempt.
- **Refusals, on boot 10.** `adduser t1518` on the serial console: `ok`.
  Over telnet and over SSH all three commands were refused with -13.
- **What was left on the card.** `kernel_2712.img` is again the kernel found
  at claim time (sha256 `26495c0bdb1f38ff...`), `config.txt` is unchanged,
  no extra kernel file remains. `/mnt/files/etc/passwd` and both host key
  files were removed with `rm`; `/mnt/files/etc/ssh/` remains, empty.

### jetson-nano-2 (`round-2/merged-f56e3e1c9/jetson-nano-2/`)

Image sha256 `8e5cbdaf5871dd0c...`, booted as a session image
(`jetson-nano-2-deploy.txt`).

- **Series: 10 of 10 boots passed.** Each capture is 1406 or 1407 lines,
  starts with `Boot-mode : Coldboot`, has no `[ERROR]` line, prints `[SSHD]
  autostart: listening on port 2222` and `[TELNETD] autostart: listening on
  port 2323`, and `kernel status` reads `sha f56e3e1c9`.
- **Off time.** Each `power_off` was followed by a 47 s wait on the host
  and then `power_on`; by the times of the labctl calls the outlet was off
  48 to 50 s on every boot. A `power_read` follows each `power_off` (0 W,
  outlet off). For boots 2 to 10 no second `power_read` precedes the
  `power_on` (on boot 2 it was sent in the same batch and ran at once, so
  it does not bracket the wait).
- **Host key.** A new key on every boot (RAM disk until #1400). The first
  `ssh-keyscan` of boot 2 ran before the network was up and returned
  nothing; the second, seconds later, returned the key.
- **Refusals, on boot 1.** `adduser t1518` on the serial console: `ok`. Over
  telnet and over SSH all three commands were refused with -13. The test
  user was gone at the next power cycle.
- **Board state.** `jetson-nano-2-check-before.txt` and the `--check` in
  `jetson-nano-2-check-after.txt` are equal: `SLMOS.efi`, `SLMOS.efi.prev`
  and BootOrder unchanged, no session image, no `Boot000A`, no BootNext,
  `nvpmodel` 25W.

## Board runs after the merge of #1863 (`round-2/merged-74e6b073e/`), 2026-12-27, replaced

Replaced by the `f56e3e1c9` series above, itself replaced by `e8b1736e7`.
After the `8528c10ed` series below had passed, `origin/main` moved (#1863,
which changes the scheduler, the idle loop, the PL011 driver and the shell,
all in the image). It was merged into the branch as `74e6b073e`, and both
series were run again on clean `NET_SSHD=ON` production builds of that
commit (banner and `kernel status` read `74e6b073e`). The pass rule and the file layout are those of the
next section. The symbol check and the `ktest` run were not repeated on the
merged commit: the merge changed none of the files of this change.

### pi-5-2 (`round-2/merged-74e6b073e/pi-5-2/`)

Image sha256 `07e6b641195ca60b...`; the `sdwire_hash` after the
`sdwire_update` equals it. The card was checked against the last release
fingerprint before the first write.

- **Series: 10 of 10 boots passed.** Each capture is 220 or 221 lines and
  has one `[ERROR]` line, the known `pcie1: link training timeout` (#1622).
  Every boot printed `[SSHD] autostart: listening on port 2222` and
  `[TELNETD] autostart: listening on port 2323`.
- **Off time.** Each cold boot is `power_off` then `power_on`. The two were
  sent together, and each `power_on` result says it waited 4.5 to 4.7 s for
  labctl's 5.0 s cycle delay: the outlet was off 5 s. No longer off time is
  claimed.
- **Host key (#1719 item 1).** Boot 1 printed `host key: generated +
  persisted`, boots 2 to 10 `host key: loaded from
  /mnt/files/etc/ssh/host_ed25519_key`, and `ssh-keyscan` returned the same
  key on all ten boots (`SHA256:lUH/7fCQ...`). No boot needed a second read
  attempt.
- **Refusals, on boot 10.** `adduser t1518` on the serial console: `ok`.
  Over telnet and over SSH all three commands were refused with -13.
- **What was left on the card.** `kernel_2712.img` is again the kernel found
  at claim time (sha256 `26495c0bdb1f38ff...`), `config.txt` is unchanged,
  no extra kernel file remains. `/mnt/files/etc/passwd` and both host key
  files were removed with `rm`; `/mnt/files/etc/ssh/` remains, empty.

### jetson-nano-2 (`round-2/merged-74e6b073e/jetson-nano-2/`)

Image sha256 `36394a84a6f7535e...`, booted as a session image as in the
`8528c10ed` series (`jetson-nano-2-deploy.txt`).

- **Series: 10 of 10 boots passed.** Each capture is 1407 lines, starts with
  `Boot-mode : Coldboot`, has no `[ERROR]` line, prints `[SSHD] autostart:
  listening on port 2222` and `[TELNETD] autostart: listening on port 2323`,
  and `kernel status` reads `sha 74e6b073e`.
- **Off time.** Between the return of each `power_off` and the sending of
  the next `power_on` 48.5 to 50.1 s passed by the host clock (the `###`
  lines). A `power_read` follows each `power_off` and another precedes each
  `power_on`; their `server_time` values are 48 to 50 s apart.
- **Host key.** A new key on every boot, as before (RAM disk until #1400).
- **Refusals, on boot 1.** `adduser t1518` on the serial console: `ok`. Over
  telnet and over SSH all three commands were refused with -13. The test
  user was gone at the next power cycle.
- **Board state.** `jetson-nano-2-check-before.txt` and
  `jetson-nano-2-check-after.txt` are equal: `SLMOS.efi`, `SLMOS.efi.prev`
  and BootOrder unchanged, no session image, no `Boot000A`, no BootNext,
  `nvpmodel` 25W. The `\slmos\ssh\` files of #1400 were not touched and not
  looked at.

## Round 2 board runs before the merge of `main` (`round-2/`)

The series of this section ran on `8528c10ed`, the head before #1863 was
merged in. They are kept as run; the section above replaces them as the
evidence for the final head.

Both boards ran clean `NET_SSHD=ON` production builds of commit `8528c10ed`
(no `-dirty` suffix: the banner and `kernel status` read `8528c10ed`).
Every boot is a cold power-on boot. A boot passes when it
reaches `slmos>`, prints no `[ERROR]` line outside the deploy skill's
known-errors list, and prints `[SSHD] autostart: listening on port 2222`.

Files, per board:

- `<board>-labctl-calls.txt`: every labctl MCP call that named the board and
  was performed, in order, with its raw result (boot captures in full). Each
  call starts with a line `### issued <time> returned <time> <tool> <args>`.
  Those two times are the development host's clock when the call was sent
  and when its result arrived; they are not labctl's clock. labctl's own
  clock appears only as `server_time` in the `power_read` results, one of
  which follows each `power_off`. The confirmation round trip of a
  destructive call (the first call that only returns a token) is left out.
  The test password is replaced by `<masked>`.
- `<board>-boots.txt`: per boot capture, the banner, the `[ERROR]` lines and
  the `[SSHD]` / `[TELNETD]` lines, extracted from the calls file.
- `<board>-hostkey-by-boot.txt`: `ssh-keyscan` of port 2222 after each boot
  and the fingerprint of the key it returned.
- `<board>-refusal-telnet.txt`, `<board>-refusal-ssh.txt`: a telnet and an
  SSH session (logged in as the test user `t1518`) in which `adduser`,
  `passwd` and `deluser` each print `refused: user management runs on the
  serial console only (#1518)` and return -13.
- `symbols-pi-5-2.txt`, `symbols-jetson.txt`: `nm` of the two production
  ELFs. The test hooks (`g_retry_sleep`, `g_attempt_hook`, their setters, the
  read-result hook, the console stand-in) are absent; the list shows the
  test-named symbols that remain.

### pi-5-2 (`round-2/pi-5-2/`), 2026-12-26

Image sha256 `7eb71b8fbc8ec49f...`. The calls file has `sdwire_info`,
`sdwire_hash` (kernel and `config.txt`) and `sdwire_ls` of the card before
the first write and after the last one, and the `sdwire_hash` after each
`sdwire_update`.

- **Series: 10 of 10 counted boots passed.** Eleven boots were run. Boot 2
  was captured with `tail=14`, so its `[ERROR]` lines cannot be checked; it
  is not counted, and the series is boots 1 and 3 to 11. Each counted boot
  has one `[ERROR]` line, the known `pcie1: link training timeout` (#1622).
- **Off time.** Each cold boot is `power_off` then `power_on`; between the
  return of one and the return of the other 13.6 to 20.0 s passed by the
  host clock (the `###` lines), and labctl's `power_on` waits out the rest of
  its own cycle delay. No longer off time is claimed.
- **Host key (#1719 item 1).** Boot 1 found no key and printed `host key:
  generated + persisted`. Boots 2 to 11 printed `host key: loaded from
  /mnt/files/etc/ssh/host_ed25519_key`, and `ssh-keyscan` returned the same
  key on all eleven boots (`SHA256:OyLvzvUH...`), equal to the console's
  `sshd fingerprint`. No boot needed a second read attempt, so these boots
  show the read path working, not the retry; the retry is shown by the QEMU
  tests above.
- **Refusals, on boot 11.** `adduser t1518` on the serial console: `ok`.
  Over telnet and over SSH all three commands were refused.
- **`ktest` run.** The card then held a `NET_SSHD=ON` boot-test kernel of the
  same commit (sha256 `aade2f2846a96c92...`). Its boot run passed, and
  `ktest` from the shell passed
  `test_user_mgmt_refused_in_ssh_session`,
  `test_user_mgmt_refused_in_ssh_session_under_shell_lock`, the three
  `test_ktest_keeps_*` tests, `test_user_mgmt_runs_on_live_console_binding`,
  `test_retry_fixture_puts_key_and_pub_back`,
  `test_autostart_short_key_read_is_retried` and
  `test_autostart_entry_retries_key_read_then_listens`.
  `test_autostart_attempt_holds_shell_lock_wait_does_not` is ignored under
  `ktest` by design (the caller holds the lock); the boot run checks it.
- **What was left on the card.** `kernel_2712.img` is again the kernel found
  at claim time (sha256 `26495c0bdb1f38ff...`), `config.txt` is unchanged,
  and no extra kernel file remains. On `/mnt/files` (the card's data
  partition) the test user's `/mnt/files/etc/passwd` and both host key files
  were removed with `rm`; the directory `/mnt/files/etc/ssh/` remains, empty.
  It existed before this round (round 1 created it), and SLM-OS has no
  command that removes a directory.

### jetson-nano-2 (`round-2/jetson-nano-2/`), 2026-12-27

Image sha256 `91a03eb807cf2461...`, booted as a session image: before each
boot `scripts/jetson-uefi-deploy.sh --session --no-reboot` from SD Linux
(`jetson-nano-2-deploy.txt`), then `power_off`, a wait, `power_on`.

- **Series: 10 of 10 boots passed.** Each capture is 1407 lines, starts with
  `Boot-mode : Coldboot`, has no `[ERROR]` line, and `kernel status` reads
  `sha 8528c10ed`.
- **Off time.** A `power_read` follows each `power_off` and another precedes
  each `power_on`; from boot 2 on their `server_time` values are 47 to 49 s
  apart. On boot 1 the second `power_read` was sent together with the wait
  and ran before it, so that boot's off time is given only by the host-clock
  `###` lines of its `power_off` and `power_on` (48.5 s between their
  returns).
- **Host key.** `/mnt/files` is a RAM disk on the Jetson until #1400, so
  every boot printed `host key: generated + persisted` and `ssh-keyscan`
  returned a different key each time. These boots show that autostart
  listens on every boot. They cannot show a stored key being read back, and
  so say nothing about the read retry on this board.
- **Refusals, on boot 1.** As on pi-5-2. The test user lived on the RAM disk
  and was gone at the next power cycle.
- **One power cycle that is not a boot of the series.** After boot 5 the
  confirmation tokens of the boot-menu key presses expired, so that power
  cycle booted the board's default image instead of SD Linux. Nothing was
  changed; the next power cycle reached SD Linux.
- **Board state.** `jetson-nano-2-check-before.txt` shows what was found: a
  session image, the entry `Boot000A` and `BootNext=000A` left by another
  task's interrupted session (#1400), which also left test files under
  `\slmos\ssh\` on the ESP. The session deploys of this series replaced that
  session image and used its entry; `--session-clear` then removed both
  (`jetson-nano-2-check-after.txt`). `SLMOS.efi`, `SLMOS.efi.prev` and
  BootOrder are the same before and after. `\slmos\ssh\` was not touched and
  is still there; the image of this series does not read it.

## Round 1 board runs (`pi-5-2/`, `jetson-nano-2/`), superseded

These files are the single boots of review round 1, kept as recorded. Round
2 changed code in the image, so they are not evidence for the final code.

One cold boot per board of a `NET_SSHD=ON` build of commit `d7457a7b5`
(`d387eed71` with `origin/main` merged in). The banner reads
`d7457a7b5-dirty` because this evidence directory was untracked in the
working tree at build time; no tracked file differed from the commit
(`git diff --quiet HEAD`). The user `t1518` existed for the run only. Every
password typed in the run, the hex echo of the console batches that carried
one, and the salt and hash of the stored scrypt line are replaced by `<pw>`,
`<salt>` and `<hash>` in these files.

### pi-5-2 (`pi-5-2/`)

Image sha256 `f7ca701f18f0cbc2...`, equal to the `sdwire_hash` of
`kernel_2712.img` on the card before power-on.

- `pi-5-2-console.txt`: every labctl serial call of the run, in order: the
  boot from power-on to `slmos>` (17.9 s; the only `[ERROR]` line is the known
  `pcie1: link training timeout`, #1622; `[SSHD] autostart: listening on port
  2222`), `kernel status`, `adduser t1518` on the console (`ok`), the three
  bad-name refusals (`adduser bad:name`, `adduser #bad`, `passwd bad:name`),
  the clean-up and `shutdown`.
- `pi-5-2-telnet.txt`, `pi-5-2-ssh.txt`: a telnet session (port 2323) and an
  SSH session (port 2222, logged in as `t1518`) from the development host.
  `adduser`, `passwd` and `deluser` each print `refused: user management runs
  on the serial console only (#1518)` and return -13.

Two console batches were sent as several commands at once; bytes typed while
a command was printing were dropped (`passwd b`, `cat /c/passwd`), and the
commands were sent again one at a time. `deluser t1518` on the console was
refused as the last user (`-7`), so the test's `/mnt/files/etc/passwd` and the
host key files it generated were removed with `rm`. The card's kernel was put
back afterwards (`sdwire_hash` equal to the hash before the run).

### jetson-nano-2 (`jetson-nano-2/`)

jetson-nano-1 was claimed by another session, so the run used jetson-nano-2.
Image sha256 `3460b78d5fc5a835...` as a session image
(`scripts/jetson-uefi-deploy.sh --session --no-reboot`), outlet off 55 s, then
power-on: `Boot-mode : Coldboot`.

- `jetson-nano-2-check-before.txt`, `jetson-nano-2-deploy.txt`,
  `jetson-nano-2-session-clear.txt`, `jetson-nano-2-check-after.txt`: the
  deploy script's output; the before and after checks are equal.
- `jetson-nano-2-console.txt`: every labctl serial call of the run, in order,
  the UEFI boot-menu steps included. The SLM-OS boot (1407 lines, 43.5 s from
  power-on to `slmos>`) has no `[ERROR]` line; `[SSHD] autostart: listening on
  port 2222`; `kernel status` shows `sha d7457a7b5-dirty`; `adduser t1518` on
  the console is `ok`; `adduser bad:name` is refused (-12).
- `jetson-nano-2-telnet.txt`, `jetson-nano-2-ssh.txt`: as for pi-5-2; all
  three commands are refused in both sessions.

`/mnt/files` is a RAM disk on the Jetson, so the test user and host key were
gone at `shutdown`.
