#!/usr/bin/env python3
"""
Stream a local GGUF directly to a running SLM-OS instance via the
`slm xload` shell verb.

`slm xload` bypasses the LittleFS round-trip used by `slm load`, so peak
kernel memory is the file size — no second buffer for the registry copy.
This is the supported way to load a Qwen-class GGUF on Jetson, where the
8 GB system can produce only one order-19 (2 GB) PMM buddy at a time
(see `docs/setup.md` §"Jetson SD-Card Layout" for the full rationale).

Wire protocol (kernel side: `slm_xload` in `kernel/src/slm_shell.c`):

  client:  slm xload <name> <total>\\n
  kernel:  SLM-XLOAD ready name=<name> total=<N>\\r\\n
  client:  <total> raw bytes (with 0xFF doubled per RFC 854 IAC stuffing)
  kernel:  SLM-XLOAD done received=<total>\\r\\n
  kernel:  [slm] loaded handle=<idx> ...
  kernel:  slmos>

Usage:

  scripts/tools/slm-xload.py <host> <name> <path>

Example (Jetson, booted UEFI-direct into SLM-OS):

  scripts/tools/slm-xload.py 192.168.4.100 qwen \\
      ~/models/qwen2.5-1.5b-instruct-q4_k_m.gguf
"""

from __future__ import annotations

import argparse
import os
import select
import socket
import sys
import time

# Match the kernel's `SLM_XLOAD_CHUNK_BYTES` (kernel/src/slm_shell.c)
# so each TCP write maps to one kernel read_raw call. 128 KB.
CHUNK_BYTES = 131072

# Default port for SLM-OS's TCPSH/TELNETD shell — see `[TCPSH]
# Listening on 0.0.0.0:2323` in the kernel boot log.
DEFAULT_PORT = 2323


class Reader:
    """Buffered reader over the shell socket.

    `until(needle)` returns everything up to and including the first
    `needle` and keeps the bytes after it for the next call. The old
    `recv_until()` returned the whole buffer and dropped what followed
    the needle. After a small upload the kernel's `SLM-XLOAD done`,
    `[slm] loaded ...` and `slmos>` arrive in one recv(); the prompt was
    dropped with the buffer, and the final wait for `slmos>` then ran
    to `--load-timeout` (#1339)."""

    def __init__(self, sock: socket.socket) -> None:
        self.sock = sock
        self.buf = bytearray()

    def until(self, needle: bytes, timeout: float) -> bytes:
        """Read until `needle` is buffered or `timeout` seconds pass.
        Returns the bytes up to and including the needle; raises
        `TimeoutError` on the deadline or `EOFError` if the peer closed
        first. Bytes after the needle stay buffered."""
        deadline = time.time() + timeout
        while True:
            i = self.buf.find(needle)
            if i >= 0:
                end = i + len(needle)
                out = bytes(self.buf[:end])
                del self.buf[:end]
                return out
            remaining = deadline - time.time()
            if remaining <= 0:
                raise TimeoutError(
                    f"timeout waiting for {needle!r}; got {bytes(self.buf)!r}"
                )
            readable, _, _ = select.select([self.sock], [], [],
                                           min(1.0, remaining))
            if not readable:
                continue
            data = self.sock.recv(65536)
            if not data:
                raise EOFError(
                    f"connection closed waiting for {needle!r}; "
                    f"got {bytes(self.buf)!r}"
                )
            self.buf.extend(data)

    def line(self, needle: bytes, timeout: float) -> str:
        """Wait for `needle`, then return the whole line it starts (up
        to its CR LF), needle included, without the line ending."""
        self.until(needle, timeout)
        rest = self.until(b"\n", timeout=timeout)
        return (needle + rest).decode(errors="replace").strip()


def stream_payload(sock: socket.socket, path: str, size: int) -> None:
    """Send `size` bytes of `path` over `sock`, doubling any 0xFF bytes
    (RFC 854 IAC stuffing — the kernel's telnet RX layer un-stuffs
    transparently). Prints a progress line every 5 seconds."""
    sent = 0  # original (pre-stuffing) bytes the kernel will count
    t0 = time.time()
    last_print = t0
    with open(path, "rb") as f:
        while sent < size:
            chunk = f.read(CHUNK_BYTES)
            if not chunk:
                break
            # Only allocate a doubled-IAC copy when the chunk actually
            # contains 0xFF — the common case (random binary data has
            # 1-in-256 bytes as 0xFF) is rare enough that the branch
            # is worth it.
            wire = (
                chunk.replace(b"\xff", b"\xff\xff") if 0xFF in chunk else chunk
            )
            sock.sendall(wire)
            sent += len(chunk)

            now = time.time()
            if now - last_print >= 5.0:
                elapsed = now - t0
                rate_mb = sent / elapsed / 1024 / 1024 if elapsed > 0 else 0.0
                pct = 100.0 * sent / size
                # Render the eta as "?" when no data has flowed yet —
                # printing "ETA 0s" in that case suggests "almost done"
                # which is exactly the opposite of what the user
                # actually sees. Matches `slm-put.py`'s convention.
                eta_str = (
                    f"{int((size - sent) / (rate_mb * 1024 * 1024))}s"
                    if rate_mb > 0
                    else "?"
                )
                print(
                    f"  {sent}/{size} ({pct:.1f}%) | "
                    f"{rate_mb:.2f} MB/s | ETA {eta_str}",
                    flush=True,
                )
                last_print = now


def main() -> int:
    ap = argparse.ArgumentParser(
        description=(
            "Stream a GGUF to a running SLM-OS instance via the "
            "`slm xload` shell verb."
        )
    )
    ap.add_argument("host", help="SLM-OS hostname/IP (telnet shell on :2323)")
    ap.add_argument("name", help="Name to register the model under (max 31 chars)")
    ap.add_argument("path", help="Local GGUF file to upload")
    ap.add_argument(
        "--port",
        type=int,
        default=DEFAULT_PORT,
        help=f"Telnet port (default: {DEFAULT_PORT})",
    )
    ap.add_argument(
        "--connect-timeout",
        type=float,
        default=30.0,
        help="Seconds to wait for the initial socket connection (default: 30)",
    )
    ap.add_argument(
        "--load-timeout",
        type=float,
        default=600.0,
        help=(
            "Seconds to wait for the kernel's `SLM-XLOAD done` reply after "
            "the upload finishes. Generous default because rust_slm_load "
            "parsing + tokenizer build for a Qwen2.5-1.5B GGUF can take "
            "tens of seconds on Jetson (default: 600)"
        ),
    )
    args = ap.parse_args()

    # Name validation. The kernel's `slm xload` arg parser splits on
    # whitespace and the registry caps names at SLM_MODEL_NAME_LEN-1
    # (= 31) bytes. A too-long name is silently truncated; a name
    # containing whitespace or CR/LF/NUL would split the command line
    # and end up failing the kernel-side `shell_parse_uint` check on
    # the wrong arg with an opaque error. Reject both up front so the
    # user sees a clear message instead.
    name_bytes = args.name.encode("utf-8")
    if len(name_bytes) == 0:
        print("[slm-xload] name must be non-empty", file=sys.stderr)
        return 1
    if len(name_bytes) > 31:
        print(
            f"[slm-xload] name '{args.name}' too long "
            f"({len(name_bytes)} bytes, max 31)",
            file=sys.stderr,
        )
        return 1
    bad_byte = next(
        (b for b in name_bytes if b in (0x00, 0x09, 0x0A, 0x0D, 0x20)),
        None,
    )
    if bad_byte is not None:
        print(
            f"[slm-xload] name '{args.name}' contains a forbidden byte "
            f"(0x{bad_byte:02x}); the kernel shell parser splits on "
            "whitespace and rejects embedded NUL/CR/LF",
            file=sys.stderr,
        )
        return 1

    if not os.path.isfile(args.path):
        print(f"[slm-xload] {args.path}: not a regular file", file=sys.stderr)
        return 1
    size = os.path.getsize(args.path)
    if size == 0:
        print(f"[slm-xload] {args.path}: empty file", file=sys.stderr)
        return 1

    print(
        f"[slm-xload] {args.path} -> {args.host}:{args.port} "
        f"as '{args.name}' ({size} bytes)",
        flush=True,
    )

    sock = socket.create_connection((args.host, args.port),
                                    timeout=args.connect_timeout)
    # Disable Nagle so the last partial chunk doesn't sit in the OS
    # send buffer waiting for an ACK that the kernel only sends after
    # it sees the missing bytes — same gotcha as `slm-put.py` documents.
    sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
    reader = Reader(sock)
    try:
        # Wait for the shell prompt before sending the command. Skipping
        # this would race with the telnet handshake on a freshly-accepted
        # connection.
        reader.until(b"slmos>", timeout=args.connect_timeout)

        cmd = f"slm xload {args.name} {size}\r\n".encode()
        sock.sendall(cmd)

        ready_line = reader.line(b"SLM-XLOAD ready", timeout=args.connect_timeout)
        print(f"[slm-xload] kernel: {ready_line}", flush=True)

        t_xfer_start = time.time()
        stream_payload(sock, args.path, size)
        xfer_elapsed = time.time() - t_xfer_start

        # `SLM-XLOAD done` arrives shortly after the last byte; the
        # subsequent `[slm] loaded handle=...` line then runs through
        # rust_slm_load_take_pages, which can take tens of seconds. For
        # a small model all three replies can arrive in one recv(): the
        # reader keeps what follows each match (#1339).
        done_line = reader.line(b"SLM-XLOAD done", timeout=args.load_timeout)
        print(f"[slm-xload] kernel: {done_line}", flush=True)

        # Surface the post-load info lines (handle, arch, dims) before
        # the next prompt. Best-effort: if the connection closes here
        # we still consider the upload succeeded, the model is loaded.
        try:
            tail = reader.until(b"slmos>", timeout=args.load_timeout)
            for line in tail.decode(errors="replace").splitlines():
                line = line.strip()
                if line and "slmos>" not in line and "SLM-XLOAD" not in line:
                    print(f"  {line}", flush=True)
        except (TimeoutError, EOFError):
            pass

        rate_mb = size / xfer_elapsed / 1024 / 1024 if xfer_elapsed > 0 else 0.0
        print(
            f"[slm-xload] streamed {size} bytes in {xfer_elapsed:.1f}s "
            f"({rate_mb:.2f} MB/s)",
            flush=True,
        )
        return 0
    finally:
        sock.close()


if __name__ == "__main__":
    sys.exit(main())
