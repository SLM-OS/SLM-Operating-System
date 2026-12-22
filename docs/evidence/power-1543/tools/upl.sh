S=/tmp/claude-1000/s/690114370516/scratchpad; uptime
timeout 60 python3 $S/xput.py 192.168.4.100 2097152 10
timeout 60 python3 $S/xput.py 192.168.4.100 131072 10
for i in 1 2 3; do python3 scripts/tools/slm-xload.py 192.168.4.100 q$i ~/models/SmolLM2-135M-Instruct.Q4_K_M.gguf 2>&1 | grep streamed; done
