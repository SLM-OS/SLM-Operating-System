#!/usr/bin/env python3
"""Check the captures in this directory and print README.md's two tables.

First table: for every line of `ubench` with a mean, the mean and the standard
deviation (n - 1) of the five boots' means. Exits with an error if a boot has
another image, a failed line, a line over its limit, an unexpected [ERROR]
line, another clock or a missing figure.

Second table: the one run at the Jetson's idle clocks, beside the five boots at
`clocks fixed`. Exits with an error if its clocks were not the idle ones, or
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
SHA = '417febf3a'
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


def read_boot(board, n):
    """The figures of one boot, after checking it."""
    mhz, errors = BOARDS[board]
    where = f'{board}/boot{n}.txt'
    text = read(where)
    check(f'sha {SHA})' in text, f'{where}: not image {SHA}')
    check('slmos>' in text, f'{where}: no prompt')
    check('OVER' not in text, f'{where}: a line is over its limit')
    found = [x for x in text.splitlines() if '[ERROR]' in x]
    check(len(found) == errors and all('pcie1: link training timeout' in x for x in found),
          f'{where}: [ERROR] lines: {found}')
    if board == JETSON:
        after = text[text.index('Round trip between'):]
        check('mode       fixed, 0 clock changes since it was set' in after,
              f'{where}: clocks not fixed after the run')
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


def main():
    boots = {b: [read_boot(b, n) for n in range(1, BOOTS + 1)] for b in BOARDS}
    print('| | Line | ' + ' | '.join(f'{b}: mean | sd' for b in BOARDS) + ' |')
    print('|---|---|' + '---:|---:|' * len(BOARDS))
    for key in boots[PI][0]:
        cells = []
        for b in BOARDS:
            v = [boot[key] for boot in boots[b]]
            cells += [f'{statistics.mean(v):.1f}', f'{statistics.stdev(v):.1f}']
        print(f'| {key[0]} | `{key[1]}` | ' + ' | '.join(cells) + ' |')

    print('\n| | Line | idle clocks, one run | `clocks fixed`, n=5 | Idle, against the limit |')
    print('|---|---|---:|---:|---|')
    for key, (mean, verdict) in read_idle().items():
        fixed = statistics.mean(boot[key] for boot in boots[JETSON])
        print(f'| {key[0]} | `{key[1]}` | {mean:.1f} | {fixed:.1f} | {verdict} |')


if __name__ == '__main__':
    main()
