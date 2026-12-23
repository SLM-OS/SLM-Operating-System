#!/usr/bin/env python3
"""No MAC address and no home-directory path in docs/evidence/.

Usage: check-evidence-scrub.py [--root DIR] [PATH...]          check (default)
       check-evidence-scrub.py [--root DIR] --fix [PATH...]    replace them
       check-evidence-scrub.py [--root DIR] --verify REV [-v]  prove a --fix

PATH limits a check or a fix to these files (relative to the root); without it
every file of docs/evidence/ is read that git tracks or would add. A new .log
file is ignored by git, so it is read once `git add -f` has added it.

What is found, and what --fix puts in its place:
  aa:bb:cc:dd:ee:ff, aa-bb-cc-dd-ee-ff      <mac>
  MAC AABBCCDDEEFF, MAC:..., MAC(...        <mac> for the twelve digits
  enxaabbccddeeff, wlxaabbccddeeff          enx<mac>, wlx<mac>
  /home/<user>                              ~
Every MAC address counts, made-up and broadcast ones too, so nobody has to
decide which are real. A longer run of hex pairs (a key fingerprint, a PCI
serial number) is not a MAC address. Files are read as bytes, and the members
of tar and zip archives and the content of .gz, .xz and .bz2 files are read
too.

--fix changes only the bytes found. A tar archive is packed again with every
member's name, order, time, mode and owner. Zip, .gz, .xz and .bz2 files are
not repacked: they are reported and left.

--verify compares every evidence file that differs from REV with its version
there, member by member for a tar archive, and fails if anything but such a
span differs. It walks the two versions side by side and does not use the
search that --fix uses.

Exit status: 0 clean, 1 findings or a failed proof, 2 usage.
"""
import argparse
import bz2
import gzip
import io
import lzma
import os
import re
import subprocess
import sys
import tarfile
import zipfile

EVIDENCE = "docs/evidence"
HEX = b"0123456789abcdefABCDEF"
# Hex digits become 'h' and separators stay, so that a MAC address is a fixed
# string: bytes.find() on it is much faster than a regex over all evidence.
SHAPE = bytes(ord("h") if c in HEX else c if c in b":-" else 0 for c in range(256))
BARE_RE = re.compile(rb"(?i:\bMAC(?: address)?[ :(=]{1,2})([0-9A-Fa-f]{12})(?![0-9A-Za-z])")
IFACE_RE = re.compile(rb"(?<![0-9A-Za-z])(?:enx|wlx)([0-9a-f]{12})(?![0-9A-Za-z])")
HOME_RE = re.compile(rb"/home/[A-Za-z0-9_][A-Za-z0-9_.-]*")
TAR_RE = re.compile(r"\.(tar|tar\.(gz|xz|bz2)|tgz|txz)$")
OPENERS = {".gz": gzip.decompress, ".xz": lzma.decompress, ".bz2": bz2.decompress}


def is_group(data, i):
    """data[i:i+2] is a hex pair that stands alone (not the 'AC' of 'MAC')."""
    return (i >= 0 and i + 2 <= len(data) and data[i] in HEX and data[i + 1] in HEX
            and not data[i - 1:i].isalnum() and not data[i + 2:i + 3].isalnum())


def spans(data):
    """Sorted (start, end, replacement) of everything to remove."""
    found = []
    shape = data.translate(SHAPE)
    for sep in (b":", b"-"):
        needle = sep.join([b"hh"] * 6)
        i = shape.find(needle)
        while i >= 0:
            end = i + 17
            longer = (shape[i - 1:i] == b"h" or shape[end:end + 1] == b"h"
                      or (data[i - 1:i] == sep and is_group(data, i - 3))
                      or (data[end:end + 1] == sep and is_group(data, end + 1)))
            if not longer:
                found.append((i, end, b"<mac>"))
            i = shape.find(needle, i + 1 if longer else end)
    if b"h" * 12 in shape:      # the regexes are slow, and few files need them
        for regex in (BARE_RE, IFACE_RE):
            found += [(m.start(1), m.end(1), b"<mac>") for m in regex.finditer(data)]
    found += [(m.start(), m.end(), b"~") for m in HOME_RE.finditer(data)]
    return sorted(found)


def scrub(data):
    out, pos = [], 0
    for start, end, new in spans(data):
        out += [data[pos:start], new]
        pos = end
    return b"".join(out) + data[pos:]


def contents(name, data):
    """(label, bytes) of a file, or of each member of an archive."""
    if TAR_RE.search(name):
        with tarfile.open(fileobj=io.BytesIO(data)) as tar:
            for m in tar.getmembers():
                yield f"{name}!{m.name}", tar.extractfile(m).read() if m.isfile() else b""
    elif name.endswith(".zip"):
        with zipfile.ZipFile(io.BytesIO(data)) as z:
            for n in z.namelist():
                yield f"{name}!{n}", z.read(n)
    elif os.path.splitext(name)[1] in OPENERS:
        yield f"{name}!", OPENERS[os.path.splitext(name)[1]](data)
    else:
        yield name, data


def repack(data):
    """The tar archive with every member's content scrubbed."""
    with tarfile.open(fileobj=io.BytesIO(data)) as src:
        kind = {b"\x1f\x8b": "gz", b"\xfd7": "xz", b"BZ": "bz2"}.get(data[:2], "")
        out = io.BytesIO()
        with tarfile.open(fileobj=out, mode=f"w:{kind}", format=src.format or tarfile.PAX_FORMAT) as dst:
            for m in src.getmembers():
                if m.isfile():
                    body = scrub(src.extractfile(m).read())
                    m.size = len(body)
                    m.pax_headers.pop("size", None)
                    dst.addfile(m, io.BytesIO(body))
                else:
                    dst.addfile(m)
    return out.getvalue()


def git(root, *args):
    return subprocess.run(["git", "-C", root, *args], check=True, capture_output=True).stdout


def names_z(raw):
    return sorted({os.fsdecode(n) for n in raw.split(b"\0") if n})


def read(root, name):
    with open(os.path.join(root, name), "rb") as f:
        return f.read()


def files(root, paths):
    names = paths or names_z(git(root, "ls-files", "-z", "--cached", "--others",
                                 "--exclude-standard", "--", EVIDENCE))
    # A file deleted but not yet staged, and a symlink, have no content here.
    return [n for n in names if os.path.isfile(os.path.join(root, n))
            and not os.path.islink(os.path.join(root, n))]


def check(root, names):
    bad = 0
    for name in names:
        hits = []
        if spans(os.fsencode(name)):
            hits.append((name, "in the file name"))
        for label, data in contents(name, read(root, name)):
            if label != name and spans(os.fsencode(label)):
                hits.append((label, "in the member name"))
            found = spans(data)
            if found:
                kinds = {"MAC address" if new == b"<mac>" else "home path" for _, _, new in found}
                line = data.count(b"\n", 0, found[0][0]) + 1
                hits.append((label, f"{len(found)} x {' and '.join(sorted(kinds))}, first in line {line}"))
        # The values themselves are not printed: CI logs are public.
        for label, what in hits:
            print(f"{label}: {what}")
        bad += bool(hits)
    if bad:
        print(f"check-evidence-scrub: {bad} file(s) with MAC addresses or home-directory paths. "
              "Replace them with <mac> and ~ before committing: "
              "python3 scripts/check-evidence-scrub.py --fix <file>...")
        return 1
    print(f"check-evidence-scrub: {len(names)} evidence files, no MAC address or home-directory path")
    return 0


def fix(root, names):
    left = changed = 0
    for name in names:
        data = read(root, name)
        dirty = [label for label, body in contents(name, data) if spans(body)]
        if not dirty:
            continue
        if TAR_RE.search(name):
            new = repack(data)
        elif dirty == [name]:
            new = scrub(data)
        else:
            print(f"{name}: compressed, not repacked; scrub the content and pack it again")
            left += 1
            continue
        with open(os.path.join(root, name), "wb") as f:
            f.write(new)
        changed += 1
    print(f"check-evidence-scrub: {changed} file(s) scrubbed, {left} left")
    return 1 if left else 0


MAC_TEXT = re.compile(rb"[0-9A-Fa-f]{2}([:-])(?:[0-9A-Fa-f]{2}\1){4}[0-9A-Fa-f]{2}|[0-9A-Fa-f]{12}")
USER_TEXT = re.compile(rb"/home/[A-Za-z0-9_.-]+")


def compare(old, new):
    """(MAC addresses, home paths) replaced between old and new; ValueError
    with the offset of the first difference that is neither."""
    i = j = macs = homes = 0
    marker = re.compile(rb"<mac>|~")
    while True:
        m = marker.search(new, j)
        stop = m.start() if m else len(new)
        if new[j:stop] != old[i:i + stop - j]:
            raise ValueError(f"differs near byte {i} of the original")
        i += stop - j
        j = stop
        if not m:
            if i != len(old):
                raise ValueError(f"original has {len(old) - i} more bytes")
            return macs, homes
        token = m.group()
        if old.startswith(token, i):    # the marker was in the original
            i += len(token)
        else:
            was = (MAC_TEXT if token == b"<mac>" else USER_TEXT).match(old, i)
            if not was:
                raise ValueError(f"byte {i} of the original is not what {token.decode()} stands for")
            i = was.end()
            macs += token == b"<mac>"
            homes += token == b"~"
        j += len(token)


META = ("name", "mtime", "mode", "type", "uid", "gid", "uname", "gname", "linkname")


def verify(root, rev, verbose):
    failed = total = macs = homes = 0
    names = names_z(git(root, "diff", "--name-only", "--no-renames", "-z", rev, "--", EVIDENCE))
    for name in names:
        try:
            old, new = git(root, "show", f"{rev}:{name}"), read(root, name)
            pairs = [(name, old, new)]
            if TAR_RE.search(name):
                with tarfile.open(fileobj=io.BytesIO(old)) as a, tarfile.open(fileobj=io.BytesIO(new)) as b:
                    am, bm = a.getmembers(), b.getmembers()
                    if [[getattr(m, k) for k in META] for m in am] != [[getattr(m, k) for k in META] for m in bm]:
                        raise ValueError("member names, order, times, modes or owners differ")
                    pairs = [(f"{name}!{x.name}", a.extractfile(x).read(), b.extractfile(y).read())
                             for x, y in zip(am, bm) if x.isfile()]
            for label, before, after in pairs:
                n_mac, n_home = compare(before, after)
                macs, homes, total = macs + n_mac, homes + n_home, total + 1
                if verbose:
                    print(f"OK {label}: {n_mac} MAC, {n_home} home, {len(before)} -> {len(after)} bytes")
        except (ValueError, OSError, subprocess.CalledProcessError, tarfile.TarError) as e:
            print(f"DIFFERS {name}: {e}")
            failed += 1
    print(f"check-evidence-scrub --verify {rev}: {len(names)} changed files ({total} with archive members "
          f"counted singly), {macs} MAC addresses and {homes} home paths replaced, "
          f"{failed} file(s) with any other difference")
    return 1 if failed else 0


def main():
    ap = argparse.ArgumentParser(description="MAC addresses and home paths in docs/evidence")
    ap.add_argument("--root", default=os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
    mode = ap.add_mutually_exclusive_group()
    mode.add_argument("--fix", action="store_true")
    mode.add_argument("--verify", metavar="REV")
    ap.add_argument("-v", "--verbose", action="store_true")
    ap.add_argument("paths", nargs="*")
    args = ap.parse_args()
    if args.verify:
        return verify(args.root, args.verify, args.verbose)
    missing = [p for p in args.paths if not os.path.isfile(os.path.join(args.root, p))]
    if missing:
        ap.error(f"no such file: {' '.join(missing)}")
    names = files(args.root, args.paths)
    if not names:
        print(f"check-evidence-scrub: no files under {EVIDENCE}")
        return 1
    return fix(args.root, names) if args.fix else check(args.root, names)


if __name__ == "__main__":
    sys.exit(main())
