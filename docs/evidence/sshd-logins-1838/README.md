# SSH password checks one at a time (#1838): raw evidence

Recorded 2026-12-26. Commits: `68a4f8485` (the queue), `23ddc09d3` (the
queue and the heap region for scrypt's buffer). The later commits of the
branch change docs, the two host scripts, one comment in `sshd.c` and this
directory. MAC addresses and home paths are scrubbed
(`scripts/check-evidence-scrub.py --fix`); the test password is a
throwaway (the Jetson user lived on a RAM disk, the Pi 5 one was removed).

## QEMU ARM64

| File | What |
|---|---|
| `qemu-23ddc09d3-logins.txt`, `qemu-23ddc09d3-console.log` | `scripts/test-sshd-logins.sh build/kernel-sshd-logins/slmos.elf 51 3`: 153 of 153 logins in 51 rounds of 2, 3 and 4 at once; 5 of 5 beside three guessing clients; PASS |
| `unit-fixed-23ddc09d3.log` | `make test NET_SSHD=ON RUNTIME_TEST=OFF TEST_FILTER=<the 10 tests>`: all pass |
| `unit-queue-fixed-repeat3-68a4f8485.log` | the five queue tests, `TEST_REPEAT=3`: 3 of 3 each |

## Fix-proofs (temporary edits, never committed)

| File | Reverted | Result |
|---|---|---|
| `proof1-unit-queue-reverted.log` | `kdf_enter()` returns at once (no queue, no lock); `MEMORY_E` mapped to `PASSWD_E_KDF` again; sshd answers a check that was not done with a failure | `test_auth_not_checked_is_not_wrong_password`, `test_two_checks_at_once_both_succeed` (rc 0 and -9, 2 at a time), `test_check_without_turn_reports_busy`, `test_check_without_memory_reports_nomem` (-9 and -9) and `test_guessing_checks_do_not_keep_right_password_out` (4 at a time) fail; `test_killed_waiter_does_not_block_the_queue` does not finish (600 s timeout) |
| `proof1-live-queue-reverted-logins.txt`, `proof1-live-queue-reverted-console.log` | the same kernel edits, 6 rounds of the live test | 6 of 18 logins succeed, 12 `Permission denied`; `[PASSWD] wc_scrypt failed` 12 times |
| `proof2-unit-order-deadline-heap-reverted.log` | the queue head test replaced by `head = true` (lock without order); `sshd_preauth_left_ms()` returns the whole limit; the heap made one list again | `test_guessing_checks_do_not_keep_right_password_out` (36 checks ahead of the first right-password check), `test_auth_wait_ends_with_preauth_deadline`, `test_large_block_fits_after_small_blocks_come_and_go` ("does not fit") and `test_large_request_falls_back_small_one_does_not` fail |

## jetson-nano-1 (UEFI-direct, cold boots through `--session --no-reboot`)

Clock governor in auto mode (not `clocks fixed`); SD Linux power mode 25W,
unchanged.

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

## pi-5-2 (cold boot from the SD card)

| File | What |
|---|---|
| `pi-5-2-23ddc09d3-boot-capture.txt` | cold boot of the test kernel (banner sha `23ddc09d3`; `sdwire_hash` of `kernel_2712.img` before power-on `25b10519323fa4bec0546a1f92f83da8462c04a63ec28de6ab68d1f250cafcb3`, the build's sha256); `slmos>` after 18 s; the only `[ERROR]` is the known pcie1 link-training line (#1622) |
| `pi-5-2-23ddc09d3-logins.txt` | 153 of 153 in 51 rounds; 40 of 40 beside three guessing clients; 124 guesses, all denied |

`sshd status` after the run, read on the console: `accepted=357 kex_ok=233
kex_fail=124 active=0 timeouts=0`, no `pw_not_checked` field.
