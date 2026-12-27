# ADR 0019: The remote shell, models and network services move to user-mode processes, in six stages

Status: accepted (owner, 2026-12-23); proposed 2026-12-22. Work on stage 1 has
begun; no stage has shipped. Tracking: epic [#1672](https://github.com/SLM-OS/SLM-Operating-System/issues/1672); [#29](https://github.com/SLM-OS/SLM-Operating-System/issues/29) is
the older issue this design answers.

Figures marked **(measured)** come from [`../results.md`](../results.md) or
[`../perf/context-switch.md`](../perf/context-switch.md). Figures marked
**(estimate)** are derived in [Cost basis](#cost-basis). The cost of a system call
from EL0 and of a round trip between two EL0 tasks was measured after the first
version, on 2026-12-23 and again on 2026-12-25 (commit `ed0d32524`, the figures given
there); nothing else was measured for this ADR.

**Changed on acceptance, 2026-12-23.** Stage 1 now includes making sshd the default
remote shell, and says when the lab's kernel-shell option goes. Stage 3's stop rule
is restated against the
[current figures](../results.md#language-model-inference-against-linux-jetson),
because the GPU program became faster after this was written. Other Jetson GPU speeds
and energies per token quoted here are still the ones published on 2026-12-22.

**Note, 2026-12-23.** Two figures quoted below have changed with #1744, which raised a
prompt step from 64 to up to 256 tokens. On Qwen2.5-1.5B the slowest normal step is
longer than the 72 ms quoted: 120 ms at position 0, 128 ms on average over a
2048-token prompt and about 138 ms (derived) for its last step. A session at a
4096-token context takes 132 MB, not 118 MB (147 MB for Llama-3.2-1B)
([measurements](../design/slm-gpu-program.md#matmuls-for-steps-of-up-to-256-rows-1744)).
Decode, which stage 3's stop rule uses, has not changed.

**Note, 2026-12-24.** The figures in `results.md` were measured again, at commit
`429a2dac3`. Stage 3's base, given below for commit `2f58a9ae`, is therefore no longer
the current one, as that stage's text provides for. Decode is within 0.1 % of it. The
new energies per token are 0.440 J (Qwen) and 0.351 J (Llama), within 1 % of the earlier
ones. The first token, listed below
among the things where SLM-OS is behind, is now ahead of llama.cpp's at all 22 prompt
lengths measured on Qwen and at 19 of 22 on Llama (two boots per side), and still behind on
Llama at 66 and 80 tokens
([results](../results.md#language-model-inference-against-linux-jetson)).

## Context

The README's largest limit is "No isolation yet": models, the shell and drivers
run in kernel mode. On the Pi 5 and the Jetson a telnet server without a login
starts at boot and gives every network peer the full kernel shell, `poke`
included (`docs/security.md`). A bug in the GGUF parser, in Lua, in lwIP or in a
driver is a bug in the kernel.

What exists already (`docs/component-isolation.md`, `docs/api/syscalls.md`):
EL0 tasks with their own level-1 table and address-space ID (ASID), an ELF loader
for programs built into the image, ten system calls, and termination of a task
that faults at EL0. ARM64 only. Four gaps stop this from being a security
boundary:

1. **User pointers are not checked.** `validate_user_ptr()` rejects only NULL,
   zero length and wrap-around. A kernel address passes, and an unmapped address
   faults inside the kernel and stops the CPU.
2. **An EL0 loop keeps its CPU on the boards.** Closed in stage 1 (#1673): on
   the default Pi 5 and Jetson builds `el0_irq` and `el0_fiq` now call
   `preempt_el0_irq_exit()`, which switches tasks when the tick has set
   `reschedule_pending` (`kernel/arch/arm64/vectors.S`,
   `kernel/sched/preempt.c`). When this ADR was written only QEMU preempted EL0.
3. **Authority is ambient.** `SYS_SEND` publishes to any topic, `SYS_INFER`
   passes user pointers to the engine, `SYS_LOG` writes to the console, and
   `SYS_MMAP` limits one call to 64 MB but not the total.
4. **User tables copy the kernel's level-1 entries once.** A kernel level-1 entry
   added later is missing from existing user tables. On QEMU the PCIe
   configuration window (`0x4010000000`) lies in level-1 slot 256, the first slot
   of the user window (`kernel/mm/vmm.c`), so a kernel access to it under a user
   table would reach user memory.

## Decision

Build a small process model on the existing EL0 tasks, and move code out of the
kernel in the order in which an outsider can reach it. The GPU driver, the
scheduler, memory management and the learned policies stay in the kernel.

### 1. Threat model

**Trusted:** the boot firmware, the kernel image and everything compiled into it
(user programs, GPU shaders, policy weights), and whoever holds the serial
console, the SD card or the board.

| Adversary | Can do | Must not be able to |
|---|---|---|
| **Remote user**: a network peer, logged in or not, over telnet, SSH or any open port | Send any bytes to any listener, open many connections, run any command the session offers | Read or write kernel memory, another session's data, the password hashes or the SSH host key; run `poke`, `reboot`, `shutdown`, `adduser` or `lua-admin` without a right to; stop a CPU; make the console or other sessions unusable beyond the quotas below |
| **Malicious model file**: a crafted GGUF or ONNX, and through it any prompt or generated text | Take over the process that parses it: assume arbitrary code execution there | Leave that process: no kernel memory, no network, no file write, no other session's prompt or KV cache; no GPU access outside its own session's buffers and the weights it was given; no write to shared weights |
| **Buggy driver**: not hostile, but it crashes, loops or writes where it should not | Fault, hang, or give its device a wrong DMA address | Take the kernel down by faulting or looping. Containing wrong **DMA** needs an IOMMU or kernel-checked descriptors, and is claimed only where stage 6 provides one |

**Bounds on denial of service.** One session can slow others by using its share; it
cannot exhaust a kernel table, or hold a CPU or the GPU beyond the limits here.

- *Memory and tables:* every process has limits on pages, tasks, handles, queued
  messages and priority. What the kernel allocates for a process is charged to it.
- *CPU:* EL0 code is preempted by the tick. System calls run with interrupts on and
  are preemptible, as they are today for tasks; those whose work grows with an
  argument (`map`, large copies, `gpu_open`) work in pieces of at most 2 MB and check
  for a kill between pieces.
- *GPU:* sessions, and the kernel's policy users as one party, take turns: if
  another party is waiting when a step ends, it runs one step (or one policy dispatch)
  before the first runs again. Nobody waits for an idle GPU, so a single session pays
  only for policy dispatches that are really queued, as today. A process's step is
  limited to 1 s. The slowest normal step known, a 64-token prefill, takes about 72 ms
  (2314 ms for 2048 tokens); stage 3 measures the slowest legitimate one, the first
  after a build included, before fixing the limit. Recovery takes about 0.13 s, and
  about 1.5 s more on the first timeout of a boot (ADR 0006). Turns are counted in
  steps, so a session with long steps can get more GPU time than one with short steps,
  but never holds the GPU for longer than the limit. A timeout
  closes the session, and a model that caused two is refused on the GPU until the
  console clears it.
- *Prompts:* one outstanding prompt per remote session, with limits on its length and
  output. Until stage 2 (on the Jetson's GPU path, until stage 3) a prompt from an
  unauthenticated peer still runs in the kernel's runner, on kernel time.
- *Model processes:* there are four (3.4). One peer address holds at most two, one of
  the four is reserved for the console, and a process that has had no prompt for five
  minutes is ended when another session needs its place, which loses that conversation.
  A peer that uses many addresses can still occupy the three remote places while it
  keeps prompting; only logins (stage 4) and network filtering limit that.
- *Restarts:* a peer whose session processes end by a fault three times in a minute
  is refused new sessions for a minute.

**Out of scope:** physical attacks; timing, cache and speculative side channels
beyond the steps below, between sessions included; hostile device firmware; a kernel bug reachable
through the new system calls (the surface is kept small for that reason); flooding
of the network link. Text a model generates is untrusted: nothing executes it, and
the shell strips terminal control characters from it.

**Speculative execution is not closed by this design.** "Must not read kernel
memory" above means architecturally. The kernel, and through its identity map all
RAM, stays mapped without EL0 access while a process runs, so what a core does
speculatively matters:

- *Meltdown (variant 3):* not a problem on either board. The Cortex-A76 and A78AE
  manuals give `ID_AA64PFR0_EL1.CSV3` the value 1: data loaded speculatively past a
  permission fault cannot be used to form an address. Stage 1 reads the field at
  boot and starts no user process on a core that reports 0 (QEMU only warns).
- *Spectre variants:* both cores are affected. Linux clears the branch history on
  kernel entry on both (24 loop rounds on the A76, 32 on the A78AE,
  `proton-pack.c`), and has neither core on that file's list of cores safe from
  speculative store bypass. Stage 1 does the same: it clears the history on entry from EL0,
  keeps speculative store bypass off in the kernel, and masks every index that
  comes from a process after its bounds check (`csdb`). Stage 1 also checks both
  board cores' revisions against Arm's current advisories.

These steps make known attacks harder and do not prove their absence. **A process
that runs hostile code may still be able to read kernel memory or another
process's data through speculation or shared caches**, and the README must say so
wherever it claims isolation. Taking other processes' memory out of the kernel's
map is the stronger answer, and needs the TTBR1 move that 3.2 defers.

### 2. What runs in kernel mode today, and what moves

Call costs use the planning values of [Cost basis](#cost-basis), which are the Pi 5's
measured figures rounded up: 0.4 µs for a system call, 2.7 µs for a round trip of up to
64 bytes between processes on one CPU, 4.4 µs across CPUs. The costs derived from them
are **(estimate)**.

| Part, today in the kernel | Size, exposure | Moves? | Cost of moving | Benefit |
|---|---|---|---|---|
| **Remote shell** (telnet; SSH sessions) | One kernel task per session with all of `shell_sys.c` (12,743 lines) behind it; open to any peer | Stage 1 | About 0.8 µs per keystroke or output block (read plus write) | A network peer no longer has kernel rights. The largest gain for the least code |
| **Model parsing, tokenizer, CPU inference** (GGUF, ONNX) | Parses a file of any origin. Example, fixed in [#1799](https://github.com/SLM-OS/SLM-Operating-System/pull/1799): [#1395](https://github.com/SLM-OS/SLM-Operating-System/issues/1395), an ONNX model with over 2 MB of weights was copied past its block; it is now refused | Stage 2 | One token message, 2.7-4.4 µs, against 22.8 ms per token (Pi 5, SmolLM2): 0.02 % | A bad model ends its own process |
| **GPU inference control** (sessions, sampling) | The parser feeds dimensions and offsets to the GPU program | Stage 3; the program builder and driver stay | One system call and one message per token, about 4.8 µs against 18.5 ms: 0.03 % | The GPU path gets stage 2's containment |
| **Lua** (`lua_slm.c`, about 124 bindings) and the remaining user verbs | A large interpreter; remote sessions lose it in stage 1 | Stage 4; `lua-admin` and hardware probes stay on the console | One system call per binding, 0.4 µs, where today it is a function call | Scripting returns to remote users, with rights |
| **Network services**: lwIP, telnet, SSH and HTTP parsers | Parse packets before any login; SSH only with `NET_SSHD=ON` until stage 1 makes it the default | Stage 5 | About 81,000 full frames/s at 941 Mbit/s: 22 % of a core at one round trip per frame, about 1.4 % with batches of 16, about 2 % per extra copy | A packet-parser bug no longer reaches the kernel |
| **Drivers without DMA** (camera sensor over I2C, fan policy) | Small, not reachable from outside | Stage 6 | 2.7 µs per brokered transfer, against tens of µs or more for an I2C register write | Crash containment |
| **DMA drivers** (NIC, xHCI, SD, camera capture) | Program devices that can write any memory they can address | Stage 6, one at a time, where DMA can be confined | As network frames above | Crash containment, and protection only with confined DMA |
| **GPU driver and program builder** | Holds the only channel; the GPU address space holds every session's buffers | **Stays** | Moving it costs at least a round trip per step and gains little: whoever owns the channel can reach all GPU memory | - |
| **Scheduler and eviction policies, learned ones included** | Weights compiled in, so trusted | **Stays** | A round trip per decision would take about 9 to 10 times as long as the switch it serves (measured, 8 bytes on one CPU: 1.39 µs against 161 ns on the Jetson, 2.32 µs against 234 ns on the Pi 5) | - |
| **Serial console monitor** (`poke`, probes, `lua-admin`, benches) | Needs physical access | **Stays** | - | Lab work and bring-up keep working |
| **File systems** (LittleFS, FAT), VFS | Parse a trusted card | **Stays** for now; access goes through handles | - | - |

### 3. Design

```
┌─────────────────────────────────────────────────────────────────────┐
│ EL0   rshell      slm-model      lua       netd, sshd    drivers    │
│       per         per session,   per       lwIP, HTTP    stage 6    │
│       connection  weights RO     session                            │
├──────────────── system calls on handles, no ambient rights ─────────┤
│ EL1/  processes, handles, quotas, channels, shared memory, VFS      │
│ EL2   scheduler and policies    GPU program builder and driver      │
│       supervisor                NIC and other drivers (until 6)     │
│       serial console monitor                                        │
└─────────────────────────────────────────────────────────────────────┘
```

**3.1 Processes.** A process is an address space, a handle table, a set of limits
and one or more EL0 tasks. The existing `struct task` keeps its fields and points
to its process.

- **Programs** come only from the kernel image. Loading ELF files from storage or
  the network is not part of this design; it would need
  [#735](https://github.com/SLM-OS/SLM-Operating-System/issues/735) and
  [#736](https://github.com/SLM-OS/SLM-Operating-System/issues/736) and a policy
  on what may run.
- **Rights are handles.** A process starts with the handles its parent service
  description lists (for example one console stream, one read-only directory, one
  channel) and cannot name anything else. A handle is an index into the
  process's own table with a type and a rights mask (read, write, map, call).
- **Preemption.** After `el0_irq` has ended the interrupt, it calls `schedule()`
  on the task's own kernel stack if a reschedule is pending. That is the same
  situation as `SYS_YIELD`, whose frame is also on that stack, so the trampoline is
  not needed. Processes cannot use priorities above the default.
- **Who may kill.** A process can be ended by the kernel, by the supervisor, and by
  the holder of its process handle, which only its creator gets: a shell can cancel
  the model process it started and nothing else. The console can end any process; in
  stage 4 a user can also end processes of their own login, through the supervisor.
- **Ending.** A fault, an exit or a kill ends every task of the process. A task
  inside a system call finishes or is woken with an error, then ends on the way
  back to EL0. The kernel then closes each handle, waits for any GPU step or DMA
  that uses the process's pages, and only then frees them. Pages are zeroed before
  a process receives them.

**3.2 Address spaces.** The low, identity-mapped kernel stays in every user table,
without EL0 access. Moving the kernel to a high-address TTBR1 mapping, as #29 and
`docs/architecture.md` describe, is not required for the boundary and would touch
every address assumption in boot and drivers; it can follow later. It would narrow
what a speculative read can reach (section 1).

- All kernel level-1 slots in use are filled before the first process starts, and
  adding one afterwards panics. QEMU's PCIe window gets a kernel alias below slot
  256.
- User memory is never executable and writable at once, and never executable by
  the kernel.
- **User copies.** Handlers use only `copy_from_user()` and `copy_to_user()`. They
  check that the range lies in the user window, then use unprivileged loads and
  stores (`LDTR`/`STTR`), which are checked with EL0's permissions both at EL1 and
  at EL2 with E2H and TGE set, as the boards run. A fault there resumes at a fixup
  address and returns an error. Arguments are copied once, before they are
  checked.
- **PAN on.** With `SCTLR.SPAN=0` every exception entry sets PAN, so a kernel
  access to user memory outside the two copy routines faults. It applies to
  processes only once no handler reads user memory directly, so the old handlers
  are converted or removed in the same stage.

**3.3 System calls.** The ten current calls become a table in which every object is
a handle. The set for stages 1 to 5:

| Group | Calls | Replaces |
|---|---|---|
| Process | `exit`, `yield`, `sleep`, `clock`, `spawn` (only with a service handle) | `EXIT`, `YIELD`, `SLEEP` |
| Memory | `map` and `unmap` of anonymous or shared memory, charged to the limit; 2 MB blocks where aligned | `MMAP`, `MUNMAP` |
| Streams and files | `read`, `write`, `open` below a directory handle, `readdir`, `close` | `LOG` |
| Channels | `call`, `receive`, `reply`, `wait` on several handles | `SEND`, `RECV` ([#1568](https://github.com/SLM-OS/SLM-Operating-System/issues/1568)) |
| GPU session | `gpu_open`, `gpu_step`, closed with `close` | `INFER` |

`TOUCH_BLOCK` stays with the kernel's weight pool and is not offered to
processes. A channel carries at most 256 bytes per message, copied; larger data
goes through shared memory. The kernel stamps each message with the sender's
identity, so a service never trusts a name in the message. The topic router stays
for kernel components.

**3.4 Model memory without copying.** A loaded model is a kernel object that owns
its physical pages: the boot pages the firmware read (ADR 0002), or pages filled by
an upload. The kernel does not parse them, except for the Jetson GPU path until
stage 3 (section 4).

- `map` puts them into the model process read-only, not executable, and with the
  cache attributes the kernel uses. The boot pages are contiguous and start on a
  2 MB boundary, so a 1.04 GiB model takes about 533 block entries, and a last part
  of under 2 MB takes 4 KB pages. `make_block_desc()` currently refuses user
  mappings and needs a user variant. The bytes after the file's end in its last
  page are zeroed first.
- Several processes map the same pages, so weights exist once whatever the number
  of sessions. The object is reference-counted and cannot be unloaded while mapped.
- ONNX weights, which the kernel now copies into the 2 MB weight pool, are read from
  the mapped file or copied into the process's own memory. The pool stays for the
  eviction policies' kernel users.
- **One process per session.** Two sessions never share a process, so a prompt that
  exploits the engine sees only its own conversation. The price is parsing the
  model and building the tokenizer per session, about the 346 ms measured for
  `slm load` of the 1.04 GiB Qwen file (below method: 3 boots). One spare process per
  loaded model, parsed but never given a prompt, hides that cost from the user.
- **Memory budget (estimate).** Qwen2.5-1.5B needs 1.04 GiB of weights once, and per
  session 118 MB at a 4096-token context: the GPU arena, or on the CPU path a KV cache
  of the same size (28 layers, 2 KV heads of 128, 16 bits). The GPU program allows 4
  sessions, so the Jetson needs at most about 0.5 GB for them out of 6.7 GB. SmolLM2 on
  the Pi 5 needs 94 MB per session at 4096 tokens. The limit is therefore **4 model
  processes and one spare** on both boards, not one per connection, with one of the
  four reserved for the console; a remote prompt that finds no place gets "busy". The
  spare has no session, so it counts against no peer; it takes a freed place only when
  it is given a session. Each process also holds its own tokenizer, whose size stage 2 measures. Tasks:
  16 shells, 5 model processes and under 20 kernel and service tasks fit `MAX_TASKS`
  (64).
- **CPU clock.** The Pi 5 figures depend on the kernel raising the clock to 2.4 GHz
  during a prompt (`cpu_boost_begin()`). The kernel holds the boost while a prompt call
  is open on the model process's channel and drops it on the reply or when the process
  ends, so no process controls the clock.

**3.5 The GPU.** The model process never sees the channel, a pushbuffer, a GPU
address or the doorbell. The kernel keeps `build_plan()`, `slm_prog.c` and the
driver, and offers sessions at the level of the existing `ModelDesc`
(`runtime/src/slm/gpu_program.rs`):

- `gpu_open(model, desc, rope_table, max_ctx)`: `desc` is a fixed-layout list of
  dimensions, tensor types and tensor offsets into the model object. The kernel
  copies it, checks every dimension against fixed limits, computes each tensor's
  size from its type and dimensions with overflow checks, and requires
  offset plus size to lie inside the model object. It then lays out the session's
  buffers and builds the program itself, as each session does today.
- **What can index memory.** By the plan as built today, shaders take from memory only
  the token ids (embedding table) and the positions (RoPE table and KV cache), both in
  the step page that only the kernel writes. All other indices come from shapes the
  kernel computed. Weights and RoPE values are operands. Stage 3 confirms this list
  shader by shader, and it becomes a rule for new shaders.
- `gpu_step(session, tokens, position)`: the kernel checks that each token id is
  below the vocabulary and that the position fits the context, as `stage_tokens()`
  and `run()` do now, patches the step, runs it, waits as today and returns. The
  84 patches per decode step stay inside the kernel, so a decode step is **one**
  system call.
- The logits buffer gets pages of its own, mapped read-only into the process, so
  the 608 KB of Qwen logits are not copied. Sampling runs in the process.
- Session buffers are zeroed before first use: about 20 ms for 118 MB, once per session.

**This check is the only barrier on the GPU.** All sessions share one GPU address
space, and the design does not use the SMMU, so an error in the size computation is
a hole in the boundary. Three tests address it. A host fuzzer feeds random
descriptions to the builder and checks every operation's extent against its buffer.
The existing software GPU records the addresses each operation touches and compares
them with the computed extents; it interprets the nine operation types with CPU code,
so it says nothing about a shader variant (HMMA, batched) that reads further than its
operation should. For that, the kernel leaves unmapped GPU pages around every session
buffer and weight mapping, and a board test runs every variant at sizes that end at a
page boundary: an overrun raises a GPU fault instead of touching a neighbour. A GPU address space per process would be a
second barrier, and is listed under [Alternatives](#alternatives-considered).

**3.6 Containing failures.** The supervisor is a kernel task that starts services,
learns why each one ended and applies its restart rule: at most three restarts in a
minute, then the service stays down and the console says so.

| Failure | What happens | What survives |
|---|---|---|
| Remote shell faults | Its connection closes | Everything else |
| Model process faults, loops or exceeds its memory | It ends (a loop is preempted; the client's cancel kills it); the client gets an error; its GPU session closes after the step in flight | Weights, other sessions, the kernel. The next prompt uses a new process |
| GPU step times out | Existing recovery (ADR 0006); the session closes; the others rebuild or continue on the CPU as today | Kernel, other processes |
| `netd` faults | All connections drop; the supervisor restarts it; listeners return | Console, models, files |
| Driver process faults (stage 6) | The kernel first stops the device's DMA and resets it, then frees its memory and restarts it | Services see an error and retry |
| Kernel faults | The board stops, as today | - |

**3.7 Drivers.** A driver process gets interrupts as messages and no raw MMIO on the
Jetson: touching the registers of an unpowered block there raises an exception in
EL3 that stops the board, so register access goes through a kernel broker that
checks the power state. DMA decides the rest:

- **Jetson:** Linux's device tree gives PCIe C8 (the RJ45) and XUSB (USB) stream
  IDs on an SMMU, so confining their DMA is possible in principle. SLM-OS does not
  program the SMMU, and what state the firmware leaves it in is unknown. Stage 6
  starts by finding out.
- **Pi 5:** Raspberry Pi's device tree attaches an IOMMU to RP1's camera and display
  blocks, and none to its Ethernet. There the kernel must own the descriptor ring
  and copy or check every address.

Without one of these, a user-mode DMA driver is crash containment only, and the
documentation must say so.

### 4. Migration

Each stage ships alone, keeps the system usable, and has a stop rule. "Within
noise" means that the mean of at least three cold boots per image, before and after
on the same board, differs by no more than the stated limit. Every stage also passes
`make test`, the 10-boot series on both boards where `CLAUDE.md` requires it, and,
if it touches the scheduler or task lifecycle, adds a row to
`docs/perf/context-switch.md`.

| Stage | Delivers | Expected cost **(estimate)** | Needs |
|---|---|---|---|
| 1 | Remote shell at EL0 | About 0.8 µs per keystroke; decode and kernel-task switch unchanged; boot under 20 ms | - |
| 2 | CPU models in processes; the Jetson GPU path unchanged | CPU decode at most 1 % slower; first prompt of a session about 0.35 s more without a spare process | 1 |
| 3 | GPU models in processes | GPU decode 0.03 % expected, 0.5 % allowed; time to first token at most 1 ms more in an open session, about 20 ms (0.37 s without a spare process) for its first prompt | 2 |
| 4 | Lua and user verbs at EL0, with user rights | 0.4 µs per binding call | 1 |
| 5 | Network services at EL0 | 6-9 % of one core at 941 Mbit/s; throughput unchanged; ping about 10 µs more | 1 |
| 6 | Drivers, one at a time | 2.7 µs per brokered call; NIC as stage 5 | 1; the NIC also 5 |

**Stage 1: the remote shell outside the kernel** ([#1673](https://github.com/SLM-OS/SLM-Operating-System/issues/1673), in progress; the
detailed plan is a comment there). An SSH or telnet connection
starts `rshell`, a small EL0 program, instead of a kernel shell. It has line
editing, history and the commands `help`, `ls`, `cat` (a public read-only
directory and `/sys`), `slm list`, `slm prompt` through the kernel's existing
runner, `whoami` and `exit`. The telnet and SSH protocols stay in the kernel until
stage 5.

The isolation work lands as four pull requests: (a) user copies, PAN, level-1 slots
and the speculation steps of section 1; (b) EL0 preemption; (c) processes, handles,
limits, cleanup, and the removal of the old ambient calls; (d) `rshell` and the switch-over. (a) to (c) change
nothing a user sees; (d) is the visible step.

- *sshd by default.* Stage 1 includes making sshd the default remote shell on the
  Pi 5 and the Jetson, with telnet started only on request, and what that needs:
  - [#1400](https://github.com/SLM-OS/SLM-Operating-System/issues/1400): the host key and
    the users survive a reboot on the Jetson;
  - [#1518](https://github.com/SLM-OS/SLM-Operating-System/issues/1518): `adduser`, `passwd`
    and `deluser` run on the serial console only;
  - [#1668](https://github.com/SLM-OS/SLM-Operating-System/issues/1668): `telnetd kick`
    closes the session it names, not a dead one with the same id (done, #1810);
  - the retry of [#1719](https://github.com/SLM-OS/SLM-Operating-System/issues/1719): a host
    key that exists but cannot be read is tried again a few times before sshd stays
    down. The other findings of #1719 are not part of stage 1.
- *Lab access.* Upload and benchmark scripts (`slm-xload.py`, `slmos_shell.py` and
  others) use the kernel shell over telnet today. They move to SSH. As a stopgap, a
  build option, `NET_KERNEL_SHELL=ON`, keeps the kernel shell for network sessions of
  lab images, prints a warning at boot and is **OFF by default**. The serial console
  is unchanged.
- *Removal of `NET_KERNEL_SHELL`* (owner, 2026-12-23). The option goes once the lab's
  upload and benchmark steps work without the kernel shell: over SSH (SFTP or scp, if
  the SSH stack supports it), or through upload and benchmark commands in `rshell`,
  whichever comes first. The pull request that meets this condition writes the removal
  date here, and the option is removed within 30 days. **Removal date: not set yet.**
- *SSH uploads.* Stage 1 checks whether the SSH stack supports SFTP or scp. If it does,
  uploads over SSH are part of stage 1, so that the stopgap can go early. Result so far,
  from reading the source: wolfSSH 1.4.18, the version in the tree, has both, but
  SLM-OS's copy leaves out their source files, `wolfsftp.c` and `wolfscp.c`
  (`kernel/lib/wolfssh/VENDOR.md`), so they have to be added first. Nothing has been
  built yet. The plan on #1673 therefore has scp uploads in stage 1. They meet only the
  upload half of the condition; the benchmark steps need a form of their own.
- *Tests.* Every call with NULL, kernel, unmapped, read-only and page-straddling
  pointers returns an error and the kernel lives; an EL0 loop does not stop other
  tasks on its CPU, on QEMU and on both boards; killing a process in each blocking
  call leaks no page, handle or task over 1,000 rounds; a telnet client that sends
  `poke`, `reboot` or `cat /mnt/files/etc/passwd` is refused; 17 connections and
  random bytes leave the console working. A test handler that reads a user pointer
  directly faults (PAN is on); filling a new level-1 slot after the first process
  panics in a test kernel, and each board's boot shows the late mappings (firmware
  DTB, boot models, PCIe windows) in place before it. Forged, stale, wrong-type and
  insufficient-right handles are refused, and each limit is run to exhaustion while
  the console keeps working. A second prompt and an overlong one are refused.
- *Measures.* A new `ubench syscall` and `ubench ipc` give the missing figures
  ([which lines decide](../benchmarks.md#user-mode-system-call-and-round-trip-ubench)).
- *Stop rule.* If a system call costs over 0.6 µs or a same-CPU round trip between
  processes over 4 µs, the tables in this ADR are redone before stage 2. Measured on
  2026-12-25 with the Jetson at `clocks fixed` (CPU 1728 MHz, EMC 3199 MHz), the slowest
  figures are 0.375 µs and 3.53 µs, both on the Pi 5; the Jetson's slowest same-CPU
  round trip is 2.14 µs. The rule counts as **not hit**: the owner decided that on
  2026-12-23 on the first measurement (0.374, 3.57 and 2.12 µs), and the second is
  within the limits too ([Cost basis](#cost-basis)). Two limits of that:
  - It is decided on a model of stage 1's calls, because the calls do not exist yet. The
    real ones are measured against the same limits before stage 2.
  - **It does not hold at the Jetson's idle clocks** (CPU 729 MHz, EMC 204 MHz). There the
    same-CPU round trip with 256 bytes takes 5.06 µs, over the limit; 8 and 64 bytes
    (3.33 and 3.70 µs) and the system call (0.42 µs) are within it (one run on one boot
    at commit `417febf3a`, not repeated since).
    The clock governor raises the CPU clock when a CPU is busy, which means at least 90 %
    loaded for 500 ms, so 0.5 to 1 s after the work starts. It did not raise it during this
    run, which took under a second. A short burst, or work that leaves the CPU partly
    idle, therefore runs at the slower speed.
  - *Note of 2026-12-27 (facts only; the text above is unchanged).* Part (a) made the
    copy routines and the entry path real, and they were measured on its final code
    (`56eec80eb`, three cold boots per board, the Jetson at `clocks fixed`). The slowest
    figures are again the Pi 5's: 0.447 µs for a system call (256 bytes) and 3.70 µs
    for a same-CPU round trip (256 bytes); the Jetson's slowest same-CPU round trip is
    2.18 µs. Every figure is within the rule's limits and more than 5 % below them, so
    the rule is not hit. They are no longer the 0.375 and 3.53 µs given above, and the
    Pi 5's figures are above the planning values
    ([note under Cost basis](#cost-basis)). Handles and the `call` / `receive` /
    `reply` calls are still the model's
    ([figures](../evidence/user-copies-1673/README.md#ubench-system-call-and-round-trip-final-rounds)).

**Stage 2: CPU inference in a model process** ([#1674](https://github.com/SLM-OS/SLM-Operating-System/issues/1674), not started). The runtime splits
into a kernel part (policies, model memory, router) and an inference crate (GGUF,
ONNX, tokenizer, forward pass, sampler) linked into `slm-model`. `slm load` only
creates the model object, and the process reports the architecture.

*What stays until stage 3.* The GPU program is built from a parsed model
(`ModelDesc::from_slm`), so on the Jetson the kernel keeps its copy of the inference
crate, used only to open a GPU session:

| After stage 2 | Pi 5 | Jetson |
|---|---|---|
| Model from the boot partition (`/boot/models`) | not available on this board | GPU, parsed **in the kernel**, as today |
| Uploaded or downloaded model | process, CPU | process, CPU only; the kernel refuses it a GPU session |
| Kernel contains the GGUF parser | no (left out of the image) | yes, reachable only from `/boot/models` |

Files on the boot partition were put there by the owner, but may come from anywhere,
so on the Jetson the malicious-model row of the threat model is **not** met for them
until stage 3. An uploaded model loses the GPU for the time between the two stages.

- *Tests.* The golden and tokenizer tests pass against the process; a fuzzed GGUF
  and ONNX corpus, #1395's file included, uploaded to each board never affects the
  kernel, and asking for the GPU for an uploaded file is refused before any parse; a write to the
  weights ends the process; two sessions cannot read each other's memory;
  a peer with four connections leaves a place for another peer and for the console; kills
  during load, prefill and decode leak nothing.
- *Stop rule.* SmolLM2 decode on the Pi 5 (43.8 tok/s measured, 2026-12-22) more than
  1 % slower. The likely cause would be TLB misses on 4 KB pages, and the fix 2 MB
  blocks for the KV cache too.
- *Note, 2026-12-25: a newer figure; the rule above is unchanged.* The 43.8 tok/s are out of
  date. They were measured with one thread on pi-5-1. The final measurement
  ([#1170](https://github.com/SLM-OS/SLM-Operating-System/issues/1170), PR #1856) gives
  **45.08 ± 0.16 tok/s with one thread**, the mean of the 4 counted of 5 cold boots
  (44.94 ± 0.35 over all five). With three threads, now the Pi 5's default, it is
  85.38 ± 2.28 (4 counted boots). Conditions: pi-5-2 with an active cooler, its fan at full
  speed, a 27 W supply, commit `4e526d56c`
  ([evidence](../evidence/pi5-cpu-cooler/README.md)). The change from 43.8 is not a
  speed-up that was measured: board, cooling, supply and commit differ. **The rule's outcome
  does not change,** because stage 2 has not started and nothing has been measured against it.
  With 45.08 as the base, the 1 % limit would lie at 44.6 tok/s instead of 43.4; the next
  note settles which base stage 2 is judged against.
- *Note, 2026-12-25: the baseline (owner's decision).* The baseline is `main` measured in the
  same session, on the same board, with the same cooling, fan state and clock mode, and the
  1 % limit applies to that figure; 43.8 tok/s and 45.08 tok/s are reference figures, not the
  threshold.

**Stage 3: GPU inference from the model process** ([#1675](https://github.com/SLM-OS/SLM-Operating-System/issues/1675), not started). Section 3.5. The
parser, tokenizer and sampler leave the Jetson kernel, and uploaded models may use the
GPU again.

- *Tests.* The three extent tests of 3.5; stage 2's fuzz corpus on the GPU path, from
  `/boot/models` too; a new session's logits and buffers hold nothing of the previous
  one; a session cannot name another's handle; a model built for slow steps never
  holds the GPU past the limit and alternates with the others; decode is measured with
  the scheduler and eviction policies active; the program build time per session is
  measured; `slm golden` and `slm outcheck` with
  unchanged tokens; descriptions with offsets at and past the end, overflowing
  sizes, token ids at the vocabulary size and positions at the context limit are
  refused; a process killed during a step leaves the other sessions correct.
- *Stop rule*, on jetson-nano-2 with `clocks fixed` (restated 2026-12-23). Either is
  enough to stop, for either model: decode more than 0.5 % slower than the base, or
  energy per token above the base by more than the spread of the same session's
  "before" runs. The base is the
  [current figures](../results.md#energy-per-token-at-matched-clocks), short prompt,
  commit `2f58a9ae`:

  | Model | Decode, base | Stop below | Energy per token, base |
  |---|---|---|---|
  | Qwen2.5-1.5B | 62.6 tok/s | 62.3 tok/s | 0.443 J |
  | Llama-3.2-1B | 80.1 tok/s | 79.7 tok/s | 0.353 J |

  The expected 4.8 µs per token is 0.03 % of a Qwen token (16.0 ms) and 0.04 % of a
  Llama token (12.5 ms) at these speeds. If the figures have changed again when stage 3
  starts, its "before" runs give the new base. jetson-nano-1 uses about 7 % more energy
  per token, so its figures cannot be held against this base.

**Stage 4: Lua, remaining verbs and users** ([#1676](https://github.com/SLM-OS/SLM-Operating-System/issues/1676), not started). `lua` runs in a process
with the safe bindings as system calls. The file, upload and model-management verbs
return to remote users, each needing a right. Rights come from the SSH login
([#923](https://github.com/SLM-OS/SLM-Operating-System/issues/923)); telnet stays
without rights. `lua-admin` and hardware verbs remain on the console. This
stage amends ADR 0012 and ADR 0013 when it ships.

- *Tests.* The safe-binding Lua tests run in the process; a table of verb against
  right is checked for every pair; an endless script is killed from another
  session.
- *Stop rule.* A bundled demo script over 5 % slower.

**Stage 5: network services** ([#1677](https://github.com/SLM-OS/SLM-Operating-System/issues/1677), not started). `netd` runs lwIP, the telnet protocol
and HTTP. Each SSH connection gets its own `sshd` process. The host key and the
password hashes belong to a small `authd`, which signs and checks but never hands
them out, so code that parses bytes before login holds no secret. The NIC drivers
stay in the kernel and exchange frames with `netd` through shared rings: the kernel
copies each frame in and out, and never trusts an index or length it reads from a
ring.

- *Tests.* Malformed packets, telnet options and SSH handshakes against `netd` and
  `sshd` end at most that process; `netd` restarts and accepts a connection within
  5 s; the live network tests and the smoke test pass.
- *Stop rule.* RJ45 TCP below 930 Mbit/s in either direction, or idle power above the
  "before" image by more than its spread. A `netd` that polls while idle fails this
  by design.

**Stage 6: drivers** ([#1678](https://github.com/SLM-OS/SLM-Operating-System/issues/1678), not started). First the camera sensor's I2C sequences, to prove
the broker, interrupt messages and restart. Then a finding on the Tegra SMMU: is it
usable after a UEFI boot? The Jetson NIC follows only if it is. The Pi 5 NIC
follows only if a kernel-owned descriptor ring keeps its throughput, which cannot be
judged while bulk receive fails
([#1425](https://github.com/SLM-OS/SLM-Operating-System/issues/1425)). Each driver
is its own decision; stopping after the first is an acceptable end.

- *Tests.* A driver made to fault, loop and program a wrong DMA address is stopped
  and restarted, and memory outside its buffers is unchanged.
- *Stop rule.* As stage 5 for the NIC; for the others, any missed frame or sample
  that the kernel driver did not miss.

Stages 2 to 3 and stages 4 and 5 are independent of each other after stage 1. The
order puts models second because every image loads model files. Once sshd is on by
default (stage 1), the kernel of the default image also parses SSH handshakes before
any login, until stage 5. An owner whose board is on an untrusted network should
therefore take stage 5 before stage 4.

**x86-64 is not covered.** It has no user mode. Its telnet server is off by default.
The README's limit stays for that platform until a separate decision.

### 5. Effect on the README's claims

The table uses the README's figures from before 2026-12-23. Since then the GPU
speed changes and the clock governor (#39) lowered energy per token on that
Jetson to 0.480 J, 12-13 % below llama.cpp and Ollama, and idle power to 6.6 W, so
that lead is less at risk than the table says
([results](../results.md#power-and-energy)). Stage 3's stop rule uses the newer
figures of jetson-nano-2; the 53.65 tok/s in the table was its first version.

| README claim **(measured)** | After all stages **(estimate)** |
|---|---|
| Qwen2.5-1.5B on the Jetson, 53.92 tok/s; 16-19 % faster than llama.cpp and Ollama | 53.9 tok/s: 4.8 µs on 18.5 ms is 0.03 %. At the stage 3 limit, 53.65 tok/s, the lead would be 15.6-18.5 % |
| Where SLM-OS is behind already: Llama-3.2-1B on the Jetson (57.12 against 67.52 tok/s), time to first token, CPU decode on the Pi 5 | Slightly further behind: 0.03 % on the GPU, up to 1 % on the CPU |
| SmolLM2 on the Pi 5, one thread, 33.7 tok/s (45.1 in the final measurement of 2026-12-25: active cooler, 27 W supply; see the note under stage 2) | 44.6-45.1 tok/s |
| Time to first token, 76 ms (64-token prompt) | 76-77 ms in an open session; about 20 ms more for a session's first prompt, 0.37 s without a spare process |
| Energy per token, 0.5458 J against llama.cpp's 0.5533 J and Ollama's 0.5506 J | 0.546 J. **This is the claim most at risk.** The lead over llama.cpp is 1.4 %; against Ollama it is 0.9 % and the README already claims no difference. A wait that polls instead of sleeping could remove it. The GPU wait therefore stays in the kernel, as it is |
| Idle power, 9.84 W (Jetson), 3.32 W (Pi 5) | Unchanged if every service sleeps until an event; stages 1 and 5 measure it |
| Pi 5 16.4 s to a network shell; Jetson 39.1 s to the prompt | Under 0.1 s more, below the 0.3-1.0 s spread between boots |
| Zero-copy model load, 346 ms | The object is created in about 1 ms; the parse moves into the process and takes the same time |
| RJ45 941 Mbit/s | Same rate, 6-9 % more of one core. Today a receive at that rate keeps the board busy for 78.6 % of one core (all tasks, as SLM-OS reports to iperf3; `docs/evidence/nic-25/slmos/c3/tuning-log.md`) |
| Context switch 161 ns / 234 ns; IPC round trip 0.68 / 0.92 µs | Unchanged **for kernel tasks**. The README must label them so, and give the slower user-mode figures from stage 1 beside them |

**What the README may say about isolation**, stage by stage:

- After 1: "remote shell sessions run in user mode; models, network code and drivers
  do not".
- After 2: Pi 5, "models run in user mode"; Jetson, "uploaded models run in user mode
  on the CPU; models from the boot partition run in the kernel". After 3: "models run in
  user mode" on both.
- After 5: "no code that parses network data or model files runs in the kernel, apart
  from drivers". Only then does the headline "No isolation yet" go.
- After 6: names each driver that moved, and whether its DMA is confined.
- At every stage: x86-64 is not isolated, and speculative and cache side channels are
  reduced, not closed.

Until stage 1 has shipped, the README's limit stands as written.

### Cost basis

| Quantity | Jetson | Pi 5 | Basis |
|---|---|---|---|
| Kernel context switch | 160.8 ns | 233.6 ns | measured (`bench context`) |
| Blocking IPC round trip, kernel tasks, same CPU | 682.7 ns | 919.0 ns | measured |
| The same across CPUs | 2.0-2.2 µs | 2.9 µs (n=3, below method) | measured |
| Enter and leave the kernel | 0.15-0.35 µs | 0.15-0.35 µs | estimate, superseded by the next row: the exception path saves and restores an 800-byte frame, all 32 vector registers included (0.1-0.25 µs), plus the branch-history loop of 24-32 rounds (0.05-0.1 µs) |
| - without / with the loop | 0.092 / 0.141 µs | 0.244 / 0.335 µs | **measured** (`ubench`) |
| System call with a handle check and a copy, 16 / 256 bytes | **0.160 / 0.168 µs** | **0.359 / 0.375 µs** | **measured** (`ubench`) |
| Switch the user table | 20-50 ns | 20-50 ns | estimate: one register write and barriers; ASIDs avoid a flush |
| Round trip between processes, same CPU | 1.0-1.5 µs | 1.3-1.7 µs | estimate, superseded by the next row: the measured round trip plus two crossings and two table switches |
| - 8 / 64 / 256 bytes | **1.40 / 1.58 / 2.14 µs** | **2.25 / 2.56 / 3.53 µs** | **measured** (`ubench`), with three calls (`call`, `receive`, `reply`), handle checks and copies |
| - the same across CPUs | 2.83 / 3.10 / 3.75 µs | 4.03 / 4.35 / 5.50 µs | **measured** (`ubench`) |
| **Planning value**, same CPU / across CPUs, up to 64 bytes | **2.7 µs / 4.4 µs** | **2.7 µs / 4.4 µs** | the Pi 5's first measured figures rounded up |

The planning value for one system call is 0.4 µs, and for a round trip of 256 bytes
3.6 µs on one CPU and 5.6 µs across CPUs, by the same rule. They were set from the
measurement of 2026-12-23; none of the figures of 2026-12-25 in the table exceeds its
planning value, so they stay. The first version planned with estimates of 0.35, 2 and 4 µs, all of which
the Pi 5 exceeds; every figure derived from them has been recalculated. At `clocks fixed`
the Jetson is faster than the planning values. At its idle clocks (one run, at
`417febf3a`) a system call takes about the planning value, 0.40 to 0.42 µs, but round
trips take longer: 3.70 µs on one CPU and 6.74 µs across CPUs for 64 bytes, 5.06 and
8.22 µs for 256 bytes. Costs derived from round trips do not hold there.

*Note of 2026-12-27 (facts only; the paragraph and the table above are unchanged).*
With the real copy routines and entry path of part (a), measured on pi-5-2 at 1500 MHz
on `56eec80eb` (three cold boots, range of the boot means), the Pi 5 exceeds its
planning values: a system call takes 0.425 µs with 16 bytes and 0.438 to 0.447 µs with
256 bytes (planning value 0.4 µs); a same-CPU round trip takes 2.72 to 2.73 µs with
64 bytes (2.7 µs) and 3.64 to 3.70 µs with 256 bytes (3.6 µs); across CPUs it takes
4.39 to 4.41 µs with 64 bytes (4.4 µs, exceeded on two boots of three) and 5.52 to
5.55 µs with 256 bytes (5.6 µs, the one value kept). So the sentence above, that no
figure exceeds its planning value, holds for the model of 2026-12-25 and not for these
figures. The Jetson at `clocks fixed` stays under every planning value (0.162 and
0.167 µs; 1.60 and 2.18 µs on one CPU; 3.05 and 3.79 µs across CPUs). The stop rule's
limits (0.6 and 4 µs) are met. Whether the costs this ADR derives from the planning
values stand, or are worked out again, is with the owner; nothing else in this ADR was
changed for it
([figures and captures](../evidence/user-copies-1673/README.md#ubench-system-call-and-round-trip-final-rounds)).

The measured figures are means of 5 cold boots on jetson-nano-1 at fixed clocks and on
pi-5-2 at its idle clock ([method and results](../benchmarks.md#user-mode-system-call-and-round-trip-ubench),
[captures](../evidence/user-bench-1673/README.md)), taken on 2026-12-25 at commit
`ed0d32524`. The first measurement, of 2026-12-23 at `417febf3a`, differs from them by
about 3 % at most in these rows; all of it is given with the captures. The figures leave out
PAN, the fault fixup, object references, quotas, the check for a pending kill and
matching a reply to its client, so stage 1's calls will cost somewhat more. The figure closest to stage 1's stop
rule, 256 bytes on the Pi 5, has 0.47 µs left, about 0.16 µs for each of its three calls.

Other inputs:

- **Network.** 941.5 Mbit/s in 1,448-byte segments is about 81,000 frames/s, plus about
  40,000 acknowledgements/s the other way. A copy runs at 11,184 MiB/s measured
  (`bench shared`, a 4 KiB buffer that fits the cache); frames come from RAM, so half of
  that is assumed, and 118 MB/s then costs about 2 % of a core. Stage 5 has two batched
  hand-overs (driver to `netd`, `netd` to the service) at about 2 % each,
  acknowledgements included, and two copies at 2 %: about 8 %, given as 6-9 %.
- **Decode.** One system call (0.4 µs) and one token message across CPUs (4.4 µs): 4.8 µs.
- **For scale,** Linux's pipe round trip, which includes its system calls, measured
  5.5 µs on the Jetson and 2.7 µs on the Pi 5.

## Alternatives considered

- **Put a login on the telnet shell and stop there.** Cheap, and #923 is still
  wanted, but every logged-in user would have kernel rights, and a model file or
  packet needs no login.
- **Turn telnet off by default, and nothing else.** It removes today's worst exposure
  at once, and stage 1 now does it, with sshd in its place. On its own it does nothing
  for models or drivers and removes the remote shell instead of making it safe.
- **Sandbox inside the kernel** (Lua only, WebAssembly, or safe Rust). No crossing
  cost, but lwIP, wolfSSH, Lua and the NEON and FFI parts of the runtime are C,
  assembly or `unsafe`, so the boundary would be as wide as those code bases.
- **Virtual machines with stage-2 tables.** Strong isolation. The kernel already runs
  at EL2 with TGE set, where user processes are the natural unit; a guest needs
  virtual devices and a second kernel for no extra benefit against these adversaries.
- **Move the kernel to a high TTBR1 mapping first** (#29's plan). Cleaner, and removes
  the copied level-1 entries, but it is a large invisible change before the first
  benefit, and CSV3 makes it unnecessary for Meltdown. It is the first thing to
  revisit if Spectre-type reads turn out to be practical here.
- **Let the process submit GPU operations** (the existing `struct slm_prog_op`, by
  buffer handle). More flexible, but the kernel would have to validate arbitrary
  sequences for every shader, and a decode step would carry 84 patches. A model
  description is a much smaller input. The cost is that a new architecture needs
  kernel work, which it already does.
- **One GPU address space and channel per process, with a mapped doorbell.** This is
  what Linux does, and it would add a hardware barrier between sessions. SLM-OS drives
  one channel; several need runlist scheduling and per-channel context setup that do
  not exist. It is the natural step if the extent checks prove hard to trust.
- **One model server for all sessions.** Saves the parse per session, but one hostile
  prompt or model could read every conversation.
- **Drivers or the network first.** The usual microkernel order. Here it is the most
  work and needs answers about the SMMU, while the open remote shell remains.

## Consequences

- The kernel gains a process model, about 20 system calls and a supervisor, and
  loses the parsers, Lua for users, lwIP and SSH. Its trusted part still includes
  the GPU driver and program builder, the file systems and, until stage 6, every
  driver.
- Remote users lose commands in stage 1 and get most of them back, with rights, in
  stage 4. Until the condition in stage 1 is met, lab scripts that upload or benchmark
  need a `NET_KERNEL_SHELL=ON` image or the serial console.
- With sshd on by default, the default images contain wolfSSH and wolfCrypt, which are
  under the GPL. Replacing them is
  [#1258](https://github.com/SLM-OS/SLM-Operating-System/issues/1258) (ADR 0014).
- Claims are bounded: until stage 5 a bug in lwIP, telnet or SSH parsing is still a
  kernel bug. No kernel memory is writable and executable at once any more (#1693, done
  outside the stages): code is read-only, constants are read-only and not executable,
  and all other memory is not executable ([`../mmu.md`](../mmu.md)). The exception is an
  x86-64 CPU without the NX bit: it gets a warning at boot, and all its memory stays
  executable. Elsewhere that stops a
  kernel bug from running code it has written to memory, or from changing the kernel's
  code or constants with an ordinary write. It does not stop one from changing data,
  from reusing code that is already there, or from changing the page tables, which stay
  writable. A device that writes by DMA is not limited by it.
- Each process costs memory: a 256 KB kernel stack per task and its page tables; 3.4
  has the budget for model processes, and limits them to four at a time.
- A conversation can end without the user asking: a session idle for five minutes loses
  its model process, and its context, when another session needs the place. The shell
  says so at the next prompt.
- Performance figures for kernel tasks and for processes must be reported separately.
- `docs/security.md`, `docs/component-isolation.md`, `docs/api/syscalls.md` and the
  README change in the same pull request as each stage.

## Evidence

No code was written and no board was used for the first version of this ADR; the
user-mode figures in Cost basis were added from `docs/evidence/user-bench-1673/`. Other
sources, read at `50548717`:

- Costs: `docs/results.md`, `docs/perf/context-switch.md`,
  `docs/evidence/neon-rest-1633/README.md` (43.8 tok/s), for the note of 2026-12-25
  `docs/evidence/pi5-cpu-cooler/README.md` (45.08 tok/s),
  `kernel/net/lwip_slm.c` (network CPU use, from `docs/evidence/nic-25/`).
- EL0 state: `kernel/src/syscall.c`, `kernel/arch/arm64/vectors.S` (`el0_irq`),
  `kernel/sched/preempt.c`, `kernel/mm/vmm.c` (`vmm_create_user_l1`, the QEMU PCIe
  slot), `kernel/include/vmm.h`.
- GPU and model memory: `runtime/src/slm/gpu_program.rs` (`ModelDesc`, `build_plan`,
  `stage_tokens`), `kernel/include/slm_prog.h`, `kernel/arch/arm64/efi_model.c`, ADR
  0002, 0003 and 0006.
- Processor facts: Arm's Cortex-A76 and Cortex-A78AE manuals (`ID_AA64PFR0_EL1`) and
  Architecture Reference Manual section C3.2.7 (unprivileged loads and stores).
- Speculation: Linux's `arch/arm64/kernel/proton-pack.c`.
- IOMMUs: Linux's `tegra234.dtsi` and Raspberry Pi's `bcm2712-rpi-5-b.dts`. Neither
  was tried on a board.

## What would overturn this

- Stage 1 measures a system call or a round trip above its stop rule, with the Jetson
  at `clocks fixed`.
- A core used by a supported board reports CSV3 as 0, or a speculative read of kernel
  memory from a process is shown on a board with stage 1's steps in place: then the
  TTBR1 move and a kernel map without process memory come first.
- The extent tests of stage 3 find accesses that the computed sizes do not predict and
  that cannot be bounded: then a GPU address space per process comes first.
- The owner decides that SLM-OS runs only on trusted networks with trusted models: then
  stage 1 alone, or telnet off by default, is enough.

*Last updated: 25 December 2026*
