"""Rules of METHOD.md that both drivers and summarize.py share.

rows: one setting's lines in order, kind 'reading' (when, temp, word) and 'request' (phase, n, prompt_ms,
decode_ms, tokens, text). On SLM-OS mark_late() adds decode_free_ms: decode without late firmware replies."""
import re
import statistics

SLOW, HOT = 1.01, 75.0                      # a slow request; where a slowdown counts as throttling
LEVEL, STEP = 1.005, 0.005                  # window's mean over the base; difference of its halves
TAIL = 5                                    # requests of the heat phase that count for the base
LATE, TOL, WARM = 101.0, 12.0, 0.012        # ms of a late reply; noise in ms; the step of #1837 with a margin
WARM_DECODE, MOST = 0.02, 85.0              # the same for decodes in boot_late(); ms, from 89 on k and k + 1 late replies overlap
TAGS = ('0x00030046', '0x00030004')         # get throttled, get the highest allowed clock: the kernel asks both inside prompts
STATS = re.compile(r'\[slm\] ttft=(\d+) ms\s+decode=([\d.]+) tok/s\s+total=\d+ ms tokens=(\d+)')


def decode(r):
    return r.get('decode_free_ms', r['decode_ms'])


def window(rows):
    return [r for r in rows if r['kind'] == 'request' and r['phase'] == 'window']


def judged(rows):
    """The requests that give the base: the last ones of the heat phase and the whole window."""
    return [r for r in rows if r['kind'] == 'request' and r['phase'] == 'heat'][-TAIL:] + window(rows)


def base(rows):
    """The setting's fast level: the median of the three fastest decode times of judged()."""
    return sorted(decode(r) for r in judged(rows))[1]


def judge(rows, cool=None):
    """Does a window count? (None, None), ('throttled', why): the boot ends, or ('void', why): repeated once."""
    a = next(i for i, r in enumerate(rows) if r.get('when') == 'before window')
    w = [r for r in rows[a:] if r['kind'] in ('reading', 'request')]
    limit, run, slow = SLOW * base(rows), [], []
    for i, r in enumerate(w):
        if r['kind'] == 'reading':
            continue
        run = run + [i] if decode(r) >= limit else []
        if len(run) < 2:
            continue
        # the readings next to the pair: the last one before it and the first one after it
        before = [x['temp'] for x in w[:run[-2]] if x['kind'] == 'reading'][-1]
        after = next(x['temp'] for x in w[i:] if x['kind'] == 'reading')
        p = w[run[-2]]
        slow.append((min(before, after) >= HOT, f"requests {p['n']} and {r['n']} {decode(p):.0f} and {decode(r):.0f} ms, "
                     f'limit {limit:.0f} ms, {before} and {after} C'))
    for hot, why in slow:
        if hot:
            return 'throttled', f'slowdown when hot: {why}'
    if slow:
        return 'void', f'slowdown: {slow[0][1]}'
    if cool is not None and (low := min((r for r in w if r['kind'] == 'reading'), key=lambda r: r['temp']))['temp'] < cool:
        return 'void', f"{low['temp']} C at {low['when']}"
    d = [decode(r) for r in window(rows)]
    if statistics.mean(d) > LEVEL * base(rows):
        return 'void', f'mean {statistics.mean(d):.1f} ms, fast level {base(rows):.1f} ms'
    x, y = statistics.median(d[:len(d) // 2]), statistics.median(d[(len(d) + 1) // 2:])
    if abs(y / x - 1) > STEP:
        return 'void', f'step inside the window: {x:.1f} to {y:.1f} ms'
    return None, None


def late(ms, base_ms, low=TOL, high=TOL):
    """Number of late replies in a time: the k that puts it within base-low..base+high; None if there is none."""
    return next((k for k in range(9) if base_ms - low <= ms - k * LATE <= base_ms + high), None)


def mark_late(rows):
    """Add late_decode and decode_free_ms to the requests of judged(). A time that fits no whole number
    of late replies stays as it is, with late_decode None."""
    q = judged(rows)
    fast = min(r['decode_ms'] for r in q)
    for r in q:
        r['late_decode'] = late(r['decode_ms'], fast)
        r['decode_free_ms'] = r['decode_ms'] - LATE * (r['late_decode'] or 0)


def prompt_times(telnet):
    """Times of all prompts in a <boot>-telnet.txt: {(command, threads, 'first' or 'decode'): [ms]}."""
    out, k = {}, None
    parts = re.split(r'^##### \S+Z (.*)$', telnet, flags=re.M)
    for c, text in zip(parts[1::2], parts[2::2]):
        if c.startswith('slm launch') and (m := re.search(r'threads=(\d)', text)):
            k = m[1]
        m = STATS.search(text)
        if m and int(m[3]) > 1:
            out.setdefault((c, k, 'first'), []).append(float(m[1]))
            out.setdefault((c, k, 'decode'), []).append((int(m[3]) - 1) * 1000 / float(m[2]))
    return out


def smallest(boots):
    """The smallest time of each kind over all boots with one image (a list of prompt_times())."""
    out = {}
    for times in boots:
        for g, v in times.items():
            out[g] = min([*v, out.get(g, float('inf'))])
    return out


def boot_late(times, bases):
    """All late replies of a boot, from its prompts' times alone: (number, times that fit no whole number)."""
    n, odd = 0, []
    for g, v in times.items():
        for ms in v:
            # the base of the decode is a fast request; that of the first token can be a warm one too
            warm = TOL + WARM * bases[g]
            k = late(ms, bases[g], warm, warm) if g[2] == 'first' else late(ms, bases[g], TOL, min(TOL + WARM_DECODE * bases[g], MOST))
            n += k or 0
            if k is None:
                odd.append((g[2], round(ms - bases[g], 1)))
    return n, odd


def console_late(text):
    """After the shell came up: (late replies to TAGS, late replies to other tags, why the capture has a gap or None)."""
    if 'Debug Shell' not in text:
        return 0, 0, 'no shell banner'
    after = text.split('Debug Shell', 1)[1]
    tags = re.findall(r'mailbox: slow reply to tag (0x[0-9a-f]{8}), \d+ ms', after)
    n = sum(tag in TAGS for tag in tags)
    other = len(tags) - n
    if len(tags) != after.count('slow reply'):
        return n, other, 'a slow-reply line is cut'
    if not re.search(r'shell-tcp: session \d+ closed', after):
        return n, other, 'the end of the session is missing'
    return n, other, None
