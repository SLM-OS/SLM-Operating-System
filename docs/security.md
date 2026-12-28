# Security

The security posture of SLM-OS: what is not protected, what is, and the
primitives the kernel relies on. The network services and their defaults
are in [`networking.md`](networking.md#services-and-their-defaults); SSH use
is in [`ssh.md`](ssh.md).

---

## What is not protected

SLM-OS is a research kernel. It is not hardened, and it should run only on
a network where every host is trusted. [ADR 0019](adr/0019-user-mode-isolation.md)
(accepted 2026-12-23) sets a threat model and a staged move to user-mode processes;
no stage of it has shipped.

- **No isolation (#29).** Every shell, local or remote, runs in the kernel
  with full privileges, and there are no users with different rights
  (#923). Every shell command is available to every session, including
  `poke` (write any physical address outside the kernel's code and
  constants), `reboot`, `rm`, file upload and `lua-admin`, whose Lua state has the admin bindings (`slm.task_create`,
  `slm.shell_exec` and the rest). Checked in QEMU on 2026-12-13: over telnet,
  `lua-admin -e "print(slm.task_create ~= nil, slm.shell_exec ~= nil)"`
  printed `true true`. Only `lua` and `admin` use the safe binding set
  ([`lua.md`](lua.md)).
- **User pointers are read directly.** A syscall handler checks a pointer
  with `validate_user_ptr()` (`kernel/src/syscall.c`), which rejects only
  NULL, zero length and wrap-around, and then uses it from kernel code. A
  kernel address passes. There is no `copy_from_user`, and the CPU feature that would
  catch a stray access (PAN) is off (#29;
  [`component-isolation.md`](component-isolation.md)).
- **The telnet shell is unauthenticated and starts at boot on the Pi 5 and
  the Jetson.** `NET_TELNETD_AUTOSTART` defaults to ON there: port 2323 on
  every interface gives anyone who can reach it the full shell, with no
  password and no encryption (the boot line says `unauthenticated — trusted
  networks only`). That includes `shutdown`: a network peer can power the
  board off, and it stays off until its power is cut and restored (#29,
  #923). The telnet shell is off on QEMU and x86-64 builds. To turn it off: at
  run time `telnetd sessions`, `telnetd kick <id>` for each, then
  `telnetd stop` (stop closes only the listener; open sessions continue,
  and after it `telnetd sessions` no longer lists them). A `net restart`
  or `net init` restarts a telnetd that was stopped while the network was
  down. In the image:
  `make kernel ... EXTRA_KERNEL_CMAKE_ARGS=-DNET_TELNETD_AUTOSTART=OFF`.
  Every listener binds all interfaces; there is no per-interface or
  per-peer restriction.
- **SSH is not in a default build.** `NET_SSHD=ON` adds it on ARM64 only.
  While the telnet shell runs, SSH protects nothing: a telnet session can
  run `adduser` or `passwd` and create or reset an SSH account (#1518),
  and `cat` any file, `/mnt/files/etc/passwd` (the scrypt hashes) and the
  host-key seed under `/mnt/files/etc/ssh/` included. After a telnet shell
  was reachable by anyone untrusted, run `sshd regenerate-host-key` (it
  stops the listener; `sshd start` brings it back) and change every
  password. If the new key cannot be saved, the command fails and the listener
  stays up with the old key. That is the Pi 5 (#1551; see
  [Host-key persistence](#host-key-persistence)). On the Jetson the key and
  the hashes are not files, so `cat` does not reach them, but they are in
  kernel memory, which `peek` reads, and `adduser` and `passwd` work there
  too. A change made on a Jetson lasts until the next reboot, which reads the
  boot partition's files again: after such an exposure the key and the
  passwords are replaced in those files, from the host
  ([SSH host key and user file on the Jetson](#ssh-host-key-and-user-file-on-the-jetson)).
- **A debugging build accepts every SSH login.** `NET_SSHD_DEMO_ALLOW_ALL=ON`
  turns password checking off. The only sign is the line
  `[SSHD] WARNING: user-auth is allow-all ...`, which `sshd_autostart`
  prints when it starts sshd at boot; an image whose sshd is started by
  hand (`NET_SSHD_AUTOSTART=OFF`) prints nothing and still accepts every login.
- **No session limits beyond the pool.** Telnet and SSH sessions have no
  idle timeout; `passwd` and `deluser` do not end a user's open sessions
  (`sshd stop` ends every SSH session).
- **Other services are unauthenticated when started:** the telemetry feed
  (TCP 2325, read-only system telemetry), the iperf3 server (5201), the bulk
  listener (5002, accepts up to the configured size into memory). None
  starts at boot by default.
- **The HTTP client has no TLS.** `http get` speaks plain `http://`; the
  optional SHA-256 argument is the only protection against a modified
  download.
- **On a Jetson the SSH host key and the password hashes are on the NVMe
  boot partition, unencrypted** (#1400), when the two `\slmos\ssh` files have
  been installed there. Whoever has the drive, or root on the board's SD
  Linux, can read and replace them; the files carry a checksum, not a
  signature. Accepted for lab boards by the owner; protecting them at rest
  is #1817. Without the files every reboot makes a new host key, so a client
  cannot pin it, and no user exists until an `adduser` on the console.
  Details:
  [SSH host key and user file on the Jetson](#ssh-host-key-and-user-file-on-the-jetson).
- **On a Pi 5 the SSH host key and the password hashes are on the SD card,
  unencrypted** (#1551). `/mnt/files` is stored in `0:/slmstore/files.lfs` on
  the card's FAT partition, as plain LittleFS. Whoever has the card can read
  the host-key seed and impersonate the board, try passwords offline against
  the scrypt hashes, or write an account or a key of their own into the file.
  The same goes for every other file in `/mnt/files`. Deleting a file or
  running `sshd regenerate-host-key` does not erase the old bytes from the
  card, and a store set aside as damaged (`files1.bad` to `files4.bad`) keeps
  its copy. Before a card leaves its owner's hands, the whole card is
  overwritten, not only reformatted; after a card was out of sight, the host
  key is regenerated and every password changed.
- **Credentials are not in the repository.** Lab agents reach the boards'
  Linux installs with SSH keys from the lab host; the passwords are held by
  the owner. The password a test run gives `adduser` is random per run
  ([`lab-operations.md`](lab-operations.md#credentials)). A password typed
  into `adduser` or `passwd` is visible in that session and in any capture
  of it.

---

## Crypto-quality randomness

The SLM-OS RNG infrastructure (`kernel/include/rng.h`) is the entropy
source for SSH (#199): the host key, password salts and session keys. It is distinct from the lwIP TCP-ISN
PRNG (`lwip_rand_slm`, `kernel/include/net.h`), which is explicitly
non-cryptographic and used only for TCP initial-sequence numbers and
ephemeral-port selection.

### Source ordering

`rng_init` probes for hardware TRNG support and locks the result in
for the lifetime of the boot:

| Source            | Platforms                                                | Probe                              |
|-------------------|----------------------------------------------------------|------------------------------------|
| `RNDR` (FEAT_RNG) | ARM64 cores that have it; none of the lab boards         | `ID_AA64ISAR0_EL1[63:60]` non-zero |
| `RDRAND`          | x86-64 (Ivy Bridge and newer; test-pc is an Alder Lake i3-12100F) | `CPUID.01H:ECX` bit 30             |
| `jitter`          | Pi 5, Jetson Orin Nano, QEMU TCG, every fallback path    | always available                   |

Both ARM64 boards run on the jitter pool: each boot log says
`[RNG] init: source=jitter`
([Pi 5](evidence/pi5-2-armstub/suite-boot-2026-12-08.txt); Jetson,
[PR #1324](https://github.com/SLM-OS/SLM-Operating-System/pull/1324)).
Their firmware seeds (below) are therefore what the host key and salts
depend on most. QEMU TCG exposes neither RNDR nor RDRAND in the default
machine model, so QEMU tests exercise the jitter path too.

### Jitter pool construction

Pool state lives in `g_pool[SHA256_DIGEST_LEN]` and is updated by
SHA-256 absorption:

```
pool = SHA-256(pool || material)
```

Output bytes come from a SHA-256 squeeze:

```
block = SHA-256(pool || counter); counter += 1
```

The pool itself isn't updated per output block — fresh `CNTPCT_EL0`
delta samples are absorbed every `RNG_JITTER_RESEED_BYTES` (4 KB) to
bound state-compromise impact.

#### Boot-time entropy mix

`rng_init` absorbs, in order:

1. DTB `/chosen/rng-seed`, at most 64 B. The Pi 5 firmware supplies
   64 B, QEMU 8.2's virt machine 32 B; the Jetson UEFI firmware's DTB
   has none.
2. DTB `/chosen/kaslr-seed`, at most 16 B. The Pi 5 firmware and QEMU
   supply 8 B; the Jetson's DTB has none.
3. The UEFI stub's EFI_RNG_PROTOCOL seed (32 B) on a UEFI-direct boot
   whose firmware offers the protocol (#1308). `efi_stub_entry` calls
   `efi_rng_fetch()` (`kernel/arch/arm64/efi_rng.c`) before
   ExitBootServices and leaves the bytes in the `.data` record
   `slmos_boot_entropy` (`kernel/include/boot_entropy.h`, which says why
   a record and not a DTB property); `rng_init` absorbs them and wipes
   the record. `kernel_main` also seeds lwIP from them, as it does from
   the DTB seeds.
4. Eight back-to-back `CNTPCT_EL0` delta samples with a short busy
   wait between reads — picks up the timing-jitter component.
5. A constant 8-byte tag (`"SLMOS/rn"`). It is the same on every boot and
   adds no entropy.

The boot banner reports each firmware source:
`efi_rng=32B` on a UEFI-direct boot with the protocol,
`efi_rng=absent` without it (the stub's console also prints
`[slmos] rng: no EFI_RNG_PROTOCOL, jitter-only entropy`), `efi_rng=failed`
when GetRNG returned an error, and `efi_rng=n/a` on a boot that isn't
UEFI-direct. `[WARN] RNG: no usable firmware seed and no hardware TRNG —
boot entropy is jitter-only; sshd and host-key generation are refused
(#1648)` is printed when the three give fewer than 32 credited bytes (an
all-zero source counts 0) and no hardware TRNG passed its probe (see
[Jitter-only boots](#jitter-only-boots)). `make
test-qemu-uefi` boots with and without a virtio-rng device to cover both
cases; `make test-boot-entropy-host` and the test kernel's
`test_suite_boot_entropy` cover the hand-off against a fake firmware.

The firmware seeds are the strongest entropy source in this mix on
platforms with a firmware that supplies them. The Pi 5's firmware
populates `/chosen`. QEMU writes fresh `rng-seed` and `kaslr-seed`
values into its virt DTB on every reset, but enters an ELF loaded with
`-kernel` (the `make test` and `make run` boots) with x0 = 0: it hands
the DTB over only to images it treats as Linux. It still places the
blob in guest memory, at the start of RAM when the image leaves room
there and otherwise at address 0, the start of the flash region (QEMU
8.2 `hw/arm/boot.c`, `arm_setup_direct_kernel_boot`; CI's ubuntu-24.04
runners have the same QEMU 8.2.2). SLM-OS is linked at the start of RAM,
so the blob is at address 0. That placement is QEMU 8.2's behaviour, not
a documented interface; if a later QEMU moves the blob, the test below
fails. Until #1788 the kernel ignored the blob and QEMU boots were
jitter-only (`rng_seed=0B kaslr_seed=0B`).
`dtb_qemu_find_boot_blob()` (`kernel/src/dtb.c`), called on QEMU virt
when x0 is NULL and the boot is not UEFI-direct, runs `dtb_find_blob()`
over both places: it
checks the header (`dtb_check_header`: magic, version, a totalsize of at
most 2 MB lying inside RAM or the flash region and clear of the kernel
image, block offsets in order, the strings block clear of the structure
block and the reserve map) and copies the blob's used bytes (about 8 KB
of QEMU's 1 MB totalsize) into a 64 KB buffer in the kernel's BSS, where
a bounds-checked walk of the structure block (`dtb_check_struct`) must
pass before `dtb_parse` reads it; a blob too large for the buffer is not
copied, and a copy that fails the walk is cleared. The copy stays
readable with the MMU on, where address 0 is left unmapped. A QEMU boot
prints `[BOOT] DTB found at 0x0 (QEMU flash base): totalsize 1048576 B,
...` and `[RNG] init: source=jitter rng_seed=32B kaslr_seed=8B
efi_rng=n/a`; the test kernel's
`test_qemu_boot_blob_found_and_seeds_absorbed` fails when either seed
was not absorbed (`kernel/tests/test_dtb.c`, which also feeds the
checks broken headers and trees and runs `dtb_find_blob` over test
buffers: found, not found, too big, cleared after a failed walk).

The DTB's reservations and boot arguments now apply on QEMU too. The
RAM window and CPU count do not come from it: they are `platform.h`
constants (#1867). The Jetson's UEFI firmware offers
EFI_RNG_PROTOCOL: jetson-nano-2 (firmware 36.4.7) booted with
`efi_rng=32B` on 2026-12-02 (#1308). The CNTPCT-jitter samples
are the lower-bound source; on QEMU TCG they are quasi-deterministic
but the host scheduler's contribution to the busy-wait loop still
gives meaningful boot-to-boot variation.

### Jitter-only boots

`rng_init` records the boot's entropy class once (#1648,
`rng_boot_entropy()` in `kernel/include/rng.h`):

| Class | When | Seeded? |
|-------|------|---------|
| `hardware TRNG` | RNDR / RDRAND passed its probe and has not failed a read since | yes, whatever the firmware gave |
| `firmware seed` | no working TRNG; the credited firmware seed bytes (`rng-seed`, `kaslr-seed`, EFI_RNG) add up to at least 32 | yes |
| `jitter-only` | neither: the pool holds the CNTPCT samples, the fixed tag and fewer than 32 credited seed bytes | no |
| `RNG not initialised` | `rng_init` has not run | no (refused with its own message) |

**Credited bytes.** A source is credited with its length only when its
bytes are not all zero (`rng_seed_credit()`, checked on the raw bytes in
`mix_boot_entropy_locked` before they are mixed, and for EFI_RNG before
the record is wiped). A zeroed placeholder, such as a `kaslr-seed = <0 0>`
a bootloader writes when it has no randomness, is absorbed into the pool
but counts for nothing. The threshold, `RNG_BOOT_SEED_MIN_BYTES` = 32 B
(256 bits), is the strength of the SHA-256 pool and of wolfCrypt's
Hash_DRBG; each seeded platform clears it on its main source alone (Pi 5
64 + 8, QEMU virt 32 + 8, Jetson EFI_RNG 32), and a lone 8-byte
`kaslr-seed` or a 1-byte `rng-seed` never does. The `[RNG] boot entropy:`
line after `[RNG] init:` prints the class and the credited total, for
example `firmware seed (credited seed bytes 40 of 32 needed)` on QEMU.
**The class trusts the firmware to hand over fresh bytes.** All-zero is
the only content check. A constant or replayed seed is not detectable
from one boot and counts as seeded: for example a `rng-seed` baked into a
static DTB passed with QEMU's `-dtb` (QEMU fills `/chosen/rng-seed` only
in the DTB it generates itself), or a firmware that writes the same
bytes on every boot. On such a boot every key and session is as
predictable as on a jitter-only one, and nothing refuses it.

**A TRNG that fails.** RNDR and RDRAND can fail a read; `rng_get_bytes`
then serves that call from the jitter pool. The first such failure of the
probed TRNG demotes the class at once: to `firmware seed` when the
credited seeds reach 32 B, else to `jitter-only`, so a later sshd start or
key generation is refused (`rng status` shows `hardware TRNG failed a
read`). Host-key generation checks the class again after
`wc_ed25519_make_key` and before the key is saved, so a key made while
the TRNG failed is zeroed and not persisted (`HOST_KEY_E_ENTROPY`). An
sshd that is already running keeps its open sessions but refuses new
connections (it aborts them at accept and logs `[SSHD] refusing new
sessions: ...` once). The wolfCrypt seed callback stays ungated:
`passwd` and `adduser` salts need to be unique, not secret.

On a jitter-only boot SLM-OS refuses the work whose secrecy rests on the
pool:

- **Host-key generation.** `host_key_load_or_generate()` and
  `host_key_regenerate()` (`sshd regenerate-host-key`) generate nothing and
  write nothing, and return `HOST_KEY_E_ENTROPY` (-7). That code is distinct
  from `HOST_KEY_E_LOAD`, a key file that is there but could not be read
  (#1609).
- **sshd, however started.** `sshd_start()` returns `SSHD_E_ENTROPY` (-6)
  before anything else, so autostart, a typed `sshd start` and the restart
  after a network restart are all refused (a host-key refusal inside
  `sshd_start` is reported as `SSHD_E_ENTROPY` too, not as a missing key).
  Autostart and the shell's `sshd start` check before `net_init()`, so a
  refused start brings no network up either.

Loading an existing host key needs no random bytes, and Ed25519 signing is
deterministic (RFC 8032; wolfCrypt's `wc_ed25519_sign_msg` takes no RNG), so
`host_key_load_or_generate()` still loads a key that is there. sshd is
refused all the same: every session's curve25519 key exchange and the
KEXINIT cookie come from the wolfCrypt DRBG, which seeds from
`rng_get_bytes`. An attacker who can reproduce the timer samples could then
recover the session keys, and with them the password typed inside the
session. A manual `sshd start` is refused for the same reason, and there is
no override.

Each refusal prints one console line naming the seed source the platform
should have supplied (`rng_expected_seed_source()`: `DTB
/chosen/rng-seed` on Pi 5 and QEMU, `UEFI EFI_RNG_PROTOCOL` on a Jetson)
and the credited bytes per source. On QEMU with `dtb-randomness=off`:

```
[RNG] refusing sshd autostart: boot entropy is jitter-only: DTB /chosen/rng-seed is missing or unusable (credited seed bytes: rng-seed 0, kaslr-seed 0, EFI_RNG 0 [efi_rng=n/a]; 32 needed) and there is no hardware TRNG; see docs/security.md "Jitter-only boots" (#1648)
[SSHD] autostart: not started (jitter-only boot entropy)
```

(`sshd start` and host-key generation print the same `[RNG]` line with
`sshd start` or `host-key generation`; the shell adds `sshd: refused: boot
entropy is jitter-only ...`. After a TRNG read failure the line ends `and
the hardware TRNG failed a read`. Before `rng_init` has run the line says
`the RNG is not initialised` instead.) `efi_rng=` is the same state the
`[RNG] init:` line shows: `n/a` not a UEFI-direct boot, `absent` the
firmware has no EFI_RNG_PROTOCOL, `failed` GetRNG returned an error.
`rng status` shows the class on its `boot entropy:` line, with each
source's credited and received bytes, and on `NET_SSHD=ON` builds adds
`sshd refused` when the class is not seeded.

Seed source by platform (the platforms that build sshd):

| Platform | Seed source | Class |
|----------|-------------|-------|
| Pi 5 | firmware DTB `rng-seed` 64 B, `kaslr-seed` 8 B | firmware seed |
| Jetson Orin Nano | UEFI EFI_RNG_PROTOCOL, 32 B (#1308) | firmware seed |
| QEMU ARM64, direct `-kernel` boot | QEMU's DTB `rng-seed` 32 B and `kaslr-seed` 8 B, once the kernel reads QEMU's DTB (the QEMU DTB seeding fix, PR #1792 for #1788); jitter-only before it, and with `-machine virt,dtb-randomness=off` | firmware seed |
| QEMU ARM64, UEFI (`make test-qemu-uefi`) | EFI_RNG with a virtio-rng device (`QEMU_RNG=on`), none without | firmware seed / jitter-only |
| x86-64 | sshd is never built | — |

**Fixing a refused boot.** The refusal is the RNG reporting a missing seed,
so the fix is a seed source, not a setting in SLM-OS: on a Pi 5, firmware
that fills `/chosen/rng-seed` (a firmware update that dropped it is the
known way to lose it); on a Jetson, UEFI firmware that offers
EFI_RNG_PROTOCOL; under QEMU, a machine with DTB randomness on (the
default) or, for a UEFI boot, a virtio-rng device; or a CPU with RNDR.
Then reboot: the class is set at `rng_init` (and only ever lowered after
it, by a TRNG failure).

**Host keys made on an earlier jitter-only boot.** Before #1648 nothing
stopped host-key generation on a jitter-only boot, and a stored key loads
on any boot. A key that may have been generated that way should be
replaced once, on a seeded boot, with `sshd regenerate-host-key`: in
particular a QEMU disk image whose key was made before the QEMU DTB
seeding fix (every direct `-kernel` boot was jitter-only), and a Jetson
whose key was made before EFI_RNG seeding (#1308). Clients then see a
changed host-key fingerprint and must accept the new one.

Tests: the test kernel's `test_suite_rng` covers the classification (the
seeded platforms; all-zero `kaslr-seed` only, all-zero `rng-seed` plus a
real `kaslr-seed`, a short seed and an all-zero EFI_RNG seed all
jitter-only; a real 32 B seed seeded), `rng_seed_credit()`, the TRNG
demotion, both messages and the forced class. `test_suite_host_key` and
`test_suite_sshd_autostart` (generation, regeneration, `sshd_start` and
autostart refused, an existing key still loaded) force the class with
`rng_test_force_jitter_only()`, which exists only in test kernels and can
only make a boot look jitter-only, never seeded; `rng_test_force_source()`
and `rng_test_inject_bytes()` are likewise test-kernel only (no-ops in a
production image). `make test-sshd-jitter-only` boots a `NET_SSHD=ON
NET_SSHD_AUTOSTART=ON` kernel with `dtb-randomness=off` and checks the
refusal lines on the console, then boots it seeded and checks that sshd
starts; CI runs it in the `qemu-test-NET_SSHD=ON` job.

### TRNG self-test and degradation

Both architectural sources self-test inside `rng_arch_probe`, which
makes four back-to-back reads before it advertises the source as live.
One success is enough. RDRAND on Skylake has been observed to return `CF=0` for ten
or more attempts in a row under heavy load — to defend against that,
`rng_get_bytes` retries up to `RNG_TRNG_RETRY_BUDGET` (16) and then
degrades silently to the jitter pool. The `hw_degrade_events`
counter (visible via `rng stats`) records every such degradation so
the operator can correlate during long-running sessions.

### Operator visibility

The `rng` shell command surfaces RNG state:

- `rng status` — source, TRNG state, boot entropy class and seed bytes
  ([Jitter-only boots](#jitter-only-boots)), byte counters
- `rng stats`  — compact one-line counter dump
- `rng selftest` — 4 KB pull + chi-squared sanity check
- `rng read [N]` — hex-dump N bytes (1..1024, default 32)

`rng selftest` is a sanity-bound check (catches "all zero" /
stuck-state failures), not a statistical claim. No NIST SP800-90B
entropy audit has been run (the checklist below is open).

### Threat model

The RNG is trusted to:

- Provide uniformly distributed output indistinguishable from random
  to a passive observer, given the assumptions of the chosen source
  (vendor TRNG correctness for RNDR / RDRAND; SHA-256 PRF assumption
  + non-trivial CNTPCT jitter for the fallback).
- Resist forward-prediction across a `RNG_JITTER_RESEED_BYTES`
  boundary by absorbing fresh `CNTPCT_EL0` deltas at every reseed.

It is NOT trusted to:

- Resist a state-compromise attacker that reads `g_pool` directly
  (kernel-mode memory disclosure invalidates everything; the RNG is
  inside the same trust boundary as the rest of the kernel).
- Provide a cryptographically secure floor without a hardware TRNG
  on a perfectly cycle-deterministic emulator. The CNTPCT-jitter
  source is best-effort under such conditions; its residual entropy
  has not been measured.

---

## SSH

The SSH daemon (#199) is built on a vendored wolfSSH
1.4.18-stable + wolfCrypt (wolfSSL 5.7.4-stable) under
`kernel/lib/{wolfssh,wolfcrypt}/`. CMake gates the entire surface
on `NET_SSHD`, **OFF by default on every platform** and never built for
x86-64. In a `NET_SSHD=ON` build, `NET_SSHD_AUTOSTART` (default ON on the
Pi 5 and the Jetson) starts the daemon at boot; the bootstrap gate keeps it
refusing logins until a user exists.

### Threat model

In-scope:
- Confidentiality + integrity of the SSH session against a passive
  network observer.
- Resistance to first-connection MITM via host-key pinning (operator
  records the SLM-OS-side fingerprint via `sshd fingerprint`). On the Pi 5
  the key is kept on the SD card (#1551;
  [Host key persistence](#host-key-persistence)). On the Jetson it is read
  from the boot partition at each boot (#1400), and the fingerprint is also
  known on the host that made the file (`scripts/slmos-ssh-state.py show`).
  A Jetson without that file makes a key per boot, so every connection after
  a reboot is a first connection, verifiable only against `sshd fingerprint`
  on the serial console; its boot log says so at every boot.
- Refusal to permit shell access over SSH without a credential. (This does
  not cover the telnet shell, which gives shell access without one; see
  [What is not protected](#what-is-not-protected).)

Out of scope (documented non-goals per #199):
- Public-key authentication (deferred follow-up).
- HSM / TPM-backed host keys.
- SFTP / SCP / X11 forwarding / agent forwarding (stripped from
  the wolfSSH build).
- DoS resistance against an unbounded attacker (see Hardening).

### Cryptographic surface

| Primitive | Choice | Justification |
|---|---|---|
| Key exchange | curve25519-sha256 | RFC 8731; no NIST curves in the build |
| Host key | Ed25519 (RFC 8032) | curve25519 family, fast, no NIST primitives |
| AEAD cipher | AES-256-GCM | RFC 5647; wolfSSH 1.4.18's chosen cipher menu doesn't include chacha20-poly1305@openssh.com — original ticket spec called for ChaCha but the library only ships AES. AES-GCM is OpenSSH's first-choice cipher today |
| MAC | (implicit, AEAD) | GCM tag is the MAC |
| Password KDF | scrypt N=2^15, r=8, p=1 | RFC 7914 floor, OWASP second recommendation. argon2id isn't vendored (wolfssl doesn't ship it) |
| Salt | 16 random bytes per user | `rng_get_bytes` — see RNG section above |

The `user_settings.h` under `kernel/lib/wolfcrypt/` is the single
source of truth for the feature surface. Enabling additional
algorithms requires explicit edits there + matching source-set
additions in `CMakeLists.txt`.

### Constant-time guarantees

Verified by source inspection against the vendored 5.7.4-stable
wolfCrypt; the audit summary lives in
[`docs/security.md#constant-time-audit`](#constant-time-audit) below
and is the responsibility of the maintainer to refresh per upstream
bump. The wolfCrypt build options behind them are in
[timing and side-channel hardening](#timing-and-side-channel-hardening) below.

- **Curve25519 scalar multiplication**: `fe_operations.c`/`ge_operations.c`
  paths. The scalar-mul loop runs a fixed number of iterations regardless
  of input and swaps with masks, not branches; this code does not depend
  on `ECC_TIMING_RESISTANT` (which covers the NIST curves only).
- **Ed25519 signature verification**: `wc_ed25519_verify_msg`
  computes both sides of the comparison and uses
  `ConstantCompare` on the final 32-byte image.
- **AES-GCM tag check**: wolfCrypt's
  `ConstantCompare` (in `kernel/lib/wolfcrypt/src/misc.c`) does the AEAD
  tag comparison. Inspected — XOR-and-OR
  reduction over the full 16 bytes; no early exit.
- **Password hash comparison**: SLM-OS-side
  `passwd.c::constant_time_compare` uses an XOR-OR accumulator
  over the full 32-byte derived hash; no first-mismatch short
  circuit.

### Timing and side-channel hardening

wolfSSL's `./configure` turns its timing and side-channel options on by
default ("harden"); a build from `user_settings.h`, as SLM-OS's is, gets
only what that file defines. Since #1559 it defines:

| Option | What it covers | Code it guards in this build |
|---|---|---|
| `WOLFSSL_AES_TOUCH_LINES`, `WC_CACHE_LINE_SZ 64` | Every AES table lookup reads one word from each 64-byte line of the table and keeps the wanted one by mask | AES: every SSH packet (GCM counter blocks and key H, CTR: `Te`; CBC decryption when a client picks `aes*-cbc`: `Td`, `Td4`) and the key schedule |
| `WC_NO_HARDEN` and `WC_NO_CACHE_RESISTANT` left undefined | On `sp_int` (`WOLFSSL_SP_MATH_ALL`), the pair selects the constant-time, constant-address modular exponentiation; `WC_NO_CACHE_RESISTANT` undefined also compiles `aes.c`'s masked lookups at all | Exponentiation: none reachable (see below); AES: as above |
| `TFM_TIMING_RESISTANT` | Constant-time fast-math (`USE_FAST_MATH`) and RSA non-blocking mode; `sp_int.c` never tests it | None: no fast-math, `NO_RSA` |
| `ECC_TIMING_RESISTANT` | Constant-time NIST-curve scalar multiplication | None: `NO_ECC` |
| `WC_RSA_BLINDING` | RSA private-key blinding (draws from the RNG) | None: `NO_RSA` |

**AES.** libwolfcrypt is built with `-mgeneral-regs-only`, so the ARMv8
AES instructions are not used and AES is wolfSSL's software T-table code.
Without an option, each round reads `Te[i][state byte]`: which cache line
it touches depends on key and data. Leaving `WC_NO_CACHE_RESISTANT`
undefined alone only adds a prefetch of the tables before each block
(`PreFetchTe`), which does not stop the round reads from being
secret-indexed. `WOLFSSL_AES_TOUCH_LINES` replaces every lookup, in the
rounds and the key schedule, with a masked read of one word from each of
the table's 16 lines (`GetTable`, `GetTable_Multi`, `XorTable_Multi` in
`aes.c`), so the set of lines touched is the same for every index.
`WC_CACHE_LINE_SZ` is set to 64, the data cache line of the Cortex-A76
(Pi 5) and Cortex-A78AE (Orin); wolfSSL's AArch64 default of 32 would
double the reads. The masking hides the index only if each table starts on
a line boundary, which the vendored `aes.c` did not guarantee (`Te` sat 24
bytes past a line in the `origin/main` Pi 5 and Jetson images, and 8 bytes
past one in a QEMU test image); an SLM-OS patch in `aes.c`
(marked `SLM-OS (#1559)`) aligns `Te`, `Td`, `Td4` and `Tsbox` to 64
bytes.

`WC_AES_BITSLICED` was the other candidate: a table-free bitsliced AES
that computes `BS_WORD_SIZE` blocks at once. TOUCH_LINES was chosen
because it keeps wolfSSL's default AES code path (the same rounds, key
schedule and GCM glue, with only the table read swapped), works with any
block count (SSH's GCM encrypts one counter block at a time under
`GCM_SMALL`), and needs no extra mode (`HAVE_AES_ECB`); measured figures
for both are below.

Cost on QEMU (TCG, a sense of scale only; the AES-GCM suite's throughput
test, AES-256-GCM encrypt of 256 KiB, 5 runs each):

| Build | KiB/s, median (min-max) |
|---|---|
| Plain tables (before) | 555 (518-568) |
| `WOLFSSL_AES_TOUCH_LINES` (chosen) | 270 (266-273) |
| `WC_AES_BITSLICED` with `HAVE_AES_ECB` (not chosen) | 75 (73-75) |

All three pass the known-answer tests below, and both options compile with
the Pi 5 and Jetson library flags. Bitsliced is 3.6 times slower than
TOUCH_LINES here because each single-block call computes a full
`BS_WORD_SIZE`-block batch. The disassembled TOUCH_LINES lookups have no
data-dependent branches: only fixed 16-iteration loop back-edges and the
public round-count check. The boards' handshake cost is measured below.

**Exponentiation.** `WC_NO_HARDEN` is no longer defined. The first sshd
commit (358d6358, #893) set it with the comment "defer constant-time
hardening to #199e audit", and no reason for it is on record (not image
size, the RNG, or speed). It selected the variable-time `sp_exptmod_nct` in
`sp_int.c` and silenced `settings.h`'s harden warning. In this
configuration that code was linked but unreachable: the only caller of
`sp_exptmod_ex` is the Miller-Rabin test, which nothing outside `sp_int.c`
calls, so SSH logins ran the same code with or without it. On `sp_int`
the guard against the variable-time exponentiation is "`WC_NO_HARDEN` not
defined", which the build check enforces. `TFM_TIMING_RESISTANT`,
`ECC_TIMING_RESISTANT` and `WC_RSA_BLINDING` guard no compiled code: they
are required so that a later switch to fast-math, or enabling RSA, DH or
the NIST curves, cannot bring in the unhardened variants.

Image size (`.text`, NET_SSHD=ON production images, `origin/main` 3155bdf4
to the #1559 branch):

| Platform | Before | After | Delta |
|---|---|---|---|
| RASPI5 | 3,081,120 | 3,083,616 | +2,496 |
| JETSON_ORIN_NANO | 3,316,640 | 3,319,136 | +2,496 |

By object: `sp_int.c` +1,440 (the constant-time exponentiation),
`wolfmath.c` +184 (`mp_rand`, for blinding), `aes.c` −488 (TOUCH_LINES
drops the table prefetch); the rest is the new AES-GCM test suite, since
test files are linked into the images.

**Build check.** `kernel/lib/wolfcrypt/slmos_harden.h` stops the build with
an `#error` if any of this is undone: `WC_NO_HARDEN`,
`WC_NO_CACHE_RESISTANT`, `WC_NO_RNG` or `CUSTOM_RAND_GENERATE_BLOCK` (which
would replace the Hash-DRBG's output) defined; `WOLFSSL_AES_TOUCH_LINES`,
one of the three options, `HAVE_HASHDRBG` or the seed hook
`CUSTOM_RAND_GENERATE_SEED` missing; or `WC_CACHE_LINE_SZ` other than 64.
It is compiled into libwolfcrypt (`slmos_harden_check.c`, with the
library's compile line), so in a NET_SSHD=ON build it sees what
`user_settings.h`, `settings.h` and the library-wide compile flags define;
a define added to one other wolfCrypt source file's compile line alone is
outside its view. `make check-wolfcrypt-harden` runs the same check in
every `make test`, with a self-test that feeds it the settings from before
#1559 and one mutation per requirement. Every NET_SSHD=ON link also runs
`scripts/check-wolfcrypt-harden.sh --elf` on `slmos.elf`, which fails (and
deletes `slmos.elf` and any `slmos.bin`) unless every linked AES table sits
on a 64-byte boundary. The `aes.c` patch and the SLM-OS files inside the
vendored tree are recorded in `kernel/lib/wolfcrypt/VENDOR.md`, with what
to re-apply on a version bump.
NET_SSHD=OFF builds and x86-64 compile no wolfCrypt, so none of this
applies to them.

`kernel/tests/test_wolf_aes_gcm.c` (NET_SSHD=ON test kernels) runs NIST
GCM test cases 2, 4, 14 and 16 (AES-128 and AES-256, with and without
AAD) through `wc_AesGcmEncrypt` and `wc_AesGcmDecrypt`, a tampered-tag
rejection, NIST SP 800-38A F.2.6 (CBC-AES256 decrypt) through
`wc_AesCbcDecrypt`, which exercises the decrypt tables (`Td`, `Td4`) that
the `aes*-cbc` ciphers in wolfSSH's list use, and the throughput figure
above.

Open, and not covered by these options: AES-GCM is built with
`GCM_SMALL`, whose GHASH multiply branches on the bits of the key H, a
key-dependent timing difference (#1644). Separately, wolfSSH calls
`strtok_r` without a prototype, so its returned pointer is truncated to
`int` on AArch64 (#1643, a correctness bug rather than a side channel).

**Seed sources.** Blinding, key generation and the session keys draw from
wolfCrypt's Hash-DRBG, which `slm_wolfcrypt_seed`
(`kernel/net/ssh/wolf_os.c`) seeds from `rng_get_bytes`. None of the
platforms that build sshd has a hardware TRNG, so the firmware seed
absorbed at boot ([boot-time entropy mix](#boot-time-entropy-mix)) is the
entropy that matters:

| Platform | Firmware seed at boot | `[RNG] init:` line |
|---|---|---|
| Pi 5 | DTB `/chosen/rng-seed` 64 B + `kaslr-seed` 8 B | `source=jitter rng_seed=64B kaslr_seed=8B efi_rng=n/a` |
| Jetson Orin Nano (both lab boards) | EFI_RNG_PROTOCOL 32 B (UEFI-direct, #1308) | `source=jitter rng_seed=0B kaslr_seed=0B efi_rng=32B` |
| QEMU virt (ARM64) | DTB `/chosen/rng-seed` 32 B + `kaslr-seed` 8 B (#1788; jitter-only before it) | `source=jitter rng_seed=32B kaslr_seed=8B efi_rng=n/a` |
| x86-64 | sshd is not built | — |

A boot whose firmware seeds give fewer than 32 credited bytes (a source
that is all zero earns no credit) is jitter-only, and SLM-OS refuses the
work that depends on the pool (#1648, [jitter-only boots](#jitter-only-boots)):
host-key generation returns `HOST_KEY_E_ENTROPY`, `sshd_start` returns
`SSHD_E_ENTROPY` however it was started, and a running sshd whose boot
is demoted later (a TRNG read failure; no platform that builds sshd has a
TRNG today, so this path is not reachable on them) keeps its sessions but
refuses new ones in `on_accept`. Pi 5 (72 credited bytes) and QEMU (40) have margin
over the threshold; a Jetson credits exactly 32 of 32 from EFI_RNG alone
(measured on jetson-nano-1, 23 December 2026), so it has none: a shorter
or all-zero EFI_RNG seed would make it jitter-only.

**Cost.** SSH login time, measured from the lab host with
`scripts/ssh-handshake-time.sh` (OpenSSH client, ssh-ed25519 host key,
password user; TCP connect through key exchange and authentication to the
first `slmos>` prompt), on images built from `origin/main` before #1559
and from the #1559 branch:

| Board | Before: median (min-max) s | After: median (min-max) s | n | Client |
|---|---|---|---|---|
| pi-5-2 | 1.311 (1.150-1.394) | 1.291 (1.271-1.323) | 5 | OpenSSH 9.6p1 |
| jetson-nano-1 | 0.733 (0.694-0.746) | 0.744 (0.706-0.918) | 5 | OpenSSH 9.6p1 |

Measured 23 December 2026: before = main 4e906643, after = the #1559
branch at 9cc45ee9, both `NET_SSHD=ON`, each booted cold. pi-5-2 used one
test store for both (the same host key and user), with the ARM clock at
1500 MHz and no throttling. jetson-nano-1 booted each image through the
session slot from a cold power-on, ran `clocks fixed` (CPU 1728, EMC 3199,
GPU 1020 MHz, checked unchanged after each run) and generated a new
ed25519 host key each boot. Key exchange ended at a median of 0.339 s
before and 0.334 s after on pi-5-2, 0.308 s and 0.367 s on jetson-nano-1;
most of the login is the board's scrypt password check. On both boards
the login difference is inside the run-to-run spread: no measurable login
cost.

Bulk output costs throughput on the Jetson. `lua` printing 768 KiB over
the SSH session, timed on the client from the first byte to the next
prompt:

| Board | Before: median (min-max) KiB/s | After: median (min-max) KiB/s | n |
|---|---|---|---|
| pi-5-2 | 2346 (866-2559) | 2477 (2395-2553) | 5 |
| jetson-nano-1 | 9989 (241-12626) | 4523 (167-4565) | 10 |

On pi-5-2 the shell's output path, at about 2.4 MB/s, is slower than AES
either way, so the hardening does not show. On jetson-nano-1 the shell
path is faster and AES becomes the limit: throughput drops by about 55 %
(the after runs are tightly grouped at 4.2-4.6 MB/s; the before runs
spread more, with most at 9.3-12.6 MB/s), in line with the QEMU ratio
above. This is the price of `WOLFSSL_AES_TOUCH_LINES`, which reads every
line of each table on every lookup; it is kept, because the plain-table
build leaks key-dependent cache lines. A faster constant-time AES (for
example the ARMv8 Crypto Extensions, which the kernel's
`-mgeneral-regs-only` build rules out today) would recover it. A session
that prints more than about 1 MiB is closed by the board, on main as well
(#1814), so runs stayed under it.

### Bootstrap gate

`sshd_userauth_passwd` (`kernel/net/ssh/sshd.c`) returns
`WOLFSSH_USERAUTH_FAILURE` for every authentication attempt unless
`passwd_any_users()` returns true. That predicate is true iff at
least one entry exists in `/mnt/files/etc/passwd` (on a Jetson: in the user
list read from the boot partition, plus that boot's `adduser`s). On a fresh boot
with `NET_SSHD_AUTOSTART=ON`, the listener accepts connections but
every login attempt fails. The gate does not control who creates the
first user: any shell session can, including an unauthenticated telnet
session (#1518).

The operator's first action on a fresh image:

```
slmos> adduser root <password>
```

is what opens the gate. Nothing at boot prints whether a user exists;
`sshd status` shows the listener, and a login attempt that fails
before any `adduser` is the gate at work.

### Host-key persistence

Stored under `/mnt/files/etc/ssh/`, except on the Jetson, where `/mnt/files`
is a RAM disk and the key and the users come from the boot partition instead
(#1400, [next section](#ssh-host-key-and-user-file-on-the-jetson)); nothing
below about files under `/mnt/files/etc` applies there. On the Pi 5
`/mnt/files` is a file on the SD card
([`filesystem.md`](filesystem.md#the-store-on-the-sd-card)), so both stay,
unencrypted (see [What is not protected](#what-is-not-protected)). This is
checked on a board for the key and a user themselves: on pi-5-1 a second
cold boot loaded the key the first one had generated (the same
fingerprint) and accepted the password of a user added on the first
(`docs/evidence/1400-ssh-persist/`, #1400), besides the check of files
in `/mnt/files` (#1551). When the boot log says that
`/mnt/files is a RAM disk`, the Pi 5 also makes a new key and has no users.

- `host_ed25519_key` — 64 bytes: the 32-byte raw seed, then the 32-byte
  public key (SLM-OS-native, not the OpenSSH PEM envelope); not meant for export, though any shell session can read it (see [What is not protected](#what-is-not-protected)).
- `host_ed25519_key.pub` — an OpenSSH public-key line,
  `ssh-ed25519 <base64> SLM-OS`. A `known_hosts` entry is that line with
  the host field in front: `[<board-ip>]:2222 ssh-ed25519 <base64>`
  (`cat /mnt/files/etc/ssh/host_ed25519_key.pub` on the serial console
  prints it; there is no scp). It changes when the key does.

Atomic write (`.tmp` + rename); an interrupted write leaves either
the prior key or the new key, never a torn half.

Only a missing key file means "no key yet" (#1609). A key file that is there
but cannot be read, or is not 64 bytes, is not replaced: sshd does not start
and says why on the console, and `sshd regenerate-host-key` makes a new key
when the operator chooses to. Before #1609 a failed read made sshd generate and
save a new key, a fingerprint change that clients could not tell apart from an
impostor. `/mnt/files/etc/passwd` follows the same rule: a change to the user
list made after a failed read no longer replaces the file with one user, and a
power cut or kill during `passwd` leaves the old list or the new one, whole
([`ssh.md`](ssh.md#commands)).

The fingerprint (`sshd fingerprint`) is the SHA-256 of the RFC 4253 ssh-ed25519
blob, base64-encoded without padding, prefixed with `SHA256:` —
matches what OpenSSH 6.8+ prompts for on first connection.

### SSH host key and user file on the Jetson

A Jetson has no storage driver at run time (ADR 0002), so since #1400 a
`NET_SSHD=ON` image takes its host key and users from two files that the
EFI stub reads from the boot partition, `\slmos\ssh\host_ed25519_key` and
`\slmos\ssh\passwd` ([`ssh.md`](ssh.md#the-host-key-and-users-on-a-jetson)
has the format, the boot lines and the tools). That partition is the FAT
ESP on the board's NVMe drive. It is not encrypted and FAT has no
permissions. Keeping the files there is the owner's decision for lab
boards; protecting them at rest is #1817.

**What the files hold.** The key file holds the Ed25519 seed (the private
key) and the public key. The user file holds, per user, the name, a
16-byte salt and a scrypt hash of the password, with its cost on the line.
The tools write N=2^15, r=8, p=1. The boot accepts `N` from 1 to 15 (a
lower value is a weaker hash; it exists for the tests, and whoever can
write the file can do more than weaken a hash, below) and only `r=8`,
`p=1`. No password is stored.

**Someone with the drive** (the NVMe module out of the board, or the board
booted into anything that reads it) can:

- read the seed and impersonate the board to every client that has pinned
  its fingerprint. The seed does not open recorded sessions: session keys
  come from an ephemeral Curve25519 exchange;
- try passwords offline against the scrypt hashes, at the attacker's own
  speed (the 60 s login limit and the cost of one guess on the board do not
  apply offline), so a weak password is recovered;
- replace either file. The 48-byte header's SHA-256 finds damage and is not
  a signature: a replaced file with a recomputed SHA-256 is accepted at the
  next boot. A replaced key makes clients see a changed fingerprint; a
  replaced user file gives the attacker a login, with the fingerprint
  unchanged;
- replace the SLM-OS image itself, which sits on the same partition, and
  with it everything above. The two files add no exposure of the boot
  chain that the unsigned image did not already have.

**Root on the board's SD Linux** can do all of the above without touching
the hardware: the ESP is a block device there
(`/dev/disk/by-partlabel/SLMOS-ESP`), and `scripts/jetson-uefi-deploy.sh`
writes these files through exactly that access. So can anyone who has the
lab host's SSH key for that Linux. While `--ssh-state` runs, copies of both
files are in SD Linux's `/dev/shm` (RAM, so nothing is left on the SD
card), in a directory that run made for itself with `mktemp -d` (mode
0700, a new name each run). Two things remove them: the script on the
board deletes them when it ends, on a hang-up or a termination signal
too, and the script on the host deletes the whole directory when it
exits, whatever the reason, which covers a failed upload and a dropped
connection. The host side needs the board to answer for that: if it does
not within three tries, the script prints a `STAGED_COPIES_LEFT` warning
that names the directory and exits non-zero. The copies are then still in
the board's RAM until that directory is deleted or SD Linux goes down. A
host script that is killed with `SIGKILL` cannot clean up either.

**The host directory** that `scripts/slmos-ssh-state.py` writes holds the
same two files (mode 0600). The tool creates the directory with mode 0700
and refuses to write a key or a user into an existing directory that
other users can enter or read (any group or other permission bit set).
Whoever can read the directory has what the drive gives. It is kept out
of the repository; the repository's tests make their own throw-away files.

**On the running board, a shell session can read both.** Neither file is
in the VFS: not under `/mnt/files`, `/boot` or `/sys`, so `ls`, `cat`,
`hexdump` and file download do not reach them. That keeps them out of
file paths only. The key and the hashes are in kernel memory, as they are
on every platform while sshd runs, and every shell, the unauthenticated
telnet shell included, runs in the kernel and has `peek` and the other
memory commands. **Anyone with a shell on the board, local or remote, can
therefore read the host key's private half and every password hash out of
kernel memory.** #1400 does not change that, and it is equally true of a
Pi 5 today. It ends when the shell leaves the kernel (ADR 0019 stage 1,
part (d): the remote shell `rshell`; tracked in #1673; see also
[What is not protected](#what-is-not-protected), #29 and #1518). A
session can also `adduser` an account for itself; that account, like any
change made on the board, is gone at the next reboot.

**Copies in memory.** The stub's record is zeroed when sshd takes each
file. After a relocation the image UEFI loaded holds a second record: the
stub zeroes it after its own copy, and on the fallback path, where
`boot.S` copies the image with the caches off, `boot.S` zeroes it right
after the copy. `kernel_main` reads that memory back before the allocator
can hand it out and prints `ssh: the loaded image's host key and user file
bytes at 0x... are zero`, or an `[ERROR]` line with the number of bytes
left. The user-file check works in one scratch area that is zeroed on
every way out, and a user list that gets shorter (`deluser`) has its old
tail zeroed.

The working copies are zeroed too, on every platform and on every way
out of the function that made them, early returns included: the SHA-256
context and digest of the envelope check, and the stack copies of the
user list, of one parsed entry (salt and hash) and of a derived hash that
`passwd_any_users()`, `passwd_verify()`, `adduser`, `passwd` and `deluser`
make. Each of those functions has one exit that wipes, and the wipe is
`secure_zero()`, which the compiler cannot drop. Test kernels count the
wipes and, reading each area back after its wipe, the bytes that are
still not zero (`wipe_witness.h`; `wipe_witness_note()` in
`kernel/src/string.c` does the read-back, and a test requires that count
not to grow). A path that skips a wipe changes the number of wipes, and a
wipe that does not clear its area changes the byte count; either fails
`test_users_stack_copies_are_wiped_on_every_path` or
`test_envelope_wipes_its_hash_context`.

What remains:

- The canonical copy. The host key (seed and public key) and the user
  list with its hashes stay in kernel memory for the whole boot, because
  sshd needs them for every connection and every login. The key is held
  twice: in the key store's own record (`host_key.c`) and in sshd's
  cached copy `g_hostkey_raw` (`sshd.c`, the seed and public key handed to
  wolfSSH for each connection; replaced when the key changes, never
  zeroed while the board runs). These copies are what the shell session
  of the paragraph above ("On the running board, a shell session can read
  both") can read.
- The firmware's own buffers. The stub reads each file through UEFI's
  file protocol into the record above, and the firmware's FAT and NVMe
  drivers hold the same sectors in buffers of their own while they do it.
  SLM-OS neither sees nor zeroes those buffers. How long the bytes stay
  in them is unknown: after ExitBootServices that memory is ordinary free
  memory to SLM-OS, which does not clear pages before first use, so the
  bytes may stay until something overwrites them, where `peek` can read
  them like any other kernel-visible memory.
- wolfSSH's and wolfCrypt's own working memory during a key exchange or
  an scrypt run is not covered by these wipes.

A killed `adduser` or `passwd` still wipes: a change that a kill ends
after its hash was derived zeroes the new entry before the task ends
(`rebuild_and_persist()`, checked by `test_passwd_kill_during_change`). On the fallback path the
boot entropy seed is a separate matter, tracked in #1904.

**What a boot refuses.** A file that is oversized, cut short, of the other
kind, or whose SHA-256 does not match is refused with its name and the
reason in the boot log; so is a key whose public half does not belong to
its seed, and a user file with any unusable line (the scrypt cost must be
spelled exactly `N=<n>,r=8,p=1`, `<n>` from 1 to 15 with no leading zero;
`N=015`, `r=08` and `p=01` are refused, by the kernel's `parse_cost_field()`
and by `COST_RE` in `scripts/slmos-ssh-state.py` alike). The files are read
only from the volume the image was loaded from; a `\slmos\ssh` on any
other volume is never read, so a card or drive added to the board cannot
supply a key or users, and removing the files from the boot volume
(`--ssh-state-clear`) leaves the board with none. Both files are refused,
not taken for absent, when the firmware failed before the stub could tell
whether they are there: the loaded-image protocol, the boot device's file
system or its root directory could not be opened, `\slmos\ssh` is there
and cannot be opened, or the lookup of the install marker failed with
anything but "not found". The stub prints the firmware's error. Past that
point each file stands alone: one that is there and cannot be opened,
sized or read is refused, and the other is still read and judged on its
own content (`efi_ssh_load()`, `kernel/arch/arm64/efi_ssh.c`). Both are
refused, and neither is read, when the install marker
`\slmos\ssh\installing` is there: an install that did not finish may have
left a new key beside an old user file. The install leaves that marker
from the first rename until the renamed files have been read back and
found right; a run that fails earlier, in the marker step, removes the
marker it wrote and leaves one only when that removal or its flush fails
or the marker was an earlier install's
([`ssh.md`](ssh.md#the-host-key-and-users-on-a-jetson) lists the cases).
A refused file is neither
replaced nor partly used: with a refused key sshd does not start (no new
key appears behind the operator's back, which a client could not tell from
an impostor), and with a refused user file nobody can log in. This protects
against damage and mistakes, not against the attacker above.

**After the drive, the SD card or the host directory was out of the
owner's hands:** make a new key and new passwords on the host
(`slmos-ssh-state.py keygen --force`, `passwd`) and install them with
`--ssh-state`. `sshd regenerate-host-key` on the board does not do this:
its key lasts until the next reboot, and the old file is read again.
Overwriting the files does not erase the old bytes from the drive's flash.

**A board with no files** makes a host key at each boot and has no users.
Its boot log says at every boot that the fingerprint changes at every boot.
A client can then check a fingerprint only against `sshd fingerprint` on
the serial console.

### Hardening

DoS resistance is a partial gap. Every wrong-password attempt runs
one scrypt (N=2^15, r=8, p=1, a 32 MB working buffer; its time on the
boards has not been measured), and there's no per-IP rate limit or
connection-rate cap (#896). Slot occupancy is bounded: a
connection that hasn't finished KEX and auth within 60 s
(`SSHD_PREAUTH_TIMEOUT_S`) is dropped, so idle connects can no
longer hold every slot (#1067).

Unknown usernames are rejected without running scrypt, so they
answer faster than a wrong password, by one scrypt's time, and are
distinguishable by timing (the wire response is the same). Equalising that by
running scrypt for unknown users was considered and rejected: each
scrypt needs 32 MB of the 48 MB wolfssl heap, so it would let any
username burn one scrypt and 32 MB per attempt and block concurrent
legitimate logins. It belongs with per-IP backoff, below.

Follow-ups:

- ☐ Per-source-IP failure backoff (1 s after 3 fails, 10 s
      after 10, 60 s after 30 — reset on success or 5 min idle).
- ☐ Connection-rate cap per source IP.
- ✅ Drop a connection after N seconds of stalled auth (60 s
      pre-auth deadline, #1067).
- ☐ Pre-auth memory + CPU ceiling.
- ☐ Run hydra at 100 conn/s for 60 s; confirm a concurrent
      UART shell session stays responsive.
- ☐🎫 Wire a per-session authenticated-user field on
      `shell_session` so `whoami` from inside an SSH session
      returns the actual login name (reports "ssh" for every network
      session, telnet included) — #1401
- ☐🎫 Restrict `adduser`, `passwd` and `deluser` to the serial
      console, or require the current password — #1518

### Entropy audit checklist

Run off-target with a multi-MB capture from `rng read`:

- ☐ `ent` battery (Fourchette / Shannon / chi-squared / mean / pi
      Monte-Carlo / serial correlation). TRNG path expected to pass
      all five; jitter path expected to pass at acceptable margins.
- ☐ NIST SP800-90B IID / non-IID conformance tests. Document
      the chosen entropy estimator and the H_min the source proves.
- ☐ Stuck-state behaviour: cap RDRAND with `cpufreq` lockstep
      to provoke `hw_degrade_events` and confirm the fallback to
      jitter is taken cleanly.

### Constant-time audit

The [constant-time guarantees](#constant-time-guarantees) above hold for
the vendored wolfCrypt version. After each upstream bump, the four
primitives must be inspected again and that section refreshed.

### Interop matrix

Clients that have completed a password login and run the shell:

| Client | Version | Where | Evidence |
|---|---|---|---|
| OpenSSH (Linux) | 9.6p1 (Ubuntu) | QEMU ARM64, main `a81f8838`, 2026-12-13 | interactive login and stdin-fed session; `sshd status` `accepted=2 kex_ok=2 kex_fail=0` ([`ssh.md`](ssh.md#trying-it-in-qemu)) |
| OpenSSH (Linux) | lab host's client (version not recorded) | jetson-nano-2, `eth0` and `usb0`, UEFI-direct | networking smoke test, 3 runs ([`evidence/usb0-1318/raw/smoke-run1.txt`](evidence/usb0-1318/raw/smoke-run1.txt)) |
| OpenSSH (Linux) | 9.x | jetson-nano-1 (kexec-era boot) and pi-5-2, May 2026 | [`ssh.md`](ssh.md#hardware-validation) |

Not tried: OpenSSH on macOS, PuTTY, Windows' OpenSSH client, mobile
clients.

---

*Last updated: 23 December 2026*
