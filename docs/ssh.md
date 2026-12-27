# SSH (#199)

The SLM-OS SSH daemon: how to build and use it, what does not work yet, its
design and its tests. The threat model is in [`security.md`](security.md);
the other network services are in [`networking.md`](networking.md); the
per-platform matrix is [`fact-sheets/networking.md`](fact-sheets/networking.md).

**Status.** Working on ARM64 in a `NET_SSHD=ON` build; **not in a default
build** on any platform, and **not built for x86-64** (the SSH sources are
compiled only when `ENABLE_NETWORKING AND NET_SSHD AND NOT PLATFORM STREQUAL
"X86_64"`). Validation:

- **QEMU ARM64** (2026-12-13, main `a81f8838`): OpenSSH 9.6p1 password login,
  the shell, `sshd` commands and the restart after `net restart` (transcript
  [below](#trying-it-in-qemu)). CI runs the SSH suites on every PR in the
  `NET_SSHD=ON` QEMU job ([`testing.md`](testing.md#ci)).
- **Jetson, UEFI-direct** (jetson-nano-2, 2026-12-03): the networking smoke test
  logged in over SSH on both `eth0` and `usb0` in three runs
  ([`evidence/usb0-1318/raw/smoke-run1.txt`](evidence/usb0-1318/raw/smoke-run1.txt)
  to `smoke-run3.txt`: `ssh PASS port 2222: password login, net status:
  Network: UP`).
- **Earlier hardware passes** (May 2026, kexec-era Jetson boot on
  jetson-nano-1, and pi-5-2): KEX, password login, the shell and host-key
  pinning, recorded under [Hardware validation](#hardware-validation).

## Why

The telnet shell (port 2323) has no authentication and no encryption.
SSH adds:

- **Encrypted transport** (AES-256-GCM).
- **Password authentication** against scrypt hashes in
  `/mnt/files/etc/passwd`.
- **A server identity** (Ed25519 host key, SHA-256 fingerprint from
  `sshd fingerprint`). On the Jetson it is not kept across reboots:
  `/mnt/files` is a RAM disk there (#1400). On the Pi 5 it is on the SD card
  (#1551).
- **A bootstrap gate**: sshd refuses every login until at least one user
  exists.

**SSH protects little while the telnet shell is running.** Anyone who can
reach port 2323 gets the same shell with no login. `adduser`, `passwd` and
`deluser` are refused there, as in every session but the serial console
(#1518, [User management on the console only](#user-management-on-the-console-only)),
but the rest of the shell is not: a telnet session can still read and write
any file, `/mnt/files/etc/passwd` and the host key included, with `cat`,
`write`, `cp` and `rm`. Pi 5 and Jetson images start the telnet shell at
boot; an image meant to rely on SSH is built with
`-DNET_TELNETD_AUTOSTART=OFF` (below).

## Operator guide

### Build

```bash
make kernel PLATFORM=JETSON_ORIN_NANO NET_SSHD=ON
# SSH only, without the boot-time telnet shell:
make kernel PLATFORM=JETSON_ORIN_NANO NET_SSHD=ON \
    EXTRA_KERNEL_CMAKE_ARGS=-DNET_TELNETD_AUTOSTART=OFF
```

On the Pi 5 and the Jetson, sshd then starts at boot on port 2222
(`NET_SSHD_AUTOSTART`, default ON there), and the console prints
`[SSHD] autostart: listening on port 2222`. On QEMU it waits for
`sshd start`. If the stored host key cannot be read at that moment, autostart
tries again, 3 attempts in all
([Host key read at boot](#host-key-read-at-boot)). On a boot whose entropy is jitter-only (fewer than 32 usable
firmware seed bytes and no working hardware TRNG) sshd does not start at
all, by autostart or by hand, and the console names the missing seed
source: see
[Jitter-only boots](#jitter-only-boots). `NET_SSHD=ON` links wolfSSH (GPL-3.0+) and wolfCrypt
(GPL-2.0+), so the image is covered by the GPL (README "License", #1258).

### First login

On the serial console (the only session that exists before a user does,
unless the telnet shell is running):

```
slmos> adduser root <password>
adduser root: ok
slmos> sshd status
sshd: running port=2222 accepted=0 kex_ok=0 kex_fail=0 active=0
slmos> sshd fingerprint
SHA256:cMCrlbtlfKbeKAa4yJKQ9KtGD7TWlXZ4xvwPPqZqObM
```

Then, from a host on the same network:

```bash
ssh -p 2222 root@<board-ip>
```

Check the fingerprint OpenSSH prints against `sshd fingerprint` before
accepting it. Without the serial console there is no trustworthy way to
read the fingerprint (the telnet shell could be answered by anyone on the
network), so do not accept a new host key without it. The user name is
any name made with `adduser` (up to 32 characters); the password, up to
128 characters, is checked against its scrypt hash. A password with
spaces is quoted: `adduser root "two words"`. `adduser` and each login
run one scrypt (a 32 MB working set); its time on the boards has not been
measured, so a pause of a moment is expected. KEX and the password must
finish within 60 s of the session starting (just after the TCP
connect), or sshd drops the connection.

The console line
`[SSHD] host key: generated + persisted to /mnt/files/etc/ssh/host_ed25519_key`
does not mean the key survives a reboot: "persisted" means written to that
file system. On the Jetson that is in RAM, and the next reboot empties it; on
the Pi 5 it is on the SD card (#1551).

### Commands

| Command | Does |
|---|---|
| `adduser <name> <password>` | Add a user (writes `/mnt/files/etc/passwd`). Serial console only |
| `passwd <name> <new-password>` | Set a user's password; the old one is not asked for. A name that is not in the file is added. Open sessions are not ended. Serial console only |
| `deluser <name>` | Remove a user; refuses to remove the last one. Open sessions of that user are not ended (`sshd stop` ends all). Serial console only |
| `whoami` | `console` on the serial console, `ssh` in any network session (telnet included, #1401) |
| `sshd start [port]` / `stop` / `status` | Control the daemon (default port 2222). `stop` also disconnects every open SSH session. It does not wait for them: each session's task ends as soon as the command it runs returns, and `active=` counts it until then. `status` counts sessions (`active=`) but does not list them. To end one session, `kill` its task (`sshd-<N>` in `tasks`); `telnetd kick` covers telnet sessions only. `status` adds `timeouts= last_err= last_cpu=` once a key exchange has failed |
| `sshd fingerprint` | The host key's SHA-256 fingerprint |
| `sshd regenerate-host-key` | Make and save a new host key. Also stops the listener (and so every SSH session); `sshd start` brings it back. Run it from the serial console. If the key cannot be saved the command fails and sshd keeps the old key; if only the last sync of the rename failed, the card may already hold the new key, so the fingerprint can change at the next boot. The command also returns an error when the new key was saved but its `.pub` file was not |

A save that fails (card error, full disk) makes `adduser`, `passwd` and
`deluser` return an error, and the users that were there stay (#1579). When
sshd starts without a stored host key and cannot save the new one, it uses the
key until the next boot, which makes another; the console prints
`[SSHD] host key: persist failed`.

A read that fails is not a missing file (#1609). Only a file that is not
there counts as "no users yet" or "no host key yet":

- If `/mnt/files/etc/passwd` is there but cannot be read, `adduser`,
  `passwd` and `deluser` print `[passwd] cannot read
  /mnt/files/etc/passwd: nothing changed` and return `io error`. A file
  larger than 2303 bytes (one byte under the 2304-byte read buffer) gives
  `too large to change`, for `deluser` too; logins still work. The commands
  since #1609 never write more than 2303 bytes, but a file edited by hand, or
  one that an earlier image filled to exactly 2304 bytes, can be that
  large. To recover, on the serial console: `rm /mnt/files/etc/passwd`,
  then `adduser` each user again (until a user exists sshd refuses every
  login). Before #1609 a failed read counted as an empty file, and the
  command replaced the file with one that held only its own user.
  sshd reads the file at each login attempt (`passwd_any_users`,
  `passwd_verify`), so every other user's next login was refused; SSH
  sessions already open were not affected, as sessions are not checked again
  after login. A read that fails during a login refuses that login only.
- A host key file that is there but cannot be read, or is not 64 bytes, is
  left as it is: sshd does not start, and the console prints `[SSHD] host key:
  cannot read ...` (or `... is not 64 bytes`). Before #1609 sshd made a new
  key and saved it over the old one, so clients saw a changed fingerprint.
  `sshd regenerate-host-key` replaces the key on purpose. At boot a failed
  read is tried again before sshd stays down
  ([Host key read at boot](#host-key-read-at-boot)).
- `cp` writes `<dst>.cp-tmp` and renames it over the destination once the
  whole source is copied; a read error used to end the copy like the end of
  the file, with `Copied N bytes` and a short destination.

Changes to the user list run one at a time, so two shells that change users
at once both land, and a `kill` of a task in the middle of a change waits until
the change has ended (a kill-deferred section, `kernel/include/kill_defer.h`).
A power cut or kill leaves `/mnt/files/etc/passwd` old or new, whole: the new
list is written to `/etc/passwd.tmp`, synced and closed, and a single
`lfs_rename` commit replaces the old file. A `/etc/passwd.tmp` left by a cut is
overwritten by the next change. `test_passwd_power_cut_old_or_new` mounts the
RAM disk as it was after each card write of a `passwd`; a cut inside one write
is left to LittleFS's commit checksums, which make a half-written commit count
as not written.

The password is typed on the command line, so it shows on the serial console
and in any capture of it.

### User management on the console only

`adduser`, `passwd` and `deluser` run on the serial console only (#1518). In
a telnet or an SSH session each of them prints

```
slmos> adduser eve fromtelnet
adduser: refused: user management runs on the serial console only (#1518)
```

returns an error and changes nothing; the arguments are not looked at. Before
#1518 they ran in every session, so anyone who reached the unauthenticated
telnet port could add an SSH user or reset any password and then log in over
SSH, and a logged-in SSH user could do the same to every other user.

- The check is in the three handlers (`refused_off_console`,
  `kernel/net/ssh/passwd_shell.c`), not in the command table or the help text.
- "On the console" means that the running task is bound to the console
  session (`shell_session_on_console()`, `kernel/src/shell_session.c`): the
  console's shell task, and a Lua script or `slm.shell_exec` that it runs in
  that task. A task with no session of its own is refused too, although
  `shell_session_current()` gives it the console session; that covers a task
  that a telnet session starts with `slm.task_create`. The cost: a Lua task
  started from the console cannot manage users either.
- **What it does not cover.** The restriction is on the three commands, not
  on the file. A telnet or SSH session still has the kernel shell's file
  commands and can read, replace or remove `/mnt/files/etc/passwd` with them.
  It can also write a script under `/mnt/files` that the operator later runs
  on the console with `lua-admin`, where the script has the console's
  standing; and a logged-in user who truncates the host key file or disables
  sshd in `sshd.conf` removes remote access from the next boot until someone
  reaches the serial console ([`security.md`](security.md)).
  That ends when network sessions lose the kernel shell (ADR 0019 stage 1,
  #1673: the user-mode `rshell` for network sessions); until then an image
  that relies on SSH runs without the telnet shell.

`adduser` and `passwd` refuse a name that the file cannot hold as a login:
an empty name, one that starts with `#`, and one that contains `:` or a
control character. They print `bad user name (...); nothing changed` and
write nothing. Before this (structural review 2, NET-7) both printed `ok` and
wrote a line that no login could match: the reader skips a line with an empty
name, takes a line that starts with `#` for a comment and ends the name at the
first `:`. Other accounts were not affected. `deluser` does not check the
name: for an empty name, one that starts with `#` and one with a `:` it
answers `user not found`, because the reader can never produce such a name.
A name with another control character (a tab, an escape) is different: a
file written before this change can hold such a line, the reader takes it as
a user, and `deluser` given the same bytes removes it. `passwd` refuses that
name, so its password cannot be changed; removing the line is the way out.

### Host key read at boot

At boot, `sshd_autostart()` starts sshd up to 3 times, 200 ms apart, when the
stored host key is there but the read fails (#1719, item 1). Such a failure
can pass: one card read error, or all four file handles of `/mnt/files` in
use at that moment. Before, one failed read left sshd down until someone ran
`sshd start` on the serial console.

| At autostart | Attempts | Result |
|---|---|---|
| The key loads | 1 | sshd starts |
| No key file | 1 | A new key is made and sshd starts (as before). The key is saved to `/mnt/files`; without that mount, or when the save fails, sshd uses the new key until the next boot, which makes another (`[SSHD] host key: ephemeral (no /mnt/files mount)` or `persist failed`) |
| The read fails once or twice, then works | 2 or 3 | sshd starts with the stored key; the console prints `[SSHD] autostart: host key read on attempt N` |
| The read fails 3 times | 3 | sshd stays down: `[SSHD] autostart: not started: the host key could not be read in 3 attempts (-7); the key file is unchanged, ...` |
| The key file is not 64 bytes (damaged) | 1 | sshd stays down, `sshd_start failed (-3)`; reading it again would give the same. The size alone decides this, and only when the size query worked: the bytes of such a file are not read |
| The key file is 64 bytes and the read returns an error or fewer bytes | up to 3 | A read failure, tried again as in the two "the read fails" rows: nothing says the file is damaged |
| The cached key is invalidated while `sshd_start()` reads the file (`sshd regenerate-host-key` in another session at that moment) | 1 | sshd stays down, `sshd_start failed (-3)`: the read worked, and someone asked for another key. Not a read failure, so not tried again |
| During a wait someone runs `sshd start`, `sshd stop` or `sshd regenerate-host-key` | 1 or 2 | Autostart gives way and makes no further attempt: `[SSHD] autostart: gave way after N attempt(s): ...`. sshd stays as that command left it (stopped, or listening on the port it named) |
| The network is down at the check before an attempt (`net stop`, a failed `net restart`; a `net restart` that brought it back changes nothing) | 0, 1 or 2 | No further attempt: `[SSHD] autostart: not started: the network went down while autostart waited ...`. No listener is made on a stack that is down |
| Jitter-only boot entropy (#1648) | 0 or 1 | Refused, never retried: waiting adds no seed. Autostart checks it before the first attempt; if the class drops while a new key is made, that attempt is the only one |

Only that one failure is retried, by its own codes: `HOST_KEY_E_LOAD` (the
read failed) became distinct from `HOST_KEY_E_DAMAGED` (wrong size) in
`host_key.c`, and `sshd_start()` returns `SSHD_E_HOSTKEY_READ` (-7) for the
first and `SSHD_E_NO_HOSTKEY` (-3) for the second. The key file is never
replaced on any of these paths. The waits run in the console's shell task
during `shell_init`, so a boot whose reads keep failing reaches the prompt
400 ms later; a boot whose key loads is not delayed. `sshd start` typed on the
console makes one attempt, and prints which of the two failures it met.

telnetd is listening before sshd's autostart runs, so a telnet session can
type `sshd start`, `sshd stop` or `sshd regenerate-host-key` during a wait.
Those commands run under the shell mutation lock, and each autostart attempt
(and its `net_init()`) takes the same lock, so an attempt and such a command
never run at once; the lock is released before each wait. The other side of
that: autostart waits for a `mutates` command that a telnet session is
running at that moment, and it waits without bound (the same blocking that
#741 describes between two sessions), so the 400 ms above is the retry's own
share, and the console prompt can come later than that by as long as that
command runs. Bounding the wait is #1915; the boot path was not changed
here. Once the boot-time telnet shell is opt-in (#1673) there is normally no
such holder at boot.

The retry is shown in QEMU only (`test_sshd_hostkey_retry.c`, with the
block device failing reads): no lab board has produced a failed read of its
host key at boot, so the board runs of #1518 show only the first row of the
table, a key that loads on the first attempt.

A later attempt does not undo what was typed during the wait before it.
`sshd_start()` and `sshd_stop()` each advance a counter
(`sshd_lifecycle_generation()`); before its second and third attempt, under
the lock, autostart compares the counter with its value after its own last
attempt and ends if it moved, so an `sshd stop` stays a stop and an
`sshd start <port>` stays on that port. Under the same lock, before every
attempt (the first too: the lock is free between autostart's `net_init()`
and its first attempt), it checks that the network is still initialised
(`net_is_initialized()`), and ends if not; a `net restart` that worked is
not a reason to stop.
`sshd regenerate-host-key` stops the listener through `sshd_stop()`, so
autostart gives way to it as well; `sshd start` then loads the new key.

The lock orders autostart and the shell commands that take it, and nothing
else. Two callers of `net_init()` are outside it and are tracked in
#1893: Lua's `slm.telnetd_start()` and `slm.telemetryd_start()` from the
non-admin `lua` command, and `iperf3d_autostart()` in an image built with
`NET_IPERF3D_AUTOSTART`. `net_init()` restarts the listeners that `net down`
stopped, sshd among them, so these can start sshd without the lock (that
start advances the counter, so a waiting autostart still gives way to it).
The production image has none of the test entry points of this path (the
replaced wait, the attempt hook and `sshd_autostart_test_start()`): they are
compiled in test kernels only (`ENABLE_BOOT_TESTS`). The
other items of #1719 (the `cp` temp-file cases and two smaller ones) are not
done.

### What does not work yet

- **A command on the `ssh` command line is ignored** (#1319):
  `ssh -p 2222 root@<ip> 'net status'` opens the interactive shell
  instead of running `net status`. Send commands on standard input instead
  (as `scripts/tests/jetson-uefi-net-smoke.sh` does):
  `printf 'net status\n' | ssh -T -p 2222 root@<ip>`. The session ends when
  standard input closes.
- **No `exit` or `logout` command**: `exit` prints `Unknown command: exit`.
  End a session with OpenSSH's `~.` escape (at the start of a line) or by
  closing the client. That also ends `top` and any Lua script it was running
  ([`lua.md`](lua.md)).
- **No public-key login, no `scp`/`sftp`, no port forwarding**: password
  login to the shell only.
- **Every reboot makes a new host key and forgets every user** on the Jetson
  (#1400), and on a Pi 5 whose boot log says `/mnt/files is a RAM disk`:
  `/mnt/files` is RAM-backed. After each reboot run
  `adduser` again on the console; OpenSSH will report "REMOTE HOST
  IDENTIFICATION HAS CHANGED". After checking the new fingerprint on the
  console, drop the old one with
  `ssh-keygen -R "[<board-ip>]:2222"`.
- **No rate limiting** of password guesses (scrypt at N=2^15 makes each
  guess expensive, not impossible), and no idle timeout on an open session.
  An idle session stays open as long as its client answers, however long
  nobody types; the client needs no setting for that. Only a session whose
  client is gone ends by itself: after 60 s without data from the client the
  server sends TCP keepalive probes, 75 s apart, which the operating system of
  a client that is still there answers. If the server
  missed the disconnect of a client, a probe is answered with a reset, which
  ends the session: about 1 to 3 minutes after the disconnect of a Linux
  client, which first tries for a while to send its remaining data. If the
  network is gone, the session ends when no probe has been answered, about 12
  minutes (735 s) after the last packet from the client. A client that is there
  but stops reading (Ctrl-S, or a suspended `ssh`) keeps its session too: the
  command that prints waits and goes on when the client reads again (#1814).
- **A paused session is closed after 60 s, but only while another command waits
  for it.** The commands marked † in [`shell.md`](shell.md#commands),
  `lua-admin` among them, hold a lock that the † commands of every other session
  wait for, `kill` and `sshd` included. The server closes a session when its
  command holds the lock and has output to print, the client has accepted none
  for 60 s, and another command waits for the lock. A command that starts to
  wait only after those 60 s ends the paused session at once. The console prints
  `[WARN] sshd: client took no output for over 60 s and blocks another command;
  closing the session`, the paused command ends, and the waiting one runs. The
  user of the paused client gets the output that was already sent and then the
  end of the connection. The same happens when the network is lost during such
  output: the session ends after about 60 s if a command waits, and otherwise
  after about 12 minutes, as above. A paused session for whose lock nobody waits
  stays open, and so does a paused command without the lock, such as `lua`, an
  idle session at the prompt, and a client that is slow but goes on accepting
  output. A paused `slm prompt` is the exception, as follows.
- **A paused `slm prompt` is stopped after 60 s, and its session closed.** Only
  one prompt runs at a time, on all sessions together: meanwhile `slm prompt`
  in another session is refused with `a prompt is already running`. When the
  client stops reading, the prompt goes on until the buffers on the way are
  full, and then waits for the client. After 60 s in which output waits and the
  client accepts none, the server stops the prompt as `slm stop` does and closes
  the session, whether or not another prompt was refused. The console prints
  `[WARN] sshd: client took no output for over 60 s and its slm prompt blocks
  all others; stopping the prompt and closing the session`. The model session
  stays usable, and the next prompt on it continues the conversation
  (`slm reset` for a fresh one). Time without output to send, such as a long
  prefill, does not count, and every byte that the client accepts starts the
  60 s again, so a client that reads, however slowly, keeps its prompt. The
  same applies to an answer in `slm stream`. During the 60 s, `slm stop` from
  another session takes effect only when the client reads again or the time is
  up.

### Turning SSH off, and boot configuration

- At run time: `sshd stop` (closes the listener and every SSH session).
- In the image: `make kernel ... NET_SSHD_AUTOSTART=OFF` keeps sshd built
  but not started at boot; leaving out `NET_SSHD=ON` builds no SSH at all.
- `/mnt/files/etc/sshd.conf` (`enabled=true|false`, `port=<n>`) overrides
  the autostart default at boot. On the Jetson a file written there is lost at
  the next reboot (#1400), so it cannot change what the next boot does; on the
  Pi 5 it stays (#1551).
- `NET_SSHD_DEMO_ALLOW_ALL=ON` (debugging only) makes sshd accept every
  login. Boot-time autostart prints `[SSHD] WARNING: user-auth is
  allow-all ...`; an sshd started by hand prints no warning. Never run it
  on a shared network.

### Trying it in QEMU

sshd starts in QEMU only on a seeded boot ([Jitter-only boots](#jitter-only-boots)):
a direct `-kernel` boot is seeded from QEMU's DTB `rng-seed` once the kernel
reads QEMU's DTB, and jitter-only, so refused, before that. `make run` forwards only port 2323, so SSH in QEMU needs a hand-run QEMU
with a forward for 2222 (the command is in
[`networking.md`](networking.md#port-forwarding)). Session from 2026-12-13
(main `a81f8838`, `make kernel NET_SSHD=ON`, host OpenSSH 9.6p1; this run
forwarded host `127.0.0.1:12222` to guest 2222, where the networking.md
command uses host port 2222):

```
slmos> net init
...
slmos> adduser root <password>
[WOLFHEAP] 48 MB wolfssl heap online at 0x60000000
adduser root: ok
slmos> sshd start
[SSHD] host key: generated + persisted to /mnt/files/etc/ssh/host_ed25519_key
[SSHD] listening on port 2222
sshd: listening on port 2222
```

```
$ ssh -p 12222 root@127.0.0.1
root@127.0.0.1's password:
SLM-OS Debug Shell (ssh)
Type 'help' for available commands.
slmos> whoami
ssh
slmos> exit
Unknown command: exit
Type 'help' for available commands.
```

After two sessions, `sshd status` read `sshd: running port=2222 accepted=2
kex_ok=2 kex_fail=0 active=0`, and `net restart` brought the listener back
(`[INFO] net: sshd listening again on port 2222`, #1415). A
`[WARN] TX descriptors stuck: no completion for 30026 ms (virtio-mmio)` line
appeared once during these sessions; it was seen only in this QEMU run.

## Code layout

| File | Responsibility |
|---|---|
| `kernel/include/rng.h` + `kernel/src/rng.c` | Crypto-quality RNG (per-arch TRNG + SHA-256-mixed jitter pool) feeding wolfssl HASHDRBG |
| `kernel/arch/{arm64,x86_64}/rng.c` | RNDR / RDRAND probe + read |
| `kernel/lib/wolfcrypt/`, `kernel/lib/wolfssh/` | Vendored wolfSSL 5.7.4 + wolfSSH 1.4.18 (with two SLM-OS-local patches documented in `kernel/lib/wolfssh/VENDOR.md`) |
| `kernel/lib/wolfcrypt/user_settings.h` | SLM-OS-side wolfssl/wolfssh config — algorithm gating, custom RNG, custom heap |
| `kernel/net/ssh/wolf_os.{c,h}` | SLM-OS-side glue: `XMALLOC/XFREE/XREALLOC`, RNG seed, WLOG callback, freestanding `strncasecmp/strtok_r` |
| `kernel/net/ssh/wolf_heap.{c,h}` | Dedicated 48 MB PMM-backed allocator behind XMALLOC — scrypt's 32 MB working buffer wouldn't fit in `lua_stubs.c`'s 1 MB pool |
| `kernel/net/ssh/host_key.{c,h}` | Ed25519 keypair gen / persist / fingerprint. PHC-style file layout under `/mnt/files/etc/ssh/`. Atomic `.tmp + rename` |
| `kernel/net/ssh/passwd.{c,h}` + `passwd_shell.c` | `/mnt/files/etc/passwd` (scrypt N=2^15 hashes, PHC line format). `adduser` / `passwd` / `deluser` / `whoami` shell verbs |
| `kernel/net/ssh/sshd.{c,h}` | Listener + per-connection accept loop + session task that drives `wolfSSH_accept` to the shell-channel bind |
| `kernel/net/ssh/shell_io_ssh.{c,h}` | `shell_io` vtable wrapping `wolfSSH_stream_read/send` — drops the post-KEX session into the existing REPL |
| `kernel/net/ssh/sshd_shell.c` | `sshd start/stop/status/fingerprint/regenerate-host-key` shell verbs |
| `kernel/net/ssh/sshd_autostart.{c,h}` | Boot-time entry that reads `/mnt/files/etc/sshd.conf` (`enabled=`, `port=`), brings the network up if needed and starts the daemon |

## Connection lifecycle

```
                 +-------------------+
TCP SYN on 2222  | net_pump (lwIP)   |
   --------->   |  on_accept         |   tcp_accept callback
                +---------+---------+
                          |
                          | conn_open_locked (g_conns[4])
                          | wolfSSH_new(g_ctx)
                          | task_create("sshd-N") → CPU 0, TASK_PRIORITY_IDLE
                          v
                +---------+---------+
RX bytes via    | on_tcp_recv       |  fills per-conn 8 KB ring
tcp_recv cb     |                   |  (single writer = net_pump)
                +---------+---------+
                          |
                          v
                +---------+---------+
                | sshd_session_task |  yield-loops on wolfSSH_accept
                |                   |    → KEX (curve25519-sha256)
                |                   |    → user-auth (scrypt-against-passwd)
                |                   |    → shell channel
                +---------+---------+
                          |
                  KEX OK + channel
                          |
                          v
                +---------+---------+
                | shell_session_alloc + shell_io_ssh_create     |
                | shell_session_bind(this_task, sess)           |
                | shell_run() — same REPL as UART + telnet     |
                +-----------+-----------------------------------+
                            |
                  EOF / client disconnect
                            |
                            v
                +---------+---------+
                | unbind + conn_release (io, session, WOLFSSH, slot) |
                | + task_exit                                        |
                +----------------------------------------------------+
```

Only the session's own task frees its WOLFSSH object and slot (`conn_release`).
The slot's state says who acts next:

| State | Meaning |
|---|---|
| `CONN_FREE` | May be given to a new connection |
| `CONN_OPEN` | A session runs |
| `CONN_ENDING` | `sshd stop` asked for the end and aborted the connection. The session's task finds it closed at its next read or write, and releases the slot (#1427) |
| `CONN_ORPHAN` | The task was killed. The slot went to the release task (`kernel/src/session_reap.c`), which aborts the connection and runs the same `conn_release` (#1802) |

A task killed by force inside a wolfSSH call leaves its object half changed, so
`wolfSSH_free` cannot walk it. Each block that a session allocates in wolfSSH
carries the slot's number in `wolf_heap.c`, and the release task wipes and
frees the session's blocks by that (`wolf_heap_free_owner`).

A session keeps the wolfSSH context it was made from. `sshd
regenerate-host-key` closes the listener and detaches the current context, and
the last session made from it frees it.

A connection must finish KEX and password auth within 60 s
(`SSHD_PREAUTH_TIMEOUT_S` in `sshd.c`; both run inside
`wolfSSH_accept`) or the session task drops it and frees its
`g_conns` slot. Without the deadline, `SSHD_MAX_SESSIONS` idle TCP
connects held every slot indefinitely (#1067). `sshd status` reports
these drops as `timeouts=` (they also count in `kex_fail`).

Concurrency knobs:

- `g_mod_lock` (module spinlock) — protects `g_conns[]` slot allocation, `g_active` / `g_kex_completed` / `g_kex_failed` / `g_last_kex_err` / `g_last_kex_cpu` counter mutates, and `conn_close_locked`. Idempotent on double-close.
- per-conn `c->lock` — protects the RX ring (`rx_head` / `rx_tail` / `rx[]` / `peer_closed`).
- lwIP core lock — `rx_pending`, the received bytes that do not fit the 8 KB ring yet. After a lost segment is sent again, lwIP delivers everything it held behind it as one chain, which can be larger than the ring (#1687). `on_tcp_recv` keeps the rest there, and `wolf_io_recv` refills the ring from it before each read. The receive window is given back only for bytes that reached the ring. While part of a chain waits, a further chain is refused and lwIP offers it again.
- shell-task pinning to CPU 0 — keeps UART output ordering consistent with the existing console.

## Bootstrap gate

```
                                             +---+
                       wolfSSH_accept ----→  | / |  passwd_any_users() ?
                                             +---+
                                              /   \
                                          no /     \ yes
                                            /       \
                                  USERAUTH_FAILURE   passwd_verify()
                                  (every attempt)        ↓
                                                    OK / WRONG / NOT_FOUND
```

The gate's truth table:

| `passwd_any_users()` | `passwd_verify` result | wolfSSH callback returns |
|---|---|---|
| false | (not called) | `USERAUTH_FAILURE` |
| true  | `PASSWD_OK`   | `USERAUTH_SUCCESS` |
| true  | anything else | `USERAUTH_FAILURE` |

A boot with `NET_SSHD_AUTOSTART=ON` and an empty `/mnt/files/etc/passwd`
exposes only a listening port that rejects every login. The gate keeps
sshd closed until a user exists. Who may create one is decided by the
commands: `adduser`, `passwd` and `deluser` run on the serial console only
(#1518, [User management on the console only](#user-management-on-the-console-only),
which also says what a network session can still do to the file).

## Jitter-only boots

sshd and host-key generation need a seeded RNG (#1648; the full policy,
the per-platform seed sources and the reasoning are in
[`security.md`](security.md#jitter-only-boots)). `rng_init` classes the
boot once: hardware TRNG, firmware seed (at least 32 credited bytes from
`/chosen/rng-seed`, `/chosen/kaslr-seed` and the UEFI stub's EFI_RNG seed;
an all-zero source counts 0), or jitter-only; a TRNG that later fails a
read lowers the class. On a jitter-only boot:

| Path | Result |
|---|---|
| Autostart | not started, before `net_init()`: `[RNG] refusing sshd autostart: ...` then `[SSHD] autostart: not started (jitter-only boot entropy)` |
| `sshd start` (and any `sshd_start()` caller) | `SSHD_E_ENTROPY` (the shell checks before `net_init()`): `[RNG] refusing sshd start: ...` then `sshd: refused: boot entropy is jitter-only ...` |
| No stored host key, or no `/mnt/files` | `HOST_KEY_E_ENTROPY`, nothing written: `[RNG] refusing host-key generation: ...` |
| `sshd regenerate-host-key` | `HOST_KEY_E_ENTROPY`, the old key stays |
| A stored host key | still loads (no random bytes needed; Ed25519 signing is deterministic), but sshd itself is refused |
| An sshd already running when a TRNG failure demotes the boot | open sessions continue; new connections are aborted at accept, logged once as `[SSHD] refusing new sessions: ...` |

The `[RNG]` line in full, on a QEMU direct boot with
`-machine virt,dtb-randomness=off`:

```
[RNG] refusing sshd autostart: boot entropy is jitter-only: DTB /chosen/rng-seed is missing or unusable (credited seed bytes: rng-seed 0, kaslr-seed 0, EFI_RNG 0 [efi_rng=n/a]; 32 needed) and there is no hardware TRNG; see docs/security.md "Jitter-only boots" (#1648)
```

The line names the source the platform should have supplied: `DTB
/chosen/rng-seed` on Pi 5 and QEMU, `UEFI EFI_RNG_PROTOCOL` on a Jetson.

There is no override. The operator fixes the boot, not sshd: firmware
that supplies a seed (Pi 5 `rng-seed`, Jetson EFI_RNG_PROTOCOL), QEMU with
DTB randomness on (its default) or a virtio-rng device for a UEFI boot,
then a reboot. `rng status` shows the class (`boot entropy:`). `make
test-sshd-jitter-only` checks the refusal end to end.

A host key generated on an earlier jitter-only boot (before #1648 nothing
refused it: a QEMU disk image from before the QEMU DTB seeding fix, a
Jetson from before EFI_RNG seeding, #1308) still loads. Replace it once on
a seeded boot with `sshd regenerate-host-key`; clients then see a new
host-key fingerprint.

## Build flags

| Flag | Default | What it does |
|---|---|---|
| `NET_SSHD` | `OFF` on every platform | Master switch. Builds wolfssl + wolfssh static libs, links the SSH glue into `slmos.elf`. Not supported on X86_64: the SSH sources are not compiled there, and CI's build matrix skips that cell. |
| `NET_SSHD_AUTOSTART` | `ON` on `RASPI5` / `JETSON_ORIN_NANO`, `OFF` elsewhere; no effect without `NET_SSHD=ON` | Calls `sshd_autostart()` from `shell_init` at boot. Reads `/mnt/files/etc/sshd.conf` for runtime override (`enabled=` / `port=`). |
| `NET_SSHD_DEMO_ALLOW_ALL` | `OFF` (was `ON` during the #199c → #199d window) | Replaces `sshd_userauth_passwd` with a stub that accepts every login. For debugging only. `sshd_autostart` prints a WARNING line when it starts sshd at boot; an sshd started by hand prints none. |

## Tests

| Test | Suite size | Scope |
|---|---|---|
| `kernel/tests/test_rng.c` | 19 cases | RNG init / source dispatch / jitter pool / injection / chi-squared self-test; boot entropy class (all-zero and short seeds jitter-only, the 32 B threshold, TRNG failure demotion), the refusal lines and the forced jitter-only class (#1648) |
| `kernel/tests/test_sshd.c` | 38 cases | Listener + ring buffer round-trip + a session counts as closed once its peer is gone, and a writer that waits for the send buffer, the channel window or a key exchange ends then, but keeps waiting for a live client; it gives up on a client that takes no output only while another command waits for the shell lock that it holds, or while it runs an SLM prompt, which then ends with everything released (#1695, #1814) + pre-auth deadline predicate via the test hooks in `sshd_test.h`; `sshd fingerprint`, `sshd status` and `adduser` output reaches the invoking session, not the UART (#1355); `adduser`, `passwd` and `deluser` are refused in a network session, in a session with sshd's own I/O and in a task without a session, change nothing there, and work on the console session (once with a pool session standing in for the console so that the replies can be read, once with the task bound to the live console session); the sshd-I/O case also passes with the shell mutation lock held by the test's task, as under `ktest`; both verbs refuse the three bad name forms and take a valid name (#1518, NET-7). The user-management tests work on a password file of their own (`/etc/passwd.ktest`, which only the fixture's task is given) and never open `/etc/passwd`; the session tests free only the connection slots they took themselves, skip by name while sshd runs or an SSH connection is open, and `sshd_stop()` leaves a slot a test took; while a fixture lives, `sshd start`, `sshd stop` and `sshd regenerate-host-key` from another task are refused with a `busy` line, and `sshd_invalidate_hostkey()` called by another task leaves the fixture's listener and key as they are; a run that was killed leaves a fixture the next run resets (each checked by its own test; [`testing.md`](testing.md#tests-on-a-live-system)) |
| `kernel/tests/test_host_key.c` | 9 cases | Generate / persist / load / fingerprint round-trip via the actual VFS mount; on a forced jitter-only boot no key is generated (`HOST_KEY_E_ENTROPY`), an existing one still loads and regenerate is refused, and a class demoted between generation and save persists nothing (#1648) |
| `kernel/tests/test_passwd.c` | 16 cases | scrypt round-trip + length-bound regressions + bootstrap-gate behaviour; `passwd_adduser` and `passwd_set` refuse a name that is empty, starts with `#` or has a `:` or a control character (one test per rule), and write nothing (NET-7). Every test works on the fixture's own file, `/etc/passwd.ktest`, and the first test checks that `/etc/passwd` is not the file in use |
| `kernel/tests/test_wolf_heap.c` | 11 cases | wolfssl heap alloc / free / realloc paths + magic-stamp violation + double-free regression |
| `kernel/tests/test_sshd_autostart.c` | 17 cases | `/mnt/files/etc/sshd.conf` parser internals (decimal / bool / line tokeniser) via `sshd_autostart_test.h`; `sshd_start` and an enabled autostart refused on a forced jitter-only boot (#1648) |
| `kernel/tests/test_sshd_hostkey_retry.c` | 27 cases | Autostart's start step with the block device under `/mnt/files` failing every read (#1719): the read works after one or two failed attempts and sshd starts with the stored key; three failures leave sshd down after 3 attempts and 2 waits of 200 ms; a missing key, a damaged key, a key invalidated while it is being read and both entropy refusals get one attempt and no wait; the key file is never replaced. A 64-byte key whose read comes back short is a read failure and is retried; a key of the wrong size is damaged without its bytes being read. Each attempt holds the shell mutation lock and each wait does not. `sshd_autostart()` itself, enabled by `sshd.conf`, listens with the stored key after two failed reads (two waits) and after none. An `sshd stop` typed during the first or the second wait stays a stop, an `sshd regenerate-host-key` during a wait is not followed by a start, an `sshd start` on another port during a wait keeps that port, a network taken down during a wait gets no listener, and after a `net restart` that works during a wait autostart goes on and listens (the wait hook runs the command, as a telnet session would). The fixture works on files of its own (`host_ed25519_key.ktest`, its `.pub` and `/etc/sshd.conf.ktest`, which only the fixture's tasks are given), never opens the stored key or `sshd.conf`, removes its files when a test ends and wipes every copy of a private key it held (checked by its own test); a setup refused because another task holds the fixture changes nothing (its own test); when the suite ends it shuts down a network stack only if the fixture initialised it (its own test), a failed `net_init()` is a skip only without a NIC driver or without carrier (its own test), and the fixture leaves alone an sshd that `net_init()` restores (a listener `net stop` had stopped), key included (its own test). Three tests (network down, network restart, restored listener) take the stack down and up again, which aborts every TCP connection: under `ktest` they run only on a stack the suite itself brought up (with the network already up they are skipped by name; run them from the serial console after `net stop`), and never while a telnet session is open. In the boot run, which has no operator, they run on the stack the earlier suites left up; the rule itself has a test of its own, since the boot run never takes the `ktest` branch. All tests are skipped by name with sshd running or an SSH session open, and, where the fixture has to bring the network up itself, without a NIC driver or without carrier. Runs after the network suites, since it starts sshd |

137 cases. All but `test_rng.c` (part of the normal ARM64 suite, which a `BOOT_TESTS_HW_SET=ON` kernel returns before; compiled but not run on x86-64) are built only with `NET_SSHD=ON`: run them with
`bash -lc 'make test NET_SSHD=ON'` (the Makefile forwards `NET_SSHD` to
CMake; the suite takes longer than the default one, since real scrypt is slow under
TCG, and has the same 600 s limit). CI's `qemu-test-NET_SSHD=ON` job runs them on every PR to main and
gates the merge ([`testing.md`](testing.md#ci)); the shell-command table
overflow that once failed two shell tests in this build was fixed in #1375.
`test_net_restart_each_service_accepts` and
`test_net_restart_then_sshd_stop_keeps_other_listeners` in `test_net.c`
check sshd's listener across `net restart` (#1415).
The four `test_sshd_rx_*` tests and `test_sshd_close_frees_pending_chain`,
also in `test_net.c`, lose a segment on a 127.0.0.1 connection to an sshd slot
and check that the stream arrives whole (#1687).
The eight `test_ssh_*` tests in `test_session_end.c` kill sessions, stop the
daemon and change the host key while a session is open, and check that the
session's task still has what it uses, that all of it is given back, and that
a client on 127.0.0.1 is disconnected (#1802, #1427).
The atomic-replace behaviour the passwd and host-key saves rely
on (`littlefs_rename` over an existing file, no remove first) is
pinned by `test_rename_replaces_existing_destination` in the default
suite. `test_fs_write_errors.c` fails each card write of a save in turn (#1579),
and each card read of `passwd`, the host-key load and `cp` (#1609); with
`NET_SSHD=ON` it also checks a power cut after each write of a `passwd`, a
kill while `passwd` has its new file open, and two changes at once. Those
tests make their hashes at N=2^10 (`passwd_test_log2_n`, test kernels only),
as one at N=2^15 takes about 10 s under TCG.

## Command output

The `sshd`, `adduser`, `passwd`, `deluser` and `whoami` verbs print with
`shell_printf` / `shell_puts`, so their output goes to the session that
ran them: the UART console, a telnet session or an SSH channel. Until
#1355 `sshd fingerprint`, `sshd status` and `adduser` wrote straight to
the UART, and a remote session saw nothing.

## Hardware validation

The May 2026 pass, on `jetson-nano-1` (booted by kexec from Linux, a path
removed in ADR 0018) and `pi-5-2`:

- `adduser root <pw>` → ok
- `sshd status` → listener up on 2222
- `ssh -p 2222 root@<board-ip>` from a workstation OpenSSH 9.x → KEX
  completes, password auth succeeds, the SLM-OS Debug Shell banner
  prints, `help` runs over the encrypted channel
- `sshd fingerprint` matches OpenSSH's host-key prompt on first
  connection (and the prompt no longer fires after pinning)
- The host key did not persist across `reboot`, because `/mnt/files` was
  RAM-backed on both boards. Pi 5 (#1551): files written to `/mnt/files` on
  pi-5-2 were gone after `reboot` and after a power cut (2026-12-16 UTC,
  [evidence](evidence/pi5-files-persistence-1551/README.md); that image had
  no sshd, so the key itself was not checked). Later Pi 5 builds keep
  `/mnt/files`, the key and the users included, on the SD card, unencrypted
  ([`filesystem.md`](filesystem.md#the-store-on-the-sd-card),
  [`security.md`](security.md#what-is-not-protected)); a board check of
  the key and the users is still to be done. This page used to say that the
  key persisted in the May pass, on the Pi 5 and on the Jetson's former kexec
  boot. No evidence for that was found:
  [the pass's own record](https://github.com/SLM-OS/SLM-Operating-System/pull/918#issuecomment-4527699883)
  reports the RAM disk on both boards and a different fingerprint after a
  reboot. Jetson (#1400): the host key is generated again on every boot and a
  client sees a new key after each reboot (2026-12-04, jetson-nano-2,
  NET_SSHD image at sha 6ccbc328: `SHA256:lv7BzQIM...` before `reboot`,
  `SHA256:haXLnZwW...` after).

## Out of scope (documented non-goals)

- Public-key authentication — password is the only auth method. A
  follow-up ticket can add the pubkey callback when a deployment
  with key-management infrastructure materialises.
- HSM / TPM-backed host keys — the seed lives on the littlefs mount.
- Rate limiting / per-IP backoff — surface is unprotected against a
  password-guessing client. scrypt at N=2^15 makes online guessing
  expensive but not infeasible; rate-limiting is a future hardening
  ticket.
- Per-session identity: `whoami` reports `ssh` for every network
  session rather than the authenticated user (#1401), and no command
  is restricted by who runs it (#923, #29).
- TLS — wolfSSL is vendored (it backs wolfSSH) but the TLS-side
  surface is gated off in `user_settings.h`.

## See also

- [`docs/security.md`](security.md) — threat model + crypto / entropy audit checklist
- [`docs/networking.md`](networking.md) — the other network services and their defaults
- [`docs/fact-sheets/networking.md`](fact-sheets/networking.md) — at-a-glance per-platform matrix
- [`kernel/lib/wolfssh/VENDOR.md`](../kernel/lib/wolfssh/VENDOR.md) — vendored versions + local patches

---

*Last updated: 27 December 2026*
