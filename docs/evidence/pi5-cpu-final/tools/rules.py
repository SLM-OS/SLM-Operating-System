"""Rules of METHOD.md that both drivers and summarize.py share.

rows: one setting's lines in order, kind 'reading' (when, temp, word) and 'request' (phase, n, prompt_ms,
decode_ms, tokens, text). On SLM-OS mark_late() adds decode_free_ms: decode without late firmware replies."""
import re
import statistics

HEAT_LIMIT, COOL, STEP = 55.0, 45.0, 0.005  # heat state
SLOW, HOT = 1.01, 75.0                      # throttling, rule (b)
LATE, TOL, WARM = 101.0, 12.0, 0.012        # ms of a late reply; noise in ms; the step of #1837 with a margin
STATS = re.compile(r'\[slm\] ttft=(\d+) ms\s+decode=([\d.]+) tok/s\s+total=\d+ ms tokens=(\d+)')


def decode(r):
    return r.get('decode_free_ms', r['decode_ms'])


def void(rows):
    """Why a window does not count, or None: too cool after the 55 C reading, or a step inside it."""
    hot = False
    for r in (r for r in rows if r['kind'] == 'reading'):
        if hot and r['temp'] < COOL:
            return f"{r['temp']} C at {r['when']}"
        hot = hot or r['temp'] >= HEAT_LIMIT
    if not hot:
        return f'{HEAT_LIMIT} C not reached'
    d = [decode(r) for r in rows if r['kind'] == 'request' and r['phase'] == 'window']
    a, b = statistics.median(d[:len(d) // 2]), statistics.median(d[(len(d) + 1) // 2:])
    if abs(b / a - 1) > STEP:
        return f'step inside the window: {a:.1f} to {b:.1f} ms'
    return None


def late(ms, base, low=TOL, high=TOL):
    """Number of late replies in a time: the k that puts it within base-low..base+high; None if there is none."""
    return next((k for k in range(9) if base - low <= ms - k * LATE <= base + high), None)


def mark_late(rows):
    """Add late_decode and decode_free_ms to the window's requests. A time that fits no whole number
    of late replies stays as it is, with late_decode None."""
    q = [r for r in rows if r['kind'] == 'request' and r['phase'] == 'window']
    base = min(r['decode_ms'] for r in q)
    for r in q:
        r['late_decode'] = late(r['decode_ms'], base)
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
            k = late(ms, bases[g], warm if g[2] == 'first' else TOL, warm)
            n += k or 0
            if k is None:
                odd.append((g[2], round(ms - bases[g], 1)))
    return n, odd


def console_late(text):
    """(late replies on the console after the shell came up, why the capture has a gap or None)."""
    if 'Debug Shell' not in text:
        return 0, 'no shell banner'
    after = text.split('Debug Shell', 1)[1]
    n = len(re.findall(r'mailbox: slow reply to tag 0x[0-9a-f]{8}, \d+ ms', after))
    if n != after.count('slow reply'):
        return n, 'a slow-reply line is cut'
    if not re.search(r'shell-tcp: session \d+ closed', after):
        return n, 'the end of the session is missing'
    return n, None


def throttled(rows):
    """METHOD.md, "Throttling", rule (b): why a counted window is discarded, or None."""
    a = next(i for i, r in enumerate(rows) if r.get('when') == 'before window')
    rows = [r for r in rows[a:] if r['kind'] in ('reading', 'request')]
    d = [decode(r) for r in rows if r['kind'] == 'request']
    limit = SLOW * statistics.median(d[:len(d) // 2])
    run = []
    for i, r in enumerate(rows):
        if r['kind'] == 'reading':
            continue
        run = run + [i] if decode(r) >= limit else []
        if len(run) < 2:
            continue
        # the readings next to the pair: the last one before it and the first one after it
        before = [x['temp'] for x in rows[:run[-2]] if x['kind'] == 'reading'][-1]
        after = next(x['temp'] for x in rows[i:] if x['kind'] == 'reading')
        if min(before, after) >= HOT:
            p, q = rows[run[-2]], r
            return (f"slowdown when hot: requests {p['n']} and {q['n']} {decode(p):.0f} and {decode(q):.0f} ms, "
                    f"limit {limit:.0f} ms, {before} and {after} C")
    return None
