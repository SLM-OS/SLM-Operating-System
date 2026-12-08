#!/usr/bin/env python3
"""List the functions defined in a C file whose address is taken in that
file (the name appears other than as a call or the definition). Used to
resolve indirect calls whose targets are file-local callbacks, such as
LittleFS's internal traverse/fetch callbacks.

usage: addr_taken.py <c file>..."""
import re
import sys


def taken(path):
    s = open(path, errors='replace').read()
    s = re.sub(r'/\*.*?\*/', '', s, flags=re.S)
    s = re.sub(r'//[^\n]*', '', s)
    defs = set(re.findall(r'^\w[\w \t\*]*?\b(\w+)\s*\([^;{]*\)\s*\{', s, re.M))
    out = []
    for n in sorted(defs):
        uses = [m for m in re.finditer(r'\b%s\b' % re.escape(n), s)]
        for m in uses:
            rest = s[m.end():m.end() + 40].lstrip()
            if not rest.startswith('('):
                out.append(n)
                break
    return out


if __name__ == '__main__':
    for p in sys.argv[1:]:
        print(p + ': ' + ' '.join(taken(p)))
