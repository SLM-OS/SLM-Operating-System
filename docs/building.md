# Building SLM-OS

The build reference: targets, platforms, options, what `make test` runs, and
what CI checks. Installing the tools is in [`setup.md`](setup.md); running and
debugging a kernel in QEMU is in [`getting-started.md`](getting-started.md);
the test framework is in [`testing.md`](testing.md).

All commands run from the repository root. In a shell that loads no profile
(a script, an IDE task, an agent's shell tool), run them through a login
shell, `bash -lc 'make test'`, or the toolchains are not on PATH
([`setup.md`](setup.md#5-path-for-every-kind-of-shell)).

---

## How the build fits together

`make` drives two builds. Cargo builds the Rust runtime (`runtime/`) into a
static library, `libslm_runtime.a`; then CMake configures and builds the C
kernel (`kernel/`), links that library in, and writes the image. The Makefile
picks the toolchain, the CMake toolchain file, the QEMU binary and the QEMU
machine from `PLATFORM`.

| `PLATFORM` | Target | C compiler | Output used |
|---|---|---|---|
| `QEMU_VIRT` (default) | QEMU `virt`, 4 × Cortex-A76, 1 GB | `aarch64-none-elf-gcc -mcpu=cortex-a76` | `build/kernel/slmos.elf` (QEMU loads it directly) |
| `RASPI5` | Raspberry Pi 5 | `aarch64-none-elf-gcc -mcpu=cortex-a76` | `build/kernel/slmos.bin`, copied to the SD card as `kernel_2712.img` ([`deploy/pi5-sdcard.md`](deploy/pi5-sdcard.md)) |
| `JETSON_ORIN_NANO` | Jetson Orin Nano Super | `aarch64-none-elf-gcc -mcpu=cortex-a78ae` | `build/kernel/slmos.bin`, a PE32+ EFI application that UEFI starts from the NVMe ESP ([`deploy/jetson-uefi-direct.md`](deploy/jetson-uefi-direct.md)) |
| `X86_64` | QEMU `q35` and bare-metal x86-64 | host `gcc`, freestanding | `build/kernel/slmos.elf`, booted by GRUB (multiboot2) from an ISO, or `build/kernel/slmos-x86.img`, a UEFI disk image for an SD card ([`deploy/x86-64-sdwire.md`](deploy/x86-64-sdwire.md)) |

The kernel's C code is C23 with GNU extensions off, `-Wall -Wextra
-Wpedantic -Werror`, freestanding (`-ffreestanding -nostdlib`); ARM64 kernel
code adds `-mgeneral-regs-only` (no FP/SIMD registers outside the code that
saves them). The `lua` library target is the exception: the vendored Lua
sources and SLM-OS's Lua bindings (`lua_slm.c`, `lua_shell.c`) build as
`gnu11` with `-Wno-error`, and every build prints a few warnings from it
(`-Wpedantic` from the vendored `ljumptab.h`, `-Wcomment` from `lua_slm.c`),
which are expected. Release
builds use `-O2 -DNDEBUG`, Debug builds `-g -O0 -DDEBUG`
(`CMakeLists.txt`).

### Build times

Measured in the reference container (6 CPUs, ARM toolchain 13.3.rel1,
2026-12-08; see
[`evidence/dev-setup-2026-12/`](evidence/dev-setup-2026-12/README.md)), from a
clean build directory with the Rust crates already downloaded:

| Command | Time |
|---|---|
| `make kernel` (QEMU ARM64) | 94 s |
| `make kernel PLATFORM=RASPI5` | 91 s |
| `make kernel PLATFORM=JETSON_ORIN_NANO` | 90 s |
| `make kernel PLATFORM=X86_64` | 51 s |
| `make test` (QEMU ARM64), from `git clone` to `PASSED`, tools installed | 428 s (7 min 8 s; measured on ARM toolchain 14.2.Rel1) |

CMake builds serially unless told otherwise; `CMAKE_BUILD_PARALLEL_LEVEL`
sets the job count (CI uses 4):

```bash
CMAKE_BUILD_PARALLEL_LEVEL=$(nproc) make kernel
```

---

## Targets

### Build

| Command | Result |
|---|---|
| `make` / `make all` / `make kernel` | Runtime, then kernel: `build/kernel/slmos.elf` and `slmos.bin` |
| `make kernel PLATFORM=<platform>` | The same for another platform (see the table above) |
| `make kernel-test` | The boot-test kernel, `build/kernel-test/slmos.elf` (`ENABLE_BOOT_TESTS=ON`, lockdep on) |
| `make runtime` | The Rust runtime only; `make kernel` builds it first anyway |
| `make rustdoc` | Runtime API documentation: `runtime/target/aarch64-unknown-none/doc/slm_runtime/index.html` (`x86_64-unknown-none` with `PLATFORM=X86_64`) |
| `make oplib-shaders` | The Jetson GPU kernels (SASS) from `scripts/cuda/`, with `nvcc` 12.0 ([`setup.md`](setup.md#cuda-120-for-the-jetson-gpu-kernels)) |
| `make x86-disk PLATFORM=X86_64` | UEFI-bootable GPT disk image `build/kernel/slmos-x86.img` (no `sudo`: `mtools` writes the FAT32 partition) |
| `make x86-disk-verify PLATFORM=X86_64` | The same, plus structural checks of the image |
| `make kernel-kexec PLATFORM=X86_64`, `make kernel-bzimage PLATFORM=X86_64` | x86-64 kexec variants for the GPU research harness (lab only, ADR 0018); `make kexec-verify PLATFORM=X86_64` checks all three x86-64 builds |
| `make info` | Platform, build type, output paths and QEMU settings |
| `make help` | The target list |

### Run and debug

| Command | Result |
|---|---|
| `make run` (or `make shell`, the same) | Build, then boot the kernel in QEMU to the `slmos>` shell; Ctrl-A then X quits |
| `make run PLATFORM=X86_64` | The same on QEMU `q35`, from a GRUB ISO |
| `make debug` | QEMU paused, with a GDB server on port 1234 |
| `make gdb GDB=gdb-multiarch` | GDB attached to port 1234 with the kernel's symbols. Plain `make gdb` runs `aarch64-none-elf-gdb`, which does not start on Ubuntu 24.04 (missing `libncursesw.so.5`). For x86-64: `gdb-multiarch build/kernel/slmos.elf -ex 'target remote :1234'` |

`make run` gives QEMU a user-mode network and forwards host port 2323 to the
guest's telnet port, so after `net init` and `telnetd start` at the console,
`telnet 127.0.0.1 2323` (package `telnet`) reaches a second shell. Using
the shell is in [`getting-started.md`](getting-started.md).

### Test

| Command | Result |
|---|---|
| `make test` | Every host check, the runtime host tests, the host unit tests, then the boot-test kernel in QEMU (next section) |
| `make test PLATFORM=X86_64` | The same on x86-64, without the runtime host tests (`RUNTIME_TEST=ON` forces them) |
| `make runtime-test` | The Rust runtime's host `cargo test`, alone |
| `make host-unit-tests` | The host unit tests alone (GA10B, VBIOS, firmware wrapper, GSP bring-up, Falcon, GSP platform shim, RPC ring, GSP extraction script, brace checker, CI apt helper, CI build-cell gate, Pi 5 firmware mailbox, evidence scrub check); each is also its own target, such as `make test-ga10b-bringup` |
| `make kernel-test TEST_FILTER=<a,b> TEST_REPEAT=<n>` | A test kernel that runs only the named tests ([`testing.md`](testing.md), "Running Selected Tests") |
| `make check-braces` | `clang-tidy`'s brace rule on C lines changed since `origin/main` ([`code-review-standards.md`](code-review-standards.md)); `BRACES_ARGS=--all` for the whole tree |

### Clean

| Command | Removes |
|---|---|
| `make kernel-clean` | `build/kernel` |
| `make kernel-test-clean` | `build/kernel-test` |
| `make runtime-clean` | `runtime/target` |
| `make clean` | All of them, and the `check-braces` compile database |
| `make kernel-rebuild`, `make runtime-rebuild` | Clean, then build (not under `make -j`, #1151) |

Use these instead of `rm -rf`. A clean is needed after installing something
the configure step looks for, such as the GA10B firmware directory: CMake
records it as missing in its cache, so `make kernel-clean` is the step after
installing it. The x86-64 GSP firmware needs no clean: the next build finds it
and reconfigures (#1247).

---

## What `make test` runs

`make test` (QEMU ARM64 unless `PLATFORM` says otherwise) first runs its
prerequisites and stops at the first that fails, then boots the test kernel:

1. **Host checks**, each a script or dry run on the host: build signatures and
   configure order, the deploy configs, the preemption flags, the Rust lock
   rules (`check-rust-locks`), the GPU dispatch-lock print rule, the PCIe C8,
   camera I2C, EMC and Jetson entry-order guards, the cache-maintenance rule,
   the strong trylock, the operator-library helper, the deploy-script tests and
   others (the `test:` prerequisites in the `Makefile`).
2. **The test kernel build**, `make kernel-test`: the kernel with
   `ENABLE_BOOT_TESTS=ON` and lockdep-lite on (#1365,
   [`lockdep.md`](lockdep.md); `LOCKDEP=OFF` turns it off), in
   `build/kernel-test`.
3. **`make host-unit-tests`** (every platform, #1471, #1470): host C tests of
   the GA10B driver (pushbuffer and QMD layout, ACR plumbing, the drained
   semaphore release), the VBIOS and firmware-wrapper parsers, GSP-RM bring-up,
   the Falcon driver, the Jetson GSP platform shim, the RPC ring and the Pi 5
   firmware mailbox driver (#1280), plus the GSP firmware extraction script,
   the brace checker's own tests, the CI apt helper's (#1549) and the check for
   MAC addresses and home-directory paths in `docs/evidence/`. They use
   the host `gcc` (and `clang-tidy` for the brace checker), about 30 s in all.
   The table of what each covers is in [`testing.md`](testing.md).
4. **`make runtime-test`** (ARM64 by default, #1365 L5): the Rust runtime's
   host `cargo test`, twice (`--features slm`, then
   `--features slm,ai_eviction_models`). It builds for the host in its own
   target directory, `build/runtime-host-test`, with the test profile at
   opt-level 1. `RUNTIME_TEST=OFF` skips it.
5. **The QEMU suite**: the test kernel boots under QEMU (4 CPUs, 1 GB), runs
   every Unity suite and exits through semihosting (ARM64) or
   `isa-debug-exit` (x86-64). The output is in `build/test-output.log`.

The result line is `PASSED - All tests passed (exit code 0)` on ARM64 and
`PASSED - All tests passed (isa-debug-exit code 1 = success)` on x86-64.
`scripts/test-verdict.sh` gives it only for QEMU's pass exit code together with
the suite's last line, `[PASS] All test suites passed!`: QEMU also exits 1 when
it cannot start and 0 when the guest powers off, and neither may read as a pass
(#1616 review; `make test-verdict`). The suite needs network access from QEMU's user-mode network for its DHCP and DNS
tests ([`testing.md`](testing.md), "Network Requirement").

The test counts and the last full run are in [`results.md`](results.md),
"Code size and test suite". In the reference container (6 CPUs) the whole
`make test` took 7 min 8 s from `git clone` to `PASSED`, with the tools
installed and the Rust crates already downloaded by an earlier build in the
container. A second run in the same checkout
took 4 min 37 s: about 35 s of host checks, 21 s of host unit tests, 13 s per
runtime feature set, about 80 s of deploy-script tests (they contain fixed
waits), and 112 s for the QEMU suite.

**Resource guards.** QEMU runs under `timeout` (`TEST_TIMEOUT`: 600 s on every
platform, the value CI uses), and, where
`systemd-run --user` works, inside a scope with `MemoryMax=3G` and
`CPUQuota=200%`. Inside a container or a session without a systemd user
manager the scope is skipped and only the timeout applies. The limit is a hang
guard, not a time budget (#1446). On a host loaded enough to reach it, raise it
with `make test TEST_TIMEOUT=1200`. A run that ends with exit code
137 and `Killed` was stopped by the memory cap. At most `TEST_CONCURRENCY`
(default 2, 0 = no limit) of these QEMU runs execute at once per user on a host; the
others wait and say so ([`testing.md`](testing.md), "Parallel runs").

Running QEMU by hand: keep the same guards, because `-m` limits only guest
RAM and QEMU's translation cache can grow past 40 GB on a CPU-bound test
kernel:

```bash
systemd-run --user --scope -q -p MemoryMax=3G -p CPUQuota=200% \
    timeout 120 qemu-system-aarch64 -machine virt -cpu cortex-a76 \
    -smp cores=4 -m 1G -nographic -semihosting \
    -accel tcg,tb-size=128 -kernel build/kernel-test/slmos.elf < /dev/null
```

A test kernel gets `/dev/null` as input because a key typed in the terminal
reaches the guest and can fail a console test.

**KVM for x86-64 guests.** QEMU emulates every guest by default (TCG).
`X86_ACCEL=kvm` runs x86-64 guests on the host CPU instead, in `make test`,
`test-sched-wake`, `test-x86-memmap`, `run`, `shell` and `debug`:

```bash
make test PLATFORM=X86_64 X86_ACCEL=kvm
```

It needs an x86-64 Linux host and access to `/dev/kvm` (the `kvm` group on
Ubuntu); without them QEMU stops with an error. ARM64 guests are always
emulated. CI uses TCG, so TCG stays the default.

With `make debug` under KVM, set the first breakpoint with
`hbreak kernel_main`. `b kernel_main` does not stop there: KVM breakpoints are
written into guest memory, and GRUB then loads the kernel over them.

KVM helps guests that compute: the suite's model tests ran 8 to 10 times faster.
The whole x86-64 suite gains little (200 s against 215 s, one run each, side by
side on a 4-core i7-6700, 2026-12-25), because much of it waits for fixed times
and because tests that print a lot or use emulated devices ran slower.

`make test` also runs `make test-oplib-shaders` (since PR #1487): its checks
that need no CUDA toolkit always run, and the real build of every shader runs
only when `nvcc` is on `PATH` or at `/usr/local/cuda/bin/nvcc` (otherwise it
prints "real build SKIP" and the reason). Host test targets that `make test`
still does not run are tracked in #1470; `make test-jetson-uefi-layout`, which
needs a Jetson build, is one.

---

## Build options

Options are Make variables (`make kernel AI_SCHED=ON`); the Makefile turns
each into a CMake option. The table lists the main ones; a few debug and Hailo
trace switches also have Make variables (all of them are passed to CMake through
`KERNEL_COMMON_CMAKE_ARGS` and `KERNEL_BLOB_CMAKE_ARGS` in the `Makefile`).
Any other CMake option is passed with
`EXTRA_KERNEL_CMAKE_ARGS="-DOPTION=VALUE"`, for example
`make kernel EXTRA_KERNEL_CMAKE_ARGS="-DNET_TELNETD_AUTOSTART=OFF"`.

| Make variable | QEMU | Pi 5 | Jetson | x86-64 | Effect |
|---|---|---|---|---|---|
| `PLATFORM` | `QEMU_VIRT` | `RASPI5` | `JETSON_ORIN_NANO` | `X86_64` | Target platform |
| `BUILD_TYPE` | Release | Release | Release | Release | `Debug` for `-O0 -g` in C and the unoptimised dev profile in Rust |
| `AI_SCHED` | OFF | ON | ON | OFF | AI scheduler policies (MLP, PPO) with compiled-in weights |
| `AI_WEIGHTS` | synthetic | synthetic | synthetic | synthetic | `real` for the fine-tuned scheduler weights (only with `AI_SCHED=ON`) |
| `WORK_STEALING` | OFF | ON | ON | ON | Per-CPU work stealing |
| `SECONDARY_PREEMPT` | OFF | ON | ON | OFF | Timer preemption on every CPU through the ELR trampoline; on QEMU an opt-in for tests (#1673) |
| `JETSON_HW_TICK` | – | – | ON | – | Jetson per-CPU hardware timer; needs the patched BL31. `OFF` for stock-BL31 boards (cooperative fallback) |
| `SETWAY_INVAL` | – | ON | ON | – | Post-MMU set/way invalidate on secondary CPUs (#1193) |
| `LOCKDEP` | OFF | OFF | OFF | OFF | Lockdep-lite and the Rust lock checks; test kernels default to ON ([`lockdep.md`](lockdep.md)) |
| `DISABLE_EVICTION` | OFF | OFF | OFF | OFF | Compile the eviction framework out |
| `EVICTION_MODELS` | OFF | OFF | OFF | OFF | Trained XGBoost and MLP eviction weights; run `scripts/import_eviction_weights.sh` first ([`eviction.md`](eviction.md)) |
| `EVICTION_DEFAULT_POLICY` | lru | lru | lru | lru | Compiled-in default eviction policy |
| `WEIGHT_PAGER` | OFF | OFF | OFF | OFF | `slm pager`: SLM weights paged through the 2 MB weight pool, for measuring eviction policies; test kernels default to ON ([`eviction.md`](eviction.md#slm-weight-pager-1534)) |
| `EMBED_DEMO_SCRIPTS` | ON | ON | ON | ON | Embed `scripts/*.lua` into `/mnt/files` |
| `NET_SSHD` | OFF | OFF | OFF | – | SSH daemon (vendored wolfSSH 1.4.18 and wolfCrypt, port 2222); not built for x86-64 |
| `NET_SSHD_AUTOSTART` | OFF | ON | ON | – | Start sshd at boot (only with `NET_SSHD=ON`); it refuses every login until a console `adduser` (on a Jetson: or a user file on the boot partition, [`ssh.md`](ssh.md#the-host-key-and-users-on-a-jetson)) |
| `NET_SSHD_DEMO_ALLOW_ALL` | OFF | OFF | OFF | – | Debugging only: accept every SSH login, with a boot warning |
| `PMM_CHECK`, `SLOT_TRACE`, `SWITCH_CHECK`, `SWO_DIAG` | OFF | OFF | OFF | OFF | Debug checks and traces ([`testing.md`](testing.md)) |
| `HAILO_FW_BLOB`, `SCHEDULER_HEF_BLOB`, `USER_HEF_BLOB` | – | unset | – | – | Hailo firmware and compiled models to embed ([shelved](hailo.md)) |
| `OPLIB_BLOB` | – | – | auto | – | Operator library to embed; empty packs `scripts/cuda/operator_library/*.sass`, or a 32-byte stub when there is none |
| `EXTRA_KERNEL_CMAKE_ARGS` | | | | | Any other CMake option |

"–": the option has no effect on that platform. Networking (`lwIP`) is on for
every platform. The unauthenticated telnet server on port 2323 starts at boot
on Pi 5 and Jetson (CMake option `NET_TELNETD_AUTOSTART`, default ON there and
OFF elsewhere); see [`security.md`](security.md).

The table is the curated view. The complete list, with every CMake-only option
and each platform's default as the CI build matrix uses it, is printed by:

```bash
python3 scripts/ci/build_matrix.py markdown
```

That inventory is copied by hand from the build files (#1257): its line
references can lag, and a disagreement with `Makefile` or `CMakeLists.txt` is a
bug in the inventory.

**Firmware and model blobs.** Two platform builds look for files outside the
repository at configure time: x86-64 embeds the GA107 GSP firmware from
`/lib/firmware/nvidia/ga107/gsp/` (setup step 2; without it, or with
`-DENABLE_GSP_FIRMWARE=OFF`, the kernel builds without firmware for the
discrete GPU), and Jetson embeds the
GA10B firmware from `~/jetson-ga10b-firmware` when that directory exists
(`GA10B_FIRMWARE_DIR`), plus the GPU kernels in
`scripts/cuda/operator_library/`. A Jetson image built without them boots with
the GPU off ([`setup.md`](setup.md#7-optional-extras)).

### When a build directory reconfigures

Each kernel variant (`build/kernel`, `build/kernel-kexec`,
`build/kernel-bzimage`, `build/kernel-test`) stores its CMake arguments in
`.build-config`; when they change (another `PLATFORM`, another option), the
directory is wiped and reconfigured on the next build. Switching platforms
therefore needs no manual clean. New configure options go into
`KERNEL_COMMON_CMAKE_ARGS` and its siblings in the Makefile, not into one
configure rule. `make check-build-signatures` (in `make test`) toggles every
option and fails if a variant would build with a stale configuration;
`make print-build-signatures` shows them (#1072). The configure waits for the
Rust build, because CMake decides at configure time whether to link the
library; `make test-build-order` checks that order (#1144).

Builds of one checkout share `runtime/target`, so two kernel builds must not
run at the same time in one checkout, even with different `BUILD_DIR`s (#941).

---

## The Rust runtime

`runtime/` is a `no_std` crate (`slm_runtime`) built as a static library for
`aarch64-unknown-none` or `x86_64-unknown-none`, with the release profile and
LTO unless `BUILD_TYPE=Debug`. Its modules are `component/`, `inference/`
(ONNX engine), `loader/`, `ml/` (XGBoost and MLP policy evaluators), `mm/`
(model memory pools), `sched/`, `slm/` (GGUF, tokenizer, transformer, GPU
program), `msg_router.rs`, `log.rs`, `sync.rs` and the kernel FFI
(`kernel_ffi.rs`). Dependencies are `linked_list_allocator`, `bitflags` and
`libm` (pinned exactly, `=0.2.16`, #729); `runtime/Cargo.lock` is committed
(#1072), so update it only on purpose (`cargo update` in `runtime/`) and commit
the result. Conventions for runtime code are in
[`runtime/CLAUDE.md`](../runtime/CLAUDE.md); the C/Rust boundary is in
[`ffi.md`](ffi.md).

Output: `runtime/target/<target>/release/libslm_runtime.a` (or `debug/`).

---

## Hardware builds

Building the Pi 5 and Jetson images needs nothing beyond [`setup.md`](setup.md).
Deploying them needs a board, and in the project's lab every board operation
goes through labctl; a container or a workstation without the lab cannot do
these steps.

- **Raspberry Pi 5:** card layout, firmware, `config.txt` and the patched
  `armstub8-2712.bin`: [`deploy/pi5-sdcard.md`](deploy/pi5-sdcard.md). The
  console is the RP1 UART0 on GPIO 14/15 at 115200 8N1.
- **Jetson Orin Nano:** UEFI-direct only (ADR 0018). One-time ESP setup and the
  deploy script `scripts/jetson-uefi-deploy.sh`:
  [`deploy/jetson-uefi-direct.md`](deploy/jetson-uefi-direct.md). The console
  is UARTC, read in the lab through a CP2102 USB-to-UART adapter (not the
  USB-C port; [`jetson-boot.md`](jetson-boot.md#serial-console)), 115200 8N1; the 40-pin
  header UART is blocked by the CBB firewall. The default build needs the
  patched BL31 for its hardware timer; boards with stock firmware build with
  `JETSON_HW_TICK=OFF`.
- **x86-64 on hardware:** [`deploy/x86-64-sdwire.md`](deploy/x86-64-sdwire.md).
- **Lab operation** (claims, power, serial, the deploy skill):
  [`lab-operations.md`](lab-operations.md).

---

## CI

One GitHub Actions workflow, `.github/workflows/build-matrix.yml`, runs on
every pull request to `main`, nightly at 11:17 UTC, and on demand
(`workflow_dispatch`); a newer run for the same pull request cancels the older
one. Every job runs on `ubuntu-24.04`; the build, `qemu-test` and `test-sched-wake` jobs use the
ARM toolchain 13.3.rel1 and the Rust version from `rust-toolchain.toml`,
downloaded once and cached. It has
five kinds of job:

| Job | What it does | Gates? |
|---|---|---|
| `build` (one job per cell) | Builds every platform's default kernel, test kernel, production kernel with `LOCKDEP=ON PD_WITNESS=ON` (`debug-checks`, #1701) and the wide configuration `make check-braces` configures, the x86-64 kexec and bzImage variants, and every build option flipped from its platform default one at a time; nothing runs. Cells come from `scripts/ci/build_matrix.py`. | **Yes**: a failed build fails the cell's job, except for the cells allowed to fail (below); compiler warnings fail nothing |
| `summary` | Lists each cell's result and new warnings. Fails if any cell that is not allowed to fail failed or left no result (cancelled, timed out, artifact missing), or if the `build` job as a whole did not succeed, because a re-run can still see an earlier attempt's results (#1619); an allowed cell that times out does not count | **Yes** |
| `qemu-test-default`, `qemu-test-NET_SSHD=ON`, `qemu-test-steal-races`, `qemu-test-board-config` | `make test` on QEMU ARM64 (the default job includes the runtime host tests; the `NET_SSHD=ON` and board-config jobs pass `RUNTIME_TEST=OFF`; `STEAL_RACES=ON` the forced-window race tests; board-config the suite with `AI_SCHED=ON WORK_STEALING=ON`, the scheduler options both boards ship, #1702), with `TEST_TIMEOUT=600`, through `scripts/ci/make_test_quarantine.sh` | **Yes**: any failing test fails the job |
| `qemu-test-el0-preempt` | The EL0 preemption tests alone on QEMU ARM64 with `SECONDARY_PREEMPT=ON`, the boards' preemption path (#1673), through the same script, then a check that the kernel has that path | **Yes**: any failing test fails the job |
| `qemu-test-X86_64` | `make test PLATFORM=X86_64` on QEMU x86-64 (#1616): the test kernel from a GRUB ISO, `make test-x86-memmap` first, with `TEST_TIMEOUT=600`, through the same script | **Yes**: any failing test fails the job |
| `test-sched-wake-QEMU_VIRT`, `test-sched-wake-X86_64` | `make test-sched-wake` for the platform (#1396, `docs/testing.md` "Cross-CPU Wake Tests"), then `make test-fault-dump` (#1866, "Fault Dumps") | **Yes** |
| `host-test` | `make -k host-unit-tests` with the host `gcc` and `clang-tidy` (without the ARM toolchain or QEMU; `-k` runs every test so each failure shows) | **Yes** |

**Cells allowed to fail.** The `plan` job in the workflow holds the list,
`ALLOWED_TO_FAIL`: one cell per line with its issue number in a comment, as in
`pi5-wide  # #123 does not link`. With an empty list every cell gates. The job
of a listed cell is named `<cell> (allowed to fail)`. When its build fails, its
check shows as failed, but the workflow run and `summary` still pass. An entry
that names no existing cell or has no issue number fails `plan`, and with it
`summary`. A listed cell that builds gives a warning on the run; deleting its
line makes it gate.

`summary` is the check to require on `main` for the build cells, not the cells
one by one: a cell's check name changes with the options, and a required check
that no longer exists blocks every pull request. The `qemu-test` and
`test-sched-wake` checks are named by an `id` or platform written out in the
workflow, so their names stay when other entries change and each can be
required on its own (`qemu-test-X86_64` is the x86-64 suite's, #1616).

Jobs install Ubuntu packages with `sudo bash scripts/ci/apt_install.sh <package>...`,
never with apt directly: it first removes the runner image's
`packages.microsoft.com` sources, whose 403s failed builds that need nothing from
them (#1549). `make test-ci-apt`, part of `host-test`, enforces this. Every
apt call has a time limit, because some runners download at 60 to 220 kB/s and the
109 MB GSP firmware package then takes 8 to 29 minutes (#1716). The package lists
and the installation get three tries. The download gets as many tries of 4 minutes,
each continuing the partial file, as the job's limit allows (`--download-tries`):
12 in the build cells, enough at about 38 kB/s; 8 in `qemu-test`, where the x86-64
suite's 128 MB need 67 kB/s; and 6 in `test-sched-wake`, which needs 89 kB/s.
Three download tries in a row that bring nothing end the step early. A step that
gives up prints `apt_install: ERROR: <packages> not installed: <reason>`; re-running
the job starts it on another runner.

The quarantine script lets a known flaky test fail alone with a `::warning`
line instead of failing the job; its list is empty (the last entry, `test_litmus_patterns_pass` for #1230, was removed once fixed).
`scripts/ci/test_make_test_quarantine.sh` tests the script and runs first in
each `qemu-test` job. One build cell can be reproduced locally:

```bash
CELL_ID=pi5-SETWAY_INVAL=OFF CELL_PLATFORM=RASPI5 CELL_TARGET=kernel \
CELL_MAKE_ARGS="SETWAY_INVAL=OFF" bash scripts/ci/build_cell.sh
```

CI does not run any hardware, `make check-braces`
(only the brace checker's own tests), or the host targets #1470 still lists. The fuller local sweep (all targets, both
QEMU suites) is the `/ci` command (`.claude/commands/ci.md`). Hardware stays out of
CI because the lab's boards and its labctl server are shared and serialize
calls; hardware verification is done in lab sessions (the hardware test farm of #46 was closed without being built).

---

## Troubleshooting

Build and QEMU problems (missing tools, stale configuration, a hung or killed
QEMU) are in [`troubleshooting.md`](troubleshooting.md).

---

*Last updated: 23 December 2026*
