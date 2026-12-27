#!/usr/bin/env python3
"""strip_bt.py <tree> <file>...

In each file (path relative to <tree>), remove every
`#if defined(ENABLE_BOOT_TESTS)` block as the preprocessor does when the
macro is not defined: the lines of the `#if` branch go, the lines of an
`#else` branch stay, and the directive lines themselves go. Every removed
line is replaced by an empty line, so line numbers (and with them __LINE__)
stay as they were. Works on a plain copy of the sources, never on a git
worktree. Prints, per file, the number of blocks and of lines blanked.
"""
import re
import sys

IF_BT = re.compile(r'^\s*#\s*if\s+defined\(ENABLE_BOOT_TESTS\)\s*$')
IF_ANY = re.compile(r'^\s*#\s*if(def|ndef)?\b')
ELSE = re.compile(r'^\s*#\s*else\b')
ELIF = re.compile(r'^\s*#\s*elif\b')
ENDIF = re.compile(r'^\s*#\s*endif\b')


def strip(text):
    out = []
    blocks = blanked = 0
    # stack entries: None for a conditional that is not ours, else
    # 'if' / 'else' for one of ours (which branch we are in)
    stack = []
    for line in text.split('\n'):
        ours = [s for s in stack if s is not None]
        dropping = 'if' in ours
        if IF_BT.match(line):
            stack.append('if')
            blocks += 1
            out.append('')
            blanked += 1
            continue
        if IF_ANY.match(line):
            stack.append(None)
        elif ELIF.match(line):
            if stack and stack[-1] is not None:
                raise SystemExit('#elif in an ENABLE_BOOT_TESTS block: not handled')
        elif ELSE.match(line):
            if stack and stack[-1] == 'if':
                stack[-1] = 'else'
                out.append('')
                blanked += 1
                continue
        elif ENDIF.match(line):
            top = stack.pop()
            if top is not None:
                out.append('')
                blanked += 1
                continue
        if dropping:
            out.append('')
            blanked += 1
        else:
            out.append(line)
    if stack:
        raise SystemExit('unbalanced conditionals')
    return '\n'.join(out), blocks, blanked


def main():
    tree = sys.argv[1]
    for rel in sys.argv[2:]:
        path = tree + '/' + rel
        with open(path, encoding='utf-8') as f:
            text = f.read()
        new, blocks, blanked = strip(text)
        if 'ENABLE_BOOT_TESTS' in '\n'.join(
                l for l in new.split('\n') if l.lstrip().startswith('#')):
            raise SystemExit(rel + ': a directive with ENABLE_BOOT_TESTS is left')
        with open(path, 'w', encoding='utf-8') as f:
            f.write(new)
        print(f'{rel}: {blocks} block(s), {blanked} line(s) blanked')


if __name__ == '__main__':
    main()
