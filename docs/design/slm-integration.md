# Generative Language Models on SLM-OS

How SLM-OS runs GGUF language models: the runtime stack, where memory comes
from, the shell surface, the three forward paths, numerics against llama.cpp,
and telemetry. Status per platform is in
[`../fact-sheets/slm-integration.md`](../fact-sheets/slm-integration.md);
measured figures are in [`../results.md`](../results.md) (from D1, the
2026-12-06/07 benchmark campaign); the GPU program has
its own design page, [`slm-gpu-program.md`](slm-gpu-program.md).

This page replaces the May 2026 design spec, whose GPU paths, tier budgets and
targets were superseded by what was built (ADRs 0001, 0003, 0004, 0005). That
spec is archived as
[`../archive/plans/slm-integration-original-design.md`](../archive/plans/slm-integration-original-design.md);
the phased delivery plan (milestones M1-M8, cited as §M2 etc. in code
comments) is [`../archive/plans/slm-integration-plan.md`](../archive/plans/slm-integration-plan.md).

---

## Target SLM

**Qwen2.5-1.5B-Instruct, Q4_K_M GGUF** (Apache-2.0) is the model the GPU
program is built and measured for: 28 layers, hidden 1536, GQA with 12 query
and 2 KV heads, head dim 128, SwiGLU (intermediate 8960), RMSNorm, RoPE
(theta 1,000,000), untied output head, vocabulary 151,936, 1065 MB of weights
(one GGUF file, sha256 in the D1 manifests; `slm load` prints the block count,
hidden size, heads, head dim, vocabulary, context and size).

It was chosen because it fits the Jetson's 8 GB with room for KV cache and a
second model, its architecture is the plain LLaMA family (every operator has
to be written by hand), and first-party GGUFs exist.

Other models run on the CPU path; their GPU status
([results](../results.md#other-models-the-cpu-path-and-the-pi-5)):

| Model | CPU path | GPU program |
|---|---|---|
| Qwen2.5-1.5B-Instruct Q4_K_M | ✅ | ✅ |
| Llama-3.2-1B-Instruct Q4_K_M | ✅ correct output (D1) | ✅ since [#1431](https://github.com/SLM-OS/SLM-Operating-System/issues/1431) (interleaved RoPE, `rope_freqs`); `slm outcheck` passes |
| SmolLM2-135M-Instruct Q4_K_M | ✅ | none: hidden size 576 is not a multiple of 256, so the plan builder refuses it and `--gpu auto` runs the CPU |

Llama-3.2-1B differs from Qwen2.5 in head dim (64), head counts (32 query /
8 KV), tied embeddings (the LM head reuses `token_embd`), Llama 3 RoPE
frequency scaling and no attention biases. The GPU program's fault was the
RoPE pairing alone (`llama` pairs `(2i, 2i+1)`, qwen2 `(i, i+hd/2)`), #1431;
`docs/design/slm-gpu-program.md`, "RoPE pairing and frequency factors". Both
paths apply `rope_freqs` since then. Both read the RMSNorm epsilon from the
GGUF's `<arch>.attention.layer_norm_rms_epsilon` since
[#1468](https://github.com/SLM-OS/SLM-Operating-System/issues/1468) (Llama-3.2
1e-5, Qwen2.5 1e-6; 1e-6 if the key is missing). `slm load`, `slm xload`
and the boot-time model load print the value used
(`[slm] rms_norm_eps=1.00e-05 (from llama.attention.layer_norm_rms_epsilon)`),
and `slm info` shows it; internal loads (`slm gpu golden`, the test fixtures)
print nothing.

---

## Capability Matrix

The per-platform matrix is the fact sheet,
[`../fact-sheets/slm-integration.md`](../fact-sheets/slm-integration.md).
In short: the CPU path runs on every ARM64 platform (QEMU, Pi 5, Jetson) and,
less tuned, on x86-64; the GPU program runs on the Jetson only.

---

## Inference Runtime Stack

All `#![no_std]` Rust in `runtime/src/`, linked into the kernel image, called
from the C shell through `rust_slm_*` FFI (`kernel/include/slm_ffi.h`).

| Layer | Where | Notes |
|---|---|---|
| GGUF v3 parser | `runtime/src/slm/gguf.rs` | Header, metadata, tensor descriptors; weights are used in place (no decode pass; quantised blocks stay packed). |
| Tokenizer (BBPE) | `runtime/src/slm/tokenizer.rs` | Vocabulary and merges from the GGUF metadata; GPT-2 byte-to-unicode mapping, byte fallback. The pre-tokenizer comes from `tokenizer.ggml.pre`: Llama 3 (`llama-bpe` and llama.cpp's aliases, with its `ignore_merges`), Qwen2 (`qwen2` and aliases) or SmolLM2 (`smollm`); any other name, or none, is refused at load with the name printed, never guessed (#1486). Checked against llama.cpp's ids and chunks on a 516-string corpus (`docs/testing.md`). The merges (`runtime/src/slm/bpe.rs`) work on token ids: flat arrays hold the rules by left piece, and chunks over 48 bytes use a heap, so a long word without a break costs n log n (#1744). |
| Chat template | `runtime/src/slm/chat_template.rs` | Qwen ChatML; `slm prompt --raw` bypasses it and parses special-token names. |
| CPU transformer ops | `runtime/src/inference/ops_transformer.rs` | RMSNorm, RoPE, GQA, SwiGLU, and the matmul dispatch by weight type. |
| Quantised kernels | `runtime/src/inference/quant.rs`, `quant_dot.rs` | Q4_K, Q5_0, Q6_K, Q8_0 dequantisation (GGML's block layouts, MIT) and row dot products, NEON on ARM64 ("CPU path" below). |
| FP16 kernels | `runtime/src/inference/fp16.rs` | Bulk FP16/FP32 conversion and the two attention loops over the KV cache, NEON on ARM64. |
| KV cache | `runtime/src/slm/kv_cache.rs` | CPU path: FP16 K and V per layer on the Rust heap. The GPU program keeps its own KV cache in its arena. |
| Sampler | `runtime/src/slm/sampler.rs` | Greedy, temperature, top-k, top-p; seeded. No heap allocation after the first token; one exp per live candidate (#522). |
| Session | `runtime/src/slm/session.rs` | Its model (`ModelRef`: slot and load number), KV cache, sampler, telemetry, and the forward path (`choose_path`). |
| Decode loop | `runtime/src/slm/decoder.rs` | Prefill then autoregressive decode, token callback to the shell; checks the stop flag before each step. |
| GPU program | `runtime/src/slm/gpu_program.rs`, `kernel/gpu/slm_prog.c` | Whole forward pass as one GPU program ([`slm-gpu-program.md`](slm-gpu-program.md)). |
| Per-op hybrid path | `runtime/src/slm/forward.rs` (`*_hybrid`), `runtime/src/inference/gpu_slm.rs` | Single operators on the operator library, CPU otherwise; `slm::backend_stats` counts each outcome (#1349). |

**Why not llama.cpp itself.** llama.cpp needs libc, malloc, threads and
POSIX I/O, none of which the kernel provides, and would have been a second
inference stack beside the model registry, pools and dispatch that already
existed. SLM-OS takes the GGUF format, the quantised block layouts and the
ChatML prompt format from llama.cpp/GGML and writes everything else.

### Numeric fidelity against llama.cpp

**Decision: the forward path keeps FP16 activations** ([ADR 0004](../adr/0004-fp16-activations.md)).
FP32 activations did not bring greedy output closer to llama.cpp, so they
would add memory and code for no gain. Token-exact output against llama.cpp is
not a usable requirement, because llama.cpp does not meet it against itself.

Engineering measurement (x86-64 host, CPU path, `bench/475/prompts` of 68, 68
and 66 tokens, up to 256 greedy tokens, against llama.cpp `ca89968a` at one
thread; no date recorded, before 2026-11-08). The table gives the generated
token at which each run first differs from the reference:

| Run | Reference | p1 | p2 | p3 | Wrong tokens, teacher-forced | Median RMS logit error |
|---|---|---|---|---|---|---|
| Interleaved RoPE (before #1156), first 64 tokens | AVX2 | 0 | 0 | 1 | 137 of 197 | 4.33 |
| FP16 activations (shipped) | AVX2 | 90 | 25 | 6 | 24 of 768 | 0.175 |
| FP32 activations, Q6_K through Q8_K, double RMS sum | AVX2 | 15 | 80 | 19 | 23 of 768 | 0.184 |
| FP16 activations, first 64 tokens | scalar | 15 | 25 | 20 | 5 of 197 | 0.179 |
| FP32 as above, first 64 tokens | scalar | none | 45 | 6 | 6 of 197 | 0.185 |
| llama.cpp scalar build, free run | AVX2 | 15 | 45 | 6 | not comparable | per-step max median 0.85 to 0.93 |

The scalar build is the same llama.cpp commit with SIMD, repack and sgemm off.
Its logit error against the AVX2 build is the same size as SLM-OS's error.
Every token that differs from the AVX2 reference is a near tie: the
reference's top-1 lead there is at most 0.38 logits.

**Cause.** Up to `ffn_out-0` the FP32 path agrees with llama.cpp to 1 or 2 F32
ULP. Hidden values then reach about 2500, where F32 itself is coarse, and each
matmul quantizes its activation to Q8_K with a step of `max / 127` per
256-element block, so a rounding difference that crosses a bin boundary becomes
a whole step. Injecting +/-1 F32 ULP of noise into the hidden state after each
residual sum, with nothing else changed, gives RMS logit error of 0.12 to 0.32
and maxima up to 1.48 against the same pass without noise, and flipped the
argmax by step 10 of the 12 run (`golden_real_model_one_ulp_sensitivity`). A
single element moved by 1 ULP does nothing at all on those 12 steps: Q8_K
absorbs it unless a bin flips. So this is summation-order and rounding noise,
not a modelling difference, and an exact match would need every ggml operation
order reproduced bit for bit, per ggml SIMD path.

**What this means for tests.** The golden suites compare logits within
`LOGIT_TOLERANCE`, on a model whose greedy margins clear that noise. Bench runs
against llama.cpp compare quality and speed, not token identity past the first
near tie: D1's agreement table reports the token and margin of the first
divergence ([results](../results.md#output-agreement-with-llamacpp)).
`runtime/src/slm/numerics_probe.rs` holds the switchable-rounding forward pass
for repeating this; a test pins it to the production path bit for bit.

---

## Memory Plan

Pool and heap sizes per platform come from `kernel/include/config.h`
(`MODEL_MEM_WEIGHT_MB`, `MODEL_MEM_WORKSPACE_MB`, `RUST_HEAP_MB`):

| Region | QEMU, x86-64 | Pi 5 | Jetson | Holds |
|---|---|---|---|---|
| Weight pool (2 MB blocks) | 256 MB | 512 MB | 1024 MB | weights of models loaded from VFS or `slm xload` |
| Workspace pool (2 MB blocks) | 128 MB | 256 MB | 256 MB | per-layer scratch (ONNX engine; SLM scratch is on the heap) |
| Rust heap | 4 MB | 256 MB | 1024 MB | CPU-path KV cache, `ForwardScratch` (for a prompt on the CPU path, or once a GPU step failed), tokenizer: 9.2 MB for Qwen2.5, 9.5 MB for Llama 3.2, of which lookup tables 3.9 and 5.0 MB (requested bytes, counted on the host; 26.6 and 35.9 MB before #1744) |
| Boot-model pages (Jetson) | — | — | size of the GGUFs on the ESP | models the EFI stub read at boot, borrowed by `slm load /boot/models/<name>.gguf` and never freed (ADR 0002) |
| GPU program arena (Jetson) | — | — | per session; 132 MB for Qwen2.5-1.5B at `--ctx 4096` | activations, KV cache, QMDs, cbufs, pushbuffers ([`slm-gpu-program.md`](slm-gpu-program.md)) |

- **Weights are used in place.** No decode pass at load: Q4_K and Q6_K blocks
  stay packed and are dequantised inside the matmul (CPU) or the kernel (GPU).
  The GPU program maps the same bytes into the GPU's address space on 64 KB
  pages without a copy.
- **Model size limits.** A weight pool holds at most 512 blocks of 2 MB, 1 GB
  (`MAX_BLOCKS_PER_POOL`, `runtime/src/mm/model_mem.rs`; the PMM's largest
  buddy block is 2 GB); a multi-block allocator is #550. On the Jetson the
  boot-model path sidesteps the pool. On the Pi 5, Qwen2.5-1.5B's 1065 MB does
  not fit the 512 MB pool, the Pi has no firmware model delivery, and network
  upload stalls ([#1425](https://github.com/SLM-OS/SLM-Operating-System/issues/1425)).
- **Measured peak** for Qwen2.5-1.5B on the GPU program at a 4096-token
  context: 1184 MB (weights, KV cache and GPU arena; one reading per boot,
  so below `results.md`'s rule for a quotable median and an observation
  only; [results](../results.md#language-model-inference-against-linux-jetson)).
- The Jetson's OP-TEE carveout (`0xBE000000`-`0xC2000000`) is skipped by the
  PMM (`docs/fact-sheets/memory.md`).

---

## CLI Surface (Shell)

The `slm` command (entry in the static table, `kernel/src/shell.c`; verbs in
`cmd_slm`, `kernel/src/slm_shell.c`). Verbs that change global state take the
shell mutation lock; `stop`, `list`, `info`, `status`, `stats`, `gpu`,
`threads`, `runner` and `ask` do not, so they answer while another shell's
prompt runs.
`slm help` prints the usage.

| Command | Behaviour |
|---|---|
| `slm load <vfs-path>` | Parse a GGUF and register it. On the Jetson, `/boot/models/<name>.gguf` borrows the pages the EFI stub filled at boot (zero copy). Prints the handle, architecture, block count, hidden size, heads, vocabulary, context and source size. |
| `slm xload <name> <total>` | Stream a GGUF over the telnet shell into memory, without a LittleFS round trip. |
| `slm list`, `slm info <handle>` | Loaded models; one model's metadata. |
| `slm unload <handle>` | Release a model. Refused while a prompt runs on it or while a GPU program maps its weights (including a closed session whose close still waits for the program lock, #1159). Tensors it staged in the GPU weights pool are given back (#1556). An idle session without a GPU program does not keep the model: its next prompt is refused, also when another model is in the slot by then (#1159). |
| `slm launch <handle> [--ctx N] [--sampler greedy\|temp\|topk\|topp\|topkp] [--temp T] [--topk K] [--topp P] [--seed S] [--gpu auto\|cpu\|on] [--threads K]` | Open a session; prints the session id and the backend it really got. Defaults: `--ctx 2048`, top-k + top-p sampling at T 0.7, k 40, p 0.9, seed 1, `--gpu auto`. `--threads` (1 to 64) is the number of CPUs a step on the CPU path may use; default 3 on the Pi 5 (with a 27 W supply; with 15 W use 2, [why](../pi5-baremetal-status.md#threads-and-power-supply)), 4 on QEMU ARM64, 1 on the Jetson and x86-64 (`SLM_DEFAULT_THREADS`). |
| `slm prompt <session> [--raw] [--max N] "<text>"` | Render the chat template (unless `--raw`), prefill, decode to end-of-sequence or `--max` (default 256), streaming tokens. `\n`, `\t`, `\\` are unescaped. Ctrl-C stops it. One prompt at a time. |
| `slm stream <session> [--raw] [--max N]` | Read the prompt from the UART line, then prompt. |
| `slm stop <session>` | Stop a running prompt from another shell (an atomic flag, no lock). The conversation continues. |
| `slm reset <session>`, `slm close <session>` | Clear the KV cache; release the session. Refused while a prompt runs. |
| `slm status` | Loaded models and open sessions. |
| `slm stats <session> [--verbose] [--gpu] [--power] [--profile [on\|off]] [--follow [ms]]` | Session telemetry (see "Telemetry"), live during a prompt. |
| `slm gpu` | GPU dispatch state and per-op tiers. |
| `slm gpu ops [reset]` | Per-op hybrid path: how often each op ran on the GPU, on the CPU by design, or on the CPU after a GPU error (#1349). |
| `slm gpu opcheck <handle>` | Each GPU-program kernel at several row counts on the real model's tensors against an exact reference. |
| `slm gpu profile <session> ...`, `slm gpu opts ...`, `slm gpu smoke`, `slm gpu inject hang\|fault` | Profiling, barrier options for the next launch, a synthetic program, fault injection for the recovery path ([`slm-gpu-program.md`](slm-gpu-program.md)). |
| `slm threads [reset \| wait spin\|wfe]` | What the CPU workers behind `--threads` did: steps, shared loops, time working and waiting per CPU (#1170). |
| `slm outcheck <handle>` | 16 greedy tokens of a fixed prompt on the GPU program and on the CPU path, same boot. PASS if identical, or if the first divergence is at a CPU top-2 margin under 0.2 (#1345). |
| `slm runner start\|stop\|status`, `slm ask [--timeout S] "<text>"` | The in-kernel slm-runner service on the message bus (see "Component Integration"). |

`slm gpu golden` and `slm golden` exist only in builds with
`SLM_GPU_GOLDEN=ON` / `SLM_REAL_GOLDEN`. There is no `slm bench` verb:
benchmarks are scripted from `slm reset`, `slm prompt` and `slm stats --gpu`
(`scripts/bench/slmos_shell.py`).

### Example session

From a cold boot of jetson-nano-2 on 2026-12-23, `clocks fixed`
(`evidence/ttft-1744/kernels/slmos-4/D/`, `qwen-load.txt` and `qwen-bench.txt`;
prompt and reply shortened with `...`, other lines verbatim):

```
slmos> slm load /boot/models/qwen2.5-1.5b-instruct-q4_k_m.gguf
[slm] loaded handle=0  arch=qwen2  blocks=28 hidden=1536 head=12/2 head_dim=128 vocab=151936 ctx=32768 source=1065 MB
[slm] rms_norm_eps=1.00e-06 (from qwen2.attention.layer_norm_rms_epsilon)
[slm] zero-copy from boot memory, 355 ms
slmos> slm launch 0 --ctx 4096 --sampler greedy --seed 1 --gpu on
[slm] session=0 backend=GPU program(launches=423 barriers=310 batch=256 arena=132MB weights=64KB) threads=1(not used by the GPU program) sampler=greedy ctx=4096 seed=1
slmos> slm prompt 0 --raw --max 256 "<|im_start|>system\nYou are a helpful assistant.<|im_end|>\n<|im_start|>user\nExplain how virtual memory ..."
Virtual memory is a memory management technique that allows an operating system to give every process its own private address space. ...
[slm] ttft=46 ms  decode=62.512 tok/s  total=4125 ms tokens=256 bytes=1376 stop=max
```

These lines are single runs; the medians are in [`../results.md`](../results.md#language-model-inference-against-linux-jetson).

---

## Forward paths

A session runs one of three forward paths, chosen by `Session::choose_path`
(`runtime/src/slm/session.rs`) from `--gpu`:

| `--gpu` | Boot has a GPU-program backend (Jetson cold channel up) | Boot has none (no channel, or not a Jetson) |
|---|---|---|
| `auto` (default) | the **GPU program**; if building it fails (for example SmolLM2's shapes), the **CPU path**, with the reason printed | the **per-op path**, whose ops then run on the CPU |
| `on` | the GPU program, or the launch fails and says why | the launch fails and says why |
| `cpu` | the CPU path | the CPU path |

A session that already holds positions keeps its path (the program starts with
an empty KV cache). The golden tests open the per-op path explicitly, and
`slm outcheck`'s reference opens the CPU path explicitly
(`Session::open_with`, #1362).

**GPU program (Jetson).** The whole forward pass, embedding lookup to LM head,
built once at `slm launch` and submitted for every step: one command stream of
423 kernel launches and 310 barriers for Qwen2.5-1.5B, tensor-core (HMMA)
kernels for every matmul and for GQA at head dim 128. The program, its kernel
selection, its checks and its failure handling (step timeout, in-place channel
recovery, replay) are in [`slm-gpu-program.md`](slm-gpu-program.md); how
SLM-OS brings the GPU up and submits work is in [`../gpu.md`](../gpu.md).
**Its output is checked, not assumed:** run `slm outcheck` for a model before
trusting it. Qwen2.5-1.5B and Llama-3.2-1B pass (Llama since #1431).

**CPU path.** NEON on ARM64. It is the reference the GPU program is checked
against. With the NEON kernels of #1544 and #1633, and the clock at 2.4 GHz
while a prompt runs, it decodes SmolLM2-135M on the Pi 5 at 43.8 tok/s on one
thread, against 33.4 before #1633 on the same board
([evidence](../evidence/neon-rest-1633/README.md)). Compared on the other Pi 5 under an
active cooler, one to four threads reached 45.1, 69.4, 85.4 and 86.4 tok/s, and
llama.cpp 46.3, 71.0, 86.0 and 82.9 at the same clock. SLM-OS is
2.6 to 2.9 %, 2.2 % and 0.8 to 1.4 % slower with one to three threads and 4.1 to 4.2 %
faster with four; by the 3 % rule only the last is a difference shown. The first token takes 1.65 to 3.27 times as long as
llama.cpp's and falls less with more threads
([results](../results.md#smollm2-135m-on-the-pi-5-against-llamacpp),
[#1849](https://github.com/SLM-OS/SLM-Operating-System/issues/1849)).

`--threads K` lets a forward step use up to K CPUs
([#1170](https://github.com/SLM-OS/SLM-Operating-System/issues/1170)). The
matmul rows and the attention heads are split over them; the norms, RoPE, SiLU,
the residual adds and the activation quantizer stay on the calling CPU
(`runtime/src/inference/par.rs`). A row or a head is computed whole by one CPU
with the same kernel, and nothing is summed across CPUs, so the logits have the
same bits for any K. Query heads that share a KV head stay together where that
costs no parallelism: with 4 threads Qwen2.5-1.5B gets 4 chunks of 3 heads,
while SmolLM2-135M's 9 heads in 3 groups get at most 3 times faster. The pool
itself is described in
[`scheduler.md`](../scheduler.md#loops-split-over-the-cpus-1170). For
the speed there are five [Pi 5 boots with one to four
threads](../evidence/cpu-par-1170/pi-5-1-27w/README.md) on a 27 W supply (pi-5-1,
SmolLM2-135M; three, the default, decode 1.97 times as fast as one), five
[boots with two](../evidence/cpu-par-1170/speed-pi-5-2/README.md) on a 15 W
charger, 1.49 times `main` with one, and one [Jetson boot](../evidence/cpu-par-1170/jetson/README.md)
with up to six (Qwen2.5-1.5B, 4.42 times one thread).

| Weights | Activations | Dot product |
|---|---|---|
| Q4_K (width a multiple of 256) | quantised once per matmul to Q8_K, 256 per step | integer, SDOT |
| Q5_0, Q8_0 | quantised once per matmul to Q8_0, 32 per step, as ggml | integer, SDOT |
| Q6_K | FP32 | FP32 over the dequantised weights, within the golden tests' `Q6K_DOT_NOISE` |
| F16, F32, other Q4_K widths | FP32 | scalar fallback, no tensor of the models in use |

Attention multiplies the widened query with the FP16 keys in the KV cache and
sums the FP16 values the same way (`fp16.rs`). Every kernel has a scalar
reference that x86-64 runs, and the NEON version gives the same bits, so the
CPU path's output does not depend on the architecture. Quantising the
activations of a Q5_0 or Q8_0 row is an approximation the earlier FP32 dot did
not make. Its error is at most `sum |w| * step / 2` per row, which a host test
checks, and it does not show against llama.cpp: teacher-forced on 28 steps of
SmolLM2-135M (2026-12-19, x86-64 host, `golden_real_model_vs_llama_cpp`), the
argmax agreed on 27 steps before and after the change, with the same step
differing. Query heads that share a KV head go through the cache three at a time
(`kv_attn.rs`), and SwiGLU, the softmax, RMSNorm, the residual adds and RoPE
have kernels too (`vec_ops.rs`, #1633). Their `exp` is a polynomial within
1 ULP of `libm::expf` wherever the result is a normal number (checked for every
FP32 input from 2^-26 to 128 in magnitude, sampled outside); below about -87.34,
where the true result is subnormal or smaller, it returns 0. Still scalar: the
Q8_K activation quantiser.

**Per-op hybrid path.** The forward loop of the CPU path with five operators
(`rmsnorm_hybrid`, `embedding_lookup_hybrid`, `gqa_decode_hybrid`,
`matmul_q4k_rows_hybrid`, `swiglu_elementwise_hybrid`) offered to the
operator library on the cold channel, each falling back to the CPU when the
op's tier, shape or staged weights do not allow the GPU. RMSNorm and GQA
need nothing staged; the embedding and Q4_K matmuls run on the GPU only if a GPU weights pool was
sized with `nvgpu oplib wpool <MB>` before `slm load`, which then copies the
model's tensors into it (a second copy beside the one the CPU reads), and
count as "unstaged" CPU runs otherwise. The path predates the GPU program. It remains as the golden
tests' target and as the `--gpu auto` path on a boot without a program
backend, where every op runs on the CPU; in normal use on the Jetson a
session gets the GPU program instead. `slm gpu ops` reports, per op, GPU runs,
CPU-by-design runs and CPU-after-error runs with the error code, using relaxed
atomics only (nothing printed or locked on the dispatch path).

---

## Telemetry

The decode loop writes a shared telemetry block with atomics, no heap and no
lock a reader holds, so `slm stats` from another shell cannot stall a prompt
(`runtime/src/slm/telemetry.rs`).

| Metric | Source | Surface |
|---|---|---|
| TTFT | prompt start to first sampled token, kernel timer | `slm prompt` last line, `slm stats` |
| Prefill and decode throughput | tokens over wall time | `slm stats` |
| Inter-token latency (min / avg / max) | per-token ring buffer of 256 | `slm stats --verbose` |
| KV use | session counter | `slm stats`, `slm status` |
| Peak resident MB | weights + KV + GPU arena at each prompt's start, kept as a watermark (excludes per-prompt scratch) | `slm stats` |
| Per-op-class time | GPU program: `--profile` selects a pushbuffer with a semaphore timestamp at each op-class boundary. CPU path: a timer per class | `slm stats --profile` |
| GPU busy time | start and end semaphore timestamps of each program step (the GPU's own timer, no MMIO), split at the first token into prefill and decode | `slm stats --gpu` |
| Launches and plan bytes per token | the session's plan; bytes are what the kernels name, before the L2, not measured traffic | `slm stats --gpu` |
| Decode DRAM bandwidth | plan bytes per decode pass × passes over the decode wall time, against the LPDDR5 peak (32 bytes per EMC clock); derived, the ADR 0005 figure | `slm stats --gpu` |
| Tensor-core use | per-op tier from the plan and two derived measures (below) | `slm stats --gpu` |
| Power | `n/a`: no power-rail sensor is read; BPMP temperatures are shown instead | `slm stats --power` |
| OOV pieces, sampler retries | tokenizer counter; `n/a` (the sampler has no retry path) | `slm stats` |

**Cost of profiling.** With `--profile` off a GPU step runs the plain
pushbuffer; the marked one sits beside it and choosing between them is one
GPFIFO entry. With it on, a step adds, at each class boundary, a drain
(WAIT_FOR_IDLE and a shader data flush, where a barrier was already needed)
followed by a FLUSH_DISABLE semaphore release carrying the GPU timestamp. Engineering
history (jetson-nano-2, UEFI-direct, GPC 1020 MHz, EMC 3199 MHz, p1 greedy,
2026-11-07, before GQA moved to tensor cores in #1167): profiling cost 0.08 %
of decode rate, about 16 µs per token, with identical text. On that build the
class times summed to the GPU's whole step time, with the MLP matmuls the
largest class and the LM head second; the split has changed since #1167 and
was not re-measured in D1.

### Tensor-core utilization

ADR 0005 replaced the original "≥ 60 % tensor-core utilisation" target with a
decode-bandwidth criterion, and SLM-OS has no measure of tensor-core busy time.
`slm stats --gpu` prints, for information:

| Line | What it is |
|---|---|
| mma issue time / matmul wall | mma count per token (from the plan) at a saturation rate of 3.44 G mma/s (measured natively under CUDA 12.6 at 1020 MHz, scaled to the GPC clock), over matmul time from the profile marks. An issue-slot share, not idle time. Needs `--profile`. |
| Tensor-core share of matmul + GQA MACs | MACs on tensor cores over all matmul and GQA MACs. GQA counts as tensor-core work where it runs on the HMMA kernels (head dim 128, whole groups, #1167). How much of the work is on tensor cores, not how busy they are. |
| SM tensor-pipe counter | always `n/a` |

**Why no counter is read.** nvgpu programs the performance monitors for its
users but names no signals: its GA10B register allowlist lists HWPM, perfmux
and SMPC offsets bare, and which select means "tensor pipe active" lives in
NVIDIA's closed `libnvperf`. Reading some SMPC register and calling it tensor
cycles would be a guess. The one open route is logging the register operations
of an Nsight run on JetPack and replaying them from SLM-OS, which also needs
the SMPC mode set through FECS; it has not been tried.

---

## Component Integration

`slm-runner` (`kernel/src/slm_runner.c`) is an in-kernel service on the
message bus: it subscribes to `/slm/prompt` and publishes `/slm/token` (one
message per token) and `/slm/done` (final stats). `slm runner start` starts it
with a session on the latest loaded model (defaults: context 4096, top-k +
top-p at T 0.7, k 40, p 0.9, seed 1, `--gpu auto`, 256 new tokens); `slm ask`
publishes a prompt and prints the reply. It runs in kernel mode: the EL0 task
path is verified on Pi 5 and Jetson (#697, #1079), but the component runtime
does not create components at EL0 yet. Topics, delivery guarantees and
lifecycle: [`../tutorials/slm-component.md`](../tutorials/slm-component.md).

---

## Out of scope

- Multi-modal models, speculative decoding, LoRA, continuous batching (one
  decode at a time per GPU).
- An HTTP or OpenAI-compatible API; the shell verbs and `/slm/*` topics are
  the interface.
- Persistent KV cache across reboots.
- INT8 tensor-core (IMMA) inference, which needs INT8 activations (ADR 0004
  keeps FP16).
- The Jetson Orin Nano has no DLA (fused off; present on Orin NX and AGX
  Orin): the GPU is its only AI silicon.

## See Also

- [`slm-gpu-program.md`](slm-gpu-program.md), [`../gpu.md`](../gpu.md)
- ADRs: [0001](../adr/0001-llama-cpp-reference-bar.md),
  [0002](../adr/0002-uefi-model-delivery.md),
  [0003](../adr/0003-slm-gpu-graph.md),
  [0004](../adr/0004-fp16-activations.md),
  [0005](../adr/0005-dod6-decode-bandwidth.md),
  [0006](../adr/0006-gpu-channel-recovery.md),
  [0015](../adr/0015-gguf-model-format.md)
- [`../tutorials/slm-models.md`](../tutorials/slm-models.md),
  [`../tutorials/slm-prompt.md`](../tutorials/slm-prompt.md)
- [`../model-memory.md`](../model-memory.md) — pool layout and refcounting

*Last updated: 19 December 2026*
