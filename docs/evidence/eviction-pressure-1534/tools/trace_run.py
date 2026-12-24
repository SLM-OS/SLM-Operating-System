#!/usr/bin/env python3
"""Record the scenario's accesses with `slm trace` (#1534 step 0).

usage: trace_run.py <jetson|pi> <ip> <outdir> <seed> [seed ...]

Run on a boot whose models are loaded and sessions open (after pressure_run.py; the
sessions are the last three). For every seed: pager on at the switch size with lru and
an empty pool, record the 12 requests of workload.py, save, fetch with slm-get.py.
Which policy runs does not change the accesses. Writes <board>-seed<N>.sat and one line
per seed to traces.jsonl. Exits non-zero if records were dropped."""
import json
import os
import re
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, '../../../..'))
sys.path[:0] = [HERE, f'{REPO}/docs/evidence/d1-power/tools']
import power_run as p  # noqa: E402
import pressure_run  # noqa: E402
import workload  # noqa: E402

REMOTE = '/mnt/files/t1534.sat'


def main():
    board, ip, d = sys.argv[1:4]
    os.makedirs(d, exist_ok=True)
    sh = p.Shell(ip)
    tenants = [n for n, _ in workload.WEIGHTS[board]]
    pool = pressure_run.ARMS[board]['switch-lru'][0]
    sh.cmd('eviction policy weight lru')
    pressure_run.counters(sh.cmd(f'slm pager on {pool} ram'))
    bad = 0
    for seed in sys.argv[4:]:
        sh.cmd('slm pager reset')
        sh.cmd('slm trace clear')
        print(sh.cmd('slm trace start 1048576').strip().split('\n')[1:2], flush=True)
        a, n = time.time(), 0
        for tenant, mx, prompt in workload.requests(board, int(seed)):
            s = tenants.index(tenant)
            sh.cmd(f'slm reset {s}')
            m = p.STATS.search(sh.cmd(f'slm prompt {s} --max {mx} "{prompt}"', 3600))
            if not m:
                sys.exit(f'seed {seed}: no stats line')
            n += int(m[4])
        stats = pressure_run.counters(sh.cmd('slm pager stats'))
        sh.cmd('slm trace stop')
        status = sh.cmd('slm trace status')
        save = sh.cmd(f'slm trace save {REMOTE}', 600)
        out = f'{d}/{board}-seed{seed}.sat'
        if os.path.exists(out):
            os.unlink(out)
        subprocess.run([sys.executable, f'{REPO}/scripts/tools/slm-get.py', '--host', ip, '--port', '2323',
                        '--remote', REMOTE, '--out', out], check=True, stdout=subprocess.DEVNULL)
        sh.cmd(f'rm {REMOTE}')
        dropped = re.search(r'(\d+) dropped|dropped[=: ]+(\d+)', status)
        dropped = int(dropped[1] or dropped[2]) if dropped else None
        bad += dropped != 0
        with open(f'{d}/traces.jsonl', 'a') as f:
            f.write(json.dumps(dict(seed=int(seed), board=board, tokens=n, seconds=round(time.time() - a, 1),
                                    pool_mb=pool, pager=stats, status=status, save=save)) + '\n')
        print(seed, n, 'tok', f'{time.time() - a:.0f} s', os.path.getsize(out), 'bytes', stats['faults'],
              'faults, dropped', dropped, flush=True)
    print(sh.cmd('slm trace clear').strip()[-80:], sh.cmd('slm pager off').strip()[-20:])
    sh.close()
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
