#!/usr/bin/env python3
"""Summarise and judge the build-matrix cells written by scripts/ci/build_cell.sh.

usage: summarize.py <dir with one sub-directory per cell> <matrix.json> [summary.json]

matrix.json is the matrix the run built (build_matrix.py github). Exits 1 if a
cell in it failed or left no result (cancelled, timed out, artifact missing),
unless the cell is allowed to fail; also if the matrix is empty, or if
$BUILD_RESULT (the result of the workflow's build job) is not "success"
although every gating cell has a good result: after "Re-run all jobs" those
can be an earlier attempt's (#1619). One exception: it is "cancelled" when an
allowed cell times out, so that passes if an allowed cell did not build. An
allowed cell that builds gives a warning: its line in the workflow's
ALLOWED_TO_FAIL can go. The errors and warnings are GitHub annotations on
stderr.

Prints a Markdown table (for $GITHUB_STEP_SUMMARY): cell, build ok/fail,
warning count, and "new" warnings -- unique warning lines that the cell has
and its platform's default cell (`<platform>-default`) does not.
"""

import json
import os
import sys
from collections import defaultdict


def load(root):
    cells = {}
    if not os.path.isdir(root):  # no cell uploaded anything
        return cells
    for name in sorted(os.listdir(root)):
        d = os.path.join(root, name)
        rj = os.path.join(d, "result.json")
        if not os.path.isfile(rj):
            continue
        with open(rj) as f:
            r = json.load(f)
        wp = os.path.join(d, "warnings.txt")
        r["warnings"] = set(open(wp).read().splitlines()) if os.path.isfile(wp) else set()
        cells[r["id"]] = r
    return cells


def load_matrix(path):
    """{cell id: allowed to fail}; empty if the plan job produced no matrix."""
    with open(path) as f:
        text = f.read()
    if not text.strip():
        return {}
    return {c["id"]: c["allowed_to_fail"] for c in json.loads(text)["include"]}


def judge(cells, matrix, build_result):
    """Returns (errors, warnings), each a list of messages."""
    errors, warnings = [], []
    if not matrix:
        errors.append("no build matrix: the plan job failed or was cancelled")
    ok = {c for c in cells if cells[c]["status"] == "ok"}
    gating = [c for c in matrix if not matrix[c]]
    failed = [c for c in gating if c in cells and c not in ok]
    missing = [c for c in gating if c not in cells]
    if failed:
        errors.append(f"{len(failed)} cell(s) failed: {', '.join(failed)}")
    if missing:
        errors.append(f"{len(missing)} cell(s) have no result (cancelled, timed out or "
                      f"artifact missing): {', '.join(missing)}")
    # An allowed cell that fails leaves the job's result "success"; one that
    # times out makes it "cancelled".
    explained = build_result == "cancelled" and any(matrix[c] and c not in ok for c in matrix)
    if build_result != "success" and not explained and not errors:
        errors.append(f"the build job's result is {build_result!r} although every gating cell has "
                      "a good result; they may be an earlier attempt's")
    fixed = [c for c in matrix if matrix[c] and c in ok]
    if fixed:
        warnings.append("allowed to fail, but built: remove from ALLOWED_TO_FAIL in "
                        f".github/workflows/build-matrix.yml: {', '.join(fixed)}")
    return errors, warnings


def main():
    root = sys.argv[1]
    cells = load(root)
    matrix = load_matrix(sys.argv[2])
    errors, warnings = judge(cells, matrix, os.environ.get("BUILD_RESULT", ""))
    base = {r["platform"]: r for r in cells.values() if r["id"].endswith("-default")}
    rows, out = [], []
    by_status = defaultdict(int)
    for cid in sorted(cells, key=lambda c: (cells[c]["platform"], c)):
        r = cells[cid]
        b = base.get(r["platform"])
        if b is None or cid == b["id"]:
            new = set()
            new_s = "baseline" if b is not None else "n/a (no baseline)"
        elif b["status"] != "ok":
            new = set()
            new_s = "n/a (baseline failed)"
        else:
            new = r["warnings"] - b["warnings"]
            new_s = str(len(new))
        by_status[r["status"]] += 1
        allowed = matrix.get(cid, False)
        if r["status"] == "ok":
            build = "ok (on the allowed-to-fail list)" if allowed else "ok"
        else:
            build = "fail (allowed)" if allowed else "**FAIL**"
        rows.append(f"| `{cid}` | {r['target']} | {build} "
                    f"| {r['warnings_total']} | {new_s} | {r['seconds']} | {'; '.join(r['notes'])} |")
        out.append(dict(id=cid, platform=r["platform"], target=r["target"], status=r["status"],
                        allowed_to_fail=allowed, rc=r["rc"], warnings_total=r["warnings_total"],
                        warnings_unique=r["warnings_unique"], new_warnings=sorted(new),
                        notes=r["notes"], first_errors=r["first_errors"],
                        make_args=r["make_args"], extra_cmake=r["extra_cmake"]))
    for cid in matrix:
        if cid not in cells:
            rows.append(f"| `{cid}` | | {'no result (allowed)' if matrix[cid] else '**NO RESULT**'} | | | | |")
    none = sum(c not in cells for c in matrix)
    print(f"## Build matrix: {by_status['ok']} ok, {by_status['fail']} failed, "
          f"{none} without a result, {len(matrix)} cells\n")
    for level, messages in (("error", errors), ("warning", warnings)):
        for m in messages:
            print(f"- **{level}:** {m}")
            print(f"::{level} title=Build matrix::{m}", file=sys.stderr)
    print("\nA failed cell fails this job unless it is allowed to fail; compiler warnings never do. "
          "\"New\" = unique warning lines absent from the platform's default cell.\n")
    print("| Cell | Target | Build | Warnings | New warnings | Seconds | Notes |")
    print("|---|---|---|---|---|---|---|")
    print("\n".join(rows))
    fails = [o for o in out if o["status"] != "ok"]
    if fails:
        print("\n### First error lines of failed cells\n")
        for o in fails:
            print(f"<details><summary><code>{o['id']}</code> (rc={o['rc']})</summary>\n\n```")
            print("\n".join(o["first_errors"][:15]) or "(no error lines matched; see build.log)")
            print("```\n</details>\n")
    neww = [o for o in out if o["new_warnings"]]
    if neww:
        print("\n### New warnings\n")
        for o in neww:
            print(f"<details><summary><code>{o['id']}</code>: {len(o['new_warnings'])}</summary>\n\n```")
            print("\n".join(o["new_warnings"][:50]))
            print("```\n</details>\n")
    if len(sys.argv) > 3:
        with open(sys.argv[3], "w") as f:
            json.dump(out, f, indent=1)
    sys.exit(1 if errors else 0)


if __name__ == "__main__":
    main()
