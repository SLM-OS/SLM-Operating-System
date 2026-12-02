#!/usr/bin/env python3
"""c1_capture.py - split an SLM-OS `c8 dump` console capture into the
#25 C1 evidence files (#25, builder C1).

Input: a file holding the output of `c8 dump`, taken either on the
serial console (labctl serial_send capture) or over the TCP shell (raw
bytes from a telnet/nc session to port 23). The command prints sections
between "=== c8:<name> ===" and "=== c8:end rc=<n> ===" markers. The
input is normalised first: telnet IAC negotiation, ANSI escapes, NULs
and CRs are removed, and a shell prompt ("slmos> ") or command echo in
front of a marker is ignored.

Output, in OUTDIR (same names and line formats as the Linux side made by
linux_regs.sh):
  appl.txt, dbi.txt, iatu.txt   "NAME ADDR VALUE" lines, verbatim
  dt_supplies.txt               verbatim
  cfg_rc.hex, cfg_ep.hex        `lspci -xxxx` format: the 4096-byte body
                                SLM-OS printed, re-emitted by the host's
                                `lspci -F` so the header line is lspci's
                                own (pass --pciids to use a specific
                                pci.ids, e.g. the one from the board's
                                Jetson Linux, for identical device names)
  cfg_decoded_rc.txt, cfg_decoded_ep.txt   decode_cfg.py on the above

A section whose end marker reports rc != 0 (refused: not powered / link
down) is not written, and the script exits 1 naming it.

Usage: c1_capture.py <capture.txt> <outdir> [--pciids FILE] [--domain 0008]
"""
import os
import re
import subprocess
import sys
import tempfile

SECTIONS = ["appl", "dbi", "iatu", "cfg_rc", "cfg_ep", "dt_supplies"]
FILES = {"appl": "appl.txt", "dbi": "dbi.txt", "iatu": "iatu.txt",
         "dt_supplies": "dt_supplies.txt"}
BDF = {"cfg_rc": "00:00.0", "cfg_ep": "01:00.0"}


IAC = 0xFF


def strip_telnet(data):
    """Remove telnet IAC sequences (RFC 854/855) from raw TCP-shell bytes."""
    out = bytearray()
    i, n = 0, len(data)
    while i < n:
        c = data[i]
        if c != IAC:
            out.append(c)
            i += 1
            continue
        if i + 1 >= n:
            break
        cmd = data[i + 1]
        if cmd == IAC:                      # escaped 0xFF data byte
            out.append(IAC)
            i += 2
        elif cmd in (251, 252, 253, 254):   # WILL WONT DO DONT <opt>
            i += 3
        elif cmd == 250:                    # SB ... IAC SE
            j = data.find(bytes([IAC, 240]), i + 2)
            i = n if j < 0 else j + 2
        else:
            i += 2
    return bytes(out)


ANSI = re.compile(r"\x1b\[[0-9;?]*[A-Za-z]")


def normalise(data):
    """Bytes from a serial or TCP-shell capture -> clean text lines."""
    text = strip_telnet(data).decode("utf-8", errors="replace")
    text = ANSI.sub("", text).replace("\x00", "")
    return [ln.replace("\r", "") for ln in text.split("\n")]


def split(lines):
    if isinstance(lines, str):
        lines = normalise(lines.encode("utf-8"))
    out, cur, buf = {}, None, []
    # A marker may follow a prompt or echo on the same line (TCP shell).
    start = re.compile(r"(?:^|.*\s)=== c8:(\w+) ===\s*$")
    end = re.compile(r"(?:^|.*\s)=== c8:end rc=(-?\d+) ===\s*$")
    for line in lines:
        m = end.match(line)
        if m and cur is not None:
            out[cur] = (int(m.group(1)), buf)
            cur, buf = None, []
            continue
        m = start.match(line)
        if m:
            cur, buf = m.group(1), []
            continue
        if cur is not None:
            buf.append(line)
    return out


def main(argv):
    args = argv[1:]
    pciids, domain = None, "0008"
    if "--pciids" in args:
        i = args.index("--pciids")
        pciids = args[i + 1]
        del args[i:i + 2]
    if "--domain" in args:
        i = args.index("--domain")
        domain = args[i + 1]
        del args[i:i + 2]
    if len(args) != 2:
        print(__doc__.strip().splitlines()[-1], file=sys.stderr)
        return 2
    cap, outdir = args
    with open(cap, "rb") as f:
        secs = split(normalise(f.read()))
    os.makedirs(outdir, exist_ok=True)
    tools = os.path.dirname(os.path.abspath(__file__))
    bad = []
    for name in SECTIONS:
        if name not in secs:
            bad.append(f"{name}: missing")
            continue
        rc, lines = secs[name]
        if rc != 0:
            bad.append(f"{name}: rc={rc}")
            continue
        if name in FILES:
            with open(os.path.join(outdir, FILES[name]), "w") as f:
                f.write("\n".join(lines) + "\n")
            continue
        rows = [ln for ln in lines if re.match(r"^[0-9a-f]{2,3}:( [0-9a-f]{2}){16}$", ln)]
        if len(rows) != 256:
            bad.append(f"{name}: {len(rows)} rows, expected 256")
            continue
        with tempfile.NamedTemporaryFile("w", suffix=".hex", delete=False) as t:
            t.write(f"{domain}:{BDF[name]} dump\n" + "\n".join(rows) + "\n\n")
            tmp = t.name
        cmd = ["lspci", "-F", tmp, "-xxxx"]
        if pciids:
            cmd += ["-i", pciids]
        res = subprocess.run(cmd, capture_output=True, text=True, check=False)
        os.unlink(tmp)
        if res.returncode != 0:
            bad.append(f"{name}: lspci failed: {res.stderr.strip()}")
            continue
        hexpath = os.path.join(outdir, name + ".hex")
        with open(hexpath, "w") as f:
            f.write(res.stdout)
        dec = subprocess.run([sys.executable, "-I", os.path.join(tools, "decode_cfg.py"), hexpath],
                             capture_output=True, text=True, check=False)
        with open(os.path.join(outdir, "cfg_decoded_" + name[4:] + ".txt"), "w") as f:
            f.write(dec.stdout)
    for b in bad:
        print("c1_capture:", b, file=sys.stderr)
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
