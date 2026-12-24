# usage: check.sh <outdir>; after boot.sh, Llama in handle 0; serial capture beside it
SH="python3 scripts/bench/slmos_shell.py 192.168.4.5"; O=$1
$SH $O/llama-checks.txt 400 "slm outcheck 0" "slm gpu opcheck 0" "slm unload 0"
$SH $O/qwen-checks.txt 400 "slm load /boot/models/qwen2.5-1.5b-instruct-q4_k_m.gguf" "slm outcheck 0" "slm gpu opcheck 0" "clocks" "kernel status"
echo CHECKS DONE
