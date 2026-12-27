# Evidence: user management on the console only (#1518), bad names, host-key read retry (#1719 item 1)

Recorded 2026-12-26 and 2026-12-27 for the pull request of branch
`fix/1518-console-only-users` (#1886). Home paths are replaced by `~` and MAC
addresses by `<mac>` (`scripts/check-evidence-scrub.py --fix`; the bare
12-digit MACs of the UEFI boot menu were replaced before the copy).

## Round 1 fix-proofs (`fix-proofs/`)

Each run is `make test RUNTIME_TEST=OFF NET_SSHD=ON TEST_FILTER=<16 tests>` on
QEMU ARM64; the `.out.log` file is `build/test-output.log` of that run. The
mutations were made on commit `d387eed71` and reverted afterwards; each
`mutation-X.diff` is the `git diff` of the mutated tree. The banner in each
log names the tree it ran on: the three mutation logs read
`d387eed71-dirty`, and `fixed.out.log` reads `997490378-dirty`, the commit
before `d387eed71` with the change not yet committed. No log of this round
ran on a clean commit. The round-3 proofs below repeat these mutations on a
committed tree and replace them as the proof for the final code.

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
The mutations were made on an uncommitted round-2 tree and reverted
afterwards: the banners of the mutation logs read `a2baa4af5-dirty`, those
of the two unmutated runs `53b9c9eee-dirty`. No log of this round ran on a
clean commit. The commit that followed, `8528c10ed`, was more than a
comment change: it added these proof files, made
`test_sshd_hostkey_retry.c` wipe its copies of the host key when a test
ends, corrected comments in the eight source files it touched (among them
the claim that the linker drops test hooks from production kernels) and
changed `docs/ssh.md`.
The mutation runs were not repeated on it. The round-3 proofs below repeat
mutations D to I on a committed tree (m16, m17, m18, m05, m06, m10, m24,
m19) and add one for the key-copy wipe (m20); they replace this round as
the proof for the final code.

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

## Round 3 fix-proofs (`fix-proofs/round-3/`), 2026-12-27

These are the proofs for the final code. Every run is on commit
`74c29051f` (the round-2 review fixes), a clean committed tree with one
mutation applied through the Edit tool and reverted afterwards. Each
`mNN-*.out.log` starts with a header that names the commit, the diff
applied (with its sha256), the `make` command and its exit code; the rest
is `build/test-output.log` of that run. Each `mNN-*.diff` is the `git diff`
of the mutated tree, so `git apply -R` of it is the fix.

- **The final head.** `origin/main` was merged in after these runs
  (`8d41dc0d9`). Every diff still applies to that head (`git apply --check`
  passes for all 26). Of the eight files the diffs touch, the merge changed
  one, `kernel/tests/test_harness.c`, by one added line outside the lines
  the diffs touch. The mutation runs were not repeated on the merge; the
  full suites on the final head are in `gates/`.
- **Test sets.** `TEST_FILTER` takes at most 16 names, so the tests are in
  three sets: `P.filter` (16 tests: the commands, the names, `ktest`, the
  fixtures of `test_sshd.c`), `Q.filter` (16: host key codes, the retry,
  the retry fixtures) and `T.filter` (7: the autostart entry and giving
  way). Unmutated, all pass: `fixed-P.out.log` 16 of 16, `fixed-Q.out.log`
  16 of 16, `fixed-T.out.log` 7 of 7, none ignored.
- **Every mutated run failed** (`make` exit code 2), with these tests
  failing and the others of its set passing:

| Proof | Set | Mutation | Tests that fail |
|-------|-----|----------|-----------------|
| `m01` | P | the console check is `shell_session_current()->id == 0` instead of the session's console binding | `test_user_mgmt_refused_for_task_without_session`, `test_user_mgmt_runs_on_console`, `test_user_mgmt_runs_on_live_console_binding`, `test_user_mgmt_bad_names_refused`, `test_user_mgmt_fixture_puts_password_file_back`, `test_adduser_writes_to_session` |
| `m02` | P | the three commands never refuse | `test_user_mgmt_refused_in_network_session`, `..._in_ssh_session`, `..._in_ssh_session_under_shell_lock`, `..._for_task_without_session`, `test_user_mgmt_runs_on_live_console_binding`, `test_adduser_writes_to_session` |
| `m03` | P | the three commands always refuse | `test_user_mgmt_runs_on_console`, `test_user_mgmt_runs_on_live_console_binding`, `test_user_mgmt_bad_names_refused`, `test_user_mgmt_fixture_puts_password_file_back`, `test_adduser_writes_to_session` |
| `m04` | P | every name is accepted | `test_bad_names_are_refused_and_not_written`, `test_user_mgmt_bad_names_refused` |
| `m05` | P | `ktest` puts back only a console binding | `test_ktest_keeps_network_session_binding`, `test_ktest_keeps_unbound_task_unbound` |
| `m06` | P | `ktest` puts no binding back | the three `test_ktest_keeps_*` tests |
| `m07` | P | no single-run guard: a second `ktest` starts while one runs (C3) | `test_ktest_refuses_second_run`; the second run it then starts is unfiltered, so the log holds a whole suite run (1.7 MB) |
| `m08` | P | the user-management fixture removes the password file instead of putting the saved one back (C4) | `test_user_mgmt_fixture_puts_password_file_back` |
| `m09` | P | the session fixture frees every connection slot, not only its own (C1) | `test_session_fixture_leaves_client_slot` |
| `m10` | P | the SSH-session test does not pause the caller's shell lock | `test_user_mgmt_refused_in_ssh_session_under_shell_lock` |
| `m11` | Q | every failed start is retried, not only `SSHD_E_HOSTKEY_READ` | `test_host_key_wrong_size_is_damaged_without_a_read`, `test_autostart_damaged_key_is_not_retried`, `test_autostart_jitter_only_refusal_is_not_retried`, `test_autostart_entropy_refusal_from_key_load_is_not_retried` |
| `m12` | Q | two attempts instead of three | `test_autostart_two_failed_key_reads_still_start`, `test_autostart_three_failed_key_reads_refuse`, `test_autostart_attempt_holds_shell_lock_wait_does_not` |
| `m13` | Q | a missing key is reported as a read failure | `test_autostart_missing_key_is_generated_not_retried`, `test_autostart_entropy_refusal_from_key_load_is_not_retried` |
| `m14` | Q | a failed read is treated as a missing key (a new key would replace the stored one) | `test_host_key_damaged_and_unreadable_have_own_codes`, `test_host_key_short_read_is_a_read_failure`, the three `test_autostart_*_failed_key_read*` tests, `test_autostart_short_key_read_is_retried`, `test_autostart_attempt_holds_shell_lock_wait_does_not` |
| `m15` | Q | a wrong-size key is reported as a read failure | `test_host_key_damaged_and_unreadable_have_own_codes`, `test_host_key_wrong_size_is_damaged_without_a_read`, `test_autostart_damaged_key_is_not_retried` |
| `m16` | Q | a short read is reported as a wrong-size key | `test_host_key_short_read_is_a_read_failure`, `test_host_key_wrong_size_is_damaged_without_a_read`, `test_autostart_short_key_read_is_retried` |
| `m17` | Q | an attempt does not take the shell mutation lock | `test_autostart_attempt_holds_shell_lock_wait_does_not` |
| `m18` | Q | the lock is held across the waits | `test_autostart_attempt_holds_shell_lock_wait_does_not` |
| `m19` | Q | the retry fixture regenerates a key instead of putting the saved key, `.pub` and conf back (C6) | `test_retry_fixture_puts_key_pub_and_conf_back` |
| `m20` | Q | the retry fixture does not wipe its copy of the host key (the wipe of `8528c10ed`) | `test_retry_fixture_puts_key_pub_and_conf_back` |
| `m21` | Q | a missing NIC counts as a failure, not as a skip | `test_retry_fixture_skips_only_without_nic_or_carrier` |
| `m22` | Q | the suite end shuts down a network stack it did not start (C5) | `test_retry_suite_end_keeps_network_it_did_not_start` |
| `m23` | Q | the fixture ignores the listener that `net_init()` restores (C5) | `test_retry_fixture_leaves_listener_net_init_restores` |
| `m24` | T | `sshd_autostart()` starts once, without the retry | `test_autostart_entry_retries_key_read_then_listens`, `test_autostart_entry_reads_stored_key_without_waiting` |
| `m25` | T | the retry ignores an `sshd start` or `sshd stop` made during a wait (C2) | `test_autostart_gives_way_to_stop_during_first_wait`, `..._second_wait`, `test_autostart_gives_way_to_start_on_another_port` |
| `m26` | T | the retry ignores the network going down during a wait (C2) | `test_autostart_stops_when_network_goes_down_during_wait` |

Where each round-2 review finding is proved:

| Finding | Proof |
|---------|-------|
| C1 fixture freed live connections | `m09` |
| C2 retry undid `sshd stop`, ignored the network going down | `m25`, `m26`; `test_autostart_keeps_trying_after_net_restart_during_wait` is the positive case (passes in `fixed-T`) |
| C3 second `ktest` while the lock is paused | `m07` |
| C4 fixture removed the password file | `m08` |
| C5 fixture and the listener `net_init()` restores; which network the suite may stop | `m22`, `m23`, `m21` |
| C6 fixture test did not compare the conf or cover an absent `.pub` | `m19`, `m20` (the test is the fix; it fails when the fixture loses any of the three files or keeps the key copy) |
| C7 test code in production images | no mutation: `gates/symbols-*.txt` below |
| C8 comments and docs | no proof (text only) |
| Console check, names, always-refuse | `m01` to `m04` |
| Retry only for `SSHD_E_HOSTKEY_READ`, entropy never retried, three attempts, missing key against failed read | `m11` to `m16` |
| Round-2 mutations D, E, E2, F, F2, G, H, I, rerun | `m16`, `m17`, `m18`, `m05`, `m06`, `m10`, `m24`, `m19` |

Changes of round 3 that have no mutation proof, because they change only
test code or text and no behaviour of the image: the stack-cycling tests
skip while a telnet or SSH session is open (it would be cut off; the skip
shows as IGNORE in the log), the `secure_zero` of the tests' stack copies
other than the fixture's (m20 covers the fixture's), the comment and doc
corrections, and the removal of `sshd_autostart_test_start` from production
builds (shown by the symbol lists).

## Gate runs on the merged head (`gates/`), 2026-12-27

Run through a login shell on `8d41dc0d9`, the round-3 fixes with
`origin/main` merged in, one after the other. The banners read
`8d41dc0d9-dirty`: the build counts untracked files, and the round-3 proof
files were in the tree, not yet committed. No tracked file differed from
the commit when the runs started. The commits after `8d41dc0d9` on this
branch add files under `docs/evidence/` only.

| File | Command | Result |
|------|---------|--------|
| `make-test.log`, `make-test.test-output.log` | `bash -lc 'make test'` | exit 0, `[PASS] All test suites passed!` |
| `make-test-NET_SSHD.log`, `make-test-NET_SSHD.test-output.log` | `bash -lc 'make test NET_SSHD=ON'` | exit 0, `[PASS] All test suites passed!`; none of the tests of this change is ignored |
| `check-braces.log` | `bash -lc 'make check-braces'` | exit 0, 0 violations |

Each `.log` is the output of `make` with a last line `rc=<exit code>`; each
`.test-output.log` is `build/test-output.log` of that run.

### Test code in the production images (`gates/symbols-*.txt`)

The test sources are linked into production images (#1777), so the test
hooks of this change cannot be shown absent as a whole. The two files are
taken from the production ELFs the boards ran (`26e1d9cc5`, `NET_SSHD=ON`;
the sha256 of each `slmos.bin` is in the file's header and equals the image
of the board section below). Each has three parts, with the command line of
each part in the file:

1. `nm | grep -E` for the hooks a production path would consult and the
   test-only entry points (`sshd_autostart_test_start`,
   `sshd_autostart_test_set*`, `sshd_test_take_client_slot`,
   `sshd_test_slot_in_use`, `host_key_test_*`, `g_retry_sleep`,
   `g_attempt_hook` and the others of the pattern in the file): no match,
   grep exit 1. `sshd_autostart_test_start` is compiled only under
   `ENABLE_BOOT_TESTS`; it is not in these images.
2. `nm | grep -E` for the test-named symbols that are in the image. The
   `sshd_test_*` hooks are listed there with the rest. A name marked `[new]`
   does not occur in the `kernel/` sources of `origin/main`: this change
   adds `g_run_busy`, `test_harness_ktest`, `test_harness_run_busy`
   and `test_harness_run_keeping_session`.
3. For each symbol of part 2, the functions whose instructions name it
   (`objdump -d`). `test_harness_register_shell` (the only code that
   registers `ktest`), `test_harness_run_all` and `test_harness_init` are
   referenced from nothing: their call sites are compiled only under
   `ENABLE_BOOT_TESTS`. `cmd_ktest` is referenced only from
   `test_harness_ktest`, and that and every other symbol of part 2 only from
   functions of `kernel/tests/`.

What this shows: nothing this change adds to a production image can be
called or written at run time through a direct call or a direct address
load, since the only entry to the test functions is the `ktest` command,
which a production image never registers. What it does not show: a pointer
kept in a data table (the disassembly lists instructions only). The one
table concerned, the shell's command table, gets `cmd_ktest` only through
`test_harness_register_shell`. `ktest` was not typed on a board in this
round.

## Round 3 board runs on the final head (`round-3/`), 2026-12-27

These are the runs the PR rests on. Both boards ran clean `NET_SSHD=ON`
production builds of `26e1d9cc5` (banner and `kernel status` read
`26e1d9cc5`, no `-dirty`), the head with the round-3 fixes, `origin/main`
merged in and the proof files committed. `git log HEAD..origin/main` was
empty when each series started (11:20 and 11:56 UTC) and when the last one
ended. Every boot is a cold power-on boot. A boot passes when it reaches
`slmos>`, prints no `[ERROR]` line outside the deploy skill's known-errors
list, and prints `[SSHD] autostart: listening on port 2222`. The files are
those of the `8528c10ed` section below, with these differences:

- **The `###` lines of `<board>-labctl-calls.txt`.** `returned` is the
  development host's clock when the result arrived. `issued` is the host's
  clock when the call was written into the agent's message, not when it
  started: the calls of one message run one after the other, so a call can
  start long after its `issued` time (a `power_on` written in the same
  message as a `power_off` shows an `issued` time before that `power_off`
  returned). Off times are therefore taken from the return of `power_off`
  to the return of `power_on`.
- `<board>-refusal-ssh.txt` starts with the client's command line and ends
  with the login lines of its `-v` output; `<board>-refusal-ssh-v.txt` is
  the whole `-v` output. The line `Authenticated to <address>
  ([<address>]:2222) using "password".` shows that the session in which the
  commands were refused was a logged-in SSH session of the test user.
- `jetson-nano-2-waits.txt`: the start and end of each wait, by the host's
  clock.
- `pi-5-2-staged-image-sha256.txt`: `sha256sum` on the host of the image
  built and of the copy staged for labctl.

**The retry was not provoked on a board.** No boot of either series needed a
second attempt, and no safe way to make a read of an existing key file fail
on a board was found (it would take a fault in the card or in the
filesystem). The retry is shown by the QEMU tests only (`fix-proofs/`).

### jetson-nano-2 (`round-3/jetson-nano-2/`)

Image sha256 `979d46e8c407f4e0...` (build 20261227111208), booted as a
session image: before each boot `scripts/jetson-uefi-deploy.sh --session
--no-reboot` from SD Linux (`jetson-nano-2-deploy.txt`), then `power_off`,
the wait, `power_on`.

- **Custody.** The claim reported `activity_since_your_release: true`.
  `get_custody` (in the calls file) shows four holders since the last
  release, none with a declared change left in place. The `--check` before
  the series (`jetson-nano-2-check-before.txt`) equals the fingerprint of
  that release: `SLMOS.efi` `96acf75bb19ad09e`, `SLMOS.efi.prev`
  `b56eb010c6ec4785`, BootOrder `0009,0001,...`, no session image,
  `nvpmodel` 25W.
- **Series: 10 of 10 boots passed.** Each capture is 1407 lines, starts with
  `Boot-mode : Coldboot`, has no `[ERROR]` line, prints `[SSHD] autostart:
  listening on port 2222` and `[TELNETD] autostart: listening on port 2323`,
  and `kernel status` reads `sha 26e1d9cc5` on all ten. On boot 4 the
  console's echo of the typed command reads `kurnel status` (one echoed
  byte damaged on the line); the command ran and printed the status.
- **Off time, and how the wait was made.** After `power_off` returned, a
  `sleep 47` ran on the development host in a message of its own
  (`jetson-nano-2-waits.txt`), and `power_on` was sent in the message after
  it. From the return of `power_off` to the return of `power_on` the outlet
  was off 57.7, 51.3, 53.9, 50.8, 51.5, 51.0, 50.8, 51.1, 51.3 and 50.7 s.
  A `power_read` follows each `power_off` (0 W, outlet off) and another
  precedes each `power_on`; their `server_time` values, labctl's clock, are
  48 to 57 s apart.
- **Host key.** A new key on every boot (`/mnt/files` is a RAM disk until
  #1400), so these boots do not show a stored key being read.
- **Refusals, on boot 1.** `adduser t1518` on the serial console: `ok`. Over
  telnet and over SSH (`Authenticated ... using "password"`) all three
  commands were refused with -13. The test user was gone at the next power
  cycle.
- **Board state.** `--session-clear` removed the session image and its boot
  entry; the `--check` in `jetson-nano-2-check-after.txt` equals the one
  before. The default image was then booted once from cold to `slmos>` and
  the board switched off, as found. labctl changes 695 (stage) and 699
  (revert).

### pi-5-2 (`round-3/pi-5-2/`)

Image sha256 `7737e0f78f6f82f6...` (9154168 bytes, build 20261227110958);
`pi-5-2-staged-image-sha256.txt` shows the same digest for the build and
the staged copy, and the `sdwire_hash` after the `sdwire_update` equals it.

- **Custody.** The claim reported `activity_since_your_release: true`.
  `get_custody` shows five holders since the last release (tasks #1838 and
  #1903), each with its changes reverted. Before the first write every file
  of the last fingerprint was hashed again and equalled it:
  `kernel_2712.img` `26495c0b...`, `config.txt` `b72050f2...`,
  `slmstore/files.lfs` `49de00e2...`; `sdwire_ls` showed no leftover file.
- **Series: 10 of 10 boots passed.** Each capture is 221 lines, has the one
  known `[ERROR]` line (`pcie1: link training timeout`, #1622), and prints
  `[SSHD] autostart: listening on port 2222` and `[TELNETD] autostart:
  listening on port 2323`. `kernel status` on boots 1 and 10: `sha
  26e1d9cc5`, `staged image: none`, `active kernel: kernel_2712.img
  (9154168 bytes)`. Between boots the power was cut without a shutdown and
  restored after labctl's 5 s cycle delay (6.4 to 7.4 s off).
- **Host key.** Boot 1 printed `host key: generated + persisted`; boots 2 to
  10 printed `host key: loaded from /mnt/files/etc/ssh/host_ed25519_key`,
  and `ssh-keyscan` returned the same key after all ten
  (`pi-5-2-hostkey-by-boot.txt`). Nine cold boots read the stored key at the
  first attempt.
- **Refusals, on boot 10.** `adduser t1518` on the serial console: `ok`.
  Over telnet and over SSH (`Authenticated ... using "password"`) all three
  commands were refused with -13.
- **Board state.** At the prompt the password file and the host key pair
  were removed and the board shut down; `sdwire_update` put the board's own
  kernel back and deleted the test kernel. `sdwire_hash` afterwards:
  `kernel_2712.img` `26495c0b...` and `config.txt` `b72050f2...` as found;
  `slmstore/files.lfs` changed, as LittleFS wrote to it (`3068f739...` at
  release; the empty directory `/mnt/files/etc/ssh` stays). The board's own
  kernel was then booted once from cold: capture 11 of `pi-5-2-boots.txt`,
  banner `c145bd4d`, `slmos>` reached, `kernel status` `sha c145bd4d`. The
  board was shut down and switched off, as found. labctl changes 700
  (stage) and 703 (revert).

## Board runs after the merge of #1894 (`round-2/merged-e8b1736e7/`), 2026-12-27, replaced

Replaced by the round-3 series above: `e8b1736e7` is not the final head.
After the `f56e3e1c9` series below had passed, `origin/main` moved a third
time (#1894, which changes the page allocator, the virtual memory code, the
system calls and the ELF loader, all in the image). It merged into the
branch without conflicts as `e8b1736e7`. Both series were run again on clean
`NET_SSHD=ON` production builds of that commit (banner and `kernel status`
read `e8b1736e7`). The pass rule and the file layout are those of the
`8528c10ed` section. The symbol check and the `ktest` run were not repeated.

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
  the host and then `power_on`; from the return of `power_off` to the return
  of `power_on` the outlet was off 48.0 to 50.7 s (50.7 s on boot 1, which
  an earlier version of this page gave as within 48 to 50 s). A `power_read`
  follows each `power_off` (0 W, outlet off); none precedes the `power_on`.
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
  and then `power_on`; from the return of `power_off` to the return of
  `power_on` the outlet was off 48.6 to 49.9 s. A `power_read` follows each
  `power_off` (0 W,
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
  lines; see the round-3 section for what `issued` means), and 50.6 to
  52.3 s to the return of that `power_on`. A `power_read` follows each `power_off` and another precedes each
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
  Those two times are the development host's clock when the call was written
  into the agent's message (a call can start later than that: the round-3
  section explains) and when its result arrived; they are not labctl's
  clock. labctl's own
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
  returns). Over the ten boots that return-to-return time was 48.5 to
  50.9 s.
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
  `\slmos\ssh\` on the ESP. **This series changed another task's board
  state without asking:** its session deploys overwrote that task's
  `SESSION.efi`, its first boot consumed that task's BootNext, and
  `--session-clear` then deleted that task's `Boot000A` together with the
  image (`jetson-nano-2-check-after.txt`). The other task's session could
  not be resumed after that. The right step was to message the orchestrator
  before the first deploy; later series did not meet another task's state. `SLMOS.efi`, `SLMOS.efi.prev` and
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
