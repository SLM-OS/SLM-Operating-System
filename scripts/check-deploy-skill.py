#!/usr/bin/env python3
"""check-deploy-skill.py - SLM-OS's deploy skill is still SLM-OS's own.

labctl's installer (`labctl skill install --force`) once replaced
.claude/skills/deploy-and-test/SKILL.md with labctl's generic deploy skill
(Embedded-Lab-Control#106), dropping the Jetson UEFI-direct path and the lab
rules. This check fails when any marker of the SLM-OS skill is missing, so
`make test` catches a replacement before it is committed.

Usage: check-deploy-skill.py [--root DIR] [SKILL.md]
"""
import argparse
import os
import sys

DEFAULT = ".claude/skills/deploy-and-test/SKILL.md"

# (what it guards, text that must appear)
MARKERS = [
    ("header saying this is SLM-OS's own skill", "SLM-OS's own deploy skill"),
    ("header naming the installer issue", "Embedded-Lab-Control#106"),
    ("Jetson UEFI-direct deploy script", "scripts/jetson-uefi-deploy.sh"),
    ("Jetson session image", "--session-clear"),
    ("Jetson replacing deploy backup", "SLMOS.efi.prev"),
    ("45 s off after an OS poweroff", "#1329"),
    ("no BL31/TF-A flashing", "#976"),
    ("don't read files.lfs through labctl", "files.lfs"),
    ("labctl MCP only, never the CLI", "never the labctl CLI"),
    ("custody block read on claim", "activity_since_your_release"),
    ("release statement with a fingerprint", "fingerprint="),
    ("Pi 5 card kernel hash", "sdwire_hash"),
    ("power measurement", "power_read"),
]

# Text of labctl's generic skill that the SLM-OS skill never contains.
GENERIC = [
    ("generic skill's deploy-config file", "Read `.claude/deploy-config.json`"),
    ("generic skill's install line", "labctl skill install deploy-and-test"),
]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--root", default=".")
    ap.add_argument("path", nargs="?", default=DEFAULT)
    a = ap.parse_args()
    p = os.path.join(a.root, a.path)
    try:
        with open(p, encoding="utf-8") as f:
            text = f.read()
    except OSError as e:
        print(f"check-deploy-skill: FAIL: cannot read {a.path}: {e.strerror}")
        return 1
    problems = [f"missing {what} ({needle!r})" for what, needle in MARKERS
                if needle not in text]
    problems += [f"contains labctl's {what} ({needle!r})" for what, needle in GENERIC
                 if needle in text]
    if problems:
        print(f"check-deploy-skill: FAIL: {a.path} is not SLM-OS's deploy skill "
              "(replaced by labctl's installer? restore it with "
              f"`git checkout -- {a.path}`):")
        for pr in problems:
            print(f"  {pr}")
        return 1
    print(f"check-deploy-skill: OK ({len(MARKERS)} markers present in {a.path})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
