#!/usr/bin/env python3
"""pon-calc.py - power-on to network times from boot_net_time.py poller files.

usage: pon-calc.py pon.tsv      (run from the directory holding the poller JSONs)

pon.tsv columns: board, os, boot, power_on_claim_expires_at_utc, host time after
the power_on call, poller file. Power-on is the claim renewal labctl stamps in the
power_on call (expires_at - 1800 s). Prints each boot, then median [min-max] per
board/os. poller_lead_s is how long before power-on the poller started; it must
be positive for the boot to count.
"""
import csv
import json
import statistics
import sys
from collections import defaultdict
from datetime import datetime, timedelta


def P(s):
    return datetime.fromisoformat(s.replace('Z', '+00:00'))


agg = defaultdict(lambda: defaultdict(list))
for r in csv.DictReader(open(sys.argv[1]), delimiter='\t'):
    ton = P(r['power_on_claim_expires_at_utc']) - timedelta(seconds=1800)
    j = json.load(open(r['poller']))
    lead = round((ton - P(j['t_start'])).total_seconds(), 2)
    vals = {k: (round((P(j['t_' + k]) - ton).total_seconds(), 1) if j['t_' + k] else None)
            for k in ('ping', 'tcp', 'banner')}
    print(r['board'], r['os'], r['boot'],
          ' '.join(f'{k} {v}' for k, v in vals.items()), 'poller_lead_s', lead)
    if lead > 0:
        for k, v in vals.items():
            if v is not None:
                agg[(r['board'], r['os'])][k].append(v)
for (b, o), d in agg.items():
    print(f'{b} {o}: ' + '  '.join(
        f'{k} {statistics.median(v):.1f} [{min(v):.1f}-{max(v):.1f}] (n={len(v)})'
        for k, v in d.items()))
