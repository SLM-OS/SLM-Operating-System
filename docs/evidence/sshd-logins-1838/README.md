# SSH password checks one at a time (#1838): raw evidence

Recorded 2026-12-26 and 2026-12-27 (UTC). MAC addresses and home paths are
scrubbed (`scripts/check-evidence-scrub.py --fix`).

**Test passwords.** Nine `labctl-calls` files of the board runs
(jetson-nano-1 on `f75cff84b`, `5f95dd8ab`, `67fd09a2b`, `efff0b638` and
`ed2d90a3a`; pi-5-2 on the last four) were committed with the
`adduser tester <password>` call and its console echo in clear text, 18
occurrences. They are masked in the files now (`<password masked>`); the
commits before that still hold them, because history is not rewritten.
Those nine passwords are burnt and must not be used again. Each was a
random throwaway for one boot of a test user `tester`: on jetson-nano-1
the user lived on a RAM disk that ended with the boot, and on pi-5-2 the
`passwd` file was removed from the card's store before the shutdown of
the same run. No other form of them (hex, base64, command lines, the
`bytes_hex` plans of confirmation calls, which the call records leave
out) is in this directory; the QEMU consoles were masked by the test
script before they were copied. Later runs use new random passwords,
masked before any commit: the runs of `7ec06d77f` used two more (one on
pi-5-2, one on jetson-nano-2), which were masked in every form (clear
text, hex with and without spaces, base64) in the scratch copies before
the files were copied here, so no commit holds them.

In the files of `7ec06d77f`, paths of the session's scratch directory
(the scratch worktrees the builds and mutations ran in) were shortened to
the part below it, and jetson-nano-2's MAC address in its bare 12-digit
form and its SSD's serial number in the UEFI boot menu were replaced by
hand (`<mac>`, `<serial>`).

The directory holds four generations of files:

- **Final head, `7ec06d77f`.** The code after review round 2: commits
  `6c1938014`, `099636168` and `7ec06d77f` on top of a merge of
  `origin/main` (`02eaf7c81`, #1901). Every gate, the live QEMU run and
  both board runs under "Final head" below were made from a clean tree at
  `7ec06d77f` (banners `7ec06d77f`, no `-dirty` mark). The commit after it
  changes only docs, a comment in `scripts/test-sshd-logins.sh` and this
  directory. These files carry `7ec06d77f` in their names; the fix-proofs
  carry `round3-`.
- **Round 1 code on its last merge, `ed2d90a3a`.** Commit `09bebc4f8`
  (the fixes of review round 1) with `origin/main` (`0a4f80a0e`, #1909)
  merged in. Its gates, live QEMU run and board runs are under "Round 1
  code" below; their fix-proofs carry `round2-`. `docs/` quotes from them
  only where it names the build.
- **The round 1 code on four earlier merges of `main`** (`f75cff84b`,
  `5f95dd8ab`, `67fd09a2b`, `efff0b638`). `main` moved four times while
  the runs were being made, and each time the gates, the QEMU run and the
  board runs were made again on the new merge. They are listed under
  "Earlier merges of `main`".
- **Earlier builds** (`68a4f8485`, the queue; `23ddc09d3`, the queue and
  the heap region for scrypt's buffer). They are kept as the record of the
  first review round and are listed under "Earlier builds" at the end.
  Nothing in `docs/` quotes a number from them any more.

## Final head (`7ec06d77f`, clean tree, 2026-12-27)

`images-sha256.txt` has the sha256 of each board image as built.

### Gates

| File | What |
|---|---|
| `gate-7ec06d77f-status.txt` | head, number of uncommitted files, start time, host load, and the end time of each gate. The count reads 0 at the start and 2 at the end: `docs/ssh.md` and this README were edited at about 11:21 UTC, during `check-braces` and after both `make test` runs had ended (11:21:01) |
| `gate-7ec06d77f-make-test.log`, `-make-test-console.log` | `bash -lc 'make test'`: exit 0, `PASSED - All tests passed` |
| `gate-7ec06d77f-make-test-NET_SSHD.log`, `-NET_SSHD-console.log` | `bash -lc 'make test NET_SSHD=ON'`: exit 0; console banner `7ec06d77f` |
| `gate-7ec06d77f-check-braces.log` | `bash -lc 'make check-braces'`: 0 violations |

The three ran one after the other (10:44 to 11:22 UTC) while other
sessions built and tested on the host (load average about 7). CI on
`7ec06d77f`: 141 of 141 checks passed.

### QEMU ARM64: `make test-sshd-logins`

`qemu-7ec06d77f-logins.txt`, `-console.log`, `-host-load.txt` (11:20 to
11:57 UTC, exit 0). PASS: 153 of 153 logins in 51 rounds (34 of 34 with 2
at once, 51 of 51 with 3, 68 of 68 with 4). The slowest login of a round
took 15.7 to 26.6 s with 2 at once, 23.7 to 40.2 s with 3 and 32.2 to
51.5 s with 4, so the closest round had 8.5 s to spare against the 60 s
deadline. One check took 7.7 to 13.4 s (mean 10.9 s; the differences
between the logins of a round, 102 values). A login alone took 8.5 to
12.5 s; 5 of 5 logins beside three guessing clients took 30.9 to 45.9 s
(bound 60.0 s); 21 guesses: 19 checked and denied (6, 6 and 7 by client; 6,
6 and 6 during the 190.8 s of the timed logins) and 2 connections closed
by the server. No `[ERROR]` or `PANIC` line on the console. The host was
not idle: load average 5.2 to 14.2 in the 5-minute samples. The `qemu=`
column read 1 to 2 and counts this run's own QEMU, so 0 to 1 other QEMU
ran beside it; that other one was this session's own (the test-kernel
runs of the fix-proofs below).

### pi-5-2 (cold boots from the SD card)

| File | What |
|---|---|
| `pi-5-2-7ec06d77f-labctl-calls.txt` | every labctl call with its raw result, from the health check and the claim to the release: custody block (the card matched the last fingerprint), `sdwire_info`, the kernel swap, `sdwire_hash` of the kernel on the card (`e3c307c97975...`, the build's sha256), `ls /mnt/files/etc` before `adduser` (only `ssh/`: no `passwd` file was there to keep), each console command, the clean-up, `record_change` and the release statement |
| `-console-3-boots.txt` | the board's console over the whole run. Boot 1: banner `7ec06d77f`, `slmos>` after 18.0 s, host key generated and saved; the only `[ERROR]` line is the known pcie1 link-training one (#1622). Boot 2: `host key: loaded from /mnt/files/etc/ssh/host_ed25519_key`. Boot 3: the `main` build of the #1900 control |
| `-logins.txt` | 153 of 153 in 51 rounds, slowest 3.0 s; alone 1.0 to 1.3 s; 40 of 40 beside three guessing clients (`--guess-pause 0`), 1.8 to 2.5 s against a bound of 9.4 s; 210 guesses: 186 checked and denied (62, 62, 62 by client; 61, 61, 62 during the 127.1 s of the timed logins), 24 connections reset because all four session slots were taken |
| `-stop{1,2,3}-held-session.txt`, `-logins-during-stop.txt`, `-logins-after-restart.txt` | three `sshd stop` calls from the console with one open shell session and rounds of 3 logins running. Stop 1 ended two checks that waited for their turn and one in progress (`cancelled=3`), stop 2 one in progress (it came 2 s after the first round began, nothing was waiting), stop 3 one waiting and one in progress (`cancelled=6`). 18 of 18 logins after each restart. Last `sshd status`: `accepted=497 kex_ok=305 kex_fail=186 active=0 cancelled=6 reaped=0`, no `pw_not_checked` field |
| `-boot2-logins-stored-key.txt` | second cold boot: the stored host key was loaded and 18 of 18 logins with the stored `passwd` succeeded (#1890) |
| `-stop-start-times.txt` | every stop and every `sshd start` after it, with times: the #1900 table for this board, the control included |
| `-ctl-head-*.txt`, `pi-5-2-main-02eaf7c81-ctl-main-*.txt` | the #1900 control (below) |

The run removed its `passwd` file and both host-key files from the card's
store, restored the board's own kernel (card hash equal to the one found)
and left the board off, as found.

### jetson-nano-2 (UEFI-direct, cold boot through `--session --no-reboot`)

jetson-nano-1 was held by another task, so this run used jetson-nano-2.
Clock governor in auto mode (not `clocks fixed`); SD Linux power mode 25W
before and after.

| File | What |
|---|---|
| `jetson-nano-2-7ec06d77f-labctl-calls.txt` | every labctl call with its raw result: health check, claim and custody block (the board matched the last fingerprint), the F11 boot-manager steps to SD Linux, `power_read` around the power-off and power-on, `kernel status` (`sha 7ec06d77f`), `clocks` at the start and at the end (730 MHz CPU, 204 MHz EMC, idle; 5 and 41 clock changes), `ifconfig`, `ls /mnt/files/etc`, each console command, `record_change`, the release statement |
| `-deploy-and-boot-state.txt` | `nvpmodel -q`, `jetson-uefi-deploy.sh --check` before and after (the same; an `SLMOS.efi.prev` that an earlier holder left was there before and was not touched), the session deploy (`SESSION.efi sha256=f4a7a32387b14843`, the build's) and `--session-clear` |
| `-console.txt` | the board's console from before the deploy to the end: the cold boot after 56 s off (`power_off` answered at about 12:01:04, `power_on` sent at about 12:02:03, by the session's clock; the two `power_read` calls around them were 56.1 s apart by labctl's `server_time`, 12:01:06.7 and 12:02:02.9), `Boot-mode : Coldboot`, banner `7ec06d77f`, `slmos>` 41.7 s after the capture began, no `[ERROR]` line, and every console line of the login and stop runs |
| `-logins.txt` | 153 of 153 in 51 rounds, slowest 1.6 s; alone 0.7 s; 40 of 40 beside three guessing clients (`--guess-pause 0`), 0.9 to 1.4 s against a bound of 6.4 s; 234 guesses: 226 checked and denied (76, 75, 75 by client; 74, 74, 74 during the 85.6 s of the timed logins), 8 connections reset |
| `-stop1-*`, `-stop2-*`, `-stop3-*` | three `sshd stop` calls. Stops 1 and 2 (rounds of 3 beside a held session; rounds of 4) each ended one check in progress and none that waited: a check takes 0.3 s on this board, so the queue is seldom occupied. Stop 3 was sent while three guessing clients kept the queue full and ended one connection before its check, one that waited for its turn and one in progress (`cancelled=5`). 18 of 18 logins after each restart. Last `sshd status`: `accepted=621 kex_ok=355 kex_fail=261 active=0 cancelled=5 reaped=0` |
| `-stop-start-times.txt` | every stop and every `sshd start` after it, with times |

The `logins-during-stop` files end in `FAIL` on purpose: the logins after
the stop are refused, which is what the stop is for. One console line of
stop 3 has stray bytes in it (#1908).

### #1900 control: `sshd start` after a stop, `main` against this change

On pi-5-2, a `main` build (`02eaf7c81`, NET_SSHD=ON) and the head build
each ran with one logged-in session held open and one connection that
had sent nothing (`-preauth-connection.txt`), then `sshd stop`, then
`sshd start` at about 5 s, 60 s and 125 s. Rounds of 2 logins ran beside
them, but what the two arms have in common at the stop is only those two
connections, which the server closed: on the head build the stop also
ended logins in flight ("4 sessions asked to end"); on the `main` build
no login was in flight at the stop (its console says only `[SSHD]
stopped`, and its login rounds had ended, one of them with the
`Permission denied` that #1838 fixes). So the control shows the refusal
after a stop that closed a logged-in session and a silent connection
from the server's side, on both builds; it does not show a `main` stop
with a login in flight.

| Build | +5 s | +60 s | +125 s |
|---|---|---|---|
| `main` `02eaf7c81` | refused (5.0 s) | refused (59.9 s) | listening (125.0 s) |
| head `7ec06d77f` | refused (5.0 s) | refused (60.1 s) | listening (125.1 s) |

So the refusal is on `main` and is not caused by this change. Over all
stops of these runs: pi-5-2 8 of 8 starts within 120 s refused (6 on
the head build, 2 on `main`) and 5 of 5 at about 125 s listening;
jetson-nano-2 6 of 6 within 62 s refused and 3 of 3 at about 125 s
listening; 14 of 14 in all. (An earlier version of this file and of
`docs/ssh.md` said 7 of 7 for pi-5-2, a miscount of the same rows.) The `main` build also shows
the defect this change fixes (`1 of 2 logins ok ... Permission denied` in
`-ctl-main-logins-during-stop.txt`).

### Fix-proofs of review round 2 (`round3-proof-*`)

Each `.diff` takes one fix (or one property a test must hold) out; each
applies to `7ec06d77f` (`git apply --check`). Each `.log` is the run of
the named tests with the diff applied, made in a scratch worktree at
`099636168`, the commit before the merge of `main` and the console-line
commit (first line of the log: `commit under test`; kernel banners read
`099636168-dirty`). `round3-proof-baseline-no-mutation.log` is the same
test selection without a diff: exit 0, 14 tests pass.

| Diff | What it takes out | Test that fails with it |
|---|---|---|
| `c1-no-recheck-with-turn` | the second look at the cancel request once the turn is taken | `test_cancel_seen_with_the_turn_taken_derives_nothing` |
| `c2-reaper-skips-logged-in` | reclaiming the slot of a logged-in session whose task is gone | `test_dead_logged_in_sessions_give_everything_back` |
| `c3-queue-ignores-lost-client` | a waiter whose client has gone leaves the queue | `test_lost_client_gives_up_its_place_in_the_queue` |
| `c4-unknown-user-asks-for-main-buffer-only` | every scrypt request refused is "no memory" for all | `test_each_scrypt_request_refused_is_nomem_for_all` |
| `c5-stop-during-read-wait-is-kex-failure` | a stop while waiting for the client counts as a stop | `test_stop_while_waiting_for_the_client_is_a_stop` |
| `c6-denials-outside-the-measured-interval-count`, `c6-guessing-thread-failure-ignored`, `c6-final-status-read-failure-ignored`, `c7-logins-alone-not-held-to-the-limit` | checks of `scripts/sshd-logins.py` and `scripts/test-sshd-logins.sh` | `scripts/tests/test-sshd-logins.sh` (the self-test) |
| `c8-disconnect-send-result-dropped` | the result of sending the disconnect message is reported | `test_stop_during_queued_check` |
| `c9-shrink-stays-when-it-cannot-move`, `move-shrunk-block-never-moves` | a shrunk block leaves the large region, or the shrink fails | `test_shrink_that_cannot_leave_the_large_region_fails`, `test_large_region_boundary_is_the_requested_size` |
| `e5-turn-not-in-queue-order` | the turn goes in queue order | `test_guessing_checks_do_not_keep_right_password_out`: with 3 guessing tasks 10 checks ran ahead of the first right-password check (the bound is 3) |
| `e6-no-turn-reported-as-wrong-password` | a check that got no turn is reported as busy | `test_check_without_turn_reports_busy` (expected -12, got -3) |
| `kill-turn-is-a-flag-not-a-pi-mutex` | the task whose turn it is cannot be killed in the middle of it | `test_killed_waiter_does_not_block_the_queue` |
| `wipe-password-copy-not-wiped` | the session's copy of the password is wiped when it ends early | `test_stop_during_queued_check`, `test_kill_of_queued_session_keeps_nothing` |

## Round 1 code on its last merge (`ed2d90a3a`, clean tree, 2026-12-27)

### Gates

| File | What |
|---|---|
| `gate-ed2d90a3a-status.txt` | head, number of uncommitted files (0 at the start and at the end), start time, host load, and the exit code and end time of each gate |
| `gate-ed2d90a3a-make-test-NET_SSHD.log`, `-NET_SSHD-console.log` | `bash -lc 'make test NET_SSHD=ON'`: exit 0, `PASSED - All tests passed`; the second file is the test kernel's console |
| `gate-ed2d90a3a-make-test.log`, `-make-test-console.log` | `bash -lc 'make test'`: exit 0; console banner `ed2d90a3a` |
| `gate-ed2d90a3a-check-braces.log` | `bash -lc 'make check-braces'`: 0 violations |

The three ran one after the other (07:55 to 08:30 UTC); other sessions
were building and testing on the host (load average about 4 at the start).

### QEMU ARM64: `make test-sshd-logins`

`qemu-ed2d90a3a-logins.txt`, `-console.log`, `-host-load.txt` (08:34 to
09:07 UTC). PASS: 153 of 153 logins in 51 rounds (34 of 34 with 2 at once,
51 of 51 with 3, 68 of 68 with 4). The slowest login of a round took 14.2
to 23.0 s with 2 at once, 24.3 to 35.0 s with 3 and 29.4 to 47.2 s with 4,
so the closest round had 12.8 s to spare against the 60 s deadline. A
login alone took 8.4 to 9.8 s; 5 of 5 logins beside three guessing clients
took 33.3 to 36.2 s (bound 51.9 s); 20 guesses, 19 checked and denied (6,
7 and 6 by client) and 1 connection closed by the server. No `[ERROR]` or
`PANIC` line on the console. The host was not idle: load average 6.1 to
9.9 over the run. The `qemu=` column of the 5-minute samples read 1 to 3
and counts this run's own QEMU, so 0 to 2 QEMU processes of other sessions
ran beside it.

### jetson-nano-1 (UEFI-direct, cold boot through `--session --no-reboot`)

Clock governor in auto mode (not `clocks fixed`); SD Linux power mode 25W
before and after (`-sd-linux-state-before.txt`, `-after.txt`).

| File | What |
|---|---|
| `jetson-nano-1-ed2d90a3a-labctl-calls.txt` | every labctl call of the run with its raw result: claim and custody block, `power_read` (labctl's `server_time`) around the power-off and power-on, the boot capture's preview, `kernel status`, each console command, `record_change`, the release statement |
| `-check-before.txt`, `-check-after.txt` | `jetson-uefi-deploy.sh --check`: the same before and after |
| `-deploy.txt` | session deploy: `SESSION.efi sha256=0e7c82e823b59284`, the build's |
| `-boot-capture.txt` | the cold boot after 56.5 s off, from the answer of the `power_off` call (08:35:17.7) to the sending of the `power_on` call (08:36:14.2), both by the session's clock; the two `power_read` calls around them were 58.5 s apart by labctl's `server_time`: `Boot-mode : Coldboot`, banner `ed2d90a3a`, `slmos>` after 34.1 s, no `[ERROR]` line; `[WARN]` lines are the RAM-disk notice and the three known USB hub lines (#1852). `kernel status` printed `sha ed2d90a3a` |
| `-logins.txt` | 153 of 153 in 51 rounds, slowest 1.6 s; alone 0.6 to 0.7 s; 40 of 40 beside three guessing clients (`--guess-pause 0`), 0.9 to 1.6 s against a bound of 6.5 s; 239 guesses, all checked and denied (80, 79, 80 by client) |
| `-held-session-during-stop.txt`, `-logins-during-stop.txt`, `-logins-after-restart.txt` | first `sshd stop` from the console with one open shell session and rounds of 3 logins running: `4 sessions asked to end`, `active=0`, the shell session closed. `sshd start` right after it worked, and 18 of 18 logins followed |
| `-held-session-during-stop-2.txt`, `-logins-during-stop-2.txt`, `-logins-after-restart-2.txt` | second stop: `3 sessions asked to end`, `cancelled=2 reaped=0`. `sshd start` right after it was refused (#1900), the one 2 min 28 s later worked, and 18 of 18 logins followed. Last `sshd status`: `accepted=555 kex_ok=311 kex_fail=242 active=0 cancelled=2 reaped=0`, no `pw_not_checked` field |
| `-session-clear.txt` | clean-up |

### pi-5-2 (cold boot from the SD card)

| File | What |
|---|---|
| `pi-5-2-ed2d90a3a-labctl-calls.txt` | every labctl call with its raw result: claim and custody block (another holder since the last claim; the card matched the last fingerprint), `sdwire_info`, the kernel swap, `sdwire_hash` of the kernel on the card (`22b4b8e2c5683d58...`, the build's sha256), the boot capture (`slmos>` after 18.2 s, banner `ed2d90a3a`; the only `[ERROR]` is the known pcie1 link-training line, #1622), `kernel status`, each console command, the clean-up (test user and host key removed, `shutdown`, the kernel renamed back, its hash `26495c0bdb1f38ff...` as found), the release statement |
| `-logins.txt` | 153 of 153 in 51 rounds, slowest 3.0 s; alone 1.0 to 1.3 s; 40 of 40 beside three guessing clients (`--guess-pause 0`), 1.8 to 2.5 s against a bound of 9.4 s; 214 guesses: 188 checked and denied (63, 62, 63 by client), 26 connections reset because all four session slots were taken |
| `-held-session-during-stop.txt`, `-logins-during-stop.txt`, `-logins-after-restart.txt` | first `sshd stop`: `4 sessions asked to end`, `active=0`. `sshd start` right after it worked; 18 of 18 logins followed |
| `-held-session-during-stop-2.txt`, `-logins-during-stop-2.txt`, `-logins-after-restart-2.txt` | second stop: `3 sessions asked to end`, `cancelled=1 reaped=0`. `sshd start` 2 min later was refused (#1900), the one 4 min 17 s after the stop worked, and 18 of 18 logins followed. Last `sshd status`: `accepted=489 kex_ok=297 kex_fail=191 active=0 cancelled=1 reaped=0`, no `pw_not_checked` field |

The `logins-during-stop` files end in `FAIL` on purpose: the logins after
the stop are refused, which is what the stop is for. The stray console
byte of #1908 was not seen on either board in this run.

## Earlier merges of `main` (the same code, 2026-12-27)

| Merge | `main` at | Gates | QEMU `make test-sshd-logins` | jetson-nano-1 | pi-5-2 |
|---|---|---|---|---|---|
| `f75cff84b` | `ac0ead9d3` | all exit 0 | 153 of 153, slowest 57.4 s | 153 of 153, slowest 1.7 s; 40 of 40 | not run |
| `5f95dd8ab` | `e6f928ae5` (#1863) | all exit 0 | 153 of 153, slowest 51.1 s | 153 of 153, slowest 1.6 s; 40 of 40 | 153 of 153, slowest 3.0 s; 40 of 40 |
| `67fd09a2b` | `66322876c` (#1896) | `make test NET_SSHD=ON` exit 2 once (below); `make test`, `check-braces` exit 0 | 153 of 153, slowest 48.9 s | 153 of 153, slowest 1.8 s; 40 of 40 | 153 of 153, slowest 3.0 s; 40 of 40 |
| `efff0b638` | `dd5f61f2b` (#1894) | all exit 0 | 153 of 153, slowest 45.1 s | 153 of 153, slowest 1.7 s; 40 of 40 | 153 of 153, slowest 3.0 s; 40 of 40 |

Their files have the same names as the final head's, with the merge's sha
(`gate-<sha>-*`, `qemu-<sha>-*`, `jetson-nano-1-<sha>-*`, `pi-5-2-<sha>-*`).
Notes on them:

- **`67fd09a2b`, `make test NET_SSHD=ON`** failed once in
  `test_link_status_falls_back_after_silent_notification_timeout`, a
  cdc_ecm test with a 10 ms window, on a loaded host (#1907;
  `gate-67fd09a2b-make-test-NET_SSHD-run1-failed-cdc_ecm-test*.log`). The
  test is not part of this change; the gate passed on the two merges after
  it.
- **`5f95dd8ab`, jetson-nano-1:** the first stop attempt ran rounds of 4
  logins beside the held session, so every round had a login refused for
  lack of a slot. Those files are kept as `-first-attempt-*`; the attempt
  was made again with rounds of 3.
- **`f75cff84b`, jetson-nano-1:** `-logins-52s-after-stop-start-refused.txt`
  is what first showed #1900 (a `sshd start` refused for about 2 minutes
  after a stop that closed connections).
- **Stray console byte (#1908):** on `67fd09a2b` (both boards) and
  `efff0b638` (pi-5-2) the first console command sent while SSH sessions
  were open arrived with a stray byte in front and was rejected as an
  unknown command; the same command sent again worked. The
  `pi-5-2-67fd09a2b-stray-byte-check-*` files are the attempts to
  reproduce it.
- In the `labctl-calls` files, "sent" and "answered" are the session's
  clock. Calls issued in one message can carry almost the same "sent"
  time although labctl ran them one after the other; time off is taken
  from the `server_time` of the `power_read` results.

## Fix-proofs of review round 1 (temporary edits on `09bebc4f8`, never committed)

Each proof is a diff that takes one part of the fix out again
(`round2-proof<X>-reverts-on-09bebc4f8.diff`, applies to `09bebc4f8`) and
the console of the tests run on that kernel. The tests listed fail with
the diff applied and pass without it (`gate-f75cff84b-*`).

| Proof | What the diff takes out | Tests that fail (console file) |
|---|---|---|
| A | the deadline checks in `kdf_enter()`; `sshd stop` frees a session's state at once; the heap classifies a request after rounding and does not move a shrunk block | `test_expired_limit_takes_no_turn`, `test_turn_reached_after_limit_is_not_taken`, `test_stop_during_queued_check`, `test_large_region_boundary_is_the_requested_size` (`round2-proofA-console.log`) |
| B1 | reaping of queue places whose task is gone | `test_killed_waiter_does_not_block_the_queue` (rc -12 after 20 s), `test_queue_full_of_dead_places_recovers` (`round2-proofB1-console.log`) |
| B2 | an unknown user is answered at once, without a turn; a result that arrives after the deadline is used; the slot reaper | `test_session_without_memory_is_disconnected`, `test_session_deadline_ends_the_wait`, `test_session_result_after_deadline_is_not_used`, `test_slot_of_dead_session_task_is_given_back` (`round2-proofB2-console.log`) |
| C | the queue head is dropped by elapsed time (2 s) instead of by task liveness; no kill-deferred section around the login | `test_live_waiter_is_not_dropped`, `test_kill_of_queued_session_keeps_nothing` (`round2-proofC-console.log`) |
| D | the user-auth callback's context is not bound to the session | `test_session_login_and_failure_answers` (`round2-proofD-console.log`) |
| E | the whole queue and lock; `MEMORY_E` reported as a failed check; a check that was not done answered as a wrong password | `test_auth_not_checked_is_not_wrong_password`, `test_two_checks_at_once_both_succeed` (rc -9), `test_check_without_memory_reports_nomem`, `test_guessing_checks_do_not_keep_right_password_out` (`round2-proofE-console-1.log`, `-2.log`); `test_check_without_turn_reports_busy` does not finish, QEMU stopped after 178 s (`round2-proofE-console-3-not-finished.log`) |
| F | the lock is taken without the queue's order; no heap region kept for large requests | `test_guessing_checks_do_not_keep_right_password_out`, `test_large_block_fits_after_small_blocks_come_and_go`, `test_large_request_falls_back_small_one_does_not` (`round2-proofF-console.log`) |

## Earlier builds: QEMU ARM64

Two logs were renamed for what they ran: neither was made from a clean
tree at the commit its old name gave.

| File | What |
|---|---|
| `qemu-23ddc09d3-logins.txt`, `qemu-23ddc09d3-console.log` | `scripts/test-sshd-logins.sh build/kernel-sshd-logins/slmos.elf 51 3`: 153 of 153 logins in 51 rounds of 2, 3 and 4 at once; 5 of 5 beside three guessing clients; PASS |
| `unit-pass-ran-68a4f8485-dirty.log` (was `unit-fixed-23ddc09d3.log`) | `make test NET_SSHD=ON RUNTIME_TEST=OFF TEST_FILTER=<the 10 tests>`: all pass. Its banner reads `68a4f8485-dirty`: the tree held the heap change that became `23ddc09d3`, not yet committed |
| `unit-queue-repeat3-ran-997490378-dirty.log` (was `unit-queue-fixed-repeat3-68a4f8485.log`) | the five queue tests, `TEST_REPEAT=3`: 3 of 3 each. Banner `997490378-dirty`: the queue change before its commit |

## Earlier builds: fix-proofs (temporary edits, never committed)

| File | Reverted | Result |
|---|---|---|
| `proof1-unit-queue-reverted.log` | `kdf_enter()` returns at once (no queue, no lock); `MEMORY_E` mapped to `PASSWD_E_KDF` again; sshd answers a check that was not done with a failure | `test_auth_not_checked_is_not_wrong_password`, `test_two_checks_at_once_both_succeed` (rc 0 and -9, 2 at a time), `test_check_without_turn_reports_busy`, `test_check_without_memory_reports_nomem` (-9 and -9) and `test_guessing_checks_do_not_keep_right_password_out` (4 at a time) fail; `test_killed_waiter_does_not_block_the_queue` does not finish (600 s timeout) |
| `proof1-live-queue-reverted-logins.txt`, `proof1-live-queue-reverted-console.log` | the same kernel edits, 6 rounds of the live test | 6 of 18 logins succeed, 12 `Permission denied`; `[PASSWD] wc_scrypt failed` 12 times |
| `proof2-unit-order-deadline-heap-reverted.log` | the queue head test replaced by `head = true` (lock without order); `sshd_preauth_left_ms()` returns the whole limit; the heap made one list again | `test_guessing_checks_do_not_keep_right_password_out` (36 checks ahead of the first right-password check), `test_auth_wait_ends_with_preauth_deadline`, `test_large_block_fits_after_small_blocks_come_and_go` ("does not fit") and `test_large_request_falls_back_small_one_does_not` fail |

## Earlier builds: jetson-nano-1 (UEFI-direct, cold boots through `--session --no-reboot`)

Clock governor in auto mode (not `clocks fixed`); SD Linux power mode 25W,
unchanged.

Two notes on these files:

- The `-logins-guess2-`, `-guess3-` and `-guess4-before-heap-fix` files
  were written by an earlier version of `scripts/sshd-logins.py` than the
  one committed: it paused 1 s between one client's guesses, did not
  require every guessing client to have a checked denial, and did not
  enforce the 60 s limit. They were not regenerated, because the kernel
  they ran against (`68a4f8485`, before the heap fix) is not the fix.
- Round 30 of `jetson-nano-1-23ddc09d3-logins-2.txt` reads 1.0, 1.3, 1.6
  and 1.9 s where the other rounds of four read 0.7, 1.0, 1.3 and 1.6 s:
  all four logins of that round were 0.3 s (one check) later. It happened
  once in 17 rounds of four; the cause was not established (the console
  capture of that boot has no line at that time).

| File | What |
|---|---|
| `jetson-nano-1-68a4f8485-check-before.txt` | `jetson-uefi-deploy.sh --check` before anything was changed |
| `jetson-nano-1-68a4f8485-deploy.txt`, `-boot-capture.txt` | first build: session deploy and the cold boot (`Boot-mode : Coldboot`, banner sha `68a4f8485`) |
| `jetson-nano-1-68a4f8485-logins.txt` | 90 of 90 in 30 rounds; 5 of 5 beside three guessing clients; 3 of 26 guesses ended "not checked" |
| `jetson-nano-1-68a4f8485-logins-guess{2,3,4}-before-heap-fix.txt` | three more guessing phases on that boot: 19 of 20 right-password logins each time; the fourth run shows the disconnects as reason 7 (no memory) |
| `jetson-nano-1-68a4f8485-sshd-status-before-heap-fix.txt` | `sshd status` after them: `pw_not_checked=20` |
| `jetson-nano-1-23ddc09d3-deploy-2.txt`, `-boot-capture-2.txt` | second build: session deploy (`SESSION.efi` sha256 `4513af1eaa2d55e8`) and the cold boot after 61 s off (banner sha `23ddc09d3`; `kernel status` printed `sha 23ddc09d3`) |
| `jetson-nano-1-23ddc09d3-logins-2.txt` | 153 of 153 in 51 rounds; 40 of 40 beside three guessing clients; 148 guesses, all denied |
| `jetson-nano-1-23ddc09d3-sshd-status-2.txt` | `sshd status` after it: no `pw_not_checked` field (0) |
| `jetson-nano-1-23ddc09d3-session-clear.txt`, `-check-after.txt` | clean-up; the after `--check` equals the before one |

Both boots: no `[ERROR]` line; `[WARN]` lines are the RAM-disk notice and
the three known USB hub lines (#1852).

## Earlier builds: pi-5-2 (cold boot from the SD card)

The raw labctl outputs of this run (power calls, `sdwire_hash` results)
were not saved; the statements below about the card hash and the
`sshd status` line are from the session's notes. The final-head run above
has the raw outputs.

| File | What |
|---|---|
| `pi-5-2-23ddc09d3-boot-capture.txt` | cold boot of the test kernel (banner sha `23ddc09d3`; `sdwire_hash` of `kernel_2712.img` before power-on `25b10519323fa4bec0546a1f92f83da8462c04a63ec28de6ab68d1f250cafcb3`, the build's sha256); `slmos>` after 18 s; the only `[ERROR]` is the known pcie1 link-training line (#1622) |
| `pi-5-2-23ddc09d3-logins.txt` | 153 of 153 in 51 rounds; 40 of 40 beside three guessing clients; 124 guesses, all denied |

`sshd status` after the run, read on the console: `accepted=357 kex_ok=233
kex_fail=124 active=0 timeouts=0`, no `pw_not_checked` field.
