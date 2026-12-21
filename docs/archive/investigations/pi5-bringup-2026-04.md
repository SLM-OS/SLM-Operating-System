# Raspberry Pi 5 Bare-Metal Boot Status

> **Archived 2026-12-21 (docs refresh D2 batch 9).** History: the Pi 5 bring-up record, December 2025 to April 2026, with corrections up to 2026-12-20. The current page is [`docs/pi5-baremetal-status.md`](../../pi5-baremetal-status.md). This text is kept as written; paths and section references in it are as of its last edit.

**Date:** 2026-12-17 (current state checked against the code; the dated April 2026 sections are kept as history)
**Status:** 4-core SMP. All 4 Cortex-A76 cores come online through PSCI, and the kernel runs at EL2 with VHE ([ADR 0009](adr/0009-el2-vhe.md)). **Hardware-timer preemption at 100 Hz on every CPU is the default** since #777 (`SECONDARY_PREEMPT=ON COOP_PREEMPT=OFF`, PPI 26). Context switch: 233 ns (pi-5-2, 2026-12-16, [ledger](perf/context-switch.md)).

## Summary

SLM-OS boots to an interactive shell on Pi 5 hardware with all kernel subsystems up: PMM, VMM, GIC, SMP (4 cores through PSCI), IPC, VFS, LittleFS, the Rust runtime, the component system and Lua scripting. The caches are coherent in hardware, so CPU-shared state needs no cache maintenance ([ADR 0007](adr/0007-cross-cpu-coherency.md), #1193).

**Preemption model:** hardware preemption. The hypervisor physical timer (CNTHP, PPI 26) interrupts every CPU at 100 Hz at EL2, and the handler reschedules through the trampoline in `vectors.S`. While the kernel ran at EL1, no timer interrupt reached it (#99, closed). Two changes followed: a patched TF-A BL31 (`tools/tfa-patches/` 0001-0003), which `deploy/pi5/config.txt` loads as the armstub (`armstub8-2712.bin`), and the move to EL2 (#683). At EL2 the ticks also arrive on the firmware's built-in BL31: pi-5-2 ran the default build on it until its armstub was installed on 2026-12-08, and `bench irq` took 200 ticks there on 2026-12-07 ([capture](evidence/bench-1394/pi5-2-final-72581507.txt)). The cooperative model of April 2026, where `schedule()` reads `CNTPCT_EL0` and synthesizes a tick after 10 ms, is now an opt-in build (`SECONDARY_PREEMPT=OFF` plus `EXTRA_KERNEL_CMAKE_ARGS="-DCOOP_PREEMPT=ON -DPI5_COOP_PREEMPT=ON"`). Details: [`fact-sheets/preemption.md`](fact-sheets/preemption.md).

**Key achievements:**
1. Kernel at EL2 with VHE, with peripherals and timer interrupts working there (#683)
2. RP1 UART TX via PL011 flag register polling (works after MMU enable)
3. Serial console output at 115200 baud on GPIO14/15
4. Platform-specific VMM mappings (1GB L1 block descriptors for RAM, L2 tables for MMIO)
5. Hardware-timer preemption on all 4 CPUs (PPI 26; default since #777)
6. Cross-CPU dispatch to all secondary CPUs (`bench smp` placement is not reliable, #1200)
7. All subsystems boot: PMM, VMM, GIC, scheduler, IPC, VFS, LittleFS, Rust, Lua
8. Automated deploy via SDWireC + labctl on SDWire-equipped boards
9. Dual-boot / maintenance-OS deploy model preserved for no-SDWire boards

## Hardware Setup

- **Board:** Raspberry Pi 5 (BCM2712)
- **Serial adapter:** USB-TTL (CP2102 on the lab boards)
- **Connections:** GPIO14 (pin 8) = TX, GPIO15 (pin 10) = RX, GND (pin 6)
- **Baud rate:** 115200, 8N1

## What Works

| Feature | Status | Notes |
|---------|--------|-------|
| Boot to C code | ✅ Working | `boot.S` stays at EL2 and enables VHE |
| ACT LED control | ✅ Working | GPIO2 bit 9 at 0x107D517C04 |
| Serial TX | ✅ Working | PL011 flag register polling (after MMU) |
| Serial RX | ✅ Working | PL011 hardware RX (OD=1, FUNCSEL 5→4 sequence) |
| PMM (buddy) | ✅ Working | 4GB RAM detected and managed |
| VMM (MMU) | ✅ Working | 1GB L1 block descriptors for RAM, L2 tables for MMIO |
| GIC init | ✅ Working | GICv2: distributor at 0x107FFF9000, CPU interface at 0x107FFFA000 |
| Timer init | ✅ Working | 54 MHz counter, 100 Hz tick from CNTHP (PPI 26) |
| SDWireC deploy | ✅ Working | labctl MCP tools (`sdwire_update`, `boot_test`) on SDWire-equipped boards |
| No-SDWire deploy model | ✅ Supported | Use the maintenance-OS / dual-boot workflow documented in `docs/pi5-dual-boot-setup.md` and `docs/deploy/pi5-sdcard.md` |
| Preemptive scheduler | ✅ Working | 100 Hz hardware timer on every CPU; tasks run with IRQs unmasked (#1047) |
| Shell prompt | ✅ Working | `slmos>` appears after full boot |
| Performance benchmarks | ✅ Working | `bench all` — context switch, IRQ, IPC, stats |
| UART RX (input) | ✅ Working | PL011 RX works with preemptive scheduling active |
| Timer sleep | ✅ Working | sleep_ms/sleep_us using ARM timer counter + yield |
| CPU clock | ✅ Implemented | The firmware's 1500 MHz, 2400 MHz while an SLM prompt runs; see [CPU clock](#cpu-clock) |
| NC memory | ✅ Working | 2 MB non-cacheable region at 0xFFE00000, for device DMA only; run queues and the task table are cacheable since #1193 |
| UART RX IRQ | ⏸️🎫 Parked | Receive uses polling. The RP1 MSI-X engine does not fire for new characters (#247) |

## Test Results (April 5, 2026; history)

The suite of that date on Pi 5 hardware, with zero failures. It has grown since (how to run it today: [`testing.md`](testing.md)):

| Test Suite | Pass | Fail | Ignore | Total |
|---|---|---|---|---|
| IPC | 23 | 0 | 0 | 23 |
| Model Memory | 10 | 0 | 0 | 10 |
| Scheduler | 60 | 0 | 1 | 61 |
| Priority Inheritance Mutex | 7 | 0 | 0 | 7 |
| GPU | 22 | 0 | 0 | 22 |
| Component | 22 | 0 | 0 | 22 |
| VFS | 26 | 0 | 0 | 26 |
| Shell | 139 | 0 | 0 | 139 |
| VMM/TLB | 5 | 0 | 8 | 13 |
| PMM Buddy | 23 | 0 | 1 | 24 |
| LittleFS | 26 | 0 | 0 | 26 |
| Net | 12 | 0 | 1 | 13 |
| Lua | 29 | 0 | 0 | 29 |
| Integration (Multi-Core + NC) | 3 | 0 | 5 | 8 |
| **Total** | **415** | **0** | **16** | **431** |

**Ignored tests (expected):**
- VMM (5): TLB remap tests — Pi 5 uses 1GB L1 block descriptors, no L2 entries to remap
- VMM (3): ASID/TLB broadcast smoke tests — cannot validate TLB state from test
- PMM (1): `test_split_creates_buddies` — small blocks already available, no split triggered
- Net (1): platform-specific test not applicable to Pi 5

**Cross-CPU integration tests:** 15 of 15 pass on any boot where all secondary CPUs wake normally. `test_work_stealing_distributes_load` now asserts "tasks ran off the owner CPU" rather than "≥ 2 distinct CPUs ran tasks" — the latter was a proxy that flaked whenever only one stealer was alive (a single awake stealer grabs all tasks before others wake, but stealing still worked). `test_isolated_core_latency` cleans up stuck tasks on timeout so it no longer leaks. On some boots (~20 % observed during the April 16 investigation) one or more secondaries stay dormant post-boot — `sched_diag[c].schedule` never increments — which can knock out several multi-CPU tests. Issue #216 tracked this and was closed on 2026-05-06.

**Key bugs fixed to achieve reliable cross-CPU dispatch:**
1. VMM remap tests assumed L2 table entries; Pi 5 uses L1 block descriptors for RAM
2. DC CIVAC writeback bug: CPU 0's stale dirty cacheline for `cpu_data[]` overwrote secondary CPUs' `online=true` at PoC (fixed by `cache_clean_range` before booting secondaries; superseded by #1193, where the caches are coherent and the clean is removed)
3. task_exit/schedule race: timer could fire between state=TERMINATED and scheduler_remove_task(), causing panic (fixed by masking IRQs in task_exit)
4. **Spinlock cross-CPU visibility (April 16, 2026):** `STLR`-released locks stayed in the releaser's L2 and waiters' `LDAXR` read stale "locked" from their own L2 forever. Fixed in `spinlock.h` for `PLATFORM_RASPI5` with `DC CIVAC` + `DSB SY` around `LDAXR` and `STLR`, forcing lock state through DRAM. (Superseded by #1193: the caches are coherent and the DC CIVAC path is removed; see `docs/adr/0007-cross-cpu-coherency.md`.)
5. **sched_migrate_task double-queue (April 16, 2026):** Between the `task->assigned_cpu` read and the rq_lock acquire, a work-stealing thief could pull the task from old_cpu's queue. The old code then called `add_to_cpu_queue_locked(target)` unconditionally, linking the task into two queues. Fixed by checking the `remove_from_cpu_queue_locked` return value; if the task was stolen, only update `assigned_cpu` and let the thief run it.
6. **test_isolated_core_latency task leak (April 16, 2026):** `task_destroy` silently refuses to reclaim non-TERMINATED tasks. The test's 100-iteration timeout fired before the isolated-core task completed on Pi 5, leaking 10+ HIGH-priority tasks onto CPU 1 and blocking subsequent multi-CPU tests. Fixed by calling `scheduler_terminate_task` before `task_destroy` on the timeout branch.

## Boot Reliability (April 5, 2026; history)

100-cycle automated boot test with labctl's `boot_test`:

| Metric | Value |
|--------|-------|
| Total runs | 100 |
| Kernel boots successful | 92/92 (100%) |
| Infrastructure failures | 8 (Kasa smart plug auth timeouts) |
| Average boot time | 10.1s (power-on to shell prompt) |
| Boot time range | 9.6s – 10.2s |

All 8 failures were Kasa smart plug authentication errors (transient cloud API issue), not kernel failures. Every boot that successfully power-cycled reached the `slmos>` shell prompt — **zero kernel boot failures in 92 consecutive boots**.

## Performance Benchmarks (April 5, 2026)

**Superseded (#1394).** The figures in this section came from the
pre-#1394 `bench` verbs, which did not measure what they were named after:
the "context switch" did not switch tasks, the "timer jitter" timed
`yield()` calls with no interrupt in the timed path, and the "IPC
round-trip" was one task messaging its own queue. They are kept as measured
(April 2026). Current figures from the fixed verbs (pi-5-2, 2026-12-06):
236 ns per task-to-task switch, 276 ns timer tick lateness, 872 ns
two-task IPC round trip; see `docs/benchmarks.md` "Kernel Benchmarks".

Measured on Pi 5 hardware (Cortex-A76 @ default clock, 4 GB RAM) using the `bench all` shell command:

| Benchmark | Result | Rating |
|-----------|--------|--------|
| Context switch (round-trip) | 1,737 ns (1.7 µs) | Excellent (< 10 µs) |
| Timer tick jitter (min) | 1,685 ns | |
| Timer tick jitter (avg) | 1,776 ns | |
| Timer tick jitter (max) | 2,370 ns | |
| Timer tick jitter (range) | 685 ns | |
| IPC send+recv round-trip | 322 ns | |

**QEMU comparison** (same kernel, `qemu-system-aarch64 -M virt`):

| Benchmark | Pi 5 | QEMU | Notes |
|-----------|------|------|-------|
| Context switch | 1,737 ns | 2,513 ns | Pi 5 ~1.4x faster |
| Timer jitter (max) | 2,370 ns | 11,616 ns | Pi 5 much tighter |
| IPC round-trip | 322 ns | 1,773 ns | Pi 5 ~5.5x faster |

**Notes:**
- Context switch benchmark creates a high-priority task and measures 99 round-trips between yield pairs
- Timer jitter measured over 20 consecutive samples from the 54 MHz ARM Generic Timer (Pi 5) / 62.5 MHz (QEMU)
- IPC benchmark measures 100 synchronous message queue send+receive iterations
- All Pi 5 measurements taken at shell prompt with 4 CPUs online and preemptive scheduling active
- QEMU numbers are from the `bench all` shell test (test_shell_cmd_bench_all), not the unit test benchmark

## Interrupt-Driven UART (Parked, #247)

Receive uses polling. This section records how far the interrupt path got in
April 2026; the open problem is the re-arm described at its end.

The RP1 UART interrupt path traverses three hardware blocks between the PL011 and the GIC:

```
PL011 UART0 (0x1F00030000)
  → RP1 PCIE_CFG MSI-X engine (0x1F00108000) — vector 25
    → PCIe MSI-X write to 0xFF_FFFFF000
      → BCM2712 PCIe RC BAR3 (0x1000120000) remaps to MIP0
        → MIP0 (0x1000130000) → GIC SPI 153 (IRQ 185)
```

**What is configured (all from EL2 in boot.S):**
- PCIe RC BAR3: Routes MSI-X PCI address `0xFF_FFFFF000` to MIP0 at `0x10_00130000`
- MISC_CTRL: SCB_ACCESS_EN, CFG_READ_UR_MODE, RCB_MPS bits set
- MIP0: Vector 25 unmasked for host, edge-triggered
- MSI-X Enable in RP1 config space (EXT_CFG from EL2)
- PL011 IMSC: RX + receive timeout interrupts enabled
- RP1 MSIX_CFG: Vector 25 enabled with IACK_EN
- GIC: SPI 153 enabled, priority 0x40, routed to CPU 0
- IRQ handler: Reads RP1 INTSTAT, drains PL011 FIFO, writes IACK
- Ring buffer: 256-byte SPSC buffer for ISR→uart_getc handoff
- Polling fallback: Transparent — if IRQ never fires, original polling path runs

**Hardware-verified (Pi 5 `cpu` command readback):**
```
BAR3: ff_fffff01c remap=10_00130001
MSIX tbl[25]: addr=0xff_fffff000 data=0x19 ctrl=0x0
MSI-X cap: 0x803c0011 (Enable=1 FuncMask=0)
MSIX_CFG[25]: 0x9 (ENABLE + IACK_EN)
```

**MSI-X→MIP0 path is functional** (April 6, 2026): Removing IACK_EN causes an IRQ storm (system hangs from continuous MIP0→GIC interrupts), proving TLPs reach MIP0 and generate GIC SPIs. With IACK_EN, system is stable (single fire, auto-masked).

**Remaining blocker: MSIX_CFG re-arm.** After init IACK, the engine doesn't fire for new characters (`cpu` shows `irq_count=0`). Init sequence was fixed to disable IMSC before IACK (prevents level-triggered livelock), post-init diagnostic confirms clean state. The engine re-arm behavior with IACK_EN needs further investigation — see `docs/archive/investigations/pi5-uart-irq-investigation.md` and #247. Polling fallback works via hybrid `uart_getc` (ring buffer check + PL011 polling).

**Root cause of original failure (resolved):** We originally configured BAR1, which firmware uses for RP1 peripheral MMIO. Linux uses BAR3 for MSI-X routing. Also, MSI-X PCI address high byte should be 0xFF (device tree), not 0x0F (Circle framework).

## Configuration

The canonical `config.txt` and `tryboot.txt` live in `deploy/pi5/`
and are the source of truth — `docs/deploy/pi5-sdcard.md`'s
provisioning script `cp`s them onto the boot partition. The keys
below document what each line does; diff against
`deploy/pi5/config.txt` to check a card.

### config.txt — required keys

```
arm_64bit=1
kernel_address=0x80000
kernel=kernel_2712.img

# Critical: Firmware pre-initializes PCIe/RP1 for bare-metal
pciex4_reset=0
uart_2ndstage=1
os_check=0
```

The `pciex4_reset=0` and `uart_2ndstage=1` settings tell the firmware to leave PCIe/RP1 initialized, eliminating the need for complex PCIe host bridge initialization from Circle.

### config.txt — recommended (defensive) keys

These are not required to boot but are present in `deploy/pi5/config.txt`:

| Key | Effect | Why |
|---|---|---|
| `armstub=armstub8-2712.bin` | Loads that file from partition 1 as the EL3 firmware | It is the patched TF-A BL31 (see "Preemption model" above). With the line present the file must be there. `make tfa-pi5` builds it, but not as checked in (#1508); `make armstub-pi5` writes a different file to the same path |
| `auto_initramfs=0` | Don't try to load an initramfs | Defensive — SLM-OS has no Linux, no initramfs. Without this, firmware can speculatively load `initramfs_2712` over the kernel load address and corrupt it. |
| `arm_boost=1` | Meant to allow the board's full CPU clock | **Not shown to raise the clock under SLM-OS.** pi-5-2, whose card doesn't have this line, runs SLM-OS at 1500 MHz, not the 2400 MHz maximum ([#1544](https://github.com/SLM-OS/SLM-Operating-System/issues/1544)); a card with the line has not been read. |
| `disable_overscan=1` | Turn off display overscan | Cosmetic — no display in lab use, but keeps `cmdline.txt`-free behavior consistent across cards. |

### tryboot.txt — required when using `kernel activate`

`tryboot.txt` carries the same key/value pairs as `config.txt`
except `kernel=tryboot.img` (the file-header comments differ to
explain each file's role). Pi 5 firmware loads it INSTEAD OF
`config.txt` when the bootloader tryboot flag is armed (one-shot,
set by `kernel activate`). See `deploy/pi5/README.md`. `kernel activate`
refuses a card without a usable `tryboot.txt` (#1572;
[`shell.md`](shell.md#what-kernel-activate-checks)).

**A kernel built before the #1572 fix does not check for the file.** Its
`kernel activate` must not be run on a card without `tryboot.txt`: the firmware
then finds no config to boot from, and the board can stay silent even after cold
power cycles.

`[tryboot]` is **not** a config.txt filter section on Pi 5; the
mechanism is the separate `tryboot.txt` file. Adding `[tryboot]`
to `config.txt` confused firmware on `pieeprom-2024-09-23.bin`
and broke boot.

## CPU clock

The firmware hands over with the ARM clock at 1500 MHz (read on pi-5-2), and
the board's maximum is 2400 MHz. `kernel/sched/cpu_boost.c` asks the firmware
for 2400 MHz, or its reported maximum if that is lower, while an SLM prompt
runs on the CPU, and puts the previous rate back when the last one ends
([#1544](https://github.com/SLM-OS/SLM-Operating-System/issues/1544)). It never
overclocks.

**How it works.** A prompt only registers itself in a small table and wakes the
`cpu_boost` task; that task makes every firmware call. It reads the rate before
raising it and restores that value, not a constant. A prompt that returns
removes its entry. One whose task was killed can't, so the `cpu_boost` task
checks every 500 ms that each registered task still exists (same slot
generation, not terminated, not lost with a CPU that was powered off), and
drops the entry if not. The clock therefore returns at once after a normal end,
an error, `slm stop`, Ctrl-C or a closed connection, and after the shell's
`kill` or Lua's `slm.task_kill`, which stop the prompt before they end its task
(#1636). After a raw `task_kill()` from kernel code it takes about half a
second. A prompt that faults on a secondary CPU takes that CPU down, and the
clock comes back only after the CPU supervisor has started the CPU again.

`reboot`, `shutdown` and `kernel activate` in mid-prompt neither wait for the
prompt nor make a clock call: the reset itself puts the clock back.

- `reboot`: measured on pi-5-2 (2026-12-19, build `d28e7cd0`). `reboot force` was
  given during a prompt with the clock at 2400 MHz. The next boot read 1500 MHz, set and
  measured, and the set rates of all 16 firmware clocks were those of a cold
  boot.
- `shutdown` and `kernel activate`: not measured. By the TF-A source both end in
  the same full chip reset as `reboot` (`rpi3_watchdog_reset` in
  `plat/rpi/common/rpi3_pm.c`), after which the firmware sets the clocks up
  again. That holds for a card with the TF-A armstub, as on pi-5-2; what the
  firmware's built-in BL31 does was not checked.

**Measured on pi-5-2** (2026-12-20,
[evidence](evidence/cpu-clock-1544/README.md)): SmolLM2-135M decodes at
33.70 tok/s instead of 21.34. Ten minutes of decoding on one thread did not
throttle: the clock measured 2400 MHz throughout, and the chip peaked at 71.9 °C,
still rising by 0.2 to 0.4 °C per minute. Idle power afterwards settles where it
does after a decode at 1.5 GHz.

The `cpu_boost` task is pinned to CPU 0, which is never powered off, so it
cannot be lost with a secondary. If it is killed, the CPU supervisor starts it
again and it continues from the stored state. The supervisor checks once a
second, but runs at low priority on CPU 0: while a normal-priority task keeps
that CPU busy, the check waits, and the clock with it.

**When the firmware refuses.** The prompt runs at the clock the CPU has. A
restore counts only when the clock reads back as the saved rate, and `thermal`
shows `restoring` until then. It is tried again after 500 ms, and the wait
doubles with each failure up to 30 s; a new prompt starts it over. While the
mailbox does not answer at all, each call polls for a second and keeps other
tasks off CPU 0 for that time, up to three seconds in a row.

**What is printed.**

- One `[WARN] cpu_boost:` line when raises start to fail, one when restores
  start to fail, and one when the firmware's maximum is below 2400 MHz. The
  next such line comes only after a success in between.
- One `[WARN] cpu_boost:` line per raise when the firmware holds the CPU back
  (low voltage, capped frequency, heat), with the throttle word and the
  temperature. It is checked every 500 ms while the clock is raised and once
  more before the restore. The requested rate stays as it is.
- The mailbox driver's own `[ERROR] mailbox:` line for every call that gets no
  answer. These are not limited to one: a raise can print two, every try of the
  restore two, and the throttling check one per raise. A buffer whose answer
  never comes stays in use; after eight of them calls fail at once, still with
  a line each. A `cpu_boost` task killed in the middle of a call also costs its
  buffer.

**What it does not cover.**

- Model loading, ONNX inference and prompts on a GPU program run at the normal
  clock.
- A kernel panic or a fault on CPU 0 during a prompt can leave the clock raised
  until the board is reset. A mailbox call is unsafe there: the code that failed
  may hold the mailbox lock, and the call would hang before the fault dump is
  out.
- The rate put back is the one read before the raise. If the firmware was
  throttling at that moment and reported a lowered rate, that rate comes back.
  This has not been seen on a board.
- Firmware throttling still applies, and SLM-OS does not work around it.
  `thermal` shows it: throttling now, and since boot.

**Other clocks rise with it.** The request leaves the firmware's turbo setting
on (`skip_setting_turbo` 0, as Linux does). On pi-5-2 (2026-12-19) the measured
rates of firmware clocks 4, 5, 6, 7, 11 and 12 went from 500 MHz to 910-960 MHz
during a prompt. `mboxclk` shows this only in the measured rate, not in the
configured one. After the restore all clocks were back. The clocks of the SD
card (1) and the UART (2) did not move.

Timing does not depend on the CPU clock: delays, timeouts and the tick use the
54 MHz system counter. The cycle counter does, so `pmu` and the AI scheduler's
cache-miss input (misses per cycle) shift while a prompt runs.

## Known Limitations

1. **~~UART flag register:~~** ~~Reading from UART_FR causes data abort.~~ **RESOLVED** — Flag register reads work correctly after MMU enable with proper device memory mapping (nGnRnE) for the RP1 region. The earlier crash was caused by the VMM not mapping the RP1 address space at all.

2. **~~Spinlocks:~~** **RESOLVED** — Hardware spinlocks work after MMU enable. Before MMU, a runtime flag (`spinlock_hw_enabled`) gates barrier-only fallback. The exclusive monitor requires cacheable memory, which is available only after VMM initialization.

3. **~~Cache coherency / cross-CPU dispatch:~~** **RESOLVED (April 7, 2026)** — Tasks dispatched to CPUs 1-3 complete. Today an idle CPU waits in WFI and is woken by its timer tick or by the SGI that `smp_notify_cpu()` sends (#1396). The rest of this item is the April 2026 design, kept as history.

   **Solution (April 2026):** Non-cacheable (NC) memory at `0xFFE00000` (2MB) bypasses L2 incoherency. Run queues, task table, and diagnostic counters all in NC. (Superseded by #1193: the caches are coherent and this state is now cacheable; see `docs/adr/0007-cross-cpu-coherency.md`.) Idle tasks use WFE (wait-for-event) instead of WFI — CPU 0 sends SEV when dispatching work. Round-robin load balancing distributes tasks across all CPUs.

   **Key fixes (April 7):** Hardcoded MPIDR table for cpu_id() (avoids stale cacheable BSS reads), MPIDR Aff1 extraction (Pi 5 uses bits[15:8] not bits[7:0]), scheduler_start() accepts CPU ID parameter, timer_handler reads CNTFRQ from system register (stale cacheable timer_interval caused IRQ storm).

   **Left open then, resolved since:** timer-based preemption on secondary CPUs. It is live on all CPUs since PR #742 and the default since #777. Investigation history: `docs/archive/investigations/pi5-cross-cpu-dispatch-investigation.md`.

4. **~~Timer IRQ hang~~** **RESOLVED** — Timer interrupts arrive from CNTHP (PPI 26) at EL2.

5. **~~Timer interrupts break UART RX~~** **RESOLVED** — Root cause was DAIF initialization in new tasks. See "Resolved Blocker" section for full details.

6. **~~Doubled early boot output / boot garbling:~~** **RESOLVED** — An early hand-written armstub (about 200 bytes, replacing TF-A) caused ~60% of boots to produce garbled output or hang, and was removed. Today's file of the same name, `armstub8-2712.bin`, is something else: the patched TF-A BL31 (about 32 KB), installed on pi-5-2 since 2026-12-08 ([`lab-operations.md`](lab-operations.md#raspberry-pi-5-boards)).

7. **DTB pointer missing:** If `x0` is NULL at entry, `kernel_main` scans from 0x2FFF0000 down to 0x2E000000 for the FDT magic, but a blob found that way is never parsed, and the kernel uses its platform defaults (#1277, open).

8. **SDWireC compatibility:** Works with slower SD cards (29 GB tested). Faster UHS-I cards (SDR104) may fail through the SDWireC's analog MUX. The original SDWire (micro-USB) is incompatible with Pi 5.

9. **Known problems not fixed yet** (2026-12-17): bulk Ethernet traffic collapses (#1425), pi-5-1 has no Ethernet link (#1393), pi-5-1 can boot silent after an SDWire switch (#1195), `make tfa-pi5` does not build as checked in (#1508).

## Pi 5 UART Architecture

| UART | Address | Access | Status |
|------|---------|--------|--------|
| RP1 UART0 | 0x1F00030000 | GPIO header pins 8/10 | **Working** |
| BCM2712 UART | 0x107D001000 | 3-pin JST connector | Not used (needs cable) |

The GPIO header UART uses the RP1 southbridge chip connected via PCIe. With proper config.txt settings, the firmware leaves this accessible for bare-metal code.

## Resolved Blocker: Timer Interrupts Breaking PL011 RX

**Status: RESOLVED** (April 2, 2026)

### Root Cause

New tasks were initialized with `DAIF=0` (all exceptions unmasked). During the first context switch into a task, the DAIF restore in `context.S` runs early in the restore sequence — before general-purpose registers, stack pointer, and FPU state are fully loaded. With `DAIF=0`, this immediately unmasked IRQs, allowing the timer ISR to fire mid-register-restore. The timer ISR corrupted the partially restored context, which manifested as UART RX failure (the symptom that led to weeks of investigation).

### Fix

Initialize the `daif` field in new task contexts to `0x080` (IRQ masked) in `task_create_with_priority()`. This ensures the first context switch completes all register restores before any interrupt can fire. Since #1047, `task_entry_trampoline` unmasks IRQs before the task's entry function runs. Before that nothing did: `spin_unlock_irqrestore()` restores the saved, still masked state, so tasks ran with IRQs masked.

### Why the Symptom Was Misleading

The corruption appeared as "timer interrupts break UART RX" because:
- RX polling in `uart_getc()` reads from RP1 via PCIe — a path sensitive to register/stack corruption
- TX was unaffected because `uart_putc()` is simpler and less sensitive to context state
- The bug only triggered on the *first* switch into a new task (subsequent switches saved/restored DAIF correctly from the running task's actual state)
- Disabling the timer masked the symptom by preventing the ISR from firing during the vulnerable window

### Investigation History (Preserved for Reference)

The following were ruled out during investigation before the true root cause was found:

- Baud rate: confirmed 50 MHz clock is correct (48 MHz produces garbled output)
- GPIO15 configuration: FUNCSEL=4, IE=1, OD=1, PUE=1 — all correct
- RP1 signal path: STATUS register confirms INFROMPAD→INFILTERED→INTOPERI all connected
- PL011 hardware: loopback test passes (TX→RX internally, receives 0x55 correctly)
- MMU: RX works after MMU enable (before timer start)
- GIC init: RX works after GIC initialization
- IRQ unmasking: RX works with IRQs unmasked (no timer running)
- Context switching: RX fails even with `schedule()` removed from `scheduler_tick()`
- `yield()`: RX fails even with busy-wait (no yield/schedule calls)

These tests were not wasted — they systematically eliminated hardware, bus, and driver-level causes and narrowed the search to the context switch path itself.

## UART RX Fix Details (April 2026)

Two RP1-specific GPIO pad configurations were required to make RX work:

**1. OD=1 (Output Disable) on GPIO15 pad:**
The firmware/armstub resets GPIO15 to defaults (FUNCSEL=31, IE=0, OD=1, pull-down). When reconfiguring for UART RX, setting OD=0 (as standard PL011 drivers do) causes the output driver to interfere with external input — even though the GPIO STATUS register shows OE=0. Setting OD=1 forces the output driver off at the pad level, allowing the external serial adapter signal through.

**2. FUNCSEL sequencing (5→4):**
Switching GPIO15 directly from FUNCSEL=31 (NULL, reset default) to FUNCSEL=4 (UART) does not reliably enable the PL011 RX input path. An intermediate switch to FUNCSEL=5 (SYS_RIO) followed by FUNCSEL=4 (UART) is required. This appears to reset internal RP1 mux state.

**Pad configuration:** `PAD=0xDA` (IE=1, OD=1, 4mA, PUE=1, SCHMITT=1)
**CTRL configuration:** `CTRL=0x84` (F_M=4, FUNCSEL=4)

## Driver Details

**File:** `kernel/drivers/uart_rp1.c`

Uses the hardware PL011 for both TX and RX:
- TX: PL011 flag register polling (TXFF bit) — works after MMU maps RP1 as device memory
- RX: PL011 flag register polling (RXFE bit) — requires OD=1 pad config and FUNCSEL 5→4 sequencing
- Init: Firmware initializes UART via `uart_2ndstage=1`; driver re-initializes with explicit baud rate and GPIO config

**Baud rate:** 50MHz clock / (16 × 115200) = 27.127 → IBRD=27, FBRD=8
**RX pad:** `0xDA` (IE=1, OD=1, 4mA, PUE=1, SCHMITT=1) — OD=1 is critical

## VMM Platform Mappings

The Pi 5 has a unique memory layout compared to QEMU/Jetson. RAM starts at PA 0x0 and devices are at high addresses (above 4 GB). The VMM uses platform-specific setup:

```
L1[0-2]  → 1GB block descriptors for RAM (0x00000000-0xBFFFFFFF, 3 GB)
L1[3]    → L2 table: 511 WB 2MB blocks + 1 NC block at 0xFFE00000 (device DMA)
L1[64]   → L2 table for PCIe RC/MIP0 (0x1000120000), EMMC2 (0x1000FFF000), reset controller
L1[65]   → L2 table for GIC/GPIO2 (0x107FFF9000, 0x107D517C04), mailbox (0x107C013880)
L1[110]  → L2 table, empty until used, for the external PCIe window (0x1B80000000)
L1[124]  → L2 table for RP1 UART/GPIO (0x1F00030000, 0x1F000D0000), RP1 interrupt registers
```

This differs from QEMU (MMIO at L1[0], RAM at L1[1]) and Jetson (MMIO at L1[0], RAM at L1[2]).

## Build and Deploy

```bash
# Build for Pi 5: build/kernel/slmos.bin, a raw binary loaded at 0x80000
make kernel PLATFORM=RASPI5
```

The image goes onto partition 1 of the card as `kernel_2712.img`. A lab card is
written only through labctl (next section); writing a card in a personal reader
is in [`deploy/pi5-sdcard.md`](deploy/pi5-sdcard.md#kernel-update).

### Automated Deploy via SDWireC

On SDWire-equipped Pi 5 boards, the SLM-OS SD card is updated through labctl
(`sdwire_update`; see `docs/deploy/pi5-sdwire.md`). Which boards have an
SDWire is labctl configuration. Boards without one use the maintenance-OS /
dual-boot workflow in `docs/deploy/pi5-sdcard.md` and
`docs/pi5-dual-boot-setup.md`.

**Notes:**
- A slower SD card (tested: 29 GB) is required — faster UHS-I cards negotiate SDR104 speeds that the SDWireC's analog MUX cannot handle
- The Pi 5 EEPROM is at the original Sep 2024 firmware (no `SD_QUIRKS` needed with a slower card)
- EEPROM firmware versions after Jan 2025 break bare-metal RP1 UART access (investigated but not resolved)
- This section documents the SDWire-first deploy model only; it is not the only supported Pi 5 workflow

## Key Files for Pi 5

| File | Purpose |
|------|---------|
| `kernel/arch/arm64/boot.S` | Entry at EL2, VHE setup |
| `kernel/drivers/uart_rp1.c` | RP1 UART driver |
| `kernel/sched/cpu_boost.c` | Raises the ARM clock while an SLM prompt runs |
| `kernel/drivers/bcm_mailbox.c` | Firmware mailbox: clocks, temperature, throttling |
| `kernel/include/platform.h` | Pi 5 platform defines |
| `kernel/include/spinlock.h` | Spinlocks: barriers only before the MMU is on, LDAXR/STXR after |
| `tools/tfa-patches/` | The TF-A BL31 patches behind the armstub |
| `CMakeLists.txt` | Pi 5 build configuration |

## EL2→EL1 Transition (history, until May 2026)

Pi 5 firmware enters the kernel at EL2. Until #683 SLM-OS dropped to EL1 with
the code below, on the belief that peripheral access required it. NS-EL1 never
received a timer interrupt on this SoC, so the kernel now stays at EL2 with VHE
([ADR 0009](adr/0009-el2-vhe.md)). The code is no longer in `boot.S` in this
form:

```asm
    /* Check current exception level */
    mrs     x10, CurrentEL
    cmp     x10, #8                 /* EL2 = 0b1000 */
    b.ne    .Lpi5_in_el1            /* Already in EL1, skip */

    /* Configure and transition to EL1 */
    mov     x10, #0x33ff
    msr     cptr_el2, x10
    msr     hstr_el2, xzr
    mov     x10, #(3 << 20)
    msr     cpacr_el1, x10
    mov     x10, #(1 << 31)         /* RW bit = 1 for AArch64 */
    msr     hcr_el2, x10
    mov     x10, #0x0800
    movk    x10, #0x30d0, lsl #16
    msr     sctlr_el1, x10
    mov     x10, #0x3c4             /* EL1h, DAIF masked */
    msr     spsr_el2, x10
    adr     x10, .Lpi5_in_el1
    msr     elr_el2, x10
    eret

.Lpi5_in_el1:
    /* Now in EL1 - peripheral access works */
```

## ACT LED Control

ACT LED on GPIO2 bit 9, directly accessible (no RP1/PCIe needed):

| Register | Address | Purpose |
|----------|---------|---------|
| GPIO2_DATA0 | 0x107D517C04 | Set/clear bit 9 for LED |
| GPIO2_IODIR0 | 0x107D517C08 | Clear bit 9 for output |

## Recovery Procedure

If a Pi 5 does not boot, put a kernel that is known to work back on its card:

- **Lab board with an SDWire:** `sdwire_update` through labctl, with the board
  off; the previous kernel is `<kernel>.prev` if the last deploy kept one
  ([`deploy/pi5-sdwire.md`](deploy/pi5-sdwire.md)). A lab card is never mounted
  by hand.
- **Personal bench:** the host-side
  [kernel update](deploy/pi5-sdcard.md#kernel-update), or the
  [revert to Raspberry Pi OS](deploy/pi5-sdcard.md#reverting-to-raspberry-pi-os).

## Historical Notes

### Investigation Timeline
- **December 2025:** Initial boot attempts, EL2→EL1 discovery
- **January 2026 (early):** PE header issue resolved, LED working
- **January 2026 (mid):** UART working with firmware PCIe init
- **March 2026:** SDWireC integration, VMM platform-specific mappings, UART flag register fix

### EEPROM Firmware Investigation (March 2026)

Updating the Pi 5 EEPROM firmware from Sep 2024 to any version after Jan 2025 breaks bare-metal RP1 UART access. Symptoms: bootloader output appears on serial, but SLM-OS kernel produces no output after handoff. The LED blinks confirm the kernel is running.

Tested firmware versions: v2025.05.08, v2025.07.17, v2025.11.05 — all exhibit the same behavior. Adding `enable_rp1_uart=1` and/or `enable_uart=1` to config.txt restores bootloader output but does not fix kernel UART.

Root cause is unknown — writes to the RP1 UART data register at `0x1F00030000` silently fail from both EL2 and EL1. The Sep 2024 firmware works correctly. This investigation is documented here for future reference.

### Avoided Complexity
Initially planned to port Circle's PCIe/RP1 initialization (~1500 lines of C). Discovery of `pciex4_reset=0` and `uart_2ndstage=1` config.txt options eliminated this need.

## References

- [Circle bare-metal framework](https://github.com/rsta2/circle)
- [Raspberry Pi config.txt documentation](https://www.raspberrypi.com/documentation/computers/config_txt.html)
- `docs/archive/investigations/pi5-uart-irq-investigation.md` - PCIe BAR1/MSI-X investigation for interrupt-driven UART (history)

---

*Last updated: 17 December 2026 (D2 batch 11c: current state corrected against the code: EL2/VHE, hardware preemption, coherent caches, armstub, file paths; dated sections labelled as history)*
