# SLM-OS Benchmarks: Methods and Engineering History

How SLM-OS is measured: what each benchmark runs, how the Linux side of each
comparison was run, what is and is not comparable, and the older engineering
measurements behind specific design decisions.

**Current figures are in [`results.md`](results.md), not here.** Every
measured figure of the current tree, with its board, image, clocks, date and
raw output, is in that page and the manifests it links. This page links to it
instead of restating numbers. Figures that do appear below are of two kinds:

- a figure quoted from `results.md` to make a point, which matches it exactly
  and links to it;
- **engineering history**: a measurement taken before the D1 campaign
  (2026-12-06/07), on an older image, kept because it records how a method was
  validated or why a design choice was made. Each is dated and labelled. None
  of them is a statement about current performance.

The campaign that produced `results.md` (D1: two boards, commit `602a5e55`,
quotability rule n ≥ 5 warm runs and, for SLM-OS, ≥ 3 boots) is reported in
full in [`archive/structural/docs-refresh-1.md`](archive/structural/docs-refresh-1.md).
Its harness is in [`../scripts/bench/`](../scripts/bench/), its raw data in
[`evidence/bench-2026-12/`](evidence/bench-2026-12/). How to run each verb is in [`tutorials/performance.md`](tutorials/performance.md).

This page absorbs the former `performance.md` and
`cross-platform-inference-bench.md`; both paths now hold a pointer here.

## Contents

1. [Common conditions](#common-conditions)
2. [Language-model inference](#language-model-inference)
3. [Kernel micro-benchmarks](#kernel-benchmarks)
4. [Comparing with Linux](#linux-comparison)
5. [CPU compute kernels](#cpu-compute-kernels)
6. [ONNX inference (MNIST)](#onnx-model-inference-mnist)
7. [Learned scheduling and eviction](#ai-scheduler-inference)
8. [Dynamic batching](#dynamic-batching-runtime-toggleable-mode)
9. [Boot time, image size, test suite](#boot-time-image-size-test-suite)

---

## Common conditions

- **Build.** `make kernel PLATFORM=<board> NET_SSHD=ON AI_WEIGHTS=real
  EVICTION_MODELS=ON`, Release (the default `BUILD_TYPE`). The Rust runtime's
  release profile is `opt-level = "z"`, optimised for size
  (`runtime/Cargo.toml`): every SLM-OS CPU-inference figure comes from a
  size-optimised runtime. GPU kernels are CUDA sources compiled ahead of time
  and are not affected.
- **Clocks.** Jetson: CPU 1728 MHz on every core, EMC 3199 MHz, GPU 1020 MHz,
  read with `cpu` and `clocks`. These equal Linux's fastest stock mode,
  MAXN_SUPER plus `jetson_clocks`. Since #39 SLM-OS runs at them only during
  inference; model loads get the CPU and EMC clocks at once and work that fills a
  CPU gets them after 0.5 to 1 s, so a benchmark sets them with `clocks fixed`
  first; that includes the scheduling and eviction policies on the GPU, which
  don't raise its clock. Pi 5: CPU 2400 MHz on Pi OS. SLM-OS leaves
  the Pi 5 at the firmware's setting, 1500 MHz when read with `mboxclk 3` on
  2026-12-19 ([evidence](evidence/neon-decode-1544/README.md)), except while an
  SLM prompt runs, when it asks for 2400 MHz
  ([CPU clock](pi5-baremetal-status.md#cpu-clock)). Anything else measured
  during a prompt runs at that clock too. SLM-OS rows here that say 2.4 GHz
  assumed the maximum and did not read it.
- **Cold boots for GPU benchmarks.** A GPU speed or energy benchmark runs on a cold
  power-on boot, not after a reset out of SD Linux, and sets the clocks with
  `clocks fixed` and reads them back with `clocks` before each series. Some boots
  after a warm reset decoded 3-10 % slower on jetson-nano-1; the cause is not known
  ([#1541](https://github.com/SLM-OS/SLM-Operating-System/issues/1541),
  [results](results.md#benchmark-from-cold-power-on-boots-only-1541)).
- **Cooling on the Pi 5.** A speed or energy figure states the cooling and the fan's
  state for both sides, as
  [`pi5-cpu-final/METHOD.md`](evidence/pi5-cpu-final/METHOD.md) does. pi-5-2 has an
  active cooler since 2026-12-24, pi-5-1 has none. Under SLM-OS the fan always runs at
  full speed, about 1 W at the wall
  ([#1859](https://github.com/SLM-OS/SLM-Operating-System/issues/1859)); Raspberry Pi OS
  as it comes keeps it off below 50 °C
  ([boards](lab-operations.md#raspberry-pi-5-boards)).
- **Boards.** jetson-nano-1 (Jetson Orin Nano Super developer kit, 8 GB),
  pi-5-2 (Raspberry Pi 5, 8 GB), and jetson-nano-2 (same kit) for the
  language-model GPU speeds. Each comparison is on one board.
- **Statistics.** Median of warm runs with [min-max] and n; the first run of
  each series is discarded. Figures below the quotability rule are marked
  **[below method]** in `results.md` and are observations only.

## Language-model inference

Figures: [`results.md`, "Language-model inference against Linux"](results.md#language-model-inference-against-linux-jetson)
and ["Other models, the CPU path and the Pi 5"](results.md#other-models-the-cpu-path-and-the-pi-5).

**SLM-OS.** The model is read from the NVMe ESP by the EFI stub at boot
(ADR 0002) and loaded with `slm load`; the session is
`slm launch 0 --ctx 4096 --sampler greedy --seed 1 --gpu on`; each run is
`slm reset 0` then `slm prompt 0 --raw --max 256 "<prompt>"`, driven over
telnet by `scripts/bench/slmos_shell.py`. TTFT and decode rate are the
kernel's own timestamps, printed on the prompt's last line; prefill rate and
plan bytes come from `slm stats --gpu`.

**Linux.** JetPack 6.2.1 on the same board. `scripts/bench/jetson-linux-llm.sh`
runs llama.cpp `1579b025` (CUDA 12.6) as `llama-server` with 4 threads and
default batch and flash-attention settings, `llama-bench` (no server), and
Ollama 0.40.21. `scripts/bench/llm_http_bench.py` sends the requests; TTFT on
the Linux side is HTTP wall time from request to first streamed token.

**What makes the two sides comparable:** the same GGUF file (sha256 in the
manifests), the same prompts with matching token counts, greedy decoding, the
same 256-token cap and 4096 context, and identical clocks.
**What does not match:** TTFT is an in-kernel stamp on SLM-OS and HTTP wall
time on Linux, which works against Linux (by 1 to 7 ms with llama-server and 4 to
16 ms with Ollama, plus up to 1 ms because SLM-OS cuts its stamp to whole
milliseconds). A TTFT lead of SLM-OS is therefore claimed only if its median plus
1 ms is at least 1.5 % below the server's own prompt time; Ollama keeps a prompt cache
that no option disables, so each timed Ollama request followed an unload and a
one-token warm-up; and the Linux runtimes ran stock settings, not tuned ones.

**Output agreement.** `scripts/bench/agree.py` compares each greedy output
token by token with `llama-server`'s, which also recorded the top-2
log-probabilities, and reports the margin at the first divergence. On the
board, `slm outcheck <handle>` compares the GPU program's 16 greedy tokens
with SLM-OS's own CPU path, and `slm gpu opcheck <handle>` checks each GPU
operator against an exact reference.

**Two models have GPU results,** Qwen2.5-1.5B and Llama-3.2-1B. Both were
measured on jetson-nano-2 on 2026-12-24, over five cold boots per side
([`results.md`](results.md#language-model-inference-against-linux-jetson);
[method](evidence/ttft-1744/final/METHOD.md), [log](evidence/ttft-1744/final/LOG.md)).
A Linux control boot between the SLM-OS boots checks that the board still reads the
same; when it is off by more than the limits of the claims, Linux is measured again
beside SLM-OS, as happened here. A Linux boot during which the board's over-current
counter goes up is void and replaced; SLM-OS cannot read that counter. SLM-OS computes
prompts in groups of 64 tokens and the main prompt lengths are multiples of 64, except
Llama's 66, so the first token was also measured at 22 lengths, over two boots per side
([method](evidence/ttft-1744/final/METHOD-lengths.md)). The figures
replace those of 2026-12-23 ([raw data](evidence/gpu-speed-1488/README.md)), D1's Qwen
figures and the Llama figures of 2026-12-08; only the Llama ones of 2026-12-08 came from
warm resets. D1's own
Llama GPU captures predate the fix of
[#1431](https://github.com/SLM-OS/SLM-Operating-System/issues/1431) and support no
claim. SmolLM2-135M has no GPU program (its hidden size, 576, is not a
multiple of 256), so `--gpu auto` runs it on the CPU.

The GPU program's own engineering measurements (kernel choices, the
tensor-core GQA change, channel recovery) are in
[`design/slm-gpu-program.md`](design/slm-gpu-program.md).

<a id="kernel-micro-benchmarks"></a>
## Kernel Benchmarks

Figures, with their Linux counterparts:
[`results.md`, "Kernel micro-benchmarks"](results.md#kernel-micro-benchmarks).
Context-switch history per change:
[`perf/context-switch.md`](perf/context-switch.md).

These four verbs were rewritten in #1394 (#1417, 2026-12-06). Until then
`bench context` timed a `schedule()` call that did not switch, `bench irq`
timed 20 `yield()` calls with no interrupt in the timed path, `bench ipc` had
one task send to and receive from its own queue with IRQs masked, and
`bench shared` touched one byte per 64-byte line while counting all 4096 bytes
of each pass (and its MiB/s were relabelled GB/s). Every figure from before
#1394, including the former 77 ns, 1,600 ns and 1.858 µs "context switch"
figures and the 45-88 "GB/s" buffer figures, is withdrawn. The first runs of
the fixed verbs are in [`evidence/bench-1394/`](evidence/bench-1394/).

Counter resolution: 32 ns on Jetson (31.25 MHz), 18.5 ns on Pi 5 (54 MHz).

### Context Switch Latency (`bench context`)

Two `TASK_PRIORITY_HIGH` kernel tasks pinned to one CPU (CPU 1 by default)
hand the CPU to each other with `yield()`. One sample is one task-to-task
switch, from one task's call to `yield()` to the other task's resumption; 1000
samples per run. The verb checks the CPU's `switch_to` count against the
samples. Kernel tasks share one address space, so no page-table switch is
involved.

### Timer Tick Latency (`bench irq`)

Lateness of the 100 Hz timer tick: the time from the tick's programmed
deadline (CNTHP_CVAL on Pi 5 and Jetson, CNTP_CVAL elsewhere on ARM64, the
LAPIC count on x86-64) to the first instruction of the timer handler, read in
the handler. 200 ticks per run. The sampled CPU is idle in WFI, so this is the
idle-wake case. There is no Linux counterpart.

### IPC Round Trip (`bench ipc`)

Task A sends an 8-byte message to task B's queue and blocks on its reply
queue; B blocks on its queue and echoes. One sample is one round trip: two
copied messages (`msg_send` copies, `kernel/ipc/ipc.c`) and two blocking
receives. `same` places both tasks on CPU 1, `cross` places B on CPU 2.

The cross-CPU figures in this document were measured when the wake dominated
the round trip: a receiver's CPU idle in WFI did not wake on the SEV that
`smp_notify_cpu` sent then, and noticed the message at its next 10 ms tick
([#1396](https://github.com/SLM-OS/SLM-Operating-System/issues/1396)).
`smp_notify_cpu` has since been changed to send an interrupt (SGI) that ends
WFI. The comparison has not been re-run, so no cross-CPU claim is made.

### User-mode System Call and Round Trip (`ubench`)

Only in ARM64 images built with `USER_BENCH=ON`
(`make kernel PLATFORM=RASPI5 USER_BENCH=ON`); default images have neither the
command nor its system calls. It measures what the user-mode services of
[ADR 0019](adr/0019-user-mode-isolation.md) will pay for a call
([#1673](https://github.com/SLM-OS/SLM-Operating-System/issues/1673)). Since
stage 1 part (a) its calls go through the kernel's own entry and copy code: the
EL0 vectors clear the branch history for every call, and the bench handlers
copy with `copy_from_user()` and `copy_to_user()`
([security.md](security.md#user-memory-and-speculation)). Before that the bench
carried a model of those steps; the figures of that model are kept below.

```
ubench                                        all of it
ubench syscall [cpu] [calls per batch]        default CPU 1, 1000 calls, 200 batches
ubench ipc [same|cross] [round-trips] [bytes] default same, 1000, and 8, 64 and 256 bytes
```

`same` runs both tasks on CPU 1, `cross` the server on CPU 2, as `bench ipc` does.

**What decides stage 1's stop rule.** These means, marked `[stop rule]` in the
output, must all be within their limit on both boards:

| Figure | Lines | Limit |
|---|---|---|
| System call | `+ handle, 16 bytes in` and `+ handle, 256 bytes in` | 0.6 µs (600 ns) |
| Round trip, `same` | `receive + reply` at 8, 64 and 256 bytes | 4 µs (4000 ns) |

*Clock condition.* On a Jetson the figures count only under `clocks fixed`, with
`clocks` read before and after (see [Common conditions](#common-conditions)). The
Pi 5 has no such mode: its figures count at its idle clock, 1500 MHz, which
`runs at` in the output has to confirm. The other lines are there to compare
and decide nothing.

**System call.** An EL0 task makes the calls in batches; the kernel reads the
counter in one call before and one call after each batch.

| Line | What one call does |
|---|---|
| `null` | Enters the kernel through the EL0 vector, which runs the loop Linux runs on kernel entry (24 rounds on Cortex-A76, 32 on Cortex-A78AE, `dsb nsh`, `isb`), is dispatched with a masked call number and returns |
| `+ handle, 16 bytes in` | The same, plus a check of the calling task, a handle lookup (bounds, index mask, generation, type, right) and a 16-byte `copy_from_user()` (range check, `LDTR`) |
| `+ handle, 256 bytes in` | The same with 256 bytes |
| `SYS_YIELD, none ready` | Today's yield when no other task is ready |

The timed period holds the calls plus one stamping call, so the figure is high
by at most the printed `stamping +` value: the median of 16 empty batches
divided by the calls per batch. Timer interrupts are not masked and count.

**Round trip.** The client's `call` sends a request and waits for the reply in
one system call. A round trip is two messages through the kernel's queues
(`msg_send`, `msg_recv`), on one CPU at least two task switches with a change of
user page table, and the system calls:

| Line | The server's calls | System calls per trip |
|---|---|---|
| `receive + reply` | `receive` and `reply`, as ADR 0019 (3.3) plans them | 3 |
| `reply_wait` | both in one call: what combining them would save | 2 |

Every call clears the branch history on entry, looks up a handle and copies
with `copy_from_user()` / `copy_to_user()`. The lines without those steps
(`+ branch history cleared` as a separate line, and `reply_wait, plain`) went
when the steps moved into the kernel's entry path: no call can skip them now.
With `receive + reply` the client can run between the
server's two calls; its next request then waits in the queue. Each sample
is the time from one `call` entry to the next, so it includes the two programs
filling and checking the payload, and one counter read. The error of a single
sample is one counter period (printed); the mean is taken over the whole run
and does not carry it. The first 32 round trips are not counted.

A run prints `FAILED` and no figure if a call returned a wrong value, if a
count differs from the number of calls made, if either program saw a wrong
payload, if a task made a call on another CPU than the stated one, or if two
tasks on one CPU were not both switched in once per round trip.

The build of every ARM64 image fails if an instruction sequence is missing in
the linked image (`scripts/check-ubench-code.py`,
[testing.md](testing.md#user-copies-pan-and-speculation-set-up-1673)): the
history loop in an EL0 vector, the index mask in the system-call dispatcher, or
`LDTR`/`STTR` in the copy routines. In a `USER_BENCH=ON` image the same check
covers the bench dispatcher's mask and each bench handler's handle mask and
call to the copy routines. It looks at the code only.

The boot tests run `ubench` and compare every line with a figure with the run made for
it, using numbers written out in the test:

- the system calls each program made, by number, and the CPUs it made them on;
- the rounds of the vectors' history loop, the handle lookups, and the bytes copied
  in and out;
- the calls between the two time stamps of each batch: all of them in a timed batch,
  none in an empty one; and between the first and the last stamp of the round trips;
- the mean, minimum, median, p99, maximum and stamping error, worked out again from
  the time stamps, and the verdict on the whole mean;
- how often each task was switched in, and that `SYS_YIELD` did not switch to another
  task;
- that a run on another CPU than stated prints `FAILED`, no figure and no verdict.

The counters exist in test kernels only. The clock speed in the `runs at` line is not
compared.

**Results with the real copy routines**, 2026-12-27, commit `56eec80eb` (the
final code of part (a)): three cold boots per board, one `ubench` per boot, range
of the three boot means; jetson-nano-1 with `clocks fixed` (1728 MHz on every
core, read before and after each run, 0 clock changes) and pi-5-2 at 1500 MHz
([every line, the earlier rounds and the captures](evidence/user-copies-1673/README.md#ubench-system-call-and-round-trip-final-rounds)):

| Figure | Jetson | Pi 5 | Limit | Planning value (ADR 0019) |
|---|---|---|---|---|
| System call, 16 bytes | 0.162 µs | 0.425 µs | 0.6 µs | 0.4 µs |
| System call, 256 bytes | 0.166 to 0.167 µs | 0.438 to 0.447 µs | 0.6 µs | 0.4 µs |
| Round trip, one CPU, 8 bytes | 1.430 to 1.464 µs | 2.430 to 2.439 µs | 4 µs | 2.7 µs |
| Round trip, one CPU, 64 bytes | 1.597 to 1.605 µs | 2.718 to 2.729 µs | 4 µs | 2.7 µs |
| Round trip, one CPU, 256 bytes | 2.151 to 2.181 µs | 3.641 to 3.703 µs | 4 µs | 3.6 µs |
| Round trip, two CPUs, 8 / 64 / 256 bytes | 2.78 / 3.05 / 3.77 µs | 4.09 / 4.41 / 5.55 µs | none | 4.4 µs (to 64 bytes), 5.6 µs |

The two-CPU cells are the middle boot of the three. The same measurement on the
merge before it (`a224899e3`, jetson-nano-2 and pi-5-2) and on `35c9c2625`
(jetson-nano-1 and pi-5-2) is in the evidence page; the figures agree within
0.07 µs.

**Stop rule: met.** Every deciding figure is within its limit and more than 5 %
below it. The nearest is the Pi 5's round trip with 256 bytes, 7.4 to 9.0 %
under 4 µs (97 to 159 ns under the 5 % line of 3.8 µs).

**Planning values: the Pi 5 exceeds them.** The limits are not ADR 0019's
planning values. The Pi 5's system call (0.425 to 0.447 µs against 0.4 µs), its
one-CPU round trips with 64 bytes (2.72 to 2.73 µs against 2.7 µs) and with
256 bytes (3.64 to 3.70 µs against 3.6 µs), and on two boots of three its
two-CPU round trip with 64 bytes (4.39 to 4.41 µs against 4.4 µs) are above
them; the two-CPU round trip with 256 bytes is within its value. The Jetson is
under every planning value. Whether the costs the ADR derives from the planning
values stand is with the owner; the ADR carries a dated note with these figures
and is otherwise unchanged.

Against the model below, the Pi 5's round trip with 256 bytes is 0.11 to 0.17 µs
higher and its system call 0.06 to 0.07 µs higher; the Jetson's figures are within
0.07 µs of the model's. No cause is claimed for the Pi 5 difference: the two
series are builds of different code, with three boots here and five there.

**Results of the model**, 2026-12-25: means of 5 cold boots, commit `ed0d32524`, jetson-nano-1
with `clocks fixed` (1728 MHz) and pi-5-2 at 1500 MHz
([all lines, spread and captures](evidence/user-bench-1673/README.md)):

| Figure | Jetson | Pi 5 | Limit |
|---|---|---|---|
| System call, 16 / 256 bytes | 0.160 / 0.168 µs | 0.359 / 0.375 µs | 0.6 µs |
| Round trip, one CPU, 8 / 64 / 256 bytes | 1.40 / 1.58 / 2.14 µs | 2.25 / 2.56 / 3.53 µs | 4 µs |
| Round trip, two CPUs, 8 / 64 / 256 bytes | 2.83 / 3.10 / 3.75 µs | 4.03 / 4.35 / 5.50 µs | none |

**Verdict of the model (2026-12-25), kept as written then: stage 1's stop rule is not hit, with the Jetson at `clocks fixed`.** Every
deciding figure is then within its limit on both boards. At the Jetson's idle clocks
one is not (below). The tightest of the figures that count is the Pi 5's round trip
with 256 bytes. It has 0.47 µs left, about 0.16 µs for each of its three system calls,
and the steps listed next still have to fit into that.

That verdict was decided on a model of stage 1's calls. The copy routines and the entry
path are real since part (a) and are measured above; with them the Pi 5's round trip
with 256 bytes has 0.30 to 0.36 µs left on `56eec80eb`. Handles, the `call` / `receive` / `reply`
calls and their limits come with part (c) and are measured again then.

**The earlier measurement**, 2026-12-23, commit `417febf3a`, also 5 cold boots per
board. The verdict was the same:

| Figure | Jetson | Pi 5 |
|---|---|---|
| System call, 16 / 256 bytes | 0.165 / 0.173 µs | 0.365 / 0.374 µs |
| Round trip, one CPU, 8 / 64 / 256 bytes | 1.39 / 1.55 / 2.12 µs | 2.32 / 2.62 / 3.57 µs |
| Round trip, two CPUs, 8 / 64 / 256 bytes | 2.85 / 3.11 / 3.75 µs | 4.03 / 4.36 / 5.51 µs |

From it to the results above, `receive + reply` on one CPU takes 0.7 to 1.6 % longer on
the Jetson and 1.1 to 3.0 % less on the Pi 5. The Jetson's hardened system calls take
about 3 % less; the Pi 5's take 1.6 % less with 16 bytes and 0.1 % more with 256. The
round trips across two CPUs are within 0.7 % on both boards. No cause is claimed: the
two are builds of different code, code layout alone moves such figures, and pi-5-2 had
an active cooler in the later series only. `SYS_YIELD` varies widely between boots on
the Jetson in both series (236 to 367 ns, then 178 to 368 ns).

**At the Jetson's idle clocks the limit does not hold for 256 bytes.** One run on one
boot at `417febf3a`, not repeated since, in `auto` mode at CPU 729 MHz and EMC 204 MHz ([captures](evidence/user-bench-1673/README.md#one-run-at-the-jetsons-idle-clocks)):

| Figure | Idle clocks | Limit | |
|---|---|---|---|
| System call, 16 / 256 bytes | 0.396 / 0.417 µs | 0.6 µs | within |
| Round trip, one CPU, 8 / 64 bytes | 3.33 / 3.70 µs | 4 µs | within |
| Round trip, one CPU, 256 bytes | **5.06 µs** | 4 µs | **over** |
| Round trip, two CPUs, 8 / 64 / 256 bytes | 6.09 / 6.74 / 8.22 µs | none | |

The verdict stands on the `clocks fixed` figures by the project owner's decision
(2026-12-23). The clock governor raises the CPU clock when a CPU is busy: at least
90 % loaded for 500 ms, so 0.5 to 1 s after the work starts
([clocks](shell.md#clocks-jetson)). It did not raise it during this run, which took
under a second. A short burst, or work that leaves the CPU partly idle, therefore
runs at the slower speed.

**What the hardened calls leave out.** Stage 1's calls will do more, so the
figures are a lower bound:

- PAN, and a fixup for a fault on an unmapped user address;
- speculative store bypass, if the output shows it `ALLOWED` in the kernel: ADR
  0019 keeps it off there. It was off in all twenty boots of the two series. The output gives
  `PSTATE.SSBS` for the kernel and for EL0. Neither board core can read the bit
  directly, so the kernel's value is `SCTLR_ELx.DSSBS`, which each exception entry
  copies into it;
- a reference on the object behind the handle, against a concurrent `close`;
- a quota check, and a check for a pending kill on the way back to EL0;
- matching a reply to the client that asked: the bench has one client.

The caller and CPU checks are the bench's own and cost a little that stage 1's
calls may not. The queue copies messages byte by byte, which shows at 256 bytes.

### Shared Buffer Throughput (`bench shared`)

A buffer (4 KiB by default) written then read in full with 64-bit accesses,
1000 passes each; every byte counts once. At 4 KiB the buffer stays in L1, so
this is the cache's bandwidth, not DRAM's.

### Other kernel verbs

- `bench gpu` (Jetson): GPU buffer allocation, clean, invalidate and free on a
  4 KiB buffer, with a data-integrity check.
- `bench isolate`: isolates a CPU from SPI routing, dispatches tasks to the
  rest, and checks none reached the isolated CPU.
- `bench smp`: dispatches a task to each online CPU and checks each completes.
  The CPU it reports each task ran on is not reliable
  ([#1200](https://github.com/SLM-OS/SLM-Operating-System/issues/1200)).
- `bench stealing`: 16 tasks queued to CPU 1, counting how many other CPUs
  steal; figures in [`results.md`, "Work stealing"](results.md#work-stealing).

<a id="linux-comparison"></a>
## Linux Comparison

How each comparison with Linux in `results.md` was made, and what it supports.
The former table on this page (context switch "177x faster", IPC "263x
faster", a 4.6x smaller kernel binary, all against an undocumented April 2026
Linux run) is withdrawn: the SLM-OS side came from benchmarks that did not
measure what they were named after, and the Linux side had no recorded method.

| Comparison | SLM-OS side | Linux side | Same thing? |
|---|---|---|---|
| Language-model decode and TTFT | GPU program, kernel timestamps | llama.cpp CUDA (`llama-server`, `llama-bench`) and Ollama, stock settings, HTTP timing | Same model file, prompts, sampling and clocks; TTFT is timed differently (see above) |
| Kernel micro-benchmarks | `bench` verbs, kernel tasks | `scripts/bench/linux-kbench.c`, root, SCHED_FIFO, same counter (CNTVCT), same iteration counts, one sample per event | Partly: see below |
| Boot time | labctl `boot_test` duration, power-on to the console prompt; power-on to first network connection | the same two methods; JetPack's console target is `login:` | Same method; the Jetson pair is not storage-matched (NVMe against SD card) |
| Network throughput | iperf3 server on SLM-OS | iperf3 on Linux, same client | Same method; Jetson on the same USB adapter on both sides |
| MNIST | `model bench mnist 200`, single-threaded CPU ONNX engine | ONNX Runtime, one thread and its default thread count, same model | Same model; different engines |

**Kernel micro-benchmarks.** SLM-OS's benchmark tasks are kernel tasks that
switch without a system call, while Linux's are user threads that pay
system-call entry and exit, so every SLM-OS-to-Linux ratio in that table
compares "an SLM-OS kernel-task switch" with "a Linux user-thread yield"
and favours SLM-OS by construction. It is the relevant comparison for an OS
that runs its workloads as kernel tasks, not a statement that the same
scheduler work costs less. The IPC rows also compare a message queue with a
pipe. The buffer row is the one like-for-like comparison.

**What the data supports, and why.** There is no general "SLM-OS is faster
than Linux" result. What `results.md` supports:

- **Language-model decode is faster** on the Jetson at identical clocks. The
  design behind it is recorded in ADRs, not attributed by the campaign: the
  whole forward pass is one GPU program built once per session and submitted
  per token ([ADR 0003](adr/0003-slm-gpu-graph.md)), with FP16 activations
  ([ADR 0004](adr/0004-fp16-activations.md)) and decode bound by memory
  bandwidth ([ADR 0005](adr/0005-dod6-decode-bandwidth.md)).
- **Time to first token is shorter than llama.cpp's** at all 22 prompt lengths measured on
  Qwen and at 19 of 22 on Llama (two boots per side). At 66 and 80 tokens on Llama llama.cpp is ahead (41.4
  against 44 ms at 66). Against Ollama three lengths per model were measured; SLM-OS leads
  at all but Llama's 66 tokens, where nothing is claimed.
- **The CPU inference paths are much slower** than llama.cpp and ONNX Runtime
  (single-threaded, size-optimised, no tuned BLAS).
- **Kernel-task switches and same-CPU round trips are shorter** than the Linux
  user-thread equivalents, with the caveat above. **Cross-CPU round trips were
  measured with a known defect** (#1396: a wake waited for the other CPU's
  next timer tick). Wakes have since been sent as an interrupt; the
  comparison has not been re-run.
- **Networking:** on the same USB adapter, TCP is 5-6 % slower than Linux and
  UDP from the board 10 % faster; SLM-OS's Pi 5 Ethernet does not carry bulk
  traffic ([#1425](https://github.com/SLM-OS/SLM-Operating-System/issues/1425)).

**What SLM-OS gives up.** Models, drivers and the shell run in kernel mode;
user/kernel separation is planned
([#29](https://github.com/SLM-OS/SLM-Operating-System/issues/29)). SLM-OS has a
small EL0 system-call interface (`kernel/include/syscall.h`) for loaded ELF
programs, but its workloads do not use it. It has no POSIX API, no
multi-user model, and every driver is written for the project.

## CPU compute kernels

| Verb | Rust FFI | What it runs |
|---|---|---|
| `bench matmul [iters]` | `rust_matmul_bench_fp32` | 128×128×128 FP32 matmul (4.19 MFLOP per call) |
| `bench conv [iters]` | `rust_conv_bench_fp32` | 1×4×28×28 Conv2D, 8×4×3×3 kernel, pad 1, stride 1 (about 451 kFLOP per call), through im2col and the matmul kernel |
| `bench quant [iters]` | FP32, FP16 and INT8 matmuls at 128×128×128 | FP16 dequantizes B row by row into FP32 before the same tile loop, so it is slower than FP32; INT8 reports GOPS |

All three are single-threaded NEON on ARM64 (SSE2 C kernels on x86-64,
`kernel/arch/x86_64/sse_kernels.c`). `bench conv` prints `MFLOPS` for a value
that is in GFLOPS
([#1354](https://github.com/SLM-OS/SLM-Operating-System/issues/1354)).

D1 ran these once on each of two Jetson boots (report §9, **[below method]**);
they are not in `results.md` and are not quoted here. They have not been
measured on the Pi 5 or on x86-64 hardware.

## ONNX Model Inference (MNIST)

Figures: [`results.md`, "Other models, the CPU path and the Pi 5"](results.md#other-models-the-cpu-path-and-the-pi-5)
(MNIST row). The built-in MNIST classifier: 26 KB ONNX file, about 6,000
parameters, 12 operator nodes (2 Conv, 2 MaxPool, 1 MatMul, 2 Relu, 2 Reshape,
3 Add), loaded with `rust_model_load_builtin_mnist()`. `model bench mnist 200`
times 200 inferences on the single-threaded CPU engine. ONNX Runtime ran the
same model with one thread and with its default thread count
(`ort-mnist.txt` in the Linux manifests).

D1 found the Pi 5 MNIST figure (3537 µs, [below method]) slower than the
Jetson's (1970 µs), which is not explained yet. It also does not match the
engineering history below, where pi-5-2 measured 483 µs in May 2026 after
#56: either the Pi 5 path regressed since then or the two runs differ in a way
not recorded. Until that is investigated, the 483 µs figure describes the
#56 change only, not the current tree.

### Per-operator Profile (#56) — engineering history

The per-operator profiler in `runtime/src/inference/engine.rs` wraps every
`execute_node` dispatch in counter timestamps and accumulates counts and
latencies per operator type (`model profile on|show|reset`). It covers the CPU
path only: GPU-served operators and the Jetson MNIST GPU fast path
(`gpu use inference on`) bypass it, so profile with the fast path off.

All rows here: pi-5-2, Cortex-A76 at 2.4 GHz, Release build,
`model bench mnist 200`, May 2026 (before EL2 + VHE on the Pi 5, hardware-tick
preemption and the coherency rework; no image hash recorded).

**Baseline (before #56, row × scalar `simd_fma_row` inner kernel):**

| Op | Calls | Avg | Min | Max |
|----|-------|-----|-----|-----|
| Conv | 400 | **1,433 µs** | 1,048 µs | 1,818 µs |
| MatMul | 200 | 22 µs | 22 µs | 24 µs |
| Relu | 400 | 19 µs | 7 µs | 31 µs |
| MaxPool | 400 | 15 µs | 6 µs | 24 µs |
| Add | 600 | 9 µs | 2 µs | 21 µs |
| Reshape | 400 | 1 µs | 1 µs | 2 µs |

About 2,985 µs of operator time per inference, 3,011 µs per inference in the
bench; Conv was about 95 % of it.

**After PR 2 (4×4 NEON outer-product micro-kernel):** Conv 169 µs average
(8.5 times faster), every other operator unchanged; end to end 3,011 µs to
483 µs (6.23 times). Only Conv gains, because conv2d → im2col → `matmul_tiled`
is the only operator on the tiled path; small fully-connected matmuls take the
non-tiled `matmul_simd`. The 4×4 kernel (`matmul_4x4_kernel_neon`) keeps the C
accumulator block in 4 NEON registers across the K sweep, issuing 4 FMAs per
`vld1q_f32(B)` plus 4 `vdupq_n_f32(A)`, and so drops the per-K-step C load and
store of the row × scalar form.

**After PR 3 (software prefetch hints):**

PR 3 added `prfm pldl1keep` hints to `matmul_tiled`. Two sites were tried:

1. **Tile-level A-row prefetch**, issued once per 4-row group ahead of the
   next block's first call into `matmul_4x4_kernel_neon` (kept).
2. **In-kernel B-row prefetch**, 8 K-steps ahead of the consuming
   `vld1q_f32(B)` (reverted).

| Op | Avg | Δ vs PR 2 |
|----|-----|-----------|
| Conv | 170 µs | +0.6 % (jitter) |
| End-to-end MNIST | 486 µs | +0.6 % (jitter) |

The in-kernel B prefetch measured 3 % slower (483 → 500 µs): the prefetch
address arithmetic added an integer multiply and a compare per K iteration
that the A76's hardware prefetcher already covered, and the tile working set
(about 12 KB) fits the 64 KB L1D. Software prefetch is a net no-op on the A76.
The `prefetch_l1_read` helper and the tile-level hook stay because the A78AE
has a different prefetcher and a wider micro-kernel would have more arithmetic
per cache line.

### PMU columns (#60, #871)

`model profile show` adds three PMU-derived columns when the PMU is enabled on
the calling CPU (blank on QEMU, where event counters are not modelled):

- **L1D%**: `cache_misses / cache_references × 100`;
- **IPC**: `instructions_retired / cycles`;
- **mispred%**: `branch_mispredictions / instructions_retired × 100`.

Integer division prints a rate below 1 % as 0. Captured profiles (pi-5-2 and
jetson-nano-1 in May 2026, jetson-nano-2 on 2026-12-04, raw capture
`~/slmos-ref/derivatives/sunset-3/P6/g/g07-mnist-profile.txt`) agree on the
shape: Conv2D is about 95 % of inference on both cores, L1D miss rates stay
below 1 % on every operator (the working set fits L1 after warm-up, so MNIST
is compute-bound), and the A78AE retires more instructions per cycle on Conv
than the A76 but runs at a lower clock. The Pi 5 PMU capture used a build from
before #56's micro-kernel (its Conv average equals the pre-#56 baseline), so
the two cores' absolute Conv times are not comparable from those captures.

### Model memory utilisation

The MNIST model's weights (about 24 KB) take one 2 MB weight-pool block, and
its workspace one 2 MB block. The 2 MB granularity wastes most of a block on
small models; a sub-block allocator would improve density for many small
models.

<a id="ai-scheduler-inference"></a>
## AI Scheduler Inference

Figures: [`results.md`, "Learned kernel policies"](results.md#learned-kernel-policies),
which also lists the model sizes in the D1 image. Trained models are compiled
in only with `AI_WEIGHTS=real EVICTION_MODELS=ON`; default builds carry
synthetic scheduler weights (`AI_WEIGHTS ?= synthetic`) and no eviction models.
No trained PPO weights exist.

Scheduler policies, all runtime-selectable (`docs/scheduler.md`):

| Policy | Source | Form | Decision |
|---|---|---|---|
| `heuristic` | built in | — | round robin plus deadline pressure |
| `ai_mlp` | `slm-os-scheduler-ai` MLP, 108 → 256 → 256 → 128 → 42 | weights compiled in from C sources | argmax over 42 actions; can run on the Jetson GPU (`gpu use sched on`) |
| `ai_ppo` | PPO actor, same shape | synthetic weights only | argmax over 42 actions |
| `ai_xgb` | XGBoost cascade (`core`, `priority`, `preempt` classifiers) | runtime blob (`.smb`), never in the image | cascade of three classifiers |
| `ai_hailo` | the MLP compiled for the Hailo-8L | HEF | [shelved](hailo.md) |

The MLP's C weight sources are about 3 MB of text; the weights themselves are
132,010 FP32 parameters (528,040 bytes, `results.md`).

**Decision latency** (`bench sched-policy`, inference-only mode, 1000
decisions) is the per-decision cost of the policy alone. D1 timed `ai_mlp` on
the CPU; the bench has no latency mode for the heuristic or `ai_ppo`, and the
GPU-backed `ai_mlp` was timed over one dispatch only. Engineering history:
the original target was under 50 µs on the Pi 5's Cortex-A76, met in April
2026 at 41.9 µs (no image hash recorded); D1's figure is in `results.md`.

### AI vs Heuristic Scheduler Comparison

`bench sched-policy --workload <name> [--policy <p> | --all]` drives a task mix
through `scheduler_add_task`, so the active policy's `assign_cpu` runs, and
reports per policy: tasks done, deadline tasks, deadline-miss %, completion
p50 / p99 / max, the coefficient of variation of completed tasks across CPUs
(`CPU-cov`, lower is more balanced) and throughput. Workloads are static
templates in `kernel/sched/ai/workloads.c`:

| Workload | Tasks | Purpose |
|---|---|---|
| `mixed` | 24 | short tight-deadline plus long no-deadline tasks; closest to the training set |
| `deadline-heavy` | 24 | every task has a tight deadline |
| `latency-sensitive` | 24 | very short tasks, very tight deadlines |
| `cpu-bound` | 16 | long tasks, no deadlines; outside the training distribution |

**This harness cannot rank the policies on deadline misses.** In D1 nearly
every cell spans most of 0-100 % run to run, on both boards, and the spread
exceeds every difference between medians (`results.md`). Two earlier findings
explain part of it and still apply:

- timing noise dominates single runs (a May 2026 multi-run probe on pi-5-2
  found every policy spanning about 25-100 % on `mixed` and `deadline-heavy`);
- `--all` runs the policies back to back, so each inherits the previous one's
  scheduler state, which produced tight but spurious clusters that did not
  reproduce standalone.

A quality harness that could separate the policies needs standalone runs from
idle with many more deadline tasks and dispatch rounds. Earlier result tables
(May 2026 kexec boots, and two tables from before #1069, when the policies'
priority actions had no effect and only CPU placement differed) are
superseded by D1 and remain in git history.

**Priority actions (#1069).** Before #1069 the AI policies' priority output
was overwritten on enqueue, and the kernel decoded it with the wrong sign
convention; since #1069 it applies as trained, and `sched ai-prio off` restores
placement-only mode. The `preempt` bit is still not acted on
([#1077](https://github.com/SLM-OS/SLM-Operating-System/issues/1077)).

**Build select:**

```
make kernel PLATFORM=RASPI5                               # synthetic MLP/PPO weights
make kernel PLATFORM=RASPI5 AI_WEIGHTS=real               # SLM-OS-fine-tuned MLP (needs scripts/import_ai_weights.sh --include-real)
make kernel PLATFORM=RASPI5 AI_WEIGHTS=real EVICTION_MODELS=ON   # as measured in D1
```

The same C symbols ship in `ai_weights_mlp.c` and `ai_weights_mlp_real.c`, and
CMake compiles exactly one, so the weight set is a build-time choice.

### XGBoost cascade workflow

The cascade is loaded at run time; nothing is embedded in the image:

```
# Sibling repo: emit the blob
$ python scripts/export_models.py --model xgboost --platform jetson_orin_nano

-- In the SLM-OS Lua shell (bindings in kernel/src/lua_slm.c):
slm.sched_model_load("xgboost", "/sd/xgb_sched.smb")
slm.sched_model_activate("xgboost")
slm.sched_set_policy("ai_xgb")
```

The cascade was trained on a 6-core action space; on the 4-core Pi 5
`ai_xgb_assign_cpu` clamps the core by modulo with a one-time WARN. In D1,
`bench sched-policy` reported no XGBoost cascade staged on the measured
image, so what `ai_xgb` executed there was not established (`results.md`).

#### Bit-equality verification (`bench xgb-equiv`)

The exporter writes two corpus files beside `xgb_sched.smb`:
`test_vectors_xgb.bin` (1000 × 108 f32 states) and `expected_actions_xgb.bin`
(1000 × 3 i32 `(core, priority, preempt)` triples from Python's
`TripleClassifier.predict`).

```
bench xgb-equiv 0:/slmstore/test_vectors_xgb.bin 0:/slmstore/expected_actions_xgb.bin
```

The verb runs `rust_sched_xgb_predict` on each state and compares the triple,
printing a pass/fail summary and the first mismatch; it exits 1 on any
mismatch. It exists because the on-device walker re-implements XGBoost
inference in `no_std` Rust. Engineering history: on pi-5-2 in May 2026 it
first found 23 of 1000 matching (the walker handled only the multiclass tree
layout, so the binary `priority` and `preempt` classifiers came out as noise);
after the fix in #939 (closing #920) it reported `1000/1000 match  PASS`.
Bit-equality has not been re-checked on the current UEFI-direct image.

#### Eviction equivalence verification (`bench xgb-equiv-evict`)

The eviction counterpart (#932). The `slm-os-page-eviction` exporter writes
`evict.smb` with `test_vectors_xgb_evict.bin` (N × 27 f32 features) and
`expected_evict.bin` (N × f32 sigmoid scores from `booster.predict()`):

```
eviction model load xgboost 0:/slmstore/evict.smb
eviction model activate xgboost
bench xgb-equiv-evict 0:/slmstore/test_vectors_xgb_evict.bin 0:/slmstore/expected_evict.bin
```

- The output is a continuous score, so each vector is compared within an
  absolute tolerance of 1e-4: above f32 sigmoid round-trip noise (about 1e-6),
  below what a structural bug would produce (0.01 or more).
- The FFI (`rust_eviction_xgb_predict_compare`) takes the expected value and
  tolerance as raw IEEE-754 bit patterns, so `shell_sys.c` (built with
  `-mgeneral-regs-only`) never materialises an `f32`; mismatches print hex
  patterns.
- `rust_eviction_run_tests` runs the same FFI path on a Rust-built toy model in
  `make test`, so plumbing regressions are caught without a hardware blob.

Engineering history: pi-5-2, 2026-05-17, 1000 of 1000 vectors matched at
about 1.41 ms per inference (a 200-tree walk in software plus a blob re-parse
on every FFI call). Not re-checked on the current image.

### Eviction quality

`bench eviction-e2e` replays SLM-OS's eight embedded synthetic traces through
every eviction policy and reports fault %; the host simulator
`slm-os-page-sim` adds the offline optimum (Bélády). Figures and their limits
(synthetic traces built by the same project that trained the models; a
trivial policy matches most of the learned gain; the MLP fails out of
distribution) are in
[`results.md`, "Eviction quality"](results.md#eviction-quality). Method detail:
`docs/eviction.md`.

`bench eviction-decide [--cands N] [--iters N] [--policy p] [--file f]`
measures what a decision costs against what it can save. It reports each
policy's per-decision `select_victim` latency (p50, p99, mean, min, max over
20,000 decisions after 1,000 warm-up, 64 candidates by default, on 16 fixed
candidate lists with the feature inputs pinned). It also reports the cost of
filling one 2 MB model_mem block: a copy from RAM, and with `--file` a 2 MB
read from that file at 32 offsets. Every latency sample includes one pair of
clock reads (printed as the timer floor). The verb was added for
eviction-review-1 (`docs/archive/structural/eviction-review-1.md`), where the
break-even analysis lives.

`bench eviction-e2e --counts` prints exact fault counts instead of rounded
percentages; use it when two runs must be compared exactly. Both eviction
verbs are hermetic since #1442: feature time is the replay's own logical clock,
and the inputs that came from the rest of the boot (loaded-model count,
active-inference table, and for `bench eviction` the pool utilisation) are
pinned, so one image gives the same counts whatever the uptime or what ran
before.

## Dynamic Batching (Runtime-Toggleable Mode)

The `InferenceScheduler` has a batched dispatch mode (#55), off by default:
concurrent inference requests collect in a bounded queue and are dispatched in
one engine call when the queue reaches `batch_size` (default 8) or a timer
(`timeout_us`, default 5000) fires. `infer batch on|off` toggles it;
`bench infer-stress N [iters]` starts N worker tasks that each run `iters`
MNIST inferences through the dispatcher.

**Finding: batched dispatch almost never forms a batch on this workload.**
In every capture (Pi 5 and kexec-era Jetson in May 2026; jetson-nano-2,
UEFI-direct, on 2026-12-04, raw capture
`~/slmos-ref/derivatives/sunset-3/P6/g/g09-g16-single-session.txt`) nearly
every request took the singleton path: 3 batches in the 1,150 requests run
with batching on in the 2026-12-04 capture, none in the others. Throughput
stays at the single-thread engine rate whatever N is; extra workers add
latency, not throughput. Not re-measured in D1. The reasons are structural:

1. The submitter that reserves the only slot of an empty queue is the only
   pending request, so it takes the solo fallback (`release_slot_as_solo`,
   `runtime/src/sched/inference.rs`), dispatching through the
   singleton path at once (otherwise an isolated request would wait the full
   timeout).
2. Workers serialise on `ENGINE_LOCK`, which protects `run_inference`. The
   window between one worker leaving the queue and the next arriving is
   microseconds against a millisecond-scale inference, so two workers are
   almost never pending at once.
3. The timer flush needs a waiter in the queue, which (1) and (2) prevent.

The dispatcher is correct (the QEMU tests pass, and `rust_batch_inference_test`
exercises the timer flush deterministically); it is an option for workloads it
would help, not a default:

- operators with per-call setup that a batch amortises (large Gemms,
  quantised paths with per-call dequantisation);
- a batched GPU path: the MNIST GPU fast path accepts one sample
  (`input_len == 784`), so batching on or N > 1 always runs on the CPU;
- a finer-grained engine lock, so that several workers can be pending
  together.

## Boot time, image size, test suite

- **Boot time:** method and figures in
  [`results.md`, "Boot time"](results.md#boot-time). On the Jetson the measured
  boot reads the 1 GB Qwen GGUF from the ESP; a boot without models on the ESP
  was not measured in D1.
- **Image size:** the D1 Jetson image is 9,521,664 bytes and the Pi 5 image
  8,431,600 bytes ([`results.md`](results.md#kernel-micro-benchmarks)). The
  Jetson image embeds NVIDIA's GPU firmware and the GPU kernels, which no
  other platform builds. No Linux kernel image size was collected, so no size
  comparison is made.
- **Tests:** suite counts at the D1 commit are in
  [`results.md`, "Code size and test suite"](results.md#code-size-and-test-suite).
  On-hardware suite counts were not part of D1.
- **Memory sizes** per platform (pools, Rust heap, RAM disk, stacks) are in
  [`tutorials/performance.md`](tutorials/performance.md#memory-sizing), taken
  from `kernel/include/config.h`.

---

*Last updated: 25 December 2026*
