# Log of the #1744 profile (deviations from METHOD.md, and what happened)

Times are UTC.

- 2026-12-23 12:3x: before-check of jetson-nano-2 (`boards/nano2-check-before.txt`)
  equals the last fingerprint of #1488. The board was found off; its power mode
  on SD Linux was 25W.
- 12:38-12:41: MAXN_SUPER and `jetson_clocks` set on SD Linux for the builds and
  the llama.cpp runs. llama.cpp and Ollama installed with
  `tools/install_linux.sh`. They stay for the final benchmark.
