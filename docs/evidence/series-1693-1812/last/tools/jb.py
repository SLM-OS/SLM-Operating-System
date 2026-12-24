#!/usr/bin/env python3
"""jb.py <ip> <log>: clocks fixed, the bench of one Jetson boot, clocks before and after, clocks auto"""
import os; ROOT = os.path.abspath(__file__).split('/docs/evidence/')[0]
import re,sys,time,statistics as st
sys.path.insert(0,ROOT+'/docs/evidence/d1-power/tools')
import power_run as p
ip,path=sys.argv[1:3]; L=open(path,'a'); sh=p.Shell(ip)
def w(t): L.write(t.replace(ip,'<board>')+'\n'); L.flush()
def cmd(c,t=120): o=sh.cmd(c,t); w(f'>>> {p.iso(time.time())} {c}\n{o}'); return o
def say(t): print(t,flush=True); w(t)
say(' '.join(cmd('kernel status').split())[:120]); say(cmd('clocks fixed').strip()); time.sleep(2); say(cmd('clocks').strip())
for c,n in (('bench context 1 1000',6),('bench ipc same 1000',10),('bench ipc cross 1000',10)):
    v=[]
    for i in range(n):
        o=cmd(c)
        if 'result: ok' not in o.lower(): say(f'NOT OK {c}: {o[-300:]}')
        m=re.search(r'(?i)mean[^\d]*([\d.]+)',o); v.append(float(m[1])) if m else say('no mean: '+o)
    say(f'RESULT {c}: {v} mean {st.mean(v):.1f} median {st.median(v):.1f}')
say(cmd('clocks').strip()); say(cmd('clocks auto').strip()); sh.close()
