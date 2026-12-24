#!/usr/bin/env python3
"""One boot of the #1744 final benchmark (../METHOD.md).

usage: run_final.py linux <ip> <boot> <raw-dir>           odd boots: llama.cpp first
       run_final.py again <ip> <boot> <raw-dir> llama|ollama qwen|llama <attempt> <window...>
       run_final.py slmos <ip> <boot> <raw-dir> <sha>
       run_final.py check <boot> <raw-dir>                clocks and counters of a Linux boot
       run_final.py overhead <boot> <raw-dir>             idle time inside SLM-OS's energy windows

Runs gpu-speed-1488/tools/run_cycle.py, the script of the published figures, with
these changes for Linux only: the runtime order depends on the boot; both servers
are stopped and the page cache is emptied before each server start; the state
records hold the throttle and over-current counters and the free memory; the start
waits until the board's clock is set over the network. The model and prompt loops,
the client and the windows are the published ones."""
import json
import os
import re
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.join(HERE, '../../../gpu-speed-1488/tools/run_cycle.py')
COUNTERS = r'''
echo "counters: $(grep -s . /sys/class/hwmon/hwmon*/oc*_event_cnt /sys/devices/system/cpu/cpu*/thermal_throttle/*count | sed "s/.*\///" | tr "\n" " ")"
grep -E "^(MemFree|MemAvailable|Cached)" /proc/meminfo | tr "\n" " "; echo'''
DROP = 'systemctl stop ollama; pkill -x llama-server; sleep 1; sync; echo 3 > /proc/sys/vm/drop_caches; free -m | grep Mem; '


def load(raw, order):
    os.environ['RAW_1488'] = raw
    src = open(SRC).read()
    old = "for rt in ('llama', 'ollama'):"
    if src.count(old) != 1:
        raise SystemExit('run_cycle.py changed: the runtime loop is not where it was')
    g = {'__name__': 'run_cycle', '__file__': os.path.abspath(SRC)}
    exec(compile(src.replace(old, f'for rt in {order!r}:'), SRC, 'exec'), g)  # noqa: S102
    g['pr'].JSTATE += COUNTERS
    g['pr'].START = {k: DROP + v for k, v in g['pr'].START.items()}
    return g


def check(boot, raw):
    """Every state record of the measured part: mode, clocks, counters."""
    text = open(f'{raw}/state-linux-{boot}.txt').read()
    parts = re.split(r'^##### (\S+) (.*)$', text, flags=re.M)
    bad, first, n = 0, None, 0
    for when, tag, body in zip(parts[1::3], parts[2::3], parts[3::3]):
        c = re.search(r'^counters: (.*)$', body, re.M)
        if c and first is None:
            first = c[1]
        if not re.search(r' (before|after series|after energy)(-r\d)?$', tag):
            continue
        n += 1
        ok = ('MAXN_SUPER' in body and re.search(r'gpu cur/min/max Hz: 1020000000 1020000000 1020000000', body)
              and 'emc Hz: 3199000000' in body and re.search(r'cpu kHz:( 1728000){6}', body) and c and c[1] == first)
        if not ok:
            bad += 1
            print('NOT MATCHED', when, tag)
    print(f'boot {boot}: {n} state records, {bad} not matched; counters {first}')
    return bad or n < 12


def overhead(boot, raw):
    """Time per request that no request accounts for, in the SLM-OS energy windows."""
    for w in map(json.loads, open(f'{raw}/windows.jsonl')):
        if w['cycle'] == boot and '/decode' in w['label'] and w['label'].startswith('slmos'):
            r = w['requests'][1:]
            lost = (r[-1]['t_end'] - r[0]['t_start'] - sum(x['total_ms'] for x in r) / 1000) / len(r)
            print(boot, w['label'], f'{lost:.3f} s per request outside the requests', 'ok' if lost <= 0.12 else 'VOID')


if __name__ == '__main__':
    what = sys.argv[1]
    if what == 'overhead':
        sys.exit(overhead(int(sys.argv[2]), sys.argv[3]))
    if what == 'check':
        sys.exit(bool(check(int(sys.argv[2]), sys.argv[3])))
    ip, boot, out = sys.argv[2], int(sys.argv[3]), os.path.abspath(sys.argv[4])
    os.makedirs(out, exist_ok=True)
    if what == 'slmos':
        os.environ.update(FIXED_1488='1', SHA_1488=sys.argv[5])
        load(out, ('llama', 'ollama'))['slmos'](ip, boot, ['qwen', 'llama'])
    elif what == 'linux':
        cycle = load(out, ('llama', 'ollama') if boot % 2 else ('ollama', 'llama'))
        t = time.time()
        while abs(cycle['pr'].offset(ip)[0]) > 1:
            if time.time() - t > 180:
                raise SystemExit("the board's clock is not set")
            time.sleep(3)
        cycle['linux'](ip, boot, ['qwen', 'llama'])
        check(boot, out)
    elif what == 'again':
        load(out, ('llama', 'ollama'))['linux_again'](ip, boot, sys.argv[5], sys.argv[6], tuple(sys.argv[8:]), int(sys.argv[7]))
    else:
        raise SystemExit(__doc__)
