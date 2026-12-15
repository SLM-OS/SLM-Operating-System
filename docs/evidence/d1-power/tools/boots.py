#!/usr/bin/env python3
"""Cold-boot windows from raw/calls.jsonl and raw/windows.jsonl -> raw/boots.jsonl.
usage: boots.py <raw-dir>
Jetson: power_on stamp (claim expires_at - 1800 s) to the arrival of the next
serial_capture result that shows the prompt. Pi: power_on stamp to the first
network connection (windows.jsonl, */boot-network). off_s = seconds since the
power_off result. Power-ons before 2026-12-15T03:26Z are pilots (LOG.md); the one after 06:26:30Z returned the board to SD Linux."""
import json
import re
import sys
from datetime import datetime, timedelta

raw = sys.argv[1]
P = lambda s: datetime.fromisoformat(s.replace('Z', '+00:00'))
F = lambda d: d.strftime('%Y-%m-%dT%H:%M:%S.%f')[:-3] + 'Z'
calls = [json.loads(x) for x in open(f'{raw}/calls.jsonl')]
net = [w for w in map(json.loads, open(f'{raw}/windows.jsonl')) if w['label'].endswith('/boot-network')]
n, out = {}, []
for i, c in enumerate(calls):
    if c['tool'] != 'power_on' or not P('2026-12-15T03:26:00Z') < P(c['sent']) < P('2026-12-15T06:26:30Z'):
        continue
    on = P(c['claim_expires_at']) - timedelta(seconds=1800)
    off = [P(x['result_at']) for x in calls[:i] if x['tool'] == 'power_off' and x['sbc'] == c['sbc']]
    rec = dict(sbc=c['sbc'], on=F(on), off_s=round((on - off[-1]).total_seconds(), 1) if off else None)
    if c['sbc'] == 'jetson-nano-1':
        cap = next((x for x in calls[i:] if x['tool'] == 'serial_capture' and x['sbc'] == c['sbc']), None)
        m = cap and re.search(r'slmos>|login:', cap['result'].split('matched]', 1)[-1])
        if not m:
            print('no prompt after power_on', c['sent'])
            continue
        rec.update(label='jetson-boot-' + ('slmos' if m[0] == 'slmos>' else 'linux'), until=F(P(cap['result_at'])))
    else:
        w = next((w for w in net if P(w['until']) > on), None)
        if not w or P(w['until']) - on > timedelta(seconds=240):
            print('no connection after power_on', c['sent'])
            continue
        rec.update(label='pi-boot-' + w['label'][3:].split('/')[0], until=w['until'], cycle=w['cycle'])
    if 'cycle' not in rec:
        n[rec['label']] = rec['cycle'] = n.get(rec['label'], 0) + 1
    out.append(rec)
with open(f'{raw}/boots.jsonl', 'w') as f:
    for r in out:
        f.write(json.dumps(r) + '\n')
        print(r, round((P(r['until']) - P(r['on'])).total_seconds(), 1), 's')
