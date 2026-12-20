#!/usr/bin/env python3
"""Write raw/calls.jsonl: every labctl power and console call of the task, with
its whole reply, from the agent session's log. Confirmation prompts are left
out, and local paths are shortened.

usage: calls.py <session.jsonl> <calls.jsonl> [only calls sent at or after this ISO time]"""
import json
import re
import sys

KEEP = ('power_on', 'power_off', 'serial_capture', 'serial_send', 'power_watch', 'power_read')
use, seen, n = {}, set(), 0
SINCE = sys.argv[3] if len(sys.argv) > 3 else ''


def short(t):
    t = re.sub(r'/home/\w+/projects/[\w-]+/\.claude/worktrees/\w+', '<repo>', t)
    t = re.sub(r'/home/\w+/projects/[\w-]+', '<main checkout>', t)
    t = re.sub(r'/tmp/claude-\d+/\S*?/scratchpad', '<scratch>', t)
    return re.sub(r'/home/\w+', '~', t)


with open(sys.argv[2], 'w') as out:
    for line in open(sys.argv[1]):
        d = json.loads(line)
        c = (d.get('message') or {}).get('content')
        for b in c if isinstance(c, list) else []:
            if b.get('type') == 'tool_use' and b['name'].startswith('mcp__labctl__') and (d.get('timestamp') or '') > SINCE:
                use[b['id']] = (b['name'][13:], b['input'], d['timestamp'])
            i = b.get('tool_use_id')
            if b.get('type') != 'tool_result' or i not in use or i in seen or not d.get('timestamp'):
                continue
            seen.add(i)
            name, inp, sent = use[i]
            text = b['content'] if isinstance(b['content'], str) else ''.join(x.get('text', '') for x in b['content'])
            if name not in KEEP or 'confirmation_required' in text:
                continue
            m = re.search(r'saved to:? (\S+?\.txt)', text)
            if m:
                text = open(m[1]).read()
            args = {k: v for k, v in inp.items() if k != 'confirm_token'}
            out.write(short(json.dumps(dict(tool=name, sent=sent, result_at=d['timestamp'], args=args, result=text))) + '\n')
            n += 1
print(n, 'calls')
