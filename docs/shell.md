# Shell

The SLM-OS shell is a line-based command interpreter for bring-up, testing and
demos. It runs on the serial console of every platform. With networking it also
serves telnet and, in `NET_SSHD=ON` builds, SSH, with up to 16 network sessions
at once.

The per-platform matrix is in [`fact-sheets/shell.md`](fact-sheets/shell.md).
Network services and commands are in [`networking.md`](networking.md), SSH in
[`ssh.md`](ssh.md), Lua in [`lua.md`](lua.md), files in
[`filesystem.md`](filesystem.md).

**There is no privilege model.** Every session can run every command, including
`poke` and `reboot`, and the telnet shell needs no login. See
[`security.md`](security.md#what-is-not-protected).

---

## Using the shell

```
slmos> help
Available commands:

Shell:
  clear        Clear screen
  help         List available commands
  reboot       Save /mnt/files and restart (reboot [force])
...
```

- `help` lists the commands in this image, grouped by category. `help <command>`
  prints that command's help text. The texts are compiled into the kernel
  (`kernel/src/help.c`), written to `/mnt/files/help/` at boot and read from
  there.
- An unknown name prints `Unknown command: <name>`. A command that returns
  non-zero prints `Command returned error: <n>`.
- A line holds up to `SHELL_MAX_LINE` (32768) bytes and `SHELL_MAX_ARGS` (16)
  words, the command included.

### Quoting

| Form | Effect |
|---|---|
| `"..."` | One word, spaces included. `\"` and `\\` stand for `"` and `\`; any other backslash stays as typed |
| `'...'` | One word, fully literal |
| A quote inside a word | An ordinary character, so `What's` is one word |

A line with an unterminated quote or too many words is refused, not cut short.

### Line editing and history

| Key | Effect |
|---|---|
| Backspace, DEL | Remove the last character |
| Ctrl+C | Drop the line |
| Up, Down | Walk this session's history; a recalled line can be edited from its end |
| Enter | Run the line |

Each session keeps its last 32 commands, up to 127 characters each
(`SHELL_HISTORY_DEPTH`, `SHELL_HISTORY_LINE_MAX`). Blank lines and a repeat of
the last command are not stored. History is lost when the session ends.

Not supported: left and right cursor movement, tab completion, reverse search,
`!!` and `!N`, pipes, redirection, job control. Scripts are written in Lua.

### Working directory

Each session has its own working directory, which starts at `/`. Relative
paths, `.`, `..`, repeated slashes and trailing slashes are resolved.

---

## Commands

The tables list every command that an image can contain. "All" means every
platform; other entries name the platform or build option. A dagger (†) marks a
command that takes the [shell lock](#commands-that-change-global-state).

### Shell

| Command | Available | Purpose |
|---|---|---|
| `clear` | All | Clear the screen |
| `help [command]` | All | List commands, or show one command's help |
| `reboot [force]` † (not with `force`) | All | Save `/mnt/files` and restart the system |
| `shutdown [force]` † (not with `force`) | All | Save `/mnt/files` and power off (see [below](#sync-shutdown-and-reboot)) |
| `sync` † | All | Write `/mnt/files` out to the SD card |

#### sync, shutdown and reboot

`sync` writes out every file in `/mnt/files`, those still open for writing
included, and waits until the SD card reports that it has finished. It returns
an error and names the reason if anything is not saved. A closed file is
already saved, so `sync` matters for open ones, such as an `xput` upload.

A write that failed since the last `sync` is reported too, once, also when the
file is closed by now or the disk was full: the file can be incomplete. `sync`
does not repeat the errors of `mkdir`, `rm` and `mv`, which changed no file
content and reported them themselves.

`shutdown`, `reboot` and `kernel activate` do the same first, and from then on
`/mnt/files` takes no more changes from other sessions. If the sync fails they
print `SYNC FAILED`, change nothing and stay up; a second try goes on if the
failure was an earlier write and the card works. They wait for a file operation
that another task has under way, at most 30 s; after that the sync counts as
failed, because that operation may hang. They do not queue for the file system:
tasks that already wait go first. When several tasks use the files without a
pause, the 30 s can also pass with nothing hung; nothing is changed then, and the
command can be repeated. Where `/mnt/files` is a RAM
disk they say so and go on.

With `force` they save nothing first, print that unsaved data is lost and go on.
`reboot force` and `shutdown force` wait for no lock and no other task, so they
work while the SD card, the file system or another session's command hangs.
Files that were closed without an error are on the card already.

Without `force`, `sync`, `shutdown` and `reboot` wait for the shell lock, so they
never land inside another session's `kernel stage` or `kernel promote`; after a
`shutdown` or `reboot` has started, neither of those can start. `reboot force`
and `shutdown force` can interrupt both, like a power cut:

- Inside `kernel promote` the card keeps a complete active kernel, the old one or
  the new one. `kernel rollback` clears what is left over
  ([Kernel replacement](#kernel-replacement-pi-5)).
- Inside `kernel stage` the active kernel is not touched. The staged image is
  incomplete, `kernel promote` refuses it, and it has to be staged again. Space
  that the incomplete image took can stay lost until a host checks the card.

`kernel activate force` skips only the save. It still waits for the shell lock
and checks the card, so it is no way out when one of them hangs.

Every session can run these commands, also one over the unauthenticated telnet
port ([`security.md`](security.md#what-is-not-protected)).

What `shutdown` does after that depends on the board:

| Board | Power-off | To start again |
|---|---|---|
| Jetson | The firmware powers the system down; the wall power falls to 0 W | Cut the power, wait **at least 45 s**, power on. Never a quick power cycle (#1329) |
| Pi 5 | The SoC resets into the Pi firmware, which halts. pi-5-2 stayed halted and drew about 1.2 W. Whether a board also switches its power off depends on its bootloader setting `POWER_OFF_ON_HALT` | Cut the power, power on |
| QEMU ARM64 | QEMU exits | |
| x86-64 | Only the CPU that runs the command halts. The other CPUs go on running and the machine stays on | Cut the power |

Checked on 2026-12-16 with an image of `aca23852` (#1561):

- pi-5-2: write, `sync`, `shutdown`, at least 48 s without power, power on: the
  file was intact in 3 of 3 runs. After `shutdown` the console stayed silent for
  10 s (checked once) and the wall power was 1.16 to 1.25 W with the outlet on.
  A file written just before a `reboot`, without `sync`, was intact too (one run).
- jetson-nano-2: `shutdown` took the wall power from 12.31 W to 0.0 W. After 50 s
  without power the board reached the shell in 48.2 s (one run).

The `force` forms and a `shutdown` while something hangs have not been run on a
board.

### Filesystem commands

| Command | Available | Purpose |
|---|---|---|
| `append <path> <content>` | All | Append text to a file |
| `cat <path> [offset] [length]` | All | Show a file: 1024 bytes by default, up to 4095 at a time. Offset and length work on mounted files only |
| `cd [path]` | All | Change directory (default `/`) |
| `cp <src> <dst>` | All | Copy a file, also between mounts. The copy is written to `<dst>.cp-tmp` and renamed over `<dst>` at the end, so a read or write error leaves `<dst>` as it was (#1609); the destination's mount needs room for both while it runs |
| `df [path]` | All | Blocks used and free, the longest file operation, and on an SD card store the longest card command, wait for the card and time with interrupts off |
| `find <path> <pattern>` | All | Find files by name; `*` and `?` are wildcards |
| `grep <pattern> <path>` | All | Lines containing a substring, with line numbers |
| `hexdump <path> [offset] [length]` | All | Hex dump, 256 bytes by default |
| `ls [path]` | All | List a directory |
| `mkdir <path>` | All | Create a directory |
| `mv <src> <dst>` | All | Move or rename |
| `put [-a] <path> <hex>` | All | Write hex-encoded bytes; `-a` appends |
| `pwd` | All | Print the working directory |
| `rm <path>` | All | Remove a file or an empty directory |
| `stat <path>` | All | Type and size |
| `touch <path>` | All | Create an empty file |
| `tree [path] [depth]` | All | Recursive listing, depth 5 by default |
| `truncate <path> <size>` | All | Resize a file |
| `wc <path>` | All | Count lines, words and bytes |
| `write <path> <content>` | All | Write a file, replacing it. Up to 4095 bytes; `\n`, `\t`, `\xNN` and similar escapes work |
| `xget-bin <path> [skip]` | All | Binary download (see [File transfer](#file-transfer)) |
| `xput ...` | All | Framed upload |
| `xput-bin <path> <total> [<have> <checksum>]` | All | Binary upload |

Commands that write work only inside a LittleFS mount, which means
`/mnt/files`. On the Pi 5 that volume is on the SD card and a closed file
survives a reboot (#1551); elsewhere it is in RAM and is
empty again after one
([what survives](filesystem.md#what-survives-a-reboot)).

### System information

| Command | Available | Purpose |
|---|---|---|
| `canary` | All | Check the stack canary of every task |
| `cpu` | All | Per-CPU state (`online`, `offline`, `retired`); on Jetson also the clock each core asks for and the speed measured |
| `cpu ndiv <9-135>` | Jetson | Diagnostic: set every core's clock multiplier (MHz = 12.8 × NDIV) and switch to manual [clock mode](#clocks-jetson). Lasts until `clocks auto`, `clocks fixed` or a reboot |
| `cpu resurrect <n>` | Pi 5 | Restart a secondary CPU that stopped. A supervisor does this on its own (`kernel/sched/cpu_supervisor.c`). Not one that is `retired`: it died three times within an hour, or with a scheduler lock held ([smp.md](smp.md)) |
| `dtb` | All | What was read from the device tree, and the `platform.h` constants in use, each labelled with its source |
| `ipc` | All | Message queue and shared buffer counters |
| `mem [buddy [order] \| heapmax-reset]` | All | Page allocator and Rust heap; `buddy` shows the free lists, `heapmax-reset` clears the longest recorded heap-lock hold (recorded in `HEAP_STATS=ON` and test images only) |
| `rng [status \| stats \| selftest \| read [n]]` | All | Random number generator state, self-test, or up to 1024 bytes |
| `telemetry [stats \| list-topics \| server ...]` | All | Telemetry topics; `server start\|stop\|status\|sessions\|kick` controls the [TCP feed](networking.md#telemetry-server-telemetryd) |
| `top [-n <iterations>] [seconds]` | All | Live dashboard |
| `uptime` | All | Time since boot |
| `vmm` | All | Page table statistics |

### Processes, scheduling and models

| Command | Available | Purpose |
|---|---|---|
| `bench <test>` † | All | Benchmarks (see [below](#bench)) |
| `eviction ...` † | All | Eviction policies and their models ([`eviction.md`](eviction.md)) |
| `infer batch on\|off\|status` † | All | Batched inference, off by default. `infer batch config <1-32> <100-100000 us>` sets the batch size and flush timeout |
| `kill <pid>` † | All | Terminate a task (see [below](#kill)) |
| `mmaptest` | ARM64 | Run the EL0 `mmap`/`munmap` smoke task |
| `model ...` † | All | ONNX models (see [below](#model)) |
| `sched ...` † | All | Scheduler policy, statistics and traces (see [below](#sched)) |
| `sleep <ms>` | All | Wait |
| `slm ...` | All | GGUF language models (see [below](#slm)) |
| `tasks` | All | List tasks: ID, name, state, priority, CPU, context switches |
| `ubench [syscall\|ipc]` | ARM64, `make kernel` with `USER_BENCH=ON`. Test kernels have the option on by default, but not the command | Cost of a system call from EL0 and of a round trip between two EL0 tasks ([`benchmarks.md`](benchmarks.md#user-mode-system-call-and-round-trip-ubench)) |
| `userelf` | ARM64 | Run the embedded EL0 hello program (that of `run hello`), wait for it and print `userelf: ok` |
| `usertest` | ARM64 | Run the EL0 smoke task |
| `ktest <tests> [repeat]` † | Test kernels | Rerun named boot tests ([`testing.md`](testing.md#running-selected-tests-filter-and-repeat)) |

### Components and messaging

| Command | Available | Purpose |
|---|---|---|
| `component ...` † | All | Components (see [below](#component-and-msg)) |
| `msg send\|list\|subscribe` † | All | Topic messages between components |

### Scripting and programs

| Command | Available | Purpose |
|---|---|---|
| `admin` | All | Admin and telemetry screen: runs `/mnt/files/admin.lua` ([`demo-admin.md`](demo-admin.md)) |
| `elftest` † | All | Check the ELF header rules (loads and runs nothing) |
| `lua [-e "code" \| <file>]` | All | Lua prompt, one line of code, or a script ([`lua.md`](lua.md)) |
| `lua-admin ...` † | All | Same, with the bindings that change global state |
| `run [<name>]` † | ARM64 | List the built-in programs, or start one in user mode (EL0), for example `run hello`. Programs take no arguments; their log lines go to the serial console. On x86-64, which has no user mode yet, `run` prints an error |

### Network

In images built with `ENABLE_NETWORKING`, the default on every platform. Behaviour and output: [`networking.md`](networking.md#shell-commands).

| Command | Available | Purpose |
|---|---|---|
| `bulk listen\|send\|status\|stop\|free` † | Networking | Board side of the bulk transfer benchmark |
| `http get <url> <dest> [sha256]` † | Networking | Download a file over plain HTTP |
| `ifconfig [<if>] [dhcp \| down \| up \| <ip> <mask> <gw>]` † | Networking | Show or set interface addresses |
| `iperf3 -s [-p <port>]` † | Networking | Start the iperf3 server |
| `iperf3d start\|stop\|status` † | Networking | Control the iperf3 server |
| `net ...` † | Networking | Bring the stack up or down, status and diagnostics |
| `netstat` | Networking | Packet counters |
| `ping <host> [count]` † | Networking | ICMP echo |
| `telnetd start\|stop\|status\|sessions\|kick` † | Networking | Control the telnet shell |
| `tcpsh ...` † | Networking | Old name of `telnetd` |
| `adduser <name> <password>` † | `NET_SSHD=ON` | Add an SSH user. Serial console only: refused in a telnet or SSH session (#1518, [`ssh.md`](ssh.md#user-management-on-the-console-only)) |
| `deluser <name>` † | `NET_SSHD=ON` | Remove an SSH user. Serial console only |
| `passwd <name> <new-password>` † | `NET_SSHD=ON` | Change an SSH password. Serial console only |
| `sshd start\|stop\|status\|fingerprint\|regenerate-host-key` † | `NET_SSHD=ON` | Control the SSH server ([`ssh.md`](ssh.md#commands)) |
| `whoami` | `NET_SSHD=ON` | `console` on the serial console, `ssh` in any network session, telnet included (#1401) |

`NET_SSHD` is off by default and is not available on x86-64.

### Hardware control and diagnostics

| Command | Available | Purpose |
|---|---|---|
| `dtb-dump` | All | Firmware device tree as hex |
| `kernel ...` † | All; useful on Pi 5 | [Kernel replacement](#kernel-replacement-pi-5) |
| `peek <phys-hex> [count]` | All | Read 1 to 256 words of physical memory |
| `poke <phys-hex> <value-hex>` † | All | Write one 32-bit word. Refuses the kernel's code and constants, which are read-only |
| `coherency regs\|litmus\|neg` † | ARM64 | [Cache-coherency litmus](#coherency) |
| `gpu ...` | ARM64 | [GPU state and switches](#gpu-arm64) |
| `hailo ...` † | ARM64 | Hailo NPU control; `help hailo` lists the verbs. [Shelved](hailo.md): inference on the NPU does not complete |
| `pmu [probe [iterations]]` † | ARM64 | Performance counter check |
| `timdiag [...]` | ARM64 | [Timer and interrupt state](#timdiag-diag-and-irqtest) |
| `emmc-bringup` † | Pi 5 | Run the SD controller bring-up and print each step |
| `macbdiag` | Pi 5, networking | Ethernet interrupt diagnostic |
| `mboxclk [<id> [on\|off]]` † | Pi 5 | Firmware clock states and rates |
| `diag <el2\|vec\|fiq\|gic\|all>` | Pi 5, `PI5_IRQ_DIAG` | [Interrupt delivery diagnostics](#timdiag-diag-and-irqtest) |
| `irqtest [noirq\|fiq]` | Pi 5, `PI5_IRQ_DIAG` | [Brief interrupt unmask probe](#timdiag-diag-and-irqtest) |
| `bpmp [ping\|clk\|pcie]` | Jetson | BPMP firmware IPC test |
| `c8 [status\|asfound\|up\|off\|dump]` † | Jetson | PCIe C8 power, link and evidence dump |
| `camstate` | Jetson | Camera clocks and power domains, from BPMP queries only |
| `cdcdiag` | Jetson, networking | USB Ethernet transmit state |
| `clocks [fixed\|auto\|emc <MHz>]` | Jetson | [Clock rates and clock mode](#clocks) |
| `csidiag` | Jetson | Capture one IMX219 frame |
| `hspdiag` | Jetson | HSP mailbox and BPMP doorbell state |
| `imx219` | Jetson | Power the camera sensor and read its ID |
| `nvcsi` | Jetson | Direct NVCSI bring-up attempt. Captures go through the camera firmware instead ([`jetson-camera.md`](jetson-camera.md)) |
| `nvgpu ...` † | Jetson | [GA10B bring-up and operator library](#nvgpu-jetson) |
| `pcietrain` | Jetson | PCIe C8 host init and link training |
| `rcediag` | Jetson | Camera firmware (RCE) handshake |
| `rtl ...` † | Jetson, networking | RTL8168 (RJ45) state, counters, registers, link tests |
| `rtldiag` | Jetson, networking | RTL8168 and C8 register probe |
| `thermal [log <ms>]` | Pi 5 | SoC temperature, ARM clock (set, measured, maximum), throttling now and since boot, and the [clock boost for SLM prompts](pi5-baremetal-status.md#cpu-clock). `log` as on the Jetson |
| `thermal [fan [auto\|<0-255>] \| log <ms>]` | Jetson | Temperatures and fan. `thermal log <ms>` prints them with per-CPU liveness on the console; `log 0` stops it |
| `xhci` | Jetson | USB controller state |
| `xhcidiag` | Jetson, networking | USB controller access probe |
| `gpu [init\|sec2\|vram\|regs]` † | x86-64 | NVIDIA GPU bring-up and registers ([`x86-64-gpu-inference-status.md`](x86-64-gpu-inference-status.md)) |
| `pci` | x86-64 | List PCI devices |

The C8 and RTL8168 commands refuse, with one line and a negative code, when the
PCIe block is not powered. The codes are in
[`fact-sheets/shell.md`](fact-sheets/shell.md#skipped--blocked).

---

## Command details

### kill

`kill <pid>` takes an ID from `tasks` and calls `task_kill()`.

| Target | Result |
|---|---|
| Waiting (mutex, sleep or message queue) | Removed from that wait, terminated, slot reclaimed |
| Ready | Removed from its run queue, terminated, slot reclaimed |
| Running on another CPU | Marked terminated. It stops when it next enters the scheduler or tries to block; the command waits for that |
| Holds a `pi_mutex` | Refused: the mutex would stay locked forever |
| The shell's own task, or an idle task | Refused |
| Created but never queued | Refused after up to 1 s; it belongs to the task that created it |
| Already terminated, or gone before the kill | Reported, not an error |
| Inside an SLM prompt (`slm prompt`, `slm ask`, the slm-runner, Lua) | Asked to stop, as `slm stop` does. The prompt gives back the prompt gate, its session, the model registry lock and its memory by its normal return path, then the task ends. The command waits up to 20 s for that, 5 s if the session is on the CPU path (launched with `--gpu cpu`, or fallen back to it) (#1636) |
| Inside a prompt that does not stop in that time | Killed by force, reported by the command and by a `[WARN]` line on the console. The prompt gate and the registry lock are given back; the session is lost and answers `needs a reload` until `slm close <session>`, then `slm launch`. Its memory stays taken until a reboot (#1641) |
| Inside a prompt that does not stop and that took a `pi_mutex` there | `Kill pending`: it cannot be forced, and ends when its prompt does |

A `kill` of a telnet or SSH session's task (`shell-tcp<N>`, `sshd-<N>`) ends
the session: the client is disconnected by a reset, so output it had not
received yet is lost, and the session's place, the file of
an upload or download that was running, and its Lua state are given back within
about two seconds (#1802, #1578). A file that another command had open is not
closed (#1500). An SSH session that has to be killed by force
inside the SSH library gives back the same, with a `[WARN]` line on the
console.

`kill <id> <wait-ms>` sets the wait (1 to 600000 ms, default 5000). The 20 s of
a session not on `--gpu cpu` are a minimum, because a GPU step that times out
and recovers by itself can take that long.

It can also report `Task terminated, but its slot could not be reclaimed`, which
is an error. How tasks, queues and waits work: [`scheduler.md`](scheduler.md).

### sched

| Form | Effect |
|---|---|
| `sched` | Active policy |
| `sched policy [<name>]` | List policies, or switch |
| `sched stats` | Counters and per-CPU utilization; AI builds add GPU dispatch counts and times |
| `sched stats gpu-reset` | Clear the GPU dispatch counters (AI builds) |
| `sched trace [start\|stop\|clear\|per-cpu]` | Record scheduler events and print them |
| `sched model ...` | Load, activate, roll back, clear or autoload a policy model (AI builds) |
| `sched ai-prio [on\|off]` | Let the AI policy set priorities (AI builds) |
| `sched aitrace [start\|stop\|stats\|clear\|dump <path>]` | AI decision trace ([`sched-trace-format.md`](sched-trace-format.md)) (AI builds) |

`heuristic` is always present. AI builds (`AI_SCHED=ON`, the default on Pi 5 and
Jetson) add `ai_mlp`, `ai_ppo` and `ai_xgb`, and on ARM64 `ai_hailo`.

### model

`model load <path>` loads an ONNX file, and `model load mnist` the built-in
model. `list`, `info`, `unload` and `swap` manage loaded models.

| Form | Effect |
|---|---|
| `model infer <name\|idx>` | Run once on zero input |
| `model infer-file <name\|idx> <path>` | Run on raw little-endian fp32 input; the file size must match the model's input |
| `model bench <name\|idx> [iterations]` | Latency |
| `model profile <on\|off\|reset\|show>` | Time per operator |
| `model use-gpu <name\|idx> <on\|off>` | Allow the GPU for this model. `gpu use inference on` is needed too |
| `model pin`, `model unpin` | Protect a model from eviction, or stop protecting it |
| `model preload`, `preload-wait`, `preload-status` | Background load, up to four at once. A preloaded file is known by its absolute path. `preload-status` lists each slot's model. `kill` of a `preload_<slot>` task waits until its load stops, then the slot shows `failed` (`its task was killed`) and the model can be loaded again; a load that was past its last check ends as if there had been no `kill`, and one that outlasts the wait ends later (the `kill` says that it is pending). A finished slot is taken for a later load when no slot is free, the oldest first |
| `model stats`, `pools`, `gpu`, `engines`, `meta <name>` | State |
| `model launch <name>` | Start a component that serves the model |

### slm

Loads and runs GGUF language models on the CPU or the Jetson GPU. Walkthroughs:
[`tutorials/slm-prompt.md`](tutorials/slm-prompt.md) and
[`tutorials/slm-models.md`](tutorials/slm-models.md). `slm help` prints the full
syntax.

| Form | Effect |
|---|---|
| `slm load <path>` | Load a file; one in `/boot/models` is used in place |
| `slm xload <name> <total>` | Load a model streamed over a network session |
| `slm list`, `info <handle>`, `unload <handle>` | Loaded models |
| `slm launch <handle> [options]` | Create a session: context size, sampler, seed, `--gpu auto\|cpu\|on`, `--threads` |
| `slm prompt <session> [--raw] [--max N] "<text>"` | Generate text |
| `slm stream <session>` | Interactive chat |
| `slm stop <session>`, `reset <session>`, `close <session>` | Stop a running prompt, clear the context, end the session |
| `slm status`, `slm stats <session> [...]` | Sessions and timing |
| `slm gpu ...` | GPU operator status, options and checks |
| `slm threads [reset \| wait spin\|wfe]` | What the CPU workers behind `--threads` did since the boot or the last reset: steps, shared loops, time working and waiting per CPU. `wait` picks how a worker waits between two loops (#1170) |
| `slm outcheck <handle>` | Compare 16 greedy tokens from the GPU with the CPU path |
| `slm trace ...` | Record a per-operator trace |
| `slm pager on <MB> [ram \| sd <dir> \| sd <slot>=<path> ...] [--verify-all]` | `WEIGHT_PAGER=ON` images only: page the weights of CPU prompts through a weight pool of `<MB>` (even, 4 to 1024), filled from the loaded model (`ram`, the default) or the SD card. `<dir>` holds `<model name>.gguf` for every loaded model, with the names of `slm list`; `<slot>=<path>` names each file. Paths are on the boot FAT partition (`0:/slmstore/models`). See [`eviction.md`](eviction.md#slm-weight-pager-1534) |
| `slm pager off \| stats \| reset` | Back to the loaded model and the old pool size; print the counters on one line (also during a prompt); empty the pool and zero the counters. A failure prints `slm pager: error: <reason>` |
| `slm runner start\|stop\|status`, `slm ask "<text>"` | Keep a model in a component and send it prompts |

`slm` takes the shell lock only for the verbs that need it, so `slm stop` works
from another session while a prompt is running.

### bench

`bench all` runs the standard set. Single tests include:

- **Scheduler and IPC:** `context`, `irq`, `ipc`, `smp`, `stealing`, `shared`,
  `idle-wakes`, `deadline`, `isolate`.
- **Kernels:** `matmul`, `conv`, `quant`, `q4kdot`, `gpu`.
- **Policies:** `eviction`, `eviction-decide`, `eviction-e2e`, and in AI builds
  `sched-policy`, `xgb-equiv`, `xgb-equiv-evict`.
- **Inference load:** `infer-stress <1-32> [iterations]`.
- **`stats`:** latency histograms.

`help bench` gives the arguments. What each test measures is in
[`benchmarks.md`](benchmarks.md), and current figures are in
[`results.md`](results.md).

### component and msg

```
component list | builtins | status <name|idx>
component run <name>
component swap <old> <new>
component send <text>
component register <name> <version> <type> [priority]
component unregister <idx>
msg send <topic> <text>
msg list
msg subscribe <topic> <component-idx>
```

`component builtins` lists the six built-in components: `counter`, `echo`,
`listener`, `sensor_monitor`, `digit_classifier` and `slm-runner`. `component
swap` stops a running component, starts another in its place and carries its
topic subscriptions over. `component register` refuses a name that is
registered already. `component unregister` refuses a component that a
task runs; `kill <pid>` ends that one.
Details: [`components.md`](components.md).

### File transfer

| Method | Use |
|---|---|
| `scripts/tools/slm-put.py` | Upload from the host; drives the commands below ([`deploy/slm-put.md`](deploy/slm-put.md)) |
| `scripts/tools/slm-modelctl.py` | Upload and activate policy models ([`deploy/slm-modelctl.md`](deploy/slm-modelctl.md)) |
| `xput begin\|resume\|chunk\|status\|finish\|abort` | Framed, checked upload on any session, the serial console included |
| `xput-bin <path> <total> [<have> <checksum>]` | Raw upload. The board answers `XPUT-BIN ready offset=<n>`, the host sends the bytes from `<n>` on with each 0xFF doubled, and the board ends with `XPUT-BIN done`. The bytes go to `<path>.xput-tmp`, which replaces `<path>` when all have arrived; the mount needs room for both. One upload at a time |
| `xget-bin <path> [skip]` | Raw download, on network sessions only |
| `put` | Small files as hex |
| `http get` | The board downloads a file itself |

A command that writes a file reports success only after the file is closed,
because LittleFS writes the end of it then (#1579). If the card refuses that,
the command prints `Not saved, closing the file failed` and returns an error;
the file then usually holds what it held before. A failed `xput finish` ends the
upload session; `xput resume` or `begin` starts a new one.

`xput-bin` ends a failed upload with `XPUT-BIN err received=<n> reason=<why>`.
`<path>` then still holds the old file, or none if there was none. After a lost
connection (`closed`, `stall`), `<path>.xput-tmp` keeps the `<n>` bytes that
arrived. After a refused write (`write`, a full card for example; `close`,
`rename`) it is removed and `<n>` is 0.

An upload goes on from `<path>.xput-tmp` only if the command names its size
(`<have>`) and the FNV-1a checksum of that many bytes, in decimal, and both
match. Otherwise the board answers `offset=0` and starts over (#1706). A
`.xput-tmp` file that no later upload picks up stays until `rm`. The name
`<path>.xput-tmp` is reserved for uploads: any file there is replaced, and a
directory there makes the upload fail.

### gpu (ARM64)

| Form | Effect |
|---|---|
| `gpu` | Driver status |
| `gpu use status` | The three switches below and their state, and whether the GPU dispatch breaker is open ([`gpu.md`](gpu.md)) |
| `gpu use inference <on\|off>` | Use the GPU for ONNX inference |
| `gpu use sched <on\|off>` | Use the GPU for the built-in `ai_mlp` scheduler model |
| `gpu use eviction <on\|off>` | Use the GPU for the MLP eviction policy; with another policy active, `on` prints a note and has no effect |
| `gpu tier [auto\|hmma\|simt\|fp32\|cpu]` | Preferred kernel variant |
| `gpu debug [on\|off\|status]` | Trace GPU dispatches (Jetson) |
| `gpu qmd-selftest` | Check the launch-descriptor encoder (Jetson) |
| `gpu read <hex-offset>` | Read a GPU register (Jetson) |

The three `use` switches are off at boot. Only Jetson has a GPU driver that
runs compute, so on other ARM64 platforms work stays on the CPU. See
[`gpu-compute.md`](gpu-compute.md).

### clocks (Jetson)

```
clocks
clocks fixed | auto
clocks emc <MHz>
```

`clocks` prints the clock mode, how often a clock changed since the mode was set,
what the clock governor is doing and why, the speed of each CPU measured over
2 ms and the clock it asks for, the memory (EMC) and GPU rates BPMP reports, and
the counters of the EMC check.

| Mode | CPU | GPU | EMC | Set by |
|------|-----|-----|-----|--------|
| auto (after boot) | 730 MHz, 1728 MHz during inference or while a CPU is busy | 306 MHz, 1020 MHz during inference | 204 MHz, 3199 MHz during inference or while a CPU is busy | `clocks auto` |
| fixed | 1728 MHz | 1020 MHz | 3199 MHz | `clocks fixed` |
| manual | as it was, or as `cpu ndiv` set it | as it was | as it was, or the requested rate as BPMP rounds it | `clocks emc <MHz>`, `cpu ndiv <n>` |

Inference means a language model prompt, an ONNX inference or an `slm` GPU check
(`outcheck`, `gpu opcheck`, `gpu actdiff`, `gpu smoke`, `gpu golden`, `gpu
profile`). Loading or launching a model raises the CPU and the EMC like a busy
CPU, but at once. A CPU is busy when it is at least 90 % loaded for 500 ms at the
low clocks, and stays busy until its load is under 20 % at the high ones, so
other work runs at the low clocks for its first 0.5 to 1 s.

The clocks go down after a hold: 1 s after the last inference or model load, and
1 s or more after the last busy CPU. That one doubles each time a CPU is busy
again within 10 s of the lowering, up to 30 s, and is 1 s again after a longer
pause. Work that the memory clock makes more than four times faster is busy at the
low clocks and not at the high ones, and without the longer hold the clocks would
change every second or two for as long as it runs.

The 204 MHz are a minimum: after memory traffic BPMP keeps the EMC higher for a
few seconds, and `clocks` says so next to the rate.

The `because` line names the reason for the clocks: the inferences and model
loads running, the busy CPUs by number, the hold, or the mode. `top` shows what
runs on a busy CPU. The `cpu load` line has the load of each CPU, in percent of
the time between the governor's last two looks, 0.5 s or more. A `-` is a CPU that
is not measured. The hold at its end is the one of the last busy CPU, 0 if there
was none: the next one is twice as long within 10 s, and 1 s later than that.

Latency figures need `clocks fixed`. A short benchmark does not load a CPU for
long enough to raise the clocks: `bench context 1 1000` reads 161-162 ns in fixed
mode and 365-367 ns in auto mode (jetson-nano-1, one boot, 2026-12-22).

The scheduling and eviction policies on the GPU don't raise the clocks, so their
latencies are measured in fixed mode. The scheduler policy (`sched policy
ai_mlp`, `gpu use sched on`, off by default) took 682-683 µs per dispatch on
average at idle clocks and 148 µs in fixed mode, 4.6 times less (jetson-nano-1,
one boot, 2026-12-22, two runs of 48-49 dispatches each).

`clocks fixed` returns only when all three clocks read back at their high rate,
the CPU's on every core. If one does not follow, it prints `FAILED` and the mode
is not fixed. A benchmark in fixed mode is valid if `clocks` still
shows 0 clock changes afterwards. That number counts the governor's own changes
and the EMC drops that the check every 2 s finds. It does not count a GPU clock
that something else changed; the rates `clocks` prints show that, if it is still
so when they are read.

The governor makes every one of these changes, so `clocks fixed`, `clocks auto`,
`clocks emc <MHz>` and `cpu ndiv <n>` need it running. Without it they print
`FAILED` and why. Only `cpu ndiv` also works if there has been no governor since
boot.

How it works: [jetson-bringup.md](jetson-bringup.md#clock-governor-39).

### nvgpu (Jetson)

The kernel brings the GPU up at boot. These verbs inspect or repeat that work:

| Form | Effect |
|---|---|
| `nvgpu info` | Bring-up state |
| `nvgpu cold [<step>]` | Run the cold bring-up, all of it or up to a step |
| `nvgpu cold check` | Compare the scheduler and eviction pipelines with the CPU |
| `nvgpu cold cg [on\|off]` | GPU clock gating: state and register read-back, or switch it for a power comparison (on at boot) |
| `nvgpu run-mnist` | Run MNIST on the GPU |
| `nvgpu oplib status` | Operator library state |
| `nvgpu oplib cold` | Attach the operator library to the GPU channel |
| `nvgpu weights-pool status` | GPU weights pool usage |
| `nvgpu wait` | Pauses between polls of a GPU-program step: count, total and mean length (about 16 us when the CPU sleeps through them). A pause includes any time the task was preempted in it, so the mean is reliable only on an otherwise idle board. Builds that spin instead (`JETSON_HW_TICK=OFF`, `SECONDARY_PREEMPT=OFF`) say so |

`help nvgpu` and the usage lines list the lower-level verbs.

### Kernel replacement (Pi 5)

`kernel` installs a new kernel on the Pi 5 boot partition and tries it once
before making it permanent.

| Form | Effect |
|---|---|
| `kernel status` | Boot volume and staged image |
| `kernel stage <path>` | Copy an image of up to 16 MB to `0:/tryboot.img`, and its SHA-256 to `0:/tryboot.sha` |
| `kernel activate [force]` | Save `/mnt/files` ([as `reboot` does](#sync-shutdown-and-reboot)), arm the firmware's one-shot tryboot and reset. The firmware then uses `tryboot.txt` (`deploy/pi5/tryboot.txt`) for one boot. Refused when the card could not boot that way ([below](#what-kernel-activate-checks)) |
| `kernel promote` | Make the staged image the active kernel, `0:/kernel_2712.img`. Refused, with the active kernel unchanged, when `tryboot.sha` is missing or does not match `tryboot.img` |
| `kernel rollback` | Delete the staged image and clear the tryboot flag |

#### What `kernel activate` checks

When tryboot is armed and the firmware finds no usable `tryboot.txt`, it does not
fall back to `config.txt`. A Pi 5 stayed silent over several cold power cycles
after that (#462, #1572). `activate` therefore reads the card first and refuses,
naming the file to fix, unless all of this holds:

- `tryboot.txt` is there, can be read, and is smaller than 4096 bytes. Its last
  `kernel=` line is `kernel=tryboot.img`, and it has no `include`, no
  `os_prefix` and no `[section]` other than `[all]`, not even at the start of a
  comment.
- The file that its last `armstub=` line names, if any, is there and not empty.
- `autoboot.txt` is absent: it can send the tryboot to another partition.
- `tryboot.img` passes the same checks as in `promote`: it matches
  `tryboot.sha`, and its clusters are sound and its own.

**Kernels built before the #1572 fix have no such check: their `kernel activate`
arms tryboot on any card with a `tryboot.img`.** `kernel status` shows the sha of
the running kernel. If it may be an older one, look for `tryboot.txt` on the card
by hand, or deploy a current kernel first.

A refusal arms nothing, writes nothing and leaves `/mnt/files` usable. `force`
skips only the save of `/mnt/files`, never these checks.

Not checked:

- The other settings in `tryboot.txt`. They must repeat those of the `config.txt`
  that boots the board.
- A section name further into a comment. The firmware has taken `# [tryboot]` in
  a comment for a section.
- The device tree files, and whether the staged image is a kernel that boots on a
  Pi 5.

#### What `kernel promote` guarantees

`promote` switches kernels with one 512-byte write: it points the directory
entry of `kernel_2712.img` at the staged image's clusters. Power lost before
that write leaves the old kernel, after it the new one, and either is complete
(#1552). The old kernel is deleted afterwards; none is kept. The guarantee
assumes that the card finishes or drops a single block write and does not
damage blocks it was not writing. On a Pi 5, 24 power cuts during `promote` were
followed by 24 good boots (`evidence/promote-powercut-1552/RESULTS.md`).

A power cut during `promote` can leave `tryboot.img` or a temporary
`kernel_2712.old` naming the same clusters as the active kernel. The board
boots, and `kernel status` then prints a warning. **Run `kernel rollback` before
the card is used in another system** (an SDWire host, or Pi OS on a dual-boot
card). `kernel stage` and `kernel promote` clean up as well.

When the power went after the switch, the staged kernel is already the active
one and only the clean-up is missing. `kernel rollback` then says that the
promote "had already switched", removes the left-over names and keeps the new
kernel: it does not bring the old one back. `kernel promote` does the same
clean-up and reports success; it does not ask for the image to be staged again.

Another system does not know that the names share clusters:

- Overwriting, replacing or deleting `kernel_2712.img`, `tryboot.img` or
  `kernel_2712.old` there frees the shared clusters. If a name that is left
  belongs to the active kernel, the next file written can destroy it.
- `fsck` treats the shared clusters as damage and may cut off or copy either
  file. Pi OS can run it by itself on partition 1 while it boots.
- Renaming `kernel_2712.img` and copying a new one is safe for the new kernel
  and for the renamed file.

If the card was edited before the clean-up, the `kernel` commands free the
clusters behind a left-over name only when no other file or directory uses any
of them. Otherwise they remove only the name and say so. The clusters may then
be lost until a host checks the card. `promote` refuses a staged image that
shares clusters with another file. These checks protect the files that are on
the card at that time; they cannot restore what the other system has already
overwritten. `stage` and `promote` need a FAT32 boot partition.

On other platforms the command is present but reports that there is no boot
volume.

### timdiag, diag and irqtest

`timdiag` prints the timer, interrupt controller and interrupt mask state. Its
"WFI timer wake: NOT VIABLE" line is a fixed string and is wrong on Jetsons with
the patched BL31 (#1537).

**These forms can stop a board:**

- **`timdiag fiq`** (Jetson, QEMU) writes a Group 0 interrupt register, which
  may crash a Jetson if the EL3 firmware traps the access. Plain `timdiag`
  skips this test.
- **`irqtest` and `irqtest fiq`** (Pi 5, `PI5_IRQ_DIAG`) unmask interrupts for
  about 100 µs. In a build without `SECONDARY_PREEMPT=ON` a timer interrupt in
  that window hangs the system, and only a power cycle recovers it. The command
  warns and waits 5 seconds first. `irqtest noirq` does not unmask and is safe.

Pi 5 builds with `PI5_IRQ_DIAG` also have `timdiag sgi`, `timdiag bypass` and
`timdiag smc`. How to read them:
[`pi5-armstub-track-c.md`](archive/investigations/pi5-armstub-track-c.md) and
[`pi5-stage25-irqtest-findings.md`](archive/investigations/pi5-stage25-irqtest-findings.md).

### coherency

Measures whether ordinary cacheable memory is coherent between CPUs (#1193).
The patterns are defined in
[`litmus-spec.md`](archive/coherency-gauntlet/litmus-spec.md) and the outcome is
[ADR 0007](adr/0007-cross-cpu-coherency.md). Code: `kernel/src/coherency.c`,
`kernel/include/coherency_litmus.h`; tests: `kernel/tests/test_coherency.c`.

| Form | Effect |
|---|---|
| `coherency regs` | System, cache and ID registers of every CPU, as raw values |
| `coherency litmus [scale]` | Patterns P1 to P6, S1 and S2 over the online CPUs. `scale` divides the iteration counts |
| `coherency litmus [scale] rowtime` | Same, plus a `ROWT` line with the time of each row |
| `coherency neg [scale]` | Negative controls, reported but not judged |

**Reading `litmus`.** Each row is `pattern cpus iters forbidden timeouts ms`.
`cpus` is `A>B` for a pair (A writes), `w<W>/<lo>-<hi>` for P4, and
`<lo>-<hi>` for P6. The run ends with `coherency: PASS` or
`coherency: FAIL (n rows)`. A P row fails in any of these cases:

- It saw a forbidden outcome.
- A participant made no progress for 1 s.
- It is weak, meaning it could not have caught a fault: a P1 or P2 reader
  observed nothing (`observed=0`), or a P4 reader never saw a write land between
  its two reads (`coverage=weak`).
- It is held (`held=1`): the P1 or P2 writer had to wait for its reader before
  the last store. Only the QEMU build accepts a held row, because a QEMU virtual
  CPU can stand still for a whole row (#1230).

S1 and S2 are P2 and P3 without their barriers and are never judged. The `SENS`
lines say for which CPU pairs they showed reordering. Only there do P2 and P3
prove that the barriers were needed.

**Reading `neg`.** The controls read through a Non-shareable alias, through a
Non-cacheable alias, and with the reader's data cache off. Only the last is sure
to show stale data on hardware. QEMU models no caches, so it never shows any.
After about three runs on six CPUs the command asks for a reboot, because each
row uses memory once.

---

## Multi-Session Shell

The serial console is session 0. Each telnet or SSH connection gets a session
from a pool of `MAX_TCP_SHELL_SESSIONS` (16) and its own shell task. When the
pool is full, a new telnet connection gets "Too many sessions" and is closed.

```
slmos> telnetd start
[TCPSH] Listening on 0.0.0.0:2323 (unauthenticated — trusted networks only)
telnetd: listening on port 2323
```

From the host, `telnet <address> 2323` or `nc <address> 2323` connects.
Operating the servers is covered in [`networking.md`](networking.md#telnetd)
and [`ssh.md`](ssh.md), QEMU port forwarding in
[`networking.md`](networking.md#port-forwarding).

- **Autostart:** telnet starts at boot on Pi 5 and Jetson
  (`NET_TELNETD_AUTOSTART`, on by default there) and has no login. The code also
  reads `/etc/telnetd.conf`, but no mount provides `/etc` (#1399).
- **Per session:** working directory, history, Lua state, upload state, terminal
  type and window size.
- **Output:** command output goes to the session that ran the command. Kernel
  log lines go to the serial console only. A few hardware diagnostics print with
  `uart_printf()` and so also appear only there.
- **Input wait:** a telnet session with no input for 20 ms sleeps a tick at a
  time, so an open session does not keep CPU 0 busy; the next byte is read
  within about a tick ([`scheduler.md`](scheduler.md#waiting-for-shell-input),
  #1543).
- **Pasted input:** lines sent together with a command go to that command if it
  reads input (`slm stream`, the Lua REPL, `slm.read_line()`, `top`), and to the
  shell when it ends (#1872). In text input CR LF counts as one Enter over
  telnet and SSH. `xput-bin` reads raw bytes: over SSH its command line must end
  with a single LF or CR, or the LF of a CR LF counts as the first file byte.
- **Known limit:** the telnet shell stops serving after about 50 sessions in one
  boot (#1107).

### Telnet protocol

The server negotiates ECHO, SGA, NAWS and TERMINAL-TYPE (`kernel/src/telnet.c`).
A plain `nc` client shows the 12 negotiation bytes as garbage and then works.

| From the client | Effect |
|---|---|
| IAC IAC | One 0xFF data byte |
| IAC IP | Ctrl+C: drops the input line and sets the session's interrupt flag |
| IAC AYT | The server answers `[SLM-OS]` |
| NAWS, TERMINAL-TYPE | Window size (80×24 until then) and terminal type of the session |

### Commands that change global state

A command whose table entry has `mutates = true` (marked † above) runs under one
priority-inheriting mutex, so two sessions cannot change global state at the
same time. Other commands do not wait for it: two sessions can run `write`,
`append`, `put` or `xput` at once, each with a buffer of its own (#1703).

The lock is released while a command waits for input (`slm stream`, `slm xload`,
`slm.read_line()` under `lua-admin`), so another session's command can run
during that wait. A command that waits for its client to accept output keeps the
lock. If a client accepts nothing for 60 s over SSH while another command waits
for the lock, its session is closed ([`ssh.md`](ssh.md)). Over telnet the limit
is 2 s, whether or not a command holds the lock. `slm prompt` does not hold the
lock while it generates, but it blocks every other prompt: over SSH it is
stopped, and its session closed, when its client accepts nothing for 60 s.

### Console output from several CPUs

`kprintf.c` guards the UART with an IRQ-saving spinlock. Once `vmm_init()` has
enabled hardware locking it excludes other CPUs on every platform, so secondary
CPUs may print. Output from different CPUs can interleave between calls, not
inside one.

---

## Implementation

| File in `kernel/src/` | Content |
|---|---|
| `shell.c` | Command table, parser, dispatch, line reader, `shell_run()` |
| `shell_fs.c`, `shell_sys.c`, `shell_exec.c`, `slm_shell.c` | Most command handlers |
| `net_shell.c`, `lua_shell.c`, `kernel_cmd.c` | Commands registered at run time |
| `shell_session.c` | Session pool and per-session state |
| `shell_io_uart.c`, `shell_io_tcp.c` | Console and telnet input and output; SSH uses `kernel/net/ssh/shell_io_ssh.c` |
| `tcp_shell_server.c`, `telnet.c` | Telnet listener and protocol |

`shell_start()` creates the console shell task, pinned to CPU 0. It first runs
`shell_init()`, which registers the commands, loads the models named in
`/mnt/files/preload.conf`, replays the policy autoload and starts the autostart
servers. `shell_run()` then reads lines and runs commands.

A command handler writes with `shell_puts()` and `shell_printf()`, which go to
the current session through its `struct shell_io`.

### Adding a command

1. Add an entry to `builtin_commands[]` in `kernel/src/shell.c`, or call
   `shell_register_command()` with a `shell_cmd_t` (at most 48 of these in one
   image).
2. Choose a category from `shell_cmd_category_t` in `kernel/include/shell.h`.
   Keep each category together in the table and alphabetical;
   `test_builtin_commands_grouped_and_sorted` checks the built-in table.
3. Set `mutates` if the command changes state that other sessions share.
4. Add help text to `kernel/src/help.c` and a row to the tables above.

---

*Last updated: 26 December 2026*
