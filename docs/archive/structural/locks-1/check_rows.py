#!/usr/bin/env python3
"""Coverage check for docs/archive/structural/locks-1-audit.md.

Runs the four audit greps (G1-G4) with `git grep` at a revision and checks
that every grep hit has exactly one table row with the same grep tag, and
that every table row is a grep hit. Also checks each row's class is one of
safe / unsafe / unknown / n/a, that every unsafe row names an issue, and
that every unknown row names an issue or says what is missing (a reason
starting "unknown:").

usage: check_rows.py <repo> <rev> <audit.md>
exit 0 when both directions match, 1 otherwise."""
import re
import subprocess
import sys

GREPS = {
    'G1': ['-nE', r'\bspin_lock_irqsave\(', '--', 'kernel', ':!kernel/tests'],
    'G2': ['-nE', r'\bspin_lock\(', '--', 'kernel', ':!kernel/tests'],
    'G3': ['-nE', r'\.lock\(\)', '--', 'runtime/src'],
    'G4': ['-nE', r'\b(SpinGuard|SchedGuard|ScratchGuard|EngineGuard|OpsGuard)::(new|try_new)\(|'
                  r'\b(engine_lock|ops_lock|lock)\(\);', '--', 'runtime/src'],
}


def grep(repo, rev, args):
    out = subprocess.run(['git', '-C', repo, 'grep'] + args[:2] + [rev] + args[2:],
                         capture_output=True, text=True).stdout
    hits = set()
    for line in out.splitlines():
        # rev:file:line:text
        _, f, ln, _ = line.split(':', 3)
        hits.add('%s:%s' % (f, ln))
    return hits


def main():
    repo, rev, audit = sys.argv[1:4]
    rows = {}
    bad = []
    dup = []
    for line in open(audit):
        if not re.match(r'^\| \d+ \| `', line):
            continue
        cells = [c.strip() for c in re.split(r'(?<!\\)\|', line.rstrip('\n'))[1:-1]]
        if len(cells) != 9:
            bad.append('malformed row: %s' % line.strip()[:80])
            continue
        _, site, g, _, _, _, cls, reason, iss = cells
        site = site.strip('`')
        cls = cls.strip()
        key = (g, site)
        if key in rows:
            dup.append(key)
        rows[key] = (cls, iss.strip())
        if cls not in ('safe', 'unsafe', 'unknown', 'n/a'):
            bad.append('%s %s: class %r' % (g, site, cls))
        if cls == 'unknown' and not (re.search(r'#\d+', iss) or reason.startswith('unknown:')):
            bad.append('%s %s: unknown row with neither an issue nor an "unknown:" reason' % (g, site))
        if cls == 'unsafe' and not re.search(r'#\d+', iss):
            bad.append('%s %s: unsafe row without an issue' % (g, site))
    ok = True
    total = 0
    for g, args in GREPS.items():
        hits = grep(repo, rev, args)
        have = {s for (gg, s) in rows if gg == g}
        miss = sorted(hits - have)
        extra = sorted(have - hits)
        total += len(hits)
        print('%s: grep hits %d, table rows %d, hits without a row %d, rows not a hit %d'
              % (g, len(hits), len(have), len(miss), len(extra)))
        for s in miss:
            print('   MISSING ROW', g, s)
        for s in extra:
            print('   ROW NOT A HIT', g, s)
        ok = ok and not miss and not extra
    print('total grep hits %d, total table rows %d, duplicate rows %d' % (total, len(rows), len(dup)))
    for d in dup:
        print('   DUPLICATE', d)
    for b in bad:
        print('   BAD', b)
    counts = {}
    for (g, _), (cls, _) in rows.items():
        counts[cls] = counts.get(cls, 0) + 1
    print('classes:', ' '.join('%s=%d' % kv for kv in sorted(counts.items())))
    ok = ok and not dup and not bad
    print('RESULT:', 'PASS' if ok else 'FAIL')
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())
