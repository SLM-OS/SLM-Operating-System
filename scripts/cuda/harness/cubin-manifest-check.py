#!/usr/bin/env python3
"""Check that cubins hold the SASS SLM-OS ships, and list their kernels (#1488).

A benchmark under JetPack says something about SLM-OS only when it runs the
same machine code. This compares the code section of every kernel in the given
cubins with its sha256 in scripts/cuda/slm/MANIFEST.json, from which the kernel
image is built.

    cubin-manifest-check.py [--list FILE] <cubin>... [--extra <cubin>...]
                            [--need NAME]...

Every kernel of the cubins before --extra must be in the manifest and match.
Those after --extra are comparison variants or mutants: they are listed, not
judged. --need NAME fails unless a matching shipped kernel has that name.
--list writes one line per kernel, "<name> <cubin file name> <mangled name>",
the first cubin that has a name winning; gqa_bench reads it.

Prints one line per kernel. Exit status 1 when a kernel differs or is missing.
"""
import argparse
import hashlib
import importlib.util
import json
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location("oplib_extract", HERE.parent / "oplib-extract.py")
ox = importlib.util.module_from_spec(spec)
spec.loader.exec_module(ox)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("cubins", nargs="+")
    ap.add_argument("--extra", nargs="+", default=[])
    ap.add_argument("--need", action="append", default=[])
    ap.add_argument("--list", dest="listing")
    args = ap.parse_args()
    manifest = json.loads((HERE.parent / "slm" / "MANIFEST.json").read_text())
    want = {e["name"]: e for e in manifest["entries"]}
    print(f"manifest: {manifest['toolkit']}, {len(want)} kernels")
    bad = 0
    seen = {}
    shipped = set()
    for path, judge in [(c, True) for c in args.cubins] + [(c, False) for c in args.extra]:
        for name, k in sorted(ox.read_kernels(path).items()):
            sha = hashlib.sha256(k["code"]).hexdigest()
            if not judge:
                verdict = "extra (not shipped)"
            elif name not in want:
                verdict = "NOT IN THE MANIFEST"
                bad += 1
            elif sha != want[name]["sha256"] or k["regs"] != want[name]["regs"] \
                    or k["smem"] != want[name]["smem_bytes"]:
                verdict = "DIFFERS from the manifest"
                bad += 1
            else:
                verdict = "matches the manifest"
                shipped.add(name)
            print(f"{Path(path).name} {name}: regs {k['regs']} smem {k['smem']} "
                  f"code {len(k['code'])} B sha256 {sha}: {verdict}")
            seen.setdefault(name, (Path(path).name, k["mangled"]))
    for name in args.need:
        if name not in shipped:
            print(f"{name}: no matching shipped kernel in these cubins")
            bad += 1
    if args.listing:
        Path(args.listing).write_text(
            "".join(f"{n} {c} {m}\n" for n, (c, m) in sorted(seen.items())))
    print("cubin-manifest-check: " + (f"FAIL ({bad})" if bad else "PASS"))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
