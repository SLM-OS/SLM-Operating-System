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

**SSH protects nothing while the telnet shell is running.** Anyone who can
reach port 2323 gets the same shell with no login, and from it can run
`adduser` or `passwd` to create or reset an SSH account (#1518). Pi 5 and
Jetson images start the telnet shell at boot; an image meant to rely on SSH
is built with `-DNET_TELNETD_AUTOSTART=OFF` (below).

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
`sshd start`. On a boot whose entropy is jitter-only (fewer than 32 usable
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
run one scrypt (a 32 MB working set): the check took 0.3 s on
jetson-nano-2 and 0.5 to 0.6 s on pi-5-2, and a whole login alone, key
exchange included, 0.6 to 0.7 s and 1.2 to 1.3 s (build `47e29a97d`,
2026-12-27, the `-47e29a97d-logins.txt` files of
`docs/evidence/sshd-logins-1838/`; the Jetson in the clock governor's
auto mode). KEX and the
password must finish within 60 s of the session starting (just after the
TCP connect), or sshd drops the connection; a password check does not
start after that moment, and a result that comes after it is not used.

Logins that arrive at the same moment all get in: their password checks
run one after the other (#1838), because two scrypt runs do not fit in the
48 MiB heap together. A login whose check got no turn within its 60 s, or
no memory, is not told that the password is wrong, whether its user name
exists or not. OpenSSH prints
`Received disconnect from <board-ip> port 2222:12:` (`:7:` for no
memory), and the login can be tried again; the console line starts with
`[SSHD] conn <n>: password not checked`. A login that a `kill` ended
is sent `:11:` and then has its connection reset. One that `sshd stop`
ended sees only its connection reset: the stop resets it first, so the
message cannot be sent. Every such message is one attempt, and the console says what
became of it (`disconnect message sent` or `not sent`); the reasons a
login can be ended for, with the counter and console line of each, are
in [How a session ends before login](#how-a-session-ends-before-login).
`adduser` and `passwd` take a
turn in the same queue and print `busy with other password checks;
nothing changed, try again` after 60 s without one. Details and the bound
on what a client that keeps guessing costs other logins:
[`security.md`](security.md#password-checks-run-one-at-a-time).

The console line
`[SSHD] host key: generated + persisted to /mnt/files/etc/ssh/host_ed25519_key`
does not mean the key survives a reboot: "persisted" means written to that
file system. On the Jetson that is in RAM, and the next reboot empties it; on
the Pi 5 it is on the SD card (#1551).

### Commands

| Command | Does |
|---|---|
| `adduser <name> <password>` | Add a user (writes `/mnt/files/etc/passwd`) |
| `passwd <name> <new-password>` | Set a user's password; the old one is not asked for. Open sessions are not ended |
| `deluser <name>` | Remove a user; refuses to remove the last one. Open sessions of that user are not ended (`sshd stop` ends all) |
| `whoami` | `console` on the serial console, `ssh` in any network session (telnet included, #1401) |
| `sshd start [port]` / `stop` / `status` | Control the daemon (default port 2222). `stop` also disconnects every open SSH session (it resets each connection) and prints `[SSHD] stopped; N session(s) disconnected, each ends when its current command does`. It does not wait for them: each session's task ends as soon as the command it runs returns, and `active=` counts it until then. A session that has not logged in ends at its next look: one that waits for its client or for its password check's turn looks after each 10 ms sleep, and then needs CPU 0 like any other task; one whose scrypt derivation is running finishes it first, up to one check's time (#1838). A `start` right after a `stop` never reuses a slot whose task still runs. `status` counts sessions (`active=`) but does not list them. To end one session, `kill` its task (`sshd-<N>` in `tasks`); `telnetd kick` covers telnet sessions only. `status` adds `timeouts= last_err= last_cpu=` once a key exchange has failed, `pw_not_checked=` once a login's password check could not be done (#1838), and `cancelled=` / `reaped=` once a login was ended before authentication by `stop` or a `kill`, or a session whose task was killed (before or after login) had to be released by the release task. A `start` on the same port soon after a `stop`: see [Start after a stop](#start-after-a-stop-1900) |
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
  `sshd regenerate-host-key` replaces the key on purpose.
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

The password is typed on the command line, so it shows in the session that
typed it and in any capture of that session. These commands run in any
session, including an unauthenticated telnet session (#1518); `help passwd`
says otherwise (#1520).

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
  guess expensive, not impossible; a client that keeps guessing delays
  another login's password check by at most 3 checks, #1838, but four
  such connections fill every session slot), and no idle timeout on an
  open session.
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

- At run time: `sshd stop` (closes the listener and every SSH session's
  connection; each session's task then ends and frees its own state).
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
| `kernel/net/ssh/wolf_heap.{c,h}` | Dedicated PMM-backed allocator behind XMALLOC with 48 MiB to hand out — scrypt's 32 MB working buffer wouldn't fit in `lua_stubs.c`'s 1 MB pool. It takes 64 MiB of RAM at the first request to it, on builds that have SSH (`NET_SSHD=ON`, ARM64): the page allocator rounds the 12 288 pages up to a power of two, and the last 16 MiB are not used. Its first 32 MB + 4 KB take only requests of 1 MB or more by the size asked for (before rounding), so that session allocations cannot break up the run scrypt needs; a large block shrunk below 1 MB moves to the other region, and when that region has no room the shrink fails (NULL, the block unchanged) so that no small block stays in the large region (#1838) |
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
these drops as `timeouts=` (they also count in `kex_fail`). The deadline
is looked at between the steps of the login, and one step cannot be cut
short: a scrypt derivation that began before the deadline runs to its end
(0.2 to 0.6 s on the boards), so a slot can be held for 60 s plus one
check.

### How a session ends before login

A session that has not logged in ends for one of four reasons, and one
function decides which (`conn_end_reason()` in `sshd.c`). The reasons are
looked for in this order, and each stays true once it is:

| Reason | Is true when |
|---|---|
| stop | `sshd stop` marked the session's slot `CONN_ENDING`; the stop has also reset its TCP connection (`conn_abort()`, #1918) |
| kill | a `kill` of the session's task is on record (the task is inside a kill-deferred section, so the kill is a request until the session has cleaned up) |
| transport | the TCP connection is gone: lwIP reported an error on it (a reset, a keepalive without an answer, the abort `net restart` does), or the client closed its side. Bytes received and not read yet do not change that: before login a client that has closed cannot be answered usefully, and a session that waits for its password check does not read |
| deadline | 60 s have passed since the session began |

The function is asked at every place where a session can notice
anything: at the top of every turn of the session task's loop (so after
every 10 ms sleep), again right after every `wolfSSH_accept` step and
before the step's result is used, in the receive hook before any byte is
handed to wolfSSH, at the top of the user-auth callback before a request
is refused or queued, and by the password queue at every look while the
check waits and once more with the turn taken (stop, kill and transport
there; the queue has the deadline itself). `wolfSSH_accept` handles one
client message after another without returning, which is why the receive
hook and the callback ask too.

What happens is decided by the reason alone (`sshd_session_end()`); the
phase only picks the end of the console line.

| Reason | Counter in `sshd status` | Disconnect message | How the connection ends | Console line |
|---|---|---|---|---|
| stop | `cancelled` | reason 11 tried; not sent, since the stop has reset the connection | reset by the stop | `[SSHD] conn <n>: ended before login: sshd stop, <phase>` |
| kill | `cancelled` | reason 11 tried; normally sent, the connection is open | reset by the session task after the message, as a kill of a logged-in session resets it | `... ended before login: its task was killed, <phase>` |
| transport | `kex_fail` | none tried | gone already | `... ended before login: the connection was lost or closed by the client, <phase>` |
| deadline | `kex_fail` and `timeouts` | reason 12 tried | closed | `... ended before login: no login before its deadline of 60000 ms, <phase>` |

A stop also loses the connection, so two reasons hold then; the order
above is what makes the stop the reason that is counted and printed.
After a kill request the session task resets the connection itself, once
the reason is decided.

The whole phase runs in one kill-deferred section
(`sshd_session_preauth()`), with the per-call section that every call into
wolfSSH has (#1918, `shell_io_ssh_wolf_begin()`) nested in it. With the
per-call sections alone, a kill between two calls would end the task where
it stands: no counter, no console line, nothing sent. A session task that
is stopped by force all the same (a kill that waited out its bound) is
released like a killed logged-in session, by the release task
([What a session holds](#what-a-session-holds)).

Every disconnect message is best effort: one attempt, no waiting, and the
connection is closed or reset right after it. A second console line says what
became of the attempt: `[SSHD] conn <n>: disconnect message sent, reason
<r>` (lwIP took the bytes; not proof that the client read them) or
`[SSHD] conn <n>: disconnect message (reason <r>) not sent: the
connection is closed already, or takes no data`.

The phases, with the text that ends the console line, and the test of
each reason in that phase (`kernel/tests/test_passwd.c`; "s/k/t/d" are
stop, kill, transport, deadline):

| Phase | `<phase>` in the console line | Tests |
|---|---|---|
| key exchange, or waiting for the first authentication request | `during key exchange or before an authentication request` | s/k/t/d: `test_session_ended_during_key_exchange_by_each_reason`; s/k/t found after a step that failed with a socket error: `test_reason_to_end_found_inside_an_accept_step` |
| an authentication request arrives when the session must end already | `as an authentication request arrived; it was not answered` | s/k/t/d, for a password and for requests that would have been refused without a check: `test_reason_to_end_found_inside_an_accept_step` |
| the password waits for its turn | `with a password waiting to be checked; no check ran` | s: `test_stop_during_queued_check`; k: `test_kill_of_queued_session_keeps_nothing`; t: `test_lost_client_gives_up_its_place_in_the_queue`, `test_lost_connection_with_unread_bytes_leaves_the_queue`; d: see "password not checked" below |
| the session's own scrypt derivation runs | `during its password check; the result was not used` | s/k/t: `test_session_ended_during_its_check_or_after_it`; d: see below |
| a request was refused (wrong password, unknown user, a request refused without a check) | `after an authentication request was refused, waiting for the next` | s/k/t/d: `test_session_ended_after_an_answer_by_each_reason`, `test_stop_while_waiting_for_the_client_is_a_stop` |
| the password was accepted and the client has not opened its session yet (channel open, shell request); a client that authenticates and opens nothing stays here until the deadline | `after its password was accepted, before the client opened its session` | s/k/t/d: `test_session_ended_during_its_check_or_after_it` |
| inside the step that ends the handshake | `as the login finished` | s/k/t: `test_session_ended_during_its_check_or_after_it`; d: `test_session_result_after_deadline_is_not_used` |

In the two password phases nothing is sent to the client as an answer: a
session that must end returns no "wrong password" and no "accepted",
whatever the derivation said. A derivation that has started is not
interrupted; one that has not started is given up at the queue's next
look, and no derivation runs for it.

Three endings are not in the table, because the session itself had no
reason to end:

- **Password not checked.** The password got no turn before the deadline,
  the derivation's result came after the deadline, or scrypt got no
  memory. Counter `pw_not_checked` (not `kex_fail`, not `timeouts`);
  disconnect reason 12 tried, or 7 for no memory; console line
  `[SSHD] conn <n>: password not checked (<why>), ending the connection
  with disconnect reason <r>; not a wrong password`, where `<why>` is `no
  turn for scrypt before the login deadline`, `no result from the check
  before the login deadline`, `no memory for scrypt` or, when all 16
  places in the queue were taken, `no place in the queue for password
  checks`
  (`test_session_deadline_ends_the_wait`,
  `test_session_result_after_deadline_is_not_used`,
  `test_session_without_memory_is_disconnected`).
- **A step failed by itself** (a protocol error, a client that speaks no
  SSH). Counter `kex_fail`; sshd sends nothing of its own; console line
  `[SSHD] conn <n>: wolfSSH_accept fatal err=<e> (<name>)`.
- **The task was killed before the session began.** Counter `cancelled`;
  nothing is sent, the connection is reset; console line `[SSHD] conn <n>:
  ended before login: its task was killed, before the session began`
  (`test_kill_claimed_before_the_session_begins`).

After login none of this applies: a logged-in session ends when its shell
does, when its client goes away, at `sshd stop` or at a `kill` of its
task, and the deadline no longer counts.

### What a session holds

Who releases what is the design of #1802 and #1918, described above: only
the session's own task frees its slot (`conn_release()`), and a task that
was killed, at whatever instant, is replaced by the release task
(`kernel/src/session_reap.c`), which runs the same `conn_release()`.
`conn_release()` first closes what the shell session holds (an upload
file, the Lua state), which can sleep and can be repeated, and then gives
everything else back in one interrupts-masked section (`g_mod_lock`)
together with the end of the watch on the task, so nothing is released
twice. What this change (#1838) adds to the slot is the password copy and
the login's state; the password queue keeps its own record.

| Held | Recorded in | Released by the task | Released if the task was killed |
|---|---|---|---|
| connection slot | `state` (not `CONN_FREE`) | `conn_release()` → `conn_close_locked()` | the release task: `conn_reap_release()` → `conn_release()` (#1918); counted as `reaped` |
| wolfSSH object, and the context it was made from | `ssh`, `ctx` | `conn_close_locked()` | the same; if the task died inside a wolfSSH call, the object's memory is freed by owner (`wolf_heap_free_owner()`, #1918), in both regions of the wolfssl heap |
| TCP connection | `pcb` | closed by `conn_close_locked()`; reset first after a stop or a kill request (`conn_abort()`) | reset by `conn_reap_release()` |
| received buffer that did not fit the ring yet | `rx_pending` | `conn_close_locked()` | `conn_abort()` |
| copy of the password being checked (#1838) | `pw_copy` (in the slot, not on the task's stack) | wiped by the user-auth callback when the check returns, and again by `conn_close_locked()` | wiped by `conn_close_locked()`, run by the release task |
| place in the password queue (#1838) | the queue's own entry, with the task's identity | given up when the wait ends | dropped by the queue when it finds the task gone (`kill_defer_task_gone`), before any caller is refused for a full queue |
| the turn itself (32 MB during a derivation) (#1838) | the queue's mutex | given back when the derivation returns | cannot happen: the holder of the turn cannot be killed |
| shell session and shell I/O object (after login) | `sess`, `io` | `conn_release()` | the release task's `conn_release()` (#1918); the Lua state is dropped by `shell_session_task_killed()` |

The release task is started by `session_reap_poll()`, which `net_poll()`
and the end of every `kill` call; `sshd stop` marks and resets a killed
session's slot too and leaves the release to that task. If the release
task is itself killed half way, a new one repeats the closing steps and
does the release. Not given back: what a killed task held outside sshd
(#1500).

Tests of #1918: `kernel/tests/test_session_end.c`. Tests of what this
change adds: `test_kill_of_queued_session_keeps_nothing` and
`test_slot_of_dead_session_task_is_given_back` (the password copy is
there while the check waits and is zero after the slot is released, also
when the task was stopped by force inside its wait and never ran again),
`test_release_survives_a_kill_at_each_boundary` (a task killed between
the closing steps and the release, in a session's own teardown and in the
release task), `test_dead_logged_in_sessions_give_everything_back`
(every slot held by a killed session, also with a stop when no listener
is up; then a login on every slot).

### Start after a stop (#1900)

Until #1918 `sshd stop` closed each connection, and lwIP kept a closed
connection in TIME_WAIT for about 2 minutes; the listener does not set
address reuse, so a `start` on the same port in that time usually failed
with `sshd: listen on port 2222 failed` (error -4). Measured on builds
from before the merge of #1918: on pi-5-2 (2026-12-27) 8 of 8 starts
within 120 s of a stop were refused (6 on a build of this change,
`7ec06d77f`, 2 on a `main` build, `02eaf7c81`) and 5 of 5 at about 125 s
worked (`docs/evidence/sshd-logins-1838/pi-5-2-7ec06d77f-stop-start-times.txt`);
on jetson-nano-2 6 of 6 starts within 62 s were refused and 3 of 3 at
about 125 s worked (`jetson-nano-2-7ec06d77f-stop-start-times.txt`
there). Since #1918 a stop resets the connections instead, which leaves
nothing in TIME_WAIT. On the merged code (build `47e29a97d`, 2026-12-27)
one `sshd start` was run 6 s after a stop under load on jetson-nano-2 and
one 5 s after on pi-5-2 (a logged-in session, a session in key exchange,
one with its password waiting and one in its check, all ended by the
stop; guessing clients had been connecting and leaving until the stop):
both listened at once, and 18 of 18 logins followed
(`boards-47e29a97d-stop-and-restart-times.txt` there). That is one start
per board, not a series. A session that the server itself closed shortly
before the stop was still closed, not reset, and can hold the port the
same way (#1900 stays open for that; the two runs had no such session,
their earlier sessions had been closed by the client first).

Concurrency knobs:

- `g_mod_lock` (module spinlock) — protects `g_conns[]` slot allocation and state, `g_active` / `g_kex_completed` / `g_kex_failed` / `g_last_kex_err` / `g_last_kex_cpu` / `g_auth_not_checked` counter mutates, and `conn_close_locked`. Idempotent on double-close.
- per-conn `c->lock` — protects the RX ring (`rx_head` / `rx_tail` / `rx[]` / `peer_closed` / `transport_lost`). `peer_closed` says that the receive stream is over (the client's FIN, or a lost connection); `transport_lost` that the TCP connection is gone for good, so nothing can be sent either. A logged-in session's shell reads what is left in the ring before it sees end of input; a session before login ends on either flag at once.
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
                                  USERAUTH_FAILURE   passwd_verify_until()
                                  (every attempt)        ↓
                                          OK / WRONG / NOT_FOUND / not checked
```

The diagram shows the gate alone. The whole user-auth callback
(`sshd_userauth_passwd()`), in the order it decides:

| Condition, first match wins | Password check | Callback returns | Client gets |
|---|---|---|---|
| the session must end already (stop, kill, connection gone, deadline) | not called | `USERAUTH_WOULD_BLOCK` | no answer; the session task ends the connection ([How a session ends before login](#how-a-session-ends-before-login)) |
| `passwd_any_users()` is false | not called | `USERAUTH_FAILURE` | failure |
| not a password request; user name empty or over 32 bytes; password empty or over 128 bytes | not called | `USERAUTH_FAILURE` | failure |
| check done, no reason to end since: `PASSWD_OK` | `passwd_verify_until()` | `USERAUTH_SUCCESS` | success |
| check done, no reason to end since: wrong password, unknown user | the same | `USERAUTH_FAILURE` | failure |
| check not done (`PASSWD_E_BUSY`, `PASSWD_E_NOMEM`), or done with its result after the deadline | the same | `USERAUTH_WOULD_BLOCK` | no answer; disconnect reason 12 or 7 tried ("password not checked") |
| a reason to end (stop, kill, connection gone) came up during the wait or the derivation | the same | `USERAUTH_WOULD_BLOCK` | no answer, whatever the result was; the session ends for that reason |

A boot with `NET_SSHD_AUTOSTART=ON` and an empty `/mnt/files/etc/passwd`
exposes only a listening port that rejects every login. The gate keeps
sshd closed until a user exists; it does not decide who may create one:
any shell session can run `adduser`, the unauthenticated telnet shell
included (#1518).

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
| `kernel/tests/test_sshd.c` | 26 cases | Listener + ring buffer round-trip + a session counts as closed once its peer is gone, and a writer that waits for the send buffer, the channel window or a key exchange ends then, but keeps waiting for a live client; it gives up on a client that takes no output only while another command waits for the shell lock that it holds, or while it runs an SLM prompt, which then ends with everything released (#1695, #1814) + pre-auth deadline predicate via the test hooks in `sshd_test.h`; `sshd fingerprint`, `sshd status` and `adduser` output reaches the invoking session, not the UART (#1355); a password that was not checked (no turn for scrypt, no memory, ended by `sshd stop` or a kill) maps to a disconnect with its own reason, not to the wrong-password answer (#1838; the session-level cases are in `test_passwd.c`) |
| `kernel/tests/test_host_key.c` | 9 cases | Generate / persist / load / fingerprint round-trip via the actual VFS mount; on a forced jitter-only boot no key is generated (`HOST_KEY_E_ENTROPY`), an existing one still loads and regenerate is refused, and a class demoted between generation and save persists nothing (#1648) |
| `kernel/tests/test_passwd.c` | 39 cases | scrypt round-trip + length-bound regressions + bootstrap-gate behaviour; one scrypt at a time (#1838): two checks at once at N=2^15 both succeed, one after the other; no turn within the wait is `PASSWD_E_BUSY` and no memory `PASSWD_E_NOMEM`, for a right and a wrong password; a right password beside three tasks that keep checking a wrong one waits for at most three checks; a waiter that was killed does not block the queue, and the task whose turn it is cannot be killed; a limit that has run out takes no turn, also one that runs out between the look and the turn; a queue full of dead tasks' places recovers and a live, slow waiter keeps its place. With the daemon's own session task and user-auth callback (`sshd_test_login_start`): right password, wrong password and unknown user; no memory and a passed deadline end in the same disconnect for a known and an unknown user; a result after the deadline is not used; `sshd stop` with a check queued keeps the session's wolfSSH object and slot until its task has ended; a killed session closes its connection and frees its slot, and the slot of a session task that is gone is given back; a waiter asked to end, or whose client is gone, derives nothing even with the turn already taken; each of scrypt's three heap requests refused in turn is `PASSWD_E_NOMEM` for a known and an unknown user; a queued session whose client is gone gives up its place; a stop while a session waits for its client's next message counts as a stop, not a failed handshake; the disconnect message is counted as tried and as sent; logged-in sessions whose tasks were killed give back their slots, shell sessions and shell I/O objects, with and without an `sshd stop`, and with a stop when no listener is up; each reason to end a session (stop, kill, lost or closed connection, deadline) in each phase of a login gives the counter, console line and disconnect attempt of the table in [How a session ends before login](#how-a-session-ends-before-login), also when the reason comes up inside an accept step (the receive hook and the user-auth callback then answer nothing) or during the session's own derivation; a connection lost with bytes unread (in the ring, or in the buffer behind it) gives up its place in the queue; the password copy of a session whose task was stopped by force is wiped when its slot is reclaimed; a task killed between the steps of a release leaves nothing held; a kill that claimed a session task before it ran ends the session with nothing taken; a stop with no listener up ends a session that outlived it. The session tests that depend on a password being checked are skipped in a `NET_SSHD_DEMO_ALLOW_ALL=ON` build |
| `kernel/tests/test_wolf_heap.c` | 16 cases | wolfssl heap alloc / free / realloc paths + magic-stamp violation + double-free regression; a 32 MB block still fits after small blocks came and went around an earlier one, a request under 1 MB is never placed in the large-block region, the boundary is the size asked for (1 MB - 1 and 1 MB - 15 are small), a large block shrunk below 1 MB leaves the region, and such a shrink fails with the block unchanged when the other region is full; `wolf_heap_free_owner()` frees an owner's blocks in both regions and no others (#1838) |
| `kernel/tests/test_sshd_autostart.c` | 17 cases | `/mnt/files/etc/sshd.conf` parser internals (decimal / bool / line tokeniser) via `sshd_autostart_test.h`; `sshd_start` and an enabled autostart refused on a forced jitter-only boot (#1648) |

126 cases. `make test-sshd-logins` (#1838, not part of `make test` or CI;
it needs `ssh` and `sshpass` on the host and about an hour) boots a
`NET_SSHD=ON` kernel in QEMU and logs in over SSH from the host with
`scripts/sshd-logins.py`: rounds of 2, 3 and 4 logins at the same moment,
which must all succeed within 60 s, then logins beside three clients that
keep sending a wrong password without a pause ([`testing.md`](testing.md#simultaneous-ssh-logins)). The
same script runs against a board.

The suites are built only with `NET_SSHD=ON`: run them with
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

*Last updated: 26 December 2026*
