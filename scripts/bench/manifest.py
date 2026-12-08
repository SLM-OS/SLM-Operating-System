#!/usr/bin/env python3
"""Write a D1 run manifest (manifest.json) next to a run's raw files.

usage: manifest.py <run-dir> key=value [key=value ...]
Required keys: board, os, date_utc, command, clocks, power_mode.
Recommended: image_sha256 or software, model_sha256, prompts, notes.
Every regular file already in <run-dir> is listed with its sha256 and size,
so the report can link a figure to the manifest that covers its raw file.
"""
import hashlib
import json
import os
import sys

REQUIRED = ('board', 'os', 'date_utc', 'command', 'clocks', 'power_mode')

d = sys.argv[1]
m = {}
for kv in sys.argv[2:]:
    k, _, v = kv.partition('=')
    m[k] = v
missing = [k for k in REQUIRED if not m.get(k)]
if missing:
    sys.exit(f'manifest.py: missing {missing}')
files = {}
for root, _, names in os.walk(d):
    for n in sorted(names):
        if n == 'manifest.json':
            continue
        p = os.path.join(root, n)
        files[os.path.relpath(p, d)] = {
            'sha256': hashlib.sha256(open(p, 'rb').read()).hexdigest(),
            'bytes': os.path.getsize(p)}
m['files'] = files
with open(os.path.join(d, 'manifest.json'), 'w') as f:
    json.dump(m, f, indent=1, sort_keys=True)
    f.write('\n')
print(f'{d}/manifest.json: {len(files)} files')
