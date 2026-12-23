#!/usr/bin/env python3
"""Anonymize a #25 evidence bundle for the blind critic.

Usage: scrub.py <bundle_dir> <out_dir> [--map out_map.json]

Copies every text file under <bundle_dir> to <out_dir>, replacing strings that
identify the OS or the lab: driver and OS names, kernel banners, shell prompts,
hostnames, MAC and IPv4 addresses, absolute kernel virtual addresses, and
kernel-relative "[ 12.345]" timestamps' prefixes. Binary files are skipped.
Both sides go through the same rules, so formatting stays identical.

The token map (original -> token) is written only with --map, and must never
be shown to the critic.
"""
import json
import os
import re
import sys

WORD_RULES = [
    # OS / driver / product identity
    (r"(?i)\bslm[-_ ]?os\b", "OS"),
    (r"(?i)\bslmos\b", "OS"),
    (r"(?i)\blinux\b", "OS"),
    (r"(?i)\bl4t\b", "OS"),
    (r"(?i)\bubuntu\b", "OS"),
    (r"(?i)\btegra(?:194|234)?[-_]pcie\b", "pcie-drv"),
    (r"(?i)\bpcie[-_]tegra194\b", "pcie-drv"),
    (r"(?i)\bdw[-_]?pcie\b", "pcie-drv"),
    (r"(?i)\br81[0-9]{2}\b", "nic-drv"),
    (r"(?i)\beth_rtl8169\b", "nic-drv"),
    (r"(?im)^\s*Kernel (?:driver in use|modules):.*$", ""),
    (r"(?i)\btegra\w*", "soc-x"),
    (r"(?i)\blwip_\w+", "STACK_OPT"),
    (r"(?i)\blwip\b", "ipstack"),
    (r"(?i)\bnetworkmanager\b", "netmgr"),
    (r"(?i)\bdhclient\b", "netmgr"),
    (r"(?i)\bsystemd(?:-\w+)?\b", "init"),
    (r"(?i)\bjournalctl\b", "log"),
    (r"(?i)\bdmesg\b", "log"),
    (r"(?i)\bbusybox\b", "tool"),
    (r"(?i)\bdevmem2?\b", "tool"),
    (r"(?i)\b\d+\.\d+\.\d+-tegra\b", "KVER"),
    (r"(?i)\bgradient-desktop\b", "HOST"),
    (r"(?i)\bjetson-nano-\d\b", "DUT"),
    (r"(?i)\bpi-5-\d\b", "SERVER"),
    (r"(?i)\btest-pc\b", "SERVER"),
    # interface names
    (r"\benP8p1s0\b", "if0"),
    (r"\benx[0-9a-f]{12}\b", "if1"),
    (r"\bwlP1p1s0\b", "if2"),
    (r"\bsl\d\b", "if0"),
    (r"\beth\d\b", "if0"),
    # prompts and banners
    (r"slmos>\s?", "> "),
    (r"root@[\w.-]+:[^#\n]*#\s?", "> "),
    (r"(?im)^.*Debug Shell.*$", ""),
    (r"(?i)Welcome to [^\n]*", ""),
]

MAC_RE = re.compile(r"\b(?:[0-9A-Fa-f]{2}[:-]){5}[0-9A-Fa-f]{2}\b")
MAC_BARE_RE = re.compile(r"\b3C6D66[0-9A-F]{6}\b", re.I)
IP_RE = re.compile(r"\b(?:\d{1,3}\.){3}\d{1,3}\b")
KVA_RE = re.compile(r"\b0xffff[0-9a-f]{12}\b", re.I)


class Tokens:
    def __init__(self):
        self.map = {}
        self.counts = {}

    def get(self, kind, value):
        key = (kind, value.lower())
        if key not in self.map:
            n = self.counts.get(kind, 0) + 1
            self.counts[kind] = n
            self.map[key] = "%s_%d" % (kind, n)
        return self.map[key]


def scrub_text(text, tok):
    for pat, rep in WORD_RULES:
        text = re.sub(pat, rep, text)
    text = MAC_RE.sub(lambda m: tok.get("MAC", m.group(0)), text)
    text = MAC_BARE_RE.sub(lambda m: tok.get("MAC", m.group(0)), text)

    def ip(m):
        s = m.group(0)
        if s.startswith(("0.", "255.")) or s.count(".") != 3:
            return s
        if any(int(o) > 255 for o in s.split(".")):
            return s
        return tok.get("IP", s)

    text = IP_RE.sub(ip, text)
    text = KVA_RE.sub("0xKVA", text)
    return text


def is_text(path):
    with open(path, "rb") as f:
        chunk = f.read(4096)
    return b"\0" not in chunk


def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    src, dst = sys.argv[1], sys.argv[2]
    map_path = None
    if "--map" in sys.argv:
        map_path = sys.argv[sys.argv.index("--map") + 1]
    tok = Tokens()
    for root, _dirs, files in os.walk(src):
        for name in sorted(files):
            p = os.path.join(root, name)
            rel = os.path.relpath(p, src)
            if not is_text(p):
                continue
            out = os.path.join(dst, scrub_text(rel, tok))
            os.makedirs(os.path.dirname(out), exist_ok=True)
            with open(p, encoding="utf-8", errors="replace") as f:
                data = f.read()
            with open(out, "w", encoding="utf-8") as f:
                f.write(scrub_text(data, tok))
    if map_path:
        with open(map_path, "w") as f:
            json.dump({"%s:%s" % k: v for k, v in tok.map.items()}, f, indent=1)


if __name__ == "__main__":
    main()
