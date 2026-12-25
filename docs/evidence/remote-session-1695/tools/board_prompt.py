#!/usr/bin/env python3
"""usage: SSHPASS=.. board_prompt.py <ip> [ssh port] [tokens read, default 3900] [tokens of the stalled prompt, default 3900]
The 60 s limit for a stalled SSH client in `slm prompt` (#1814): real model, OpenSSH clients.
Before: SmolLM2-135M loaded as model 0, then
  slm launch 0 --ctx 4096 --sampler greedy   = session 0
  slm launch 0 --ctx 512                     = session 1
Needs three session places. The prompt is three lines of 64 '='; the model goes on with such
lines, about 32 bytes per token. Client A gets a socket with a 4096-byte receive buffer
(fdpass.py), so that only a known amount of output fits on the way (absorb.py).
 0. one prompt on each session (what they allocate once), then the Rust heap.
 1. A reads a prompt to its end, but pauses 20 s of every 22 (SIGSTOP to ssh itself): not ended.
 2. A stops for good. W watches the token count of A's prompt: once it stands still the prompt
    has stalled. 55 to 85 s later A's session must be gone and W's next prompt run.
Exit 0 = ok, 1 = FAILURE (also: stalled and not ended), 2 = NOT VALID (never stalled, or part 1 under 65 s: says nothing)."""
import sys,os,time,re,subprocess,signal
HERE=os.path.dirname(os.path.abspath(__file__))
S=open(os.path.join(HERE,'board_limit.py')).read(); S=S[S.index('def say('):S.index('def flood(')]
ip=sys.argv[1]; port=sys.argv[2] if len(sys.argv)>2 else '2222'
nread=sys.argv[3] if len(sys.argv)>3 else '3900'; nstall=sys.argv[4] if len(sys.argv)>4 else '3900'
bad=0; T0=time.time(); exec(S)
A={'subprocess':subprocess,'os':os,'time':time,'signal':signal,'sys':sys,'port':port,'ip':ip,'say':say}
exec(S[S.index('class C:'):].replace("'-tt',","'-tt','-o','ProxyUseFdpass=yes','-o','ProxyCommand=%s/fdpass.py %%h %%p 4096',"%HERE.replace('%','%%')),A); Small=A['C']
clean=lambda b: b.decode('latin1').replace('\r','')
def sh(c,l,t=20,pat=b'slmos>'):
    c.rx(.3); c.send(l); return clean(c.rx(t,pat))
heap=lambda: re.search(r'Rust heap.*?Used:\s+(\d+ KB)',sh(w,'mem'),re.S).group(1)
ntasks=lambda: len(set(re.findall(r'\bsshd-\d+',sh(w,'tasks'))))
def stats():      # (runs, tokens decoded so far)
    o=sh(w,'slm stats 0',30); m=re.search(r'decode\s+: (\d+) tokens',o); return 'prompt running' in o,int(m.group(1)) if m else -1,o
def notvalid(s): print('%4.0f s NOT VALID: %s'%(time.time()-T0,s)); print('result: NOT VALID' if not bad else 'result: FAILURE, and part 2 NOT VALID'); sys.exit(1 if bad else 2)
LONG='slm prompt 0 --raw --max %s "'+('='*64+'\\n')*3+'"'
w,a=C(),Small()
import atexit; atexit.register(lambda: [c.q.kill() for c in (w,a)])     # also after NOT VALID: no client stays
for k in '01': o=sh(w,'slm prompt %s --raw --max 2 "hi"'%k,300); say('stop=' in o,'0. prompt on session '+k); sh(w,'slm reset '+k)
h0=heap()
# 1
a.send(LONG%nread); t=time.time(); o=b''; pid=a.pid(); stops=0
while time.time()-t<1500 and b'stop=' not in o and a.q.poll() is None:
    os.kill(pid,signal.SIGSTOP); time.sleep(20); os.kill(pid,signal.SIGCONT); stops+=1; o+=a.rx(2,b'stop=')
d=time.time()-t; o=clean(o+a.rx(20,b'slmos>')); m=re.search(r'tokens=(\d+) bytes=(\d+) stop=(\w+)',o)
say(bool(m) and a.works(),'1. client that reads and pauses: %d pauses of 20 s, %.0f s, %s; its session goes on'%(stops,d,m and m.group(0)))
short=d<65
if short: print('     NOT VALID: part 1 took %.0f s; under 65 s it says nothing about the limit'%d)
sh(w,'slm reset 0'); n0=ntasks()
# 2
a.send(LONG%nstall); o=b''; e=time.time()+300
while time.time()<e and o.count(b'=')<192+20: o+=a.rx(1)      # the echo, then output
a.stop(); t=time.time(); count=-1; since=t; refused=0; stalled=None
while True:
    run,c,o=stats(); now=time.time()
    if not run: break
    if c!=count: count=c; since=now
    if stalled is None and now-since>=20: stalled=count; print('%4.0f s      2. prompt stands at %d tokens, since %.0f s after the stop'%(now-T0,count,since-t),flush=True)
    if stalled is not None and now-since>100: break
    if now-t>2400: notvalid('2. after %.0f s the prompt still made tokens (%d)'%(now-t,c))
    if stalled is not None: refused+='already running' in sh(w,'slm prompt 1 --raw --max 2 "hi"',300)
    time.sleep(2)
idle=time.time()-since; n=ntasks()
if stalled is None and n==n0: notvalid('2. the prompt finished without stalling: %r'%re.sub(r'\s+',' ',o)[:260])
if run: say(False,'2. STALLED AND NOT ENDED: %.0f s without a token, session tasks %d'%(idle,n)); a.cont()
else:
    say(stalled is not None and 55<=idle<=85 and refused>0,'2. ended %.0f s after the last token (%s), other prompts refused %d times'%(idle,stalled,refused))
    say(n==n0-1,'2. ssh session tasks %d, before %d'%(n,n0))
    for k in '10': o=sh(w,'slm prompt %s --raw --max 2 "and"'%k,300); say('stop=' in o,'2. next prompt, session %s: %r'%(k,o[-90:])); sh(w,'slm reset '+k)
    h1=heap(); say(h0==h1,'2. rust heap %s, before %s'%(h1,h0))
    b=C(); say(b.works(),'2. a new session'); b.end(); a.cont(); o=a.rx(40); time.sleep(.5)
    say(a.q.poll() is not None and b'stop=' not in o,'2. client A ended after %d more bytes: %r'%(len(o),clean(o)[-50:]))
a.end(); w.end(); print('result: '+('FAILURE' if bad else 'part 2 OK, part 1 NOT VALID (too short)' if short else 'OK')); sys.exit(1 if bad else 2 if short else 0)
