#!/usr/bin/env python3
"""
Host test for scripts/tools/slm-xload.py (#1339).

A fake SLM-OS shell on 127.0.0.1 speaks the `slm xload` protocol and
sends its last three replies (`SLM-XLOAD done`, `[slm] loaded ...`,
`slmos>`) either in one send() (what a small model produces on the
board) or spread out with gaps (a large model). In both cases the
client must print the done and loaded lines and exit 0 at once. The
old client dropped the bytes after `SLM-XLOAD done` in the coalesced
case and waited `--load-timeout` for a prompt it had already read.

Run: python3 scripts/tests/test-slm-xload.py   (also `make test-slm-xload`)
"""

from __future__ import annotations

import os
import socket
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
CLIENT = REPO_ROOT / "scripts/tools/slm-xload.py"

# Generous for the client, short for the test: a client that waits for
# the prompt it already consumed runs into the subprocess timeout.
LOAD_TIMEOUT_S = 60
RUN_TIMEOUT_S = 15


def unstuff_len(data: bytes) -> int:
    """Payload bytes in `data` after undoing 0xFF doubling."""
    return len(data) - data.count(b"\xff\xff")


def fake_shell(srv: socket.socket, total: int, coalesce: bool, result: dict) -> None:
    conn, _ = srv.accept()
    with conn:
        conn.sendall(b"SLM-OS shell\r\nslmos> ")
        cmd = b""
        while b"\n" not in cmd:
            cmd += conn.recv(4096)
        line = cmd.split(b"\n", 1)[0].decode().strip()
        result["cmd"] = line
        _, _, name, n = line.split()
        assert int(n) == total, line
        payload = cmd.split(b"\n", 1)[1]
        conn.sendall(f"SLM-XLOAD ready name={name} total={total}\r\n".encode())
        while unstuff_len(payload) < total:
            chunk = conn.recv(65536)
            if not chunk:
                break
            payload += chunk
        result["received"] = unstuff_len(payload)
        done = f"SLM-XLOAD done received={total}\r\n".encode()
        loaded = f"[slm] loaded handle=0 name={name} arch=qwen2\r\n".encode()
        prompt = b"slmos> "
        if coalesce:
            conn.sendall(done + loaded + prompt)
        else:
            for part in (done, loaded, prompt):
                conn.sendall(part)
                time.sleep(0.3)
        # Hold the connection open, as the board does, until the client
        # closes it: an EOF must not be what ends the client's wait.
        conn.settimeout(RUN_TIMEOUT_S + 5)
        try:
            while conn.recv(4096):
                pass
        except OSError:
            pass


def run_case(coalesce: bool) -> list[str]:
    errors: list[str] = []
    with tempfile.TemporaryDirectory() as d:
        model = Path(d) / "m.gguf"
        data = bytes(range(256)) * 300 + b"\xff" * 17  # includes 0xFF bytes
        model.write_bytes(data)
        srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        srv.bind(("127.0.0.1", 0))
        srv.listen(1)
        port = srv.getsockname()[1]
        result: dict = {}
        th = threading.Thread(target=fake_shell, args=(srv, len(data), coalesce, result),
                              daemon=True)
        th.start()
        t0 = time.time()
        try:
            p = subprocess.run(
                [sys.executable, "-I", str(CLIENT), "127.0.0.1", "tiny", str(model),
                 "--port", str(port), "--load-timeout", str(LOAD_TIMEOUT_S)],
                capture_output=True, text=True, timeout=RUN_TIMEOUT_S)
        except subprocess.TimeoutExpired as e:
            out = e.stdout.decode() if isinstance(e.stdout, bytes) else (e.stdout or "")
            return [f"client still running after {RUN_TIMEOUT_S} s (hang); output:\n{out}"]
        finally:
            srv.close()
        dt = time.time() - t0
        out = p.stdout
        if p.returncode != 0:
            errors.append(f"exit {p.returncode}: {p.stderr.strip()}")
        if result.get("received") != len(data):
            errors.append(f"server received {result.get('received')} of {len(data)} bytes")
        if "kernel: SLM-XLOAD done received=" not in out:
            errors.append("done line not printed (the done print showed: "
                          + next((l for l in out.splitlines() if "kernel:" in l and "ready" not in l),
                                 "nothing") + ")")
        if "[slm] loaded handle=0" not in out:
            errors.append("loaded line not printed")
        if "[slm-xload] streamed" not in out:
            errors.append("throughput line not printed")
        if dt > 5:
            errors.append(f"took {dt:.1f} s")
        if errors:
            errors.append("client output:\n" + out)
    return errors


def main() -> int:
    fails = 0
    for coalesce in (True, False):
        name = "replies in one send" if coalesce else "replies spread out"
        errs = run_case(coalesce)
        if errs:
            fails += 1
            print(f"  FAIL  {name}")
            for e in errs:
                print("        " + e.replace("\n", "\n        "))
        else:
            print(f"  PASS  {name}")
    print("test-slm-xload: " + ("FAIL" if fails else "PASS"))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
