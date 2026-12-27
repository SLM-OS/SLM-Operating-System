# GPU: How SLM-OS Drives the Jetson GA10B

How SLM-OS runs compute work on the Jetson Orin Nano's integrated Ampere GPU
(GA10B) with no NVIDIA driver, CUDA runtime or Linux on the board: what it
borrows from NVIDIA, how it brings the GPU up, how memory is shared, how work
is submitted and completed, where the GPU kernels come from, and what runs on
it. This page absorbs the former `gpu-compute.md`.

Related pages:
- [`design/slm-gpu-program.md`](design/slm-gpu-program.md): the language-model
  forward pass as one GPU program;
- [`design/gpu-policy-models.md`](design/gpu-policy-models.md): the scheduler
  and eviction networks on the GPU (page not yet revised: its timings are from
  the removed kexec channel);
- [`fact-sheets/gpu-inference.md`](fact-sheets/gpu-inference.md): status per
  platform;
- [`jetson-bringup.md`](jetson-bringup.md#ga10b-cold-bring-up) (moved there
  from `deploy/jetson-uefi-direct.md`): the operational detail and shell verbs;
- [`results.md`](results.md): measured figures.

**Status (December 2026).** GPU compute works on the Jetson. SLM-OS powers
the GPU up from cold and creates its own channel on every boot (#1088, #1092):
the gate run for channel recovery (#1171) brought it up on 10 of 10 cold
boots of jetson-nano-2 (2026-11-08), and every Jetson GPU figure in [`results.md`](results.md)
(three boots of jetson-nano-1, 2026-12-06/07) ran on it. How long the
bring-up takes has not been measured separately.
UEFI-direct is the only Jetson boot path (ADR 0018). No other platform has GPU
compute: Pi 5 and QEMU have no supported GPU, and on x86-64 a discrete
Ampere GPU is blocked at firmware boot
([#185](https://github.com/SLM-OS/SLM-Operating-System/issues/185)).

### Terms used on this page

- **Channel:** the GPU's unit of submitted work: a command queue (GPFIFO) the
  GPU's host engine fetches from, with its own GPU address space and saved
  graphics/compute context.
- **Pushbuffer:** a buffer of GPU methods (commands) a GPFIFO entry points at.
- **QMD:** the 256-byte descriptor of one compute launch (see "Submitting
  work").
- **Operator library:** SLM-OS's set of standalone GPU kernels (matmul,
  RMSNorm, attention and others) with the code that stages them into GPU
  memory and launches them one at a time.
- **Pipeline:** a fixed, prebuilt sequence of operator-library launches for
  one network (MNIST, the scheduler MLP, the eviction network), built once at
  bring-up and replayed per inference.
- **v7 dispatcher:** the code that submits a pipeline and waits for it
  (`ga10b_bringup.c`). "v7" is the version of the hand-off structure that
  describes a pipeline, a name kept from the removed kexec path.
- **Smoke:** a one-kernel test launch (`nvgpu` shell verbs) whose output is
  checked against a CPU reference.
- **Memory-clock floor:** the 3199 MHz minimum memory clock SLM-OS asks the
  boot-and-power processor (BPMP) for at boot; UEFI leaves it at 204 MHz. After
  boot the [clock governor](jetson-bringup.md#clock-governor-39) lowers it while
  nothing runs.

---

## What runs on the GPU

All GPU work shares one channel and one GPU address space.

| Consumer | When it uses the GPU | Fallback |
|---|---|---|
| Language-model forward pass (GPU program) | `slm launch --gpu auto\|on` with a supported model ([`design/slm-gpu-program.md`](design/slm-gpu-program.md)) | CPU path, with the reason printed (`--gpu on` refuses instead) |
| Language-model per-op hybrid path | sessions opened on it explicitly; `--gpu auto` when the boot has no GPU-program backend ([`design/slm-integration.md`](design/slm-integration.md#forward-paths)) | CPU per op, counted by `slm gpu ops` |
| MNIST classifier (ONNX engine) | `gpu use inference on` and `model use-gpu <model> on`, model named mnist, batch 1 | CPU engine |
| Scheduler MLP | `gpu use sched on` with the `ai_mlp` policy and its built-in weights (not a runtime model) | CPU MLP: the GPU path is try-locked and rate-limited to one GPU pass per 50 ms |
| Eviction network (an MLP scoring candidate pages) | `gpu use eviction on` **and** `gpu use inference on`, with the `mlp` eviction policy (or CACHEUS, through its MLP expert) installed; the Jetson's default eviction policy is not the MLP | CPU network; at most one GPU batch per 50 ms |

The `gpu use` toggles are all off at boot (`kernel/src/gpu_consumer.c`); the
shell prints a note when a toggle has no effect with the active policy. No
current GPU latency figure exists for MNIST or the two policy networks on
this channel (the D1 benchmark campaign of 2026-12-06/07 timed their CPU
paths); the older figures in
[`design/gpu-policy-models.md`](design/gpu-policy-models.md) were measured on
the removed kexec channel.

**Qwen2.5-1.5B and Llama-3.2-1B have correct GPU results.** Llama-3.2-1B's
GPU output was wrong until [#1431](https://github.com/SLM-OS/SLM-Operating-System/issues/1431)
(RoPE pairing); D1's GPU figures cover Qwen only, and Llama's were measured
with the same method after #1468
([`results.md`](results.md#llama-32-1b-against-linux-jetson)). SmolLM2-135M is
refused by the GPU program's plan builder (hidden size 576 is not a multiple
of 256) and runs on the CPU. Measured figures, including decode against
llama.cpp CUDA on the same board, are in
[`results.md`](results.md#language-model-inference-against-linux-jetson).

---

## What comes from NVIDIA, and what SLM-OS writes

**From NVIDIA, unmodified:**

- **Signed GPU firmware.** 17 files from L4T's `/lib/firmware/nvidia/ga10b/`:
  ACR for the GSP core (text, data, manifest), FECS and GPCCS (image and
  signature each), the PMU RTOS (image, descriptor, signature), the four
  netlists (NETA-NETD; only NETC, the register lists, is read) and the safety
  scheduler (text, data, manifest; embedded for completeness, not used). Only
  NVIDIA-signed images are accepted by the GPU's secure boot, so these cannot
  be replaced. They are proprietary and not kept in this repository:
  `scripts/tools/fetch-ga10b-firmware.sh` copies them from a Jetson running
  L4T to the build host, and the build embeds them in the image
  (`kernel/arch/arm64/nvidia_ga10b_firmware.S`). An image built without them
  stops the GPU bring-up at step 5 (netlist not embedded) and runs every
  consumer on the CPU; the build warns only when a firmware directory is given
  but incomplete.
- **The CUDA compiler.** GPU kernels are CUDA C sources compiled ahead of time
  with `nvcc` on the build host (see "Where the GPU kernels come from").
  Nothing of CUDA runs on the board.

**Written for SLM-OS:** everything that runs on the CPU. The power-on
sequence, firmware loading, GPU page tables, channel, pushbuffers, launch
descriptors, completion, cache maintenance, recovery and the dispatch paths
are SLM-OS C and Rust code in `kernel/gpu/` and `runtime/src/`. The sequence
and register usage follow NVIDIA's open-source nvgpu driver from L4T and,
for method encodings, Mesa's NVK; both were read as references (local copies
under `~/slmos-ref/`, cited at the code sites). No nvgpu or NVK code is
linked.

**Why not GSP-RM.** NVIDIA's discrete GPUs since Turing run their resource
manager (GSP-RM) on the GPU System Processor, which SLM-OS would have to boot
and drive over RPC; that is the x86-64 path and where it is blocked (#185).
GA10B does not use GSP-RM: like nvgpu on Linux, SLM-OS drives the GPU
directly from the CPU and uses the GSP core only to run the ACR firmware that
authenticates the other falcons' images.

---

## Cold bring-up

UEFI's ExitBootServices leaves the GPU unpowered. `main.c` calls
`ga10b_cold_run()` (`kernel/gpu/nvidia/ga10b_cold.c`) one step at a time at
boot, checking the memory-clock floor after each step; a failed step leaves
every consumer on its CPU path. A step that succeeded never runs again, and
`nvgpu cold [step]` resumes the sequence from the shell.

| # | Step | What it does |
|---|---|---|
| 1 | power | BPMP powers the GPU partition on and enables the GPU clocks at their maximum rate (GPC 1020 MHz on these boards), which the [clock governor](jetson-bringup.md#clock-governor-39) lowers to 306 MHz after boot while nothing runs; reads NV_PMC_BOOT_0. (Before step 1, `main.c` and `gpu_init()` already read NV_PMC_BOOT_0, NV_PMC_BOOT_42 and NV_PMC_ENABLE, which answer on UEFI-direct boots: [`jetson-bringup.md`](jetson-bringup.md#cold-bring-up-at-a-glance) row 7) |
| 2 | pri | Starts the PRI (register) ring and enables its error interrupts |
| 3 | engines | FIFO, runlist and PBDMA init; GR engine reset; checks that FECS's registers answer (a read that is not PRI poison; FECS has no firmware yet) |
| 4 | fb | Frame-buffer MMU flush and debug pages (fault state is read from the FAULT_STATUS registers; no fault buffers) |
| 5 | gr_hw | Loads the non-context register lists from the NETC netlist; waits for falcon scrub and GR idle |
| 6 | acr | Builds the low-secure blob (PMU, FECS, GPCCS images and signatures, in system memory) and boots ACR on the GSP's RISC-V core, which verifies them and copies them into the WPR1 carveout. WPR1 is set up by NVIDIA's boot firmware (MB2) before SLM-OS runs; SLM-OS reads its bounds from the FB MMU WPR1 registers and stops the step if they are unset |
| 7 | pmu | Gives the PMU its own GPU address space and boots the low-secure PMU RTOS |
| 8 | falcons | The PMU bootstraps FECS and GPCCS from WPR; SLM-OS starts them and waits for their ready mailbox |
| 9 | gr_init | Checks floorsweeping (1 GPC, 4 TPCs), writes the constant GR initialisation table, enables the copy engines as nvgpu does (SLM-OS does not use them) |
| 10 | golden | Global context buffers and the golden context image (FECS GOLDEN_IMAGE_SAVE) |
| 11 | channel | Creates SLM-OS's channel (below) and submits its runlist |
| 12 | mnist | Installs the MNIST pipeline on the channel |
| 13 | policies | Builds the scheduler and eviction pipelines; attaches the operator library |

**FECS and GPCCS must be bootstrapped by the PMU RTOS.** With ACR alone the
context-switch firmware halts with mailbox 6 = 0x98; Linux nvgpu without the
low-secure PMU fails the same way. This is why step 7 exists.

Each step touches only blocks its predecessors powered: touching an unpowered
block's registers raises "Unhandled Exception in EL3" and stops the board.

### Clock gating

Out of reset, GA10B's block-level (BLCG) and second-level (SLCG) clock gating
is off, and an idle GPU keeps clocking. When the steps are over, SLM-OS writes
the 166 gating values nvgpu writes at power-on (`kernel/gpu/nvidia/ga10b_cg.c`,
table `ga10b_cg_table.c`, #1543), also when only the mnist or policies step
failed. Engine-level gating (ELCG) was already automatic: step 9 writes it.

In short windows on a running board (jetson-nano-1, 2026-12-21, 9-30 s, one or
a few each, same clocks), writing the values by hand took idle power from 12.78
to 10.16 W and decode power from 31.3 to 29.4 W, with decode speed at 53.91
and 53.86 tok/s.

- **nvgpu writes the groups between its power-on steps; SLM-OS writes them all
  at the end.** That is the order the measurement above used. It also means
  that SLM-OS ends with gating on in blocks where a running nvgpu does not have
  it (four of the five registers below; the fifth, 0x4041f4, was not readable
  under Linux, so its state there is unknown).
- **A recovery runs with the clocks ungated.** nvgpu ungates SLCG before it
  resets a hung GR engine; SLM-OS puts back the values from before the first
  write, for all 166 registers, before the level 1 preempt, and writes the
  gating values again at the end, whichever level ran and whether or not it
  succeeded. This also restores what the GR engine reset of level 2 loses.
  Unlike nvgpu, SLM-OS leaves ELCG automatic meanwhile. On jetson-nano-1
  (2026-12-21) 10 injected hangs and 5 injected faults all recovered at level 2
  with `166 rewritten, 0 differ`, in about 107 ms each, and a level 1 recovery
  by hand left all 166 as wanted. A recovery that fails has not run on a board.
  `nvgpu acr` resets the GSP and writes the GSP's 4 values.
- **51 registers do not read back as written:** each lacks bits such as 0x8200
  that nvgpu writes as 1. They read the same under Linux with nvgpu running
  (jetson-nano-1, 2026-12-21), so the bits are taken as not implemented and
  the read-back check expects 0 there (`ga10b_cg_zero_bits`).
- **5 registers read back as written on SLM-OS, but differently under Linux**
  with nvgpu running (same board and day):

  | Register | Written, and read on SLM-OS | Read under Linux |
  |---|---|---|
  | 0x409134 (FECS falcon SLCG) | 0x00000140 | 0x0003fffe |
  | 0x41a134 (GPCCS falcon SLCG) | 0x00000140 | 0x0003fffe |
  | 0x406004 | 0x00000000 | 0x0001fffe |
  | 0x419d24 | 0x00000000 | 0x000000ff |
  | 0x4041f4 | 0x00200000 | 0xbadf1002 (not readable there) |

  nvgpu writes the same values at power-on, before it loads the ctxsw
  microcode, and not again. A later step setting them back is the likely
  reason; that is not shown. SLM-OS writes last, so its values stay. For these
  blocks, nvgpu's example does not show that gating is safe; the evidence is
  SLM-OS's own runs on the board. Raw read-backs:
  [`slm-readback.json`](evidence/power-1543/raw/pr1660/slm-readback.json)
  (register: written, read) and
  [`lx-out.txt`](evidence/power-1543/raw/pr1660/lx-out.txt).
- **Boot line:** `ga10b-cold: clock gating on: 166 registers written, read-back
  N match, N differ, N unreadable`, with a warning when one differs. A failed
  read-back does not stop the bring-up. The `[gpu] channel recovered` line
  carries the count rewritten.
- `nvgpu cold cg` reads the registers back and lists up to 8 that differ.
  `nvgpu cold cg off` restores the values read before the first write and
  `nvgpu cold cg on` writes nvgpu's again; both wait for GPU work to be out of
  the way (`slm_prog_vm_lock` and the dispatch lock). A recovery keeps the
  chosen state.

---

## Memory

GA10B is integrated: the CPU and GPU share the same LPDDR5. All GPU memory is
ordinary system memory from SLM-OS's page allocator, reached by the GPU at its
physical address: SLM-OS programs no SMMU translation for the GPU, so a GPU
page-table entry holds the CPU physical address.

- **GPU page tables** are SLM-OS's own (`ga10b_chan.h`): the five-level Ampere
  format (PDE3, PDE2, PDE1, a dual PDE0, PTE), 4 KB and 64 KB pages, every
  entry in the non-coherent system-memory aperture. Mappings are marked
  volatile (not cached in the GPU's L2) unless the caller asks for a
  cacheable mapping. TLB invalidation is by page directory and all VAs.
- **One channel, one address space.** The PMU has its own address space; all
  compute work (GPU program, operator library, MNIST, scheduler and eviction
  pipelines) shares the one channel's. Writers to it take one lock
  (`slm_prog_vm_lock`, #1173).
- **Weights are mapped in place.** The GPU program maps the GGUF's weight
  pages read-only and cacheable on 64 KB pages where they fit, without a
  copy; its activations, KV cache and command buffers live in a per-session
  arena (132 MB for Qwen2.5-1.5B at a 4096-token context).
- **The CPU's caches are not coherent with the GPU.** Every CPU write the GPU
  will read is cleaned to DRAM first (`cache_clean_range`), and data the GPU
  wrote is invalidated before the CPU reads it. GPFIFO, pushbuffer and
  semaphore pages are mapped uncached on the GPU side. After each GPU-program
  step, and after any dispatch that wrote CPU-visible results, SLM-OS flushes
  and invalidates the GPU's L2 for system memory (`ga10b_l2_evict_sysmem`).
- **Not used:** compression (CBC), the GPU's own fault buffers, BAR1/BAR2
  mappings, and GPU interrupts (see "Errors and recovery").

---

## Submitting work

**The channel** (`ga10b_chan.c`): an instance block pointing at the page
tables, a RAMFC, a USERD page, a 512-entry GPFIFO, a 64 KB pushbuffer and a
semaphore page, in one TSG on the GR runlist. The GR context is loaded from the
golden image. The channel's own pushbuffer carries the pipelines; each GPU
program keeps its pushbuffers in its session arena.

**One submission** (`ga10b_bringup_submit_gp_entry`): write a GPFIFO entry
(pushbuffer GPU VA and length), clean it, advance GP_PUT in USERD, clean that,
and write the channel's token to the usermode doorbell register.

**A kernel launch** in a pushbuffer:

1. `AMPERE_COMPUTE_B` (class 0xC7C0) is bound with SET_OBJECT on
   **subchannel 1**, the subchannel every later compute method names. An
   early version bound it on subchannel 0 and its methods went nowhere (#273).
2. The kernel is described by a **QMD** (Queue Meta Data), version 03_00,
   256 bytes (`ga10b_qmd.c`): the SASS address, grid and block sizes, shared
   memory, register count, and the address of constant buffer 0, which holds
   the kernel's parameters at the offsets the compiler chose.
3. `SEND_PCAS_A` takes the QMD address; `SEND_SIGNALING_PCAS2_B` with action
   INVALIDATE_COPY_SCHEDULE starts it. The Turing-era `SEND_SIGNALING_PCAS_B`
   is accepted by GA10B and does nothing: the pushbuffer is consumed, no
   error is raised, and the kernel never runs (`kernel/CLAUDE.md`).

**Completion.** A `REPORT_SEMAPHORE` release writes a value to the semaphore
page and the CPU polls for it. **A release alone does not wait for launched
grids** (#1145): in the v7 dispatcher used by the operator library and the
MNIST, scheduler and eviction pipelines, NV_PGRAPH_STATUS read when the
semaphore matched was busy on 140 of 140 dispatches, and after a GPU-program
run 23 of 80 RMSNorm smokes read stale output. Every "launch, then semaphore"
pushbuffer in the tree therefore ends with a drain: WAIT_FOR_IDLE (the GR
engine finishes every launched grid), then INVALIDATE_SHADER_CACHES with DATA
and FLUSH_DATA (the SMs' L1 data caches are written back and dropped, so
neither a later launch nor the CPU, after the L2 flush, reads stale lines),
then the release
(`ga10b_build_compute_drain_sema_release_pushbuffer`, #1345, jetson-nano-2,
2026-12-03). With it, GR was idle at the match on 140 of 140 and no smoke read
stale data. The older per-op path that lacked the drain (#1344) was removed
with the kexec path. One wrong RMSNorm result in 18,375 stress rounds, seen
before the drain on 2026-11-08, is still open
([#1186](https://github.com/SLM-OS/SLM-Operating-System/issues/1186)) until a
re-run on the drained dispatcher shows none. Launches inside one pushbuffer
are not ordered by default (the next grid can start before the previous one
ends), so the GPU program also puts a barrier between dependent launches
([`design/slm-gpu-program.md`](design/slm-gpu-program.md#barriers-and-drains)). Host tests pin
the drain for the v7 dispatcher and for every drain in the GPU program
(`test_v7_trailing_semaphore_is_drained` and the `test_prog_drain_*` tests in
`host-tools/gsp-harness/test_ga10b_bringup.c`, run by
`make test-ga10b-bringup`, #1371). `make test` and CI run them.

**Concurrency.** Every dispatch, of every consumer, takes one IRQ-saving lock,
`g_gpu_dispatch_lock`, because there is one channel. The GPU program holds it
only to submit and waits for completion with the lock released and IRQs on;
other dispatchers wait, and the scheduler's try-locked path takes its CPU
fallback. The waiter spins with its caller's IRQ state restored (IRQs on
for a task caller), and the wait is bounded by the program's deadline; a
program past it sends the waiter to its CPU fallback at once.
Nothing may print to the UART under that lock (`make test` checks it
statically and, with `LOCKDEP=ON`, at run time; `docs/testing.md`).

**The CPU sleeps between polls of a GPU-program step (#1543)** on the default
build. `jb_relax()` (`slm_prog.c`) yields, then calls `event_wait()`
(`kernel/include/event_wait.h`): a WFE on the generic timer's event stream, which
delivers an event every 16.4 us at the Jetson's 31.25 MHz counter. It replaced a
20 us spin. A wait for `slm_prog`'s lock pauses the same way.

- The event left over from the last spinlock release is consumed first; a
  plain WFE would return at once.
- The event stream is switched on on the CPU that waits, when it is off there,
  and stays on. It does not end WFI, so the default build's idle CPUs do not
  see it.
- A task moved to another CPU before its WFE does not sleep there without a
  stream: an exception return sets the event register, so the WFE returns.
- Lock releases on other CPUs also end the WFE, so a pause can be shorter.
  `nvgpu wait` prints how many pauses there were and their mean length.
- **Builds whose CPUs do not all idle in WFI keep the 20 us spin**
  (`JETSON_HW_TICK=OFF` or `SECONDARY_PREEMPT=OFF`, the builds without
  `SMP_NOTIFY_SGI`; [smp.md](smp.md#idle-and-wake-by-build)). CPU 0 idles in a
  `yield()` loop there, and its lock releases set every CPU's event register.
  With the WFE, a `JETSON_HW_TICK=OFF` build on jetson-nano-1 paused for 0.1 us
  on average and decoded at 49.58-49.75 tok/s, against 50.15-50.31 with the
  spin (one cold boot each). `nvgpu wait` says `spinning` on these builds.

The other dispatchers (v7 pipelines, per-operator library) still spin.

### Errors and recovery

**SLM-OS takes no GPU interrupts.** The PBDMA and GR exception enables are
written as nvgpu writes them, but no CPU interrupt handler is registered for
the GPU: every error is found by a timeout while polling a semaphore, and the
GR, PBDMA and MMU fault registers are read and printed after it.

- **GPU program** ([ADR 0006](adr/0006-gpu-channel-recovery.md)): a step that
  does not complete within 5 s, or a failed L2 flush, gates the channel to
  "recovering" (every consumer goes to its CPU path) and preempts the TSG; if
  that fails it resets the GR engine and reruns steps 5, 8 and 9 (so the PMU
  bootstraps FECS and GPCCS from WPR again). The channel is then rebuilt from
  the golden context, and the session rebuilds its program and replays its
  history on the GPU. A faulting kernel is therefore noticed only at the 5 s
  timeout.
- **Pipelines and operator-library launches** (MNIST, scheduler, eviction,
  per-op): the v7 dispatcher polls for up to 2 s with IRQs masked, then
  returns an error and the consumer runs on the CPU. These timeouts do not
  start a channel recovery (#1185), so nothing clears the hung work. After 3
  consecutive failures a circuit breaker opens and sends every pipeline
  dispatch straight to the CPU, without trying the GPU or taking the lock.
  After a back-off of 10 s it lets one probe dispatch through: if that
  succeeds the breaker closes, if not the back-off doubles, up to 10 minutes
  (#1870). A probe on a GPU that is still hung costs one more 2 s poll with
  IRQs masked, unless the channel has not even read the earlier submits: then
  the probe fails at once and submits nothing, so probes cannot overwrite
  unread GPFIFO entries. While the breaker is not closed, no other pipeline
  call waits for the dispatch lock. A successful channel recovery and
  `gpu use inference on` close the breaker at once. Each change prints one
  `gpu-dispatch:` line.
  A dispatch that never reached the GPU does not count: no pipeline for that
  consumer in this build, an input larger than the pipeline's buffer, or the
  channel down.
  With no language-model session running, nothing recovers a hung channel on
  its own: apart from the probes, every consumer stays on its CPU path until
  `nvgpu cold recover` is run or a GPU-program step times out and recovers
  it.
- `nvgpu cold recover` drives the recovery by hand; `slm gpu inject
  hang|fault` forces a test fault in the next GPU-program launch.

---

## Where the GPU kernels come from

- **Sources:** CUDA C in `scripts/cuda/` (operator library: matmul, HMMA GEMM,
  conv2d, RMSNorm, RoPE and others) and `scripts/cuda/slm/` (the GPU
  program's kernels: Q4_K and Q6_K matmuls, tensor-core GQA and the
  element-wise ops).
- **Build:** `make oplib-shaders` runs `scripts/cuda/build-oplib-shaders.sh`:
  `nvcc -arch=sm_87 -O3 --cubin`, then `oplib-extract.py` carves each kernel's
  SASS (machine code) and launch parameters out of the cubin and records them
  in `scripts/cuda/slm/MANIFEST.json`: code size, register count, shared
  memory and each parameter's offset in constant buffer 0, read from the
  cubin's ELF sections instead of kept by hand. The extractor refuses a
  kernel SLM-OS could not launch without a CUDA runtime: one with a
  relocation in its code, a constant bank other than buffer 0, or stack use.
  Launch shapes (grid formula, block size) come from a table in the script. The toolkit is pinned to CUDA 12.0: a
  different compiler can change the generated code and with it greedy output
  ([ADR 0004](adr/0004-fp16-activations.md)).
- **Not committed:** the SASS is built on the build host. On the host,
  `make kernel PLATFORM=JETSON_ORIN_NANO` builds missing or stale SASS when
  `nvcc` is present and otherwise warns that the image's GPU paths will fall
  back to the CPU.
- **Embedded and loaded:** CMake packs the SASS into one blob embedded in the
  image. A Jetson build stops if the SASS of an SLM kernel is not the one
  `slm/MANIFEST.json` describes by its sha256; other platforms leave that
  kernel out (#1166). The older per-op kernels have no hash in their manifest
  and are not checked. At bring-up the operator library copies it into the channel's address
  space, and each QMD's program address points into that copy.

---

## The generic GPU interface and other platforms

`kernel/gpu/gpu.h` defines a small platform-neutral interface that every
platform registers a driver for: identification, buffer allocation and cache
synchronisation. It predates the GA10B work and **carries none of the compute
path**: its `submit` and `wait` hooks are NULL in both drivers, and real
submission goes through the GA10B code above.

| Platform | Driver | Compute |
|---|---|---|
| Jetson Orin Nano | `gpu_nvidia_driver` (`gpu_nvidia.c`): BOOT_0 probe, allocation, sync; reports 1024 CUDA cores, 32 tensor cores, unified memory | through the GA10B stack above |
| Pi 5, QEMU, x86-64 | `gpu_stub_driver` (`gpu_stub.c`): page-allocator buffers, cache operations still run | none |

```c
struct gpu_driver {
    const char *name;
    int  (*init)(void);
    void (*shutdown)(void);
    int  (*get_info)(gpu_info_t *info);
    int  (*alloc)(size_t size, uint32_t flags, gpu_buffer_t *buf);
    void (*free)(gpu_buffer_t *buf);
    void (*sync_for_gpu)(gpu_buffer_t *buf);   /* clean CPU caches */
    void (*sync_for_cpu)(gpu_buffer_t *buf);   /* invalidate CPU caches */
    int  (*submit)(void *cmd_buffer, size_t size);   /* NULL: unused */
    int  (*wait)(uint64_t timeout_ns);               /* NULL: unused */
};

typedef struct gpu_buffer {
    void     *cpu_addr;
    uint64_t  gpu_addr;     /* physical address: unified memory */
    size_t    size;
    uint32_t  flags;        /* GPU_MEM_READ | _WRITE | _CACHED | _UNCACHED | _ALIGN_2MB */
} gpu_buffer_t;
```

Entry points: `gpu_register_driver`, `gpu_init`, `gpu_shutdown`,
`gpu_available`, `gpu_alloc`, `gpu_free`, `gpu_sync_for_gpu`,
`gpu_sync_for_cpu`. Error codes: `GPU_OK` 0, `GPU_ERR_NOT_INIT` -1,
`GPU_ERR_NO_DEVICE` -2, `GPU_ERR_NO_MEMORY` -3, `GPU_ERR_INVALID_PARAM` -4,
`GPU_ERR_NOT_SUPPORTED` -5, `GPU_ERR_FIRMWARE` -6, `GPU_ERR_TIMEOUT` -7.

Identification registers (first read April 2026): NV_PMC_BOOT_0 = `0xB7B000A1` (GA10B, revision A1),
NV_PMC_BOOT_42 = `0x17BA1000`.

### ONNX engine backend selection

The ONNX engine (`runtime/src/inference/gpu.rs`) reports `ComputeReady` on the
Jetson (`compute_ready = 1`) and no compute elsewhere. Its per-operator
`select_backend` heuristic (MatMul, Gemm and Conv with at least 256 input
elements to the GPU) has no effect today: the generic GPU matmul it would call
is a stub that returns "not ready". The ONNX engine's only GPU path is the
whole-graph MNIST fast path, gated as in the table above; `model gpu` shows the
state. Language-model sessions do not go through this selector.

---

## Limits

- **One channel.** All consumers serialise on it; a long GPU-program step
  delays every other dispatch.
- **No performance counters.** Which SM performance-monitor signal means
  "tensor pipe active" is not public, so tensor-core busy time is not
  measured ([`design/slm-integration.md`](design/slm-integration.md#tensor-core-utilization)).
- **No power-rail readings.** `slm stats --power` prints `n/a`; BPMP
  temperatures are available (`thermal`).
- **No isolation between GPU clients.** GPU memory is reached by physical
  address with no SMMU translation, from code running at EL2; the clients
  share one address space, serialised by the VM lock and the dispatch lock.
- **Errors are found by timeout,** not by interrupt (see "Errors and
  recovery").

## Source files

| Area | Files |
|---|---|
| Generic interface | `kernel/gpu/gpu.h`, `gpu.c`, `gpu_stub.c`, `gpu_nvidia.c`, `cache.c` |
| Cold bring-up | `kernel/gpu/nvidia/ga10b_cold.c`, `ga10b_pmu.c`, `ga10b_acr_blob.c`, `ga10b_ctxsw_ucode.c`, `ga10b_netlist.c`, `ga10b_gr_init_table.c`, `ga10b_grctx.c` |
| Channel, submission, QMD | `ga10b_chan.c`, `ga10b_bringup.c`, `ga10b_qmd.c`, `ga10b_channel_handoff.h` |
| Channel state, recovery gate | `kernel/gpu/gpu_chan_state.c` |
| Dispatch circuit breaker | `kernel/gpu/gpu_breaker.c` |
| GPU program | `kernel/gpu/slm_prog.c`, `kernel/gpu/nvidia/ga10b_prog.c`, `runtime/src/slm/gpu_program.rs` |
| Operator library | `kernel/gpu/oplib_*.c`, `operator_library.c`, `operator_dispatch.c` |
| Consumer pipelines | `ga10b_mnist_pipeline.c`, `ga10b_cold_pipelines.c` |
| Firmware embed | `kernel/arch/arm64/nvidia_ga10b_firmware.S`, `scripts/tools/fetch-ga10b-firmware.sh` |
| Kernel build | `scripts/cuda/build-oplib-shaders.sh`, `scripts/cuda/oplib-extract.py`, `scripts/cuda/slm/*.cu` |
| Discrete Ampere over GSP-RM (x86-64, blocked) | `kernel/gpu/nvidia/bringup.c`, `falcon.c`, `gsp.c`, `rpc.c`, `nvfw.c`, `nvidia_vbios.c`; [`x86-64-gpu-inference-status.md`](x86-64-gpu-inference-status.md) |

History: the April 2026 channel inherited from Linux through a kexec hand-off,
removed with ADR 0018, and the MNIST GPU plan are in
[`archive/plans/jetson-gpu-mnist-plan.md`](archive/plans/jetson-gpu-mnist-plan.md)
and [`archive/investigations/`](archive/investigations/).

*Last updated: 7 December 2026*
