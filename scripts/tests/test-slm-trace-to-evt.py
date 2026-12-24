#!/usr/bin/env python3
"""Tests for scripts/slm-trace-to-evt.py: SAT1 version 1 and 2 to EVT1."""

import importlib.util
import os
import struct
import subprocess
import sys
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
SCRIPT = os.path.join(ROOT, "scripts", "slm-trace-to-evt.py")
REVIEW = os.path.join(ROOT, "docs", "evidence", "eviction-review-1")
MB = 1024 * 1024


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    mod = importlib.util.module_from_spec(spec)
    sys.dont_write_bytecode = True
    spec.loader.exec_module(mod)
    return mod


# The reader of the committed EVT1 files, written apart from this converter.
evt1 = load("evt1", os.path.join(REVIEW, "generators", "evt1.py"))
conv = load("conv", SCRIPT)


def sat(version, recs, dropped=0):
    return (b"SAT1" + struct.pack("<IIIQQ", version, 16, 0, len(recs), dropped)
            + b"".join(struct.pack("<BBhIQ", *r) for r in recs))


class Converter(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)

    def run_on(self, data, *args):
        src, dst = os.path.join(self.dir.name, "t.sat"), os.path.join(self.dir.name, "t.evt")
        with open(src, "wb") as f:
            f.write(data)
        p = subprocess.run([sys.executable, SCRIPT, src, dst, *args], capture_output=True, text=True)
        return p, dst

    def records(self, data, *args):
        p, dst = self.run_on(data, *args)
        self.assertEqual(p.returncode, 0, p.stderr)
        _, scenarios = evt1.read(dst)
        self.assertEqual(len(scenarios), 1)
        self.assertEqual(scenarios[0][0], "t")
        return scenarios[0][1]

    RECS = [
        (0, 1, -1, 100, 5 * MB),              # model 1, block 2
        (0, 1, 0, 4 * MB, 5 * MB),            # blocks 2-4; 2 again is left out
        (1, 1, 0, 64, 3 * MB),                # K append, block 1
        (4, 1, 0, 2 * MB, 0),                 # V view, block 0
        (0, 1, 0, 8, 8 * MB),                 # block 4 again, KV in between
        (0, 3, 0, 8, 8 * MB),                 # another model's block 4
        (0, 3, 0, 0, 0),                      # empty
        (3, 3, 0, 2 * MB + 1, 0),             # K view, blocks 0-1
    ]

    def test_version_2_keeps_models_apart(self):
        self.assertEqual(self.records(sat(2, self.RECS)), [
            (1, 0, 0, 2), (1, 0, 0, 3), (1, 0, 0, 4), (1, 1, 0, 1), (1, 1, 0, 0x4000),
            (3, 0, 0, 4), (3, 1, 0, 0), (3, 1, 0, 1),
        ])

    def test_weights_only(self):
        self.assertEqual(self.records(sat(2, self.RECS), "--weights-only"),
                         [(1, 0, 0, 2), (1, 0, 0, 3), (1, 0, 0, 4), (3, 0, 0, 4)])

    def test_version_1_is_model_0(self):
        # Whatever the pad byte holds.
        self.assertEqual(self.records(sat(1, self.RECS), "--weights-only"),
                         [(0, 0, 0, 2), (0, 0, 0, 3), (0, 0, 0, 4)])

    def test_committed_version_1_files_still_read(self):
        for name in ("llama-3.2-1b", "qwen2.5-1.5b"):
            path = os.path.join(REVIEW, "real", "sat", name + ".sat")
            version, recs, dropped = conv.read_sat(path)
            self.assertEqual((version, dropped), (1, 0))
            weights = [r for r in conv.convert(recs) if r[1] == 0]
            self.assertGreater(len(weights), 1000)
            self.assertGreater(len(set(weights)), 300)

    def test_bad_input_is_refused(self):
        good = sat(2, self.RECS)
        for data in (b"", b"EVT1" + good[4:], sat(3, self.RECS), good[:-1], good + b"\0" * 16,
                     sat(2, self.RECS, dropped=1), sat(2, [(9, 0, 0, 1, 0)]),
                     sat(2, [(0, 0, 0, 1, 0x4000 * 2 * MB)])):
            p, dst = self.run_on(data)
            self.assertEqual(p.returncode, 1, data[:32])
            self.assertIn("slm-trace-to-evt:", p.stderr)
            self.assertFalse(os.path.exists(dst))


if __name__ == "__main__":
    unittest.main(warnings="ignore")  # evt1.read leaves its file open
