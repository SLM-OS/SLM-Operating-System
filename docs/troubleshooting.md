# Troubleshooting

Symptoms and what to do about them, for development on a workstation and on
the lab boards. Jetson boot problems have their own pages:
[`jetson-boot.md`](jetson-boot.md), "Troubleshooting",
[`deploy/jetson-uefi-direct.md`](deploy/jetson-uefi-direct.md#troubleshooting)
(deploy and boot path) and
[`jetson-bringup.md`](jetson-bringup.md#troubleshooting) (bring-up messages);
lab-side problems (power, serial, SDWire, the recovery strap) are in
[`lab-operations.md`](lab-operations.md#troubleshooting). Known open bugs are GitHub issues; search them before
debugging (`gh issue list --search "<words>"`).

---

## Setup and build

### `aarch64-none-elf-gcc: command not found`, `cargo: command not found`, or `[MISSING]` in `make check-tools`

The toolchains are not on PATH in this shell. Shells that load no profile
(scripts, IDE tasks, agent shell tools) do not read `~/.bashrc`; put the PATH
line in `~/.profile` as well and run make through a login shell,
`bash -lc 'make test'` ([`setup.md`](setup.md#5-path-for-every-kind-of-shell)).
`make check-tools` exits 1 and ends with `Missing required tool(s): ...`
naming each one; `[WARN]` lines are optional tools and do not fail it.

### x86-64: CMake warns `ENABLE_GSP_FIRMWARE=ON but /lib/firmware/nvidia/ga107/gsp not found`

The x86-64 kernel embeds NVIDIA's GA107 GSP firmware for the discrete GPU from
that directory. Without it the kernel builds and runs, and GSP bring-up finds
no firmware. `-DENABLE_GSP_FIRMWARE=OFF` (in `EXTRA_KERNEL_CMAKE_ARGS`) builds
the same image without the warning. To embed the firmware, install it and build
again; no clean is needed:

```bash
sudo apt install -y linux-firmware-nvidia-graphics zstd
make kernel PLATFORM=X86_64
```

### A newly installed file or tool is not picked up

CMake caches what it found at the first configure (the GA10B firmware
directory, the operator library). After installing something the configure looks for, run
`make kernel-clean` (or `make kernel-test-clean`). A change of `PLATFORM` or
of any Make option needs no clean: the build directory is reconfigured
automatically ([`building.md`](building.md#when-a-build-directory-reconfigures)).

### Jetson build prints `WARNING: no SASS ... The SLM GPU path will be CPU-only`

Expected without `nvcc`: the image builds and boots, with every GPU consumer
on the CPU. A GPU image needs CUDA 12.0 and the GA10B firmware
([`setup.md`](setup.md#7-optional-extras)). With another CUDA release,
`make oplib-shaders` stops with exit code 3 (the kernels are pinned to 12.0,
ADR 0004); `ALLOW_CUDA_MISMATCH=1` overrides it.

### Warnings from `kernel/lib/lua/` and `lua_slm.c`

Expected on every build: the `lua` library target (vendored Lua plus
`lua_slm.c` and `lua_shell.c`) builds with `-Wno-error`; it prints
`-Wpedantic` warnings from the vendored `ljumptab.h` and `-Wcomment`
warnings from `lua_slm.c`. A warning
anywhere else stops the build (`-Werror`).

### Two builds interfere, or the runtime was built with the wrong features

Every build in one checkout shares `runtime/target` (#941), so two `make`
runs at once in the same checkout can mix cargo features, even with different
`BUILD_DIR`s. Run one build at a time per checkout, or use a second worktree.

### `ld: cannot open output file slmos.elf: Permission denied`

A QEMU or GDB process still holds the file. Find it with
`pgrep -a qemu-system`, stop it (`kill -TERM <pid>`), then
`make kernel-clean` and rebuild. The Makefile's `check-build-dir` step catches
most cases by itself.

### `aarch64-none-elf-gdb: error while loading shared libraries: libncursesw.so.5`

The ARM toolchain's GDB is linked against ncurses 5, which Ubuntu 24.04 no
longer packages. Use `gdb-multiarch` (setup step 2): `make gdb GDB=gdb-multiarch`.

### x86-64 `make run` or `make test` fails at the ISO step with no message

The Makefile runs `grub-mkrescue` with its errors discarded. Running it by hand
shows the cause, for example
`grub-mkrescue -o /tmp/t.iso build/kernel-test/iso`; the usual one is a missing
`grub-pc-bin` (the x86-64 ISO uses a BIOS-compatible GRUB stage, so it is
needed on 64-bit hosts too) or a missing `xorriso` or `mtools` (setup step 2).

### Rust: `toolchain '1.94.1' is not installed`, or the targets are missing

`rust-toolchain.toml` pins Rust 1.94.1 with both bare-metal targets, and
`rustup` installs them on first use. Without network access that fails; run
`rustc --version` once in the repository root while online. No
`rustup target add` is needed.

---

## `make test`

### `TIMEOUT - Tests did not complete within 600s`

The QEMU suite did not finish. A heavily loaded host can be the cause (#1446);
rerun with `make test TEST_TIMEOUT=1200`. If it times
out again, the last lines of `build/test-output.log` name the test that hung.
Run that test alone with
`make kernel-test TEST_FILTER=<name>` ([`testing.md`](testing.md), "Running Selected
Tests").

### `make test` fails with exit code 137 and the log ends in `Killed`

The `systemd-run` scope's memory cap (`MemoryMax=3G`) stopped QEMU. A QEMU
process far above a few GB of RSS is a runaway; stop it. Never run QEMU by hand
without the same guards ([`building.md`](building.md#what-make-test-runs)).

### A failure before `Running kernel tests...`

A host check, `runtime-test` or `test-ga10b-bringup` failed, and `make` stopped
before the QEMU suite. The line above the failure names the target; each can
be run alone (`make runtime-test`, `make test-ga10b-bringup`,
`make check-<name>`).

### A test fails once and passes on the next run

Some tests are known to be intermittent; each has an issue. Search for the
test name in the issues before debugging, and see [`testing.md`](testing.md),
"Known Failures on Hardware".

### Network tests fail

The QEMU suite's DHCP and DNS tests need QEMU's user-mode network to reach
the host's resolver ([`testing.md`](testing.md), "Network Requirement").

---

## QEMU and the shell

### The kernel hangs with no output

Boot it under the debugger: `make debug` in one terminal,
`make gdb GDB=gdb-multiarch` in another (QEMU waits at the first instruction,
`real_start`), then `b kernel_main` and `c`; `si` steps one instruction. If `kernel_main` is never reached, the fault is in
`kernel/arch/arm64/boot.S`.

### Exception at address 0x0

```
[EXCEPTION] Instruction Abort
  ELR: 0x0000000000000000
```

A call through a null or corrupted function pointer, or a corrupted saved
context. Map other addresses in the dump to source lines with
`aarch64-none-elf-addr2line -e build/kernel/slmos.elf <address>`.

### `lua /mnt/files/demo.lua` stops with `attempt to call a nil value (field 'component_run')` <!-- lua-admin-usage: ok -->

The demo starts components, which is an admin binding: run it with
`lua-admin /mnt/files/demo.lua`, as its usage line, `help lua` and
[`demo.md`](demo.md) say (#1483). A build older than #1397 also prints
`topic name too long (max 15 bytes)` for each alert and ends with
`Alerts seen: 0`; the alert topic is `/alerts/thresh` now.

### `[msg] publish: topic name too long (max 15 bytes)`

The message router refuses a topic name longer than 15 bytes, on subscribe and
publish (#69). Use a shorter topic.

### Telnet to `127.0.0.1:2323` is refused under `make run`

QEMU builds start neither the network nor the telnet server at boot (Pi 5 and
Jetson start both). Run `net init`, then `telnetd start`, at the console;
`telnetd start` alone answers `network not initialized (run net init first)`.

---

## Scheduler

### A task never runs

The task is blocked, pinned to a CPU that never schedules it, or created and
destroyed before it ran. Check its state with `tasks` and its CPU with `cpu`;
use `CPU_AFFINITY_ANY` unless pinning is needed. A test that times out waiting
for a task must call `scheduler_terminate_task()` before `task_destroy()`, or
the unterminated task leaks onto its CPU's run queue
([`kernel/CLAUDE.md`](../kernel/CLAUDE.md)).

### Priority inversion

Use `pi_mutex_t` (`kernel/include/pi_mutex.h`), not `spinlock_t`, for a lock
held across a blocking operation. Priority inheritance is one level deep
(#1121).

### Random crashes after a context switch

The `struct task` or `struct cpu_context` layout and the assembly disagree.
Both `context.S` files take their offsets from `kernel/include/task_layout.h`,
and `task.h` checks each one with `_Static_assert`, so a mismatch fails the
build; look for hand-written assembly elsewhere that uses literal offsets.

### A hang or report from lockdep in a test kernel

Test kernels run lockdep-lite, which prints one `LOCKDEP:` line per problem
([`lockdep.md`](lockdep.md)).

---

## Memory and models

### `model load` or `slm load` fails, or a pool runs out

Sizes are per platform in `kernel/include/config.h`:

| | QEMU, x86-64 | Pi 5 | Jetson |
|---|---|---|---|
| Model weight pool | 256 MB | 512 MB | 1024 MB |
| Model workspace pool | 128 MB | 256 MB | 256 MB |
| Rust heap (`RUST_HEAP_MB`) | 4 MB | 256 MB | 1024 MB |
| `/mnt/files` (RAM disk; on Pi 5 the RAM copy of the SD card store) | 32 MB | 32 MB | 64 MB |
| Task stack (`STACK_SIZE`) | 256 KB | 256 KB | 256 KB |

Pools allocate 2 MB blocks and are capped at 1024 MB each. `model pools` shows
their use; unload models after use (`model unload <name>`). An ONNX model can
have at most 2 MB of weights; a larger one is refused with a message that gives
its size and the limit (#1790). One with more than 12 nodes or 16 initializers
is truncated instead of refused (#1478). The language-model registry does not use these pools; it maps the
GGUF file directly.

### Stack overflow during model load or inference

Task stacks are 256 KB, sized for the Qwen2.5-1.5B forward pass; the scheduler
checks the live stack pointer against the task's stack at every switch and
panics naming the task. Do not lower `STACK_SIZE` without measuring the
deepest path ([`kernel/CLAUDE.md`](../kernel/CLAUDE.md), "Task Stack Sizing").

### ONNX tensor names not found (`WeightNotFound`)

The ONNX parser keeps names up to 39 characters (`NAME_LEN` 40 in
`runtime/src/loader/onnx_parser.rs`); longer names are truncated and stop
matching. The supported operators and limits are in
[`onnx-support.md`](onnx-support.md).

### `slm load` reports `file too large`

The GGUF must fit one physical allocation: the cap is
`MAX_PLAUSIBLE_GGUF_BYTES` (2 GiB) in `runtime/src/slm/registry.rs`. Use a
smaller quantization of the model. Lifting the limit is #550.

### `slm load` reports `failed to parse` for a good GGUF

The file is truncated or corrupt (re-fetch it with `scripts/fetch-slm.sh`, which
checks its hash), it is not GGUF v3, or all four registry slots are full: a
full registry is misreported as a parse failure (#1472); `slm unload` one.

### `slm launch` reports `session_open failed`, or `slm prompt` runs out of memory

With the model loaded and fewer than four sessions open, `slm launch: session_open
failed (... or KV cache OOM)` means the KV cache doesn't fit the free Rust heap
(table above). It needs `2 × n_layers × n_kv_heads × head_dim × ctx × 2` bytes,
in two equal pieces. A prompt allocates further buffers; without room for them
`slm prompt` prints `[slm] not enough memory for the prompt's buffers` and fails
with `rc=-1`. Lower `--ctx` at `slm launch`, or `slm close` another session. The
system and the other sessions go on (#1698). The slm-runner answers
`err=open-failed` in the first case and `rc=-1` in the second.

After a failed GPU step the session needs a KV cache and work buffers for the CPU,
which it allocates only then. Without room for them, a console line says so, the
prompt ends (`stop=no-logits`), the conversation starts again from empty, and the
next prompt tries the CPU again. Loading models is described in
[`tutorials/slm-models.md`](tutorials/slm-models.md).

### Jetson: `slm launch --gpu on` is refused, or everything runs on the CPU

The image was built without the GPU kernels or without the GA10B firmware
(the boot log prints `ga10b-cold: GA10B firmware not embedded`), or the
cold GPU bring-up failed (the boot log says at which step). See
[`setup.md`](setup.md#7-optional-extras) and
[`jetson-bringup.md`](jetson-bringup.md#ga10b-cold-bring-up).

### The serial console stalls during a large `slm` operation

At 115200 baud the console is slow; the shell stays quiet while it reads a
large file. Use a telnet session (port 2323) for long operations. On the Jetson
the model arrives through UEFI at boot instead
([`tutorials/slm-models.md`](tutorials/slm-models.md)).

---

## Lab boards

Board work goes through labctl only ([`lab-operations.md`](lab-operations.md)).

### A board shows nothing on the console

Check the live board state before anything else: labctl health (power, ping,
serial), the board's bindings and their actuation state, and serial port
ownership ([`lab-operations.md`](lab-operations.md), "Verify live board state
first"). A Jetson whose `recovery_mode` binding is left asserted sits in USB
Force Recovery: no console, no network.

On a Jetson the console is UARTC, which the lab reads through a CP2102
USB-to-UART adapter registered in labctl (not the board's USB-C port, and not
the 40-pin header, which the CBB firewall blocks;
[`jetson-boot.md`](jetson-boot.md#serial-console)). A Jetson powered up less
than 45 s after an OS poweroff can also stay silent (#1329): `power_off`, wait
at least 45 s, `power_on`. If the firmware's
`F11 to enter Boot Manager Menu.` line appears, the console works and the
problem is in SLM-OS's boot.

### Jetson: `unsupported entry: Jetson boots UEFI-direct only (...); halting`

The image was started some other way than through the EFI stub (a kexec, an
extlinux entry). Deploy `slmos.bin` with `scripts/jetson-uefi-deploy.sh` and
boot it through a UEFI entry ([`deploy/jetson-uefi-direct.md`](deploy/jetson-uefi-direct.md)).

### Jetson: `Unhandled Exception in EL3`, then the board stops

An MMIO access reached a hardware block that is not powered. After
ExitBootServices, XUSB, PCIe C8, the camera I2C bus and the GPU are off until
their cold bring-up powers them, and each driver checks that before touching
registers ([`jetson-bringup.md`](jetson-bringup.md)). A new access path needs the
same check.

### Jetson: the board is powered, the console silent, telnet dead

Most likely CPU 0 deadlocked with interrupts masked, as in #1093 (a Rust lock
held by a preempted task, spun on from an IRQs-off path). Rust locks reached
from IRQs-off paths must save IRQs or try-lock
([`runtime/CLAUDE.md`](../runtime/CLAUDE.md)). `thermal log 2000`, started
before the hang, keeps printing from another CPU and shows which CPU stopped
([`jetson-bringup.md`](jetson-bringup.md#troubleshooting)).

### Jetson: SD Linux is needed but the board boots SLM-OS

Expected on jetson-nano-2, whose BootOrder starts SLM-OS: reach SD Linux with
the F11 boot manager ([`deploy/jetson-uefi-direct.md`](deploy/jetson-uefi-direct.md#ways-back-to-sd-linux),
path A). A missed 5 s F11 window boots SLM-OS again; fetch new tokens and
retry.

### Jetson deploy script exits 5 (`ESP_NOT_PRESENT`)

Right after SD Linux boots, SSH can answer before udev has created the ESP's
device link (#1328). Nothing was written. Run the same command once more after
10 s; a second exit 5 means the NVMe or its partition table is missing.

---

*Last updated: 23 December 2026*
