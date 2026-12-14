#!/usr/bin/env python3
"""Builds docs/archive/structural/eviction-review-1.md from report-template.md and the
generated tables (results/analysis.md, results/real-analysis.md, results/perm-summary.md,
results/breakeven.md) plus report-parts/*.md, so every number in the report's tables is
the scripts' output. Usage: python3 assemble_report.py"""
import os, re
here = os.path.dirname(os.path.abspath(__file__))
R = lambda p: open(os.path.join(here, p)).read()

def section(text, start, stop):
    i = text.index(start)
    j = text.index(stop, i + len(start)) if stop else len(text)
    return text[i:j].strip()

def demote(text, n=1):
    return re.sub(r"^(#+) ", lambda m: "#" * (len(m.group(1)) + n) + " ", text, flags=re.M)

a = R("results/analysis.md")
head = section(a, "## Headline", "## Tally").split("\n", 1)[1].strip()
tally = section(a, "## Tally", None)
fam = section(a, "### loop", "## Set `pagesim`")
fam = re.sub(r"^### (\w+) \(split: ood-literature\)", r"#### \1", fam, flags=re.M)
pg = section(a, "### pagesim (split: id-heldout-scenario)", "## Headline")
pg = pg.replace("## Set `train`: 8 traces, 8 points, 0 comparisons", "")
pg = re.sub(r"^### pagesim \(split: ([\w-]+)\)", r"#### \1", pg, flags=re.M)
fam_block = ("### 5.1 Out of distribution: literature families\n\n" + fam +
             "\n\n#### Verdict tally (95 % interval against the best simple policy)\n\n" + tally.split("\n", 1)[1].strip())
real = demote(R("results/real-analysis.md").strip(), 1)
out = R("report-template.md")
for k, v in {"HEADLINE": head, "FAMILIES": fam_block, "PAGESIM": pg, "REAL": real,
             "PERM": R("results/perm-summary.md").strip(), "BREAKEVEN": R("results/breakeven.md").strip(),
             "ISSUES": R("report-parts/issues.md").strip(), "DISSENT": R("report-parts/dissent.md").strip(),
             "REALLINE": R("report-parts/realline.md").strip(),
             "DECISIONS": R("results/learned-decisions.md").strip()}.items():
    tag = f"<!--{k}-->"
    assert tag in out, tag
    out = out.replace(tag, v)
assert "<!--" not in out
dst = os.path.join(here, "..", "..", "archive", "structural", "eviction-review-1.md")
open(dst, "w").write(out)
print("wrote", os.path.normpath(dst), len(out.splitlines()), "lines")
