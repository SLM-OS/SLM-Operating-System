#!/usr/bin/env python3
"""Check the captures in this directory and print README.md's table.

For every line of `ubench` with a mean: the mean and the standard deviation
(n - 1) of the five boots' means. Exits with an error if a boot has another
image, a failed line, an unexpected [ERROR] line, another clock or a missing
figure.

Usage: python3 summarize.py
"""
import pathlib
import re
import statistics
import sys

HERE = pathlib.Path(__file__).parent
BOARDS = {'jetson-nano-1': (1728, 0), 'pi-5-2': (1500, 1)}     # MHz, [ERROR] lines
SHA = '417febf3a'
BOOTS = 5
LINES = 5 + 2 * 9       # system calls; three sizes in three modes, one and two CPUs


def check(cond, what):
    if not cond:
        sys.exit(f'summarize.py: {what}')


def read_boot(board, n):
    """{(section, line): mean in ns} of one boot, after checking it."""
    mhz, errors = BOARDS[board]
    where = f'{board}/boot{n}.txt'
    text = (HERE / where).read_text(errors='replace')
    check(f'sha {SHA})' in text, f'{where}: not image {SHA}')
    check('slmos>' in text, f'{where}: no prompt')
    check('FAILED' not in text and 'OVER' not in text, f'{where}: a line failed')
    found = [x for x in text.splitlines() if '[ERROR]' in x]
    check(len(found) == errors and all('pcie1: link training timeout' in x for x in found),
          f'{where}: [ERROR] lines: {found}')
    for m in re.findall(r'CPU \d runs at (\d+) MHz', text):
        check(abs(int(m) - mhz) <= 1, f'{where}: ran at {m} MHz')
    if board == 'jetson-nano-1':
        after = text[text.index('Round trip between'):]
        check('mode       fixed, 0 clock changes since it was set' in after,
              f'{where}: clocks not fixed after the run')
    section, out = '', {}
    for line in text.splitlines():
        if line.startswith('System call from EL0'):
            section = 'System call'
        elif line.startswith('Round trip between'):
            section = 'Round trip, ' + ('CPU 1 and CPU 2' if 'server CPU 2' in line
                                        else 'both on CPU 1')
        m = re.match(r'\s+(\S.*?)\s*mean ([\d.]+)', line)
        if m:
            out[section, m.group(1)] = float(m.group(2))
    check(len(out) == LINES, f'{where}: {len(out)} figures, expected {LINES}')
    return out


def main():
    boots = {b: [read_boot(b, n) for n in range(1, BOOTS + 1)] for b in BOARDS}
    print('| | Line | ' + ' | '.join(f'{b}: mean | sd' for b in BOARDS) + ' |')
    print('|---|---|' + '---:|---:|' * len(BOARDS))
    for key in boots['pi-5-2'][0]:
        cells = []
        for b in BOARDS:
            v = [boot[key] for boot in boots[b]]
            cells += [f'{statistics.mean(v):.1f}', f'{statistics.stdev(v):.1f}']
        print(f'| {key[0]} | `{key[1]}` | ' + ' | '.join(cells) + ' |')


if __name__ == '__main__':
    main()
