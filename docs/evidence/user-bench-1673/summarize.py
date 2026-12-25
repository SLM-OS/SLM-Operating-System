#!/usr/bin/env python3
"""Check the captures in this directory and print README.md's tables.

1. The series of five boots per board at SERIES[0], the main figures: for every
   line of `ubench` with a mean, the mean and the standard deviation (n - 1) of
   the five boots' means.
2. The same for the earlier series, SERIES[1].
3. The change from the earlier series to the main one, and whether the two
   ranges of boot means overlap.
4. The one run at the Jetson's idle clocks, beside the earlier series, which
   ran the same image.
5. The rows of the tables in docs/benchmarks.md and ADR 0019, in microseconds.

Exits with an error if a boot has another image, a failed line, a line over its
limit, an unexpected [ERROR] line, another clock, speculative store bypass on,
or a missing figure, or if the idle run's clocks were not the idle ones or
changed.

Usage: python3 summarize.py
"""
import pathlib
import re
import statistics
import sys

HERE = pathlib.Path(__file__).parent
JETSON, PI = 'jetson-nano-1', 'pi-5-2'
BOARDS = {JETSON: (1728, 0), PI: (1500, 1)}     # MHz, [ERROR] lines
IDLE = 'jetson-nano-1-idle'
IDLE_MHZ = 729
SERIES = (('ed0d32524', 'ed0d32524/'), ('417febf3a', ''))   # commit, directory
BOOTS = 5
LINES = 5 + 2 * 9       # system calls; three sizes in three modes, one and two CPUs


def check(cond, what):
    if not cond:
        sys.exit(f'summarize.py: {what}')


def read(where):
    return (HERE / where).read_text(errors='replace')


def figures(text, where, mhz):
    """{(section, line): (mean in ns, verdict or '')} of one `ubench`."""
    check('FAILED' not in text, f'{where}: a line failed')
    for m in re.findall(r'CPU \d runs at (\d+) MHz', text):
        check(abs(int(m) - mhz) <= 1, f'{where}: ran at {m} MHz')
    section, key, out = '', None, {}
    for line in text.splitlines():
        if line.startswith('System call from EL0'):
            section = 'System call'
        elif line.startswith('Round trip between'):
            section = 'Round trip, ' + ('CPU 1 and CPU 2' if 'server CPU 2' in line
                                        else 'both on CPU 1')
        m = re.match(r'\s+(\S.*?)\s*mean ([\d.]+)', line)
        if m:
            key = (section, m.group(1))
            out[key] = (float(m.group(2)), '')
        m = re.match(r'\s+\[stop rule\] limit (\d+) ns: (within|OVER)', line)
        if m:
            mean = out[key][0]
            check((mean > int(m.group(1))) == (m.group(2) == 'OVER'),
                  f'{where}: {key}: verdict and mean disagree')
            out[key] = (mean, f'{m.group(2)} ({m.group(1)})')
    check(len(out) == LINES, f'{where}: {len(out)} figures, expected {LINES}')
    check(sum(v != '' for _, v in out.values()) == 5, f'{where}: not 5 verdicts')
    return out


def read_boot(sha, folder, board, n):
    """The figures of one boot, after checking it."""
    mhz, errors = BOARDS[board]
    where = f'{folder}{board}/boot{n}.txt'
    text = read(where)
    check(f'sha {sha})' in text, f'{where}: not image {sha}')
    check('slmos>' in text, f'{where}: no prompt')
    check('OVER' not in text, f'{where}: a line is over its limit')
    found = [x for x in text.splitlines() if '[ERROR]' in x]
    check(len(found) == errors and all('pcie1: link training timeout' in x for x in found),
          f'{where}: [ERROR] lines: {found}')
    bypass = [x for x in text.splitlines() if 'speculative store bypass' in x]
    check(len(bypass) == 4 and all(x.count('off (SSBS=0)') == 2 for x in bypass),
          f'{where}: speculative store bypass: {bypass}')
    if board == JETSON:
        check('Boot-mode : Coldboot' in text, f'{where}: not a cold boot')
        after = text[text.index('Round trip between'):]
        check('mode       fixed, 0 clock changes since it was set' in after,
              f'{where}: clocks not fixed after the run')
        check('emc        3199 MHz' in after, f'{where}: EMC clock after the run')
    return {k: mean for k, (mean, _) in figures(text, where, mhz).items()}


def read_idle():
    changes = set()
    for name in ('clocks-before.txt', 'clocks-after.txt'):
        text = read(f'{IDLE}/{name}')
        m = re.search(r'mode       auto, (\d+) clock changes', text)
        check(m, f'{name}: not in auto mode')
        changes.add(m.group(1))
        check(f' {" ".join([str(IDLE_MHZ)] * 6)} MHz, measured' in text, f'{name}: CPU clock')
        check('emc        204 MHz' in text, f'{name}: EMC clock')
    check(len(changes) == 1, f'the clocks changed during the run: {changes}')
    return figures(read(f'{IDLE}/ubench-idle.txt'), 'ubench-idle.txt', IDLE_MHZ)


def print_series(series):
    print('| | Line | ' + ' | '.join(f'{b}: mean | sd' for b in BOARDS) + ' |')
    print('|---|---|' + '---:|---:|' * len(BOARDS))
    for key in series[PI]:
        cells = []
        for b in BOARDS:
            v = series[b][key]
            cells += [f'{statistics.mean(v):.1f}', f'{statistics.stdev(v):.1f}']
        print(f'| {key[0]} | `{key[1]}` | ' + ' | '.join(cells) + ' |')


def print_change(new, old):
    print('| | Line | ' + ' | '.join(f'{b}: change | ranges of the boots' for b in BOARDS) + ' |')
    print('|---|---|' + '---:|---|' * len(BOARDS))
    for key in new[PI]:
        cells = []
        for b in BOARDS:
            n, o = new[b][key], old[b][key]
            change = 100 * (statistics.mean(n) / statistics.mean(o) - 1)
            apart = min(n) > max(o) or max(n) < min(o)
            cells += [f'{change:+.1f} %', 'apart' if apart else 'overlap']
        print(f'| {key[0]} | `{key[1]}` | ' + ' | '.join(cells) + ' |')


def print_short(series):
    """The rows the other documents quote; values in one cell are separated by ' / '."""
    trip = [f'{size} bytes, receive + reply' for size in (8, 64, 256)]
    rows = (('System call, null / + branch history cleared', 3, 'System call',
             ('null (today\'s path)', '+ branch history cleared')),
            ('System call, 16 / 256 bytes', 3, 'System call',
             ('+ handle, 16 bytes in', '+ handle, 256 bytes in')),
            ('Round trip, one CPU, 8 / 64 / 256 bytes', 2, 'Round trip, both on CPU 1', trip),
            ('Round trip, two CPUs, 8 / 64 / 256 bytes', 2, 'Round trip, CPU 1 and CPU 2', trip))
    print('| Figure | Jetson | Pi 5 |')
    print('|---|---|---|')
    for name, digits, section, lines in rows:
        cells = [' / '.join(f'{statistics.mean(series[b][(section, x)]) / 1000:.{digits}f}'
                            for x in lines) + ' µs' for b in (JETSON, PI)]
        print(f'| {name} | ' + ' | '.join(cells) + ' |')


def main():
    series = []
    for sha, folder in SERIES:
        boots = {b: [read_boot(sha, folder, b, n) for n in range(1, BOOTS + 1)] for b in BOARDS}
        series.append({b: {key: [boot[key] for boot in boots[b]] for key in boots[b][0]}
                       for b in BOARDS})
    new, old = series
    for (sha, _), s in zip(SERIES, series):
        print(f'{sha}:\n')
        print_series(s)
        print()
    print(f'From {SERIES[1][0]} to {SERIES[0][0]}:\n')
    print_change(new, old)

    print(f'\nAt the idle clocks, {SERIES[1][0]}:\n')
    print('| | Line | idle clocks, one run | `clocks fixed`, n=5 | Idle, against the limit |')
    print('|---|---|---:|---:|---|')
    for key, (mean, verdict) in read_idle().items():
        fixed = statistics.mean(old[JETSON][key])
        print(f'| {key[0]} | `{key[1]}` | {mean:.1f} | {fixed:.1f} | {verdict} |')

    for (sha, _), s in zip(SERIES, series):
        print(f'\nIn short, {sha}:\n')
        print_short(s)


if __name__ == '__main__':
    main()
