# Getting Started with SLM-OS

The first run: boot SLM-OS in QEMU, use its shell, run the demo and the test
suite, and attach a debugger. It assumes the tools from [`setup.md`](setup.md)
are installed; build targets and options are in [`building.md`](building.md).
Everything here runs on a workstation or in a container, with no board. In the
reference container (Ubuntu 24.04, 6 CPUs) the first `make run` reached the
shell about two minutes after a fresh clone, most of it the first build.

SLM-OS is a bare-metal operating system for running small language models and
learned kernel policies on edge boards. It has a preemptive SMP scheduler, a
virtual filesystem, a CPU ONNX engine and a GGUF language-model runtime (on
the Jetson GPU as well), a component system with a publish/subscribe message
router, networking, and an in-kernel shell with Lua scripting. What runs on
which platform is in [`fact-sheets/README.md`](fact-sheets/README.md); the
architecture is in [`architecture.md`](architecture.md).

| Platform | `PLATFORM=` | Where it runs |
|---|---|---|
| QEMU ARM64 | `QEMU_VIRT` (default) | QEMU `virt`; the development target, no board needed |
| x86-64 | `X86_64` | QEMU `q35` from a GRUB ISO; also bare-metal x86-64 |
| Raspberry Pi 5 | `RASPI5` | The board, from an SD card |
| Jetson Orin Nano Super | `JETSON_ORIN_NANO` | The board, UEFI-direct from NVMe (ADR 0018) |

---

## Boot to the shell

```bash
make run
```

builds the kernel if needed and boots it in QEMU with 4 CPUs and 1 GB. The
boot log ends with:

```
SLM-OS Debug Shell
Type 'help' for available commands.
slmos>
```

Press Ctrl-A then X to quit QEMU. `make shell` is the same target.
`make run PLATFORM=X86_64` boots the x86-64 kernel the same way.

`make run` also gives the guest a user-mode network and forwards host port
2323 to the guest's telnet port. On QEMU neither the network nor the telnet
server starts at boot (on Pi 5 and Jetson both do), so for a second shell run
these at the console first:

```
slmos> net init
slmos> telnetd start
```

then `telnet 127.0.0.1 2323` from another terminal on the host (the client is
in the `telnet` package, not in the setup list)
([`shell.md`](shell.md); the telnet shell is unauthenticated,
[`security.md`](security.md)).

### First commands

`help` lists every command; `help <command>` gives its usage. Some to start
with:

| Command | Shows |
|---|---|
| `cpu` | Each CPU: online, exception level, current task, scheduler counters |
| `mem` | Physical pages and the Rust heap |
| `tasks` | Every task: id, state, CPU, priority |
| `uptime` | Time since boot |
| `ls /mnt/files` | The RAM-disk files: demo scripts, the help tree (`help/`), `models/` |
| `component builtins` | The built-in components (six) |
| `model list`, `model pools` | Loaded ONNX models (MNIST is preloaded at boot) and the model memory pools |
| `sched policy` | Scheduling policies, and `sched policy <name>` to switch |
| `bench context`, `bench ipc` | Kernel micro-benchmarks (what they measure, and their figures against Linux: [`results.md`](results.md), "Kernel micro-benchmarks") |
| `lua` | Lua REPL; `lua -e "<code>"` runs one expression |

The full command reference is [`shell.md`](shell.md); Lua is in
[`lua.md`](lua.md).

### The demo

```
slmos> lua-admin /mnt/files/demo.lua
```

runs the industrial-IoT demo: it starts the `sensor_monitor` component,
publishes sensor readings through the message router, hot-swaps the component
with its subscriptions carried over, and classifies a digit with the MNIST
model. It takes about 13 s. It needs `lua-admin`: under the plain `lua` command
it stops at step 2 with `attempt to call a nil value (field 'component_run')`,
because starting components is an admin binding (the script's own usage line
still says `lua`, #1483). Two lines of its output show
a known defect: `[msg] publish: topic name too long (max 15 bytes)`, and the
summary's `Alerts seen: 0`. The component's alert topic,
`/alerts/threshold`, is longer than the router's 15-byte topic limit, so the
alerts are refused (#1397). The other embedded scripts are listed in
[`lua.md`](lua.md) and [`demo.md`](demo.md) (which still says `lua` for this
script, #1483).

---

## Run the tests

```bash
make test
```

runs the host checks, the host unit tests (GA10B and other GPU and tool
tests), the Rust runtime's host tests and then the boot-test kernel in QEMU, and ends with:

```
Test Results:
=============
PASSED - All tests passed (exit code 0)
```

The QEMU output is in `build/test-output.log`. In the reference container it took
7 min 8 s from `git clone` to `PASSED`. What each stage is, the timeouts and
the memory guard are in [`building.md`](building.md#what-make-test-runs);
`make test PLATFORM=X86_64` runs the x86-64 suite. Writing tests, running a
subset, and the known hardware failures are in [`testing.md`](testing.md).

---

## Debug with GDB

In one terminal:

```bash
make debug
```

starts QEMU paused with a GDB server on port 1234. In a second terminal:

```bash
make gdb GDB=gdb-multiarch
```

attaches GDB with the kernel's symbols (`build/kernel/slmos.elf`). QEMU stops
before the first instruction, at `real_start`; `b kernel_main` then `c` stops
at the C entry point. `make gdb` alone runs the ARM toolchain's
`aarch64-none-elf-gdb`, which does not start on Ubuntu 24.04 (it needs
`libncursesw.so.5`), hence `GDB=gdb-multiarch` (checked in the reference
container: attach, breakpoint on `kernel_main`, continue). A crash address from
a fault dump maps to a source line with
`aarch64-none-elf-addr2line -e build/kernel/slmos.elf <address>`. For x86-64,
`make debug PLATFORM=X86_64` and
`gdb-multiarch build/kernel/slmos.elf -ex 'target remote :1234'`.

---

## Next steps

- Change something: [`code-review-standards.md`](code-review-standards.md) for
  what review checks, the project [`CLAUDE.md`](../CLAUDE.md) and
  [`kernel/CLAUDE.md`](../kernel/CLAUDE.md) for the rules every change follows,
  and [`tutorials/component.md`](tutorials/component.md) for a first component.
- Run a language model: [`tutorials/slm-models.md`](tutorials/slm-models.md).
- Put SLM-OS on a board: [`deploy/README.md`](deploy/README.md) (Pi 5 SD card,
  Jetson UEFI-direct, x86-64 SSD) and [`lab-operations.md`](lab-operations.md).
- When something goes wrong: [`troubleshooting.md`](troubleshooting.md).
- The full reading order: [`README.md`](README.md).

## Repository layout

| Path | Contents |
|---|---|
| `kernel/` | C kernel: boot, memory, scheduler, drivers, networking, GPU, shell, tests (`kernel/tests/`) |
| `runtime/` | Rust runtime: model memory, ONNX engine, language-model runtime, policies, message router |
| `user/` | The EL0 user program embedded in the kernel (`user/hello/`) |
| `scripts/` | Lua demo scripts, build and deploy scripts, CUDA sources (`scripts/cuda/`), CI scripts (`scripts/ci/`) |
| `host-tools/` | Host-side harnesses and tools (GA10B/GSP harness, GGUF inspector, Hailo tools) |
| `tools/` | Third-party firmware patches (the patched TF-A BL31 for Pi 5 and Jetson) |
| `deploy/` | Board files, such as the Pi 5 `config.txt` |
| `models/` | Test models (`models/test/`) |
| `bench/` | Benchmark inputs and harnesses (`bench/475/`, the language-model comparison) |
| `cmake/` | CMake toolchain files and build-info generation |
| `docs/` | Documentation; [`docs/README.md`](README.md) is the index |

## Reference cache

Code comments cite third-party sources (NVIDIA L4T nvgpu, Mesa NVK, nouveau,
HailoRT, Linux, Raspberry Pi firmware, Arm Trusted Firmware and others) as
`~/slmos-ref/<vendor>/<file>:<line>`. These copies live in a local reference
tree on the developer's machine, not in the repository: keeping third-party
source out of the public repository keeps its size and licensing simple. The
tree is not needed to build or run SLM-OS; it is useful only when following
those citations. Its vendor folders are `nvidia/`, `nouveau/`, `mesa/`,
`hailo/`, `tegra-l4t/`, `linux/`, `rpi/`, `circle/`, `uboot/`, `kexec/` and
`tf-a/`, with SLM-OS's own investigation notes and traces under
`derivatives/` (`notes/`, `hailort-traces/`, `shaders/`). Its layout is described in `~/slmos-ref/README.md` on a machine
that has it. The rule for adding files to it is in the project
[`CLAUDE.md`](../CLAUDE.md), "Reference File Cache".

---

*Last updated: 8 December 2026*
