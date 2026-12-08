#!/usr/bin/env python3
"""Fault-rate table from slm-os-page-sim's benchmark_summary.csv (D1 item P1).

usage: pagesim_table.py <benchmark_summary.csv>

Prints fault rate (%) per policy and scenario, mean over the seeds the
benchmark ran (its std column is printed when any is non-zero), with
Belady-Optimal (offline, sees the future) as the lower bound.
"""
import csv
import sys

rows = list(csv.DictReader(open(sys.argv[1])))
scen = sorted({r['scenario'] for r in rows})
pols = ['Belady-Optimal', 'LRU', 'LFU', 'ARC', 'SLM-Heuristic', 'XGBoost', 'MLP', 'CACHEUS']
mean = {(r['policy'], r['scenario']): float(r['fault_rate_mean']) for r in rows}
std = {(r['policy'], r['scenario']): float(r['fault_rate_std']) for r in rows}
print('| policy | ' + ' | '.join(scen) + ' |')
print('|---' * (len(scen) + 1) + '|')
for p in pols:
    cells = []
    for s in scen:
        c = f'{100 * mean[(p, s)]:.1f}'
        if std[(p, s)] > 0:
            c += f' ±{100 * std[(p, s)]:.1f}'
        cells.append(c)
    print(f'| {p} | ' + ' | '.join(cells) + ' |')
