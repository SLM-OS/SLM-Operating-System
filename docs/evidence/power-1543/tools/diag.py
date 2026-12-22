#!/usr/bin/env python3
"""diag.py <ip> <out.jsonl> <step...>: run steps on the SLM-OS telnet shell, log UTC limits.
steps: idle:<label>:<sec>  sh:<cmd>  load  dec:<label>:<n>  pokes:<file>"""
import json, sys, time
sys.path.insert(0, 'docs/evidence/d1-power/tools')
import power_run as p
ip, out, steps = sys.argv[1], open(sys.argv[2], 'a'), sys.argv[3:]
def log(**k):
    out.write(json.dumps(k) + '\n'); out.flush(); print(json.dumps(k)[:1500], flush=True)
sh = p.Shell(ip)
for s in steps:
    k, _, a = s.partition(':')
    if k == 'sh':
        log(cmd=a, t=p.iso(time.time()), out=sh.cmd(a))
    elif k == 'idle':
        l, n = a.rsplit(':', 1); time.sleep(8); t = time.time(); time.sleep(float(n))
        log(label=l, since=p.iso(t), until=p.iso(time.time()))
    elif k == 'mode':
        log(mode=a, out=sh.cmd(f'poke 80bcf984 {a}'))
    elif k == 'nosess':
        l, n = a.rsplit(':', 1); sh.close(); time.sleep(6); t = time.time(); time.sleep(float(n))
        log(label=l, since=p.iso(t), until=p.iso(time.time())); sh = p.Shell(ip)
    elif k == 'load':
        log(out=sh.cmd('slm load /boot/models/qwen2.5-1.5b-instruct-q4_k_m.gguf') +
            sh.cmd('slm launch 0 --ctx 4096 --sampler greedy --seed 1 --gpu on'))
    elif k == 'dec':
        l, n = a.rsplit(':', 1); r = []
        for i in range(int(n) + 1):
            t = time.time(); sh.cmd('slm reset 0'); o = sh.cmd(f'@prompt:{p.P1}:256'); m = p.STATS.search(o)
            if i == 1: t0 = t
            r.append(dict(tok_s=float(m[2]), ttft=int(m[1]), tokens=int(m[4]), bytes=len(o)))
        log(label=l, since=p.iso(t0), until=p.iso(time.time()), tokens=sum(x['tokens'] for x in r[1:]), req=r)
    elif k == 'pokes':
        n = 0
        for line in open(a):
            off, val = line.split()[:2]
            o = sh.cmd(f'poke {0x17000000 + int(off, 16):x} {val}'); n += 1
        log(pokes=n, file=a, last=o, t=p.iso(time.time()))
sh.close()
