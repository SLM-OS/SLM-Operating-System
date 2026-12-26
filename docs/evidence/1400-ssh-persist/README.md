# #1400: SSH host key and users on the Jetson boot partition

Hardware record and fix-proof logs for the pull request that closes #1400.
All runs: 2026-12-26 UTC, images built from commit `0bb627ae9`
(`fix/1400-jetson-ssh-persist`, `origin/main` `d2940fd4e` merged in) with
`NET_SSHD=ON`.

| Image | sha256 |
|---|---|
| `make kernel PLATFORM=JETSON_ORIN_NANO NET_SSHD=ON` | `8a23a68f954af2830412a8e01b4fceaa3e2c71d3488894f1ce86ceda2a393432` |
| `make kernel PLATFORM=RASPI5 NET_SSHD=ON` | `c255980e9c269991ecebc2101fd99735c73930daed301bec17b22080ff766960` |

## Test key and test user

The key and the user file were made for this run with
`scripts/slmos-ssh-state.py` on the development host and are not in the
repository.

- Host key: a throw-away Ed25519 key, fingerprint
  `SHA256:dZZQh+lwvnzDxnNhpQKQjVkRGK3+6OxElTcOe/dfpaU`.
- User: `persist1400`, password `persist1400-test-pw`.
- Both files were removed from jetson-nano-2's ESP at the end
  (`--ssh-state-clear`); nothing from this run is left on either board.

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
  Then `adduser persist1400 persist1400-test-pw` on the console replied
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
