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
  `sshd fingerprint`). On the Pi 5 it is on the SD card (#1551). On the
  Jetson, where `/mnt/files` is a RAM disk, the key and the users are read
  at boot from two files on the NVMe boot partition (#1400,
  [The host key and users on a Jetson](#the-host-key-and-users-on-a-jetson));
  without those files the key lasts one boot.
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
run one scrypt (a 32 MB working set); its time on the boards has not been
measured, so a pause of a moment is expected. KEX and the password must
finish within 60 s of the session starting (just after the TCP
connect), or sshd drops the connection.

The console line
`[SSHD] host key: generated + persisted to /mnt/files/etc/ssh/host_ed25519_key`
does not mean the key survives a reboot: "persisted" means written to that
file system. On the Pi 5 it is on the SD card (#1551); on a Pi 5 or QEMU boot
whose log says `/mnt/files is a RAM disk` the next reboot empties it. A
Jetson never prints that line: its lines are
`[SSHD] host key: from the boot partition (...)` or
`[SSHD] host key: generated, for THIS BOOT ONLY (...)`
([The host key and users on a Jetson](#the-host-key-and-users-on-a-jetson)).

### Commands

| Command | Does |
|---|---|
| `adduser <name> <password>` | Add a user (writes `/mnt/files/etc/passwd`; on a Jetson the list is in kernel memory and the change lasts until the next reboot, as for `passwd` and `deluser`: [below](#the-host-key-and-users-on-a-jetson)) |
| `passwd <name> <new-password>` | Set a user's password; the old one is not asked for. Open sessions are not ended |
| `deluser <name>` | Remove a user; refuses to remove the last one. Open sessions of that user are not ended (`sshd stop` ends all) |
| `whoami` | `console` on the serial console, `ssh` in any network session (telnet included, #1401) |
| `sshd start [port]` / `stop` / `status` | Control the daemon (default port 2222). `stop` also disconnects every open SSH session. It does not wait for them: each session's task ends as soon as the command it runs returns, and `active=` counts it until then. `status` counts sessions (`active=`) but does not list them. To end one session, `kill` its task (`sshd-<N>` in `tasks`); `telnetd kick` covers telnet sessions only. `status` adds `timeouts= last_err= last_cpu=` once a key exchange has failed |
| `sshd fingerprint` | The host key's SHA-256 fingerprint |
| `sshd regenerate-host-key` | Make and save a new host key (on a Jetson: a key for this boot only, nothing is saved). Also stops the listener (and so every SSH session); `sshd start` brings it back. Run it from the serial console. If the key cannot be saved the command fails and sshd keeps the old key; if only the last sync of the rename failed, the card may already hold the new key, so the fingerprint can change at the next boot. The command also returns an error when the new key was saved but its `.pub` file was not |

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

### The host key and users on a Jetson

A Jetson boots UEFI-direct and has no storage driver at run time (ADR 0002),
so `/mnt/files` is a RAM disk there. Since #1400 a `NET_SSHD=ON` image does
not keep the host key or the users on it. The EFI stub reads two files from
the boot partition before it leaves the firmware, the way it reads models:

```
\slmos\ssh\host_ed25519_key     112 bytes
\slmos\ssh\passwd               at most 2351 bytes (2303 bytes of user lines)
```

They are read from one volume only: the one the running image was loaded
from (the device handle of the firmware's loaded-image protocol, then that
device's file system). Files on any other volume are never read, whatever
they hold: the stub does not list volumes, rank them or fall through to
another one. That holds for each way the image is started, because each is
a file on the volume in question: the `SLMOS.efi` entries ("SLM-OS NVMe",
"SLM-OS Direct") and the session entry (`SESSION.efi`) load from the NVMe
ESP, so `\slmos\ssh` on the NVMe ESP is read; QEMU's UEFI test loads the
image from its boot disk and reads that disk's `\slmos\ssh`. (Models are
found differently, by a search over volumes; that reader is unchanged
here, and its handling of a failed search is #1911.)

"No file" therefore means: the boot volume opened, and the firmware said
`\slmos\ssh`, or the file in it, is not there (`[slmos] ssh: no \slmos\ssh
on the boot volume; no host key or user file (other volumes are not
read)`). When the firmware fails before that (the loaded-image protocol,
the boot device's file system or its root directory cannot be opened), the
stub prints the firmware's error and both files count as refused, not as
absent (`[slmos] ssh: ! <call> failed, error 0x...; cannot tell whether a
host key or user file is there: both refused`). Otherwise a firmware fault
would quietly give the board a new host key and an empty user list. A
`\slmos\ssh` that is there but cannot be opened refuses both files the
same way (`[slmos] ssh: ! cannot open \slmos\ssh, error 0x...; host key
and user file refused`), and so does a marker lookup (next paragraph) that
fails with anything but "not found". Past that point the two files are
handled one by one: a file that is there but cannot be opened, sized or
read is refused by itself, and the other file is still read and judged on
its own content. (An open that reports success without giving a file
handle counts as such an error, recorded as `EFI_DEVICE_ERROR`.) With a
refused key and a good user file, for example, the users are loaded and
sshd does not start.

Both files are also refused when `\slmos\ssh\installing` is there. It is
the marker `--ssh-state` writes before it changes the files and removes
when the change is complete, so a boot that finds it cannot know that the
key and the user file belong together: it reads neither (`[slmos] ssh: !
\slmos\ssh\installing is there: an install of the host key and user file
was not finished; neither is read, both refused`), sshd does not start,
and running `--ssh-state` or `--ssh-state-clear` again ends that state
([what an interrupted install leaves](deploy/jetson-uefi-direct.md#what-an-interrupted-install-leaves)).

**Making and installing them** is done on the host; SLM-OS never writes
them:

```bash
scripts/slmos-ssh-state.py keygen  ~/slmos-ssh/jetson-nano-2     # prints the fingerprint
scripts/slmos-ssh-state.py adduser ~/slmos-ssh/jetson-nano-2 root   # asks for the password twice
scripts/jetson-uefi-deploy.sh --ssh-state <board-ip> ~/slmos-ssh/jetson-nano-2
```

`slmos-ssh-state.py` also has `passwd`, `deluser`, `show` (fingerprint and
user names) and `check` (would the boot accept these files). The directory
holds a private key and password hashes: the tool makes it mode 0700 and the
files 0600, refuses to write into an existing directory that other users
can read or enter (`chmod 700` it first), and it stays out of git.
`--ssh-state` runs from the board's SD
Linux like every other write to the NVMe ESP. It first copies both files
into a private directory on the host and works from that snapshot only:
what was checked is what is uploaded, even if the directory changes while
the script waits for the board. Before the ESP is mounted for writing, the
sha256 of every staged file on the board is compared with the snapshot's;
a difference stops the run with `STAGING_MISMATCH` (exit 8) and nothing on
the ESP has changed. The two files are then installed as a pair: each is
written under a temporary name (`<name>.new`), flushed and read back from
a fresh read-only mount; the marker `installing` is written and flushed;
the temporary files are renamed over the files in use; the marker is
removed. Where the marker is left and where it is not:

- a run that fails before the marker step leaves the files in use as they
  were, writes no marker, and removes its temporary files (exit 1; a
  failure of the check before the first write is exit 10);
- a run that fails in the marker step, before any file in use has
  changed, removes the marker it wrote and its temporary files, and
  ends with exit 1 once a fresh mount shows them gone. The marker stays
  (`PARTIAL_INSTALL`, exit 9) when that removal or its flush fails, and
  when the marker was already there from an earlier install: a run never
  removes a marker it did not write before it has finished the install;
- a run that fails or is cut off after the first rename leaves the marker,
  and nothing is tidied (`PARTIAL_INSTALL`, exit 9). The files in use are
  read back from a fresh mount and compared with the checked files before
  the marker is removed, so a wrong file found there keeps the marker;
- a run that fails while it removes the marker may leave it or not
  (exit 9); without it the new pair is complete and the boot uses it.

While the marker is there the next boot refuses both files instead of
using one old and one new one. The table of every case is in
[the deploy guide](deploy/jetson-uefi-direct.md#what-an-interrupted-install-leaves).
A name on the ESP counts as absent only when a listing of its directory
succeeded and lacks the name; a lookup that fails stops the run with an
error and is never read as "not there". Before the marker is written the
script prints the fingerprint of the host key on the board and of the one
it installs (`esp: host key on the board now: ...`, `esp: host key after
this run: ...`) and says whether the key changes. Nothing ties a state
directory to a board: installing another board's directory is not
refused, and those two lines are where the operator sees it.

**One operator per board, one run at a time.** Nothing locks the ESP or
the host directory. Two `--ssh-state` or `--ssh-state-clear` runs on one
board at the same moment can leave the host key of one directory beside
the user file of the other with no marker, and of two `adduser`, `passwd`
or `deluser` runs of `slmos-ssh-state.py` on one directory at the same
moment one change is lost. In the lab the labctl claim on the board keeps
a second operator away; a transaction lock on the board and a file lock
on the host are tracked in #1924.
`--put` and `--rm` refuse a path in `slmos/ssh`. The script
deletes its staged copies from the board's `/dev/shm`
([`security.md`](security.md#ssh-host-key-and-user-file-on-the-jetson) says
when a copy can be left there and how the script reports it). The host check
is the boot's: the header, the SHA-256, the user lines, and that the public
key is the one the seed gives (the tool computes Ed25519 itself). Each of
the two names in the directory must be a readable regular file or not be
there at all: a directory, a dangling link or an unreadable file under
either name stops the script before the board is contacted (exit 2), so a
mistyped or damaged local path never removes a file from the board. A file
the directory does
not have is removed from the ESP. `--ssh-state-clear` removes both, with
any temporary file and the marker; since only the boot volume is read, the
next boot then has no key file and no user file, whatever another volume
holds.
`jetson-uefi-deploy.sh --check` lists what is there: size, a sha256 prefix,
the key's public fingerprint and the user names, never the contents. A
tree that is not "`slmos/ssh` is a directory" (a regular file or a link
named `slmos` or `slmos/ssh`) is reported as `MALFORMED` with an
`SSH_STATE_BAD_ESP` warning, never as "no SSH state", and a lookup that
fails ends `--check` with exit 1. It
derives the fingerprint and the names only from a file that passed the
boot's own envelope checks under the name it has, and names only from a
user file in which every line is a user line (it checks the shape of each
line, not the cost values or repeated names, and says so on the line; the
boot and `slmos-ssh-state.py check` check those); anything else is listed with
its size, its sha256 prefix and the reason (a key file saved under the name
`passwd`, for example, is reported as a file of the other kind, and none of
its bytes is printed). A user file with no user line (comments or blank
lines only) is a valid file: `--check` lists it with exit 0 and the note
`no users (comments or blank lines only): the boot takes it, and every
SSH login is refused`.

**What each boot prints.** The stub's lines start with `[slmos] ssh`, and
`sshd` reports before it starts, whether or not it starts:

| Boot partition | Boot log | Result |
|---|---|---|
| Good key file | `[SSHD] host key: from the boot partition (\slmos\ssh\host_ed25519_key), SHA256:...` | The same fingerprint at every boot |
| No key file | `[SSHD] host key: none on the boot partition (...). A key made on this board lasts until the next reboot, so the fingerprint changes at every boot; ...` then `[SSHD] host key: generated, for THIS BOOT ONLY (...), SHA256:...` | A new key each boot, said each boot |
| Key file refused | `[SSHD] host key: \slmos\ssh\host_ed25519_key on the boot partition REFUSED: <reason>. Not replaced and not used: sshd does not start until the file is repaired or removed ...` | sshd does not start. No key is made until `sshd regenerate-host-key` is typed on the console, and that key is for this boot only |
| Good user file | `[SSHD] users: <n> from the boot partition (\slmos\ssh\passwd). adduser, passwd and deluser change them until the next reboot only` | Those users can log in |
| No user file | `[SSHD] users: none on the boot partition (...): every SSH login is refused until ...` | No logins until an `adduser` on the console |
| User file refused | `[SSHD] users: \slmos\ssh\passwd on the boot partition REFUSED: <reason>. Not replaced and not used: no user can log in, and adduser, passwd and deluser are refused, until the file is repaired or removed ...` | No logins. `adduser`, `passwd` and `deluser` return an error and change nothing |

**What is refused.** Each file is a 48-byte header (magic `SLMSSH1`, the
kind, the payload length, a SHA-256 over the header's first 16 bytes and
the payload) followed by the payload: the 32-byte seed and 32-byte public
key, or the user lines in the `/mnt/files/etc/passwd` format. The stub
reads at most one byte more than the bound, so a larger file is refused
without being read in full. The kernel then refuses a file that is shorter
than its header, has another magic or the other kind, whose length field
and size disagree, whose payload length is not allowed (the key is exactly
64 bytes; the user file 1 to 2303), or whose SHA-256 does not match. A file
that passes is still refused when its content is wrong: a public key that
is not the one the seed gives, or a user file with any line that is not a
usable entry (wrong format, a scrypt cost above N=2^15, `r` other than 8 or
`p` other than 1, a name that is there twice, a name outside the name
rule below, a NUL byte, more than 32 users). A user name is 1 to 32 bytes
with no `:`, no control byte (below 0x20, or 0x7F) and no `#` as its first
byte; bytes from 0x80 up are allowed and not interpreted, and the length
counts bytes, so a name in UTF-8 may hold fewer than 32 characters. The
kernel (`boot_pw_name_ok()`) and `slmos-ssh-state.py` (`name_ok()`) use
this one rule, and the kernel test and the host tool's test run the same
list of names. The shell's `adduser` and `passwd` apply the same rule to
the name typed, on every platform (`bad argument ...`, nothing written):
a name such as `a:b` or `#x` would otherwise be written as a line the
store cannot read back. The console-only-users change (PR #1886) brings
a name check and an error code of its own; the two are folded into one
when the second of the two PRs merges. `slmos-ssh-state.py adduser` itself makes only names of letters,
digits, `.`, `_` and `-`, and prints a byte outside ASCII as `\xNN`. The cost part of a line has one spelling, `N=<n>,r=<n>,p=<n>`:
those three fields in that order, each number in its one decimal spelling
(one to three digits, no leading zero), with nothing else between or
around them, so `N=15r=8p=1`, `N=015` or `r=08`, a number that only fits
after wrapping (`N=4294967311`), a field given twice or an unknown field
are all refused, by the kernel and by `slmos-ssh-state.py` alike. Of the
lines in that spelling, the accepted values are `N` from 1 to 15 (the
tools write 15; a lower value is a weaker hash and exists for the tests),
`r=8` and `p=1`; `slmos-ssh-state.py check` and `show` flag every user
below 15 (`WARNING: WEAK_HASH`), and `adduser` and `passwd` print a
warning when one of the tool's two test variables
(`SLMOS_SSH_STATE_TEST_LOG2N`, `SLMOS_SSH_STATE_TEST_SALT`) takes effect.
No line of a refused user file is used.

The one spelling is the boot partition's rule. The LittleFS store
(`/mnt/files/etc/passwd`, Pi 5 and QEMU) keeps reading the older spelling
too: a line with `N=015` written by an earlier build still logs its user
in, and the next change to the store writes every line back in the one
spelling. A line there that cannot be read at all (a `[passwd] WARN` at
load names it) is skipped for logins, and while one is present `adduser`,
`passwd` and `deluser` are refused and change nothing (`[passwd]
/mnt/files/etc/passwd has <n> line(s) that cannot be read ...: nothing
changed`, then `the user store has a line that cannot be read ...; nothing
changed. Repair or remove that line first`): a rewrite would otherwise drop that line, and with it an
account, without anyone having asked.

A boot-partition file is refused too when the firmware could not say whether it exists, or when
the install marker is there (both above). The reasons are the strings of `boot_ssh_verdict_str()`
(`kernel/src/boot_ssh.c`). The SHA-256 finds damage; it is not a signature,
and anyone who can write the file can write a matching one
([`security.md`](security.md#ssh-host-key-and-user-file-on-the-jetson)).

**Changes made on the board last until the next reboot.** `adduser`,
`passwd` and `deluser` change the list in kernel memory and print
`note: this change lasts until the next reboot. ...`;
`sshd regenerate-host-key` prints `note: this key lasts until the next
reboot. ...`, and `sshd fingerprint` says which kind of key is in use
(`host key: from the boot partition (the same at every boot)` or
`host key: made on this boot, lasts until the next reboot`). The next boot
reads the boot partition again. To keep a change, make it in the host
directory and run `--ssh-state`.

**Where the bytes are.** The stub's copy is in a fixed record inside the
kernel image (`slmos_boot_ssh`, `.data`); `host_key.c` and `passwd.c` copy
each payload out once and zero the record, whether the file was accepted or
refused. That happens when sshd's boot hook runs (`sshd_autostart()`, at
shell start on every boot of a `NET_SSHD` image, whether or not sshd is
set to start). Neither file appears under `/mnt/files`, `/boot`, `/sys` or any
other path: `ls` and `cat` cannot reach them, from the console or from a
network session. After a relocation the image UEFI loaded has a second
record; the stub (its own copy) or `boot.S` (the caches-off fallback copy)
zeroes its file bytes, and the boot log's `ssh: the loaded image's host key
and user file bytes at 0x... are zero` line is `kernel_main` reading them
back. Taking the key, checking it, publishing it and
`sshd regenerate-host-key` run under one lock, so two tasks cannot each
take a different view of the boot's key.

**A shell session can still read the key and the hashes.** The kernel
shell's memory commands (`peek` and the like) read kernel memory, from the
console and from any network session, the unauthenticated telnet shell
included. Keeping the files out of every path does not change that; it is
the same on a Pi 5, and it ends when the shell leaves the kernel (ADR 0019
stage 1 part (d), tracked in #1673;
[`security.md`](security.md#ssh-host-key-and-user-file-on-the-jetson)).

On the Pi 5, QEMU without UEFI and x86-64 the key and the users stay files
under `/mnt/files/etc`, as described above. Two things changed there with
#1400: `adduser`, `passwd` and `deluser` are refused while the user file
holds a line that cannot be read (it used to be dropped at the next
change), and `adduser` and `passwd` refuse a name the file could not hold
(below).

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
- **Every reboot makes a new host key and forgets every user** on a Pi 5
  whose boot log says `/mnt/files is a RAM disk`, and on a Jetson whose boot
  partition has no `\slmos\ssh` files (the boot log says so at every boot:
  `[SSHD] host key: none on the boot partition`). After each such reboot run
  `adduser` again on the console; OpenSSH will report "REMOTE HOST
  IDENTIFICATION HAS CHANGED". After checking the new fingerprint on the
  console, drop the old one with
  `ssh-keygen -R "[<board-ip>]:2222"`. On a Jetson the lasting fix is to
  install the two files
  ([The host key and users on a Jetson](#the-host-key-and-users-on-a-jetson)).
- **On a Jetson, a change made on the board lasts until the next reboot**
  (#1400): `adduser`, `passwd`, `deluser` and `sshd regenerate-host-key`
  change kernel memory only, and say so when they run. SLM-OS has no driver
  that can write the boot partition (ADR 0002).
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
| `kernel/include/boot_ssh.h`, `kernel/src/boot_ssh.c` | The record the EFI stub fills with the boot partition's host key and user file (#1400): envelope check, take-once hand-over, wipe. On a UEFI-direct boot `host_key.c` and `passwd.c` use it in place of `/mnt/files/etc` |
| `kernel/arch/arm64/efi_ssh.c` | The stub's read of `\slmos\ssh\host_ed25519_key` and `\slmos\ssh\passwd` (bounded, no allocation), called from `efi_stub_entry` in `NET_SSHD` images |
| `scripts/slmos-ssh-state.py` | Host tool that makes and checks the two files |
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
| `kernel/tests/test_sshd.c` | 25 cases | Listener + ring buffer round-trip + a session counts as closed once its peer is gone, and a writer that waits for the send buffer, the channel window or a key exchange ends then, but keeps waiting for a live client; it gives up on a client that takes no output only while another command waits for the shell lock that it holds, or while it runs an SLM prompt, which then ends with everything released (#1695, #1814) + pre-auth deadline predicate via the test hooks in `sshd_test.h`; `sshd fingerprint`, `sshd status` and `adduser` output reaches the invoking session, not the UART (#1355) |
| `kernel/tests/test_host_key.c` | 9 cases | Generate / persist / load / fingerprint round-trip via the actual VFS mount; on a forced jitter-only boot no key is generated (`HOST_KEY_E_ENTROPY`), an existing one still loads and regenerate is refused, and a class demoted between generation and save persists nothing (#1648) |
| `kernel/tests/test_passwd.c` | 10 cases | scrypt round-trip + length-bound regressions + bootstrap-gate behaviour |
| `kernel/tests/test_boot_ssh.c` | 46 cases (30 without `NET_SSHD`) | Host key and user file from the boot partition (#1400): envelope bounds and the wipe of its hash context, the take-once record, the latched "this boot has a record" flag, the EFI stub against a fake firmware (only the boot volume is read, a second volume with valid files is never touched, no volume search, each failing firmware call undetermined or refused, the install marker refuses both files), and the two stores with a record (used, missing, damaged, bad content, the user-name rule, stack copies wiped on every path, run-time changes in memory only). Built in every non-Pi-5 ARM64 kernel; counted apart from the 91 below ([`testing.md`](testing.md)) |
| `kernel/tests/test_wolf_heap.c` | 11 cases | wolfssl heap alloc / free / realloc paths + magic-stamp violation + double-free regression |
| `kernel/tests/test_sshd_autostart.c` | 17 cases | `/mnt/files/etc/sshd.conf` parser internals (decimal / bool / line tokeniser) via `sshd_autostart_test.h`; `sshd_start` and an enabled autostart refused on a forced jitter-only boot (#1648) |

91 cases. They are built only with `NET_SSHD=ON`: run them with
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
kill while `passwd` has its new file open (the killed change wipes as many
stack areas as a whole one and leaves no byte unwiped), two changes at
once, and a store with a line that cannot be read (`adduser`, `passwd` and
`deluser` refused, the file byte for byte as it was; a line in the older
`N=015` spelling still read and rewritten in the one spelling). Those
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
  [`security.md`](security.md#what-is-not-protected)); checked on pi-5-1
  on 2026-12-27 UTC (`NET_SSHD=ON` image at sha 3ffa10bbc, a fresh store; the
  Pi 5 image contains the `host_key.c` and `passwd.c` this change touched):
  the first boot generated the key, a user was added, and after `shutdown`
  and a power-off the second boot printed `host key: loaded from
  /mnt/files/etc/ssh/host_ed25519_key`, a client saw the same fingerprint,
  the user logged in and a wrong password was refused
  ([evidence](evidence/1400-ssh-persist/README.md)). This page used to say that the
  key persisted in the May pass, on the Pi 5 and on the Jetson's former kexec
  boot. No evidence for that was found:
  [the pass's own record](https://github.com/SLM-OS/SLM-Operating-System/pull/918#issuecomment-4527699883)
  reports the RAM disk on both boards and a different fingerprint after a
  reboot. Jetson (#1400): the host key is generated again on every boot and a
  client sees a new key after each reboot (2026-12-04, jetson-nano-2,
  NET_SSHD image at sha 6ccbc328: `SHA256:lv7BzQIM...` before `reboot`,
  `SHA256:haXLnZwW...` after). Since #1400 the key and the user file can be
  installed on the Jetson's boot partition
  ([The host key and users on a Jetson](#the-host-key-and-users-on-a-jetson));
  without them a boot still makes a key for that boot only and says so:
  on jetson-nano-2 (2026-12-26, `NET_SSHD=ON` image at sha 3ffa10bbc) 10 of
  10 cold boots printed `host key: from the boot partition`, a client saw
  the same fingerprint on each and the installed user logged in with its
  password on each; a key file with one bit changed was refused at the next
  boot, not replaced, and sshd did not start (2026-12-27 UTC, same image).
  Those runs used an earlier version of the reader. The run with the code
  as merged (files read from the boot volume only, installs behind a
  marker) is on jetson-nano-1, 2026-12-27 12:27 to 13:20 UTC, `NET_SSHD=ON`
  image at sha d00d250e3, which has `origin/main` up to #1901 (#1909,
  #1898, #1890 and #1901 came in with the last merge; #1897, merged into
  `main` while the run was being prepared, is not in it): 10 of 10 cold
  boots with the same key, the same user logging in and a wrong password
  refused; an install stopped after its first rename was refused as a
  pair at the next boot and finished by running the install again; a
  damaged key was refused and found unchanged on the ESP afterwards; a
  comment-only user file gave the installed key and no users; after
  `--ssh-state-clear` the boot made a key for that boot only. On pi-5-1
  the same image generated a key, loaded it at the next boot and logged
  the user in
  ([evidence](evidence/1400-ssh-persist/README.md)).

## Out of scope (documented non-goals)

- Public-key authentication — password is the only auth method. A
  follow-up ticket can add the pubkey callback when a deployment
  with key-management infrastructure materialises.
- HSM / TPM-backed host keys — the seed lives on the littlefs mount (Pi 5)
  or in a file on the boot partition (Jetson), unencrypted in both places
  (at rest on the Jetson: #1817).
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

*Last updated: 14 December 2026*
