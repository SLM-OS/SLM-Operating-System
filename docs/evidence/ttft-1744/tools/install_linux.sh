#!/bin/bash
# Installs what #1488 measured against on the Jetson's SD Linux (#1744):
# llama.cpp 1579b025 (CUDA 12.6, sm_87) in /root/d1 and Ollama 0.40.21 with its
# JetPack 6 build, not enabled at boot. Same commands as on 2026-12-22.
# Run ON THE BOARD as root, after copying to /root/d1: the Llama GGUF, prompts/,
# llm_http_bench.py, cupti_kernels.c. The Qwen GGUF is linked from /root.
#
# usage: install_linux.sh start     clone, build and download in the background
#        install_linux.sh finish    check hashes, unpack, service, models, CUPTI library
# undo: systemctl stop ollama; rm -rf /root/d1 /root/.ollama /usr/local/bin/ollama
#       /usr/local/lib/ollama /etc/systemd/system/ollama.service; userdel ollama;
#       rm -rf /usr/share/ollama; systemctl daemon-reload
set -eu
cd /root/d1
case "$1" in
start)
  ln -f /root/qwen2.5-1.5b-instruct-q4_k_m.gguf .
  [ -d llama.cpp ] || git clone -q https://github.com/ggml-org/llama.cpp
  git -C llama.cpp checkout -q 1579b025
  git -C llama.cpp log -1 --format='%H %cd'
  cat > build.sh <<'E'
export PATH=/usr/local/cuda/bin:$PATH
cd /root/d1/llama.cpp
cmake -B build -DCMAKE_BUILD_TYPE=Release -DGGML_CUDA=ON -DCMAKE_CUDA_ARCHITECTURES=87 -DLLAMA_CURL=OFF -DLLAMA_BUILD_TESTS=OFF > /root/d1/cfg.log 2>&1 && cmake --build build -j5 --target llama-server llama-bench llama-completion llama-eval-callback > /root/d1/build.log 2>&1
echo "rc=$?" > /root/d1/build.status
E
  rm -f build.status
  nohup bash build.sh > /dev/null 2>&1 < /dev/null &
  mkdir -p ollama-dl; cd ollama-dl; rm -f status
  nohup sh -c 'for f in ollama-linux-arm64.tar.zst ollama-linux-arm64-jetpack6.tar.zst; do curl -sSLO https://github.com/ollama/ollama/releases/download/v0.40.21/$f; done; sha256sum *.zst > sums; echo done > status' > dl.log 2>&1 < /dev/null &
  echo started ;;
finish)
  [ "$(cat build.status)" = rc=0 ]
  sha256sum *.gguf | tee gguf.sums
  grep -q '^6a1a2eb6.*qwen' gguf.sums && grep -q '^6f85a640.*llama' gguf.sums
  [ "$(cut -c1-16 ollama-dl/sums | tr '\n' ' ')" = "321d71ea2a9ca295 3c1ea88ea926ff29 " ]
  for f in ollama-linux-arm64.tar.zst ollama-linux-arm64-jetpack6.tar.zst; do zstd -dc ollama-dl/$f | tar -x -C /usr/local; done
  id ollama > /dev/null 2>&1 || useradd -r -s /bin/false -U -m -d /usr/share/ollama ollama
  usermod -a -G render ollama; usermod -a -G video ollama
  cat > /etc/systemd/system/ollama.service <<'E'
[Unit]
Description=Ollama Service
After=network-online.target

[Service]
ExecStart=/usr/local/bin/ollama serve
User=ollama
Group=ollama
Restart=always
RestartSec=3
Environment="PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin"

[Install]
WantedBy=default.target
E
  systemctl daemon-reload; systemctl start ollama; sleep 4
  chmod 755 /root/d1
  printf 'FROM /root/d1/qwen2.5-1.5b-instruct-q4_k_m.gguf\nTEMPLATE {{ .Prompt }}\n' > mf.qwen
  printf 'FROM /root/d1/llama-3.2-1b-instruct-q4_k_m.gguf\nTEMPLATE {{ .Prompt }}\n' > mf.llama
  ollama create qwen2.5-1.5b-d1 -f mf.qwen 2>&1 | tail -1
  ollama create llama32-1b-d1 -f mf.llama 2>&1 | tail -1
  ollama list; ollama --version
  systemctl is-enabled ollama || true
  systemctl stop ollama
  C=/usr/local/cuda
  gcc -O2 -shared -fPIC -o cupti_kernels.so cupti_kernels.c -I$C/include -I$C/extras/CUPTI/include -L$C/extras/CUPTI/lib64 -lcupti -ldl
  ls -la . llama.cpp/build/bin/llama-server ;;
*) sed -n 2,17p "$0"; exit 2 ;;
esac
