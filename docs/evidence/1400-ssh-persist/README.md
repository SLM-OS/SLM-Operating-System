# #1400: SSH host key and users on the Jetson boot partition

Hardware record and fix-proof logs for the pull request that closes #1400
(PR #1891). There are five records:

- **Round 5** (the "Round 5" sections and `round5/`): the current one.
  `fix/1400-jetson-ssh-persist` with `origin/main` `7d639d1b8` merged in
  (#1897, #1902, #1918), clean tree, `NET_SSHD=ON`. jetson-nano-1 ran the
  final head `bc7a1bf9f` on 2026-12-28 02:11 to 02:28 UTC, and before that
  `42efd01e6` (00:42 to 01:00 UTC); pi-5-1 ran `42efd01e6` (01:00 to 01:07
  UTC), whose Pi 5 image has the same sources as `bc7a1bf9f`'s ("Round 5:
  heads").
- **Round 4** (the "Round 4" sections and `round4/`): kept as it was made,
  with the corrections under "Round 4: corrections (round 5)". The first
  one made with the boot-volume-only reader and the install marker (the SSH
  files are read from
  the boot volume only, and an install goes through a marker). Images built
  from commit `d00d250e3` (`fix/1400-jetson-ssh-persist` with `origin/main`
  `02eaf7c81` merged in: #1909, #1898, #1890 and #1901), clean tree,
  `NET_SSHD=ON`. pi-5-1 2026-12-27 12:21 to 12:25 UTC, jetson-nano-1
  2026-12-27 12:27 to 13:20 UTC.
- **Round 3** (the "Round 3" sections and `round3/`): kept as it was made.
  Images built from commit `13ecd21dc` (`fix/1400-jetson-ssh-persist` with
  `origin/main` `dd5f61f2b`, #1894, merged in), clean tree, `NET_SSHD=ON`.
  jetson-nano-1 2026-12-27 06:36 to 07:27 UTC, pi-5-1 2026-12-27 07:28 to
  07:34 UTC.
- **Round 2** (the "Round 2" sections and `round2/`): image `3ffa10bbc`
  (`origin/main` `ac0ead9d3`, #1889, merged in). Jetson series 2026-12-26
  11:51 to 12:22 UTC, Pi 5 pair 2026-12-27 02:24 to 02:26 UTC, the Jetson
  damaged-key boot and restore 2026-12-27 03:02 to 03:09 UTC. Kept as it
  was made, with the corrections marked "Correction (round 3)".
- **Round 1** (the sections after "Round 1" below and the directories beside
  this file): image `0bb627ae9`, kept as it was made.

### Which image code each board run covered

| Head | Boards that ran it | Image code in it that no board ran before |
|---|---|---|
| `0bb627ae9` | jetson-nano-2 (10 cold boots and a damaged-key boot), pi-5-1 (2 boots) | the first version of this change |
| `3ffa10bbc` | jetson-nano-2 (10 cold boots and a damaged-key boot), pi-5-1 (2 boots) | the round-1 review fixes |
| `64c9c4f69` (`3ffa10bbc`, evidence and documentation commits, and `origin/main` `e6f928ae5`, #1863) | none | #1863's image changes: three test files (`kernel/tests/` is built into board images) and comments |
| `13ecd21dc` | jetson-nano-1 (12 cold boots, a damaged-key boot and a comment-only-user-file boot), pi-5-1 (3 boots) | everything since `3ffa10bbc` (57 files under `kernel/` and `runtime/`): the round-2 review fixes (`kernel/arch/arm64/efi_ssh.c`, `efi_model.c` and `efi.h`, `kernel/src/boot_ssh.c`, `kernel/net/ssh/passwd.c`, `kernel/include/wipe_witness.h`, `kernel/tests/test_boot_ssh.c`) and three changes from `origin/main` (#1863, #1896, #1894: shell sessions, the page allocator, model memory, the context switch) |
| `6a0650fd6`, `bcd3f7b1b` (the round-3 evidence commits) | none | none: files under `docs/evidence/1400-ssh-persist/` and this README ("Round 3: local gates" names them) |
| `d00d250e3` | jetson-nano-1 (10 cold boots, then 4 more: an unfinished install, a damaged key, a comment-only user file, no files), pi-5-1 (2 boots) | everything since `13ecd21dc`: the round-3 review fixes (`kernel/arch/arm64/efi_ssh.c`, `efi.h`, `efi_stub.c`, `efi_model.c` back to `main`'s, `kernel/include/boot_ssh.h`, `kernel/src/boot_ssh.c`, `kernel/net/ssh/passwd.c`, `kernel/tests/test_boot_ssh.c`) and four changes from `origin/main` (#1909, #1898, #1890, #1901: secondary-CPU restart, the GPU dispatch breaker, the FAT volume lock, component hot swap) |
| `31d785925` to `9c8634459` (the round-4 evidence and documentation commits) | none | none: `31d785925` changes one fixture line of `scripts/tests/test-jetson-uefi-deploy.sh`, which is not in an image; the later ones add `round4/` and change this README and `docs/ssh.md` |
| `2bc1b1458` (the merge of `origin/main` `7d639d1b8` and the round-5 fixes) | none | its Pi 5 `NET_SSHD=ON` image did not compile (`boot_pw_name_ok` was defined inside the block that Pi 5 leaves out); found by `make check-braces`, fixed in `42efd01e6` |
| `42efd01e6` | jetson-nano-1 (3 cold boots, then a refusal boot and a no-files boot), pi-5-1 (2 boots) | everything since `d00d250e3`: the round-5 fixes (`kernel/net/ssh/passwd.c`, `passwd_shell.c`, `sshd.c`, `sshd_test.h`, `kernel/arch/arm64/efi_ssh.c`, the tests) and three changes from `origin/main` (#1897, #1902, #1918: fault dumps, killed tasks and preload slots, shell sessions and sshd stop) |
| `bc7a1bf9f` | jetson-nano-1 (3 cold boots, then a refusal boot and a no-files boot) | one test function in `kernel/tests/test_boot_ssh.c`, which is built into the Jetson image and not into the Pi 5 image (`CMakeLists.txt` leaves the file out for `RASPI5` and `X86_64`). pi-5-1 did not run this head, and no Pi 5 image was built from it: by the source list, such an image differs from `42efd01e6`'s in the build stamp and the sha only (not compared byte for byte) |
| later commits of this pull request | none | none: they add `round5/` and change this README |

**Correction (round 3).** An earlier version of this file said that the
commits after `3ffa10bbc` changed documentation and evidence only. That
was wrong for the merged head `64c9c4f69`, whose image also had #1863's
changes, which no board had run. jetson-nano-2 has not run any head after
`3ffa10bbc`: round 3 used jetson-nano-1, because another task held
jetson-nano-2 (the first call in `round3/labctl-calls-round3.txt`).

## Round 5: heads

| Head | What it is | What ran on it |
|---|---|---|
| `0f4142985` | the merge of `origin/main` `7d639d1b8` into the branch | nothing by itself |
| `2bc1b1458` | the round-5 fixes on that merge | the first gate run: five gates passed and `make check-braces` failed with a real compile error for Pi 5 (`round5/gates-first-run-2bc1b1458/`) |
| `42efd01e6` | `boot_pw_name_ok()` moved out of the block that Pi 5 leaves out | all gates, all fix-proofs, CI (the ten required checks passed), jetson-nano-1 and pi-5-1. Its fix-proofs showed two mutants that no test caught (below) |
| `bc7a1bf9f` | one more assertion block in `test_users_stack_copies_are_wiped_on_every_path` | **the final code head**: all gates again, every fix-proof again, jetson-nano-1 again |

The commits after `bc7a1bf9f` add this record and change this README only;
CI covers them, and no local `make test` was run on them.

`origin/main` was `7d639d1b8` at every fetch of the round, the last ones
right before each board (2026-12-28 00:42:24Z and 01:00:46Z for the
`42efd01e6` runs, 02:11:07Z for the `bc7a1bf9f` run) and before each push.
PR #1886 was open at each of them, so its `PASSWD_E_*` code -12 and its
name-validation function are not folded with this change's here.

### Merging `origin/main` (`7d639d1b8`: #1897, #1902, #1918)

The merge had no textual conflict. Fifteen files were changed on both
sides; the ones where the two changes meet:

| File | `origin/main`'s change | This branch's change | How they sit together |
|---|---|---|---|
| `kernel/net/ssh/sshd.c`, `sshd_test.h` | #1918: `sshd stop` leaves a session to its own task; the release path after a kill | the host key from the boot partition; round 5 adds one test hook (`g_test_before_cache`) for the "key replaced during start" test (C9) | #1918's mechanism is used as it is. No second mechanism was added beside it: the hook is a function pointer that is null outside the test |
| `kernel/net/ssh/sshd_shell.c` | #1918 (one line changed) | the host-key origin lines that the shell command prints | different lines; both kept |
| `kernel/src/main.c` | #1897 (fault dumps, the dead device-tree walker removed) | the read-back of the loaded image's `slmos_boot_ssh` bytes before `vmm_init` | different places; both kept |
| `kernel/tests/test_harness.c`, `test_harness.h`, `CMakeLists.txt` | #1902 and #1918: new test suites registered | `test_boot_ssh.c` registered | both lists kept |
| `Makefile`, `.github/workflows/build-matrix.yml` | #1897: new check targets and CI steps | `test-qemu-uefi-ssh`, `check-efi-ssh-wired`, the script tests | both kept; no required job renamed or removed |
| `docs/ssh.md`, `docs/security.md`, `docs/shell.md`, `docs/networking.md`, `docs/testing.md`, `docs/building.md` | #1918 (`ssh.md`, `networking.md`, `shell.md`), #1897 (`security.md`, `testing.md`, `building.md`, `shell.md`), #1902 (`shell.md`) | this change's sections | both kept; the round-5 commits then corrected this change's own text (C12, S2, S3) |

#1902 (killed tasks no longer leave preload slots and running flags
taken) meets this change only in the test registration lists and in
`docs/shell.md`. All three changes are in every round-5 image and gate.

## Round 5: images

| Board | Head | Command (through a login shell, after `make kernel-clean` with the same `KERNEL_BUILD_DIR`) | Size | sha256 |
|---|---|---|---|---|
| jetson-nano-1 | `bc7a1bf9f` | `make kernel PLATFORM=JETSON_ORIN_NANO NET_SSHD=ON KERNEL_BUILD_DIR=build/kernel-jetson-1400` | 10,317,824 B | `3b3bc6912dc1b119cb3bd664da6552fa8ddba3731762c9d0139937c21c0e8344` |
| jetson-nano-1 | `42efd01e6` | the same | 10,317,824 B | `64a99f4c4004f72590a1577e2284ba50a28c35e90262fe741da14b794c5c3e8f` |
| pi-5-1 | `42efd01e6` | `make kernel PLATFORM=RASPI5 NET_SSHD=ON KERNEL_BUILD_DIR=build/kernel-pi5-1400` | 9,135,264 B | `7b4cf200f1438bfbcbc3594006d6790a9017ef42bc5fff02c4f65a889c4b3781` |

Each was built from a clean tree (`round5/gates/board-image-builds-42efd01e6.log`,
`board-image-build-jetson-bc7a1bf9f.log`). Each Jetson boot shows its
head in the banner and in `kernel status`; the Pi 5 boots show
`42efd01e6`.

## Round 5: test keys, test users, passwords

Made on the development host with `scripts/slmos-ssh-state.py`; none of it
is in the repository.

| Name | Host key | User file |
|---|---|---|
| state A | `SHA256:2WHfO9LGrsfwPvfYbG2Esb+lV79BHaL/JElLWVxstJ0`, file `bb29b1c16c2283d3...` | one user, `r5test1400`, file `fe9322c3a7e31b6c...` |
| state B | `SHA256:f2ArWqnKC5WQ5AUH5uCQDgKzAmEIDb67GqDqNBG2ZXc`, file `eae1c3560eba9f24...` | the same user name with another password, file `53c2822c71f35952...` |

- Both Jetson passwords are new for this round, random, read from files
  outside the repository and never typed into a labctl call.
- pi-5-1 generated its own key
  (`SHA256:HhGUEjnk+oAIQ79+rodRoZfx1HXlzZSDaJ2PmOLLpjc`). Its user
  `r5test1400` was made with `adduser` on the console with a third new
  password, and the two refused changes (below) each carried one more.
  labctl's confirmation repeats a typed line as hex and gives its
  `byte_count`: in `round5/labctl-calls-round5.txt` every form of the three
  reads `<password>`, and the `byte_count` of every call that carries one
  reads `<masked>`, so the record does not give a password's length.
- Before the commit every file under `round5/` was searched for all five
  passwords (plain, spaced and unspaced hex in either case, base64) and for
  a private key or a password hash. Every test file was removed from both
  boards at the end, so none of the passwords opens anything now.
- Masks: `<scratch>`, `<session>`, `<worktree>`, `<mac>`, `<user>`, and
  `PATH=<scratch>/shim:<PATH>` as in round 4.
- Every `--check`, install, deploy and client record starts and ends with
  a UTC time from the development host and names the head of the checkout
  it ran from. A console file is the boot's `serial_capture` as labctl
  returned it; its time is the outlet-on time in the tables below, and its
  image is the sha in its own banner line (`SLM-OS v0.4.0 build ...
  (<sha>)`).

## Round 5: jetson-nano-1 on the final head `bc7a1bf9f`

Files in `round5/jetson-nano-1/`, calls in
`round5/labctl-calls-round5.txt`, off times in
`round5/outlet-off-times.txt`. Claimed 02:11:13Z, released 02:28Z. Custody
showed no activity since this task's own release an hour earlier.

- `nano1-check-before.txt` (02:11:19Z), `nano1-nvpmodel-before.txt`:
  `SLMOS.efi` `2344cca7bd49a259`, no `slmos/ssh`, no BootNext, BootOrder
  `0002,0001,0008,0007,000A,0009,0000,000B,000C`, `25W`.
- `nano1-ssh-state-install-A.txt`: state A installed, both files "new
  (there was none)".

Each boot: from SD Linux `bootNN-check-before.txt` and
`scripts/jetson-uefi-deploy.sh --session --no-reboot`
(`bootNN-deploy.txt`), ping stops, `power_off`, a wait, `power_on`, one
`serial_capture` to the prompt (`bootNN-console.txt`), the client check
(`bootNN-ssh.txt`). Before the first cut a `power_read` shows 0.0 W with
the outlet on (SD Linux had powered the board off). **Each return to SD
Linux was a labctl `power_cycle` (15 s off) from the running SLM-OS, then a
wait for ssh**; all five succeeded at the first call.

| Boot | Files on the ESP | Outlet off | Outlet on | Off for | Result |
|---|---|---|---|---|---|
| 01 | state A | 02:11:48 | 02:12:38 | about 50 s | pass: state A's key and 1 user from the boot partition, the client sees state A's fingerprint, password login, `sha bc7a1bf9f`, a wrong password refused |
| 02 | state A | 02:14:50 | 02:15:40 | about 50 s | pass, the same |
| 03 | state A | 02:17:50 | 02:18:39 | about 49 s | pass, the same |
| 04 | the cut install (key A, user file B, `passwd.new`, the marker) | 02:21:11 | 02:22:00 | about 50 s | refusal as designed: `[slmos] ssh: ! \slmos\ssh\installing is there`, both files `REFUSED`, `sshd_start failed (-3)`, the client gets connection refused |
| 05 | none (after `--ssh-state-clear`) | 02:25:24 | 02:26:13 | about 49 s | `no \slmos\ssh on the boot volume`, a key `generated, for THIS BOOT ONLY` (`SHA256:oj0uFWXhVwSO5u0jPQjNFnsonNDsKs72ut8eCMsJL+Y`, neither A's nor B's), users none, the login refused |

The times are labctl's, worked out as `outlet-off-times.txt` says, and are
good to a second or two: every off time is above the 45 s the lab rule
asks for, and the table does not claim more than that. All five boots:
`Boot-mode : Coldboot`, `prerelocated flag: 2`, the loaded image's copy of
the two files reads zero, `slmos>` about 34 s after power-on, no
`[ERROR]`, `[FAIL]` or panic line, four `[WARN]` lines that are on the
deploy skill's known list (#1852 and the RAM-disk notice). The image sha
for boots 04 and 05, which have no login, is the banner line of the
console file.

The install on the real ESP, run again because the script changed in round
5 (C2, C4, C5, C6, C10, C11, S4):

| File | What was run | Result |
|---|---|---|
| `special-00` | `--check` after boot 03 | state A's two hashes: three boots wrote nothing back |
| `special-01`, `special-02` | `--ssh-state` offering state B through an `scp` that appends one byte to the uploaded `passwd` | `STAGING_MISMATCH`, exit 8, "The ESP was not mounted for writing"; `--check` unchanged |
| `special-03`, `special-04` | `--ssh-state` with state B over the installed state A | exit 0; the note that the host key changes (decided by the file hash, S4); for each file `renamed over the file in use: was <A>, now <B>`, read from a fresh mount; no temporary file, no marker |
| `special-05`, `special-06` | `SSH_STATE_TEST_CUT=change1 --ssh-state` with state A | exit 11; on the ESP key A, user file B, `passwd.new`, the marker; `--check` prints `INSTALL MARKER`, the temporary-file line and `WARNING PARTIAL_INSTALL` |
| boot 04 | cold boot with that pair | the refusal above |
| `special-07` | `--check` after boot 04 | the same four files and hashes: the boot wrote nothing |
| `special-08`, `special-09` | `--ssh-state` with state A again | "`installing` was already there ... finishing with this one", exit 0; the key "renamed over a file with the same contents", the user file back to A's; no marker |
| `special-10`, boot 05 | `--ssh-state-clear`, then a cold boot | both files removed and read back as absent; the boot above |

State left: `nano1-session-clear.txt` removed the session image and its
entry; `nano1-check-after.txt` (02:28:07Z, run with the before sha as its
argument) equals `nano1-check-before.txt` in every line but the time
stamps and the command line, and
`nano1-nvpmodel-after.txt` reads `25W`. Found on at SD Linux, left on at SD
Linux. `record_change` ids 799 to 802 (the last two are the reverts) and
the release statement are in the call log.

## Round 5: jetson-nano-1 on `42efd01e6` (the run before the last test change)

Files in `round5/jetson-nano-1-42efd01e6/`; the same list, 00:42Z to
01:00Z, with the same results: boots 01 to 03 passed (outlet off about
52 s each), boot 04 refused the cut install, boot 05 had no files (key
`SHA256:FOcl9Ts5U1DI/gBRZDym5jofiuF7ANHcS/+RyeMakV0`), `--check` after
equal to before. Custody at that claim showed other holders since this
task's round-4 release (the last one worked on #1673, PR #1903); the board
matched their fingerprint. In that run the `power_read` after
`power_off` was left out for boots 02 to 05 (a slip against the deploy
skill's recipe; the off times come from the `power_off` and `power_on`
calls themselves, as in every round).

## Round 5: pi-5-1, generate, reload, login, a refused change (image `42efd01e6`)

Files in `round5/pi-5-1/` (`pi5-capture1-*`, `-2-*`, `-3-*` are the
consoles of boot 1, boot 2 and the own-kernel boot); the card hashes, the
console commands and the power calls are in the call log (01:00Z to
01:07Z). Found off. Custody showed one other holder since round 4 (the
task of PR #1902, released functional); the card matched its fingerprint.

- Before: `kernel_2712.img` `69e8db9418f540e0`, `kernel8.img`
  `8498d98b67e2dec7`, `config.txt` `97646aacc19d4a6f`,
  `slmstore/files.lfs` `15151d43af5522a8`.
- Deploy: the test image as `kernel_2712.img` (card hash equal to the
  build's), the board's kernel kept as `.prev` and its store as
  `files.lfs.as-found`.
- Boot 1: `host key: generated + persisted to
  /mnt/files/etc/ssh/host_ed25519_key`; `adduser r5test1400` answered
  `ok`; `pi5-boot1-ssh.txt`: fingerprint
  `SHA256:HhGUEjnk+oAIQ79+rodRoZfx1HXlzZSDaJ2PmOLLpjc`, authenticated,
  `sha 42efd01e6`, a wrong password refused.
- **C7 on the board:** `append /mnt/files/etc/passwd
  this-line-is-not-a-user-entry`, then `adduser r5second1400 ...` and
  `passwd r5test1400 ...`. Both answered `[passwd] WARN: skipping malformed
  line`, `[passwd] /mnt/files/etc/passwd has 1 line(s) that cannot be read
  ... nothing changed`, and `Command returned error: -8`.
- Boot 2 (after `shutdown`; outlet off about 25 s): `host key: loaded from
  /mnt/files/etc/ssh/host_ed25519_key`; `pi5-boot2-ssh.txt`: the same
  fingerprint, authenticated with the first password (so the refused
  `passwd` changed nothing, and a store with an unreadable line still
  serves logins), a wrong password refused.
- Restore: all four hashes equal the ones before; no `.prev`, `.test` or
  `.as-found` file.
- The board's own kernel then booted to `slmos>` and was shut down with
  its `shutdown`; after it `kernel_2712.img` is unchanged and `files.lfs`
  reads `1bfebca8566ac9b0` (the own kernel's shutdown saved the store).
  Found off, left off.

No console of this run has an `[ERROR]`, `[FAIL]` or panic line; this
board now has an Ethernet link, so the two known no-carrier `[ERROR]`
lines (#1393) do not appear either. The Pi 5 behaviour that round 5
changes (a store with an unreadable line refuses changes; `adduser` and
`passwd` refuse a name the store could not read back) is what this run
shows on the board.

## Round 5: fix-proofs (all on `bc7a1bf9f`)

Files in `round5/fix-proofs/`: for each mutant the `.diff`, the `.log`
(head, time, command, result) and for kernel runs the make log and the
test output; `fp-baseline-<kind>` is the same command on the same head
with no diff, and each of the seven baselines passes.
`failing-tests-by-mutant.txt` lists, for every mutant, the test or case
that failed, taken from its log. Three scratch checkouts were used, all on
`bc7a1bf9f` (the first line of every log).

| Kind | Command | Mutants | Result |
|---|---|---|---|
| stub (`kA`) | `make test NET_SSHD=ON RUNTIME_TEST=OFF HOST_UNIT_TESTS= TEST_FILTER=<14 stub tests>` | 10 | 10 fail |
| store (`kB`) | the same with 12 store, passwd and sshd tests | 22 | 22 fail |
| live record (`h1`) | the test kernel booted through QEMU's UEFI with a key and user file | 1 | fails: the boot prints `[FAIL] test_live_record_is_the_boots_and_in_data` (the QEMU run itself ends with status 0 in the baseline and in the mutant, so the result is read from the test line) |
| QEMU UEFI (`uefi`) | `make test-qemu-uefi-ssh` | 8 | 8 fail |
| deploy script | `bash scripts/tests/test-jetson-uefi-deploy.sh` (204 checks) | 32 | 32 fail |
| host tool | `bash scripts/tests/test-slmos-ssh-state.sh` | 4 | 4 fail |
| wiring check | `make check-efi-ssh-wired` | 1 | fails |

That is 33 kernel mutants (32 under `make test`, one under UEFI), 8 UEFI
and 37 script, tool and wiring mutants. The round-5 findings among them:

| Finding | Mutant | Failing test or case |
|---|---|---|
| C2 | `C2a`, `C2b`, `C2c`: a failed lookup or listing reads as "absent" | the deploy test's failed-lookup and failed-listing cases |
| C4 | `C4a`, `C4b` (script): a cleanup or S4 flush failure not reported | its cleanup-flush and S4-flush cases |
| C5 | `C5`: a snapshot that cannot be deleted ends the cleanup | its undeletable-snapshot cases |
| C6 | `C6a`, `C6b`: the script exits with the failed command's own status; `C6t`, `C6k`: a cost with a leading zero accepted (tool, kernel) | its failed-lookup, mount-failure (32) and lost-connection (141) cases; the tool test's leading-zero cases; `test_users_cost_grammar_is_strict` |
| C7 | `C7a`, `C7b`, `C7c` (kernel) | `test_passwd_unreadable_line_refuses_change` |
| C8 | `C8`: the wipe after `kill_defer_exit()` | `test_passwd_kill_during_change` |
| C9 | `C9a`, `C9b` | `test_host_key_regenerated_during_start_is_not_used` |
| C10, E1 | `C10a`: the S3 result not read back; `C10b`: the marker removed with the changes | "wrong file at the S3 read-back"; "S3: fsck fails after the renames" |
| C11 | `C11`: `--check` reports a malformed `slmos/ssh` as none | its cases of a regular file or a link named `slmos/ssh` or `slmos` |
| C13 | `C13`: a null handle recorded as success | `test_stub_directory_or_file_failure_is_refused` |
| S1 | `S1a`, `S1b`, `S1c` (tool) | the tool test's warning and weak-user cases |
| S4 | `S4a`, `S4b` | the deploy test's fingerprint and note cases |

**Two mutants survived on `42efd01e6`, and one did not compile.**
`C4f` and `C4g` remove the wipe of the new entry in `passwd_adduser()` and
`passwd_set()`. Round 5 moved the main wipe into the store's change
function (C8), which left those two reachable only when the hash cannot be
derived, and no test went there: both runs passed
(`round5/fix-proofs-42efd01e6/fp-C4f-*.log`, `fp-C4g-*.log`). `bc7a1bf9f`
adds the case to `test_users_stack_copies_are_wiped_on_every_path` (a cost
the build never makes; one wipe counted for each call), and both mutants
now fail it; `C4i` (new) removes the moved wipe and fails the same test.
`C6k` as first written left a parameter unused and stopped at the compiler
(`fix-proofs-42efd01e6/fp-C6k-*.log`), which proves nothing; it was
rewritten and fails `test_users_cost_grammar_is_strict`. On `42efd01e6`
`C9a` had the same fault once and was rewritten there. The store mutants
after `C4h` were not run on `42efd01e6` (that run was stopped when the
head changed). `round5/fix-proofs-42efd01e6/` keeps the logs and diffs of
that head.

Not proved by a mutant: the two early returns of the store's change
function (the store cannot be opened; a kill is already pending) also wipe
the new entry, and no test goes there.

## Round 5: local gates (on `bc7a1bf9f`, clean tree before and after)

Raw outputs in `round5/gates/`, each starting with the head, the time and
the command line, all through a login shell; `tree-state.txt` has the head
and `git status` before and after.

| Gate | Command | Result (2026-12-28 UTC, 01:15 to 01:58) | File |
|---|---|---|---|
| unit and QEMU tests | `bash -lc 'make test'` | exit 0 | `make-test.log`, `make-test-boot-ssh-tests.txt` |
| the same with sshd | `bash -lc 'make test NET_SSHD=ON'` | exit 0; `test_boot_ssh.c` has 46 tests, 46 passed | `make-test-net-sshd.log`, `make-test-net-sshd-boot-ssh-tests.txt` |
| QEMU UEFI | `bash -lc 'make kernel-clean && make kernel && make test-qemu-uefi'` | exit 0 | `make-test-qemu-uefi.log` |
| layout | `bash -lc 'make test-jetson-uefi-layout'` | exit 0 | `make-test-jetson-uefi-layout.log` |
| entry order | `bash -lc 'make check-jetson-entry-order'` | exit 0 | `make-check-jetson-entry-order.log` |
| braces | `bash -lc 'make check-braces'` | exit 0, 0 violations, 0 files unparsed | `make-check-braces.log` |

Each `-boot-ssh-tests.txt` file lists every test that
`kernel/tests/test_boot_ssh.c` runs, by name, with its result line from
that run's `build/test-output.log`, then the passwd and sshd test lines of
other files and the summary. The same six gates on `42efd01e6` (all exit
0, 2026-12-27 22:59 to 23:41) are in `round5/gates-42efd01e6/`, and the
first run on `2bc1b1458`, with the failed braces gate, in
`round5/gates-first-run-2bc1b1458/`.

`slmos-review` ran on the whole branch at `2bc1b1458` (no critical
finding; three warnings, fixed in that head or in `42efd01e6`) and on
`42efd01e6`'s change (ready; one suggestion, a rename to make when this
change and PR #1886 are folded, not taken). It did not run again for
`bc7a1bf9f`'s test-only change.

## Round 4: corrections (round 5)

- **24 kernel mutants, not 25.** The round-4 kernel table below lists 24
  (`A1` to `A7`, `M1` to `M3`, `C6k`, `E4a`, `C4a` to `C4h`, `C3`, `kC1b`,
  `C6`, `E6`); the pull request text said 25.
- **Heads.** The round-4 baselines and mutants were not all on one head
  (`9730bb162`, `d00d250e3`, `31d785925`, as that section says). Round 5
  runs every baseline and mutant on one head.
- **The gate extracts** of round 4 were cut by a pattern and do not list
  every `test_boot_ssh.c` test by name; round 5's do.
- **A failed `power_cycle` and a stall.** After boot 02 the `power_cycle`
  back to SD Linux failed (`Error executing tool power_cycle`, 12:33:23Z,
  `round4/labctl-calls-round4.txt`), and the next labctl call did not
  answer for four minutes (issued 12:33:25Z, answered 12:37:26Z). The
  `power_cycle` was then issued again and worked (12:37:34Z). That is the
  gap between boots 02 and 03 in the table; the board ran SLM-OS at the
  prompt meanwhile, and nothing on it was changed by the failed call. The
  cause on the labctl side was not looked into.
- **How each return to SD Linux was done:** a labctl `power_cycle` (15 s
  off) from the running SLM-OS, then a wait for ssh, after every boot of
  the series and of boots 11 to 14.
- **Off times.** The round-4 tables give tenths of a second. The stamps
  behind them (a claim's expiry minus its length, written when the call
  ends) are good to a second or two; read each as "about 51 to 54 s".
- **Who else used the boards.** The other holder of pi-5-1 between rounds
  4 and 5 was the task of PR #1902; `origin/main`'s #1902 is in the
  round-5 images.
- **The `adduser` record gives the password's length.**
  `round4/labctl-calls-round4.txt` masks the Pi 5 console password in
  every form, but labctl's `"byte_count"` beside it was left in, and with
  the command's fixed text it gives the length. A committed evidence file
  is not rewritten, so the line stays; that user and its store were
  deleted from the card at the end of round 4, so the password opens
  nothing. Round 5 masks the count.

## Round 4: images, and what `origin/main` did during the run

| Board | Command (through a login shell, after `make kernel-clean` with the same `KERNEL_BUILD_DIR`) | Size | sha256 |
|---|---|---|---|
| jetson-nano-1 | `make kernel PLATFORM=JETSON_ORIN_NANO NET_SSHD=ON KERNEL_BUILD_DIR=build/kernel-jetson-1400` | 10,250,752 B | `c961b6771ce9949ea550c09f2354ca49e9f3e4c131f932ef7c136fec4357f5a1` |
| pi-5-1 | `make kernel PLATFORM=RASPI5 NET_SSHD=ON KERNEL_BUILD_DIR=build/kernel-pi5-1400` | 9,117,336 B | `f8c7b71bbfdee408ac643c99b489beffcf13eaa44557ff36dd9181d0d64472de` |

Both were built from `d00d250e3` with a clean tree, 12:15 to 12:19 UTC
(`round4/gates/board-image-builds.log`), and both report `sha d00d250e3`
in `kernel status`. `d00d250e3` is the merge `9730bb162` (the round-3
fixes with `origin/main` `02eaf7c81`: #1909, #1898, #1890, #1901) plus one
commit that changes only `scripts/tests/test-jetson-uefi-deploy.sh`.

**`origin/main` moved before the Jetson series started.**
`git log HEAD..origin/main` was empty at the fetch made before the builds
(about 12:15Z). #1897 (fault dumps halt on a nested fault; a dead device
tree walker removed; `kernel/src/panic.c`, `kprintf.c`, `main.c`,
`shell_sys.c` and tests) was merged into `main` at 12:22:48Z, during the
Pi 5 run and five minutes before the first Jetson boot (outlet off
12:28:28Z). It was noticed at the fetch after boot 10 (13:03Z). It is not
merged into this branch: no board has run this change together with
#1897, and the local gates ran without it. CI tests the pull request
merged with `main`.

## Round 4: test keys, test users, passwords

Made on the development host with `scripts/slmos-ssh-state.py`
(`round4/jetson-nano-1/state-prepare.txt`, `state-special-files.txt`,
`special-local-hashes.txt` with the full sha256 of every file); none of it
is in the repository.

| Name | Host key | User file |
|---|---|---|
| state A | `SHA256:2HWJjqZSAWQpqrSGewtY4JUqJ/nqLwh7jIwaNoVAjYc`, file `85d0fcc1e759bb22...` | one user, `r4test1400`, file `604e3d5dc5507e88...` |
| state B | `SHA256:aKbG8sh0SOlt7v0Ue0dHg2EpLFJPz28wvQsCK8HZ0og`, file `6cd07a1cab03b41e...` | one user, `r4other1400`, file `bf26c2b7b11e924d...` |
| damaged | state A's key with one bit changed, file `858a7ab726c8169c...` | state A's |
| no users | state A's | comments only, file `dfa115d426fb8f65...` |

- The Jetson password is new for this round, random, read from a file
  outside the repository and never typed into a labctl call.
- pi-5-1 generated its own key
  (`SHA256:YHXc4B3fbhpeqCEhLB+8DCT/tksOBc3kAkD0EBwkj3Y`); its user
  `r4test1400` was made with `adduser` on the console with a second new
  password, which labctl's confirmation repeats as hex: every form reads
  `<password>` in `round4/labctl-calls-round4.txt`.
- Before the commit every file under `round4/` was searched for both
  passwords (plain, spaced and unspaced hex in either case, base64) and
  for a private key or a password hash: none is there. The only match for
  a hash prefix is the text of a regular expression in
  `fp-CHK-cost-leading-zero-accepted.diff`. Every test file was removed
  from both boards at the end, so neither password opens anything now.
- Masks are as in round 3 (`<scratch>`, `<session>`, `<worktree>`,
  `<mac>`, `<user>`); `PATH=<scratch>/shim:<PATH>` in
  `special-01-staging-mismatch.txt` stands for the search path with the
  fault-injecting `scp` first.
- Every `--check`, install, deploy and client record starts and ends with
  a UTC time from the development host and names the head it ran on
  (`31d785925` for the records made after that commit; the image is
  `d00d250e3` throughout). A console file has no time or head of its own
  (the first line was meant to carry the capture's time and is empty in
  all but one): a boot's time is its outlet-on time in the tables below,
  and its image is the `sha` in the same boot's client record. The only
  match for `panic` in a console file is the capture's own header, which
  quotes its pattern. `round4/outlet-off-times.txt` is worked out as in round 3
  ("Round 3: how the off times are shown").

## Round 4: jetson-nano-1, 10 cold boots, 10 passed

Files in `round4/jetson-nano-1/`; the method is round 3's
(`--session --no-reboot` from SD Linux, outlet off, outlet on). A
`power_read` before each outlet cut reads 0.0 W with the outlet on: SD
Linux had powered the board off (call log).

- `nano1-check-before.txt`, `nano1-nvpmodel-before.txt`: `SLMOS.efi`
  `2344cca7bd49a259`, no `slmos/ssh`, no BootNext, `25W`; equal to the
  last release fingerprint on record.
- `nano1-ssh-state-install-A.txt` (12:28:02Z): state A installed; both
  files "new (there was none)".
- Per boot `NN`: `bootNN-check-before.txt`, `bootNN-deploy.txt`,
  `bootNN-console.txt`, `bootNN-ssh.txt`, as in round 3.

| Boot | Outlet off | Outlet on | Off for | Console | Client |
|---|---|---|---|---|---|
| 01 | 12:28:28.7 | 12:29:21.4 | 52.7 s | pass | same key, authenticated, wrong password refused |
| 02 | 12:31:42.4 | 12:32:34.1 | 51.7 s | pass | same |
| 03 | 12:39:01.1 | 12:39:52.8 | 51.6 s | pass | same |
| 04 | 12:42:03.1 | 12:42:54.5 | 51.5 s | pass | same |
| 05 | 12:46:49.1 | 12:47:42.9 | 53.8 s | pass | same |
| 06 | 12:49:53.0 | 12:50:44.1 | 51.1 s | pass | same |
| 07 | 12:52:54.2 | 12:53:45.7 | 51.5 s | pass | same |
| 08 | 12:55:53.6 | 12:56:45.0 | 51.4 s | pass | same |
| 09 | 12:58:53.5 | 12:59:46.5 | 53.0 s | pass | same |
| 10 | 13:01:56.1 | 13:02:48.0 | 51.9 s | pass | same |

"Console: pass" is round 3's rule: `Boot-mode : Coldboot`; the stub's
`ssh host key: read 112 bytes` and `ssh user file: read 151 bytes`;
`prerelocated flag: 2`; `[INFO] ssh: the loaded image's host key and user
file bytes at 0x... are zero`; `[SSHD] host key: from the boot partition`
with state A's fingerprint; `[SSHD] users: 1 from the boot partition`;
`slmos>` about 34 s after power-on; no `[ERROR]`, `[FAIL]` or panic line;
four `[WARN]` lines, all on the deploy skill's known list. The client saw
state A's fingerprint, logged in with the password (`kernel status` in
the session reads `sha d00d250e3`) and was refused with a wrong one.
`bootNN-check-before.txt` shows the same two file hashes before every
boot: nothing writes the files back.

## Round 4: jetson-nano-1, the install on the real ESP

All from SD Linux after boot 10, in `special-NN-*.txt`.

| File | What was run | Result |
|---|---|---|
| `special-01`, `special-02` | `--ssh-state` offering state B through an `scp` that appends one byte to the uploaded `passwd` | `STAGING_MISMATCH`, exit 8, "The ESP was not mounted for writing"; `--check` after it shows state A's two hashes. Both offered files differ from the installed ones, so an install of either would show |
| `special-03`, `special-04` | `--ssh-state` with state B over the installed state A | exit 0. For each file: `renamed over the file in use: was <A>, now <B>`, read from a fresh mount after the drive cache was flushed; no temporary file, no marker, `fsck` clean before and after. **This is the check that a rename over an existing name on the board's vfat ESP does what the script assumes** |
| `special-05`, `special-06` | `SSH_STATE_TEST_CUT=change1 --ssh-state` with state A: stops after the first rename of S3, as a power cut would | exit 11. On the ESP: state A's key, state B's user file, `passwd.new`, the marker `installing`. `--check` prints the `INSTALL MARKER` line, the temporary-file line and `WARNING PARTIAL_INSTALL`, exit 0 |
| boot 11 (not counted) | cold boot with that mixed pair | console: `[slmos] ssh: ! \slmos\ssh\installing is there`, both files `REFUSED: an install of the host key and user file was not finished`, `sshd_start failed (-3)`; the client gets connection refused. No `[ERROR]` line |
| `special-07` | `--check` after that boot | the same four files with the same hashes, and the warning: the boot wrote nothing |
| `special-08`, `special-09` | `--ssh-state` with state A again | "`installing` was already there (an earlier install did not finish); finishing with this one", exit 0; state A's pair, no marker, no temporary file |
| `special-10` | `SSH_STATE_UNCHECKED=1 --ssh-state` with the damaged key | installed (`REFUSED: SHA-256 mismatch (damaged)` from the host check, overridden for the test) |
| boot 12 (not counted) | cold boot with the damaged key | `[SSHD] host key: ... REFUSED: SHA-256 mismatch (damaged). Not replaced and not used`, `users: 1 from the boot partition`, `sshd_start failed (-3)`; connection refused |
| `special-11` | `--check` after boot 12 | the key file still reads `858a7ab726c8169c`, the damaged file's hash: the refusing boot left it as it was (round 3 did not read it back) |
| `special-12`, boot 13 (not counted) | state A's key with the comment-only user file | `host key: from the boot partition`, `users: 0 from the boot partition`, sshd listening; the client sees state A's fingerprint and the login is refused |
| `special-13`, boot 14 (not counted) | `--ssh-state-clear`, then a cold boot | `[slmos] ssh: no \slmos\ssh on the boot volume`, `host key: generated, for THIS BOOT ONLY`, fingerprint `SHA256:VTGDnxW3+jxTfEIyH20FB7xS1YvRumArubVsVzUgYgQ` (not state A's or B's), `users: none`; the login is refused |

Boots 11 to 14 were cold boots like the ten (off for 50.8 to 51.9 s) and
each reached `slmos>` with no `[ERROR]` line; they are not part of the
series because they test refusals.

Not done on the board: a real power cut during an install, and failures
of single steps (a write, `fsck` or rename error). Those are the shim
tests' cases; the board run covers the staging refusal, the rename, one
simulated cut and the boot's answer to what it leaves.

## Round 4: jetson-nano-1, state left

`nano1-session-clear.txt` (13:20:11Z) removes the session image and its
entry; the SSH files went with `special-13`. `nano1-check-after.txt` (run
with the before sha as its argument) equals `nano1-check-before.txt`, and
`nano1-nvpmodel-after.txt` reads `25W` as before. Found on at SD Linux,
left on at SD Linux. Seven `record_change` calls, each made when the
change was made, and the release statement are in the call log.

jetson-nano-2 was claimed first (12:26:55Z) and released without any
action on it: its last fingerprint showed another holder's
`SLMOS.efi.prev`, which was a stop condition of the deploy skill at that
time. The series was run on jetson-nano-1.

## Round 4: pi-5-1, generate, reload, login (#1890 changed that store)

Files in `round4/pi-5-1/`; card hashes, `adduser`, `shutdown` and power
readings are in the call log (12:21Z to 12:25Z). Found off; the card
matched the last fingerprint.

- Before: `kernel_2712.img` `69e8db9418f540e0`, `kernel8.img`
  `8498d98b67e2dec7`, `config.txt` `97646aacc19d4a6f`,
  `slmstore/files.lfs` `290cda31451b11df`.
- Deploy: the test image as `kernel_2712.img` (card hash
  `f8c7b71bbfdee408`, equal to the build), the board's kernel kept as
  `.prev` and its store as `files.lfs.as-found`.
- Boot 1 (`pi5-boot1-console.txt`, the whole boot; power on 12:22:19.1):
  `host key: generated + persisted to /mnt/files/etc/ssh/host_ed25519_key`;
  `adduser r4test1400` answered `ok`; `pi5-boot1-ssh.txt`: fingerprint
  `SHA256:YHXc4B3fbhpeqCEhLB+8DCT/tksOBc3kAkD0EBwkj3Y`, authenticated,
  `sha d00d250e3`, a wrong password refused. `shutdown` saved the store;
  2.2 W before the outlet cut.
- Boot 2 (`pi5-boot2-console.txt`, the whole boot; outlet off 12:23:12.2
  to 12:23:34.6, 22.4 s): `host key: loaded from
  /mnt/files/etc/ssh/host_ed25519_key`; `pi5-boot2-ssh.txt`: the same
  fingerprint, authenticated, a wrong password refused.
- Restore: all four hashes equal the ones before; no `.prev`, `.test` or
  `.as-found` file.
- The board's own kernel (`402bbab2`) then booted to `slmos>`
  (`pi5-own-kernel-boot-console.txt`, power on 12:24:43.1), `shutdown`,
  outlet off 12:25:14.4; a `power_read` after it reads 2.05 W with
  `outlet_on` false (the strip's reading with the outlet switched off).
  All four files were hashed after that boot: the kernel, `kernel8.img`
  and `config.txt` are unchanged and `files.lfs` reads `a27eec108d72ec76`
  (the own kernel's shutdown saved the store). Found off, left off.

No console of this run has an `[ERROR]`, `[FAIL]` or panic line.

## Round 4: fix-proofs

Files in `round4/fix-proofs/`, made as in round 3: a separate checkout,
the head and time at the top of every `.log`, the mutant as the `.diff` of
the same name, the unchanged code passing (`fp-baseline-*`) and each
mutant failing. They ran on `9730bb162`, except
`fp-CHK-cost-leading-zero-accepted` and
`fp-W1-handler-does-not-ignore-signals` (on `d00d250e3`, which adds the
two tests that catch them: both mutants survived the first run) and
`fp-C6k-leading-zero-accepted` (on `31d785925`: its first run stopped at
a host-test fixture that began with `#` one time in 256, which that
commit fixes). The files the mutants change are the same at all three
heads.

Kernel (`make test NET_SSHD=ON RUNTIME_TEST=OFF HOST_UNIT_TESTS=
TEST_FILTER=<list>`; the two lists are in `fp-baseline-stub.log` and
`fp-baseline-store.log`):

| Mutant | Failing test |
|---|---|
| `A1`, `A2`: a loaded-image failure, or no device handle, reads as "absent" | `test_stub_loaded_image_failure_is_not_absent` |
| `A3`, `A4`: a boot-volume or open-volume failure reads as "absent" | `test_stub_boot_volume_failure_is_not_absent` |
| `A5`: any directory failure reads as "absent" | `test_stub_directory_or_file_failure_is_refused` |
| `A6`: other volumes are searched when the boot volume has no files | `test_stub_no_directory_is_absent`, `test_stub_clear_then_boot_reads_no_other_volume` |
| `A7`: the first volume is read, not the boot volume | 13 of the 14 stub tests |
| `M1`, `M2`: the marker is ignored, or an error looking for it reads the files | `test_stub_install_marker_refuses_both` |
| `M3`: the "partial" state is taken as read | `test_host_key_damaged_is_refused_not_replaced`, `test_users_damaged_is_refused_not_half_used` |
| `C6k`: a cost number with a leading zero is accepted | `test_users_cost_grammar_is_strict` |
| `E4a`, `C4a`: the digest or the hash context is not wiped (`boot_ssh.c`) | `test_envelope_wipes_its_hash_context` |
| `C4b` to `C4h`: one stack copy of user data not wiped | `test_users_stack_copies_are_wiped_on_every_path` |
| `C3`, `kC1b`: "active" read from the record, or always true | `test_active_is_latched_not_read_from_the_record` (`kC1b` also `test_files_store_is_untouched_without_the_stub`) |
| `C6`: the name rule not applied | `test_users_name_grammar_matches_the_host_tool` |
| `E6`: `r` and `p` not compared | `test_users_bad_content_is_refused`, `test_users_cost_grammar_is_strict` |

Scripts (`bash scripts/tests/test-jetson-uefi-deploy.sh`, and
`test-slmos-ssh-state.sh` for `C6t`): `S0-preflight-not-enforced`,
`S1-temporaries-not-tracked`, `S1S2-new-files-not-read-back`,
`S2-marker-not-written`, `S2-earlier-marker-counted-as-own`,
`S3-mv-without-T`, `S3-failure-is-tidied-like-S2`,
`S3-leftover-new-not-removed`, `S4-marker-not-removed`,
`CHK-partial-warning-removed`, `CHK-leftover-warning-removed`,
`CHK-cost-leading-zero-accepted`, `PUT-ssh-state-paths-not-refused`,
`PUT-staged-copy-not-compared`, `W1-handler-does-not-ignore-signals`,
`W2-tidy-after-a-failed-fsck`, `W3a-trailing-dots-and-spaces-kept`,
`W3b-case-not-folded`, `C6t-tool-cost-leading-zero-accepted`: 19 mutants,
19 fail; each log names the failing `not ok` lines.

**Not proved again in round 4.** The round-3 proofs that are not in these
lists (the QEMU UEFI mutants `fp-*-uefi-ssh`, the wiring checker's, and
the kernel mutants of tests this round did not change) were not run again
on the round-4 code; the tests themselves pass in the gates below. The
round-3 mutants of the volume search (`C1a`, `C1b`, `C2*`) have no code
left to mutate: the search was removed. `M1` was not run under QEMU's
UEFI (`test-qemu-uefi-ssh`'s `partial` boot), only against the fake
firmware.

## Round 4: local gates

Raw outputs in `round4/gates/`, each starting with the head, the time and
the command line, all through a login shell, all on `9730bb162` (the two
commits after it change one test script, then evidence and documentation).
`origin/main`'s #1897 is not in them.

| Gate | Command | Result (2026-12-27 UTC) | File |
|---|---|---|---|
| unit and QEMU tests | `bash -lc 'make test'` | exit 0, 11:25 to 11:45 | `make-test.log`, `make-test-boot-ssh-tests.txt` |
| the same with sshd | `bash -lc 'make test NET_SSHD=ON'` | exit 0, 11:45 to 12:02; `test_boot_ssh.c` has 45 tests | `make-test-net-sshd.log`, `make-test-net-sshd-boot-ssh-tests.txt` |
| QEMU UEFI | `bash -lc 'make kernel-clean && make kernel && make test-qemu-uefi'` | exit 0, 12:02 to 12:09; 9 SSH boots, with the unfinished install and the second volume | `make-test-qemu-uefi.log` |
| layout | `bash -lc 'make test-jetson-uefi-layout'` | exit 0 | `make-test-jetson-uefi-layout.log` |
| entry order | `bash -lc 'make check-jetson-entry-order'` | exit 0 | `make-check-jetson-entry-order.log` |
| braces | `bash -lc 'make check-braces'` | exit 0, 0 violations | `make-check-braces.log` |

The two `-boot-ssh-tests.txt` files are cut from `build/test-output.log`
after each run (the lines of the boot_ssh, passwd and sshd tests and the
summary). `bash scripts/tests/test-jetson-uefi-deploy.sh` (168 checks)
passed on `d00d250e3` and on `31d785925`. The same UEFI gate also passed
on `e01b99b01`, before `main` was merged in; its log was deleted by
mistake and is not here.

## Round 3: images

| Board | Command (through a login shell, after `make kernel-clean` with the same `KERNEL_BUILD_DIR`) | Size | sha256 |
|---|---|---|---|
| jetson-nano-1 | `make kernel PLATFORM=JETSON_ORIN_NANO NET_SSHD=ON KERNEL_BUILD_DIR=build/kernel-jetson-1400` | 10,250,240 B | `b2d35360de08470bf45589d92b9075876a622307db74a82e22832c5e729a3afb` |
| pi-5-1 | `make kernel PLATFORM=RASPI5 NET_SSHD=ON KERNEL_BUILD_DIR=build/kernel-pi5-1400` | 9,080,032 B | `9c3c8771945ca32b9426ee0e84dbe371233f283c541267a1741c9c0009c4ea02` |

Both were built from `13ecd21dc` with a clean tree
(`round3/gates/board-image-builds.log`). `git log HEAD..origin/main` was
empty when the series started and at a fetch at about 07:27Z, when the
Jetson run ended. `origin/main` moved to `0a4f80a0e` (#1909, a scheduler
and SMP change) at 07:43Z, after both boards were released. It is not
merged into this branch: no board has run this change together with
#1909, and the gates below ran without it ("Round 3: local gates"). Both
images report `sha 13ecd21dc` in `kernel status`. This host has the untracked shader
files, so both images embed the operator library ("Round 2: images" has
what that does to the size).

## Round 3: test keys, test users, passwords

Made on the development host with `scripts/slmos-ssh-state.py`; none of it
is in the repository.

- jetson-nano-1: a new throw-away Ed25519 key, fingerprint
  `SHA256:xusWm2OBJ4twdRyyDRr7AmtobfQLULDO/RPTjftrctg`, and the user
  `r3test1400` (`state-keygen.txt`, `state-adduser.txt`,
  `state-show-check.txt`). Its password is 24 random hex digits made for
  this round and read by the tool and the clients from a file outside the
  repository; it was never typed into a labctl call.
- pi-5-1: the board generated its own key (that is what its test checks),
  fingerprint `SHA256:sZXO8oDq7/qR5RWLxOEGLOXC1D09ULkgaXTIvHO3LIg`. The
  user `r3test1400` there was made with `adduser` on the console, with a
  second new password. That one was typed into a labctl `serial_send`
  call, and labctl's confirmation repeats the typed bytes in hex: both
  forms read `<password>` in `round3/labctl-calls-round3.txt`.
- Before the commit every file under `round3/` was searched for both
  passwords as plain text, as spaced and unspaced hex in either case and
  as base64 (with and without a line end), and for a private key or a
  password hash: none is there. Both test stores were deleted at the end
  of the run, so neither password opens anything now.
- In these files `<scratch>` stands for the session's scratch directory,
  `<session>` for its tool-result directory, `<worktree>` for the
  checkout, MAC addresses are `<mac>` and the owner columns of `ls -l`
  output are `<user>`. Addresses are the lab's private ones.
- Every `--check`, deploy and client record starts and ends with a UTC
  time from the development host and names the head it ran on.

## Round 3: how the off times are shown

`round3/outlet-off-times.txt` lists every `power_off` and `power_on` of
the round with the time labctl ran it and the time off between them. It is
worked out from `round3/labctl-calls-round3.txt` by this rule: a call on a
claimed board restarts the claim's clock when labctl runs it, and the
call's own result carries the new `expires_at`; that time minus the claim
length (7200 s for the session hold on jetson-nano-1, 2400 s for the fixed
claim on pi-5-1) is when the call ran, on labctl's clock.

The stamp in a `=== call` line is something else: the time the agent's
message holding the call was recorded. Calls of one message are stamped
together and then run by labctl in order, so the stamp can be much earlier
than the run. Boot 01 shows it: its `power_off`, a 50 s shell wait and its
`power_on` were issued in one message, the `power_on` is stamped 1.8 s
after the `power_off`, its result arrived 52 s later, and its `expires_at`
puts the outlet-on at 06:40:29.5Z, 52.1 s after the outlet-off. From boot
02 on the `power_on` was issued in a later message than the `power_off`
and the wait, so the two kinds of stamp agree to within 0.3 s.

## Round 3: jetson-nano-1, 12 cold boots, 12 passed

Files in `round3/jetson-nano-1/`. jetson-nano-1's power-on boot is SD
Linux, so each boot is the cold series of the deploy skill:
`scripts/jetson-uefi-deploy.sh --session --no-reboot` from SD Linux, the
outlet off for at least 45 s, the outlet on. The board's own `SLMOS.efi`
and BootOrder were not touched.

- `nano1-check-before.txt` (06:36:21Z): `--check` before any change:
  `SLMOS.efi` `2344cca7bd49a259`, no `slmos/ssh`, no BootNext.
  `nano1-nvpmodel-before.txt`: the raw `nvpmodel -q` output (`25W`).
- `nano1-ssh-state-install.txt`: `--ssh-state` installing the two files
  (written as `.new`, read back, renamed); `nano1-check-installed.txt`.
- Per boot `NN`: `bootNN-check-before.txt` (the SSH files unchanged, the
  previous BootNext consumed), `bootNN-deploy.txt` (session image
  `b2d35360de08470b`, BootNext set, SD Linux powered off),
  `bootNN-console.txt` (the whole console from power-on to `slmos>`),
  `bootNN-ssh.txt` (the client: `ssh-keyscan`, then a password login that
  runs `kernel status` and `sshd fingerprint`).

| Boot | Outlet off | Outlet on | Off for | Console | Client fingerprint and login |
|---|---|---|---|---|---|
| 01 | 06:39:37.4 | 06:40:29.5 | 52.1 s | pass | record lost (see below) |
| 02 | 06:43:02.7 | 06:43:56.2 | 53.4 s | pass | record lost (see below) |
| 03 | 06:47:52.3 | 06:48:45.1 | 52.8 s | pass | same key, authenticated |
| 04 | 06:50:55.2 | 06:51:49.1 | 53.9 s | pass | same key, authenticated |
| 05 | 06:53:58.6 | 06:54:55.0 | 56.4 s | pass | same key, authenticated |
| 06 | 06:58:56.7 | 06:59:50.6 | 53.9 s | pass | same key, authenticated |
| 07 | 07:02:03.3 | 07:02:57.1 | 53.8 s | pass | same key, authenticated |
| 08 | 07:05:05.5 | 07:05:59.1 | 53.6 s | pass | same key, authenticated |
| 09 | 07:08:11.0 | 07:09:05.0 | 54.0 s | pass | same key, authenticated |
| 10 | 07:11:14.2 | 07:12:07.4 | 53.2 s | pass | same key, authenticated |
| 11 | 07:14:18.0 | 07:15:11.7 | 53.7 s | pass | same key, authenticated |
| 12 | 07:17:21.0 | 07:18:15.6 | 54.6 s | pass | same key, authenticated |

Times are 2026-12-27 UTC on labctl's clock, from
`round3/outlet-off-times.txt`.

"Console: pass" means, in that boot's console file: the firmware's
`Boot-mode : Coldboot`; the stub's `[slmos] ssh host key: read 112 bytes`
and `ssh user file: read 151 bytes`; `prerelocated flag: 2`;
`[SSHD] host key: from the boot partition (\slmos\ssh\host_ed25519_key)`
with the test fingerprint; `[SSHD] users: 1 from the boot partition`;
`slmos>` about 34 s after power-on; no `[ERROR]`, `[FAIL]` or panic line
(the only match for `panic` is the capture's own header line, which quotes
its pattern); four `[WARN]` lines, all on the deploy skill's known list
(the RAM-disk notice and the three #1852 lines). "Same key, authenticated"
means the client got the test fingerprint from `ssh-keyscan`, ssh printed
`Authenticated to ... using "password"`, and the session's
`kernel status` read `sha 13ecd21dc`. The client's exit status is 255
because the session is ended by closing the connection, as in round 2.

**Boots 01 and 02 have no client record** (a slip of this run, in
`NOTE-boots-01-02-client-records.txt`). The checks were made while each
boot was up, but a helper script was run again for both at 06:45Z, with
the board down between boots, and wrote "no key, connection refused" over
both files. They are kept under the names `boot01-ssh-OVERWRITTEN.txt` and
`boot02-ssh-OVERWRITTEN.txt`. The consoles of boots 01 and 02 are complete
and pass. The series was therefore run to 12 boots: boots 03 to 12 are ten
cold boots in a row with every record, and no boot of the 12 failed.

The series shows the same key and the same user at each of 12 cold boots,
which is what #1400 asks for; the key and the user come from the ESP at
every boot and nothing is written back to it (`bootNN-check-before.txt`
shows the same two sha256 values, `4955c0f2df1cea70` and
`eaa0c1ec31a68c0c`, before every boot).

## Round 3: jetson-nano-1, a staging mismatch leaves the ESP as it was

`staging-mismatch-run.txt` (06:38:56Z), on the real ESP with the test key
and user already installed. `--ssh-state` was given another valid pair (the
comment-only user file of boot 14), and a host-side `scp` wrapper appended
one byte to the user file on its way to the board. Only the host's `scp`
was wrapped; the board ran the unchanged remote script. Result:
`STAGING_MISMATCH: the copy of slmos/ssh/passwd that reached the board
(sha256 1613821e80997335) is not the file the host checked
(6ee29160f86366b2). The ESP was not mounted for writing: nothing on it
changed`, exit 8. `staging-mismatch-check-after.txt` (06:38:59Z) is the
same as `nano1-check-installed.txt`: both files with their earlier sha256
values, no `.new` file. The run was judged safe for the board because the
check that refuses runs before the ESP is mounted for writing; the shim
tests cover the same case (`fp-C2a` below).

## Round 3: jetson-nano-1, a damaged key file is refused (boot 13, not counted)

- `damaged-key-flipped-byte.txt`: the damaged file is the test key with
  bit 0 of the byte at offset 20 flipped. Offset 20 is in the stored
  SHA-256 (bytes 16 to 47 of the 48-byte header), not in the key payload
  (bytes 48 to 111), so showing it gives away nothing. `cmp -l` prints
  ` 21 256 257`: byte 21 counted from 1, octal 256 in the good file and 257
  in the damaged one. sha256 `4955c0f2df1cea70` became `0899f59bc80af6ff`.
- `boot13-ssh-state-install.txt`: `--ssh-state` names the file as
  `REFUSED: SHA-256 mismatch (damaged)` and copies it only because
  `SSH_STATE_UNCHECKED=1` was set. `boot13-check-before.txt`: `--check`
  marks it `SHA-256 mismatch (damaged): the boot will refuse it`.
- `boot13-console.txt`: the whole cold boot (outlet off 07:20:32.6 to
  07:21:26.7, 54.1 s, `Boot-mode : Coldboot`). The refusal is printed at
  this boot, the one that reads the file:
  `[SSHD] host key: \slmos\ssh\host_ed25519_key on the boot partition REFUSED: SHA-256 mismatch (damaged). Not replaced and not used ...`,
  then `[SSHD] users: 1 from the boot partition` (the intact user file was
  still read) and `[SSHD] autostart: sshd_start failed (-3)`. The boot
  reached `slmos>` with no `[ERROR]`, `[FAIL]` or panic line.
- `boot13-shell.txt`: on the console `sshd status` reads `sshd: stopped`,
  `sshd fingerprint` reads `no host key loaded`, `kernel status` reads
  `sha 13ecd21dc`. `boot13-client.txt`: the board answers ping,
  `ssh-keyscan` gets no key, a TCP connection to port 2222 is refused.
- Not read in this round: the file on the ESP after boot 13. The next
  step replaced it (`boot14-ssh-state-install.txt`) without a `--check`
  first, so "not replaced" rests on the console line here and on round 2's
  `boot11-check-after.txt`, which read the file back at `3ffa10bbc`.

## Round 3: jetson-nano-1, a user file with no users (boot 14, not counted)

- `nousers-file.txt`: a valid user file whose payload is two comment lines
  and a blank line (110 B, sha256 `6ee29160f86366b2`).
- `boot14-ssh-state-install.txt`: `--ssh-state` accepts it
  (`user file, 0 user(s)`), exit 0. `boot14-check-before.txt`: `--check`
  lists it and exits 0; before the fix it exited 1 on such a file (C5).
- `boot14-console.txt`: cold boot (outlet off 07:24:04.4 to 07:24:58.3,
  53.9 s): `ssh user file: read 110 bytes`, the key from the boot
  partition, `[SSHD] users: 0 from the boot partition`, sshd listening on
  port 2222, no `[ERROR]`, `[FAIL]` or panic line.
- `boot14-ssh.txt`: the client gets the test fingerprint, and the password
  login is refused: `Permission denied (password)`.

## Round 3: jetson-nano-1, state left

`nano1-ssh-state-clear.txt` (07:26:56Z) and `nano1-session-clear.txt`
(07:26:58Z) remove the SSH files, the session image and its boot entry.
`nano1-check-after.txt` (07:27:00Z, run with the before sha as its
argument) is the same as `nano1-check-before.txt`: `SLMOS.efi`
`2344cca7bd49a259`, no `slmos/ssh`, no session image or entry, no BootNext,
the same BootOrder. `nano1-nvpmodel-after.txt` is the raw `nvpmodel -q`
output: `NV Power Mode: 25W`, `1`, as before. The board was found on at SD
Linux and was left on at SD Linux; nothing of the test is left on it. Both
changes and both reverts are in labctl's record (`record_change` in the
call log), and the release statement is the last jetson-nano-1 call there.

## Round 3: pi-5-1, the Pi 5 still keeps the key and users on LittleFS

Files in `round3/pi-5-1/`; card hashes and the `adduser` call are in
`round3/labctl-calls-round3.txt` (07:28Z to 07:34Z). The board was found
off. Custody showed six holders since this task's last claim; the card
matched the last holder's fingerprint.

- Before: `kernel_2712.img` `69e8db9418f540e0` (7,998,064 B), `kernel8.img`
  `8498d98b67e2dec7`, `config.txt` `97646aacc19d4a6f`,
  `slmstore/files.lfs` `32a26c5d52d0123f`.
- Deploy: the test image as `kernel_2712.img` (card hash
  `9c3c8771945ca32b`, equal to the build), the board's kernel kept as
  `.prev`, its store renamed to `files.lfs.as-found` so that the test
  starts from an empty store and the board's own store is not written.
- Boot 1 (`pi5-boot1-console.txt`, 233 lines, power on 07:29:27.6):
  `[SSHD] host key: generated + persisted to /mnt/files/etc/ssh/host_ed25519_key`.
  `adduser r3test1400 <password>` on the console answered `ok`.
  `pi5-boot1-ssh.txt`: fingerprint
  `SHA256:sZXO8oDq7/qR5RWLxOEGLOXC1D09ULkgaXTIvHO3LIg`, password login
  authenticated, `sha 13ecd21dc`, a wrong password refused. `shutdown`
  saved the store.
- Boot 2 (outlet off 07:30:19.3 to 07:30:44.7, 25.4 s):
  `[SSHD] host key: loaded from /mnt/files/etc/ssh/host_ed25519_key`;
  `pi5-boot2-ssh.txt`: the same fingerprint, authenticated, a wrong
  password refused. **Only the last 45 lines of this boot's console were
  captured** (`pi5-boot2-console-last45lines.txt`; the capture was made
  with `tail=45` by mistake), so its error scan is incomplete and this boot
  is not counted as a scanned boot.
- Boot 3, added for that reason (`pi5-boot3-console.txt`, the whole boot,
  229 lines; outlet off 07:31:20.7 to 07:31:46.9, 26.2 s): the key loaded
  from the store; `pi5-boot3-ssh.txt`: the same fingerprint, authenticated,
  a wrong password refused.
- Restore: the board's kernel and store renamed back, the test kernel and
  the test store deleted; the four hashes equal the ones before, no
  `.prev`, `.test` or `.as-found` file.
- The board's own kernel booted once after the restore
  (`pi5-own-kernel-boot-console.txt`, 225 lines, power on 07:33:09.5,
  build `402bbab2`, `slmos>`), then `shutdown` and the outlet off at
  07:33:40.3. After it `kernel_2712.img` is unchanged (`69e8db9418f540e0`)
  and `files.lfs` reads `4858a96cd0278778`: the own kernel's shutdown
  saved the store. The board was found off and left off.

No console of this run has an `[ERROR]`, `[FAIL]` or panic line (boot 2:
none in the 45 lines captured). The board had an Ethernet link, so the two
#1393 lines did not appear. The Pi 5 has no 45 s rule; its off times are
in `round3/outlet-off-times.txt`.

## Round 3: fix-proofs

Files in `round3/fix-proofs/`. Every proof ran on `13ecd21dc` in a
separate checkout of that commit, and every `.log` starts with the commit
it ran on (`head: 13ecd21dc...`), the time, and `git diff --stat` of the
mutant; the mutant itself is the `.diff` of the same name. A proof is the
unchanged code passing (the `fp-baseline*` logs) and the mutant failing.
The files the mutants change are the same at the branch head as at
`13ecd21dc`: the commits after it touch only `docs/evidence/` and this
README.

Kernel mutants (`make test NET_SSHD=ON RUNTIME_TEST=OFF HOST_UNIT_TESTS=
TEST_FILTER=<the seven tests below>`; `fp-baseline.log` passes all seven;
each mutant also has its `-make.log` and `-test-output.log`):

| Finding | Mutant | Test that fails |
|---|---|---|
| C1 | `fp-C1a`: the device path of each volume is asked a second time | `test_stub_ranks_each_volume_once`, `test_stub_device_path_failure_is_not_absent` |
| C1 | `fp-C1b`: a failed device-path lookup is not treated as undetermined | `test_stub_device_path_failure_is_not_absent` |
| C3 | `fp-C3`: `boot_ssh_active()` reads the record's status again | `test_active_is_latched_not_read_from_the_record` |
| C4 | `fp-C4a`: the SHA-256 context is not wiped | `test_envelope_wipes_its_hash_context` |
| C4 | `fp-C4b` to `fp-C4h`: one of the seven stack wipes in `passwd.c` removed (verify scratch, rebuild scratch, the walked entry, the `passwd_any_users` copy, the `adduser` entry, the `passwd` entry, the line text) | `test_users_stack_copies_are_wiped_on_every_path`, each at the wipe count of the call the mutant changed |
| C6 | `fp-C6`: the user-name rule is not applied to the boot file | `test_users_name_grammar_matches_the_host_tool` |
| E6 | `fp-E6`: only the `r` and `p` comparison removed | `test_users_bad_content_is_refused` |

The first C6 mutant did not compile (removing the call left the function
unused), and the helper then copied the previous mutant's test output, so
its "failure" proved nothing. It was thrown away, the helper now deletes
the old output before each run, and `fp-C6` is the rerun with a mutant
that compiles; no kernel mutant log here has a compiler `error:` line.

Script and tool mutants (`bash scripts/tests/test-jetson-uefi-deploy.sh`,
baseline `fp-baseline-deploy.log`; `bash scripts/tests/test-slmos-ssh-state.sh`,
baseline `fp-baseline-tool.log`; `make check-efi-ssh-wired`, baseline
`fp-baseline-wired.log`):

| Finding | Mutant | Failing line |
|---|---|---|
| C2 | `fp-C2a`: the staged copy is not compared with the checked file | `--ssh-state: staging mismatch at upload 1`, `... at upload 2` and one more (3) |
| C2 | `fp-C2b`: the upload is taken from the source directory, not the snapshot | `--ssh-state: source changed during the wait` |
| C2 | `fp-C2c`: the files in use are written over, not replaced by rename | `--ssh-state: lost write of the temporary files` |
| C5 | `fp-C5`: a comment-only user file ends `--check` | `--check: comment-only user file (rc=1)` |
| C6 | `fp-C6t`: the host tool does not apply the user-name rule | 8 lines, such as `a user named a tab: accepted` |
| E7 | `fp-E7`: the host tool does not compare `p` (it still compares `r`) | `a p the kernel does not hash with (p=2): accepted` |
| E7 (D8) | `fp-D8`: `unstage` removes any directory a staged file was in | `--put into slmos/ssh: staging directory` (a new test) |
| earlier findings, rerun | `fp-D1` to `fp-D7`, `fp-E3`, `fp-T1` to `fp-T5`, `fp-X1`, `fp-X2`, `fp-W1` | each fails; the `patch-*.out` files show how each round-1 or round-2 diff applied to this head |

UEFI boots (`make test-qemu-uefi-ssh`, eight QEMU UEFI boots in a work
directory named `run it's.XXXXXX`; `fp-baseline-uefi-ssh.log` passes):

| Finding | Mutant | Failing line |
|---|---|---|
| C7 | `fp-C7a`: `qemu-uefi-boot.sh` splits its file lists on spaces | `qemu-uefi-boot: missing build/qemu-uefi-ssh/run` |
| C7 | `fp-C7b`: the hook names its path in single quotes | `hook.sh: line 2: unexpected EOF while looking for matching` and `qemu-uefi-boot: FAIL (HOST_HOOK ... exited 2)` |
| earlier | `fp-V1`: the old login checks | `selfcheck: 'refused' counted as a rejected login` |
| earlier | `fp-U1`: the fallback path does not wipe the loaded copy | `fallback: 'ssh: the loaded image's host key and user file bytes at ... are zero' not in ...` |
| earlier | `fp-U2`: a missing directory is an error | `missing-1: '[slmos] ssh: no \slmos\ssh on any volume' not in ...` |
| earlier | `fp-U3`: the header length is not checked | `damaged: '[SSHD] users: ... REFUSED: its header length and its size disagree ...' not in ...` |
| earlier | `fp-U4`: an oversized file is cut to fit | fails at the `oversized` case |
| earlier | `fp-U5`: the user file's checksum is not checked | fails at the `bad-users` case |

`fp-U4` and `fp-U5` were run twice. The first run overlapped with another
mutant build started in the same checkout by mistake, so both results were
thrown away and the two were run again alone; the logs here are the
second run.

**All 44 tests of `kernel/tests/test_boot_ssh.c`.** The 38 tests of round
2 were rerun against the four round-2 mutant sets, applied to this head
with `patch -F3` (`patch-kA.out` to `patch-kC2.out`); the six new tests are
the ones in the first table above.

| Set | Tests that fail on `13ecd21dc` |
|---|---|
| kA (all hunks applied) | the 13 of round 2 (`[FAIL] 13 total failure(s)`) |
| kB (6 of 7 hunks applied: the seventh changed the two-pass volume loop that C1 removed) | 11 of round 2's 12; `test_stub_prefers_nvme` passes |
| kB7 (new, for that hunk: NVMe volumes are not ordered first) | `test_stub_prefers_nvme` |
| kC1 (the `boot_ssh.c` hunk did not apply: C3 rewrote `boot_ssh_active()`) | 8 of round 2's 9; `test_files_store_is_untouched_without_the_stub` passes |
| kC1b (new, for that hunk: `boot_ssh_active()` is always true) | `test_files_store_is_untouched_without_the_stub` |
| kC2 (all hunks applied) | the 5 of round 2 |

So each of the 44 tests fails in at least one mutant on `13ecd21dc`. The
`r=16` and `p=2` cases have their own mutant now (`fp-E6`), which removes
nothing else.

**H1: `test_boot_ssh_detach_live_record()`**, rerun on `13ecd21dc`
(`fp-H1-baseline*`, `fp-H1-detach-call-removed*`): a filtered
`NET_SSHD=ON` test kernel booted through QEMU UEFI by hand with a
throw-away key and user file. Unchanged code: the stub reads both files
(`read 112 bytes`, `read 146 bytes`) and the test passes. With the call in
`test_harness_init()` removed: `FAILED at .../test_boot_ssh.c:605 -
BOOT_SSH_NOT_UEFI should not equal g_boot_key_status`, `[FAIL]
test_live_record_is_the_boots_and_in_data`. **This is a hand-run boot that
no gate covers**: `make test`, `make test-qemu-uefi` and CI do not boot a
test kernel through UEFI with the files present, so nothing automated
fails if the call is removed. Adding it to `make test-qemu-uefi` was not
done: that target boots the production image, and this proof needs a
second, filtered test-kernel build and its own UEFI boot.

## Round 3: local gates

Raw outputs in `round3/gates/`, each with its command, the head it ran on
and start and end times; all through a login shell.

The gates ran on `6a0650fd6`, the commit that adds the round-3 record: its
code and tests are those of `13ecd21dc`, and it adds `docs/evidence/` files
and this README. The commit after it adds the gate logs and this table,
and nothing else, so no gate has run on that last commit itself.
`origin/main` `0a4f80a0e` (#1909) is not merged in: these runs are without
it. CI, which tests the pull request merged with `origin/main`, passed on
`6a0650fd6` with #1909 (all checks, the ten required ones included).

| Gate | Result (2026-12-27 UTC) | File |
|---|---|---|
| `make test` | passed, 08:34 to 08:51 | `make-test.log`; the per-test lines of `test_boot_ssh.c` (29 tests without `NET_SSHD`) in `make-test-boot-ssh-tests.txt` |
| `make test NET_SSHD=ON` | passed, 08:51 to 09:09 | `make-test-net-sshd.log`; the per-test lines of `test_boot_ssh.c` (44 tests, 44 passed) in `make-test-net-sshd-boot-ssh-tests.txt` |
| `make test-qemu-uefi` (with `test-qemu-uefi-ssh`) | failed once for a reason outside the code, then passed, 09:25 to 09:29 | `make-test-qemu-uefi-run1-wrong-image.log`, `make-kernel.log`, `make-test-qemu-uefi.log` |
| `make test-jetson-uefi-layout` | passed | `make-test-jetson-uefi-layout.log` |
| `make check-jetson-entry-order` | passed | `make-check-jetson-entry-order.log` |
| `make check-braces` | passed, 0 violations | `make-check-braces.log` |

`make test` prints the QEMU console to `build/test-output.log`, not to its
own output, so the two `-boot-ssh-tests.txt` files are cut from that file
after each run; each starts with the command that cut it.

The first `make test-qemu-uefi` run was started without the `make kernel`
the target asks for, so it booted whatever `build/kernel/slmos.bin` was
left from earlier work. That boot printed `[slmos] reloc: ABORT link range
not all RAM` and the firmware's `Load Error`, which is what an image linked
for another board does under QEMU; which earlier build left the file was
not established. After `make kernel-clean && make kernel` on the same
commit the gate passed.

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

**Correction (round 3).** The cause of the whole difference is therefore
not confirmed. What is measured is that the shader files change this
host's image by 532,480 B. The embedded blob itself is 529,920 B (the
boot console's `[oplib] embedded blob` line), so counting only the blob
the unexplained remainder is 14,848 B, and counting the measured
with-and-without difference it is 12,288 B. Neither remainder has been
traced to a cause.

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
- User: `r2test1400`. Password: 24 random hex digits made for the run; the
  clients read it from a file outside the repository
  (`round2/../tools/ssh-login-check.sh`).
  **Correction (round 3).** An earlier version of this file said the
  password was shown as `<password>` wherever it was typed. That was not
  true: the `adduser` line in `round2/labctl-calls-round2.txt` was masked,
  but labctl's confirmation of the same call repeated the typed bytes in
  hex (`will_do.bytes_hex`), and that form was committed and pushed
  (commit `01549a335`). It is masked in the file now; the earlier commits
  keep it, since history is not rewritten. The password is burnt. It was
  only ever valid on two test stores, both deleted since: the test user
  file on jetson-nano-2's ESP (removed with `--ssh-state-clear`, "state
  left" below) and the test `files.lfs` on pi-5-1's card (deleted at the
  restore). Round 3 used new passwords, and its files were searched for the
  plain, hex and base64 forms before they were committed.
- The Pi 5 generated its own key (that is what its test checks); its
  fingerprint was `SHA256:Jr4nvA7ELajHNwGA21AM4evXjqbbfXxwlK8tCcZyNH8`.
- In these files `<scratch>` stands for the session's scratch directory,
  `<session>` for its tool-result directory, `<ip>` is not used (addresses
  are the lab's private ones), MAC addresses are `<mac>` and the owner
  columns of `ls -l` output are `<user>`.

## Round 2: jetson-nano-2, 10 cold boots, 10 passed

Files in `round2/jetson-nano-2/`. The board's own `SLMOS.efi`,
`SLMOS.efi.prev` and BootOrder were not touched.

**Correction (round 3): the `power_on` of boot 1.** In
`round2/labctl-calls-round2.txt` the `power_on` of boot 1 is stamped
11:51:17.172Z, 1.4 s after its `power_off`. That stamp is when the agent's
message holding the call was recorded, not when labctl ran it. For boot 1
the `power_off`, a 50 s shell wait and the `power_on` were issued in one
message, and the calls ran in order: the `power_on` result is stamped
11:52:09Z, and the claim's `expires_at` in it, 13:52:07.3Z, is 7200 s (the
session hold) after labctl ran the call, so the outlet went on at
11:52:07Z, about 52 s after it went off. "Round 3: how the off times are
shown" below gives the rule; round 3's boot 01 has the same shape.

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

**Correction (round 3).** Offset 70 is inside the key payload, so the two
byte values cannot be shown without giving away a bit of a private key,
and round 2 has no record of the flip beyond the two file hashes. Round 3
flips a byte of the stored hash instead (offset 20) and shows it
(`round3/jetson-nano-1/damaged-key-flipped-byte.txt`). The refusal is seen
at the boot that reads the damaged file, which is this boot; an earlier
wording, "at the next boot", was loose.

The first attempt, right after boot 10, was cut off by a failure of the
session on the development host (2026-12-26 12:25 UTC) after `power_off` and
before `power_on`; its three files are kept as `interrupted-boot11-*.txt`.
The board stayed off with the damaged key, the test user, the session image
and BootNext in place. Another task then used the board (2026-12-27 02:19 to
03:01 UTC, custody record in the call log): it replaced and later cleared
the session image and left `\slmos\ssh` alone. The boot was then run again
from the start, 2026-12-27 03:02 to 03:07 UTC:

**Correction (round 3): what the board held, and how the claim ended.**
The session claim of 2026-12-26 was never released: the session died, and
labctl ended the claim by expiry with no release statement (the custody
block in the call log, 2026-12-27 02:20:01Z: `your last claim ended
without a statement (expired); state unknown`, baseline 2026-12-26
14:26:03Z). From the outlet-off at 12:24Z on 2026-12-26 until this task
claimed the board again at 03:01Z on 2026-12-27, jetson-nano-2 therefore
held test state that no labctl record declared:

- on the NVMe ESP, `\slmos\ssh\host_ed25519_key`, the damaged test key
  (`1923911c2924db6b`), and `\slmos\ssh\passwd`, the test user file. Both
  stayed for the whole period (`resume-check-found.txt`);
- `\EFI\SLMOS\SESSION.efi` (the `3ffa10bbc` test image), the "SLM-OS
  Session" boot entry and a BootNext pointing at it, until the other task
  replaced and later cleared the session image. When that happened is
  inferred from that task's release statement in the custody record, not
  seen by this task;
- `SLMOS.efi`, `SLMOS.efi.prev` and BootOrder were as before the run.

A `NET_SSHD=ON` image booted in that period would have refused the damaged
key and not started sshd; that is inferred from the code and from boot 11
below, not observed in that period. An image without `NET_SSHD` does not
read the files. Two calls were made on jetson-nano-2 while the other
task held it (2026-12-27 02:19:52Z to 02:20:08Z in the call log), besides
the read-only state checks: `power_read`, which reads the outlet and
changes nothing, and `request_sbc_release`, which records a message for
the holder (the warning about the damaged key) and changes nothing on the
board. The `get_claim` and `get_custody` calls up to 02:54Z are reads.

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
| `make test` | failed once (1 failure, `test_fault_dump_lock_owner_reenters_as_nested`, a 5 ms timing bound in a file this branch does not touch; the likely cause is host load from other sessions, which was not measured; #1895), then passed | `make-test-run1-failed.log`, `make-test.log` |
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
