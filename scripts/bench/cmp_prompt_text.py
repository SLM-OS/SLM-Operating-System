#!/usr/bin/env python3
"""Compare the text each `slm prompt ... @<file>` printed in two slmos_shell.py logs
(first run per prompt base name), byte for byte, CR dropped (#1486).

usage: cmp_prompt_text.py [--from <text>] <log A> <log B>

--from starts reading log A at the first line containing <text>, for a log
that runs two models on prompt files with the same base names (e.g.
`--from 'slm load /boot/models/qwen'`)."""
import os
import re
import sys

CMD = re.compile(r'^===== \S+ cmd: slm prompt 0 --raw --max \d+ @(\S+)')


def texts(path, start=None):
    out, cur, buf, echo = {}, None, [], False
    for line in open(path, 'rb'):
        s = line.decode('utf-8', 'replace')
        if start is not None:
            if start not in s:
                continue
            start = None
        m = CMD.match(s)
        if m:
            cur, buf, echo = os.path.basename(m.group(1)), [], True
            continue
        if cur is None:
            continue
        if echo:  # the echoed command line
            echo = False
            continue
        if s.startswith('[slm] ttft='):
            out.setdefault(cur, b''.join(buf).replace(b'\r', b''))
            cur = None
            continue
        buf.append(line)
    return out


args = sys.argv[1:]
start = None
if args[:1] == ['--from']:
    start, args = args[1], args[2:]
a, b = texts(args[0], start), texts(args[1])
for k in sorted(a):
    x, y = a[k], b.get(k)
    if y is None:
        print(k, 'missing in', args[1])
        continue
    n = next((i for i, (p, q) in enumerate(zip(x, y)) if p != q), min(len(x), len(y)))
    print(k, len(x), 'B vs', len(y), 'B:', 'identical' if x == y else f'differ from byte {n}')
