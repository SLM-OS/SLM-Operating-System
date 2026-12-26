# Shell / Observability — Fact Sheet

Interactive shell, command surface, observability commands, multi-session.

## Matrix

| Sub-capability | QEMU (ARM64) | Pi 5 | Jetson | x86-64 |
|---|---|---|---|---|
| Shell task | Kernel task on CPU 0 | Same | Same | Same |
| Console I/O | UART PL011 | UART via RP1 (polled) | UART via UARTC + TCU HSP RX | 16550 COM1 |
| Prompt | `slmos>` | Same | Same | Same |
| Command count (default image, networking on, SSH off) | 74 | 77 | 91 | 68 |
| Dispatch table | `builtin_commands[]`, plus commands added with `shell_register_command()` | Same | Same | Same |
| Help / help `<cmd>` | ✅ | ✅ | ✅ | ✅ |
| System info (`mem`, `tasks`, `cpu`, `uptime`, `vmm`, `ipc`) | ✅ | ✅ | ✅ | ✅ |
| Benchmarks (`bench context`, `irq`, `ipc`, `smp`, `stealing`, `idle-wakes`, `shared`, `matmul`, `conv`, `q4kdot`, `infer-stress`, `all`; full list in [`shell.md`](../shell.md#bench)) | ✅ | ✅ | ✅ | ✅ |
| Latency histograms (#196) | ✅ | ✅ | ✅ | ✅ |
| `top` live display (#191) | ✅ | ✅ | ✅ | ✅ |
| `sched trace` (#192) | ✅ | ✅ | ✅ | ✅ |
| ONNX model commands (`model load/list/info/infer/infer-file/bench/profile/pools/stats/gpu/unload/swap`) | ✅ | ✅ | ✅ | ✅ |
| Language model commands (`slm load/launch/prompt/stream/stop/stats/runner/ask`) | ✅ | ✅ | ✅ (CPU and GPU) | ✅ |
| Filesystem commands | ✅ | ✅ | ✅ | ✅ |
| `sync`, `shutdown`, `reboot` (save `/mnt/files` first, #1561) | ✅ | ✅ on pi-5-2, 2026-12-16; `force` not run on a board | ✅ `sync` and `shutdown` on jetson-nano-2, 2026-12-16 (`/mnt/files` is a RAM disk); `force` not run on a board | 🟡 `shutdown` halts, no power-off |
| Component commands (`component list/run/swap/register/status`) | ✅ | ✅ | ✅ | 🟡 no EL0 |
| Message router (`msg send/list/subscribe`) | ✅ | ✅ | ✅ | ✅ |
| Network commands (`net` incl. `linklog`/`dhcpbench`/`pump`, `ping`, `ifconfig` incl. `<if> down\|up`, `netstat`, `tcpsh`) | ✅ | ✅ | ✅ (RJ45 and USB CDC-ECM) | ✅ |
| Lua (`lua`, `lua -e`, `lua <file>`) | ✅ | ✅ | ✅ | ✅ |
| Scheduler (`sched`, `sched policy`, `sched stats`) | ✅ | ✅ | ✅ | ✅ |
| Diagnostic (`dtb`, `timdiag`, `peek`, `macbdiag`, `pmu`) | ✅ (`pmu` skips event values under TCG) | ✅ | ✅ | 🟡 (`timdiag` / `pmu` ARM-only — `pmu` x86 sibling tracked as #870) |
| Network benchmarks (`iperf3 -s`, `iperf3d start\|stop\|status`, `bulk listen\|send\|status\|stop\|free`, #25) | ✅ | ✅ | ✅ | ✅ |
| Jetson RJ45 / PCIe C8 (`c8`, `rtl`, `pcietrain`, `rtldiag`, #25) | — | — | ✅ | — |
| Kernel-replace admin (`kernel status/stage/activate/promote/rollback`) | 🟡 no boot volume | ✅ tryboot-driven | 🟡 no boot volume | 🟡 no boot volume |
| GPU shell | 🟡 `gpu` (switches and status; no GPU) | 🟡 Same | ✅ `gpu`, `nvgpu cold [step]`, `nvgpu cold check`, `nvgpu oplib cold` | 🟡 `gpu init/sec2/vram/regs` (bring-up only) |
| Clocks and temperature (`clocks [fixed\|auto]`, `thermal`, `cpu ndiv`) | — | 🟡 `thermal` (no fan control), `mboxclk` | ✅ | — |
| Multi-session TCP shell (port 2323) | ✅ | ✅ | ✅ (RJ45 and USB CDC-ECM) | ✅ |
| Telnet protocol (IAC, ECHO, SGA, NAWS, TERMINAL-TYPE, IAC IP→Ctrl+C) | ✅ | ✅ | ✅ (RJ45 and USB CDC-ECM) | ✅ |
| Up/down arrow command history (#434, 32 × 128 B per session) | ✅ | ✅ | ✅ | ✅ |
| `telnetd` daemon controls (`start/stop/status/sessions/kick`) | ✅ | ✅ | ✅ (RJ45 and USB CDC-ECM) | ✅ |
| `NET_TELNETD_AUTOSTART` (unauthenticated telnet shell at boot) | OFF by default | **ON by default** | **ON by default** | OFF by default |
| `/etc/telnetd.conf` | ❌ no mount provides `/etc` (#1399) | ❌ (#1399) | ❌ (#1399) | ❌ (#1399) |
| `slm.telnetd_*` Lua bindings | ✅ | ✅ | ✅ (RJ45 and USB CDC-ECM) | ✅ |
| SSH daemon (port 2222, `sshd start/stop/status/fingerprint/regenerate-host-key`; `NET_SSHD=ON` builds only, default OFF) | ✅ | ✅ (autostart ON; host key and users kept on the SD card, unencrypted, #1551; checked on a board for `/mnt/files`, not for the SSH files themselves) | ✅ (autostart ON; host key and users lost at reboot, #1400) | — not built |
| SSH-session shell (wolfSSH stream → `shell_io_ssh.c` → existing REPL; command on the `ssh` line ignored, #1319) | ✅ | ✅ | ✅ | — not built |
| User management (`adduser` / `passwd` / `deluser` / `whoami`; `NET_SSHD=ON` only; `adduser`, `passwd` and `deluser` on the serial console only, #1518) | ✅ | ✅ | ✅ | — not built |

## Skipped / Blocked

- **Unauthenticated telnet on hardware** — Pi 5 and Jetson builds default `NET_TELNETD_AUTOSTART=ON`; `EXTRA_KERNEL_CMAKE_ARGS=-DNET_TELNETD_AUTOSTART=OFF` builds without it, and `telnetd stop` closes the listener at run time. A telnet session has the whole shell: every command, `poke` and `reboot` included, and `lua-admin`, whose Lua state has the admin bindings (`slm.task_create`, `slm.shell_exec`, …; checked over telnet in QEMU on 2026-12-13). Only `lua` and `admin` get the safe binding set (`lua_slm_newstate()`). There is no isolation (#29); trusted networks only ([`security.md`](../security.md#what-is-not-protected)). SSH (`NET_SSHD=ON`) authenticates, and `adduser`, `passwd` and `deluser` are refused outside the serial console (#1518), but a telnet session can still read and replace `/mnt/files/etc/passwd` with the file commands.
- **Per-session shell identity** — `whoami` returns `console` on the serial console and `ssh` in every network session, telnet included, not the SSH login name (#1401).
- **Jetson PCIe C8 / RTL8168 commands (`c8`, `rtl`, `pcietrain`, `rtldiag`, #25)** — Jetson-only. `c8 [status|asfound|up ...|off [supply]|dump]` shows C8's power and link state, runs the cold bring-up (with `novreg`, `norefclk`, `noenum`, `noirq` to leave steps out for experiments), powers C8 down and dumps APPL/DBI/iATU/config evidence; `c8 asfound` makes BPMP queries and reads the supply GPIO only, so it is safe while C8 is cold. `rtl [status|stats|counters|regs|phy|mmd|eee|ethtool|dump|reset|linkflap [<ms> [tx <n>]]|speed 1000|100|10|auto]` shows the RTL8168's state, counters, registers and EEE state; `linkflap` drops the carrier by powering the PHY down and times the recovery; `speed` is a test-only autonegotiation restart advertising one full-duplex mode (reverted at the next re-open). All of them go through the C8 power guard (`kernel/drivers/pcie/pcie_c8_guard.h`, host check `make check-c8-guard`) and, when they refuse, print one line naming the reason and return the code without touching any C8 register: -20 `PCIE_C8_REFUSED_NOT_POWERED` (C8 not powered), -21 (not a UEFI boot; reachable only on QEMU DIRECT, since a non-UEFI Jetson boot halts at the `unsupported entry` line), -22 `PCIE_C8_REFUSED_NO_BPMP` (BPMP unavailable). `pcietrain` powers C8 through BPMP itself and reports a failed attempt as -23 `PCIE_C8_FAILED_BRINGUP` (host init) or -24 `PCIE_C8_FAILED_LINK` (LTSSM never reached L0); 0 means the link is at L0. `rtl` also refuses with -39 (`TEGRA_PCIE_ERR_NO_LINK`) while the endpoint is not usable (link down, or not enumerated since the last power-up or retrain). It snapshots registers under a short C8 access bracket (`tegra_pcie_c8_access_begin/_end`) and prints after releasing it, so `c8 off` is never held up by console output.
- **Network diagnostics and benchmarks (#25)** — `net linklog [n] [eth0|usb0]` prints the last carrier changes on the boot clock; `net dhcpbench <eth0|usb0> [n]` times n fresh DHCP exchanges as JSON lines and releases the lease each time (run it from the serial console, not over telnet on that interface); `net pump [poll|wake]` shows and switches the net_pump cadence; `iperf3 -s` / `iperf3d` is an iperf3 3.x server driven by a stock client; `bulk` is the DUT side of the 1 GiB raw-TCP transfer (`docs/evidence/nic-25/tools/bulk_xfer.py`). Details: `docs/networking.md`.
- **Jetson multi-session shell over the RJ45** — works on every boot that brings `eth0` up (#25; some boots of jetson-nano-1 didn't, the last recorded one in December 2026, #1340). It also works over a USB CDC-ECM adapter (`usb0`), which the lab boards no longer have. UARTC remains the local single-session console.
- **Command completion** — not implemented. Tab completion (#TBD) is out of scope for the current shell.
- **Reverse search (Ctrl-R), prefix search, history expansion (`!!` / `!N`), persistent history across reboot** — out of scope for #434; tracked separately if/when needed. Up/down arrow recall + in-place edit of the recalled line is the implemented surface.
- **Left/right arrow in-line cursor movement** — not implemented. Backspace-from-end is the only in-line edit operation; the line-edit loop in `shell_read_command` deliberately drops the parameter byte for unknown CSI sequences and lets the trailing byte fall through to the data path (an unrecognized arrow ends up echoing the bare letter).
- **`timdiag fiq` on Jetson** — runs only when asked for by name; it may crash the board if the EL3 firmware traps Group 0 register access.
- **Shell from a secondary CPU** — the console shell task is pinned to CPU 0. Secondary CPUs may print: the UART lock is an IRQ-saving spinlock that excludes other CPUs on every platform once `vmm_init()` has enabled hardware locking (`kernel/src/kprintf.c`).

## See also

- `docs/shell.md` (narrative)
- `docs/archive/plans/dynamic-kernel-replace-plan.md` (`kernel` admin command surface)

*Last updated: 25 December 2026*
