# SLM-OS

SLM-OS is an operating system written from scratch to run small language models
on edge boards, with no Linux underneath. It boots on bare metal, powers up the
Jetson Orin Nano's GPU with its own driver, and runs GGUF models through its own
inference runtime, written in C, Rust and CUDA. The question it explores is what
an OS built around one workload, model inference, can do that a general-purpose
stack does not: from how GPU work is submitted to learned scheduling and memory
policies inside the kernel.

Designed and directed by John Jezl ([GitHub](https://github.com/johnjezl),
[LinkedIn](https://linkedin.com/in/john-jezl)) between December 2025 and
December 2026. He worked as architect and reviewer, with Claude Code agents
doing much of the implementation (1,453 of 1,991 commits on `main` at
`be926e17` carry a Claude co-author trailer). Every change was held to measured
bars, and the larger ones went through builder agents graded by independent
blind critics; the run logs are in [`docs/archive/`](docs/archive/). It began
as a CS capstone at Sonoma State University (completed) and continues as an
exploratory research OS.

Every measured figure on this page links to [`docs/results.md`](docs/results.md), where
each one links to the manifest and raw output of its run (board, build, clocks,
command, date). All were measured on 2026-12-06/07 at commit `602a5e55`, on one
Jetson Orin Nano Super developer kit and one Raspberry Pi 5, except the
language-model GPU speeds, measured on a second Jetson of the same kind on
2026-12-24 (UTC; SLM-OS at commit `429a2dac3`), the Pi 5 CPU-path
and power figures dated below, and the
Jetson power figures, measured on the first Jetson on 2026-12-23 (UTC; SLM-OS at
commit `af7d7d1a`, with the clock governor of
[#39](https://github.com/SLM-OS/SLM-Operating-System/issues/39)).

## What is notable

1. **Its own GPU and inference stack, no Linux.** SLM-OS powers the Jetson's
   GPU up from cold and runs a language model's whole forward pass
   (Qwen2.5-1.5B or Llama-3.2-1B) as one GPU program: a single command
   stream of tensor-core GPU kernels, submitted once per token. It loads
   NVIDIA's signed GPU firmware and uses no NVIDIA driver or CUDA runtime. The OS kernel, SMP scheduler, drivers and GGUF and ONNX
   runtimes are its own too: about 285,000 lines written for the project, tests
   and tooling included, excluding vendored and generated code.
   Sources: [code size by language](docs/results.md#code-size-and-test-suite),
   [GPU program design](docs/design/slm-gpu-program.md)
2. **Faster decode than llama.cpp on the same Jetson.** SLM-OS generates
   Qwen2.5-1.5B (Q4_K_M) text at **62.6 tok/s** and Llama-3.2-1B at
   **80.2 tok/s**. Under JetPack 6.2.1 on the same board, llama.cpp's CUDA server
   gives 45.1 and 67.4 tok/s and Ollama 45.3 and 67.3, so SLM-OS is **38-39 %**
   faster on Qwen and **19 %** on Llama. After a 2048-token prompt the lead is
   34-35 % and 19-20 %. The first token comes earlier than llama.cpp's too, by
   7 to 32 %, at all 22 prompt lengths measured on Qwen and at 19 of 22 on Llama (two cold
   boots per side; five for the other figures here). **Not faster:** the first token of Llama prompts of 66 to 96 tokens ([Limits](#limits)).
   Same board, same GGUF files, same prompts, greedy decoding,
   identical clocks, which are also Linux's fastest stock power mode.
   [Source](docs/results.md#language-model-inference-against-linux-jetson)
3. **Boots to a shell faster than the vendor Linux.** Jetson: **39.1 s** from
   power-on to the shell prompt, against 52.6 s to JetPack's login prompt
   (SLM-OS boots from NVMe, JetPack from an SD card). Raspberry Pi 5: **16.4 s**
   to a network shell, against 24.4 s for Raspberry Pi OS (SLM-OS's telnet
   against Pi OS's sshd, which does more at start-up).
   [Details](docs/results.md#boot-time)
4. **Four platforms from one tree.** QEMU ARM64, Raspberry Pi 5, Jetson Orin
   Nano, and x86-64 (QEMU and a bare-metal PC), with gaps listed in
   [What runs where](#what-runs-where). In the recorded run of the QEMU suite,
   2,846 of 2,870 ARM64 tests passed (1 known flaky test, which has since been
   fixed; 23 ignored)
   and 1,756 of 1,771 x86-64 tests (15 ignored).
   [Source](docs/results.md#code-size-and-test-suite)

## Limits

- **A prompt just past a multiple of 64 tokens costs extra time to the first token,** on
  both models, because the GPU computes prompts in groups of 64 tokens. On Qwen the lead
  over llama.cpp falls from 32 % at 64 tokens to 7 % at 66. **On Llama SLM-OS is behind
  there:** 44 ms against 41.4 ms at 66 tokens and 44.5 against 42.3 at 80 (5-6 % longer),
  with no difference claimed at 96 (two boots per side). The prompt lengths in the table below are multiples of
  64, except 66. Against Ollama only those lengths were measured, and at 66 tokens no lead
  is claimed. The Linux times include HTTP and SLM-OS's do not, so these gaps are wider
  than shown and SLM-OS's leads smaller. llama.cpp and Ollama are stock builds with default
  settings. Prompt processing is tracked in
  [#1166](https://github.com/SLM-OS/SLM-Operating-System/issues/1166).
  [Source](docs/results.md#language-model-inference-against-linux-jetson)
- **Only two models run on the GPU.** Qwen2.5-1.5B and Llama-3.2-1B have GPU
  programs; SmolLM2-135M has none. Their greedy output is not identical to
  llama.cpp's: it diverges at steps where the first two choices are close
  ([agreement](docs/results.md#output-agreement-with-llamacpp)).
- **The CPU path is later to the first token than llama.cpp and uses more energy.** On the
  Raspberry Pi 5 with SmolLM2-135M, a 64-token prompt and one to four threads, the
  first token takes 1.65 to 3.27 times as long, and a token costs 12 to 15 % more
  energy at the wall plug. With three threads, SLM-OS's default, that is 785 against
  300 ms and 0.138 against 0.120 J. **Decode speed is about level:** 2.6 to 2.9 %
  slower with one thread (45.1 against 46.3 tok/s), 2.2 % with two and 0.8 to 1.4 % with
  three, none of them a difference by the 3 % rule set beforehand, and 4.1 to 4.2 % faster
  with four (86.4 against 82.9 tok/s). The ranges go from the counted windows to every
  window measured. Five cold boots per side, 2026-12-25,
  27 W supply, active cooler with the fan at full speed on both sides. The fan's
  roughly 1 W is in every energy figure; Raspberry Pi OS as it comes would run it slower or
  not at all. The rule for slow firmware replies was changed twice after data had been
  seen, without independent confirmation; every window as measured, and the rule as it
  was before, give the same verdicts on speed, first token and energy per token.
  [Source](docs/results.md#smollm2-135m-on-the-pi-5-against-llamacpp),
  [evidence](docs/evidence/pi5-cpu-cooler/README.md)
- **It draws more power while it decodes on the Jetson, and while idle on the Raspberry Pi 5.**
  On the Jetson, decoding Qwen2.5-1.5B draws 29.6 W at the wall plug, 18-19 % more
  than llama.cpp or Ollama at the same clocks and 32-33 % more than in Linux's
  default power mode. It finishes sooner, so a token takes 0.480 J against 0.546 to
  0.554 J. Idle, SLM-OS lowers its clocks and draws 6.6 W, against 7.8 W for Linux
  in the default mode (n=5 cold boots). The first prompt after an idle spell then
  waits 2 to 9 ms longer, depending on the model and the prompt. On the Raspberry
  Pi 5 it idles 0.2 W higher than Raspberry Pi OS, both with the model loaded: 2.95
  against 2.73 W on the bare board (n=5 cold boots, 2026-12-24), and 3.79 to 3.85
  against 3.62 to 3.63 W under the active cooler, about 1 W of it for the fan
  (n=4 to 5 cold boots, 2026-12-25). While prompts run, no difference in power is shown. These are
  whole-board wall-plug readings at 1 to 3 Hz; the boards' own power sensors are not read yet
  ([#1465](https://github.com/SLM-OS/SLM-Operating-System/issues/1465)).
  [Source](docs/results.md#power-and-energy)
- **No isolation yet.** Models, the shell and drivers run in kernel mode, and
  the default remote shell on the Pi 5 and the Jetson is an unauthenticated
  telnet server. User/kernel separation is planned
  ([#29](https://github.com/SLM-OS/SLM-Operating-System/issues/29)); a
  [design in six stages](docs/adr/0019-user-mode-isolation.md) is accepted and no
  stage of it has shipped.
- **Platform gaps.** The Jetson has no persistent file storage (models are read
  from the boot partition at boot). On the Pi 5, Qwen2.5-1.5B does not fit the
  model pool and Ethernet collapses under bulk traffic
  ([#1425](https://github.com/SLM-OS/SLM-Operating-System/issues/1425)).
- **Scope of the comparison.** Each comparison is on one board. Most are from one
  campaign (D1, 2026-12-06/07); the language-model GPU speeds are from another
  Jetson (2026-12-24, five cold boots per side), as is one of the two energy rows below;
  the other power figures are from 2026-12-15 and, on the Jetson, 2026-12-23; the
  Pi 5 CPU comparison is from 2026-12-25, the boots of its two sides alternating. llama.cpp
  and Ollama ran stock builds with default settings; a tuned llama.cpp might
  close part of the gaps.

## Headline results

| Measure (board) | SLM-OS | Linux, same board | Details |
|---|---|---|---|
| Qwen2.5-1.5B decode, 64 / 2048-token prompt (Jetson) | **62.58 / 58.91 tok/s** | llama.cpp 45.11 / 43.72; Ollama 45.29 / 43.89 | [inference](docs/results.md#language-model-inference-against-linux-jetson) |
| Qwen2.5-1.5B time to first token, 64 / 512 / 2048-token prompt (Jetson) | **36 ms / 232 ms / 976 ms** | llama.cpp 52.6 ms / 272.1 ms / 1108 ms; Ollama 59.4 ms / 279.9 ms / 1124 ms | [inference](docs/results.md#language-model-inference-against-linux-jetson) |
| Qwen2.5-1.5B greedy output against llama.cpp CUDA (Jetson) | same tokens for the first 19, 49 and 82 tokens of three prompts, then diverges at low-margin steps; on one prompt earlier than llama.cpp's own CPU build | Ollama: identical for all 256 | [agreement](docs/results.md#output-agreement-with-llamacpp) |
| Llama-3.2-1B decode, 66 / 2048-token prompt (Jetson) | **80.15 / 76.33 tok/s** | llama.cpp 67.35 / 63.80; Ollama 67.27 / 64.12 | [Llama](docs/results.md#llama-32-1b-against-linux-jetson) |
| Llama-3.2-1B time to first token, 66 / 512 / 2048-token prompt (Jetson) | 44 ms / **172 ms** / **725 ms** | llama.cpp **41.4 ms** / 201.8 ms / 817 ms; Ollama 47.6 ms / 209.8 ms / 837 ms | [Llama](docs/results.md#llama-32-1b-against-linux-jetson) |
| Llama-3.2-1B greedy output against llama.cpp CUDA (Jetson) | same tokens for the first 249, 25 and 244 tokens of three prompts, then diverges at low-margin steps (0.039-0.049); same prompt tokens as llama.cpp since #1486 | Ollama: identical for all 256 | [agreement](docs/results.md#output-agreement-with-llamacpp) |
| Power-on to shell prompt (Jetson) | **39.1 s** (NVMe) | JetPack `login:` 52.6 s (SD card) | [boot](docs/results.md#boot-time) |
| Wall-plug energy per token, Qwen2.5-1.5B decode (Jetson) | **0.480 J** (0.482 J with the clocks held high) | default 25W mode: llama.cpp 0.550 J, Ollama 0.546 J; matched clocks: 0.554 J, 0.551 J | [power](docs/results.md#power-and-energy) |
| Wall-plug energy per token at matched clocks: Qwen2.5-1.5B / Llama-3.2-1B (another Jetson; not comparable with the row above, as the two boards differ by about 7 %) | **0.440 J / 0.351 J** | llama.cpp 0.525 J / 0.387 J; Ollama 0.522 J / 0.383 J. Linux drew less in earlier boots, for an unknown reason: against those the lead over llama.cpp is 15 % / 8 %, not 16 % / 9 % | [energy](docs/results.md#energy-per-token-at-matched-clocks) |
| Wall-plug idle power at the prompt, no model loaded (Jetson) | **6.6 W** | 7.8 W in the default 25W mode; 10.5 W at SLM-OS's decode clocks | [power](docs/results.md#power-and-energy) |
| TCP over the same USB Ethernet adapter, to / from board (Jetson) | 338.9 / 326.5 Mbit/s | **355.4 / 346.6 Mbit/s** | [network](docs/results.md#network) |
| Blocking IPC round trip between two CPUs (Jetson) | 2.0-2.2 µs (n=5 boots); about 10 ms before the wake interrupt of #1396 | — | [IPC](docs/results.md#cross-cpu-ipc-after-the-wake-interrupt) |
| Learned page eviction | worse than the best simple policy on all 15 out-of-distribution workload points; better on 4 of 8 in-distribution scenarios (by 0.1-7 points, none held out), equal or worse on the rest | — | [policies](docs/results.md#learned-kernel-policies) |
| Learned scheduling, deadline misses | no policy separates from the heuristic: run-to-run spread exceeds the differences | — | [policies](docs/results.md#learned-kernel-policies) |

Bold marks the better figure where the two sides measure the same thing.
Kernel micro-benchmarks, with their Linux counterparts and why those favour
SLM-OS, are in [`docs/results.md`](docs/results.md#kernel-micro-benchmarks).

A generation on the Jetson, from the
[raw capture](docs/evidence/ttft-1744/final/slmos/raw/slmos-1.txt) of the first of the
table's five boots (`429a2dac3`), with the second run of the series (prompt and output
shortened):

```
slmos> slm load /boot/models/qwen2.5-1.5b-instruct-q4_k_m.gguf
[slm] loaded handle=0  arch=qwen2  blocks=28 hidden=1536 head=12/2 head_dim=128 vocab=151936 ctx=32768 source=1065 MB
[slm] rms_norm_eps=1.00e-06 (from qwen2.attention.layer_norm_rms_epsilon)
[slm] zero-copy from boot memory, 222 ms
slmos> slm launch 0 --ctx 4096 --sampler greedy --seed 1 --gpu on
[slm] session=0 backend=GPU program(launches=423 barriers=310 batch=256 arena=132MB weights=64KB) threads=1(not used by the GPU program) sampler=greedy ctx=4096 seed=1
slmos> slm prompt 0 --raw --max 256 "<|im_start|>system\nYou are a helpful assistant. ... Explain how virtual memory ..."
Virtual memory is a memory management technique that allows an operating system to give every process its own private address space. ...
[slm] ttft=36 ms  decode=62.363 tok/s  total=4125 ms tokens=256 bytes=1376 stop=max
```

## Research: learned kernel policies

Scheduling and page eviction are pluggable in SLM-OS, and learned policies ship
beside classical ones. Trained today: a scheduler MLP (132,010 parameters) and
MLP and XGBoost eviction models (with the CACHEUS ensemble over the two),
beside the heuristic scheduler and LRU, LFU and an ARC variant. A PPO scheduler is wired in but has no trained
weights yet, and an XGBoost scheduler exists but was not confirmed active in the
measured image. On the Jetson the scheduler and eviction MLPs can also run on
the GPU. Trained models are compiled in only with
`AI_WEIGHTS=real EVICTION_MODELS=ON`; default builds carry synthetic scheduler
weights and no eviction models.

Learned eviction, as shipped, does not beat simple policies: out of
distribution every learned policy faults more than the best simple one, on
the scenarios held out from training and tuning none shows a win, and its
earlier wins were on its own training traces. The review that found this
([eviction-review-1](docs/archive/structural/eviction-review-1.md)) also
found two things that may explain it, neither yet isolated: 8 of the
models' 27 inputs are zero in the kernel, and the MLP, as measured, evicts
the newest block. What held up is the cost argument: at 64 candidates an
eviction decision
(18–37 µs on the Jetson) is cheap against a fault (1.2 ms).

Before any retraining, ten traces of real inference under memory pressure
were replayed, with several models sharing a pool just under the size of the
largest. There a simple rule is enough: evict idle models' blocks first, then
the running model's block whose next use is furthest away in its fixed read
order (blocks that hold only embedding rows are not in that order and count
as furthest). It closes at least 98 % of the gap between the best shipped
policy and perfect eviction on all ten traces. The gate for training was set
at 90 %, so no new policy is trained. **The 98 % comes from offline replay and has not yet
been measured on a board**
([replay](docs/evidence/eviction-pressure-1534/results/schedule-aware.md)).
Next is [the rule in the kernel](https://github.com/SLM-OS/SLM-Operating-System/issues/1857),
validated on the boards.
[Full results](docs/results.md#learned-kernel-policies)

## What runs where

| | QEMU ARM64 | Raspberry Pi 5 | Jetson Orin Nano | x86-64 |
|---|---|---|---|---|
| Boot to shell | ✅ | ✅ SD card | ✅ straight from UEFI firmware | ✅ QEMU and PC |
| SMP with hardware-timer preemption | ✅ 4 cores | ✅ 4 cores | ✅ 6 cores | ✅ |
| Networking (telnet, optional SSH) | ✅ | 🟡 bulk traffic fails (#1425) | ✅ USB Ethernet and RJ45 | 🟡 QEMU only |
| Persistent file storage | ❌ | ✅ `/mnt/files` on the SD card. Files closed before a power cut survive it ([#1577](https://github.com/SLM-OS/SLM-Operating-System/pull/1577)), and files survived `shutdown` and a power-off in 3 of 3 runs ([#1588](https://github.com/SLM-OS/SLM-Operating-System/pull/1588)). Limits ([#1596](https://github.com/SLM-OS/SLM-Operating-System/pull/1596), [measured](docs/filesystem.md#time-with-interrupts-off)): the first write after a boot takes about 1.2 s with 24 MB stored, and closing a large file blocks other `/mnt/files` users, for up to 5.9 s with a 7.9 MB file | ❌ | ❌ |
| Language models on the CPU | ✅ small models | 🟡 small models only | ✅ | 🟡 |
| Language models on the GPU | — | — | ✅ Qwen2.5-1.5B, Llama-3.2-1B | ❌ blocked (#185) |
| Camera (IMX219) | — | — | ✅ | — |
| Learned policies (framework) | build option | ✅ default | ✅ default | build option |

The only accelerator in use is the Jetson's GPU; support for the Pi 5's Hailo
NPU is [shelved](docs/hailo.md).

Trained policy models need `AI_WEIGHTS=real EVICTION_MODELS=ON` on every
platform. Full matrix with reasons for every gap:
[`docs/fact-sheets/README.md`](docs/fact-sheets/README.md).

## Architecture at a glance

```
┌──────────────────────────────────────────────────────────────────────┐
│  Shell (UART, telnet, SSH)        Lua scripts        EL0 ELF tasks   │
├──────────────────────────────────────────────────────────────────────┤
│  Rust runtime: GGUF + tokenizer + forward pass, GPU program builder, │
│  ONNX engine, eviction policies, model memory, message router        │
├───────────────────────────── C/Rust FFI ─────────────────────────────┤
│  C kernel: memory, SMP scheduler + pluggable policies, IPC, VFS,     │
│  lwIP, drivers (GA10B GPU, xHCI, RTL8168, MACB, camera, BPMP)        │
├──────────────────────────────────────────────────────────────────────┤
│  QEMU_VIRT         RASPI5           JETSON_ORIN_NANO        X86_64   │
└──────────────────────────────────────────────────────────────────────┘
```

The kernel is C; the inference and policy runtime is `no_std` Rust linked into
the same image, and models run as kernel tasks. User-mode (EL0) programs exist
for loaded ELF binaries, but the kernel is not yet separated from them (#29).
On the Jetson, SLM-OS boots straight from the UEFI firmware (no Linux or
bootloader in between), powers the GPU up from cold, and submits the
language model's forward pass as one GPU command stream.
Details: [`docs/architecture.md`](docs/architecture.md); decisions:
[`docs/adr/`](docs/adr/README.md).

## How it is built and verified

- **Tests.** `make test` boots a test kernel in QEMU and runs 119 suites
  (2,870 tests) on ARM64, plus the Rust runtime's host tests and static checks
  of lock, cache and boot-order rules; x86-64 runs 76 suites (1,771 tests).
  Test kernels run with lockdep on for C and Rust locks
  ([`docs/lockdep.md`](docs/lockdep.md)).
- **CI.** On every pull request into `main` and nightly, GitHub Actions builds
  every platform with build options flipped one at a time (those build cells
  only report) and runs `make test` on QEMU ARM64, where a test failure fails the
  run. The fuller local sweep is the `/ci` command (`.claude/commands/ci.md`).
- **Hardware lab.** Two Jetson Orin Nano boards, two Raspberry Pi 5 boards and
  an x86-64 PC, driven through a lab controller
  ([labctl](https://github.com/johnjezl/Embedded-Lab-Control)) for power,
  serial, SD-card switching and repeated boot tests.
- **Checked against llama.cpp.** Host tests compare each operator, and
  end-to-end logits, with golden vectors generated by llama.cpp, within stated
  tolerances (SLM-OS keeps activations in FP16). On the board, `slm outcheck`
  compares the GPU program's tokens with SLM-OS's CPU path and `slm gpu
  opcheck` checks each GPU op. Greedy output is not bit-identical to llama.cpp's
  ([agreement](docs/results.md#output-agreement-with-llamacpp)).
- **AI-assisted development with adversarial review.** Larger changes run as a
  loop: builder agents implement against written pass bars, and blind critic
  agents, which see only the result and the evidence, try to break it. The
  developer writes the briefs and the bars and approves every merge. The run
  logs are kept, for example the Jetson UEFI-direct parity run and the
  lock-discipline audit in [`docs/archive/structural/`](docs/archive/structural/).
  Pull requests are also reviewed against a bare-metal checklist
  ([`docs/code-review-standards.md`](docs/code-review-standards.md)).
- **Issues** are tracked in GitHub Issues; known defects are filed there rather
  than left as TODO comments.

## Quick start

Environment setup (Ubuntu): [`docs/setup.md`](docs/setup.md).

```bash
make kernel                   # build the kernel (QEMU ARM64 by default)
make run                      # build and boot it in QEMU
make test                     # build the test kernel and run the suite in QEMU
make test PLATFORM=X86_64     # the same for x86-64
```

Build, run and debug: [`docs/getting-started.md`](docs/getting-started.md).
Hardware: [`docs/deploy/`](docs/deploy/README.md) (Jetson UEFI-direct, Pi 5
SD card, x86-64 PC). Reproducing the Jetson figures:
[`docs/results.md`](docs/results.md#reproducing-the-jetson-figures).

## Where to go next

The documentation index, by reader, is [`docs/README.md`](docs/README.md):

- **New reader:** [results](docs/results.md), then
  [architecture](docs/architecture.md) and the [ADRs](docs/adr/README.md).
- **Developer:** [setup](docs/setup.md), [building](docs/building.md),
  [getting started](docs/getting-started.md).
- **Lab operator:** [lab operations](docs/lab-operations.md),
  [deploy guides](docs/deploy/README.md).
- **Researcher:** [results](docs/results.md), [eviction](docs/eviction.md),
  [scheduler](docs/scheduler.md), [GPU program](docs/design/slm-gpu-program.md).

## Roadmap (planned, not done)

- Faster processing of prompts just past a multiple of 64 tokens on the GPU; at 66 and 80
  tokens Llama's first token is still behind llama.cpp's ([#1166](https://github.com/SLM-OS/SLM-Operating-System/issues/1166)).
- A faster first token on the Pi 5's CPU
  ([#1849](https://github.com/SLM-OS/SLM-Operating-System/issues/1849)), and the Jetson's
  default thread count ([#1170](https://github.com/SLM-OS/SLM-Operating-System/issues/1170)).
- Power telemetry from the boards' own sensors
  ([#1465](https://github.com/SLM-OS/SLM-Operating-System/issues/1465)).
- Pi 5 Ethernet under bulk traffic
  ([#1425](https://github.com/SLM-OS/SLM-Operating-System/issues/1425)).
- User/kernel separation
  ([#29](https://github.com/SLM-OS/SLM-Operating-System/issues/29)) and
  run-time model-weight loading
  ([#1253](https://github.com/SLM-OS/SLM-Operating-System/issues/1253)).
- x86-64 GPU compute
  ([#185](https://github.com/SLM-OS/SLM-Operating-System/issues/185)).
- Schedule-aware eviction: the rule in the kernel, validated on the boards
  ([#1857](https://github.com/SLM-OS/SLM-Operating-System/issues/1857)).
- An MIT/BSD-compatible SSH and crypto stack
  ([#1258](https://github.com/SLM-OS/SLM-Operating-System/issues/1258)).

## License

SLM-OS is MIT-licensed ([`LICENSE`](LICENSE)). Third-party code is only
partly listed in [`LICENSES.md`](LICENSES.md) so far; the vendored libraries
are under `kernel/lib/`, most with their upstream licence files. **Exceptions to MIT.** The SSH
daemon, built only with `NET_SSHD=ON` (off by default), links wolfSSH
(GPL-3.0+) and wolfCrypt (GPL-2.0+), so a binary built with it is covered by
the GPL. Default builds include neither. Replacing wolfSSH and wolfCrypt, and
completing `LICENSES.md`, is
[#1258](https://github.com/SLM-OS/SLM-Operating-System/issues/1258). A Jetson
image also embeds NVIDIA's GPU firmware, which is under NVIDIA's terms, not MIT.

*Last updated: 22 December 2026*
