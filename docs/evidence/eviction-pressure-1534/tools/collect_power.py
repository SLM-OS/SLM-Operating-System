#!/usr/bin/env python3
"""Copy labctl's power_samples replies, unretyped, from the agent session's log to
<board dir>/power/<cycle>-<arm>.json (#1534 step 0).

usage: collect_power.py <session.jsonl> <sbc> <board dir>
       collect_power.py --windows <board dir>     prints the windows still to ask for

A reply belongs to the arm of arms.jsonl whose window it was asked for (same board,
same since and until). The last complete reply (no readings pending) wins."""
import json
import os
import sys
from datetime import datetime


def when(s):
    return datetime.fromisoformat(s.replace('Z', '+00:00')).timestamp()


def arms(d):
    return [json.loads(x) for x in open(f'{d}/arms.jsonl')]


def main():
    if sys.argv[1] == '--windows':
        d = sys.argv[2]
        for r in arms(d):
            if not os.path.exists(f'{d}/power/{r["cycle"]}-{r["arm"]}.json'):
                print(r['cycle'], r['arm'], r['since'], r['until'])
        return 0
    log, sbc, d = sys.argv[1:4]
    want = {(round(when(r['since']), 3), round(when(r['until']), 3)): f'{r["cycle"]}-{r["arm"]}' for r in arms(d)}
    os.makedirs(f'{d}/power', exist_ok=True)
    asked, n = set(), 0
    for line in open(log):
        try:
            c = (json.loads(line).get('message') or {}).get('content')
        except ValueError:
            continue
        for b in c if isinstance(c, list) else []:
            if b.get('type') == 'tool_use' and b['name'] == 'mcp__labctl__power_samples' \
                    and b['input'].get('sbc_name') == sbc:
                asked.add(b['id'])
            if b.get('type') != 'tool_result' or b['tool_use_id'] not in asked:
                continue
            t = b['content'] if isinstance(b['content'], str) else ''.join(x.get('text', '') for x in b['content'])
            try:
                r = json.loads(json.loads(t)['result'])
            except (ValueError, KeyError):
                print('unreadable reply', b['tool_use_id'])
                continue
            if 'error' in r or r.get('readings_pending'):
                continue
            name = want.get((round(when(r['since']), 3), round(when(r['until']), 3)))
            if name:
                n += 1
                with open(f'{d}/power/{name}.json', 'w') as f:
                    json.dump(r, f, indent=1)
    print(n, 'replies kept')
    return 0


if __name__ == '__main__':
    sys.exit(main())
