#!/usr/bin/env python3
"""slmos-ssh-state.py - make the SSH host key and user file a Jetson boots with (#1400).

A UEFI-direct boot (Jetson) has no storage driver at run time, so sshd's
host key and user file cannot live on /mnt/files there (a RAM disk). The
EFI stub reads them from the boot partition instead:

    \\slmos\\ssh\\host_ed25519_key
    \\slmos\\ssh\\passwd

This tool makes and edits those two files in a directory on the host;
`scripts/jetson-uefi-deploy.sh --ssh-state <board-ip> <dir>` writes them
to the board's NVMe ESP. SLM-OS never writes them: `adduser`, `passwd`,
`deluser` and `sshd regenerate-host-key` on the board last until the next
reboot, and a lasting change is made here and deployed.

Usage:
    slmos-ssh-state.py keygen  <dir> [--force]
    slmos-ssh-state.py adduser <dir> <name> [--password-file FILE]
    slmos-ssh-state.py passwd  <dir> <name> [--password-file FILE]
    slmos-ssh-state.py deluser <dir> <name>
    slmos-ssh-state.py show    <dir>
    slmos-ssh-state.py check   <file>...

  keygen   new Ed25519 host key (ssh-keygen makes it); prints its
           fingerprint. Refuses to replace an existing key without --force:
           clients that have the old fingerprint will see a changed host.
  adduser  add a user; the password is asked for twice, or read from the
           first line of FILE. passwd changes one, deluser removes one.
  show     the host key's fingerprint and the user names. Never the
           private key or a password hash.
  check    verify files (envelope, checksum, content) the way the kernel
           does at boot; exit 1 if any would be refused.

check and show also flag (WARNING: WEAK_HASH, exit status unchanged) every
user whose scrypt cost is below N=15. Only the two test variables make
such a line: SLMOS_SSH_STATE_TEST_LOG2N (a lower cost) and
SLMOS_SSH_STATE_TEST_SALT (a fixed salt) are for the host tests, and
adduser and passwd print a warning whenever one takes effect.

One run at a time: nothing locks <dir>. adduser, passwd and deluser read
the user file, change it and replace it whole, so of two runs on one
directory at the same moment one change is lost (a file lock is #1924).
The same holds for the deploy script's --ssh-state on one board.

The directory holds a private key and password hashes: a new one is
created with mode 0700 and the files with 0600. An existing directory that
group or others can enter is refused by every command that writes there
(its mode is not changed for it). Keep it out of git. What someone with
the files, the drive or root on the board's SD Linux can do is in
docs/security.md ("SSH host key and user file on the Jetson").

File format (kernel/include/boot_ssh.h), little-endian:
    0   8  magic "SLMSSH1\\0"
    8   4  kind: 1 host key, 2 user file
    12  4  payload length
    16  32 SHA-256 over bytes 0..15 and the payload
    48  n  payload: the 32-byte seed and 32-byte public key, or the
           passwd text (name:$scrypt$N=15,r=8,p=1$salt$hash:0:/ per line)
The checksum finds damage; it is not a signature.

Exit status: 0 done; 1 a file is missing, damaged or would be refused, or
the request cannot be met (user exists, file full); 2 usage.
"""

import argparse
import base64
import getpass
import hashlib
import os
import re
import stat
import struct
import subprocess
import sys
import tempfile

MAGIC = b"SLMSSH1\0"
HDR_LEN = 48
KIND_HOST_KEY = 1
KIND_PASSWD = 2
KEY_PAYLOAD_LEN = 64
PASSWD_PAYLOAD_MAX = 2303       # BOOT_SSH_PASSWD_PAYLOAD_MAX
KEY_NAME = "host_ed25519_key"
PASSWD_NAME = "passwd"

# kernel/net/ssh/passwd.h
MAX_USERNAME = 32
MAX_PASSWORD = 128
SALT_LEN = 16
HASH_LEN = 32
SCRYPT_LOG2_N = 15
SCRYPT_R = 8
SCRYPT_P = 1
MAX_LINE = MAX_USERNAME + 256   # MAX_LINE_LEN in passwd.c

# The cost part of a line, exactly as parse_line() in passwd.c takes it and
# format_line() writes it: each field once, in this order, one comma
# between them, each number in its one decimal spelling (1 to 3 digits,
# PASSWD_COST_DIGITS_MAX, no leading zero), nothing else. One grammar on
# both sides (#1400 review C5; no leading zero: round 3, C6): a file this
# tool passes is one the kernel takes, and the reverse.
_COST_NUM = r"(0|[1-9][0-9]{0,2})"
COST_RE = re.compile(r"N=%s,r=%s,p=%s" % (_COST_NUM, _COST_NUM, _COST_NUM))

# Ed25519 (RFC 8032), only as far as "public key of a seed": the kernel
# refuses a host key whose public half does not belong to its private half
# (key_halves_match() in host_key.c), so check has to see that too.
_ED_P = 2**255 - 19
_ED_D = -121665 * pow(121666, _ED_P - 2, _ED_P) % _ED_P
_ED_GY = 4 * pow(5, _ED_P - 2, _ED_P) % _ED_P
_ED_GX = 15112221349535400772501151409588531511454012693041857206046113283949847762202


def _ed_add(a, b):
    p = _ED_P
    e = (a[1] - a[0]) * (b[1] - b[0]) % p
    f = (a[1] + a[0]) * (b[1] + b[0]) % p
    g = 2 * a[3] * b[3] * _ED_D % p
    h = 2 * a[2] * b[2] % p
    return ((f - e) * (h - g) % p, (h + g) * (f + e) % p,
            (h - g) * (h + g) % p, (f - e) * (f + e) % p)


def ed25519_public(seed):
    """The 32-byte public key of a 32-byte Ed25519 seed."""
    digest = hashlib.sha512(seed).digest()
    scalar = int.from_bytes(digest[:32], "little")
    scalar &= (1 << 254) - 8
    scalar |= 1 << 254
    point = (0, 1, 1, 0)
    base = (_ED_GX, _ED_GY, 1, _ED_GX * _ED_GY % _ED_P)
    while scalar:
        if scalar & 1:
            point = _ed_add(point, base)
        base = _ed_add(base, base)
        scalar >>= 1
    zinv = pow(point[2], _ED_P - 2, _ED_P)
    x = point[0] * zinv % _ED_P
    y = point[1] * zinv % _ED_P
    return (y | ((x & 1) << 255)).to_bytes(32, "little")


class Refused(Exception):
    """A file the kernel would refuse, or a request that cannot be met."""


def b64(data):
    return base64.b64encode(data).decode("ascii").rstrip("=")


def unb64(text):
    if not text or any(c not in
                       "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/"
                       for c in text):
        raise ValueError("not base64")
    return base64.b64decode(text + "=" * (-len(text) % 4))


def wrap(kind, payload):
    head = MAGIC + struct.pack("<II", kind, len(payload))
    return head + hashlib.sha256(head + payload).digest() + payload


def unwrap(data, kind):
    """The payload of one file, or Refused with the kernel's reason."""
    file_max = HDR_LEN + (KEY_PAYLOAD_LEN if kind == KIND_HOST_KEY else PASSWD_PAYLOAD_MAX)
    if len(data) > file_max:
        raise Refused("larger than the bound for this file (%d bytes)" % file_max)
    if len(data) < HDR_LEN:
        raise Refused("shorter than its 48-byte header (truncated)")
    if data[:8] != MAGIC:
        raise Refused("not an SLM-OS SSH state file (bad magic)")
    got_kind, length = struct.unpack("<II", data[8:16])
    if got_kind != kind:
        raise Refused("a file of the other kind")
    if length != len(data) - HDR_LEN:
        raise Refused("its header length and its size disagree (truncated or extended)")
    if kind == KIND_HOST_KEY and length != KEY_PAYLOAD_LEN:
        raise Refused("its payload length is not allowed for this file")
    if kind == KIND_PASSWD and not 0 < length <= PASSWD_PAYLOAD_MAX:
        raise Refused("its payload length is not allowed for this file")
    payload = data[HDR_LEN:]
    if hashlib.sha256(data[:16] + payload).digest() != data[16:48]:
        raise Refused("SHA-256 mismatch (damaged)")
    return payload


def fingerprint(pub):
    blob = struct.pack(">I", 11) + b"ssh-ed25519" + struct.pack(">I", 32) + pub
    return "SHA256:" + b64(hashlib.sha256(blob).digest())


def name_ok(name):
    """The user-name grammar of a user file, in bytes: 1 to 32 bytes, no
    ':' (it ends the name), no byte below 0x20 and no 0x7F (control
    characters), and the first byte is not '#' (the line would be a
    comment). Bytes 0x80 to 0xFF are allowed and not interpreted: the file
    has no character encoding, and a name's length is counted in bytes.
    `name` is a str with one character per byte (Latin-1).
    boot_pw_name_ok() in kernel/net/ssh/passwd.c is the same rule, and
    the two tests hold the same names (review round 2, C6)."""
    return (0 < len(name) <= MAX_USERNAME and not name.startswith("#")
            and all(c != ":" and ord(c) >= 0x20 and ord(c) != 0x7F for c in name))


def name_text(name):
    """A name for printing: its bytes, those outside ASCII as \\xNN."""
    return name.encode("latin-1").decode("ascii", "backslashreplace")


def parse_passwd(text):
    """[(name, line)] for every entry; Refused as the kernel refuses.
    Names and lines are str with one character per byte (Latin-1): the
    kernel reads bytes, so no line is refused for its encoding."""
    if b"\0" in text:
        raise Refused("the user file holds a NUL byte")
    entries = []
    for number, raw in enumerate(text.split(b"\n"), 1):
        if not raw or raw.startswith(b"#"):
            continue
        try:
            line = raw.decode("latin-1")
            if len(line) > MAX_LINE:
                raise ValueError("too long")
            name, rest = line.split(":", 1)
            if not name_ok(name):
                raise ValueError("name")
            if not rest.startswith("$scrypt$"):
                raise ValueError("not scrypt")
            params, salt, tail = rest[len("$scrypt$"):].split("$", 2)
            cost = COST_RE.fullmatch(params)
            if cost is None:
                raise ValueError("cost")
            log2_n, r, p = (int(v) for v in cost.groups())
            if not 0 < log2_n <= SCRYPT_LOG2_N or r != SCRYPT_R or p != SCRYPT_P:
                raise ValueError("cost")
            if len(unb64(salt)) != SALT_LEN:
                raise ValueError("salt")
            if len(unb64(tail.split(":", 1)[0])) != HASH_LEN:
                raise ValueError("hash")
        except (ValueError, KeyError):
            raise Refused("line %d is not a usable entry" % number) from None
        if any(name == n for n, _ in entries):
            raise Refused("line %d is not a usable entry (the name is there twice)" % number)
        entries.append((name, line))
    return entries


def check_file(path, kind):
    """(description, payload) for a good file; Refused otherwise."""
    with open(path, "rb") as f:
        payload = unwrap(f.read(HDR_LEN + PASSWD_PAYLOAD_MAX + 1), kind)
    if kind == KIND_HOST_KEY:
        if ed25519_public(payload[:32]) != payload[32:]:
            raise Refused("its public half does not belong to its private half")
        return "host key, fingerprint " + fingerprint(payload[32:]), payload
    entries = parse_passwd(payload)
    names = [name_text(n) for n, _ in entries]
    text = "user file, %d user(s): %s" % (len(names), ", ".join(names) or "-")
    weak = weak_users(entries)
    if weak:
        text += ("; WARNING: WEAK_HASH: %d user(s) with a scrypt cost below N=%d, which only a "
                 "test hook makes (quick to guess from the file): %s"
                 % (len(weak), SCRYPT_LOG2_N, ", ".join(weak)))
    return text, payload


def weak_users(entries):
    """The names (for printing) of the entries whose scrypt cost is below
    the one this tool and the kernel write. The boot accepts such a line,
    so `check` and `show` pass it, with a warning (review round 4, S1)."""
    weak = []
    for name, line in entries:
        cost = COST_RE.fullmatch(line.split(":", 1)[1][len("$scrypt$"):].split("$", 1)[0])
        if int(cost.group(1)) < SCRYPT_LOG2_N:
            weak.append(name_text(name))
    return weak


def write_private(path, data):
    """Replace `path` with `data`, mode 0600, old file or new file whole."""
    fd, tmp = tempfile.mkstemp(dir=os.path.dirname(path), prefix=".tmp-")
    try:
        with os.fdopen(fd, "wb") as f:
            os.fchmod(f.fileno(), 0o600)
            f.write(data)
            f.flush()
            os.fsync(f.fileno())
        os.replace(tmp, path)
    except BaseException:
        if os.path.exists(tmp):
            os.unlink(tmp)
        raise


def state_dir(path, create, private=True):
    """The state directory. `private`: the command writes key or hash
    material there, so the directory must be closed to other users. A new
    one is made 0700; an existing one is checked, not changed (makedirs
    leaves an existing directory's mode alone)."""
    if create:
        os.makedirs(path, mode=0o700, exist_ok=True)
    if not os.path.isdir(path):
        raise Refused("%s is not a directory (keygen or adduser creates it)" % path)
    mode = stat.S_IMODE(os.stat(path).st_mode)
    if private and mode & 0o077:
        raise Refused("%s is open to other users (mode %04o): it holds a private "
                      "key and password hashes; chmod 700 it first" % (path, mode))
    return path


def openssh_ed25519_pair(pem):
    """seed + public key from an unencrypted OpenSSH ed25519 private key file."""
    body = b"".join(l for l in pem.splitlines() if not l.startswith(b"-----"))
    raw = base64.b64decode(body)
    if not raw.startswith(b"openssh-key-v1\0"):
        raise Refused("ssh-keygen did not write an openssh-key-v1 file")
    pos = len(b"openssh-key-v1\0")

    def string():
        nonlocal pos
        (n,) = struct.unpack(">I", raw[pos:pos + 4])
        pos += 4
        out = raw[pos:pos + n]
        if len(out) != n:
            raise Refused("ssh-keygen's key file is cut short")
        pos += n
        return out

    if string() != b"none" or string() != b"none":
        raise Refused("ssh-keygen's key file is encrypted")
    string()                                        # kdf options
    (nkeys,) = struct.unpack(">I", raw[pos:pos + 4])
    pos += 4
    if nkeys != 1:
        raise Refused("ssh-keygen's key file holds %d keys" % nkeys)
    string()                                        # public key blob
    private = string()
    raw, pos = private, 8                           # two check words
    if string() != b"ssh-ed25519":
        raise Refused("ssh-keygen's key is not ed25519")
    pub = string()
    priv = string()
    if len(pub) != 32 or len(priv) != 64 or priv[32:] != pub:
        raise Refused("ssh-keygen's key has an unexpected layout")
    return priv[:32] + pub


def cmd_keygen(args):
    d = state_dir(args.dir, create=True)
    path = os.path.join(d, KEY_NAME)
    if os.path.exists(path) and not args.force:
        raise Refused("%s exists; --force replaces it (clients that know the old "
                      "fingerprint will see a changed host key)" % path)
    with tempfile.TemporaryDirectory(dir=d, prefix=".keygen-") as tmp:
        key = os.path.join(tmp, "k")
        subprocess.run(["ssh-keygen", "-q", "-t", "ed25519", "-N", "", "-C", "SLM-OS",
                        "-f", key], check=True, stdin=subprocess.DEVNULL)
        with open(key, "rb") as f:
            pair = openssh_ed25519_pair(f.read())
    write_private(path, wrap(KIND_HOST_KEY, pair))
    print("host key written to %s" % path)
    print("fingerprint %s" % fingerprint(pair[32:]))
    return 0


def read_password(args):
    if args.password_file:
        with open(args.password_file, "rb") as f:
            pw = f.readline().rstrip(b"\r\n")
    else:
        first = getpass.getpass("password for %s: " % args.name)
        if getpass.getpass("again: ") != first:
            raise Refused("the two passwords differ")
        pw = first.encode("utf-8")
    if not 0 < len(pw) <= MAX_PASSWORD or b"\0" in pw:
        raise Refused("a password is 1 to %d bytes, without NUL" % MAX_PASSWORD)
    return pw


def passwd_line(name, password):
    # Test hooks (scripts/tests/test-slmos-ssh-state.sh): a fixed salt and a
    # low cost make the output reproducible and quick. Never set otherwise:
    # each one that takes effect is announced on stderr, so a variable left
    # in a shell cannot weaken a real user file unnoticed.
    salt_hex = os.environ.get("SLMOS_SSH_STATE_TEST_SALT")
    try:
        salt = bytes.fromhex(salt_hex) if salt_hex else os.urandom(SALT_LEN)
        log2_n = int(os.environ.get("SLMOS_SSH_STATE_TEST_LOG2N") or SCRYPT_LOG2_N)
    except ValueError:
        raise Refused("bad test salt or cost") from None
    if len(salt) != SALT_LEN or not 0 < log2_n <= SCRYPT_LOG2_N:
        raise Refused("bad test salt or cost")
    if salt_hex:
        print("slmos-ssh-state: WARNING: SLMOS_SSH_STATE_TEST_SALT is set: the hash of %s "
              "is made with that fixed salt, not a random one (test hook; not for a "
              "board in use)" % name, file=sys.stderr)
    if log2_n != SCRYPT_LOG2_N:
        print("slmos-ssh-state: WARNING: SLMOS_SSH_STATE_TEST_LOG2N is set: the hash of %s "
              "is made with scrypt N=%d, not N=%d, and is quick to guess from the file "
              "(test hook; not for a board in use)" % (name, log2_n, SCRYPT_LOG2_N),
              file=sys.stderr)
    digest = hashlib.scrypt(password, salt=salt, n=1 << log2_n, r=SCRYPT_R, p=SCRYPT_P,
                            maxmem=256 * 1024 * 1024, dklen=HASH_LEN)
    return "%s:$scrypt$N=%d,r=%d,p=%d$%s$%s:0:/" % (
        name, log2_n, SCRYPT_R, SCRYPT_P, b64(salt), b64(digest))


def load_users(d):
    path = os.path.join(d, PASSWD_NAME)
    if not os.path.exists(path):
        return path, []
    _, payload = check_file(path, KIND_PASSWD)
    return path, parse_passwd(payload)


def store_users(path, entries):
    if not entries:
        if os.path.exists(path):
            os.unlink(path)
        print("no users left: %s removed" % path)
        return
    text = "".join(line + "\n" for _, line in entries).encode("latin-1")
    if len(text) > PASSWD_PAYLOAD_MAX:
        raise Refused("the user file would be %d bytes; the kernel reads at most %d"
                      % (len(text), PASSWD_PAYLOAD_MAX))
    write_private(path, wrap(KIND_PASSWD, text))
    print("%d user(s) in %s: %s" % (len(entries), path,
                                    ", ".join(name_text(n) for n, _ in entries)))


def valid_name(name):
    """A name this tool makes: a subset of what a user file may hold
    (name_ok), plain enough to type on any console."""
    if not 0 < len(name) <= MAX_USERNAME or any(
            not (c.isascii() and (c.isalnum() or c in "._-")) for c in name):
        raise Refused("a user name is 1 to %d characters from A-Z a-z 0-9 . _ -"
                      % MAX_USERNAME)


def cmd_adduser(args):
    valid_name(args.name)
    path, entries = load_users(state_dir(args.dir, create=True))
    if any(n == args.name for n, _ in entries):
        raise Refused("user %s exists (passwd changes the password)" % args.name)
    entries.append((args.name, passwd_line(args.name, read_password(args))))
    store_users(path, entries)
    return 0


def cmd_passwd(args):
    valid_name(args.name)
    path, entries = load_users(state_dir(args.dir, create=False))
    if not any(n == args.name for n, _ in entries):
        raise Refused("no user %s" % args.name)
    line = passwd_line(args.name, read_password(args))
    store_users(path, [(n, line if n == args.name else l) for n, l in entries])
    return 0


def cmd_deluser(args):
    path, entries = load_users(state_dir(args.dir, create=False))
    # Any name the file holds can be removed, also one this tool would not
    # make: compare the argument's bytes with the file's.
    name = os.fsencode(args.name).decode("latin-1")
    if not any(n == name for n, _ in entries):
        raise Refused("no user %s" % name_text(name))
    store_users(path, [(n, l) for n, l in entries if n != name])
    return 0


def cmd_show(args):
    d = state_dir(args.dir, create=False, private=False)
    bad = 0
    for name, kind in ((KEY_NAME, KIND_HOST_KEY), (PASSWD_NAME, KIND_PASSWD)):
        path = os.path.join(d, name)
        if not os.path.exists(path):
            print("%-16s absent" % name)
            continue
        try:
            print("%-16s %s" % (name, check_file(path, kind)[0]))
        except Refused as e:
            print("%-16s REFUSED: %s" % (name, e))
            bad = 1
    return bad


def cmd_check(args):
    bad = 0
    for path in args.files:
        base = os.path.basename(path)
        kind = {KEY_NAME: KIND_HOST_KEY, PASSWD_NAME: KIND_PASSWD}.get(base)
        try:
            if kind is None:
                raise Refused("its name is neither %s nor %s" % (KEY_NAME, PASSWD_NAME))
            print("%s: ok, %s" % (path, check_file(path, kind)[0]))
        except (Refused, OSError) as e:
            print("%s: REFUSED: %s" % (path, e))
            bad = 1
    return bad


def main():
    ap = argparse.ArgumentParser(
        description="Make the SSH host key and user file a Jetson boots with (#1400).")
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("keygen")
    p.add_argument("dir")
    p.add_argument("--force", action="store_true")
    p.set_defaults(fn=cmd_keygen)
    for name, fn in (("adduser", cmd_adduser), ("passwd", cmd_passwd)):
        p = sub.add_parser(name)
        p.add_argument("dir")
        p.add_argument("name")
        p.add_argument("--password-file")
        p.set_defaults(fn=fn)
    p = sub.add_parser("deluser")
    p.add_argument("dir")
    p.add_argument("name")
    p.set_defaults(fn=cmd_deluser)
    p = sub.add_parser("show")
    p.add_argument("dir")
    p.set_defaults(fn=cmd_show)
    p = sub.add_parser("check")
    p.add_argument("files", nargs="+")
    p.set_defaults(fn=cmd_check)
    args = ap.parse_args()
    try:
        return args.fn(args)
    except Refused as e:
        print("slmos-ssh-state: %s" % e, file=sys.stderr)
        return 1
    except (OSError, subprocess.CalledProcessError) as e:
        print("slmos-ssh-state: %s" % e, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
