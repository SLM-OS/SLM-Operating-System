# Evidence: user management on the console only (#1518), bad names, host-key read retry (#1719 item 1)

Recorded 2026-12-26 for the pull request of branch
`fix/1518-console-only-users`. Home paths are replaced by `~` and MAC
addresses by `<mac>` (`scripts/check-evidence-scrub.py --fix`; the bare
12-digit MACs of the UEFI boot menu were replaced before the copy).

## Fix-proofs (`fix-proofs/`)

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

## Board runs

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
