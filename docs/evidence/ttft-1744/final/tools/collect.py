#!/usr/bin/env python3
"""Copy labctl's power replies, unretyped, from the agent session's log into
raw/power/ and write raw/calls.jsonl (time of every power-relevant labctl call).

usage: collect.py <session.jsonl> <raw-dir> <since> [until]
Copied from clocks-39/power/tools; new here: SINCE and UNTIL are arguments and only
jetson-nano-2 is kept. Only calls sent, and windows starting, from SINCE to UNTIL (the
measurement) are kept.
power_samples replies without samples (one per window) go to
raw/power/window-<since>-<until>.json, replies with samples to
raw/power/samples-<sbc>-<since>.json. calls.jsonl has, for power_on/off/cycle,
serial_capture, boot_test, power_watch and power_read, when the call was sent
and when its result arrived (host clock), the claim stamp and a short result."""
import json
import os
import re
import sys

log, raw, SINCE = sys.argv[1:4]
UNTIL = sys.argv[4] if len(sys.argv) > 4 else '9999'
os.makedirs(f'{raw}/power', exist_ok=True)
KEEP = ('power_on', 'power_off', 'power_cycle', 'serial_capture', 'boot_test', 'power_watch', 'power_read')
use, calls, seen = {}, [], set()
for line in open(log):
    d = json.loads(line)
    c = (d.get('message') or {}).get('content')
    if not isinstance(c, list):
        continue
    for b in c:
        if b.get('type') == 'tool_use' and b['name'].startswith('mcp__labctl__') and d.get('timestamp'):
            use[b['id']] = (b['name'][13:], b['input'], d['timestamp'])
        if b.get('type') != 'tool_result' or b['tool_use_id'] not in use or not d.get('timestamp') \
                or b['tool_use_id'] in seen:
            continue
        seen.add(b['tool_use_id'])
        name, inp, sent = use[b['tool_use_id']]
        if not SINCE <= sent < UNTIL or (inp.get('sbc_name') or inp.get('port_name')) != 'jetson-nano-2':
            continue
        text = b['content'] if isinstance(b['content'], str) else ''.join(x.get('text', '') for x in b['content'])
        if name == 'power_samples':
            m = re.search(r'saved to:? (\S+?\.txt)', text)
            if m:
                text = open(m[1]).read()
            try:
                r = json.loads(json.loads(text)['result'])
            except (ValueError, KeyError) as e:
                print('unreadable power_samples reply at', d['timestamp'], e)
                continue
            if 'error' in r or not SINCE <= r['since'] < UNTIL:
                continue
            if 'samples' in r and len(r['samples']) != r['sample_count']:
                continue  # over max_samples: averaged into buckets, re-queried in shorter pieces
            t = re.sub(r'[-:]', '', r['since'])[:19]
            kind = 'samples' if 'samples' in r else 'window'
            u = re.sub(r'[-:]', '', r['until'])[:19]
            json.dump(r, open(f"{raw}/power/{kind}-{r['sbc_name']}-{t}-{u}.json", 'w'), indent=1)
        elif name in KEEP and 'confirmation_required' not in text:
            stamp = re.search(r'expires_at\\?": ?\\?"([^"\\]+)', text)
            calls.append(dict(tool=name, sbc=inp.get('sbc_name') or inp.get('port_name'), sent=sent,
                              result_at=d['timestamp'], claim_expires_at=stamp and stamp[1],
                              args={k: v for k, v in inp.items() if k != 'confirm_token'}, result=re.sub(r'/home/\S+/', '', text)[:260]))
with open(f'{raw}/calls.jsonl', 'w') as f:
    for c in calls:
        f.write(json.dumps(c) + '\n')
print(len(calls), 'calls;', len(os.listdir(f'{raw}/power')), 'power files')
