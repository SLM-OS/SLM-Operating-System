# maptext.py <map>: per input object, the start and size of its .text piece in the .text output section
import re, sys
out = []; insec = False; pend = None
for l in open(sys.argv[1]):
    if l.startswith('.text '): insec = True; continue
    if insec and re.match(r'^\.\S', l): break
    if not insec: continue
    m = re.match(r'^ (\.text\S*)\s*$', l)
    if m: pend = m.group(1); continue
    m = re.match(r'^ (\.text\S*)\s+0x([0-9a-f]+)\s+0x([0-9a-f]+)\s+(\S+)', l) or (pend and re.match(r'^\s+0x([0-9a-f]+)\s+0x([0-9a-f]+)\s+(\S+)', l))
    if m:
        g = m.groups()
        if len(g) == 3: g = (pend,) + g
        pend = None
        if int(g[2], 16): out.append((int(g[1], 16), int(g[2], 16), g[0], g[3]))
        continue
    m = re.match(r'^ \*fill\*\s+0x([0-9a-f]+)\s+0x([0-9a-f]+)', l)
    if m: out.append((int(m.group(1), 16), int(m.group(2), 16), '*fill*', ''))
for a, s, sec, f in out: print(f'{a:#x} {s:#x} {sec} {f}')
