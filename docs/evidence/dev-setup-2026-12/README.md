# Developer setup in a clean container (docs refresh D2, batch 4)

Evidence for [`setup.md`](../../setup.md), [`building.md`](../../building.md),
[`getting-started.md`](../../getting-started.md) and
[`tutorials/component.md`](../../tutorials/component.md): every step was run
as written in a clean container, on 8 December 2026. Run A followed the old
docs and found what was wrong with them; run B followed the rewritten docs.

## Environment

| | |
|---|---|
| Image | `ubuntu:24.04`, `sha256:168a88cc61bdd95c8f871e3903d4e0a525e340c2b28a70dadd6d1503ecc7c391` (created 2026-11-23) |
| Container | Docker 29.9.2, `--cpus 6 --memory 16g`, on an 8-CPU Linux host |
| Stand-in for a desktop install | as root: `apt-get install sudo`, a user `dev` with passwordless sudo; every later step ran as `dev` in a login shell (`bash -lc`) |
| Repository | public clone of `https://github.com/SLM-OS/SLM-Operating-System.git`; run A at `3f0801d6` (timed `make test` at `4e2f0368`), run B at `4e2f0368` |

Versions the build used (run B, `setup.md` step 6):

| Tool | Version |
|---|---|
| ARM GNU Toolchain | 13.3.Rel1 (GCC 13.3.1 20240614); run A used 14.2.Rel1, which built every platform too |
| Rust | 1.94.1, installed by `rustup` from `rust-toolchain.toml` on first use |
| Host GCC | 13.3.0 (Ubuntu 13.3.0-6ubuntu2~24.04.1) |
| CMake | 3.28.3 |
| QEMU | 8.2.2 (1:8.2.2+ds-0ubuntu1.20) |
| clang-tidy | LLVM 18.1.3 |
| Python | 3.12.3 |
| GRUB (`grub-mkrescue`) | 2.12-1ubuntu7.3 |
| `linux-firmware-nvidia-graphics` | 20240318.git3b128b60-0ubuntu3.1 |

## Run B: the rewritten docs (`run-b-new-docs.txt`)

| Step | Result | Time |
|---|---|---|
| `setup.md` 1, clone | ok | 39 s (with `apt update` and `git`) |
| `setup.md` 2, packages (with `sudo DEBIAN_FRONTEND=noninteractive`, the container note) | ok | 336 s |
| `setup.md` 3, ARM toolchain 13.3.rel1, checksum | `OK` | 26 s |
| `setup.md` 4, `rustup`, then `rustc --version` in the repository | `rustc 1.94.1` (auto-installed) | 43 s |
| `setup.md` 5, PATH in `~/.profile` and `~/.bashrc` | ok | 0 s |
| `setup.md` 6, `make check-tools` in `bash -lc` | six `[OK]` lines | 0 s |
| `make test` (QEMU ARM64) | `PASSED - All tests passed (exit code 0)`; runtime host tests 364 and 384 passed | 417 s |
| `make run`, the first commands, `lua-admin /mnt/files/demo.lua` | shell at `slmos>`; see below | 109 s (includes building `build/kernel`) |
| `make kernel PLATFORM=RASPI5` / `JETSON_ORIN_NANO` / `X86_64` | all built; Jetson printed the no-SASS warning | 91 s / 90 s / 51 s |
| `make runtime-test` alone | both feature sets passed | 19 s |

**From `git clone` to a passing `make test` on a bare image, installs
included: 14 min 22 s** (clone started 09:54:12Z, `PASSED` at 10:08:34Z).
The `make test` step alone took 6 min 57 s with no Rust crates downloaded yet.

The last step of `run-b-new-docs.txt`, added after the fact review, records
three more checks in the same container. Disk use (`du -sh`): system packages
under `/usr` 2.7 GB, `~/.rustup` 1.3 GB, `~/.cargo` 24 MB,
`/opt/arm-gnu-toolchain` 478 MB, the repository with its build directories
646 MB (788 MB in an earlier hand-run `du`, before `make kernel-clean`). The
QEMU ARM64 `make kernel` from a clean build directory with the crates
downloaded: 94 s. `make debug` with `gdb-multiarch`: `aarch64-none-elf-gdb --version` fails with
`error while loading shared libraries: libncursesw.so.5`;
`make gdb GDB=gdb-multiarch` attaches, and a batch `gdb-multiarch` session
stopped at `real_start` (0x40010000), then at `kernel_main` after `b kernel_main`
and `c`.

The x86-64 kernel built on the first try because step 2 now installs the GSP
firmware. The scripted `make run` step typed its commands before the shell was
up (the kernel was still building), so its first character was lost and
`telnetd start` reported `network not initialized`; the telnet path was then
checked separately (below), and the docs now say `net init` comes first.

## Run A: the old docs (`run-a-old-docs.txt`)

Run A followed the pre-refresh `setup.md` and `getting-started.md` as written.
Everything it found is fixed in the rewritten docs:

| # | Old doc said or lacked | What happened | Now |
|---|---|---|---|
| A1 | No clone step or URL; `cd /path/to/CS-496-Capstone-SLM-Operating-System` | The repository is `SLM-Operating-System` | `setup.md` 1 |
| A2 | Plain `sudo apt install` | In a container the tzdata and keyboard prompts stop it; `python3` was not listed (it arrived as a dependency) | `setup.md` 2: container note, `python3` listed |
| A3 | ARM toolchain 14.2.rel1 | CI and the project build on 13.3.rel1 (pinned with a checksum in CI); 14.2 also built | `setup.md` 3: 13.3.rel1 with the checksum |
| A4 | `rustup` stable plus `rustup target add` | `rust-toolchain.toml` pins 1.94.1 and the targets, installed on first use | `setup.md` 4 |
| A5 | PATH only in `~/.bashrc` | `bash -lc 'make check-tools'` reported `aarch64-none-elf-gcc` and `-gdb` missing; a later build in `bash -lc` failed at CMake's compiler check | `setup.md` 5: `~/.profile` too, `bash -lc` note |
| A6 | `make check-tools` prints "All required tools found" | It prints one line per tool and exits 0 even with tools missing | `setup.md` 6; #1484 |
| A7 | `make kernel PLATFORM=X86_64` | Stopped in `nvidia_gsp_firmware.S` without the GSP firmware; after installing it, failed again until `make kernel-clean` | `setup.md` 2, `building.md`, `troubleshooting.md`; #1247 comment |
| A8 | `lua /mnt/files/demo.lua` | `attempt to call a nil value (field 'component_run')`; `lua-admin` works | `getting-started.md`; #1483 |
| A9 | Demo alerts | `[msg] publish: topic name too long (max 15 bytes)`, `Alerts seen: 0` | Docs state the limit; #1397 comment |
| A10 | Shell prompt `slm>`, three built-in components | The prompt is `slmos>`; there are six | `getting-started.md`, `tutorials/component.md` |
| A11 | Jetson build without notes | Without `nvcc` and the GA10B firmware the image has no GPU path (operator library stub, 32 bytes) | `setup.md` 7 |

Run A also timed a second clone through `make test` with the tools installed
and the crates already downloaded: **7 min 8 s** from `git clone` to `PASSED`
(at `4e2f0368`). A timestamped rerun in that checkout took 4 min 37 s: host
checks about 35 s, host unit tests 21 s, runtime host tests 13 s per feature
set, deploy-script tests about 80 s, QEMU suite 112 s.
`make check-braces BRACES_ARGS=--all` reported
`0 violation(s), 0 file(s) unparsed` (69 s), and `make test PLATFORM=X86_64`
passed (`isa-debug-exit code 1 = success`, 265 s).

At the end of run A's log:

- **Telnet under `make run`:** `net init`, then `telnetd start`, then a TCP
  connection to `127.0.0.1:2323` inside the container got the
  `SLM-OS Debug Shell (tcp)` banner and answered `uptime`.
- **The component tutorial:** steps 1 and 2 of `tutorials/component.md` were
  applied verbatim to a fresh clone by
  a script that copies the two code blocks into
  `kernel/src/component_runtime.c`. The kernel built (89 s, no new warnings),
  and step 4's commands printed `[temp_alert] HIGH: 95 (alert #1)` for the
  second message, as the tutorial says. That step first failed at CMake's
  compiler check because run A's container still had the old PATH setup
  (finding A5); it passed after the `~/.profile` line was added.

## After the new-developer review

The tutorial's QEMU session ran `component run digit_classifier` and then
`msg send /input/digits go`. In the reviewer's container and in run B's
container, the shell read nothing until `digit_classifier` had timed out and
exited, so the message reached no subscriber. The cause is #1491:
`digit_classifier` runs at `NORMAL` priority and polls with `yield()` on CPU 0,
and that starves the `IDLE` shell. The tutorial now shows a `listener`-only
session, re-run in run B's container with the output it quotes, and names the
defect. The same run checked that the telnet client comes from the `telnet`
package (`inetutils-telnet` 2.5) and that a session to port 2323 opens after
`net init` and `telnetd start`.

## Not checked in a container

Board deploys (Pi 5, Jetson, x86-64 SSD), the GA10B firmware fetch (needs a
running Jetson), and the CUDA 12.0 `nvcc` path. These steps are marked in
`setup.md` and `building.md` with links to the deploy and lab docs.
