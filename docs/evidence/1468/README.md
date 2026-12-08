# #1468 evidence: RMSNorm epsilon read from the GGUF

Board: jetson-nano-2 (Orin Nano Super, UEFI-direct), 2026-12-08. Models from
the board's ESP (`/boot/models/`): `qwen2.5-1.5b-instruct-q4_k_m.gguf`
(`qwen2.attention.layer_norm_rms_epsilon` = 1e-6) and
`llama-3.2-1b-instruct-q4_k_m.gguf` (`llama.attention.layer_norm_rms_epsilon`
= 1e-5).

## Images

| Image | Commit | Build | `slmos.bin` sha256 | How booted |
|---|---|---|---|---|
| A (before) | main `3f0801d6` | `make kernel PLATFORM=JETSON_ORIN_NANO NET_SSHD=ON AI_WEIGHTS=real EVICTION_MODELS=ON` | `1adadef6aedee9b8...` | once, `jetson-uefi-deploy.sh --session` |
| B (fix) | `f862ed41` | same flags | `84059dd28762a767...` | deployed as the default (backup kept), boot 1 = deploy reboot, boot 2 = labctl power cycle; then `--restore` |
| C (fix, test kernel) | `f862ed41` | `make kernel-test PLATFORM=JETSON_ORIN_NANO TEST_FILTER=test_slm_launch_fixture_reference_output,test_slm_launch_llama_fixture_reference_output` | `20fcda27f99e85d2...` | once, `--session` |

Before and after: `check-before.txt` and `check-after.txt` (the ESP's
`SLMOS.efi` is `e639471193f089e7` and BootOrder is `0009,0001,...` in both).

## Files

- `cmds.txt`: the commands each A/B boot ran, through
  `scripts/bench/slmos_shell.py` (TCP shell, port 2323). Qwen p1
  (`scripts/bench/prompts/p1.txt`) 3 times, `slm outcheck` on both models,
  Llama p1 (`scripts/bench/prompts/llama32/p1.txt`) twice; all greedy, 256
  tokens, `--gpu on` (the GPU program).
- `A-boot1.txt`, `B-boot1.txt`, `B-boot2.txt`: the logs.
- `B-boot{1,2}-serial-outcheck.txt`: `slm outcheck 1` (Llama) again over the
  serial console, which also prints the token lists, margins and first-step
  logit difference that the TCP log summarises.
- `C-boot1-fixture-serial.txt`: the filtered test kernel's fixture run.
- `cmp.py`: hashes each prompt's generated text (stat lines removed) across logs.

## Results

**Load line** (B, both boots):

```
[slm] rms_norm_eps=1.00e-06 (from qwen2.attention.layer_norm_rms_epsilon)
[slm] rms_norm_eps=1.00e-05 (from llama.attention.layer_norm_rms_epsilon)
rms_norm_eps : 1.00e-05 (file)          (slm info 1)
```

A prints neither (the line is new).

**Llama `slm outcheck`, B:** `PASS (identical), 12 prompt tokens, 16 steps`
on boot 1 and boot 2, by TCP and again by serial (4 of 4 runs). GPU and CPU
tokens `[20437 13 578 6864 315 15704 374 22463 13 578 6864 315 6457 374 27286 13]`
(" Berlin. The capital of Italy is Rome. The capital of Japan is Tokyo."),
first-step logits max|d| 0.3398, cos 0.999545, smallest CPU top-2 margin
162 milli (the 13th step). Qwen `slm outcheck` also PASS (identical) on both boots.

**Qwen output, A against B:** `cmp.py A-boot1.txt B-boot1.txt B-boot2.txt`

```
qwen p1 blocks: distinct hashes 1 ['fb4a685538963fe6']
llama p1 blocks: distinct hashes 1 ['3b0f82c692767502']
```

All 9 Qwen p1 runs (3 per boot) produce byte-identical text, before and
after the fix. Decode 53.70-53.71 tok/s on A and 53.73-53.77 on B, TTFT 76-77 ms.

The Llama p1 256-token text is also identical before and after: going from
1e-6 to 1e-5 does not change a greedy pick for this prompt (the real
model's activations are far above 1e-5 in mean square, so the epsilon barely
moves the norms). The fixture below is built so that it does.

**Fixture on the real GPU (C):**

```
[fixture-check-llama] rc=0 failures=0x0 program_rc=0 program_max_abs=31560 micro cpu_min_gap=1271 milli per-op rmsnorm gpu=30/30 gqa gpu=10/10
[FILTER] [PASS] test_slm_launch_fixture_reference_output: runs=1 passed=1 ...
[FILTER] [PASS] test_slm_launch_llama_fixture_reference_output: runs=1 passed=1 ...
```

The GPU program's first-step logits are within 0.032 of the naive reference
(tolerance 0.1), and the CPU path's tokens match the pinned
`[113 75 181 120 27 167 119 238]`. On the host, the same fixture with both
paths forced back to 1e-6 fails with program vs naive 3.25 and naive vs CPU
3.54 (`llama_fixture_catches_hard_coded_eps`).
