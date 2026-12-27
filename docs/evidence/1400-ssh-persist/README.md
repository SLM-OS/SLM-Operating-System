# #1400: SSH host key and users on the Jetson boot partition

Hardware record and fix-proof logs for the pull request that closes #1400
(PR #1891). There are three records:

- **Round 3** (the "Round 3" sections and `round3/`): the current one.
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
| later commits of this pull request | none | none: they add files under `docs/evidence/1400-ssh-persist/` and change this README only ("Round 3: local gates" names them) |

**Correction (round 3).** An earlier version of this file said that the
commits after `3ffa10bbc` changed documentation and evidence only. That
was wrong for the merged head `64c9c4f69`, whose image also had #1863's
changes, which no board had run. jetson-nano-2 has not run any head after
`3ffa10bbc`: round 3 used jetson-nano-1, because another task held
jetson-nano-2 (the first call in `round3/labctl-calls-round3.txt`).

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
