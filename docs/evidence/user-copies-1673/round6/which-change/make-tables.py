# tab4.py <capture dir> <order, e.g. "R M H"> [<names of images for the difference table, first is the reference>]
# Tables of one ubench session: the per-boot record from labctl-calls.txt and
# the mean of every ubench row from the NN-send-ubench.txt captures.
import re, sys, os, datetime
D = sys.argv[1]; order = sys.argv[2].split(); imgs = sys.argv[3].split() if len(sys.argv) > 3 else []
def parse(txt):
    sec = ''; out = []
    for l in txt.splitlines():
        if 'server CPU 1' in l: sec = '1cpu '
        elif 'server CPU 2' in l: sec = '2cpu '
        m = re.match(r'\s*(.+?)\s+mean\s+([0-9.]+)', l)
        if m:
            lab = m.group(1).replace('receive + reply', 'r+r').replace('reply_wait, plain', 'rw plain').replace('reply_wait', 'rw')
            lab = lab.replace(' bytes,', 'B').replace('+ handle, ', '').replace(' bytes in', ' B in').replace(", none ready", '').replace(" (today's path)", '').replace('+ branch history cleared', 'history cleared')
            out.append((sec + lab, float(m.group(2))))
    return out
T = lambda s: datetime.datetime.strptime(s[:23], '%Y-%m-%dT%H:%M:%S.%f')
calls = []
cur = None
for line in open(os.path.join(D, 'labctl-calls.txt'), encoding='utf-8', errors='replace'):
    m = re.match(r'## issued (\S+)Z  result (\S+)Z  (\w+) (.*)', line)
    if m:
        cur = [T(m.group(1)), T(m.group(2)), m.group(3), m.group(4), '']; calls.append(cur)
    elif cur is not None:
        cur[4] += line
boots = []; b = None; last_hash = None; last_shutdown = None; watts = []
for t0, t1, n, arg, res in calls:
    if n == 'sdwire_hash' and '"kernel_2712.img"' in arg:
        m = re.search(r'digest\\": \\"([0-9a-f]{64})', res); last_hash = m.group(1) if m else '?'
    elif n == 'power_read':
        m = re.search(r'watts\\": ([0-9.]+)', res); watts.append((t1, float(m.group(1))))
    elif n == 'power_on':
        b = dict(hash=last_hash, on=t1, off=(t1 - last_shutdown).total_seconds() if last_shutdown else None); boots.append(b)
    elif n == 'serial_capture' and b is not None and 'prompt' not in b:
        b['prompt'] = t1; b['ok'] = 'slmos>' in res
    elif n == 'serial_send' and 'confirm_token' in arg and '"ubench"' in arg and b is not None:
        b['ubench'] = t0; b['within'] = res.count('within'); b['beyond'] = len(re.findall(r'limit \d+ ns: (?!within)', res))
    elif n == 'serial_send' and 'confirm_token' in arg and '"shutdown"' in arg:
        last_shutdown = t1
files = sorted(f for f in os.listdir(D) if f.endswith('-send-ubench.txt'))
assert len(files) == len(order) == len(boots), (len(files), len(order), len(boots))
count = {}; data = []
print('Per-boot record (times UTC, from the call log: the time a result was recorded, except `ubench`, the time its confirmed call was issued)')
print('boot image  kernel_2712.img sha256  off before, s  power_on   prompt     ubench     prompt to ubench, s  wall W before / after  [stop rule] lines')
for k, (f, img, b) in enumerate(zip(files, order, boots), 1):
    count[img] = count.get(img, 0) + 1; name = f'{img}-{count[img]}'
    txt = open(os.path.join(D, f)).read()
    pr = parse(txt); rows_of = [r for r, _ in pr]; v = [x for _, x in pr]; assert len(v) in (16, 23), (f, len(v))
    clk = sorted(set(re.findall(r'runs at (\d+) MHz', txt)))
    data.append((img, name, v, rows_of))
    wb = [w for t, w in watts if t <= b['ubench']][-1]; wa = [w for t, w in watts if t > b['ubench']][0]
    off = f"{b['off']:.0f}" if b['off'] is not None else 'first'
    h = lambda t: t.strftime('%H:%M:%S')
    print(f"{k:>3}  {name:<6} {b['hash'][:16]}        {off:>5}        {h(b['on'])}   {h(b['prompt'])}   {h(b['ubench'])}   {(b['ubench'] - b['prompt']).total_seconds():>8.1f}             {wb:.3f} / {wa:.3f}          {txt.count(': within')} within, {len(re.findall(r'limit \d+ ns: (?!within)', txt))} beyond; clocks {'/'.join(clk)} MHz")
print()
for nrows in sorted(set(len(d[2]) for d in data)):
    grp = [d for d in data if len(d[2]) == nrows]; rows = grp[0][3]
    print(f'Every boot of the images with {nrows} ubench rows, ns (mean of each row)')
    print('row'.ljust(17) + ''.join(d[1].rjust(9) for d in grp))
    for i, r in enumerate(rows):
        print(r.ljust(17) + ''.join(f'{d[2][i]:9.1f}' for d in grp))
    print()
M = {}
for img in dict.fromkeys(order):
    ns = [(n, v) for g, n, v, _ in data if g == img]; rows = [rr for g, n, v, rr in data if g == img][0]
    print(f'Image {img}: {len(ns)} boots, ns')
    print('row'.ljust(17) + ''.join(n.rjust(9) for n, _ in ns) + 'mean'.rjust(10) + 'min'.rjust(9) + 'max'.rjust(9) + 'range'.rjust(8))
    M[img] = []
    for i, r in enumerate(rows):
        v = [x[i] for _, x in ns]; M[img].append(sum(v) / len(v))
        print(r.ljust(17) + ''.join(f'{x:9.1f}' for x in v) + f'{M[img][-1]:10.1f}{min(v):9.1f}{max(v):9.1f}{max(v) - min(v):8.1f}')
    print()
for imgs in [g.split() for g in ' '.join(imgs).split('|') if g.strip()]:
    ref = imgs[0]; rows = [rr for g, n, v, rr in data if g == ref][0]
    print(f'Differences of the per-image means from {ref}, ns (and % of {ref})')
    print('row'.ljust(17) + ''.join(f'{g} - {ref}'.rjust(18) for g in imgs[1:]))
    for i, r in enumerate(rows):
        R = M[ref][i]
        print(r.ljust(17) + ''.join(f'{M[g][i] - R:+8.1f} ({(M[g][i] - R) / R * 100:+4.1f}%)'.rjust(18) for g in imgs[1:]))
