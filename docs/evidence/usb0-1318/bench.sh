#!/bin/bash
# bench.sh <outdir> <label:ip>...  — 3x10s TCP iperf3 from test-pc (wired), both directions
OUT=$1; shift; mkdir -p "$OUT"
SRV=root@192.168.4.136
for k in 1 2 3; do
  for t in "$@"; do
    name=${t%%:*}; ip=${t#*:}
    for d in rx tx; do
      opt=""; [ $d = tx ] && opt="-R"
      ssh $SRV "iperf3 -c $ip -t 10 -J $opt" > "$OUT/${name}_dut${d}_run$k.json" 2>&1
      sleep 2
    done
  done
done
python3 -I - "$OUT" <<'PY'
import json,glob,sys,os,statistics as st,collections
r=collections.defaultdict(list)
for f in sorted(glob.glob(sys.argv[1]+'/*.json')):
    b=os.path.basename(f).rsplit('_run',1)[0]
    try:
        j=json.load(open(f)); bps=j['end']['sum_received']['bits_per_second']/1e6
    except Exception as e:
        bps=float('nan')
    r[b].append(bps)
for k,v in sorted(r.items()):
    print(f"{k:14s} runs={' '.join(f'{x:7.1f}' for x in v)}  median={st.median(v):7.1f} Mbit/s")
PY
