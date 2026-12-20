"""usage: quick.py <raw n5 dir> <samples file> <cycle>: copy the reading set into raw and print each window's mean."""
import json, os, sys
from datetime import datetime as D
raw, f, c = sys.argv[1:4]
o = json.load(open(f)); o = json.loads(o['result']) if 'result' in o else o
os.makedirs(f'{raw}/power', exist_ok=True)
json.dump(o, open(f'{raw}/power/samples-pi-5-2-{c}.json', 'w'))
T = lambda s: D.fromisoformat(s.replace('Z', '+00:00')).timestamp()
s = [(T(x['at']), x['watts']) for x in o['samples']]
print('samples', len(s), 'coverage', o['coverage'])
def mean(a, b):     # trapezoid, held at the ends
    q = [(t, w) for t, w in s if a <= t <= b]
    q = [(a, q[0][1])] + q + [(b, q[-1][1])]
    return sum((q[i+1][0]-q[i][0])*(q[i+1][1]+q[i][1])/2 for i in range(len(q)-1))/(b-a), len(q)-2
for l in open(f'{raw}/windows.jsonl'):
    w = json.loads(l)
    if str(w['cycle']) != c: continue
    m, n = mean(T(w['since']), T(w['until']))
    print(w['label'].split('/')[1], f'{m:.4f} W', n, 'readings', f"{m*w['seconds']/w['tokens']:.4f} J/token" if 'tokens' in w else '')
