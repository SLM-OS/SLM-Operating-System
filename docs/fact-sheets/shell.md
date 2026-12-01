# Shell / Observability — Fact Sheet

Interactive shell, command surface, observability commands, multi-session.

## Matrix

| Sub-capability | QEMU (ARM64) | Pi 5 | Jetson | x86-64 |
|---|---|---|---|---|
| Shell task | Kernel task on CPU 0 | Same | Same | Same |
| Console I/O | UART PL011 | UART via RP1 (polled) | UART via UARTC + TCU HSP RX | 16550 COM1 |
| Prompt | `slmos>` | Same | Same | Same |
| Command count | ~50 | Same | Same | Same |
| Dispatch table | `builtin_commands[]` | Same | Same | Same |
| Help / help `<cmd>` | ✅ | ✅ | ✅ | ✅ |
| System info (`mem`, `tasks`, `cpu`, `uptime`, `vmm`, `ipc`) | ✅ | ✅ | ✅ | ✅ |
| Benchmarks (`bench context`, `bench irq`, `bench ipc`, `bench smp`, `bench stealing`, `bench idle-wakes`, `bench all`) | ✅ | ✅ | ✅ | ✅ |
| Latency histograms (#196) | ✅ | ✅ | ✅ | ✅ |
| `top`-like live display (#191) | ✅ | ✅ | ✅ | ✅ |
| `sched trace` (#192) | ✅ | ✅ | ✅ | ✅ |
| Model commands (`model load/list/info/infer/bench/pools/stats/gpu/unload`) | ✅ | ✅ | ✅ | ✅ |
| Filesystem commands | ✅ | ✅ | ✅ | ✅ |
| Component commands (`component list/run/swap/register/status`) | ✅ | ✅ | ✅ | 🟡 no EL0 |
| Message router (`msg send/list/subscribe`) | ✅ | ✅ | ✅ | ✅ |
| Network commands (`net` incl. `linklog`/`dhcpbench`/`pump`, `ping`, `ifconfig` incl. `<if> down\|up`, `netstat`, `tcpsh`) | ✅ | ✅ | ✅ (RJ45 on UEFI-direct boots, USB CDC-ECM on both) | ✅ |
| Lua (`lua`, `lua -e`, `lua <file>`) | ✅ | ✅ | ✅ | ✅ |
| Scheduler (`sched`, `sched policy`, `sched stats`) | ✅ | ✅ | ✅ | ✅ |
| Diagnostic (`dtb`, `timdiag`, `peek`, `macbdiag`, `pmu`) | ✅ (`pmu` skips event values under TCG) | ✅ | ✅ | 🟡 (`timdiag` / `pmu` ARM-only — `pmu` x86 sibling tracked as #870) |
| Network benchmarks (`iperf3 -s`, `iperf3d start\|stop\|status`, `bulk listen\|send\|status\|stop\|free`, #25) | ✅ | ✅ | ✅ | ✅ |
| Jetson RJ45 / PCIe C8 (`c8`, `rtl`, `pcietrain`, `rtldiag`, #25) | — | — | ✅ (UEFI-direct; refused with -21 after kexec) | — |
| Kernel-replace admin (`kernel status/stage/activate/promote/rollback`) | 🟡 stub (no boot media) | ✅ tryboot-driven | 🟡 stub | 🟡 stub |
| GPU/hw shell (`gpu`, `nvgpu phase-N`) | — | — | ✅ | ✅ |
| Multi-session TCP shell (port 2323) | ✅ | ✅ | ✅ (RJ45 on UEFI-direct boots, USB CDC-ECM on both) | ✅ |
| Telnet protocol (IAC, ECHO, SGA, NAWS, TERMINAL-TYPE, IAC IP→Ctrl+C) | ✅ | ✅ | ✅ (RJ45 on UEFI-direct boots, USB CDC-ECM on both) | ✅ |
| Up/down arrow command history (#434, 32 × 128 B per session) | ✅ | ✅ | ✅ | ✅ |
| `telnetd` daemon controls (`start/stop/status/sessions/kick`) | ✅ | ✅ | ✅ (RJ45 on UEFI-direct boots, USB CDC-ECM on both) | ✅ |
| `/etc/telnetd.conf` + `NET_TELNETD_AUTOSTART` | ✅ | ✅ | ✅ (RJ45 on UEFI-direct boots, USB CDC-ECM on both) | ✅ |
| `slm.telnetd_*` Lua bindings | ✅ | ✅ | ✅ (RJ45 on UEFI-direct boots, USB CDC-ECM on both) | ✅ |
| SSH daemon (port 2222, `sshd start/stop/status/fingerprint/regenerate-host-key`) | ✅ | ✅ | ✅ (autostart ON) | ✅ (autostart ON) |
| SSH-session shell (wolfSSH stream → `shell_io_ssh.c` → existing REPL) | ✅ | ✅ | ✅ | ✅ |
| User management (`adduser` / `passwd` / `deluser` / `whoami`) | ✅ | ✅ | ✅ | ✅ |

## Skipped / Blocked

- **Unauthenticated telnet on hardware** — Pi 5 and Jetson lab/demo builds default `NET_TELNETD_AUTOSTART=ON`, but an explicit `-DNET_TELNETD_AUTOSTART=OFF` still wins. Lua sessions opened by telnet land on the safe binding surface (`lua_slm_newstate()`), so admin mutators (`slm.component_run`, `slm.model_load`, `slm.sched_set_policy`, `slm.task_create`, `slm.shell_exec`, `slm.hailo.*`, …) are unreachable from a remote session. That's acceptable only on trusted networks; SSH (#199, shipped) is the authenticated path — `ssh -p 2222 root@<board-ip>` after a one-time console-side `adduser`.
- **Per-session shell identity (`whoami` returns the SSH login name)** — not yet plumbed. The bootstrap gate works (auth refuses until `passwd_any_users()`) but the per-session identity carry-through into `shell_session` is a follow-up; today `whoami` reports `ssh` rather than the authenticated user.
- **Jetson PCIe C8 / RTL8168 commands (`c8`, `rtl`, `pcietrain`, `rtldiag`, #25)** — Jetson-only. `c8 [status|asfound|up ...|off [supply]|dump]` shows C8's power and link state, runs the cold bring-up (with `novreg`, `norefclk`, `noenum`, `noirq` to leave steps out for experiments), powers C8 down and dumps APPL/DBI/iATU/config evidence; `c8 asfound` makes BPMP queries and reads the supply GPIO only, so it is safe while C8 is cold. `rtl [status|stats|counters|regs|phy|mmd|eee|ethtool|dump|reset|linkflap [<ms> [tx <n>]]|speed 1000|100|10|auto]` shows the RTL8168's state, counters, registers and EEE state; `linkflap` drops the carrier by powering the PHY down and times the recovery; `speed` is a test-only autonegotiation restart advertising one full-duplex mode (reverted at the next re-open). All of them go through the C8 power guard (`kernel/drivers/pcie/pcie_c8_guard.h`, host check `make check-c8-guard`) and, when they refuse, print one line naming the reason and return the code without touching any C8 register: -20 `PCIE_C8_REFUSED_NOT_POWERED` (UEFI-direct boot, C8 not powered), -21 `PCIE_C8_REFUSED_KEXEC` (every kexec boot: SLM-OS does not bring C8 up after kexec), -22 `PCIE_C8_REFUSED_NO_BPMP` (BPMP unavailable). `pcietrain` powers C8 through BPMP itself and reports a failed attempt as -23 `PCIE_C8_FAILED_BRINGUP` (host init) or -24 `PCIE_C8_FAILED_LINK` (LTSSM never reached L0); 0 means the link is at L0. `rtl` also refuses with -39 (`TEGRA_PCIE_ERR_NO_LINK`) while the endpoint is not usable (link down, or not enumerated since the last power-up or retrain). It snapshots registers under a short C8 access bracket (`tegra_pcie_c8_access_begin/_end`) and prints after releasing it, so `c8 off` is never held up by console output.
- **Network diagnostics and benchmarks (#25)** — `net linklog [n] [eth0|usb0]` prints the last carrier changes on the boot clock; `net dhcpbench <eth0|usb0> [n]` times n fresh DHCP exchanges as JSON lines and releases the lease each time (run it from the serial console, not over telnet on that interface); `net pump [poll|wake]` shows and switches the net_pump cadence; `iperf3 -s` / `iperf3d` is an iperf3 3.x server driven by a stock client; `bulk` is the DUT side of the 1 GiB raw-TCP transfer (`docs/evidence/nic-25/tools/bulk_xfer.py`). Details: `docs/networking.md`.
- **Jetson multi-session shell over the RJ45** — works after a UEFI-direct boot (`eth0`, #25); after a kexec boot the RJ45 is refused and the multi-session TCP shell, telnet and telnetd run over USB CDC-ECM (`usb0`). UARTC remains the local single-session console.
- **Command completion** — not implemented. Tab completion (#TBD) is out of scope for the current shell.
- **Reverse search (Ctrl-R), prefix search, history expansion (`!!` / `!N`), persistent history across reboot** — out of scope for #434; tracked separately if/when needed. Up/down arrow recall + in-place edit of the recalled line is the implemented surface.
- **Left/right arrow in-line cursor movement** — not implemented. Backspace-from-end is the only in-line edit operation; the line-edit loop in `shell_read_command` deliberately drops the parameter byte for unknown CSI sequences and lets the trailing byte fall through to the data path (an unrecognized arrow ends up echoing the bare letter).
- **`timdiag fiq` on Jetson** — disabled, known to crash EL3 handler.
- **Shell from a secondary CPU** — shell task is pinned to CPU 0. Secondary CPUs do not print (the UART lock on Pi 5/Jetson is IRQ-disable-only, deliberately not cross-CPU-safe).

## See also

- `docs/shell.md` (narrative)
- `docs/archive/plans/dynamic-kernel-replace-plan.md` (`kernel` admin command surface)

*Last updated: 30 November 2026*
