# Prompt steps without logits, SwiGLU and add in 64 CTAs, on the board (#1166)

SLM-OS on jetson-nano-2, cold power-on boots, 2026-12-22 (UTC), GPU 1020 MHz,
memory 3199 MHz. The tables are in `docs/design/slm-gpu-program.md` ("Prompt
steps without logits").

| Directory | Image | Boots |
|---|---|---|
| `pr1712/` | `b56d26c9` | A: goldens. B: the kernel, output, hang and profile checks. C1 and C2: speed |
| `main/` | `50548717`, golden image | two boots: goldens, and prompts of 65 and 200 tokens |
| `ew-w8/` | none, SD Linux (JetPack) | `run-ew-w8-check.sh`: `slm_add_w8` and `slm_swiglu_w8`, loaded from the SASS that `MANIFEST.json` describes. 0 of 38 checks failed, no element left unwritten, every output bit for bit that of the old kernel; all three mutants caught in both kernels |

The times in `ew-w8/check.log` are not comparable with the others: nothing
fixed the clocks, and `env.log` reads GPU 306 MHz and memory 2133 MHz before
the run.

The five boots of `50548717` that the speed figures are compared with are not
in this directory. They are the #1488 baseline.

| File | Content |
|---|---|
| `boot-*.txt` | console from power-on to the prompt |
| `opcheck-*.txt`, `outcheck-*.txt`, `golden*.txt` | each kernel, 16 greedy tokens and the goldens against the CPU or llama.cpp |
| `hang.txt` | an injected hang and the replay after it |
| `tails-*.txt`, `main/control-tails.txt` | prompts of 65 and 200 tokens, GPU and CPU on the branch, GPU on main |
| `profile-*.txt` | one-step and 512-token prompts with `slm gpu opts ... profile`; the figures are in `serial/` |
| `slmos-1.txt`, `slmos-2.txt`, `slmos-runs.jsonl`, `windows.jsonl`, `cycle-*.log`, `state-*.txt` | boots C1 and C2: every timed run, the energy windows and the board state |
| `serial/` | the console during the checks: GPU step times and golden steps |
| `host-margins/` | top-2 margins of the CPU path for Llama at 65 tokens, computed on the host |

`golden-run1.txt` is a first run whose console capture missed the start.
`golden.txt` repeats it, with the same verdicts.

**One missed bar.** `serial/profile-llama.txt`, 512 tokens: 121.834 ms for the
last full step minus 109.648 ms for the step without logits before it is
12.19 ms. The bar was 4.0 to 5.5 ms. The two steps are 64 positions apart, and
Llama's attention takes 8.4 to 9.5 us per position and layer. That accounts
for 8.6 to 9.8 ms and leaves 1 to 2 ms unexplained; the design document works
this out. A comparison at equal positions was prepared (check 7b) but not run.

MAC addresses are replaced with `MAC` and the host name with `HOST`. Nothing
else was edited.
