#!/usr/bin/env python3
"""Tests for the gate on CI's build cells (#1570).

A build cell that fails must fail CI unless the ALLOWED_TO_FAIL list in
.github/workflows/build-matrix.yml names it. Covers the list's validation
(scripts/ci/build_matrix.py), the cell's exit code (build_cell.sh, with a stub
`make`), the summary's verdict (summarize.py) and the workflow's own list and
wiring. Needs no toolchain and no network.
"""

import json
import os
import re
import subprocess
import sys
import tempfile
import textwrap
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CI = os.path.join(ROOT, "scripts", "ci")
WORKFLOW = os.path.join(ROOT, ".github", "workflows", "build-matrix.yml")


def run(cmd, **env):
    return subprocess.run(cmd, cwd=ROOT, env={**os.environ, **env}, text=True,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE)


def plan(allowed):
    return run([sys.executable, os.path.join(CI, "build_matrix.py"), "github"], ALLOWED_TO_FAIL=allowed)


def workflow():
    with open(WORKFLOW) as f:
        return f.read()


class AllowedList(unittest.TestCase):
    def flags(self, allowed):
        r = plan(allowed)
        self.assertEqual(r.returncode, 0, r.stderr)
        cells = json.loads(r.stdout.removeprefix("matrix="))["include"]
        self.assertTrue(all(isinstance(c["allowed_to_fail"], bool) for c in cells))
        return [c["id"] for c in cells if c["allowed_to_fail"]]

    def rejected(self, allowed, message):
        r = plan(allowed)
        self.assertNotEqual(r.returncode, 0)
        self.assertIn("::error", r.stderr)
        self.assertIn(message, r.stderr)
        self.assertNotIn("matrix=", r.stdout)

    def test_listed_cells_are_marked(self):
        self.assertEqual(self.flags("pi5-wide  # #1597\n\n# a comment line\nqemu-wide # #1597 why\n"),
                         ["qemu-wide", "pi5-wide"])

    def test_empty_list(self):
        self.assertEqual(self.flags(""), [])

    def test_bad_entries_rejected(self):
        self.rejected("pi5-wyde  # #1597\n", "'pi5-wyde' is not a cell")
        self.rejected("x86-NET_SSHD=ON  # #1\n", "is not a cell")  # a skipped cell
        self.rejected("pi5-wide\n", "'pi5-wide' has no issue number")
        self.rejected("pi5-wide  # broken\n", "'pi5-wide' has no issue number")
        self.rejected("pi5-wide  # #1\npi5-wide  # #1\n", "'pi5-wide' is listed twice")

    def test_list_in_workflow_is_valid(self):
        m = re.search(r"^( +)ALLOWED_TO_FAIL: \|\n((?:\1 .*\n|\s*\n)*)", workflow(), re.M)
        self.assertIsNotNone(m, "no ALLOWED_TO_FAIL block in the workflow")
        listed = [line for line in m[2].splitlines() if line.strip() and line.strip()[0] != "#"]
        self.assertEqual(len(self.flags(textwrap.dedent(m[2]))), len(listed))


class Workflow(unittest.TestCase):
    def test_wiring(self):
        text = workflow()
        self.assertEqual(re.findall(r"^ *continue-on-error: (.*)$", text, re.M),
                         ["${{ matrix.allowed_to_fail }}"])
        summary = text[text.index("\n  summary:\n"):]
        self.assertIn("\n    if: always()\n", summary)
        self.assertIn("\n    needs: [plan, build]\n", summary)


class BuildCell(unittest.TestCase):
    def build(self, make_rc):
        with tempfile.TemporaryDirectory() as d:
            stub = os.path.join(d, "make")
            with open(stub, "w") as f:
                f.write(f"#!/bin/sh\necho 'x.c:1: warning: w'\nexit {make_rc}\n")
            os.chmod(stub, 0o755)
            r = run(["bash", os.path.join(CI, "build_cell.sh")], PATH=d + ":" + os.environ["PATH"],
                    CELL_ID="qemu-default", CELL_PLATFORM="QEMU_VIRT", CELL_TARGET="kernel",
                    CELL_MAKE_ARGS="", CELL_EXTRA_CMAKE="", CELL_OUT=d + "/out")
            with open(d + "/out/result.json") as f:
                result = json.load(f)
            self.assertTrue(os.path.getsize(d + "/out/build.log"))
            return r.returncode, result["status"], result["rc"]

    def test_failed_build_fails_the_cell_and_is_recorded(self):
        self.assertEqual(self.build(2), (2, "fail", 2))

    def test_good_build_passes(self):
        self.assertEqual(self.build(0), (0, "ok", 0))


class Summary(unittest.TestCase):
    def summarize(self, matrix, results, build_result="success"):
        """matrix: {id: allowed}, or None for no plan output; results: {id: rc}."""
        with tempfile.TemporaryDirectory() as d:
            for cid, rc in results.items():
                os.makedirs(f"{d}/ci-out/cell-{cid}")
                with open(f"{d}/ci-out/cell-{cid}/result.json", "w") as f:
                    json.dump(dict(id=cid, platform="QEMU_VIRT", target="kernel", make_args="",
                                   extra_cmake="", rc=rc, status="fail" if rc else "ok", seconds=1,
                                   warnings_total=0, warnings_unique=0, notes=[], first_errors=[]), f)
            with open(f"{d}/matrix.json", "w") as f:
                if matrix is not None:
                    json.dump(dict(include=[dict(id=c, allowed_to_fail=a) for c, a in matrix.items()]), f)
            r = run([sys.executable, os.path.join(CI, "summarize.py"), f"{d}/ci-out", f"{d}/matrix.json",
                     f"{d}/summary.json"], BUILD_RESULT=build_result)
            self.assertIn("## Build matrix:", r.stdout, r.stderr)
            self.assertTrue(os.path.isfile(f"{d}/summary.json"))
            return r

    def passes(self, *args):
        r = self.summarize(*args)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertNotIn("::error", r.stderr)
        return r

    def fails(self, message, *args):
        r = self.summarize(*args)
        self.assertEqual(r.returncode, 1, r.stderr)
        self.assertIn("::error", r.stderr)
        self.assertIn(message, r.stderr)

    def test_all_built(self):
        self.assertNotIn("::warning", self.passes({"a": False, "b": False}, {"a": 0, "b": 0}).stderr)

    def test_gating_cell_failed(self):
        self.fails("1 cell(s) failed: b", {"a": False, "b": False}, {"a": 0, "b": 2}, "failure")

    def test_allowed_cell_failed(self):
        r = self.passes({"a": False, "b": True}, {"a": 0, "b": 2})
        self.assertIn("| `b` | kernel | fail (allowed) |", r.stdout)
        self.assertNotIn("::warning", r.stderr)

    def test_gating_cell_without_result(self):
        self.fails("1 cell(s) have no result", {"a": False, "b": False}, {"a": 0})
        self.fails("1 cell(s) have no result", {"a": False}, {})

    def test_allowed_cell_without_result(self):
        # GitHub's result for the build job when a cell allowed to fail times out.
        r = self.passes({"a": False, "b": True}, {"a": 0}, "cancelled")
        self.assertIn("no result (allowed)", r.stdout)

    def test_allowed_cell_built_gives_warning(self):
        r = self.passes({"a": False, "b": True}, {"a": 0, "b": 0})
        self.assertRegex(r.stderr, r"::warning .*allowed to fail, but built.*: b\n")

    def test_no_matrix(self):
        self.fails("no build matrix", None, {}, "skipped")

    def test_job_failed_after_a_good_build(self):
        self.fails("a build job failed", {"a": False}, {"a": 0}, "failure")


if __name__ == "__main__":
    unittest.main()
