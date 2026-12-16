# Development Environment Setup (Ubuntu)

How to set up a machine to build and test SLM-OS, from a clean Ubuntu 24.04
LTS install to a passing `make test`. Ubuntu 24.04 is the only distribution
these steps were checked on: every step below was run as written in a clean
`ubuntu:24.04` container on 2026-12-08, with the transcript in
[`evidence/dev-setup-2026-12/`](evidence/dev-setup-2026-12/README.md). Other
Linux distributions have the same tools under other package names. Windows and
macOS hosts are neither checked nor documented (the `make test` memory guard
uses `systemd-run`, and the x86-64 image tools are Linux packages).

Next steps after this page: [`building.md`](building.md) (build targets and
options) and [`getting-started.md`](getting-started.md) (running and
debugging in QEMU).

---

## What gets installed

| Tool | Version the build uses | Where it comes from |
|---|---|---|
| ARM GNU Toolchain, `aarch64-none-elf-*` (GCC, binutils) | **13.3.rel1** (GCC 13.3.1), the release CI pins (`ARM_TOOLCHAIN_VERSION` in `.github/workflows/build-matrix.yml`) | Arm's download site, unpacked to `/opt/arm-gnu-toolchain` (step 3) |
| Rust | **1.94.1**, with the `aarch64-unknown-none` and `x86_64-unknown-none` targets | `rust-toolchain.toml` pins it; `rustup` installs it on first use (step 4) |
| Host GCC (also the x86-64 kernel compiler) | Ubuntu 24.04's GCC 13.3 | `build-essential` (step 2) |
| CMake | 3.20 or newer (`CMakeLists.txt`); Ubuntu 24.04 ships 3.28.3 | apt (step 2) |
| QEMU, `qemu-system-aarch64` and `qemu-system-x86_64` | Ubuntu 24.04's 8.2.2 | apt (step 2) |
| clang-tidy (for `make check-braces`) | Ubuntu 24.04's 18.1.3 | apt (step 2) |
| Python 3 (host checks inside `make test`, build scripts) | Ubuntu 24.04's 3.12 | apt (step 2) |
| GRUB, xorriso, mtools, gdisk (x86-64 ISO and disk images) | Ubuntu 24.04's | apt (step 2) |
| NVIDIA GSP firmware for GA107 (x86-64 builds only) | `linux-firmware-nvidia-graphics` 20240318 | apt (step 2) |
| CUDA toolkit `nvcc` (optional: Jetson GPU kernels) | **12.0**, pinned by `scripts/cuda/build-oplib-shaders.sh` | apt, `nvidia-cuda-toolkit` (optional step 7) |

The ARM toolchain 14.2.rel1 also built every kernel in the container check;
13.3.rel1 is the version CI and the project's own builds use, so results stay
comparable on it.

About 5 GB of disk is used once everything below is installed and the kernels
are built, measured in the reference container: 2.7 GB of system packages
(`/usr`), 1.3 GB for the Rust toolchain, 0.5 GB for the ARM toolchain and
0.6 to 0.8 GB for the repository with its build directories.

---

## 1. Clone the repository

The repository is public:

```bash
sudo apt update
sudo apt install -y git
git clone https://github.com/SLM-OS/SLM-Operating-System.git
cd SLM-Operating-System
```

Every `make` command in these docs runs from this directory (the repository
root).

---

## 2. System packages

In a fresh container image (not a desktop install), the time-zone and keyboard
prompts of the dependencies stop the install. There, set the variable after
`sudo`, which drops the caller's environment:
`sudo DEBIAN_FRONTEND=noninteractive apt install -y ...`.

```bash
sudo apt install -y \
    build-essential cmake ninja-build python3 \
    clang-tidy gdb-multiarch \
    curl wget xz-utils \
    qemu-system-arm qemu-system-x86 \
    grub-pc-bin grub-common xorriso mtools gdisk \
    linux-firmware-nvidia-graphics zstd
```

| Package | Role |
|---|---|
| `build-essential`, `cmake`, `ninja-build` | Host build tools. The host `gcc` is also the x86-64 kernel compiler (freestanding, `cmake/toolchain-x86_64-none-elf.cmake`), so x86-64 needs no cross-compiler. |
| `python3` | The host checks `make test` runs and several build scripts. |
| `clang-tidy` | `make check-braces` (the brace rule, [`code-review-standards.md`](code-review-standards.md)). |
| `gdb-multiarch` | The debugger for both architectures. The ARM toolchain's own `aarch64-none-elf-gdb` does not start on Ubuntu 24.04: it needs `libncursesw.so.5`, which 24.04 no longer packages. |
| `qemu-system-arm`, `qemu-system-x86` | `qemu-system-aarch64` (the default target) and `qemu-system-x86_64`. |
| `grub-pc-bin`, `grub-common`, `xorriso` | `grub-mkrescue`: the x86-64 boot and test ISOs. |
| `mtools`, `gdisk` | The UEFI disk image for bare-metal x86-64 (`make x86-disk`). `mtools` also makes the SD card image of `make test-files-persist`, part of the ARM64 `make test`. |
| `linux-firmware-nvidia-graphics`, `zstd` | The GA107 GSP firmware an x86-64 kernel embeds from `/lib/firmware/nvidia/ga107/gsp/`. Without it every x86-64 build stops in `nvidia_gsp_firmware.S`, even with `ENABLE_GSP_FIRMWARE=OFF` (#1247). Not needed for ARM64-only work. |

---

## 3. ARM GNU Toolchain (bare metal)

The ARM64 targets (`QEMU_VIRT`, `RASPI5`, `JETSON_ORIN_NANO`) build with
`aarch64-none-elf-gcc`, Arm's bare-metal cross-compiler. Ubuntu's
`gcc-aarch64-linux-gnu` is a Linux userspace compiler and does not work.

```bash
cd /tmp
TC=arm-gnu-toolchain-13.3.rel1-x86_64-aarch64-none-elf.tar.xz
wget https://developer.arm.com/-/media/Files/downloads/gnu/13.3.rel1/binrel/$TC
echo "7fedf894040580b1db747d06ac5d4263c46e591ffe7695656d1da5accb00a159  $TC" | sha256sum -c -
sudo mkdir -p /opt/arm-gnu-toolchain
sudo tar -xf $TC -C /opt/arm-gnu-toolchain --strip-components=1
cd -
```

The checksum is the one CI checks (`ARM_TOOLCHAIN_SHA256` in
`.github/workflows/build-matrix.yml`). PATH is set in step 5.

---

## 4. Rust

Install `rustup`; the repository's `rust-toolchain.toml` pins the compiler
(1.94.1) and the two bare-metal targets, and `rustup` installs both the first
time `cargo` or `rustc` runs inside the repository. No `rustup target add` is
needed.

```bash
curl --proto '=https' --tlsv1.2 -sSf https://sh.rustup.rs | sh -s -- -y --profile minimal
source "$HOME/.cargo/env"
rustc --version     # run in the repository root: installs 1.94.1, prints "rustc 1.94.1"
```

The pin is deliberate: the x86-64 runtime build has hit a compiler crash
that depends on the compiler version (#729), so the version moves only after
both `make test` and `make test PLATFORM=X86_64` pass on the new one
(`rust-toolchain.toml`). `runtime/Cargo.lock` is committed, so the crate
versions are fixed too.

---

## 5. PATH, for every kind of shell

`make` must find the ARM toolchain and `cargo` in **every** shell that runs
it, including non-interactive ones (a script, an IDE task, an AI agent's shell
tool). Ubuntu's `~/.bashrc` returns early in non-interactive shells, so a
PATH line at the end of `~/.bashrc` alone is not enough: in the container
check, `bash -lc 'make check-tools'` then reported `aarch64-none-elf-gcc` and
`aarch64-none-elf-gdb` missing. Put the line in `~/.profile` (read by login
shells) and in `~/.bashrc` (interactive shells):

```bash
LINE='export PATH="/opt/arm-gnu-toolchain/bin:$HOME/.cargo/bin:$PATH"'
echo "$LINE" >> ~/.profile
echo "$LINE" >> ~/.bashrc
source ~/.profile
```

A shell that loads neither file still finds nothing. Run `make` through a
login shell there: `bash -lc 'make test'` (the same for `make runtime-test`,
`make test-ga10b-bringup` and every other target). A missing compiler or
`cargo: command not found` at the first step of a build means this step was
missed.

---

## 6. Check the tools

```bash
make check-tools
```

prints one line per tool:

```
Checking required tools (PLATFORM=QEMU_VIRT)...
  [OK] aarch64-none-elf-gcc
  [OK] cmake
  [OK] cargo
  [OK] python3
  [OK] gcc
  [OK] qemu-system-aarch64
Checking optional tools...
  [OK] clang-tidy
  [OK] systemd-run
  [OK] aarch64-none-elf-gdb
All required tools found.
```

A `[MISSING]` line is a required tool: the target then ends with
`Missing required tool(s): ...`, naming each one, and exits 1 (#1484). A
`[WARN]` line is an optional tool and does not change the exit status:
`clang-tidy` (`make check-braces`), `systemd-run` (without it `make test` runs
QEMU without its memory and CPU caps) and a debugger (`aarch64-none-elf-gdb`
or `gdb-multiarch`, step 2). `[OK]` only means the file is on PATH: on Ubuntu
24.04 `aarch64-none-elf-gdb` is found but fails to start for want of
`libncursesw.so.5`. `make check-tools PLATFORM=X86_64` checks the x86-64 set
instead: `qemu-system-x86_64` and `grub-mkrescue`, without the ARM toolchain.
The list is in `scripts/check-tools.sh`; `make test` runs its self-test.

Versions, for a bug report:

```bash
aarch64-none-elf-gcc --version | head -1   # 13.3.1 (Arm GNU Toolchain 13.3.Rel1)
rustc --version                             # 1.94.1 (in the repository root)
cmake --version | head -1                   # 3.20 or newer
qemu-system-aarch64 --version | head -1
gcc --version | head -1
clang-tidy --version
python3 --version
```

Then, in the repository root:

```bash
make test
```

ends, after several minutes, with `PASSED - All tests passed (exit code 0)`.
What it runs and how to read a failure are in [`building.md`](building.md);
the first `make run` and the shell are in
[`getting-started.md`](getting-started.md). In the
reference container, following this page from a bare `ubuntu:24.04` image, the
first `make test` passed 14 min 22 s after the clone started, installs
included; with the tools already installed, a fresh clone took 7 min 8 s to
`PASSED` (details in the evidence README).

---

## 7. Optional extras

None of these is needed to build any platform or to run `make test`.

### CUDA 12.0, for the Jetson GPU kernels

A Jetson kernel embeds the GPU kernels (SASS) compiled from `scripts/cuda/`.
They are not checked in. Without `nvcc` a Jetson build still succeeds, prints
a `WARNING: no SASS ... The SLM GPU path will be CPU-only` banner and embeds an
empty operator library, so every GPU consumer runs on the CPU on the board
(#1100). With `nvcc` installed, `make kernel PLATFORM=JETSON_ORIN_NANO`
builds the SASS first when it is missing or stale; `make oplib-shaders` builds
it on demand.

```bash
sudo apt install -y nvidia-cuda-toolkit   # Ubuntu 24.04 packages CUDA 12.0
nvcc --version | tail -2                  # release 12.0
make oplib-shaders
```

The kernels are pinned to CUDA 12.0: a different `nvcc` rounds differently and
can change greedy decoding output (ADR 0004), so `build-oplib-shaders.sh`
refuses another release unless `ALLOW_CUDA_MISMATCH=1` is set. No NVIDIA GPU
is needed on the build host. With `nvcc` installed, `make test-oplib-shaders`
currently fails on main (#1479, #1359); it is not part of `make test`.

### GA10B firmware, for a Jetson GPU image

The Jetson GPU also needs NVIDIA's GA10B firmware, which is proprietary and
not in the repository. It is copied from a Jetson running L4T with
`scripts/tools/fetch-ga10b-firmware.sh --host <jetson-address>` into
`~/jetson-ga10b-firmware`, where a fresh Jetson configure finds it. Without it
the image builds and boots, and the GPU stays off. This step needs a board, so
the container check did not run it; see
[`jetson-bringup.md`](jetson-bringup.md#ga10b-cold-bring-up).

### Reference cache

Code comments cite third-party sources as `~/slmos-ref/<vendor>/<file>`, a
local reference tree outside the repository. It is not needed to build; see
[`getting-started.md`](getting-started.md#reference-cache).

### Hailo compiler (frozen)

The Pi 5 Hailo NPU path is frozen (ADR 0017): it still builds, but is not
developed further. Its compiler setup (Hailo Dataflow Compiler 3.33.1 on
Python 3.10) is in [`hailo-toolchain.md`](hailo-toolchain.md).

### Jetson models and `/mnt/files`

Language models reach a Jetson through UEFI at boot, from the NVMe ESP
([`deploy/jetson-uefi-direct.md`](deploy/jetson-uefi-direct.md#models-on-the-esp));
the writable layout under `/mnt/files` is the contract in
[`contracts/device-file-contract.md`](contracts/device-file-contract.md).

### Lab hardware

Pi 5 and Jetson boards are deployed and driven through labctl, a separate
project; a container or workstation without the lab cannot run those steps.
See [`lab-operations.md`](lab-operations.md) and
[`deploy/README.md`](deploy/README.md).

---

*Last updated: 8 December 2026*
