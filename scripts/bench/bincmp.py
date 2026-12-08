#!/usr/bin/env python3
"""bincmp.py - compare two SLM-OS images built from the same sha in different
directories. Neutralises the embedded source-dir prefix (both dirs must have the
same length, or every later string shifts) and every 14-digit build stamp
(YYYYMMDDhhmmss, in all the formats the image carries), then counts the bytes
that still differ. 0 means the images differ only in build path and build time.

usage: bincmp.py <a.bin> <b.bin> <a-source-dir> <b-source-dir>
"""
import re
import sys

a = open(sys.argv[1], 'rb').read()
b = open(sys.argv[2], 'rb').read()
PA, PB = sys.argv[3].encode(), sys.argv[4].encode()
if len(a) != len(b) or len(PA) != len(PB):
    sys.exit(f'sizes differ: images {len(a)}/{len(b)}, dirs {len(PA)}/{len(PB)}')
raw = sum(x != y for x, y in zip(a, b))
na, nb = a.count(PA), b.count(PB)
a = a.replace(PA, b'#' * len(PA))
b = b.replace(PB, b'#' * len(PB))
STAMP = re.compile(rb'20\d{12}')
sa, sb = len(STAMP.findall(a)), len(STAMP.findall(b))
a = STAMP.sub(b'#' * 14, a)
b = STAMP.sub(b'#' * 14, b)
diff = [i for i, (x, y) in enumerate(zip(a, b)) if x != y]
print(f'size: {len(a)} bytes each')
print(f'raw differing bytes: {raw}')
print(f'source-dir prefix occurrences: {na} / {nb}')
print(f'14-digit build stamps: {sa} / {sb}')
print(f'differing bytes after neutralising both: {len(diff)}')
if diff:
    print('first offsets:', diff[:20])
