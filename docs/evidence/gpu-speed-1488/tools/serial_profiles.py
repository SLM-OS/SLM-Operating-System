#!/usr/bin/env python3
"""Copy `slm gpu profile` replies out of the session transcript, unedited.

usage: serial_profiles.py <session.jsonl> > profile/slmos/serial-profiles.txt
The profile prints on the serial console only, so the labctl replies are the
raw record. Each block is headed with the reply's time."""
import json
import sys

for line in open(sys.argv[1]):
    if 'whole step' not in line:
        continue
    d = json.loads(line)
    c = d.get('message', {}).get('content')
    for x in c if isinstance(c, list) else []:
        if x.get('type') != 'tool_result':
            continue
        t = x['content'] if isinstance(x['content'], str) else ''.join(y.get('text', '') for y in x['content'])
        if not d.get('timestamp') or not t.startswith('{"result":"[Captured'):
            continue
        r = json.JSONDecoder().raw_decode(t)[0]['result']
        print(f'===== {d.get("timestamp")}\n{r}\n')
