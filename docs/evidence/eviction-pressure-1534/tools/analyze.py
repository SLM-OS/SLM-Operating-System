#!/usr/bin/env python3
"""Tables from the pressure runs (#1534), following METHOD.md.

usage: analyze.py <board dir> [baseline arm]
Reads <dir>/arms.jsonl (counted boots only: numeric cycles) and labctl's power replies
in <dir>/power/<cycle>-<arm>.json. Prints one markdown row per arm: mean +- sample sd,
and whether decode speed and J/token differ from the same requests in `resident`."""
import json
import math
import os
import sys
from collections import defaultdict


def ms(v):
    m = sum(v) / len(v)
    return m, (math.sqrt(sum((x - m) ** 2 for x in v) / (len(v) - 1)) if len(v) > 1 else float('nan'))


def betainc(a, b, x):
    """Regularized incomplete beta function, by Simpson's rule after x = sin^2 u."""
    n, hi = 4000, math.asin(math.sqrt(x))

    def f(u):
        return 2 * math.sin(u) ** (2 * a - 1) * math.cos(u) ** (2 * b - 1)
    h = hi / n
    s = sum((4 if i % 2 else 2) * f(i * h) for i in range(1, n)) + f(hi) + (f(0) if a > 0.5 else 0)
    return s * h / 3 * math.exp(math.lgamma(a + b) - math.lgamma(a) - math.lgamma(b))


def welch(x, y):
    (mx, sx), (my, sy) = ms(x), ms(y)
    a, b = sx * sx / len(x), sy * sy / len(y)
    if a + b == 0:
        return 0.0 if mx != my else 1.0
    t2, df = (mx - my) ** 2 / (a + b), (a + b) ** 2 / (a * a / (len(x) - 1) + b * b / (len(y) - 1))
    return 1 - betainc(0.5, df / 2, t2 / (df + t2))


def differs(x, y):
    apart = max(x) < min(y) or max(y) < min(x)
    return 'yes' if len(x) > 1 and len(y) > 1 and apart and welch(x, y) < 0.01 else 'not shown'


def speed(reqs):
    return sum(r['tokens'] for r in reqs) / (sum(r['total_ms'] - r['ttft_ms'] for r in reqs) / 1000)


def request_speed(reqs):
    """Tokens per second of whole requests: includes the reloads before the first token."""
    return sum(r['tokens'] for r in reqs) / (sum(r['total_ms'] for r in reqs) / 1000)


def ttft(reqs):
    return sum(r['ttft_ms'] for r in reqs) / len(reqs)


def fault_cost(runs, sd):
    """LOG.md, 10: slope of request time (ms) on its faults, one constant per request.
    Needs the counters after every request (boots 3 on). Requests in which the pager
    compared a block's first fill are left out. Returns (ms per fault, r^2, n)."""
    groups = defaultdict(list)
    for arm, by in runs.items():
        if arm == 'resident' or arm.endswith('-sd') != sd:
            continue
        for r in by.values():
            last = dict(faults=0, verified=0)
            for q in r['requests']:
                if 'pager' not in q:
                    break
                if q['pager']['verified'] == last['verified']:
                    groups[q['req']].append((q['pager']['faults'] - last['faults'], q['total_ms']))
                last = q['pager']
    xy = []
    for g in groups.values():
        mx, my = (sum(v) / len(g) for v in zip(*g))
        xy += [(x - mx, y - my) for x, y in g]
    sxx, syy = sum(x * x for x, _ in xy), sum(y * y for _, y in xy)
    if not sxx or not syy:
        return None
    sxy = sum(x * y for x, y in xy)
    return sxy / sxx, sxy * sxy / sxx / syy, len(xy)


def compare(runs):
    """Request speed and TTFT against the same requests in `resident`."""
    print('\n| Arm | n | request, tok/s | resident, same requests | change | differs | TTFT, ms '
          '| resident | change | differs |\n|' + '---|' * 10)
    for arm, by in runs.items():
        if arm == 'resident':
            continue
        row, n = '', 0
        for f in request_speed, ttft:
            x, y = [], []
            for c in sorted(set(by) & set(runs['resident'])):
                want = {q['req'] for q in by[c]['requests']}
                x.append(f(by[c]['requests']))
                y.append(f([q for q in runs['resident'][c]['requests'] if q['req'] in want]))
            if not x:
                break
            n, (mx, sx), (my, sy) = len(x), ms(x), ms(y)
            row += (f'| {mx:.2f} ± {sx:.2f} | {my:.2f} ± {sy:.2f} | {100 * (mx / my - 1):+.1f} % '
                    f'| {differs(x, y)} ')
        print(f'| {arm} | {n} {row}|')
    for sd in False, True:
        c = fault_cost(runs, sd)
        if c:
            print(f'\nFull cost of a fault, {"SD" if sd else "RAM"} source: {c[0]:.3f} ms '
                  f'(r^2 {c[1]:.4f}, {c[2]} requests)')


def main():
    d = sys.argv[1]
    runs = defaultdict(dict)
    for line in open(f'{d}/arms.jsonl'):
        r = json.loads(line)
        if r['cycle'].isdigit():
            if r['cycle'] in runs[r['arm']]:
                sys.exit(f'{r["arm"]} cycle {r["cycle"]} is there twice')
            runs[r['arm']][r['cycle']] = r
    base = runs['resident']
    print('| Arm | n | faults/s | evictions/s | evictions/token | fill + decide, ms per fault | TTFT, ms | decode, tok/s '
          '| resident, same requests | differs | J/token | differs |')
    print('|' + '---|' * 12)

    def joules(arm, c, r):
        f = f'{d}/power/{c}-{arm}.json'
        if not os.path.exists(f):
            return None
        q = json.load(open(f))
        return q['energy_joules'] / q['coverage'] / r['tokens'] if q['coverage'] >= 0.9 else None

    for arm, by in runs.items():
        cyc = sorted(by)
        cols = defaultdict(list)
        for c in cyc:
            r = by[c]
            e = r.get('end')
            if e:
                cols['f'].append(e['faults'] / r['seconds'])
                cols['e'].append(e['evictions'] / r['seconds'])
                cols['et'].append(e['evictions'] / r['tokens'])
                cols['ms'].append((e['fill_ns'] + e['decide_ns']) / max(e['faults'], 1) / 1e6)
            cols['t'].append(sum(q['ttft_ms'] for q in r['requests']) / len(r['requests']))
            cols['v'].append(speed(r['requests']))
            want = {q['req'] for q in r['requests']}
            if c in base:
                cols['v0'].append(speed([q for q in base[c]['requests'] if q['req'] in want]))
                j0 = joules('resident', c, base[c])
                if j0:
                    cols['j0'].append(j0)
            j = joules(arm, c, r)
            if j:
                cols['j'].append(j)

        def cell(k, n=2):
            v = cols[k]
            return '-' if not v else f'{ms(v)[0]:.{n}f} ± {ms(v)[1]:.{n}f}'
        same = arm != 'resident'
        # Energy covers the whole window, so it compares only arms that ran the full list.
        whole = {q['req'] for q in by[cyc[0]]['requests']} == {q['req'] for q in base[cyc[0]]['requests']} if base else 0
        print(f'| {arm} | {len(cyc)} | {cell("f", 1)} | {cell("e", 1)} | {cell("et", 1)} | {cell("ms", 3)} '
              f'| {cell("t", 0)} | {cell("v")} | {cell("v0")} '
              f'| {differs(cols["v"], cols["v0"]) if same and cols["v0"] else "-"} | {cell("j", 3)} '
              f'| {differs(cols["j"], cols["j0"]) if same and whole and cols["j"] and cols["j0"] else "-"} |')
    compare(runs)


if __name__ == '__main__':
    main()
