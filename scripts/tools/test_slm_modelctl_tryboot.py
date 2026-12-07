#!/usr/bin/env python3
"""
Host tests for slm-modelctl.py --tryboot login: the password comes from
$SLMOS_MODELCTL_PASSWORD or a getpass prompt, never from the source, and a
key login needs none. Part of `make test` (test-slm-modelctl-host).

No pytest dependency:
    python3 scripts/tools/test_slm_modelctl_tryboot.py

The end-to-end cases put a fake `labctl` first on PATH. It plays the
board's side of `labctl ssh` over the pty: an optional password prompt
(echo off, like ssh), then a shell prompt, then it records the command it
receives and disconnects. The fake reports only whether the password it
read matched, never the password itself. Test passwords are random per
run.
"""

from __future__ import annotations

import importlib.util
import os
import secrets
import stat
import sys
import tempfile
import time
from pathlib import Path
from unittest import mock


REPO_ROOT = Path(__file__).resolve().parents[2]
SCRIPT = REPO_ROOT / "scripts/tools/slm-modelctl.py"

spec = importlib.util.spec_from_file_location("slm_modelctl", SCRIPT)
assert spec and spec.loader
mc = importlib.util.module_from_spec(spec)
spec.loader.exec_module(mc)

ENV = mc.TRYBOOT_PASSWORD_ENV

FAKE_LABCTL = r"""#!/bin/sh
# Fake `labctl ssh <target>` for test_slm_modelctl_tryboot.py.
log="$FAKE_LABCTL_LOG"
if [ "$FAKE_LABCTL_MODE" = password ]; then
    tries=0
    while :; do
        printf 'pi@board password: '
        stty -echo 2>/dev/null
        IFS= read -r pw || exit 1
        stty echo 2>/dev/null
        printf '\n'
        if [ "$pw" = "$FAKE_LABCTL_EXPECT" ]; then
            echo "password-ok" >> "$log"
            break
        fi
        echo "password-bad" >> "$log"
        printf 'Permission denied, please try again.\n'
        tries=$((tries + 1))
        [ "$tries" -ge 3 ] && exit 255
    done
fi
printf 'Linux board 6.12\npi@board:~ $ '
IFS= read -r cmd || exit 1
echo "cmd:$cmd" >> "$log"
echo 'Connection to board closed by remote host.'
exit 0
"""


class TestRunner:
    def __init__(self) -> None:
        self.passes = 0
        self.fails: list[str] = []

    def run(self, name: str, fn) -> None:
        try:
            fn()
            print(f"[PASS] {name}")
            self.passes += 1
        except AssertionError as e:
            print(f"[FAIL] {name}: {e}")
            self.fails.append(name)
        except Exception as e:  # noqa: BLE001 - report any crash as a failure
            print(f"[FAIL] {name}: {type(e).__name__}: {e}")
            self.fails.append(name)

    def summary(self) -> int:
        total = self.passes + len(self.fails)
        print(f"{self.passes}/{total} passed")
        return 1 if self.fails else 0


# --- tryboot_password() ------------------------------------------------------

def test_password_read_from_environment():
    pw = secrets.token_hex(8)
    got = mc.tryboot_password("pi-5-x", environ={ENV: pw}, stdin_isatty=False,
                              prompt_fn=lambda _p: "unused")
    assert got == pw, "did not return the environment value"


def test_environment_wins_over_prompt():
    pw = secrets.token_hex(8)
    asked = []
    got = mc.tryboot_password("pi-5-x", environ={ENV: pw}, stdin_isatty=True,
                              prompt_fn=lambda p: asked.append(p) or "other")
    assert got == pw and not asked, "prompted although the variable was set"


def test_missing_password_fails_clearly_without_terminal():
    try:
        mc.tryboot_password("pi-5-x", environ={}, stdin_isatty=False)
    except mc.TrybootPasswordUnavailable as e:
        msg = str(e)
        assert ENV in msg, "error does not name the environment variable"
        assert "pi-5-x" in msg, "error does not name the target"
        assert "SSH key" in msg, "error does not mention key login"
        return
    raise AssertionError("no error when the password is missing")


def test_empty_variable_counts_as_missing():
    try:
        mc.tryboot_password("pi-5-x", environ={ENV: ""}, stdin_isatty=False)
    except mc.TrybootPasswordUnavailable:
        return
    raise AssertionError("empty variable accepted as a password")


def test_prompts_with_getpass_on_a_terminal():
    pw = secrets.token_hex(8)
    prompts: list[str] = []
    got = mc.tryboot_password("pi-5-x", environ={}, stdin_isatty=True,
                              prompt_fn=lambda p: prompts.append(p) or pw)
    assert got == pw, "prompt answer not returned"
    assert len(prompts) == 1 and "pi-5-x" in prompts[0], "prompt text wrong"
    assert pw not in prompts[0]


def test_default_prompt_is_getpass():
    pw = secrets.token_hex(8)
    with mock.patch.object(mc.getpass, "getpass", return_value=pw) as gp:
        got = mc.tryboot_password("pi-5-x", environ={}, stdin_isatty=True)
    assert got == pw and gp.call_count == 1, "getpass.getpass not used"


def test_empty_prompt_answer_fails_clearly():
    try:
        mc.tryboot_password("pi-5-x", environ={}, stdin_isatty=True,
                            prompt_fn=lambda _p: "")
    except mc.TrybootPasswordUnavailable as e:
        assert ENV in str(e)
        return
    raise AssertionError("empty prompt answer accepted")


def test_source_has_no_password_literal():
    # The only bytes the login loop types are the password from
    # tryboot_password() and the reboot command.
    src = SCRIPT.read_text()
    body = src[src.index("def tryboot_to_slmos("):src.index("def run_shell_command(")]
    typed = [ln.strip() for ln in body.splitlines() if "write_line(" in ln
             and "def write_line" not in ln]
    assert typed == ['write_line(password.encode())',
                     'write_line(b"sudo reboot \'0 tryboot\'")'], typed


# --- tryboot_to_slmos() end to end against a fake labctl ---------------------

class FakeLabctl:
    def __init__(self, mode: str, expect: str = "") -> None:
        self.dir = tempfile.TemporaryDirectory()
        d = Path(self.dir.name)
        exe = d / "labctl"
        exe.write_text(FAKE_LABCTL)
        exe.chmod(exe.stat().st_mode | stat.S_IXUSR)
        self.log = d / "log"
        self.log.write_text("")
        self.env = {
            "PATH": f"{d}{os.pathsep}{os.environ.get('PATH', '')}",
            "FAKE_LABCTL_MODE": mode,
            "FAKE_LABCTL_EXPECT": expect,
            "FAKE_LABCTL_LOG": str(self.log),
        }

    def lines(self) -> list[str]:
        return self.log.read_text().split()

    def close(self) -> None:
        self.dir.cleanup()


def _run(fake: FakeLabctl, extra_env: dict[str, str], isatty: bool = False):
    env = {k: v for k, v in os.environ.items() if k != ENV}
    env.update(fake.env)
    env.update(extra_env)
    with mock.patch.dict(os.environ, env, clear=True), \
            mock.patch.object(mc.sys.stdin, "isatty", return_value=isatty):
        mc.tryboot_to_slmos("pi-5-x", settle_s=0)


def test_e2e_password_from_environment_reaches_login():
    pw = secrets.token_hex(12)
    fake = FakeLabctl("password", expect=pw)
    try:
        _run(fake, {ENV: pw})
        lines = fake.lines()
        assert lines[:1] == ["password-ok"], f"login log: {lines}"
        assert "cmd:sudo" in lines, f"reboot not sent: {lines}"
    finally:
        fake.close()


def test_e2e_key_login_needs_no_password():
    fake = FakeLabctl("key")
    try:
        _run(fake, {})  # no variable, no terminal: must not be asked
        assert fake.lines()[:1] == ["cmd:sudo"], fake.lines()
    finally:
        fake.close()


def test_e2e_missing_password_fails_clearly():
    fake = FakeLabctl("password", expect=secrets.token_hex(12))
    t0 = time.monotonic()
    try:
        _run(fake, {}, isatty=False)
    except mc.TrybootPasswordUnavailable as e:
        assert ENV in str(e), str(e)
        assert time.monotonic() - t0 < 20, "took the full login timeout"
        assert "cmd:sudo" not in fake.lines(), "rebooted without logging in"
        return
    finally:
        fake.close()
    raise AssertionError("no error when the password is missing")


def test_e2e_wrong_password_is_reported_not_retried():
    fake = FakeLabctl("password", expect=secrets.token_hex(12))
    wrong = secrets.token_hex(12)
    try:
        _run(fake, {ENV: wrong})
    except RuntimeError as e:
        msg = str(e)
        assert "rejected" in msg and ENV in msg, msg
        assert wrong not in msg, "error message contains the password"
        assert fake.lines().count("password-bad") == 1, fake.lines()
        return
    finally:
        fake.close()
    raise AssertionError("wrong password not reported")


def main() -> int:
    r = TestRunner()
    for name, fn in list(globals().items()):
        if name.startswith("test_") and callable(fn):
            r.run(name, fn)
    return r.summary()


if __name__ == "__main__":
    sys.exit(main())
