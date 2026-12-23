# Clock governor on the Jetson (#39, PR 1): raw captures

jetson-nano-1, 2026-12-22, UEFI-direct, images built with `NET_SSHD=ON
AI_WEIGHTS=real EVICTION_MODELS=ON`, every boot a cold power-on (at least 45 s
off). Qwen2.5-1.5B Q4_K_M on the GPU program.

| Directory | Image | Contents |
|---|---|---|
| `cold-series/` | `4c8620d2` | Ten cold boots. `boot-N-console.txt`: the serial console up to `slmos>`. `boot-N-checks.txt`: the image's sha, tasks, `clocks` in both modes, five `bench context 1 1000` after `clocks fixed`, two 128-token prompts, `clocks` 4.5 s after the last |
| `before-main/` | `c62cbab3` (main) | Two cold boots: five `bench context 1 1000` each, model load and launch, two 256-token prompts |
| `first-boot/` | `767f8984` | One cold boot: `bench context` in both modes and with cold caches, model load, the memory clock's fall after a prompt, every exit path, camera capture at both memory clocks |
| `tools/` | | The scripts that made the captures, run from the repository root |

`tools/` needs `docs/evidence/d1-power/tools/power_run.py`.

## Results

- Cold series: 10 of 10 boots reached `slmos>` with no `[ERROR]` line, one
  governor task, 0 failed raises and 0 failed restores. The four `[WARN]` lines
  per boot are printed by main too. In boot 5 the first telnet attempt came
  before the network was up and failed; the checks ran on the same boot some
  20 s later.
- `bench context 1 1000`: main 161.9 ns (160-163, 2 boots, 10 runs), governor
  in fixed mode 161.5 ns (159-165, 10 boots, 50 runs).
- Decode 53.59-53.63 tok/s in the series. Time to first token 78 ms for the
  first prompt after a boot, 73 ms for the second.
- Camera: 20 of 20 captures at 204 MHz and at 3199 MHz, SOF to EOF 23.279 to
  23.280 ms. The Lua error at the end of the capture is the script's gain
  section, which needs `lua-admin`.
