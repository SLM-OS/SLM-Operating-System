#!/bin/bash
# Preparation boot of the #1744 final benchmark (../METHOD.md), not counted: checks
# what is installed on SD Linux and sends one request to each server. Changes no
# installed file; ends in the 25W mode.
# usage: prepare.sh <ip>
set -u
D=$(cd "$(dirname "$0")" && pwd); REPO=$(cd "$D/../../../../.." && pwd); IP=$1
run() { ssh -o BatchMode=yes "root@$IP" "$@" < /dev/null; }
echo "== power mode as booted"; run 'nvpmodel -q; systemctl is-active ollama; systemctl is-enabled ollama; efibootmgr | grep -E "^Boot(Next|Order)"; timedatectl | grep -i sync; cat /etc/nv_tegra_release | head -1'
echo "== versions"; run '/root/d1/llama.cpp/build/bin/llama-server --version 2>&1 | grep -v "^ggml\|^load"; git -C /root/d1/llama.cpp log -1 --format=%H; git -C /root/d1/llama.cpp status --porcelain | head -3; grep -E "CMAKE_BUILD_TYPE:|GGML_CUDA:|CUDA_ARCHITECTURES:" /root/d1/llama.cpp/build/CMakeCache.txt; ollama --version 2>&1 | tail -1; sha256sum /root/d1/llama.cpp/build/bin/llama-server /usr/local/bin/ollama; ls -l /root/d1/llama.cpp/build/bin/llama-server'
echo "== models"; run 'cd /root/d1; sha256sum *.gguf; for b in /usr/share/ollama/.ollama/models/blobs/sha256-*; do [ $(stat -c %s $b) -gt 100000000 ] && sha256sum $b; done'
echo "== prompts and client, board against repository"
for f in p1.txt L512.txt L2048.txt llama32/p1.nobos.txt llama32/L512.nobos.txt llama32/L2048.nobos.txt; do
  a=$(sha256sum < "$REPO/scripts/bench/prompts/$f"); b=$(run "sha256sum < /root/d1/prompts/$f"); [ "$a" = "$b" ] && echo "same $f" || echo "DIFFERS $f"; done
a=$(sha256sum < "$REPO/scripts/bench/llm_http_bench.py"); b=$(run 'sha256sum < /root/d1/llm_http_bench.py'); [ "$a" = "$b" ] && echo same client || echo DIFFERS client
echo "== one request each"; run 'nvpmodel -m 2 < /dev/null; sleep 3; jetson_clocks; sleep 2; nvpmodel -q; mkdir -p /tmp/d1p'
python3 -B - "$D" "$IP" <<'P'
import os, sys, tempfile
sys.path.insert(0, sys.argv[1])
import run_final
c = run_final.load(tempfile.mkdtemp(), ('llama', 'ollama'))
pr, ip = c['pr'], sys.argv[2]
for m, x in c['MODELS'].items():
    for rt in ('llama', 'ollama'):
        fix = lambda s: s.replace(pr.MODEL, '/root/d1/' + x['gguf']).replace('qwen2.5-1.5b-d1', x['ollama'])
        print('start', m, rt, pr.ssh(ip, fix(pr.START[rt])))
        print(pr.ssh(ip, f'rm -f /tmp/d1p/t; MODEL={x["ollama"]} python3 -I /root/d1/llm_http_bench.py {rt} {pr.URL[rt]} /tmp/d1p/t 2 256 /root/d1/prompts/{c["prompt"](m, "p1", True)}'))
        print(pr.ssh(ip, 'grep -iE "offloaded|flash_attn|n_batch|n_ubatch" /tmp/d1p/server.log | head -5' if rt == 'llama' else 'true', check=False))
        pr.ssh(ip, 'pkill -x llama-server; sleep 2' if rt == 'llama' else fix(pr.STOP[rt]) + '; systemctl stop ollama', check=False)
print(pr.ssh(ip, pr.JSTATE))
P
echo "== back to 25W"; run 'jetson_clocks --restore; nvpmodel -m 1 < /dev/null; sleep 2; nvpmodel -q'
