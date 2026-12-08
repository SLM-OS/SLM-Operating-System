# SLM-OS

SLM-OS is an operating system written from scratch to run small language models
on edge boards, with no Linux underneath. It boots on bare metal, brings up the
Jetson Orin Nano's Ampere GPU with its own driver, and runs GGUF models through
its own inference runtime, written in C, Rust and CUDA. It began as a CS
capstone at Sonoma State University (completed) and continues as an
exploratory research OS.

Every figure on this page links to [`docs/results.md`](docs/results.md), where
each one links to its raw data and manifest (board, build, clocks, command,
date). All were measured on 2026-12-06/07 at commit `602a5e55`, on one Jetson
Orin Nano Super and one Raspberry Pi 5.

## What is notable

1. **Written from scratch.** 284,682 authored lines (C 184,089, Rust 41,523,
   CUDA 7,516, plus headers, scripts and assembly), counted apart from the
   321,500 lines of vendored libraries (lwIP, Lua, LittleFS, FatFs, wolfSSH and
   others). That covers the kernel, its drivers (among them the GA10B GPU, xHCI
   USB, two Ethernet controllers and a camera), the GGUF and ONNX runtimes and
   the GPU program that runs a whole transformer forward pass.
   [Source](docs/results.md#code-size-and-test-suite)
2. **Faster decode than llama.cpp on the same Jetson.** SLM-OS decodes
   Qwen2.5-1.5B (Q4_K_M) at **53.9 tok/s**, against 45.3 tok/s for llama.cpp
   CUDA (46.4 in llama-bench) and 45.6 tok/s for Ollama under JetPack 6.2.1:
   **16-19 % faster**. Same board, same GGUF file, same prompts, greedy
   decoding, identical clocks, which are also Linux's fastest stock power mode.
   **Not faster:** time to first token is 1.45 times llama.cpp's at a 64-token
   prompt and about 2.1 times at 512 and 2048 tokens, because prompt processing
   runs at about half llama.cpp's speed. With a 2048-token prompt, llama.cpp
   finishes a 256-token reply first.
   [Source](docs/results.md#language-model-inference-against-linux-jetson)
3. **Boots faster than the vendor Linux.** Jetson: power-on to shell prompt in
   **39.1 s**, against 52.6 s to JetPack's login prompt (SLM-OS loads from NVMe,
   JetPack from the SD card, so storage differs). Raspberry Pi 5: power-on to a
   network shell in **16.4 s**, against 24.4 s to Raspberry Pi OS's ssh.
   [Source](docs/results.md#boot-time)
4. **Four platforms from one tree.** QEMU ARM64, Raspberry Pi 5, Jetson Orin
   Nano, and x86-64 (QEMU and a bare-metal PC). The QEMU suite runs 2,870 tests
   on ARM64 and 1,771 on x86-64.
   [Source](docs/results.md#code-size-and-test-suite)

## Limits

- **One model on the GPU.** Only Qwen2.5-1.5B has a working GPU program.
  Llama-3.2-1B runs on the GPU but its output is wrong
  ([#1431](https://github.com/SLM-OS/SLM-Operating-System/issues/1431)), so it
  is supported on the CPU path only. SmolLM2-135M has no GPU program.
- **The CPU path is slow.** Single-thread decode is 12 times slower than
  llama.cpp's on the Jetson; SLM-OS's CPU forward pass is single-threaded
  ([#1170](https://github.com/SLM-OS/SLM-Operating-System/issues/1170)).
- **Power is not measured for SLM-OS.** The kernel reads no power-rail sensor,
  and lab power metering is in progress
  ([labctl#94](https://github.com/johnjezl/Embedded-Lab-Control/issues/94)).
  No efficiency claim is made.
- **Pi 5 gaps.** Qwen2.5-1.5B does not fit the Pi 5's model pool, and the Pi 5
  Ethernet driver collapses under bulk traffic
  ([#1425](https://github.com/SLM-OS/SLM-Operating-System/issues/1425)).
- **Scope of the comparison.** One board per platform, one campaign. llama.cpp
  and Ollama ran stock builds with default settings; a tuned llama.cpp might
  close part of the decode gap.

## Headline results

| Measure (board) | SLM-OS | Linux, same board | Details |
|---|---|---|---|
| Qwen2.5-1.5B decode, 64-token prompt (Jetson) | **53.92 tok/s** | llama.cpp 45.26; Ollama 45.59 | [inference](docs/results.md#language-model-inference-against-linux-jetson) |
| Time to first token, 64 / 2048-token prompt (Jetson) | 76 ms / 2314 ms | **llama.cpp 52.4 ms / 1100 ms** | [inference](docs/results.md#language-model-inference-against-linux-jetson) |
| Greedy output against llama.cpp CUDA (Jetson) | identical for the first 19, 49 and 82 tokens of three prompts; each divergence is at a near-tie | Ollama: identical for all 256 | [agreement](docs/results.md#output-agreement-with-llamacpp) |
| Power-on to shell prompt (Jetson) | **39.1 s** | JetPack `login:` 52.6 s (SD card) | [boot](docs/results.md#boot-time) |
| TCP over the same USB Ethernet adapter, to / from board (Jetson) | 338.9 / 326.5 Mbit/s | **355.4 / 346.6 Mbit/s** | [network](docs/results.md#network) |
| Context switch, two tasks on one CPU (Jetson) | p50 160 ns | p50 896 ns, but a different event: SLM-OS kernel tasks switch without a system call, Linux user threads pay one | [kernel](docs/results.md#kernel-micro-benchmarks) |
| Learned page eviction, 8 synthetic traces | cuts faults against LRU, LFU and ARC on 6 of 8; a trivial first-candidate policy matches it on 6 of 8; the MLP fails out of distribution (98 % faults vs LRU's 75 %) | — | [policies](docs/results.md#learned-kernel-policies) |
| Learned scheduling, deadline-miss % | differences between policies are within run-to-run noise | — | [policies](docs/results.md#learned-kernel-policies) |

Bold marks the better figure where the two sides measure the same thing.

## Research: learned kernel policies

Scheduling and page eviction are pluggable in SLM-OS, and learned policies ship
beside classical ones: a scheduler MLP (132,010 parameters), a PPO actor and an
XGBoost cascade beside the heuristic scheduler, and MLP, XGBoost and CACHEUS
eviction beside LRU, LFU and ARC. On Jetson the scheduler and eviction MLPs can
run on the GPU. Trained models are compiled in only with
`AI_WEIGHTS=real EVICTION_MODELS=ON`; default builds carry synthetic scheduler
weights and no eviction models.

The measurements so far are open questions, not wins. Learned eviction beats
LRU on the project's own synthetic traces, but a trivial policy gets most of
the same gain, and the MLP breaks on a trace shape it was not trained on. The
scheduler results cannot separate the policies from noise. The CPU scheduler
MLP takes 30 µs per decision on the Jetson.
[Full results](docs/results.md#learned-kernel-policies)

## What runs where

| | QEMU ARM64 | Raspberry Pi 5 | Jetson Orin Nano | x86-64 |
|---|---|---|---|---|
| Boot to shell | ✅ | ✅ | ✅ UEFI-direct | ✅ QEMU and PC |
| SMP with hardware-timer preemption | ✅ 4 cores | ✅ 4 cores | ✅ 6 cores | ✅ |
| Networking (telnet, optional SSH) | ✅ | 🟡 bulk traffic fails (#1425) | ✅ USB Ethernet and RJ45 | 🟡 QEMU only |
| Language models on the CPU | ✅ small models | 🟡 small models only | ✅ | 🟡 |
| Language models on the GPU | — | — | ✅ Qwen2.5-1.5B | ❌ blocked (#185) |
| Camera (IMX219) | — | — | ✅ | — |
| Learned scheduler and eviction | ✅ build option | ✅ | ✅ | ✅ build option |

Full matrix with reasons for every gap:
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
the same image, so models run as kernel tasks with no user/kernel crossing. On
the Jetson, SLM-OS powers the GPU up from cold and submits a whole Qwen forward
pass as one GPU command stream, built from CUDA kernels compiled ahead of time.
Details: [`docs/architecture.md`](docs/architecture.md); decisions:
[`docs/adr/`](docs/adr/README.md).

## How it is built and verified

- **Tests.** `make test` boots a test kernel in QEMU and runs 119 suites
  (2,870 tests) on ARM64, plus the Rust runtime's host tests and static checks
  of lock, cache and boot-order rules; x86-64 runs 76 suites (1,771 tests).
  Test kernels run with lockdep on for C and Rust locks
  ([`docs/lockdep.md`](docs/lockdep.md)).
- **CI.** A GitHub Actions matrix builds every platform and build option on
  each pull request and nightly, and runs `make test` (report-only for the
  build cells; a test failure fails the run). The fuller local sweep is the
  `/ci` command (`.claude/commands/ci.md`).
- **Hardware lab.** Two Jetson Orin Nano boards, two Raspberry Pi 5 boards and
  an x86-64 PC, driven through a lab controller
  ([labctl](https://github.com/johnjezl/Embedded-Lab-Control)) for power,
  serial, SD-card switching and repeated boot tests.
- **Reference parity with llama.cpp.** Host tests compare each operator, and
  end-to-end logits, with golden vectors generated by llama.cpp; on the board,
  `slm outcheck` compares the GPU program's tokens with SLM-OS's CPU path and
  `slm gpu opcheck` checks each GPU op.
- **Blind-critic gauntlets.** Larger changes run as a loop of builder agents
  against blind critic agents with written pass bars, and the run logs are kept
  (for example the Jetson UEFI-direct parity run and the lock-discipline audit
  in [`docs/archive/structural/`](docs/archive/structural/)). Pull requests are
  reviewed with a bare-metal checklist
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
SD card, x86-64 PC).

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

- Fix Llama-3.2-1B on the GPU
  ([#1431](https://github.com/SLM-OS/SLM-Operating-System/issues/1431)) and
  speed up prompt processing
  ([#1166](https://github.com/SLM-OS/SLM-Operating-System/issues/1166)).
- Multi-threaded CPU forward pass
  ([#1170](https://github.com/SLM-OS/SLM-Operating-System/issues/1170)).
- Board power measurement, for an energy-per-token comparison
  ([labctl#94](https://github.com/johnjezl/Embedded-Lab-Control/issues/94)).
- Pi 5 Ethernet under bulk traffic
  ([#1425](https://github.com/SLM-OS/SLM-Operating-System/issues/1425)) and
  cross-CPU wake without waiting for a tick
  ([#1396](https://github.com/SLM-OS/SLM-Operating-System/issues/1396)).
- User/kernel separation
  ([#29](https://github.com/SLM-OS/SLM-Operating-System/issues/29)) and
  run-time model-weight loading
  ([#1253](https://github.com/SLM-OS/SLM-Operating-System/issues/1253)).
- x86-64 GPU compute
  ([#185](https://github.com/SLM-OS/SLM-Operating-System/issues/185)).
- An MIT/BSD-compatible SSH and crypto stack
  ([#1258](https://github.com/SLM-OS/SLM-Operating-System/issues/1258)).

## License

SLM-OS is MIT-licensed ([`LICENSE`](LICENSE)); vendored third-party code and its
licences are listed in [`LICENSES.md`](LICENSES.md). **One exception:** the SSH
daemon, built only with `NET_SSHD=ON` (off by default), links wolfSSH
(GPL-3.0+) and wolfCrypt (GPL-2.0+), so a binary built with it is covered by
the GPL. Default builds include neither. Replacing them, and completing
`LICENSES.md`, is
[#1258](https://github.com/SLM-OS/SLM-Operating-System/issues/1258).

*Last updated: 7 December 2026*
