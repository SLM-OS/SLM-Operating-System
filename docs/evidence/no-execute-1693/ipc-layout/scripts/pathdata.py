"""which data on the bench's path has another address than in O: from the code of both images, function by function, in order"""
import sys; sys.argv=['x']; exec(open('path.py').read().split("for k in 'FC'")[0])
import refs
W='<scratch>/wt/'
E={'C':W+'series3-c/build/C-jet/slmos.elf','CT':'relink/CT.elf','CD':'relink/CD.elf','CB':'relink/CB.elf'}
def by(e):
    d={}
    for a,n in refs.refs(e,seen): d.setdefault(n,[]).append(a)
    return {n:sorted(v) for n,v in d.items()}
o=by(W+'series3-o/build/O-jet/slmos.elf')
for k,e in E.items():
    x=by(e); dif={}
    for n in o:
        for a in set(x.get(n,[]))-set(o[n]):
            if a>=0x80940000: dif.setdefault(hex(a),[]).append(n)
    print(k,'data addresses on the path that O does not have:',len(dif),{a:len(v) for a,v in list(sorted(dif.items()))[:8]} if len(dif)<40 else '')
