import sys; sys.argv=['x']; exec(open('path.py').read().split("for k in 'FC'")[0])
import maps,refs
W='<scratch>/wt/'
E={'O':W+'series3-o/build/O-jet/slmos.elf'}
R=refs.refs(E['O'],seen); O_=[x for x in maps.secs('relink/O0.map') if x[0]=='.bss']
hot={}
for a,n in R:
    for s,m,f,b,z in O_:
        if b<=a<b+z: hot.setdefault(f,set()).add(n)
if __name__=='__main__':
    for f,v in sorted(hot.items(),key=lambda x:-len(x[1])): print(f.split('/')[-1][:60],len(v),sorted(v)[:5])
