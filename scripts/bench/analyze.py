#!/usr/bin/env python3
"""Summarize D1 raw benchmark output: median [min-max] (n) per figure.

usage: analyze.py <kind> <file> [<file> ...]
  llama-bench  llama-bench -o jsonl files: per test, samples_ts minus the first
               sample (warm-up), tokens/s; prefill tests also as ms.
  http         llm_http_bench.py jsonl: per prompt, runs with warm=true:
               wall TTFT ms, server prefill ms, decode tok/s, tokens generated.
  slm          slmos_shell.py logs of slm prompt runs (one file per boot): per
               (prompt, --max), every run but the first in each file: ttft ms,
               decode tok/s. Chunked long prompts (a `slm reset 0` followed by
               chunk files ending in a --max 128 chunk, closed by `slm stats 0`)
               become one sample: sum of chunk ttft (chunked TTFT) and the last
               chunk's decode tok/s; the first sequence per file is dropped.
  kbench       slmos_shell.py logs of the #1417 bench verbs (one file per boot):
               p50 and Mean per verb, first run of each verb per file dropped.
  linux-kbench linux-kbench.sh output: p50 and Mean per test, run 1 dropped.
  mnist        slmos_shell.py logs of `model bench <m> N`: Avg latency us, the
               first run per file dropped.
  tests        kernel test logs (build/test-output.log copies): sums of the
               per-suite "Tests: N  Passed: P  Failed: F  [Ignored: I]" lines,
               and the failing test names. Counts, not timings.
  iperf        iperf-matrix.sh output dirs: per mode, Mbit/s at the receiver
               (TCP) or the reported rate and loss (UDP), runs 2..N, skipping
               runs that overlapped another iperf3 on test-pc.
Rule everywhere: warm runs only (the first per boot or per prompt is dropped),
median of the rest, min and max, n. Exits 1 if any figure has fewer than 5.
"""
import json
import re
import statistics
import sys
from collections import defaultdict

SHORT = []


def fmt(xs, nd=1):
    xs = [x for x in xs if x is not None]
    if not xs:
        return 'n/a'
    if len(xs) < 5:
        SHORT.append(len(xs))
    return f'{statistics.median(xs):.{nd}f} [{min(xs):.{nd}f}-{max(xs):.{nd}f}] (n={len(xs)})'


def llama_bench(files):
    for f in files:
        for line in open(f):
            if not line.strip():
                continue
            d = json.loads(line)
            s = d['samples_ts'][1:]
            ns = [x / 1e6 for x in d['samples_ns'][1:]]
            tag = (f"{f.split('/')[-1]}: pp{d['n_prompt']} tg{d['n_gen']} depth{d.get('n_depth', 0)} "
                   f"t{d['n_threads']} ngl{d['n_gpu_layers']}")
            extra = f'  ms {fmt(ns)}' if d['n_prompt'] and not d['n_gen'] else ''
            print(f'{tag}: tok/s {fmt(s, 2)}{extra}')


def http(files):
    rows = defaultdict(list)
    for f in files:
        for line in open(f):
            d = json.loads(line)
            if not d['warm']:
                continue
            rows[(f.split('/')[-1], d['prompt'])].append(d)
    for (f, p), v in rows.items():
        pre = [x.get('prompt_ms', x.get('prompt_eval_ms')) for x in v]
        ntok = sorted({x.get('predicted_n', x.get('eval_count')) for x in v})
        print(f'{f} {p}: wall_ttft_ms {fmt([x["wall_ttft_ms"] for x in v])}  '
              f'prefill_ms {fmt(pre)}  decode_tok_s {fmt([x["decode_tok_s"] for x in v], 2)}  '
              f'gen_tokens {ntok}')


SLM_LINE = re.compile(r'\[slm\] ttft=(\d+) ms\s+decode=([\d.]+) tok/s\s+total=(\d+) ms tokens=(\d+)')
CMD = re.compile(r'^===== \S+ cmd: (.*)$')


def blocks(f):
    cur, out = None, []
    for line in open(f, errors='replace'):
        m = CMD.match(line)
        if m:
            cur = [m.group(1), []]
            out.append(cur)
        elif cur is not None:
            cur[1].append(line)
    return out


def slm(files):
    single, chunked = defaultdict(list), defaultdict(list)
    for f in files:
        seen = set()
        seq = None
        for cmd, lines in blocks(f):
            text = ''.join(lines)
            m = SLM_LINE.search(text)
            if cmd == 'slm reset 0':
                seq = []
                continue
            pm = re.match(r'slm prompt 0 --raw --max (\d+) @(\S+)', cmd)
            if pm and '.chunks/' in pm.group(2):
                if seq is not None and m:
                    seq.append((int(m.group(1)), float(m.group(2)), int(pm.group(1)), int(m.group(4))))
                continue
            if cmd == 'slm stats 0' and seq:
                name = re.search(r'(L\d+)\.chunks', text) or None
                key = f'chunked ({len(seq)} chunks)'
                k2 = (key, seq[-1][2])
                tag = (k2, f)
                if tag in seen:
                    chunked[k2].append((sum(s[0] for s in seq), seq[-1][1], seq[-1][3]))
                seen.add(tag)
                seq = None
                continue
            if pm and m:
                key = (pm.group(2).split('/')[-1], int(pm.group(1)))
                if (key, f) in seen:
                    single[key].append((int(m.group(1)), float(m.group(2)), int(m.group(4))))
                seen.add((key, f))
    for (p, mx), v in sorted(single.items()):
        print(f'{p} --max {mx}: ttft_ms {fmt([x[0] for x in v], 0)}  decode_tok_s '
              f'{fmt([x[1] for x in v], 3)}  tokens {sorted({x[2] for x in v})}')
    for (k, mx), v in sorted(chunked.items()):
        print(f'{k}, last --max {mx}: chunked_ttft_ms {fmt([x[0] for x in v], 0)}  '
              f'decode_tok_s {fmt([x[1] for x in v], 3)}  tokens {sorted({x[2] for x in v})}')


def kbench(files):
    rows = defaultdict(lambda: defaultdict(list))
    for f in files:
        seen = set()
        for cmd, lines in blocks(f):
            if not cmd.startswith('bench '):
                continue
            text = ''.join(lines)
            p50 = re.search(r'p50: (\d+) ns', text)
            mean = re.search(r'Mean: (\d+) ns', text)
            wr = re.search(r'Write: (\d+) MiB/s', text)
            rd = re.search(r'Read:\s+(\d+) MiB/s', text)
            if cmd in seen:
                if p50:
                    rows[cmd]['p50_ns'].append(int(p50.group(1)))
                if mean:
                    rows[cmd]['mean_ns'].append(int(mean.group(1)))
                if wr:
                    rows[cmd]['write_MiBs'].append(int(wr.group(1)))
                if rd:
                    rows[cmd]['read_MiBs'].append(int(rd.group(1)))
            seen.add(cmd)
    for cmd, d in rows.items():
        print(cmd + ': ' + '  '.join(f'{k} {fmt(v, 0)}' for k, v in d.items()))


def linux_kbench(files):
    rows = defaultdict(lambda: defaultdict(list))
    for f in files:
        run = 0
        for line in open(f):
            if line.startswith('--- run'):
                run = int(line.split()[2])
                continue
            if run <= 1:
                continue
            m = re.match(r'(linux [^:]+): .*p50 (\d+) .*Mean (\d+) ns', line)
            if m:
                rows[m.group(1)]['p50_ns'].append(int(m.group(2)))
                rows[m.group(1)]['mean_ns'].append(int(m.group(3)))
            m = re.match(r'linux shared: .*Write (\d+) MiB/s; Read (\d+) MiB/s', line)
            if m:
                rows['linux shared']['write_MiBs'].append(int(m.group(1)))
                rows['linux shared']['read_MiBs'].append(int(m.group(2)))
    for k, d in rows.items():
        print(k + ': ' + '  '.join(f'{a} {fmt(v, 0)}' for a, v in d.items()))


def mnist(files):
    rows = defaultdict(list)
    for f in files:
        seen = set()
        for cmd, lines in blocks(f):
            m = re.search(r'Avg latency:\s+(\d+) us', ''.join(lines))
            if cmd.startswith('model bench') and m:
                if cmd in seen:
                    rows[cmd].append(int(m.group(1)))
                seen.add(cmd)
    for k, v in rows.items():
        print(f'{k}: avg_us {fmt(v, 0)}')


def policy(files):
    """slmos-policy-block.sh logs: decision latency, workload quality,
    eviction fault rates, stealing distribution (first run per command per
    file dropped for timings; fault rates are deterministic and reported as
    the set of values seen)."""
    lat = defaultdict(list)
    qual = defaultdict(lambda: defaultdict(list))
    e2e = defaultdict(set)
    evict = defaultdict(set)
    sel = defaultdict(list)
    steal = defaultdict(list)
    for f in files:
        seen = set()
        for cmd, lines in blocks(f):
            text = ''.join(lines)
            warm = cmd in seen
            seen.add(cmd)
            if cmd == 'bench sched-policy' and warm:
                for m in re.finditer(r'^\s+(\S+)\s+\d+/\d+ ok\s+(\d+) ns/decision', text, re.M):
                    lat[m.group(1)].append(int(m.group(2)))
            m = re.match(r'bench sched-policy --workload (\S+)', cmd)
            if m:
                for r in re.finditer(r'^(\w+)\s+\|\s+(\d+)/(\d+)\s+\|\s+(\d+)\s+\|\s+([\d.]+)%\s+\|\s+(\d+)\s+\|\s+(\d+)\s+\|\s+(\d+)\s+\|\s+([\d.]+)\s+\|\s+([\d.]+)', text, re.M):
                    q = qual[(m.group(1), r.group(1))]
                    q['dl_miss_pct'].append(float(r.group(5)))
                    q['p50_us'].append(int(r.group(6)))
                    q['p99_us'].append(int(r.group(7)))
                    q['tasks_s'].append(float(r.group(10)))
            m = re.match(r'bench eviction-e2e --policy (\S+)', cmd)
            if m:
                r = re.search(r'^\s+' + re.escape(m.group(1)) + r'((?:\s+\d+%)+)', text, re.M)
                if r:
                    e2e[m.group(1)].add(r.group(1).split().__str__())
            if cmd == 'bench eviction':
                for r in re.finditer(r'^(\w+)\s+(\d+)\s+(\d+)\s+(\d+)\s+(\d+)%', text, re.M):
                    evict[r.group(1)].add(f'{r.group(2)} faults/{r.group(4)} ({r.group(5)}%)')
            if cmd == 'eviction stats':
                r = re.search(r'Avg select latency:\s+(\d+) ns', text)
                if r:
                    sel['eviction stats avg select ns'].append(int(r.group(1)))
            if cmd == 'bench stealing' and warm:
                r = re.search(r'Wall-clock:\s+\d+ ms \((\d+) us\)', text)
                if r:
                    steal['burst16 wall_us'].append(int(r.group(1)))
                cpus = re.findall(r'CPU (\d+): (\d+) tasks', text)
                if cpus:
                    steal['burst16 tasks off CPU 1'].append(
                        sum(int(n) for c, n in cpus if c != '1'))
            if cmd == 'bench stealing --sustain':
                r = re.search(r'Completed:\s+(\d+) / (\d+)', text)
                if r:
                    steal['sustain completed'].append(int(r.group(1)))
                cpus = re.findall(r'CPU (\d+): \d+ tasks \(([\d.]+)%\)', text)
                if cpus:
                    steal['sustain share off CPU 1 %'].append(
                        sum(float(p) for c, p in cpus if c != '1'))
    for k, v in sorted(lat.items()):
        print(f'decision latency {k}: ns {fmt(v, 0)}')
    for (w, p), d in sorted(qual.items()):
        print(f'workload {w} {p}: ' + '  '.join(f'{a} {fmt(x, 1)}' for a, x in d.items()))
    for k, v in sorted(e2e.items()):
        print(f'eviction-e2e {k}: fault% s0..s7 {sorted(v)} ({"deterministic" if len(v) == 1 else "VARIES"})')
    for k, v in sorted(evict.items()):
        print(f'bench eviction {k}: {sorted(v)}')
    for k, v in sel.items():
        print(f'{k}: {fmt(v, 0)}')
    for k, v in steal.items():
        print(f'stealing {k}: {fmt(v, 1)}')


def tests(files):
    for f in files:
        t = p = fl = ig = suites = 0
        fails = []
        for line in open(f, errors='replace'):
            m = re.match(r'Tests: (\d+)\s+Passed: (\d+)\s+Failed: (\d+)(?:\s+Ignored: (\d+))?', line)
            if m:
                suites += 1
                t += int(m.group(1))
                p += int(m.group(2))
                fl += int(m.group(3))
                ig += int(m.group(4) or 0)
            m = re.match(r'\s+\[FAIL\] (test_\w+)', line)
            if m:
                fails.append(m.group(1))
        print(f'{f.split("/")[-1]}: suites {suites} tests {t} passed {p} failed {fl} '
              f'ignored {ig} failing {sorted(set(fails))}')


def iperf(dirs):
    import os
    rows = defaultdict(lambda: defaultdict(list))
    for d in dirs:
        bad = set()
        for line in open(os.path.join(d, 'runs.tsv')).read().splitlines()[1:]:
            mode, run, _, foreign = line.split('\t')
            if foreign != 'none':
                bad.add((mode, int(run)))
        for fn in sorted(os.listdir(d)):
            m = re.match(r'(tcp|udp)-(rx|tx)-(\d+)\.json$', fn)
            if not m:
                continue
            mode, run = f'{m.group(1)}-{m.group(2)}', int(m.group(3))
            if run == 1 or (mode, run) in bad:
                continue
            r = rows[(d, mode)]
            txt = open(os.path.join(d, fn), errors='replace').read()
            try:
                # iperf3 can print an error line before the JSON (seen on
                # pi5-slmos, #1425); parse from the first '{'
                j = json.loads(txt[txt.index('{'):])
            except ValueError:
                r['errors'].append(1)   # empty or truncated: the run failed
                continue
            if 'error' in j:
                r['errors'].append(1)
                continue
            e = j['end']
            if m.group(1) == 'tcp':
                r['Mbit_s'].append(e['sum_received']['bits_per_second'] / 1e6)
                r['retransmits'].append(e['sum_sent'].get('retransmits', 0))
            else:
                rx = e.get('sum_received', e['sum'])   # rate that arrived, not offered
                r['Mbit_s'].append(rx['bits_per_second'] / 1e6)
                r['lost_pct'].append(rx.get('lost_percent', 0))
            cpu = e.get('cpu_utilization_percent', {})
            if cpu:
                r['remote_cpu_pct'].append(cpu.get('remote_total'))
                r['host_cpu_pct'].append(cpu.get('host_total'))
    for (d, mode), v in sorted(rows.items()):
        print(f'{d.rstrip("/").split("/")[-1]} {mode}: '
              + '  '.join(f'{k} {fmt(x, 1)}' for k, x in v.items()))


if __name__ == '__main__':
    kind, files = sys.argv[1], sys.argv[2:]
    {'llama-bench': llama_bench, 'http': http, 'slm': slm, 'kbench': kbench,
     'linux-kbench': linux_kbench, 'mnist': mnist, 'tests': tests, 'iperf': iperf, 'policy': policy}[kind](files)
    if SHORT:
        print(f'WARNING: {len(SHORT)} figure(s) with fewer than 5 warm runs', file=sys.stderr)
        sys.exit(1)
