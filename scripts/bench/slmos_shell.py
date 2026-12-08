#!/usr/bin/env python3
"""Run SLM-OS shell commands over the telnetd TCP shell (port 2323) and log them.

usage: slmos_shell.py <ip> <outfile> <timeout_s> <cmd> [<cmd> ...]
       slmos_shell.py <ip> <outfile> <timeout_s> -f <cmdfile>

A cmd of the form @prompt:<file>[:<max>] sends
    slm prompt 0 --raw --max <max> "<file contents, \\n-escaped>"
(default max 256). The line must fit the kernel's SHELL_MAX_LINE (32768 bytes,
kernel/include/config.h) with headroom; bench_prompts.py also writes chunk
files for a chunked fallback.
A cmd of the form @sleep:<s> pauses on the host.

Appends one block per command to <outfile>:
    ===== <UTC time> cmd: <cmd, prompts abbreviated to their file name>
    <everything received until the next slmos> prompt, or the timeout>
    ===== end (<bytes> B, <secs> s, prompt|TIMEOUT)
Telnet IAC sequences are stripped (no negotiation is answered). Exit 1 if any
command timed out. Adapted from the sunset-entry K4 helper (#1352).
"""
import socket
import sys
import time

SHELL_MAX_LINE = 32768 - 64  # kernel/include/config.h SHELL_MAX_LINE, less headroom


def strip_iac(b: bytes) -> bytes:
    o, i = bytearray(), 0
    while i < len(b):
        if b[i] == 0xFF and i + 1 < len(b):
            if b[i + 1] in (0xFB, 0xFC, 0xFD, 0xFE) and i + 2 < len(b):
                i += 3
                continue
            if b[i + 1] == 0xFF:
                o.append(0xFF)
                i += 2
                continue
            i += 2
            continue
        o.append(b[i])
        i += 1
    return bytes(o)


def expand(c: str):
    """Return (wire_command, log_label) or ('@sleep', secs)."""
    if c.startswith('@sleep:'):
        return '@sleep', float(c.split(':', 1)[1])
    if c.startswith('@prompt:'):
        parts = c.split(':')
        path, mx = parts[1], (parts[2] if len(parts) > 2 else '256')
        text = open(path, encoding='utf-8').read()
        text = text.replace('\\', '\\\\').replace('\n', '\\n').replace('"', '\\"')
        wire = f'slm prompt 0 --raw --max {mx} "{text}"'
        if len(wire.encode()) + 2 > SHELL_MAX_LINE:
            raise SystemExit(f'{path}: {len(wire)} bytes, over the {SHELL_MAX_LINE}-byte shell line')
        return wire, f'slm prompt 0 --raw --max {mx} @{path}'
    return c, c


def main() -> int:
    ip, out, tmo = sys.argv[1], sys.argv[2], float(sys.argv[3])
    args = sys.argv[4:]
    if args and args[0] == '-f':
        args = [ln.rstrip('\n') for ln in open(args[1]) if ln.strip() and not ln.startswith('#')]
    s = socket.create_connection((ip, 2323), timeout=10)
    s.settimeout(0.3)

    def read_until_prompt(limit):
        buf, t0 = b'', time.time()
        while time.time() - t0 < limit:
            try:
                d = s.recv(65536)
                if not d:
                    break
                buf += d
                if strip_iac(buf).rstrip().endswith(b'slmos>'):
                    return buf, True, time.time() - t0
            except socket.timeout:
                pass
        return buf, False, time.time() - t0

    read_until_prompt(10)
    bad = 0
    with open(out, 'a') as f:
        for c in args:
            wire, label = expand(c)
            if wire == '@sleep':
                time.sleep(label)
                continue
            f.write(f'===== {time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime())} cmd: {label}\n')
            s.sendall(wire.encode() + b'\r\n')
            buf, ok, dt = read_until_prompt(tmo)
            txt = strip_iac(buf).decode('utf-8', 'replace').replace('\r', '')
            f.write(txt + ('' if txt.endswith('\n') else '\n'))
            f.write(f'===== end ({len(buf)} B, {dt:.1f} s, {"prompt" if ok else "TIMEOUT"})\n')
            f.flush()
            print(f'{label[:70]!r}: {len(buf)} B, {dt:.1f} s, {"prompt" if ok else "TIMEOUT"}', flush=True)
            bad += 0 if ok else 1
    s.close()
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
