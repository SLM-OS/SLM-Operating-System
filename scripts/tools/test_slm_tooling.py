#!/usr/bin/env python3
"""
Direct-run functional tests for the runtime blob host tools.

No pytest dependency:
    python3 scripts/tools/test_slm_tooling.py
"""

from __future__ import annotations

import argparse
import contextlib
import importlib.util
import io
import sys
from pathlib import Path
from unittest import mock


REPO_ROOT = Path(__file__).resolve().parents[2]
TOOLS_DIR = REPO_ROOT / "scripts/tools"


def _import(name: str):
    path = TOOLS_DIR / f"{name}.py"
    spec = importlib.util.spec_from_file_location(name.replace("-", "_"), path)
    assert spec and spec.loader, f"failed to load {path}"
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


slm_put = _import("slm-put")
slm_modelctl = _import("slm-modelctl")


class TestRunner:
    def __init__(self) -> None:
        self.passes = 0
        self.fails: list[str] = []

    def run(self, name: str, fn) -> None:
        try:
            fn()
            print(f"  PASS  {name}")
            self.passes += 1
        except AssertionError as e:
            print(f"  FAIL  {name}: {e}")
            self.fails.append(name)
        except Exception as e:
            print(f"  ERROR {name}: {type(e).__name__}: {e}")
            self.fails.append(name)

    def summary(self) -> int:
        total = self.passes + len(self.fails)
        print(f"\n{self.passes}/{total} passed")
        if self.fails:
            print("Failures:")
            for name in self.fails:
                print(f"  - {name}")
            return 1
        return 0


@contextlib.contextmanager
def patched_argv(module, argv: list[str]):
    old = module.sys.argv
    module.sys.argv = [old[0]] + argv
    try:
        yield
    finally:
        module.sys.argv = old


class FakeShell:
    def __init__(self, responses: dict[str, list[bytes]]):
        self.responses = {cmd: list(outputs) for cmd, outputs in responses.items()}
        self.commands: list[str] = []
        self.closed = False
        self.initial_output = b"slmos> "

    def run_command(self, command: str) -> bytes:
        self.commands.append(command)
        outputs = self.responses.get(command)
        assert outputs, f"unexpected command: {command}"
        return outputs.pop(0)

    def close(self) -> None:
        self.closed = True


class FakeSocket:
    def __init__(self, recv_chunks: list[bytes]):
        self.recv_chunks = list(recv_chunks)
        self.sent: list[bytes] = []
        self.closed = False
        self.timeout: float | None = None

    def settimeout(self, timeout: float) -> None:
        self.timeout = timeout

    def recv(self, _size: int) -> bytes:
        assert self.recv_chunks, "unexpected recv() with no data queued"
        return self.recv_chunks.pop(0)

    def sendall(self, data: bytes) -> None:
        self.sent.append(data)

    def close(self) -> None:
        self.closed = True


def _exercise_split_telnet_negotiation(module) -> None:
    sock = FakeSocket(
        [
            b"he",
            bytes([module.IAC]),
            bytes([module.DO]),
            bytes([1]) + b"llo\nslmos> ",
        ]
    )

    with mock.patch.object(module.socket, "create_connection", return_value=sock):
        shell = module.TelnetShell("127.0.0.1", 2323, b"slmos> ", 1.0)
        out = shell.read_until_prompt()

    assert out == b"hello\nslmos> "
    assert sock.sent == [bytes([module.IAC, module.WONT, 1])]


def _exercise_split_telnet_subnegotiation(module) -> None:
    sock = FakeSocket(
        [
            b"o",
            bytes([module.IAC, module.SB, 24, 1]),
            b"\x00",
            bytes([module.IAC]),
            bytes([module.SE]) + b"k\nslmos> ",
        ]
    )

    with mock.patch.object(module.socket, "create_connection", return_value=sock):
        shell = module.TelnetShell("127.0.0.1", 2323, b"slmos> ", 1.0)
        out = shell.read_until_prompt()

    assert out == b"ok\nslmos> "
    assert sock.sent == []


def test_put_chunk_limits_respect_shell_line_budget():
    remote = "/mnt/files/policies/test.bin"
    line_bytes = slm_put.max_legacy_chunk_bytes(remote, 0)
    cmd = f"put {remote} " + ("ab" * line_bytes)
    assert len(cmd) + 1 + slm_put.SHELL_LINE_HEADROOM <= slm_put.SHELL_MAX_LINE

    framed_bytes = slm_put.max_framed_chunk_bytes(1234)
    framed_cmd = f"xput chunk 1234 " + ("ab" * framed_bytes)
    assert len(framed_cmd) + 1 + slm_put.SHELL_LINE_HEADROOM <= slm_put.SHELL_MAX_LINE


def test_put_upload_framed_resumes_and_finishes():
    responses = {
        "xput status": [b"XPUT active path=/tmp/blob size=20 received=10 checksum=797261938\nslmos> "],
        "xput chunk 10 0a0b0c0d0e0f10111213": [b"XPUT ok next=20\nslmos> "],
        "xput finish": [b"XPUT complete path=/tmp/blob size=20\nslmos> "],
        "stat /tmp/blob": [b"  Size: 20 bytes\nslmos> "],
    }
    shell = FakeShell(responses)
    args = argparse.Namespace(
        debug=False,
        remote_path="/tmp/blob",
        transport="telnet",
        no_resume=False,
        no_verify_size=False,
        chunk_bytes=64,
        chunk_retries=2,
        retry_delay=0.0,
    )
    data = bytes(range(20))

    rc = slm_put.upload_framed(shell, args, data, len(data), "pi-5-2", lambda: shell)

    assert rc == 0
    assert shell.commands == [
        "xput status",
        "xput chunk 10 0a0b0c0d0e0f10111213",
        "xput finish",
        "stat /tmp/blob",
    ]


def test_put_framed_resume_requires_exact_path_match():
    responses = {
        "xput status": [b"XPUT active path=/tmp/blob.bak size=20 received=10 checksum=797261938\nslmos> "],
        "xput begin /tmp/blob 20": [b"XPUT begin path=/tmp/blob size=20\nslmos> "],
        "xput chunk 0 000102030405060708090a0b0c0d0e0f10111213": [b"XPUT ok next=20\nslmos> "],
        "xput finish": [b"XPUT complete path=/tmp/blob size=20\nslmos> "],
        "stat /tmp/blob": [b"Size: 20 bytes\nslmos> "],
    }
    shell = FakeShell(responses)
    args = argparse.Namespace(
        debug=False,
        remote_path="/tmp/blob",
        transport="telnet",
        no_resume=False,
        no_verify_size=False,
        chunk_bytes=64,
        chunk_retries=2,
        retry_delay=0.0,
    )
    data = bytes(range(20))

    rc = slm_put.upload_framed(shell, args, data, len(data), "pi-5-2", lambda: shell)

    assert rc == 0
    assert shell.commands == [
        "xput status",
        "xput begin /tmp/blob 20",
        "xput chunk 0 000102030405060708090a0b0c0d0e0f10111213",
        "xput finish",
        "stat /tmp/blob",
    ]


def test_put_framed_resume_requires_matching_prefix_checksum():
    responses = {
        "xput status": [b"XPUT active path=/tmp/blob size=20 received=10 checksum=12345\nslmos> "],
        "xput begin /tmp/blob 20": [b"XPUT begin path=/tmp/blob size=20\nslmos> "],
        "xput chunk 0 000102030405060708090a0b0c0d0e0f10111213": [b"XPUT ok next=20\nslmos> "],
        "xput finish": [b"XPUT complete path=/tmp/blob size=20\nslmos> "],
        "stat /tmp/blob": [b"Size: 20 bytes\nslmos> "],
    }
    shell = FakeShell(responses)
    args = argparse.Namespace(
        debug=False,
        remote_path="/tmp/blob",
        transport="telnet",
        no_resume=False,
        no_verify_size=False,
        chunk_bytes=64,
        chunk_retries=2,
        retry_delay=0.0,
    )
    data = bytes(range(20))

    rc = slm_put.upload_framed(shell, args, data, len(data), "pi-5-2", lambda: shell)

    assert rc == 0
    assert shell.commands == [
        "xput status",
        "xput begin /tmp/blob 20",
        "xput chunk 0 000102030405060708090a0b0c0d0e0f10111213",
        "xput finish",
        "stat /tmp/blob",
    ]


def test_put_main_auto_falls_back_to_legacy_when_xput_missing():
    legacy_calls: list[tuple[str, int]] = []

    class MainShell(FakeShell):
        def read_until_prompt(self) -> bytes:
            return b"slmos> "

    shell = MainShell({"xput status": [b"Unknown command: xput\nslmos> "]})

    def fake_upload_legacy(shell_obj, args, data, total, target_desc, shell_factory):
        legacy_calls.append((target_desc, total))
        assert shell_obj is shell
        assert data == b"abc"
        return 0

    with mock.patch.object(slm_put.pathlib.Path, "read_bytes", return_value=b"abc"):
        with mock.patch.object(slm_put, "connect_telnet", return_value=shell):
            with mock.patch.object(slm_put, "upload_legacy", side_effect=fake_upload_legacy):
                with patched_argv(
                    slm_put,
                    ["127.0.0.1", "/tmp/local.bin", "/tmp/remote.bin"],
                ):
                    rc = slm_put.main()

    assert rc == 0
    assert legacy_calls == [("127.0.0.1", 3)]


def test_put_main_preserves_relative_remote_path():
    class MainShell(FakeShell):
        def read_until_prompt(self) -> bytes:
            return b"slmos> "

    shell = MainShell({"xput status": [b"Unknown command: xput\nslmos> "]})
    seen_remote_paths: list[str] = []

    def fake_upload_legacy(shell_obj, args, data, total, target_desc, shell_factory):
        assert shell_obj is shell
        seen_remote_paths.append(args.remote_path)
        assert data == b"abc"
        return 0

    with mock.patch.object(slm_put.pathlib.Path, "read_bytes", return_value=b"abc"):
        with mock.patch.object(slm_put, "connect_telnet", return_value=shell):
            with mock.patch.object(slm_put, "upload_legacy", side_effect=fake_upload_legacy):
                with patched_argv(
                    slm_put,
                    ["127.0.0.1", "/tmp/local.bin", "blob.bin"],
                ):
                    rc = slm_put.main()

    assert rc == 0
    assert seen_remote_paths == ["blob.bin"]


def test_put_main_serial_labctl_does_not_resolve_network():
    shell = FakeShell({"xput status": [b"Unknown command: xput\nslmos> "]})

    with mock.patch.object(slm_put.pathlib.Path, "read_bytes", return_value=b"abc"):
        with mock.patch.object(slm_put, "resolve_labctl_target", side_effect=AssertionError("should not resolve network")):
            with mock.patch.object(slm_put, "connect_serial", return_value=shell):
                with mock.patch.object(slm_put, "upload_legacy", return_value=0) as upload_legacy:
                    with patched_argv(
                        slm_put,
                        ["--transport", "serial", "--labctl", "pi-5-2", "/tmp/local.bin", "/tmp/remote.bin"],
                    ):
                        rc = slm_put.main()

    assert rc == 0
    upload_legacy.assert_called_once()


def test_put_legacy_no_resume_skips_truncate_for_absent_destination():
    shell = FakeShell(
        {
            "stat /tmp/blob": [
                b"Command returned error: No such file or directory\nslmos> ",
                b"Size: 3 bytes\nslmos> ",
            ],
            "put /tmp/blob 616263": [b"ok\nslmos> "],
        }
    )
    args = argparse.Namespace(
        debug=False,
        remote_path="/tmp/blob",
        transport="telnet",
        no_resume=True,
        no_verify_size=False,
        chunk_bytes=64,
        chunk_retries=2,
        retry_delay=0.0,
    )

    rc = slm_put.upload_legacy(shell, args, b"abc", 3, "pi-5-2", lambda: shell)

    assert rc == 0
    assert shell.commands == [
        "stat /tmp/blob",
        "put /tmp/blob 616263",
        "stat /tmp/blob",
    ]


def test_put_legacy_resume_restarts_when_destination_is_nonempty():
    shell = FakeShell(
        {
            "stat /tmp/blob": [
                b"Size: 2 bytes\nslmos> ",
                b"Size: 3 bytes\nslmos> ",
            ],
            "truncate /tmp/blob 0": [b"ok\nslmos> "],
            "put /tmp/blob 616263": [b"ok\nslmos> "],
        }
    )
    args = argparse.Namespace(
        debug=False,
        remote_path="/tmp/blob",
        transport="telnet",
        no_resume=False,
        no_verify_size=False,
        chunk_bytes=64,
        chunk_retries=2,
        retry_delay=0.0,
    )

    rc = slm_put.upload_legacy(shell, args, b"abc", 3, "pi-5-2", lambda: shell)

    assert rc == 0
    assert shell.commands == [
        "stat /tmp/blob",
        "truncate /tmp/blob 0",
        "put /tmp/blob 616263",
        "stat /tmp/blob",
    ]


def test_put_framed_resume_normalizes_relative_remote_path():
    responses = {
        "xput status": [b"XPUT active path=/tmp/blob size=20 received=10 checksum=797261938\nslmos> "],
        "xput chunk 10 0a0b0c0d0e0f10111213": [b"XPUT ok next=20\nslmos> "],
        "xput finish": [b"XPUT complete path=/tmp/blob size=20\nslmos> "],
        "stat tmp/blob": [b"Size: 20 bytes\nslmos> "],
    }
    shell = FakeShell(responses)
    args = argparse.Namespace(
        debug=False,
        remote_path="tmp/blob",
        transport="telnet",
        no_resume=False,
        no_verify_size=False,
        chunk_bytes=64,
        chunk_retries=2,
        retry_delay=0.0,
    )
    data = bytes(range(20))

    rc = slm_put.upload_framed(shell, args, data, len(data), "pi-5-2", lambda: shell)

    assert rc == 0
    assert shell.commands == [
        "xput status",
        "xput chunk 10 0a0b0c0d0e0f10111213",
        "xput finish",
        "stat tmp/blob",
    ]


def test_put_telnet_shell_buffers_split_iac_sequences():
    _exercise_split_telnet_negotiation(slm_put)


def test_put_telnet_shell_buffers_split_subnegotiation():
    _exercise_split_telnet_subnegotiation(slm_put)


class FakeBoard:
    """A board's shell on a socket: the upload commands with their contents.

    `checked=False` is a kernel of before #1706, whose `xput-bin` appends to
    any existing file that is not larger. `cut_after` closes the connection
    after that many payload bytes, `drop_done` just before the result line."""

    TMP = ".xput-tmp"

    def __init__(self, files=None, checked=True):
        self.files = dict(files or {})
        self.checked = checked
        self.cut_after: int | None = None
        self.drop_done = False
        self.max_path = 127
        self.commands: list[str] = []
        self.payload_bytes = 0

    def connect(self, *_args, **_kwargs):
        self.out = bytearray(b"slmos> ")
        self.line = bytearray()
        self.open = True
        self.upload = None
        self.framed = None
        return self

    def settimeout(self, _timeout):
        pass

    def gettimeout(self):
        return None

    def setsockopt(self, *_args):
        pass

    def close(self):
        self.open = False

    def recv(self, size):
        if not self.out:
            assert not self.open, "the tool waits for output that never comes"
            return b""
        data = bytes(self.out[:size])
        del self.out[:size]
        return data

    def sendall(self, data):
        if not self.open:
            raise BrokenPipeError("closed")
        if self.upload is not None:
            self._payload(data.replace(b"\xff\xff", b"\xff"))
            return
        self.line += data
        while b"\n" in self.line:
            line, _, rest = bytes(self.line).partition(b"\n")
            self.line = bytearray(rest)
            command = line.decode()
            self.commands.append(command)
            ok, text = self._run(command.split())
            self.out += text.encode()
            if self.upload is not None:
                self._payload(b"")
            else:
                self.out += b"" if ok else b"Command returned error: -1\r\n"
                self.out += b"slmos> "

    def _run(self, argv):
        if argv[0] == "stat":
            if len(argv[1]) > self.max_path:
                return False, "stat: path too long\r\n"
            if argv[1] not in self.files:
                return False, f"stat: {argv[1]}: No such file or directory\r\n"
            return True, f"  Size: {len(self.files[argv[1]])} bytes\r\n"
        if argv[0] == "xput-bin":
            return self._xput_bin(argv[1:])
        assert argv[0] == "xput", argv
        return self._xput(argv[1:])

    def _xput_bin(self, args):
        if len(args) < 2:
            more = " [<have> <checksum>]" if self.checked else ""
            return False, f"Usage: xput-bin <path> <total>{more}\r\n"
        path, total = args[0], int(args[1])
        if self.checked:
            target = path + self.TMP
            kept = self.files.get(target, b"")
            if len(args) != 4 or (len(kept), slm_put.fnv1a32(kept)) != (
                    int(args[2]), int(args[3])):
                kept = b""
        else:
            target = path
            kept = self.files.get(target, b"")
            if len(kept) > total:
                return False, "xput-bin: existing > requested\r\n"
        self.files[target] = kept
        self.upload = (path, target, total)
        return True, f"XPUT-BIN ready offset={len(kept)}\r\n"

    def _payload(self, data):
        path, target, total = self.upload
        if self.cut_after is not None:
            data = data[: self.cut_after - self.payload_bytes]
        self.payload_bytes += len(data)
        self.files[target] += data
        if self.payload_bytes == self.cut_after:
            self.close()
        elif len(self.files[target]) == total:
            self.files[path] = self.files.pop(target)
            self.upload = None
            if self.drop_done:
                self.close()
            else:
                self.out += f"XPUT-BIN done size={total}\r\nslmos> ".encode()

    def _xput(self, args):
        if args[0] == "status":
            return True, "XPUT inactive\r\n"
        if args[0] == "resume":
            path, total = args[1], int(args[2])
            kept = self.files.get(path)
            if kept is None or len(kept) > total:
                return False, "xput resume: no\r\n"
            self.framed = path
            return True, (f"XPUT ok resume path={path} size={total} "
                          f"received={len(kept)} checksum={slm_put.fnv1a32(kept)}\r\n")
        if args[0] == "begin":
            self.framed = args[1]
            self.files[self.framed] = b""
            return True, "XPUT ok begin\r\n"
        if args[0] == "chunk":
            self.files[self.framed] += bytes.fromhex(args[2])
            return True, f"XPUT ok chunk next={len(self.files[self.framed])}\r\n"
        assert args[0] == "finish", args
        return True, "XPUT ok finish\r\n"


def _put(board: FakeBoard, data: bytes, *options: str) -> tuple[int, str]:
    """Run slm-put.py against the fake board; its exit code and stdout."""
    board.payload_bytes = 0
    out = io.StringIO()
    with patched_argv(slm_put, [*options, "board", "local.bin", "/f"]), \
            mock.patch.object(slm_put.pathlib.Path, "read_bytes", return_value=data), \
            mock.patch.object(slm_put.socket, "create_connection", board.connect), \
            contextlib.redirect_stdout(out), contextlib.redirect_stderr(io.StringIO()):
        rc = slm_put.main()
    return rc, out.getvalue()


NEW = bytes(range(256)) * 4
OTHER_CONTENTS = {
    "same size": b"o" * len(NEW),
    "smaller": b"o" * 100,
    "larger": b"o" * 5000,
    "empty": b"",
}


def test_put_binary_replaces_other_contents():
    for protocol in ("auto", "binary"):
        for name, old in OTHER_CONTENTS.items():
            board = FakeBoard({"/f": old})
            rc, out = _put(board, NEW, "--protocol", protocol)
            assert rc == 0 and "protocol=binary" in out, (name, rc, out)
            assert board.files == {"/f": NEW}, name
            assert board.payload_bytes == len(NEW), name


def test_put_binary_resumes_after_cut_connection():
    board = FakeBoard({"/f": b"o" * 5000})
    board.cut_after = 700
    rc, out = _put(board, NEW)
    assert rc == 1 and "uploaded" not in out, (rc, out)
    assert board.files["/f"] == b"o" * 5000

    board.cut_after = None
    rc, _ = _put(board, NEW)
    assert rc == 0
    assert board.files == {"/f": NEW}
    assert board.payload_bytes == len(NEW) - 700


def test_put_binary_restarts_when_partial_is_of_other_contents():
    for partial in (b"x" * 300, NEW[:299] + b"x", b"x" * 5000):
        board = FakeBoard({"/f.xput-tmp": partial})
        rc, _ = _put(board, NEW)
        assert rc == 0
        assert board.files == {"/f": NEW}
        assert board.payload_bytes == len(NEW)


def test_put_binary_no_resume_sends_everything():
    board = FakeBoard({"/f": b"o" * len(NEW), "/f.xput-tmp": NEW[:300]})
    rc, _ = _put(board, NEW, "--no-resume")
    assert rc == 0
    assert board.files == {"/f": NEW}
    assert board.payload_bytes == len(NEW)


def test_put_binary_sends_everything_if_partial_path_is_too_long():
    """The board takes the target path, but `stat` refuses it with the
    suffix of the partial copy added."""
    board = FakeBoard({"/f": b"o" * 300, "/f.xput-tmp": NEW[:300]})
    board.max_path = len("/f")
    rc, _ = _put(board, NEW)
    assert rc == 0
    assert board.files == {"/f": NEW}
    assert board.payload_bytes == len(NEW)


def test_put_binary_without_done_line_is_not_success():
    """The old file can have the size of the new one, so a size check after
    a lost connection proves nothing."""
    for options in ([], ["--no-verify-size"]):
        board = FakeBoard({"/f": b"o" * len(NEW)})
        board.drop_done = True
        rc, out = _put(board, NEW, *options)
        assert rc == 1 and "uploaded" not in out, (options, rc, out)


def test_put_old_kernel_uses_framed_and_replaces():
    for protocol in ("auto", "binary"):
        for name, old in OTHER_CONTENTS.items():
            board = FakeBoard({"/f": old}, checked=False)
            rc, out = _put(board, NEW, "--protocol", protocol)
            assert rc == 0 and "protocol=framed" in out, (name, rc, out)
            assert board.files == {"/f": NEW}, name
            assert board.payload_bytes == 0, name


def test_put_binary_reports_refused_upload():
    board = FakeBoard()
    real = board._xput_bin
    board._xput_bin = lambda args: (
        real(args) if len(args) < 2 else (False, "xput-bin: /f: Is a directory\r\n"))
    rc, out = _put(board, NEW)
    assert rc == 1 and "uploaded" not in out, (rc, out)


def test_put_binary_refuses_an_offset_it_did_not_offer():
    board = FakeBoard({"/f": b"o" * 300})
    usage = board._xput_bin([])
    board.checked = False       # resumes on the size, but claims to compare
    real = board._xput_bin
    board._xput_bin = lambda args: usage if len(args) < 2 else real(args)
    rc, out = _put(board, NEW)
    assert rc == 1 and "uploaded" not in out, (rc, out)
    assert board.payload_bytes == 0


def test_put_suffix_matches_kernel():
    kernel = (REPO_ROOT / "kernel/src/shell_fs.c").read_text(encoding="utf-8")
    assert f'#define XPUT_BIN_TMP_SUFFIX "{slm_put.XPUT_BIN_TMP_SUFFIX}"' in kernel
    usage = [line for line in kernel.splitlines()
             if 'shell_puts("Usage: xput-bin' in line]
    assert len(usage) == 1 and slm_put.checks_xput_bin_resume(usage[0].encode())


def test_modelctl_parse_args_supports_legacy_apply_form():
    with patched_argv(
        slm_modelctl,
        ["--target", "pi-5-2", "sched", "mlp", "local.blob"],
    ):
        args = slm_modelctl.parse_args()

    assert args.command == "apply"
    assert args.target == "pi-5-2"
    assert args.domain == "sched"
    assert args.kind == "mlp"
    assert args.local_path == "local.blob"


def test_modelctl_parse_args_accepts_http_source():
    with patched_argv(
        slm_modelctl,
        ["load", "--target", "pi-5-2", "--http-url", "http://10.0.2.2/blob.bin", "sched", "mlp"],
    ):
        args = slm_modelctl.parse_args()

    assert args.command == "load"
    assert args.target == "pi-5-2"
    assert args.http_url == "http://10.0.2.2/blob.bin"
    assert args.local_path is None


def test_modelctl_parse_args_accepts_autoload_subcommands():
    with patched_argv(
        slm_modelctl,
        ["autoload-set", "--target", "pi-5-2", "sched", "config", "/mnt/files/models/sched-config.blob"],
    ):
        args = slm_modelctl.parse_args()

    assert args.command == "autoload-set"
    assert args.target == "pi-5-2"
    assert args.domain == "sched"
    assert args.kind == "config"
    assert args.remote_path == "/mnt/files/models/sched-config.blob"


def test_modelctl_parse_args_reorders_autoload_before_subcommand():
    with patched_argv(
        slm_modelctl,
        ["--target", "pi-5-2", "--autoload", "load", "sched", "mlp", "local.blob"],
    ):
        args = slm_modelctl.parse_args()

    assert args.command == "load"
    assert args.target == "pi-5-2"
    assert args.autoload is True
    assert args.domain == "sched"
    assert args.kind == "mlp"
    assert args.local_path == "local.blob"


def test_modelctl_parse_args_http_source_accepts_remote_path_override():
    with patched_argv(
        slm_modelctl,
        [
            "load",
            "--target",
            "pi-5-2",
            "--http-url",
            "http://10.0.2.2/blob.bin",
            "sched",
            "mlp",
            "/mnt/files/models/blob.bin",
        ],
    ):
        args = slm_modelctl.parse_args()

    assert args.command == "load"
    assert args.http_url == "http://10.0.2.2/blob.bin"
    assert args.local_path is None
    assert args.remote_path == "/mnt/files/models/blob.bin"


def test_modelctl_parse_args_rejects_sha256_without_http_url():
    with patched_argv(
        slm_modelctl,
        ["load", "--target", "pi-5-2", "--sha256", "abcd", "sched", "mlp", "local.blob"],
    ):
        try:
            slm_modelctl.parse_args()
        except SystemExit as e:
            assert e.code != 0
        else:
            assert False, "expected parse_args to reject --sha256 without --http-url"


def test_modelctl_default_remote_path_handles_windows_local_source():
    remote = slm_modelctl.default_remote_path(r"C:\tmp\model.blob")
    assert remote == "/mnt/files/policies/model.blob"


def test_modelctl_default_remote_path_uses_http_url_basename():
    remote = slm_modelctl.default_remote_path(
        "http://10.0.2.2/releases/model.blob?X-Amz-Signature=abcdef"
    )
    assert remote == "/mnt/files/policies/model.blob"


def test_modelctl_validate_operator_blob_path_accepts_standard_roots():
    assert (
        slm_modelctl.validate_operator_blob_path("/mnt/files/policies/model.blob")
        == "/mnt/files/policies/model.blob"
    )
    assert (
        slm_modelctl.validate_operator_blob_path("/mnt/files/models/model.blob")
        == "/mnt/files/models/model.blob"
    )


def test_modelctl_validate_operator_blob_path_rejects_system_managed_autoload_root():
    try:
        slm_modelctl.validate_operator_blob_path("/mnt/files/autoload/model.blob")
    except RuntimeError as e:
        assert "system-managed" in str(e)
    else:
        assert False, "expected autoload path rejection"


def test_modelctl_validate_operator_blob_path_rejects_parent_escape_into_autoload():
    try:
        slm_modelctl.validate_operator_blob_path("/mnt/files/models/../autoload/model.blob")
    except RuntimeError as e:
        assert "system-managed" in str(e)
    else:
        assert False, "expected parent escape rejection"


def test_modelctl_validate_operator_blob_path_rejects_nonstandard_root():
    try:
        slm_modelctl.validate_operator_blob_path("/mnt/files/custom/model.blob")
    except RuntimeError as e:
        assert "/mnt/files/policies/" in str(e)
    else:
        assert False, "expected nonstandard path rejection"


def test_modelctl_parse_args_reorders_global_options_before_subcommand():
    with patched_argv(
        slm_modelctl,
        ["--target", "pi-5-2", "--labctl", "clear", "sched", "mlp"],
    ):
        args = slm_modelctl.parse_args()

    assert args.command == "clear"
    assert args.target == "pi-5-2"
    assert args.labctl is True
    assert args.domain == "sched"
    assert args.kind == "mlp"


def test_modelctl_parse_args_reorders_http_globals_before_subcommand():
    with patched_argv(
        slm_modelctl,
        [
            "--target",
            "pi-5-2",
            "--http-url",
            "http://x",
            "--sha256",
            "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef",
            "load",
            "sched",
            "mlp",
        ],
    ):
        args = slm_modelctl.parse_args()

    assert args.command == "load"
    assert args.target == "pi-5-2"
    assert args.http_url == "http://x"
    assert args.sha256 == "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"
    assert args.domain == "sched"
    assert args.kind == "mlp"


def test_modelctl_legacy_path_named_like_subcommand_stays_positional():
    with patched_argv(
        slm_modelctl,
        ["--target", "pi-5-2", "sched", "mlp", "status", "/mnt/files/policies/load"],
    ):
        args = slm_modelctl.parse_args()

    assert args.command == "apply"
    assert args.local_path == "status"
    assert args.remote_path == "/mnt/files/policies/load"


def test_modelctl_infer_probe_policy_maps_scheduler_kinds():
    assert slm_modelctl.infer_probe_policy("sched", "mlp", None) == "ai_mlp"
    assert slm_modelctl.infer_probe_policy("sched", "ppo", None) == "ai_ppo"
    assert slm_modelctl.infer_probe_policy("sched", "mlp", "ai_ppo") == "ai_ppo"

    try:
        slm_modelctl.infer_probe_policy("eviction", "mlp", None)
    except RuntimeError as e:
        assert "scheduler apply flows" in str(e)
    else:
        assert False, "expected RuntimeError for non-scheduler probe inference"


def test_modelctl_probe_scheduler_runs_create_sample_and_cleanup():
    shell = FakeShell(
        {
            "sched policy ai_mlp": [b"policy set\nslmos> "],
            f"lua-admin {slm_modelctl.PROBE_REMOTE_PATH}": [
                b"AI_PROBE_TID 23\nslmos> ",
                b"AI_PROBE tid=23 raw=7 core=1 pri=0 preempt=1\nslmos> ",
                b"AI_PROBE_KILL true\nslmos> ",
            ],
            "sleep 50": [b"ok\nslmos> "],
            f"rm {slm_modelctl.PROBE_REMOTE_PATH}": [b"ok\nslmos> "],
        }
    )
    uploads: list[str] = []
    args = argparse.Namespace(
        policy="ai_mlp",
        sleep_ms=50,
        expect_raw=7,
        debug=False,
        target="pi-5-2",
        transport="telnet",
        protocol="auto",
        labctl=True,
        port=2323,
        prompt="slmos> ",
        timeout=10.0,
        connect_retries=1,
        retry_delay=0.0,
        chunk_bytes=128,
        tryboot=False,
    )

    with mock.patch.object(slm_modelctl, "upload_probe_script", side_effect=lambda _a, script: uploads.append(script)):
        stdout = io.StringIO()
        with contextlib.redirect_stdout(stdout):
            rc = slm_modelctl.probe_scheduler(shell, args)

    assert rc == 0
    assert len(uploads) == 3
    assert "AI_PROBE tid=23 raw=7 core=1 pri=0 preempt=1" in stdout.getvalue()
    assert shell.commands == [
        "sched policy ai_mlp",
        f"lua-admin {slm_modelctl.PROBE_REMOTE_PATH}",
        "sleep 50",
        f"lua-admin {slm_modelctl.PROBE_REMOTE_PATH}",
        f"lua-admin {slm_modelctl.PROBE_REMOTE_PATH}",
        f"rm {slm_modelctl.PROBE_REMOTE_PATH}",
    ]


def test_modelctl_probe_scheduler_serial_reuses_existing_shell():
    shell = FakeShell(
        {
            "sched policy ai_mlp": [b"policy set\nslmos> "],
            f"lua-admin {slm_modelctl.PROBE_REMOTE_PATH}": [
                b"AI_PROBE_TID 23\nslmos> ",
                b"AI_PROBE tid=23 raw=7 core=1 pri=0 preempt=1\nslmos> ",
                b"AI_PROBE_KILL true\nslmos> ",
            ],
            "sleep 50": [b"ok\nslmos> "],
            f"rm {slm_modelctl.PROBE_REMOTE_PATH}": [b"ok\nslmos> "],
        }
    )
    args = argparse.Namespace(
        policy="ai_mlp",
        sleep_ms=50,
        expect_raw=7,
        debug=False,
        target="pi-5-2",
        transport="serial",
        protocol="auto",
        labctl=True,
        port=2323,
        prompt="slmos> ",
        timeout=10.0,
        connect_retries=1,
        retry_delay=0.0,
        chunk_bytes=512,
        tryboot=False,
    )

    uploads: list[str] = []
    with mock.patch.object(slm_modelctl, "upload_probe_script", side_effect=AssertionError("should not spawn slm-put over serial")):
        with mock.patch.object(
            slm_modelctl,
            "upload_probe_script_via_shell",
            side_effect=lambda _shell, _args, script: uploads.append(script),
        ):
            stdout = io.StringIO()
            with contextlib.redirect_stdout(stdout):
                rc = slm_modelctl.probe_scheduler(shell, args)

    assert rc == 0
    assert len(uploads) == 3
    assert "AI_PROBE tid=23 raw=7 core=1 pri=0 preempt=1" in stdout.getvalue()


def test_modelctl_apply_probe_raw_invokes_probe_with_inferred_policy():
    shell = FakeShell(
        {
            "sched model clear mlp": [b"cleared\nslmos> "],
            "sched model load mlp /mnt/files/policies/probe.blob": [b"loaded\nslmos> "],
            "sched model activate mlp": [b"activated\nslmos> "],
            "sched model status": [b"mlp: active\nslmos> "],
        }
    )
    probes: list[tuple[str, int]] = []

    with mock.patch.object(slm_modelctl, "open_shell", return_value=shell):
        with mock.patch.object(slm_modelctl, "ensure_parent_dir") as ensure_parent_dir:
            with mock.patch.object(slm_modelctl, "upload_blob") as upload_blob:
                with mock.patch.object(
                    slm_modelctl,
                    "probe_scheduler",
                    side_effect=lambda _shell, probe_args: probes.append((probe_args.policy, probe_args.expect_raw)) or 0,
                ):
                    with patched_argv(
                        slm_modelctl,
                        [
                            "apply",
                            "--target",
                            "pi-5-2",
                            "--clear-first",
                            "--probe-raw",
                            "7",
                            "sched",
                            "mlp",
                            "local.blob",
                            "/mnt/files/policies/probe.blob",
                        ],
                    ):
                        stdout = io.StringIO()
                        with contextlib.redirect_stdout(stdout):
                            rc = slm_modelctl.main()

    assert rc == 0
    ensure_parent_dir.assert_called_once()
    upload_blob.assert_called_once()
    assert "mlp: active" in stdout.getvalue()
    assert probes == [("ai_mlp", 7)]


def test_modelctl_load_with_autoload_sets_and_shows_autoload_status():
    shell = FakeShell(
        {
            "sched model load mlp /mnt/files/policies/probe.blob": [b"loaded\nslmos> "],
            "sched model autoload set mlp /mnt/files/policies/probe.blob": [b"autoload set\nslmos> "],
            "sched model status": [b"mlp: staged\nslmos> "],
            "sched model autoload status": [b"mlp: /mnt/files/autoload/sched-mlp.blob\nslmos> "],
        }
    )

    with mock.patch.object(slm_modelctl, "open_shell", return_value=shell):
        with mock.patch.object(slm_modelctl, "ensure_parent_dir") as ensure_parent_dir:
            with mock.patch.object(slm_modelctl, "upload_blob") as upload_blob:
                with patched_argv(
                    slm_modelctl,
                    [
                        "load",
                        "--target",
                        "pi-5-2",
                        "--autoload",
                        "sched",
                        "mlp",
                        "local.blob",
                        "/mnt/files/policies/probe.blob",
                    ],
                ):
                    stdout = io.StringIO()
                    with contextlib.redirect_stdout(stdout):
                        rc = slm_modelctl.main()

    assert rc == 0
    ensure_parent_dir.assert_called_once()
    upload_blob.assert_called_once()
    assert "mlp: staged" in stdout.getvalue()
    assert "mlp: /mnt/files/autoload/sched-mlp.blob" in stdout.getvalue()
    assert shell.commands == [
        "sched model load mlp /mnt/files/policies/probe.blob",
        "sched model autoload set mlp /mnt/files/policies/probe.blob",
        "sched model status",
        "sched model autoload status",
    ]


def test_modelctl_autoload_set_shows_autoload_status():
    shell = FakeShell(
        {
            "eviction model autoload set xgboost /mnt/files/models/xgb.blob": [b"autoload set\nslmos> "],
            "eviction model autoload status": [b"xgboost: /mnt/files/autoload/eviction-xgboost.blob\nslmos> "],
        }
    )

    with mock.patch.object(slm_modelctl, "open_shell", return_value=shell):
        with patched_argv(
            slm_modelctl,
            [
                "autoload-set",
                "--target",
                "pi-5-2",
                "eviction",
                "xgboost",
                "/mnt/files/models/xgb.blob",
            ],
        ):
            stdout = io.StringIO()
            with contextlib.redirect_stdout(stdout):
                rc = slm_modelctl.main()

    assert rc == 0
    assert "xgboost: /mnt/files/autoload/eviction-xgboost.blob" in stdout.getvalue()
    assert shell.commands == [
        "eviction model autoload set xgboost /mnt/files/models/xgb.blob",
        "eviction model autoload status",
    ]


def test_modelctl_autoload_set_rejects_system_managed_autoload_path():
    with mock.patch.object(slm_modelctl, "open_shell", side_effect=AssertionError("should not open shell")):
        with patched_argv(
            slm_modelctl,
            [
                "autoload-set",
                "--target",
                "pi-5-2",
                "eviction",
                "xgboost",
                "/mnt/files/autoload/eviction-xgboost.blob",
            ],
        ):
            try:
                slm_modelctl.main()
            except RuntimeError as e:
                assert "system-managed" in str(e)
            else:
                assert False, "expected autoload-set to reject system-managed autoload path"


def test_modelctl_autoload_clear_shows_autoload_status():
    shell = FakeShell(
        {
            "sched model autoload clear config": [b"autoload cleared\nslmos> "],
            "sched model autoload status": [b"config: (none)\nslmos> "],
        }
    )

    with mock.patch.object(slm_modelctl, "open_shell", return_value=shell):
        with patched_argv(
            slm_modelctl,
            [
                "autoload-clear",
                "--target",
                "pi-5-2",
                "sched",
                "config",
            ],
        ):
            stdout = io.StringIO()
            with contextlib.redirect_stdout(stdout):
                rc = slm_modelctl.main()

    assert rc == 0
    assert "config: (none)" in stdout.getvalue()
    assert shell.commands == [
        "sched model autoload clear config",
        "sched model autoload status",
    ]


def test_modelctl_apply_http_url_fetches_on_device():
    shell = FakeShell(
        {
            "mkdir /mnt/files/policies": [b"Already exists\nslmos> "],
            "net init": [b"Network already initialized\nslmos> "],
            "ifconfig": [b"sl0: flags=UP,DHCP(bound)\nslmos> "],
            "http get http://10.0.2.2/models/blob.bin /mnt/files/policies/blob.bin 0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef": [b"downloaded\nslmos> "],
            "eviction model clear xgboost": [b"cleared\nslmos> "],
            "eviction model load xgboost /mnt/files/policies/blob.bin": [b"loaded\nslmos> "],
            "eviction model activate xgboost": [b"activated\nslmos> "],
            "eviction model status": [b"xgboost: active\nslmos> "],
        }
    )

    with mock.patch.object(slm_modelctl, "open_shell", return_value=shell):
        with mock.patch.object(slm_modelctl, "run_upload", side_effect=AssertionError("should not upload when --http-url is used")):
            with patched_argv(
                slm_modelctl,
                [
                    "apply",
                    "--target",
                    "pi-5-2",
                    "--http-url",
                    "http://10.0.2.2/models/blob.bin",
                    "--sha256",
                    "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef",
                    "--clear-first",
                    "eviction",
                    "xgboost",
                ],
            ):
                stdout = io.StringIO()
                with contextlib.redirect_stdout(stdout):
                    rc = slm_modelctl.main()

    assert rc == 0
    assert "xgboost: active" in stdout.getvalue()
    assert shell.commands == [
        "mkdir /mnt/files/policies",
        "net init",
        "ifconfig",
        "http get http://10.0.2.2/models/blob.bin /mnt/files/policies/blob.bin 0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef",
        "eviction model clear xgboost",
        "eviction model load xgboost /mnt/files/policies/blob.bin",
        "eviction model activate xgboost",
        "eviction model status",
    ]


def test_modelctl_load_http_url_serial_initializes_network_first():
    shell = FakeShell(
        {
            "mkdir /mnt/files/models": [b"Already exists\nslmos> "],
            "net init": [b"DHCP bound 192.168.4.97\nslmos> "],
            "ifconfig": [
                b"sl0: flags=UP,DHCP(pending)\nslmos> ",
                b"sl0: flags=UP,DHCP(bound)\nslmos> ",
            ],
            "http get http://10.0.2.2/models/blob.bin /mnt/files/models/blob.bin": [b"downloaded\nslmos> "],
            "sched model load mlp /mnt/files/models/blob.bin": [b"loaded\nslmos> "],
            "sched model status": [b"mlp: staged\nslmos> "],
        }
    )

    with mock.patch.object(slm_modelctl, "open_shell", return_value=shell):
        with mock.patch.object(slm_modelctl, "run_upload", side_effect=AssertionError("should not upload when --http-url is used")):
            with patched_argv(
                slm_modelctl,
                [
                    "load",
                    "--target",
                    "pi-5-2",
                    "--transport",
                    "serial",
                    "--http-url",
                    "http://10.0.2.2/models/blob.bin",
                    "sched",
                    "mlp",
                    "/mnt/files/models/blob.bin",
                ],
            ):
                stdout = io.StringIO()
                with contextlib.redirect_stdout(stdout):
                    rc = slm_modelctl.main()

    assert rc == 0
    assert "mlp: staged" in stdout.getvalue()
    assert shell.commands == [
        "mkdir /mnt/files/models",
        "net init",
        "ifconfig",
        "ifconfig",
        "http get http://10.0.2.2/models/blob.bin /mnt/files/models/blob.bin",
        "sched model load mlp /mnt/files/models/blob.bin",
        "sched model status",
    ]


def test_modelctl_http_url_uses_lua_helper_when_command_too_long():
    long_url = "http://example.com/blob.bin?sig=" + ("a" * 1200)
    shell = FakeShell(
        {
            "mkdir /mnt/files/policies": [b"Already exists\nslmos> "],
            "mkdir /mnt/files": [b"Already exists\nslmos> "],
            "net init": [b"Network already initialized\nslmos> "],
            "ifconfig": [b"sl0: flags=UP,DHCP(bound)\nslmos> "],
            f"put {slm_modelctl.HTTP_FETCH_REMOTE_PATH} ": [],
            f"put -a {slm_modelctl.HTTP_FETCH_REMOTE_PATH} ": [],
            f"lua-admin {slm_modelctl.HTTP_FETCH_REMOTE_PATH}": [b"HTTP_FETCH_OK 200\nslmos> "],
            f"rm {slm_modelctl.HTTP_FETCH_REMOTE_PATH}": [b"ok\nslmos> "],
            "eviction model load xgboost /mnt/files/policies/blob.bin": [b"loaded\nslmos> "],
            "eviction model status": [b"xgboost: staged\nslmos> "],
        }
    )

    def run_command(command: str) -> bytes:
        shell.commands.append(command)
        if command.startswith(f"put {slm_modelctl.HTTP_FETCH_REMOTE_PATH} "):
            return b"ok\nslmos> "
        if command.startswith(f"put -a {slm_modelctl.HTTP_FETCH_REMOTE_PATH} "):
            return b"ok\nslmos> "
        outputs = shell.responses.get(command)
        assert outputs, f"unexpected command: {command}"
        return outputs.pop(0)

    shell.run_command = run_command  # type: ignore[assignment]

    with mock.patch.object(slm_modelctl, "open_shell", return_value=shell):
        with mock.patch.object(slm_modelctl, "run_upload", side_effect=AssertionError("should not upload when --http-url is used")):
            with patched_argv(
                slm_modelctl,
                [
                    "load",
                    "--target",
                    "pi-5-2",
                    "--http-url",
                    long_url,
                    "eviction",
                    "xgboost",
                ],
            ):
                stdout = io.StringIO()
                with contextlib.redirect_stdout(stdout):
                    rc = slm_modelctl.main()

    assert rc == 0
    assert "xgboost: staged" in stdout.getvalue()
    assert f"lua-admin {slm_modelctl.HTTP_FETCH_REMOTE_PATH}" in shell.commands
    assert not any(cmd.startswith("http get ") for cmd in shell.commands)


def test_modelctl_http_url_rejects_dhcp_failed_state():
    shell = FakeShell(
        {
            "mkdir /mnt/files/models": [b"Already exists\nslmos> "],
            "net init": [b"Network initialized successfully\nslmos> "],
            "ifconfig": [b"sl0: flags=UP,DHCP(failed)\nslmos> "],
        }
    )
    args = [
        "load",
        "--target",
        "pi-5-2",
        "--transport",
        "serial",
        "--http-url",
        "http://10.0.2.2/models/blob.bin",
        "sched",
        "mlp",
        "/mnt/files/models/blob.bin",
    ]
    with mock.patch.object(slm_modelctl, "open_shell", return_value=shell):
        with mock.patch.object(slm_modelctl, "run_upload", side_effect=AssertionError("should not upload when --http-url is used")):
            with patched_argv(slm_modelctl, args):
                try:
                    slm_modelctl.main()
                except RuntimeError as e:
                    assert "DHCP failed" in str(e)
                else:
                    assert False, "expected DHCP failure to raise"

    assert shell.commands == [
        "mkdir /mnt/files/models",
        "net init",
        "ifconfig",
    ]


def test_modelctl_doctor_checks_standard_paths_and_network():
    shell = FakeShell(
        {
            "stat /mnt/files/policies": [b"Type: Directory\nslmos> "],
            "stat /mnt/files/models": [b"Type: Directory\nslmos> "],
            "stat /mnt/files/autoload": [b"Type: Directory\nslmos> "],
            "ifconfig": [b"sl0: flags=UP,DHCP(bound)\nslmos> "],
        }
    )

    with mock.patch.object(slm_modelctl, "open_shell", return_value=shell):
        with patched_argv(
            slm_modelctl,
            [
                "doctor",
                "--target",
                "pi-5-2",
            ],
        ):
            stdout = io.StringIO()
            with contextlib.redirect_stdout(stdout):
                rc = slm_modelctl.main()

    assert rc == 0
    text = stdout.getvalue()
    assert "DIR OK /mnt/files/policies" in text
    assert "DIR OK /mnt/files/models" in text
    assert "DIR OK /mnt/files/autoload" in text
    assert "NETWORK ready" in text
    assert shell.commands == [
        "stat /mnt/files/policies",
        "stat /mnt/files/models",
        "stat /mnt/files/autoload",
        "ifconfig",
    ]


def test_modelctl_doctor_reports_missing_directory():
    shell = FakeShell(
        {
            "stat /mnt/files/policies": [b"Type: Directory\nslmos> "],
            "stat /mnt/files/models": [b"Command returned error: No such file or directory\nslmos> "],
            "stat /mnt/files/autoload": [b"Type: Directory\nslmos> "],
            "ifconfig": [b"sl0: flags=DOWN,DHCP(pending)\nslmos> "],
        }
    )

    with mock.patch.object(slm_modelctl, "open_shell", return_value=shell):
        with patched_argv(slm_modelctl, ["doctor", "--target", "pi-5-2"]):
            stdout = io.StringIO()
            with contextlib.redirect_stdout(stdout):
                rc = slm_modelctl.main()

    assert rc == 1
    text = stdout.getvalue()
    assert "DIR MISSING /mnt/files/models" in text
    assert "NETWORK down" in text


def test_modelctl_doctor_fails_when_network_not_ready():
    shell = FakeShell(
        {
            "stat /mnt/files/policies": [b"Type: Directory\nslmos> "],
            "stat /mnt/files/models": [b"Type: Directory\nslmos> "],
            "stat /mnt/files/autoload": [b"Type: Directory\nslmos> "],
            "ifconfig": [b"sl0: flags=UP,DHCP(pending)\nslmos> "],
        }
    )

    with mock.patch.object(slm_modelctl, "open_shell", return_value=shell):
        with patched_argv(slm_modelctl, ["doctor", "--target", "pi-5-2"]):
            stdout = io.StringIO()
            with contextlib.redirect_stdout(stdout):
                rc = slm_modelctl.main()

    assert rc == 1
    assert "NETWORK pending" in stdout.getvalue()


def test_modelctl_run_upload_uses_tool_dir_not_cwd():
    args = argparse.Namespace(
        protocol="auto",
        transport="telnet",
        port=2323,
        prompt="slmos> ",
        timeout=10.0,
        connect_retries=1,
        retry_delay=0.0,
        chunk_bytes=128,
        labctl=True,
        debug=False,
        target="pi-5-2",
    )

    with mock.patch.object(slm_modelctl.subprocess, "run") as run:
        slm_modelctl.run_upload(args, "local.blob", "/mnt/files/blob")

    cmd = run.call_args.args[0]
    assert cmd[0] == "python3"
    assert Path(cmd[1]).resolve() == (TOOLS_DIR / "slm-put.py").resolve()
    assert cmd[-3:] == ["pi-5-2", "local.blob", "/mnt/files/blob"]


def test_modelctl_telnet_shell_buffers_split_iac_sequences():
    _exercise_split_telnet_negotiation(slm_modelctl)


def test_modelctl_telnet_shell_buffers_split_subnegotiation():
    _exercise_split_telnet_subnegotiation(slm_modelctl)


def main() -> int:
    runner = TestRunner()
    runner.run("put_chunk_limits_respect_shell_line_budget", test_put_chunk_limits_respect_shell_line_budget)
    runner.run("put_upload_framed_resumes_and_finishes", test_put_upload_framed_resumes_and_finishes)
    runner.run("put_framed_resume_requires_exact_path_match", test_put_framed_resume_requires_exact_path_match)
    runner.run("put_framed_resume_requires_matching_prefix_checksum", test_put_framed_resume_requires_matching_prefix_checksum)
    runner.run("put_main_auto_falls_back_to_legacy_when_xput_missing", test_put_main_auto_falls_back_to_legacy_when_xput_missing)
    runner.run("put_main_preserves_relative_remote_path", test_put_main_preserves_relative_remote_path)
    runner.run("put_main_serial_labctl_does_not_resolve_network", test_put_main_serial_labctl_does_not_resolve_network)
    runner.run("put_legacy_no_resume_skips_truncate_for_absent_destination", test_put_legacy_no_resume_skips_truncate_for_absent_destination)
    runner.run("put_legacy_resume_restarts_when_destination_is_nonempty", test_put_legacy_resume_restarts_when_destination_is_nonempty)
    runner.run("put_framed_resume_normalizes_relative_remote_path", test_put_framed_resume_normalizes_relative_remote_path)
    runner.run("put_telnet_shell_buffers_split_iac_sequences", test_put_telnet_shell_buffers_split_iac_sequences)
    runner.run("put_telnet_shell_buffers_split_subnegotiation", test_put_telnet_shell_buffers_split_subnegotiation)
    runner.run("put_binary_replaces_other_contents", test_put_binary_replaces_other_contents)
    runner.run("put_binary_resumes_after_cut_connection", test_put_binary_resumes_after_cut_connection)
    runner.run("put_binary_restarts_when_partial_is_of_other_contents", test_put_binary_restarts_when_partial_is_of_other_contents)
    runner.run("put_binary_no_resume_sends_everything", test_put_binary_no_resume_sends_everything)
    runner.run("put_binary_sends_everything_if_partial_path_is_too_long", test_put_binary_sends_everything_if_partial_path_is_too_long)
    runner.run("put_binary_without_done_line_is_not_success", test_put_binary_without_done_line_is_not_success)
    runner.run("put_old_kernel_uses_framed_and_replaces", test_put_old_kernel_uses_framed_and_replaces)
    runner.run("put_binary_reports_refused_upload", test_put_binary_reports_refused_upload)
    runner.run("put_binary_refuses_an_offset_it_did_not_offer", test_put_binary_refuses_an_offset_it_did_not_offer)
    runner.run("put_suffix_matches_kernel", test_put_suffix_matches_kernel)
    runner.run("modelctl_parse_args_supports_legacy_apply_form", test_modelctl_parse_args_supports_legacy_apply_form)
    runner.run("modelctl_parse_args_accepts_http_source", test_modelctl_parse_args_accepts_http_source)
    runner.run("modelctl_parse_args_accepts_autoload_subcommands", test_modelctl_parse_args_accepts_autoload_subcommands)
    runner.run("modelctl_parse_args_reorders_autoload_before_subcommand", test_modelctl_parse_args_reorders_autoload_before_subcommand)
    runner.run("modelctl_parse_args_http_source_accepts_remote_path_override", test_modelctl_parse_args_http_source_accepts_remote_path_override)
    runner.run("modelctl_parse_args_rejects_sha256_without_http_url", test_modelctl_parse_args_rejects_sha256_without_http_url)
    runner.run("modelctl_default_remote_path_handles_windows_local_source", test_modelctl_default_remote_path_handles_windows_local_source)
    runner.run("modelctl_default_remote_path_uses_http_url_basename", test_modelctl_default_remote_path_uses_http_url_basename)
    runner.run("modelctl_validate_operator_blob_path_accepts_standard_roots", test_modelctl_validate_operator_blob_path_accepts_standard_roots)
    runner.run("modelctl_validate_operator_blob_path_rejects_system_managed_autoload_root", test_modelctl_validate_operator_blob_path_rejects_system_managed_autoload_root)
    runner.run("modelctl_validate_operator_blob_path_rejects_parent_escape_into_autoload", test_modelctl_validate_operator_blob_path_rejects_parent_escape_into_autoload)
    runner.run("modelctl_validate_operator_blob_path_rejects_nonstandard_root", test_modelctl_validate_operator_blob_path_rejects_nonstandard_root)
    runner.run("modelctl_parse_args_reorders_global_options_before_subcommand", test_modelctl_parse_args_reorders_global_options_before_subcommand)
    runner.run("modelctl_parse_args_reorders_http_globals_before_subcommand", test_modelctl_parse_args_reorders_http_globals_before_subcommand)
    runner.run("modelctl_legacy_path_named_like_subcommand_stays_positional", test_modelctl_legacy_path_named_like_subcommand_stays_positional)
    runner.run("modelctl_infer_probe_policy_maps_scheduler_kinds", test_modelctl_infer_probe_policy_maps_scheduler_kinds)
    runner.run("modelctl_probe_scheduler_runs_create_sample_and_cleanup", test_modelctl_probe_scheduler_runs_create_sample_and_cleanup)
    runner.run("modelctl_probe_scheduler_serial_reuses_existing_shell", test_modelctl_probe_scheduler_serial_reuses_existing_shell)
    runner.run("modelctl_apply_probe_raw_invokes_probe_with_inferred_policy", test_modelctl_apply_probe_raw_invokes_probe_with_inferred_policy)
    runner.run("modelctl_load_with_autoload_sets_and_shows_autoload_status", test_modelctl_load_with_autoload_sets_and_shows_autoload_status)
    runner.run("modelctl_autoload_set_shows_autoload_status", test_modelctl_autoload_set_shows_autoload_status)
    runner.run("modelctl_autoload_set_rejects_system_managed_autoload_path", test_modelctl_autoload_set_rejects_system_managed_autoload_path)
    runner.run("modelctl_autoload_clear_shows_autoload_status", test_modelctl_autoload_clear_shows_autoload_status)
    runner.run("modelctl_apply_http_url_fetches_on_device", test_modelctl_apply_http_url_fetches_on_device)
    runner.run("modelctl_load_http_url_serial_initializes_network_first", test_modelctl_load_http_url_serial_initializes_network_first)
    runner.run("modelctl_http_url_uses_lua_helper_when_command_too_long", test_modelctl_http_url_uses_lua_helper_when_command_too_long)
    runner.run("modelctl_http_url_rejects_dhcp_failed_state", test_modelctl_http_url_rejects_dhcp_failed_state)
    runner.run("modelctl_doctor_checks_standard_paths_and_network", test_modelctl_doctor_checks_standard_paths_and_network)
    runner.run("modelctl_doctor_reports_missing_directory", test_modelctl_doctor_reports_missing_directory)
    runner.run("modelctl_doctor_fails_when_network_not_ready", test_modelctl_doctor_fails_when_network_not_ready)
    runner.run("modelctl_run_upload_uses_tool_dir_not_cwd", test_modelctl_run_upload_uses_tool_dir_not_cwd)
    runner.run("modelctl_telnet_shell_buffers_split_iac_sequences", test_modelctl_telnet_shell_buffers_split_iac_sequences)
    runner.run("modelctl_telnet_shell_buffers_split_subnegotiation", test_modelctl_telnet_shell_buffers_split_subnegotiation)
    return runner.summary()


if __name__ == "__main__":
    sys.exit(main())
