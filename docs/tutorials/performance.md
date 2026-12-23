# Tutorial: Measuring Performance

How to measure SLM-OS inference and system performance from the shell, and
what each benchmark verb actually measures. Measured results are not repeated
here: the current figures are in [`docs/results.md`](../results.md), and the
method behind each verb and the older engineering measurements are in
[`docs/benchmarks.md`](../benchmarks.md).

**Prerequisites:** a running SLM-OS shell (`slmos>` prompt). The ONNX steps
need a loaded model (`docs/tutorials/models.md`); the language-model steps need
a GGUF model (`docs/tutorials/slm-models.md`).

---

## Before measuring: build and clocks

- **Build type.** `make kernel` builds `BUILD_TYPE=Release` by default
  (`Makefile:13`): C at `-O2` (`CMakeLists.txt:49`) and the Rust runtime from
  its release profile, which is `opt-level = "z"` (optimised for size) with
  Rust-only LTO (`runtime/Cargo.toml`). `BUILD_TYPE=Debug` gives C at `-O0`
  and a Rust debug build; its timings are not representative. Every inference
  figure in `docs/results.md` comes from the size-optimised Rust runtime.
- **Build flags.** The D1 images were built with
  `NET_SSHD=ON AI_WEIGHTS=real EVICTION_MODELS=ON`; default builds carry
  synthetic scheduler weights and no eviction models, which changes what the
  policy benches run (`docs/results.md`, "Build").
- **Fix and record the clocks.** On the Jetson, run `clocks fixed` before
  measuring: otherwise the GPU and memory clocks are low while nothing runs, and
  the scheduling and eviction policies on the GPU don't raise them. Read `clocks`
  after the run too; it must still show 0 clock changes. `clocks auto` ends it.
  A figure without its clocks cannot be compared with another.
- **Record the commit and the board.** `docs/results.md` ties every figure to
  a manifest (image hash, board, clocks, command, date); a new measurement
  should carry the same.

---

## Inference

### ONNX models: `model bench`, `model stats`, `model profile`

```
slmos> model bench mnist 200
slmos> model stats
slmos> model profile on
slmos> model bench mnist 100
slmos> model profile show
slmos> model profile reset
```

- `model bench <name> <iters>` runs the model `iters` times and prints min,
  max and average latency. The first iteration is usually the slowest (cold
  caches); use a few hundred iterations.
- `model stats` prints cumulative counters since boot (inferences, total, min,
  max and last time, errors), kept with atomics in the Rust engine.
- `model profile on|show|reset` times every operator dispatch and, where the
  PMU is enabled, adds L1D miss rate, IPC and branch mispredictions per
  operator (blank on QEMU). `docs/benchmarks.md` has a worked profile.
- With `gpu use inference on` (Jetson) the MNIST graph runs through the GPU
  fast path and bypasses the per-operator hook, so `model profile show` is
  empty. Profile with `gpu use inference off`.

### Language models: `slm prompt`, `slm stats`

```
slmos> slm load /boot/models/qwen2.5-1.5b-instruct-q4_k_m.gguf
slmos> slm launch 0 --ctx 4096 --sampler greedy --seed 1 --gpu on
slmos> slm reset 0
slmos> slm prompt 0 --raw --max 256 "<prompt>"
slmos> slm stats 0 --gpu
```

- `slm prompt` ends with `ttft=… decode=… tok/s`. TTFT is the kernel's own
  timestamp from the prompt's start to the first sampled token.
- `slm stats <session> --gpu` adds GPU busy time, launches per token, plan
  bytes per token and the derived decode bandwidth; `--profile on` adds a
  per-op-class time split on the GPU program (`docs/design/slm-integration.md`,
  "Telemetry").
- `slm outcheck <handle>` compares 16 greedy tokens of the GPU program with the
  CPU path on the same boot. Run it before trusting a GPU figure for a model:
  a fast but wrong program is not a result (Llama-3.2-1B was fast and wrong
  until [#1431](https://github.com/SLM-OS/SLM-Operating-System/issues/1431)).
- Reset the session between runs (`slm reset`), discard the first run, and use
  the same prompts each time; the D1 prompts are in `scripts/bench/prompts/`
  and `scripts/bench/slmos_shell.py` drives the shell over telnet.

---

## System benchmarks: `bench`

```
slmos> bench context [cpu] [switches]   # yield-driven switch between two tasks
slmos> bench irq [cpu] [ticks]          # timer tick lateness
slmos> bench ipc [same|cross] [n]       # two-task blocking round trip
slmos> bench shared [bytes] [passes]    # buffer write/read throughput (L1)
slmos> bench matmul [iters]             # 128x128x128 FP32 matmul, CPU
slmos> bench conv [iters]               # MNIST-shaped Conv2D, CPU
slmos> bench quant [iters]              # FP32 / FP16 / INT8 matmuls, CPU
slmos> bench gpu                        # GPU buffer alloc and cache maintenance
slmos> bench smp                        # cross-CPU task dispatch
slmos> bench all                        # run the set
```

`help bench` gives the exact arguments. `bench context`, `bench irq`,
`bench ipc` and `bench shared` were rewritten in #1394 (#1417); figures taken
before 2026-12-06 measured something else and are not comparable.

| Verb | What one sample is |
|---|---|
| `bench context` | Two `TASK_PRIORITY_HIGH` kernel tasks pinned to one CPU (CPU 1 by default) hand the CPU to each other with `yield()`. One sample is one switch, from one task's call to `yield()` until the other runs. The verb checks the CPU's `switch_to` count against the samples. |
| `bench irq` | The lateness of one timer tick: the counter at timer-handler entry minus the deadline the tick was programmed for. It covers delivery and exception entry, not the handler's work. The sampled CPU is idle in WFI, so this is the idle-wake case. |
| `bench ipc` | Task A sends an 8-byte message to task B and blocks for the reply; B echoes it: two copied messages and two blocking receives. `same` puts both on CPU 1, `cross` puts B on CPU 2. A cross-CPU wake sends the receiver's CPU an interrupt ([#1396](https://github.com/SLM-OS/SLM-Operating-System/issues/1396)); the verb prints the wake interrupts sent and taken on each side. Before that change it waited for the receiver's next 10 ms tick. |
| `bench shared` | A buffer (4 KiB by default) written then read in full with 64-bit accesses, every byte counted once; MiB/s each way. At 4 KiB this is L1 bandwidth, not DRAM. |
| `bench matmul`, `bench quant` | CPU matmul throughput in GFLOPS (GOPS for INT8), single-threaded NEON on ARM64. |
| `bench conv` | CPU Conv2D through im2col and the same matmul kernel. Its throughput line says `MFLOPS` but the value is GFLOPS ([#1354](https://github.com/SLM-OS/SLM-Operating-System/issues/1354)). |
| `bench gpu` | Jetson only: allocates a 4 KiB GPU buffer, cleans and invalidates it, checks a pattern survives, frees it. |
| `bench smp` | Dispatches a task to each online CPU and waits for each to complete. The per-CPU placement it reports is not reliable ([#1200](https://github.com/SLM-OS/SLM-Operating-System/issues/1200)). |

The SLM-OS benchmark tasks are kernel tasks. A comparison with Linux user
threads favours SLM-OS by construction (no system call per switch); the D1
Linux counterpart and that caveat are in `docs/results.md`, "Kernel
micro-benchmarks". A change to `kernel/sched/`, the context switch or the task
lifecycle adds a row to the context-switch ledger,
[`docs/perf/context-switch.md`](../perf/context-switch.md).

Policy benches (`bench sched-policy`, `bench eviction-e2e`, `bench stealing`,
`bench infer-stress`) are described in `docs/benchmarks.md`.

---

## Memory sizing

Sizes per platform, from `kernel/include/config.h`:

| Resource | QEMU and x86-64 | Raspberry Pi 5 | Jetson Orin Nano | Where |
|---|---|---|---|---|
| Weight pool (2 MB blocks) | 256 MB | 512 MB | 1024 MB | `MODEL_MEM_WEIGHT_MB` |
| Workspace pool (2 MB blocks) | 128 MB | 256 MB | 256 MB | `MODEL_MEM_WORKSPACE_MB` |
| Rust heap (KV cache, forward scratch) | 4 MB | 256 MB | 1024 MB | `RUST_HEAP_MB` |
| RAM disk (LittleFS) | 32 MB | 32 MB | 64 MB | `RAMDISK_DEFAULT_MB` |
| Task stack | 256 KB per task, at most 64 tasks | same | same | `STACK_SIZE`, `MAX_TASKS` |

- `model pools` shows the weight and workspace pools' total, free, allocated,
  shared and peak blocks. A 2 MB block holds about 500 K FP32 parameters; the
  MNIST model's 24 KB of weights take one whole block.
- The workspace pool is a bump allocator reset after each inference call.
  `WorkspaceExhausted` means a model's intermediate tensors do not fit.
- A GGUF model larger than the weight pool does not load: Qwen2.5-1.5B's
  1065 MB of weights does not fit the Pi 5's 512 MB pool. On the Jetson, models
  delivered from the ESP at boot are borrowed from reserved pages instead of
  the pool (ADR 0002).
- The stack is 256 KB because a 64 KB stack overflowed in the SLM forward path
  (PR #643; `kernel/CLAUDE.md`, "Task Stack Sizing"). Do not shrink it without
  auditing that path.
- `mem` shows the buddy allocator's free blocks per order (4 KB to 2 GB) and
  its allocation and merge counts.

---

## Checklist for a measurement

1. Release build, flags recorded.
2. `clocks fixed` before, and `clocks` read after with 0 clock changes (Jetson).
3. One warm-up run discarded; at least five warm runs, and for SLM-OS at least
   three boots, before calling a figure a median (the rule `docs/results.md`
   uses).
4. No other workload on the board; for language models, `slm reset` between
   runs.
5. For a GPU model, `slm outcheck` passed on the same boot.
6. Raw output kept, with the commit, image hash and command.

---

## Source files

| File | Purpose |
|---|---|
| `kernel/src/shell_sys.c` | `bench` and `model` shell commands |
| `kernel/src/slm_shell.c` | `slm` shell commands |
| `runtime/src/inference/engine.rs` | ONNX engine, statistics, per-operator profiler |
| `runtime/src/slm/telemetry.rs` | Language-model session telemetry |
| `kernel/include/config.h` | Pool, heap, RAM disk and stack sizes |
| `runtime/src/mm/model_mem.rs` | Weight and workspace pools |

---

*Last updated: 15 December 2026*
