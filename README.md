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
Llama-3.2-1B GPU figures, measured with the same method on the same Jetson on
2026-12-08 at commit `05ea3791`, the Pi 5 CPU-path and power figures dated below, and the
Jetson power figures, measured on the same Jetson on 2026-12-22 (UTC) after the
power fixes of [#1543](https://github.com/SLM-OS/SLM-Operating-System/issues/1543).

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
   Qwen2.5-1.5B (Q4_K_M) text at **53.9 tok/s**. Under JetPack 6.2.1 on the
   same board, llama.cpp CUDA gives 45.3 tok/s through its server (46.4 in
   llama-bench) and Ollama 45.6 tok/s, so SLM-OS is **16-19 % faster**: 19 %
   against llama-server, 18 % against Ollama, 16 % against llama-bench. Same
   board, same GGUF file, same prompts, greedy decoding, identical clocks, which
   are also Linux's fastest stock power mode.
   **Not faster:** time to first token is 1.45 times llama.cpp's at a 64-token
   prompt and about 2.1 times at 512 and 2048 tokens. Prompt processing runs at
   about two thirds of llama.cpp's speed on a 64-token prompt and about half on
   a 2048-token one, so with a 2048-token prompt llama.cpp finishes a 256-token
   reply first. [Source](docs/results.md#language-model-inference-against-linux-jetson)
   This holds for Qwen2.5-1.5B only: Llama-3.2-1B, the second model on the
   GPU, is slower than llama.cpp ([Limits](#limits)).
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

- **Two models on the GPU, and only one is faster than llama.cpp.**
  Qwen2.5-1.5B and Llama-3.2-1B have working GPU programs; SmolLM2-135M has
  none. On the Jetson, Llama-3.2-1B decodes at 57.1 tok/s, 15 % slower than
  llama.cpp (67.5 tok/s through its server) and 16 % slower than Ollama
  (67.8). Its time to first token is 96 ms, against 41.2 ms for llama.cpp, at a
  short prompt, and 8.2 s against 0.81 s at a 2048-token prompt: its prefill
  and its decode slow down sharply as the context grows
  ([#1488](https://github.com/SLM-OS/SLM-Operating-System/issues/1488)).
  These speed figures were measured before the tokenizer fix (#1486, below)
  and were not re-measured; the 2048-token prompt was 2280 tokens to SLM-OS
  then. SLM-OS now tokenizes Llama 3 prompts as llama.cpp does
  ([#1486](https://github.com/SLM-OS/SLM-Operating-System/issues/1486)), and
  its greedy output keeps llama.cpp's tokens for the first 249, 25 and 244
  tokens of three prompts, diverging at low-margin steps (0.039-0.049).
  [Source](docs/results.md#llama-32-1b-against-linux-jetson)
- **The CPU path is slower than llama.cpp.** On the Raspberry Pi 5,
  SmolLM2-135M decodes at 33.7 tok/s on one thread (5 cold boots, 2026-12-20),
  against 46.4 tok/s for llama.cpp on one thread at the same 2.4 GHz clock and
  82.3 on four, and takes 0.222 J per token at the wall plug against 0.158 J on
  one thread. A 10-minute decode held 2.4 GHz without throttling (peak
  71.9-74.1 °C, still rising; room temperature not recorded); the firmware
  starts throttling at about 80 °C, so a longer run or a warmer room may
  throttle.
  SLM-OS's CPU forward pass can use several CPUs
  ([#1170](https://github.com/SLM-OS/SLM-Operating-System/issues/1170)): two
  threads were about 1.5 times as fast as one in
  [one boot](docs/evidence/cpu-par-1170/merged-pi5/README.md). In a
  [preliminary run](docs/evidence/cpu-par-1170/preliminary-pi5/README.md) with
  three and four, the board, on a 15 W supply, reported under-voltage.
  [Source](docs/results.md#other-models-the-cpu-path-and-the-pi-5),
  [evidence](docs/evidence/cpu-clock-1544/README.md)
- **It idles higher than Linux does by default.** On the Jetson SLM-OS idles at
  9.8 W at the wall plug, against 7.7 W for Linux in the board's default power
  mode, because SLM-OS never lowers its clocks. At the same clocks Linux idles
  at 10.5 W. Decoding Qwen2.5-1.5B at matched clocks takes 0.546 J per token,
  about level with llama.cpp (0.553 J) and Ollama (0.551 J): SLM-OS draws 16 %
  more power and is 19 % faster than llama.cpp. With idle power subtracted it
  uses 12 % more energy per token than either. On the Raspberry Pi 5 it idles
  at 3.3 W against 3.0 W for Raspberry Pi OS (2026-12-15). These are whole-board
  wall-plug readings at 2 to 3 Hz; the boards' own power sensors are not read yet
  ([#1465](https://github.com/SLM-OS/SLM-Operating-System/issues/1465)).
  [Source](docs/results.md#power-and-energy)
- **No isolation yet.** Models, the shell and drivers run in kernel mode, and
  the default remote shell on the Pi 5 and the Jetson is an unauthenticated
  telnet server. User/kernel separation is planned
  ([#29](https://github.com/SLM-OS/SLM-Operating-System/issues/29)); a
  [proposed design](docs/adr/0019-user-mode-isolation.md) exists and no part of
  it is built.
- **Platform gaps.** The Jetson has no persistent file storage (models are read
  from the boot partition at boot). On the Pi 5, Qwen2.5-1.5B does not fit the
  model pool and Ethernet collapses under bulk traffic
  ([#1425](https://github.com/SLM-OS/SLM-Operating-System/issues/1425)).
- **Scope of the comparison.** One board per platform, one campaign (D1, 2026-12-06/07;
  the Llama-3.2-1B figures were measured with the same method on 2026-12-08, and
  power on 2026-12-15 and, on the Jetson, 2026-12-22). llama.cpp
  and Ollama ran stock builds with default settings; a tuned llama.cpp might
  close part of the decode gap.

## Headline results

| Measure (board) | SLM-OS | Linux, same board | Details |
|---|---|---|---|
| Qwen2.5-1.5B decode, 64-token prompt (Jetson) | **53.92 tok/s** | llama.cpp 45.26; Ollama 45.59 | [inference](docs/results.md#language-model-inference-against-linux-jetson) |
| Qwen2.5-1.5B time to first token, 64 / 2048-token prompt (Jetson) | 76 ms / 2314 ms | **llama.cpp 52.4 ms / 1100 ms** | [inference](docs/results.md#language-model-inference-against-linux-jetson) |
| Qwen2.5-1.5B greedy output against llama.cpp CUDA (Jetson) | same tokens for the first 19, 49 and 82 tokens of three prompts, then diverges at low-margin steps; on one prompt earlier than llama.cpp's own CPU build | Ollama: identical for all 256 | [agreement](docs/results.md#output-agreement-with-llamacpp) |
| Llama-3.2-1B decode, short prompt (Jetson) | 57.12 tok/s | **llama.cpp 67.52; Ollama 67.81** | [Llama](docs/results.md#llama-32-1b-against-linux-jetson) |
| Llama-3.2-1B time to first token, short / 512 / 2048-token prompt (Jetson) | 96 ms / 832 ms / 8174 ms | **llama.cpp 41.2 ms / 200.7 ms / 813.2 ms** | [Llama](docs/results.md#llama-32-1b-against-linux-jetson) |
| Llama-3.2-1B greedy output against llama.cpp CUDA (Jetson) | same tokens for the first 249, 25 and 244 tokens of three prompts, then diverges at low-margin steps (0.039-0.049); same prompt tokens as llama.cpp since #1486 | Ollama: identical for all 256 | [agreement](docs/results.md#output-agreement-with-llamacpp) |
| Power-on to shell prompt (Jetson) | **39.1 s** (NVMe) | JetPack `login:` 52.6 s (SD card) | [boot](docs/results.md#boot-time) |
| Wall-plug energy per token, Qwen2.5-1.5B decode, matched clocks (Jetson) | **0.546 J** | llama.cpp 0.553 J; **Ollama 0.551 J** (no difference shown between SLM-OS and Ollama) | [power](docs/results.md#power-and-energy) |
| Wall-plug idle power at the prompt, matched clocks (Jetson) | **9.8 W** | 10.5 W (**7.7 W** in the default 25W mode) | [power](docs/results.md#power-and-energy) |
| TCP over the same USB Ethernet adapter, to / from board (Jetson) | 338.9 / 326.5 Mbit/s | **355.4 / 346.6 Mbit/s** | [network](docs/results.md#network) |
| Blocking IPC round trip between two CPUs (Jetson) | 2.0-2.2 µs (n=5 boots); about 10 ms before the wake interrupt of #1396 | — | [IPC](docs/results.md#cross-cpu-ipc-after-the-wake-interrupt) |
| Learned page eviction | worse than the best simple policy on all 15 out-of-distribution workload points; better on 4 of 8 in-distribution scenarios (by 0.1-7 points, none held out), equal or worse on the rest | — | [policies](docs/results.md#learned-kernel-policies) |
| Learned scheduling, deadline misses | no policy separates from the heuristic: run-to-run spread exceeds the differences | — | [policies](docs/results.md#learned-kernel-policies) |

Bold marks the better figure where the two sides measure the same thing.
Kernel micro-benchmarks, with their Linux counterparts and why those favour
SLM-OS, are in [`docs/results.md`](docs/results.md#kernel-micro-benchmarks).

A generation on the Jetson, from the raw capture of the campaign's first boot
(prompt and output shortened; the first run of each series is excluded from
the medians):

```
slmos> slm load /boot/models/qwen2.5-1.5b-instruct-q4_k_m.gguf
[slm] loaded handle=0  arch=qwen2  blocks=28 hidden=1536 head=12/2 head_dim=128 vocab=151936 ctx=32768 source=1065 MB
[slm] zero-copy from boot memory, 344 ms
slmos> slm launch 0 --ctx 4096 --sampler greedy --seed 1 --gpu on
[slm] session=0 backend=GPU program(launches=423 barriers=310 batch=64 arena=118MB weights=64KB) threads=4(stored; forward is single-threaded) sampler=greedy ctx=4096 seed=1
slmos> slm prompt 0 --raw --max 256 "<|im_start|>system\nYou are a helpful assistant. ... Explain how virtual memory ..."
Virtual memory is a memory management technique that allows an operating system to give every process its own private address space. ...
[slm] ttft=77 ms  decode=53.924 tok/s  total=4806 ms tokens=256 bytes=1376 stop=max
```

Builds since #1170 print `threads=1(not used by the GPU program)` in the launch
line instead.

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
(18–37 µs on the Jetson) is cheap against a fault (1.2 ms). Retraining with
the inputs fixed, evaluated on held-out traces, is
[the next experiment](https://github.com/SLM-OS/SLM-Operating-System/issues/1534).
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

- Llama-3.2-1B's speed at long contexts
  ([#1488](https://github.com/SLM-OS/SLM-Operating-System/issues/1488)); speed up
  prompt processing
  ([#1166](https://github.com/SLM-OS/SLM-Operating-System/issues/1166)).
- Measure the CPU forward pass on several CPUs on the boards
  ([#1170](https://github.com/SLM-OS/SLM-Operating-System/issues/1170)).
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
- Learned eviction, second attempt: populate every model input, retrain,
  and evaluate on held-out and out-of-distribution traces (deferred until
  SLM-OS is more stable,
  [#1534](https://github.com/SLM-OS/SLM-Operating-System/issues/1534)).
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
