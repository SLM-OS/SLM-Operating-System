import re,statistics as st
R={}
for t in (1,2,3):
    for i in ('O','C','CT','CD'):
        x=open(f'run/T{t}-{i}-bench.log').read()
        for c,v in re.findall(r'RESULT (bench [\w ]+): (\[.*?\])',x): R.setdefault(c,{}).setdefault(i,[]).append(st.mean(eval(v)))
for c,d in R.items():
    print(c,{k:[round(x,1) for x in v]+['mean',round(st.mean(v),2)] for k,v in d.items()})
s=R['bench ipc same 1000']; m={k:st.mean(v) for k,v in s.items()}
print('O against C repeats:',min(s['C'])>max(s['O']),f"{m['C']-m['O']:+.2f} ns {100*(m['C']/m['O']-1):+.2f} %")
for k in ('CT','CD'): print(k,'back:',max(s[k])<min(s['C']),f"share {100*(m['C']-m[k])/(m['C']-m['O']):.0f} %",f"left over O {m[k]-m['O']:+.2f} ns",'above all O:',min(s[k])>max(s['O']))
