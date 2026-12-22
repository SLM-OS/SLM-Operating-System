# One-row Q6_K kernel on SLM-OS: raw logs (#1488)

Three cold power-on boots of PR #1710's image on jetson-nano-2, 2026-12-22,
18:37 to 19:12 UTC: git `e18750a6`, sha256
`14ee77c6992b81adfb73edd91d45d7087d60494d4c46d2060b54e4966002fc62`, built with
`NET_SSHD=ON AI_WEIGHTS=real EVICTION_MODELS=ON`. EMC 3199 MHz and GPC 1020 MHz
on every boot. The tables made from these files are in
`docs/design/slm-gpu-program.md`, "One-row Q6_K for large N".

| File | Content |
|---|---|
| `boot-a/boot-A.txt` | console log of the boot for checks and profile |
| `boot-a/bootA-qwen.txt`, `bootA-llama.txt` | the shell session: opcheck, outcheck, profiled prompt |
| `boot-a/serial-qwen.txt`, `serial-llama.txt` | the console during it: the `[opcheck]`, outcheck and profile lines |
| `boot-a/state-A-start.txt` | kernel sha, clocks, temperatures at the start |
| `decode/boot-1.txt`, `boot-2.txt` | console logs of the two speed boots |
| `decode/slmos-runs.jsonl` | every timed request; run 1 of each series is dropped |
| `decode/slmos-1.txt`, `slmos-2.txt` | the shell sessions, with every generated text |
| `decode/state-slmos-*.txt`, `cycle-*.log` | clocks, statistics, outcheck; progress lines |
| `decode/windows.jsonl` | times and requests of the energy windows; no power samples are kept here and no energy figure is claimed |

The runs follow `METHOD.md` of the five-boot baseline (`50548717`), both on
branch `perf/1541-warm-reset`, with two boots instead of five.

## `merged/`: confirmation with #1712 merged in

Two more cold power-on boots the same evening, one for checks and one for speed,
neither repeated: git `da0d6d3d`, sha256
`bdd50aaecc137e9e9ffb813cd03e3177fca64741274193ae42250a08f5210b9b`, same flags
and clocks. It is a confirmation, not a published figure.

| File | Content |
|---|---|
| `merged/boot-a/` | as `boot-a/` above, without a profiled prompt |
| `merged/decode/` | as `decode/` above, one boot |
| `merged/confirm.py`, `merged/confirm.txt` | the pass bars, set before the run, and the result: all 20 checks pass |

From the directory of this file, this prints the result again:

```bash
python3 merged/confirm.py merged/decode decode/slmos-1.txt merged/boot-a/serial-*.txt
```

After its checks, the checks boot was also used for a control run for another
PR; that output is not part of this check and is left out.

## `BAD` in the opcheck lines

`slm gpu opcheck` reports 0 failed on both models, yet five lines of the form
`mm_* vs q8k rows=1 BAD` appear in the serial logs (Qwen `mm_q`, `mm_o`; Llama
`mm_q`, `mm_k`, `mm_gate`). They are information, not failures:

- Each matmul is checked against an exact dot product, and that verdict counts.
  Every such line reads `ok`.
- A one-row Q4_K matmul is then also compared with the CPU path's dot product,
  which first quantizes the activations to Q8_K. The GPU does not do that, so
  small differences are expected. `OpCheck::matmul` in
  `runtime/src/slm/gpu_program.rs` calls `run_one` with `count = false` for it,
  so its verdict is printed and not counted.
- That second comparison exists for one-row Q4_K only. PR #1710 changes the
  one-row Q6_K kernel. Its own lines, `mm_down rows=1` and `lm_head rows=1`,
  are `ok` with 0 values over the limit on both models.

## Scrubbing

The board's MAC address is replaced with `MAC` in the five boot logs, two lines
each. No file held a hostname. Nothing else was changed.
