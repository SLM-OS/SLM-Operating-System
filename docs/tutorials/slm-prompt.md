# Tutorial: Running a Prompt

How to open a session on a loaded GGUF model, run prompts, read the telemetry,
and check that a session really runs on the GPU and gives the right output. It
follows [`slm-models.md`](slm-models.md), which gets the model loaded.

All examples are either board captures from D1, the December 2026 benchmark
campaign (jetson-nano-1, raw logs under
[`../evidence/bench-2026-12/jetson-slmos/`](../evidence/bench-2026-12/jetson-slmos/)),
or QEMU runs of this checkout, and each says which. Speeds in a capture are
single runs; the medians are in [`../results.md`](../results.md).

## Before starting

- **Jetson:** SLM-OS booted UEFI-direct, with the model under `/boot/models`
  and loaded: `slm load /boot/models/qwen2.5-1.5b-instruct-q4_k_m.gguf`
  printed `handle=0` ([`slm-models.md`](slm-models.md#step-3-jetson-load-it)).
  The GPU program needs this boot path: SLM-OS powers up the GPU and creates
  its own channel at boot (#1088).
- **Pi 5 or QEMU:** a model registered with `slm xload`
  ([`slm-models.md`](slm-models.md#pi-5-and-qemu-slm-xload)). These run the CPU
  path only.

The shell is on the serial console and on telnet port 2323. Pi 5 and Jetson
builds start the network and the telnet server at boot
(`NET_TELNETD_AUTOSTART`, default ON for those two platforms); QEMU needs
`net init` and `telnetd start` first. The telnet shell has no authentication:
trusted networks only.

---

## Qwen2.5-1.5B on the Jetson, end to end

Board capture, 2026-12-23, `clocks fixed`
(`docs/evidence/ttft-1744/kernels/slmos-4/D/`, `qwen-load.txt` and `qwen-bench.txt`;
the prompt and the reply are shortened with `...`; other lines are verbatim):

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

The launch line says which forward path the session got. `backend=GPU
program(...)` means the whole forward pass runs as one GPU program of 423
kernel launches; with `--gpu auto` (the default) a Jetson session gets the same
program when one can be built. Other values:

| Banner | Meaning |
|---|---|
| `backend=GPU program(launches=… barriers=… batch=… arena=…MB weights=…)` | The GPU program. `arena` is its GPU memory (activations, KV cache, command buffers); `batch` the most prompt tokens one prefill step takes. |
| `backend=CPU(--gpu cpu)` | The CPU path, asked for. |
| `backend=CPU(<reason>)` | `--gpu auto` could not build a program and fell back to the CPU path; the reason says why, for example `activation sizes are not multiples of 256` for SmolLM2-135M (board capture, `boot1/smol-auto-boot1.txt`). |
| `backend=CPU(no GPU ops available)` | A boot with no GPU program backend (QEMU, Pi 5): the per-op path, with every op on the CPU. |

A short conversation with the default chat template and sampler, then the
session's telemetry and teardown:

```
slmos> slm prompt 0 "Explain virtual memory in two sentences."
slmos> slm stats 0
slmos> slm close 0
slmos> slm unload 0
```

`slm close` frees the session; `slm unload` releases the model (a
`/boot/models` model's pages stay reserved and it can be loaded again).

---

## Is it running on the GPU, and is the output right?

Four commands answer this. On the Jetson, run `slm outcheck` on each model
after loading it on a new SLM-OS image, before trusting its GPU output, and
again whenever the image or the model file changes.

**1. The launch banner** (above): `backend=GPU program(...)` or a CPU reason.

**2. `slm outcheck <handle>`** runs 16 greedy tokens of a fixed prompt on the
GPU program and on the CPU path, on the same boot, and compares them token by
token. It prints `PASS (identical)` when they match, `PASS (near-tie)` when they
first differ at a step where the CPU's top-2 logit margin is under 0.2 (two
FP16 roundings can swap such a pair), and `FAIL` otherwise. Before the verdict,
current images print both sides' picks, the CPU's top-2 margin at each step,
and a comparison of the first step's full logit vectors; those lines go to the
serial console only, so a telnet shell shows just the verdict line. It takes about a
minute for Qwen (68 s in D1), most of it the CPU half. It builds
its own GPU program and CPU session, so it runs with other sessions open (in
D1's capture session 0 was open on the GPU program); run it while no prompt is
running.

Board capture, Llama-3.2-1B as handle 1, jetson-nano-2, 2026-12-08, an image
with PR #1476 (`docs/evidence/1431/B-boot1.txt`, which keeps the relevant lines
of the serial capture):

```
slmos> slm outcheck 1
[slm] outcheck GPU program: [20437 13 578 6864 315 15704 374 22463 13 578 6864 315 6457 374 27286 13] " Berlin. The capital of Italy is Rome. The capital of Japan is Tokyo."
[slm] outcheck CPU path   : [20437 13 578 6864 315 15704 374 22463 13 578 6864 315 6457 374 27286 13] " Berlin. The capital of Italy is Rome. The capital of Japan is Tokyo."
[slm] outcheck CPU top-2 margins (milli): 4308 3575 3115 5429 6556 476 6019 6722 1826 2943 5458 6158 142 5942 4902 1348
[slm] outcheck first-step logits GPU vs CPU: max|d|=0.3733 at 87683 rms(d)=0.0761 rms(cpu)=2.3518 cos=0.999476 (n=128256)
slm outcheck: PASS (identical), 12 prompt tokens, 16 steps, first difference at step -1, CPU top-2 margin there 0 milli (threshold 200), GPU 15643 us/token
```

"first difference at step -1" means none. Qwen2.5-1.5B (handle 0) passed the
same way on the same boot, verdict line:

```
slm outcheck: PASS (identical), 12 prompt tokens, 16 steps, first difference at step -1, CPU top-2 margin there 0 milli (threshold 200), GPU 17947 us/token
```

and on all three D1 boots. A Llama check run before #1476 (D1,
`boot1/llama-boot1.txt`) shows a `FAIL`:

```
slmos> slm outcheck 2
slm outcheck: FAIL, 12 prompt tokens, 16 steps, first difference at step 0, CPU top-2 margin there 4387 milli (threshold 200), GPU 15665 us/token
Command returned error: -1
```

A pass means the GPU program agrees with SLM-OS's CPU path, not that both are
right: a difference the two paths share (such as the RMSNorm epsilon both
hard-coded before [#1468](https://github.com/SLM-OS/SLM-Operating-System/issues/1468),
or Llama 3's pre-tokenizer before [#1486](https://github.com/SLM-OS/SLM-Operating-System/issues/1486))
does not show. Agreement with llama.cpp is measured separately
([`results.md`](../results.md#output-agreement-with-llamacpp)). Without a GPU program
backend the check cannot run (QEMU, this checkout):

```
slmos> slm outcheck 0
[slm] outcheck: no SLM-OS-built GPU channel (needs a UEFI-direct boot)
slm outcheck: FAIL, the check did not run
```

**When it fails.** `FAIL` with numbers means the GPU program computes a
different answer from the CPU path: use `--gpu cpu` for that model and report
the output line with the model file's SHA256 in a GitHub issue. `FAIL, the
check did not run` on a Jetson means the boot has no GPU program backend: the
line before it gives the reason (for example `no SLM-OS-built GPU channel
(needs a UEFI-direct boot)`), and every session on that boot runs on the CPU.

`outcheck` compares the GPU with SLM-OS's own CPU path. How both compare with
llama.cpp is D1's agreement table
([results](../results.md#output-agreement-with-llamacpp)). `slm gpu opcheck
<handle>` goes one level down: each GPU-program kernel against its CPU
reference on the model's real tensors, ending `slm gpu opcheck: <n> failed`;
`0 failed` is a pass (D1 recorded 0 on boots 2 and 3).

**3. `slm gpu`** prints the clocks and, for an open session, how many tokens
ran where. Board capture, 2026-12-23, a GPU-program session after one prompt of 64
tokens and 256 generated
(`docs/evidence/ttft-1744/kernels/slmos-5/F/qwen-outcheck.txt`):

```
clocks: EMC 3199 MHz, GPC 1020 MHz
session 0: GPU program, gpu_tokens=319 cpu_tokens=0 gpu_us/token=12410 launches=423 barriers=310 batch=256 weights=64KB
```

and for a `--gpu cpu` session: `session 0: CPU, gpu_tokens=0 cpu_tokens=237
gpu_us/token=0`. A per-op tier table follows (`op`, `tier`, `attempts`, `ok`,
`fallback`); its counters belong to the per-op path below, so they stay at 0
for a GPU-program session.

**4. `slm gpu ops [reset]`** counts, per operator, where the **per-op hybrid
path** ran it (#1349). That path is what `--gpu auto` gives on a boot without a
GPU program backend, and what the golden tests use. Each call of RMSNorm,
embedding, GQA attention, the Q4_K matmul or SwiGLU lands in one column:

| Column | Meaning |
|---|---|
| `gpu` | Ran on the GPU operator library. |
| `path`, `tier`, `shape`, `unstaged` | Ran on the CPU by design: the session holds every op on the CPU (`--gpu cpu`), the op's tier is CPU, the shape is not one the GPU kernel takes, or its weights were not staged in a GPU weights pool. |
| `e-shape`, `e-chan`, `e-disp` | Ran on the CPU after a GPU error: shape rejected by the dispatcher, no channel, or a failed dispatch. `last` and `rc` give the most recent outcome and error code. |

QEMU, this checkout, after an 8-token prompt on the tiny test model with
`--gpu auto` (no GPU, so every op is counted under `tier`):

```
slmos> slm gpu ops
per-op hybrid backends (PerOp sessions; CPU columns say why):
op                gpu      path      tier     shape  unstaged   e-shape    e-chan    e-disp  last  rc
RMSNORM             0         0        45         0         0         0         0         0  tier  0
EMBEDDING           0         0         9         0         0         0         0         0  tier  0
GQA_ATTN            0         0        18         0         0         0         0         0  tier  0
Q4K_DOT             0         0        18         0         0         0         0         0  tier  0
SWIGLU              0         0         0         0         0         0         0         0  -     0
slmos> slm gpu ops reset
slm gpu ops: counters reset
```

A session on the GPU program does not touch these counters. The counters are
relaxed atomics; nothing is printed or locked on the dispatch path.

---

## Verb reference

`slm help` prints the verb list; `help slm` is older and omits several verbs
([#1474](https://github.com/SLM-OS/SLM-Operating-System/issues/1474)). The
full table, including the GPU test verbs, is in
[`../design/slm-integration.md`](../design/slm-integration.md#cli-surface-shell).

| Verb | Behavior |
|------|----------|
| `slm load <path>` | Register a GGUF. `/boot/models/...` on the Jetson is zero-copy. Prints the handle and the model's shape. |
| `slm xload <name> <total>` | Receive a GGUF over the telnet shell (driven by `scripts/tools/slm-xload.py`). |
| `slm list` | Loaded models: index, architecture, vocabulary, source size, name. |
| `slm info <handle>` | One model's metadata. |
| `slm launch <handle> [--ctx N] [--sampler greedy\|temp\|topk\|topp\|topkp] [--temp F] [--topk N] [--topp F] [--seed N] [--gpu auto\|cpu\|on] [--threads K]` | Open a session. Defaults: `--ctx 2048`, sampler `topkp` at temperature 0.7, top-k 40, top-p 0.9, seed 1, `--gpu auto`, `--threads` 3 on the Pi 5 (with a 27 W supply; [with 15 W give 2](../pi5-baremetal-status.md#threads-and-power-supply)), 4 on QEMU ARM64, 1 on the Jetson and x86-64. The banner states the real backend. |
| `slm prompt <session> [--raw] [--max N] "<text>"` | Render the chat template (unless `--raw`), prefill, decode; stream the reply. |
| `slm stream <session> [--raw] [--max N]` | Read a prompt from the console until a blank line, then run it as `slm prompt`. |
| `slm stop <session>` | Stop a running prompt from another shell session. Takes no lock, so it never waits for the prompt. |
| `slm reset <session>` | Clear the KV cache for a fresh conversation. Refused while a prompt runs on the session. |
| `slm close <session>` | Release the session. Refused while a prompt runs on it. |
| `slm unload <handle>` | Release the model. Refused while a prompt runs on it or a GPU program maps it. Other sessions on it must be closed and launched again. |
| `slm status` | One line: `models=<n> sessions=<n>`. |
| `slm stats <session> [--verbose] [--profile [on\|off]] [--gpu] [--power] [--follow [ms]]` | Telemetry, live during a prompt. See [Telemetry](#telemetry). |
| `slm gpu`, `slm gpu ops [reset]`, `slm gpu opcheck <handle>` | GPU state and checks (previous section). |
| `slm outcheck <handle>` | GPU program against the CPU path, 16 greedy tokens. |
| `slm runner start\|stop\|status`, `slm ask "<text>"` | The model as a message-bus service: [`slm-component.md`](slm-component.md). |

Only one prompt runs at a time, across all sessions; a second gets an error.
`slm stats`, `slm status`, `slm list`, `slm info` and `slm gpu` answer while a
prompt runs; `slm stats` then shows the running prompt's figures.

A session can hold at most `--ctx` tokens, and no more than the model's own
context (`ctx=` in the load line). When a prompt does not fit, nothing runs and
the summary says `stop=ctx-full` (QEMU, this checkout, a chat-template prompt
on the 128-token test model):

```
[slm] ttft=0 ms  decode=0.000 tok/s  total=0 ms tokens=0 bytes=0 stop=ctx-full
[slm] context full: `slm reset` for a fresh conversation, or `slm launch --ctx` larger
```

The KV cache for `--ctx` must also fit the free Rust heap. If it doesn't,
`slm launch` prints `slm launch: session_open failed (model not loaded,
session table full, or KV cache OOM)` and opens nothing. A prompt that finds
no memory for its buffers prints `[slm] not enough memory for the prompt's
buffers` and fails with `rc=-1`; the session stays open. In both cases lower
`--ctx` or `slm close` another session. Sizes:
[`../troubleshooting.md`](../troubleshooting.md).

## Telemetry

`slm stats` reads a block the decode writes once per step and never waits on, so
a second shell session can read it at any time without slowing the prompt.
Figures cover the running prompt, or the last one, except the totals on the
first line. Same board capture, after a repeat of the 256-token run
above (hence `ttft : 45 ms`; the tier list and the
per-op tensor-core lines shortened with `...`):

```
slmos> slm stats 0 --gpu
session 0  prompts=1  tokens_in=64  tokens_out=256
  ttft     : 45 ms
  prefill  : 64 tokens, 37 ms, 1721.1 tok/s
  decode   : 256 tokens, 4073 ms total, 62.5 tok/s
  stop     : max
  kv_used  : 319 / 4096
  peak mem : 1197 MB (weights + KV + GPU arena)
  ops/token: tier-1 225, tier-2 198, CPU 0
  oov      : 0 text pieces; sampler retries: n/a (the sampler never retries)
  clocks   : EMC 3199 MHz, GPC 1020 MHz
  op tiers :
    embed          1  tier-2 SIMT
    ...
    lm_head        1  tier-1 HMMA
  launches : 423 per token, 310 barriers, 310 timestamps with --profile
  dram est : 934 MB weights + 8 MB KV per token (plan, before L2)
  dram bw  : decode 61.8 GB/s = 60.45 % of 102.3 GB/s LPDDR5 peak (derived from plan bytes per pass); target llama.cpp parity 41.55 %: met
  gpu busy : decode 3921.25 ms over 255 steps (decode wall 4073 ms), prefill 36.67 ms over 1 steps
             last step 15.42 ms; evict 52 us per step
  tensor core utilization (information only, ADR 0005; prefill is where it is meaningful):
    mma issue time / matmul wall (derived): n/a (needs --profile tokens and a known GPC clock)
    tensor-core share of matmul+GQA MACs (derived): 100.00 %
    SM tensor-pipe counter: n/a (not read: signal selects are not public)
    ...
  backend=GPU program(launches=423 barriers=310 batch=256 arena=132MB weights=64KB)
  threads  : 1(not used by the GPU program)
```

`tier-1` ops run on tensor cores (HMMA), `tier-2` on the ordinary GPU cores
(SIMT). "dram bw" and the tensor-core lines are derived from the plan, not
measured; what each one is: [design doc, Telemetry](../design/slm-integration.md#telemetry).

| Option | Adds |
|--------|------|
| `--verbose` | Inter-token latency: min, avg, max over the prompt. |
| `--profile [on\|off]` | Last token, mean of the last 32, and time per op class per token. `--profile` and `--profile on` turn timing on from the next token until `--profile off`. A profiled GPU run uses a second pushbuffer with a timestamp at each op-class boundary. |
| `--gpu` | Clocks, tier per op class, launches per token, GPU busy time from semaphore timestamps, DRAM estimate from the plan, tensor-core lines. |
| `--power` | BPMP temperatures on the Jetson. No power-rail sensor is read, so power prints `n/a`. |
| `--follow [ms]` | One line per interval (default 1000) until the prompt ends or Ctrl-C. Turn on `--profile` first to add matmul time. |

Prefill isn't profiled: its batched steps run the plain pushbuffer. Op-class time
on the CPU path comes from CPU timers, and SwiGLU counts as `matmul-mlp` there.

## Launch options

`--gpu` selects the forward path (`Session::choose_path`,
[design doc](../design/slm-integration.md#forward-paths)):

| Mode | Behavior |
|------|----------|
| `auto` (default) | The GPU program when one can be built (a UEFI-direct Jetson boot and a model whose shapes it supports); otherwise the CPU path with the reason in the banner. On a boot with no GPU program backend, the per-op path. |
| `cpu` | The CPU path. |
| `on` | The GPU program, or `slm launch` fails and says why, for example `slm launch: --gpu on, but no GPU program: activation sizes are not multiples of 256; use --gpu auto or cpu` (SmolLM2, board capture) or `... no SLM-OS-built GPU channel (needs a UEFI-direct boot); use --gpu auto or cpu` (QEMU). |

`--threads K` (1 to 64) is the number of CPUs a step on the CPU path may use
([#1170](https://github.com/SLM-OS/SLM-Operating-System/issues/1170)); the
output does not depend on it. The default is 3 on the Pi 5, 4 on QEMU ARM64 and 1
on the Jetson and x86-64. **Use a 27 W supply on a Pi 5, or `--threads 2`.**
On a 15 W (5 V / 3 A) charger pi-5-1 reported under-voltage and throttling
(`0x50005`) with 3 and 4 threads and SmolLM2-135M
([details](../pi5-baremetal-status.md#threads-and-power-supply)).
More than the board has is the same as all of them,
and the banner says so: `threads=64(4 CPUs available)`. The GPU program does not
use it. `slm threads` shows what the worker tasks did, `slm threads reset`
starts its counters again. The CPU path is far slower than the GPU program. Against llama.cpp's CPU build it is
slower on the Jetson; on the Pi 5 it decodes about as fast, with a later first token
([results](../results.md#other-models-the-cpu-path-and-the-pi-5)): at about
3 tok/s a 256-token Qwen reply on the Jetson CPU path takes well over a minute,
so `--max` small numbers there.

## Prompt text and options

The shell parser handles quotes for every command (#1136). A word starting
with `"` or `'` runs to the matching quote, spaces included. Inside `"..."`,
`\"` and `\\` are a literal quote and backslash; `'...'` is fully literal. A
quote in the middle of a word is an ordinary character, so `What's` is one word.
An unterminated quote, or more than 16 words on the line (`SHELL_MAX_ARGS`), is
an error and runs nothing, so a prompt of more than a few words goes in quotes.

By default the text becomes a user turn in the ChatML template, with the model's
default system prompt on the first turn of a conversation:

```
<|im_start|>system
You are Qwen, created by Alibaba Cloud. You are a helpful assistant.<|im_end|>
<|im_start|>user
{text}<|im_end|>
<|im_start|>assistant
```

Special-token names inside the text stay plain text, so a prompt can't forge a
turn boundary. The template is Qwen's ChatML; for a Llama-3 model, write the
Llama-3 template with `--raw` (D1's prompts are in
`scripts/bench/prompts/llama32/`).

| Option | Behavior |
|--------|----------|
| `--raw` | Feed the text as given, with no template. Special-token names such as `<\|im_start\|>` become their single token ids. For pre-rendered prompts, such as the 64-token benchmark prompts in `scripts/bench/prompts/`. |
| `--max N` | Stop after N generated tokens. Default 256; 0 means until end-of-sequence or the context fills. |
| `--` | End of options, for text that starts with dashes. |

Options go before the text or at the very end of the line. Since a shell line
can't hold a newline, `slm prompt` turns `\n`, `\t` and `\\` in the text into a
newline, a tab and a backslash, with or without `--raw`:

```
slmos> slm prompt 0 --raw --max 32 "<|im_start|>user\nHi<|im_end|>\n<|im_start|>assistant\n"
```

`slm stream` lines can hold real newlines, so it does no unescaping.

Generation ends on the GGUF's `tokenizer.ggml.eos_token_id`, `<|im_end|>` or
`<|endoftext|>`, whichever comes first. The end token isn't printed or counted.
The `stop=` field of the summary line gives the reason:

| `stop=` | Meaning |
|---------|---------|
| `eos` | The model sampled an end token. |
| `max` | Reached `--max`. |
| `stopped` | `slm stop` or Ctrl-C. |
| `ctx-full` | The context is full, or the prompt didn't fit and nothing ran. |
| `no-logits` | The forward pass produced nothing, e.g. a GGUF without layer weights. Also after a failed GPU step when the KV cache or the work buffers of the CPU path don't fit the Rust heap: a console line says so, and the next prompt starts a new conversation on the CPU. |
| `empty` | The prompt text was empty; nothing ran. |

`callback` (the token consumer asked to stop, which the runner's bus path can
do: [`slm-component.md`](slm-component.md)) and `none` (no prompt has run yet)
complete the list.

Output arrives one token at a time and is flushed after each. A character split
across tokens is held until it's complete, so a multi-byte sequence is never
printed in pieces. Output that ends in the middle of one prints U+FFFD.

Prompts on one session continue one conversation until `slm reset`.

## Sampling options

| Sampler | Flags | When to pick |
|---------|-------|--------------|
| `greedy` | (none) | Deterministic. For tests, regression checks and benchmarks, where the same output is wanted every run. |
| `temp`   | `--temp F` | Softmax with `logit / T`. T → 0 acts like greedy; T → ∞ approaches uniform. |
| `topk`   | `--temp F --topk N` | Mask all but the top-N highest-logit tokens before softmax. |
| `topp`   | `--temp F --topp F` | Nucleus sampling: keep the smallest prefix whose softmax sum reaches `p`. |
| `topkp`  | `--temp F --topk N --topp F` | Top-K, then top-P, then temperature. The default. |

For conversation, the default `topkp` sampler is the better choice. Greedy
decoding of a 1.5B model can fall into a repeated sentence on some prompts:
D1's prompt p2 does so on SLM-OS, because a near tie between two tokens sends
it down a different branch than llama.cpp takes (ADR 0004).

## Stopping a prompt

A running prompt can be stopped two ways:

- Ctrl-C on the shell session running it. Other bytes typed during a decode stay
  queued for the next command.
- `slm stop <session>` from a second shell session, such as telnet while the
  prompt runs on the serial console.

The decoder checks before every forward step, prefill included, so a stop takes
effect within one token of compute.

A stopped session takes new prompts without `slm reset`. The stop lands between
forward steps, so the KV cache holds only complete positions, and the next prompt
continues the conversation. `slm reset` starts a fresh one.

## Programmatic use

Lua scripts and other components reach the model through the `slm-runner`
service on the message bus (`/slm/prompt`, `/slm/stop`, `/slm/token`,
`/slm/done`), started with `slm runner start`. There are no Lua bindings that
open sessions directly. See [`slm-component.md`](slm-component.md).

## See also

- [`slm-models.md`](slm-models.md) — fetching, verifying and loading a GGUF
- [`slm-component.md`](slm-component.md) — the `slm-runner` service
- [`../design/slm-integration.md`](../design/slm-integration.md) — runtime
  stack, forward paths, telemetry
- [`../design/slm-gpu-program.md`](../design/slm-gpu-program.md) — the GPU
  program, its checks and failure handling

*Last updated: 8 December 2026*
