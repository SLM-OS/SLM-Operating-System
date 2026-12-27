# SSH password checks one at a time (#1838): raw evidence

Recorded 2026-12-26 and 2026-12-27 (UTC). MAC addresses and home paths are
scrubbed (`scripts/check-evidence-scrub.py --fix`); the test passwords are
throwaways (a Jetson user lives on a RAM disk, a Pi 5 one is removed after
the run).

The directory holds two generations of files:

- **Final head.** The code is commit `09bebc4f8` (the fixes of review round
  1); `f75cff84b` is that code with `origin/main` (`ac0ead9d3`) merged in.
  Every gate, the live QEMU run and both board runs below were made from a
  clean tree at `f75cff84b`, so their banners read `f75cff84b` with no
  `-dirty` mark. The commits after it change only docs and this directory.
  These files carry `f75cff84b` or `round2-` in their names.
- **Earlier builds** (`68a4f8485`, the queue; `23ddc09d3`, the queue and
  the heap region for scrypt's buffer). They are kept as the record of the
  first review round and are listed under "Earlier builds" at the end.
  Nothing in `docs/` quotes a number from them any more.

## Gates on the final head (`f75cff84b`, clean tree)

| File | What |
|---|---|
| `gate-f75cff84b-status.txt` | head, number of uncommitted files (0), start time, host load, and the exit code and end time of each gate |
| `gate-f75cff84b-make-test-NET_SSHD.log` | `bash -lc 'make test NET_SSHD=ON'`: exit 0, `PASSED - All tests passed` |
| `gate-f75cff84b-make-test.log`, `gate-f75cff84b-make-test-console.log` | `bash -lc 'make test'`: exit 0; the second file is the test kernel's console (banner `f75cff84b`) |
| `gate-f75cff84b-check-braces.log` | `bash -lc 'make check-braces'`: 0 violations |

The three ran one after the other; other sessions were building and
testing on the host at the time (load average about 3 at the start, both
QEMU test slots in use by other worktrees for the first minutes).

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
