# Jetson Peripheral Reachability: the CBB Firewall and the Power Rule

What SLM-OS can reach on the Jetson Orin Nano from NS EL2, what is blocked,
and the two different reasons an access can stop the board: the Tegra234 CBB
firewall denies the address, or the block behind it is not powered. Audience:
developers adding a Jetson driver, or porting SLM-OS to another Tegra Orin
board.

This page replaced a 534-line April 2026 report on 2026-12-08 (docs refresh
D2 batch 8). That report was written while SLM-OS reached Jetson through a
kexec from Linux; it is archived, with its experiments and its later
corrections, in
[`archive/investigations/jetson-cbb-report-2026-04.md`](archive/investigations/jetson-cbb-report-2026-04.md).

---

## What the CBB is

The Control Backbone (CBB) is the Tegra234 on-chip interconnect. In front of
each MMIO destination it has a firewall that checks every access against
`(source master, security state, target range)` rules. MB2 programs the rules
from the MB2 BCT (`tegra234-mb2-bct-scr-*.dts` in the L4T bootloader tree)
during boot; NVIDIA has not published how the register IDs in those files map
to peripherals. A denied access is reported through the RAS fabric to BL31,
for example:

```
ERROR:   RAS Uncorrectable Error in IOB, base=0xe010000:
ERROR:   SERR = Illegal address (software fault): 0xd
ERROR:      IERR = CBB Interface Error: 0x6
ERROR:      ADDR = 0x8000000003100000        (PA 0x03100000, UARTA)
ERROR:   Powering off core
```

The `ADDR` field shows PA bit 31 as bit 63, so `0x8000000003100000` is PA
`0x03100000`. BL31 powers off the core that made the access.

The rules are per peripheral and per security state. NS EL2 gets the
profile NVIDIA's own Linux uses, because stock L4T Linux runs at EL2 with VHE
too. SLM-OS runs there (HCR_EL2.E2H=1, TGE=1): UEFI hands the EFI stub
control at NS EL2 with E2H clear, and `boot.S` turns VHE on
([ADR 0009](adr/0009-el2-vhe.md),
[ADR 0018](adr/0018-jetson-uefi-direct-only.md)).

---

## Reachable and blocked from NS EL2

Reachable, and used by SLM-OS on every boot:

| Peripheral | Address | Notes |
|---|---|---|
| UARTC | `0x0C280000` | console output ([`jetson-boot.md`](jetson-boot.md#serial-console)) |
| TOP0 HSP shared mailbox 0 | `0x03C10000` | console input (the TCU path, filled by the SPE firmware) |
| GICv3 distributor / redistributors | `0x0F400000` / `0x0F440000`+ | |
| Generic timer | system registers | hardware ticks need the patched BL31 (below) |
| Watchdog | `0x02190000` | disabled early in boot |
| BPMP (TOP0 HSP doorbells, IVC in SYSRAM) | `0x03C00000`, `0x40070000` | every cold bring-up depends on it ([`jetson-bringup.md`](jetson-bringup.md#bpmp)) |
| XUSB pad controller, xHCI | `0x03520000`, `0x03610000` | once XUSB is powered (#1084) |
| PCIe C8 (APPL, DBI, config, the NIC's BARs) | `0x140A0000`, `0x2A000000`, `0x35_2800_0000` | once C8 is powered (#25) |
| cam_i2c (I2C3), GPIO, pinmux | `0x03180000`, `0x02210000`, `0x0C2F1000`, `0x02430000`, `0x0C300000` | camera, PCIe supply GPIO |
| RCE HSP and PM | `0x0B950000`, `0x0B9F0000` | camera ([`jetson-camera.md`](jetson-camera.md)) |
| GPU BAR0 | `0x17000000` | once GA10B is powered (#1088), including the USERMODE doorbell |
| Fan PWM3, tachometer | `0x032A0000`, `0x039C0000` | once clocked (#1105) |
| FUSE block (USB calibration words) | `0x03810000` | read on every boot by the XUSB cold bring-up once the fuse clock is on (#1084) |
| DRAM | 3 regions | the OP-TEE carveout is skipped (below) |

Blocked:

| Peripheral | Address | Evidence | Effect |
|---|---|---|---|
| UARTA | `0x03100000` | CBB RAS error above, also at NS EL2 (`kernel/include/platform.h`) | the 40-pin header UART is unusable; SLM-OS uses UARTC |
| OP-TEE carveout | `0xBE000000`-`0xC2000000` | secure memory | 64 MB of DRAM skipped by the PMM |
| NVCSI direct MMIO | `0x15A00000` | all-ones reads from SLM-OS and from Linux (April 2026) | not a CBB denial: NVCSI is RTCPU-exclusive; the camera goes through RCE |
| Security windows of the GPIO controllers | `0x02200000`, `0x0C2F0000` | all-ones reads | SLM-OS uses the data windows |

Listed as blocked in April 2026 and not retested since: the INA3221 power
monitors and QSPI. Energy readings are therefore taken under SD Linux only.
The April list also had "the fuse controller"; the FUSE block's read window is
in fact read on every boot (row above), and nothing in SLM-OS writes fuses.

Two April conclusions were wrong and are corrected above: BPMP is reachable
(the all-ones reads after kexec were clock gating by the Linux teardown), and
the GPU's PFIFO, CHRAM and USERMODE apertures are reachable (an earlier probe
read the wrong offset and took the GPU's `0xbadf....` "no register here"
responses for aborts; the doorbell is BAR0 + `0xBB0090`, #258).

---

## The power rule: unpowered blocks stop the board too

After a UEFI-direct boot most of what SLM-OS uses is reachable through the
CBB but **unpowered or unclocked**. UEFI 36.4.7 used XUSB and PCIe C8 and
powers them down in ExitBootServices; the GPU, the camera I2C controller, the
fan PWM and the camera blocks are left off (UEFI never needed them). One
measured exception: the GPU's PMC identification registers answer before
SLM-OS powers the GPU. `main.c` reads NV_PMC_BOOT_0 and `gpu_init()` reads
NV_PMC_BOOT_42 and NV_PMC_ENABLE ahead of the cold run, and on UEFI-direct
boots they return `0xb7b000a1`, `0x17ba1000` and `0x40000000` (`docs/evidence/nic-25/final/slmos/final_image_45909305/raw/boot_console_slmos.txt`).
Nothing else in the GPU is touched before `ga10b_cold_run()` step 1. The
distinction does not change what a driver must do, but a different UEFI
build may leave a different set on, so a port rechecks it. An
MMIO access to an unpowered or unclocked block is answered with an external
abort that BL31 reports as "Unhandled Exception in EL3" (or as a RAS error in
IOB), which stops the board just like a CBB denial. Registers that do not
exist inside a powered block can do the same (`peek 0x03520000 256` stopped
at padctl offset `0x38`), and so can the unbacked words of the cpufreq NDIV
array (CLAUDE.md, "CPU Cluster Frequency Sync").

BPMP state queries cannot replace a driver's own power state: `MRQ_PG` and
`MRQ_CLK` queries read "off" for an XUSB that Linux had left running, and VI
and NVCSI read off after RCE has captured frames. So every driver powers its block
through BPMP in a cold bring-up, records the result in a software flag, and
checks the flag before its first register access. The guards, refusal codes
and the `make check-*` that enforces each ordering are tabulated per block in
[`jetson-bringup.md`](jetson-bringup.md#cold-bring-up-at-a-glance).

The practical difference when debugging: a CBB denial names the address in
the RAS `ADDR` line and happens on every boot whatever the power state; an
unpowered block names nothing useful, and goes away once the block's cold
bring-up runs first.

---

## Ways past the firewall (none taken)

The firewall itself can only be changed by firmware above SLM-OS. None of
these is being pursued; they are recorded so the options are not
rediscovered:

- **A. Edit the MB2 BCT** (`tegra234-mb2-bct-scr-*-override.dts`) to grant NS
  EL2 the missing peripherals, then reflash MB2/BCT. Would unlock UARTA and
  INA3221. Needs the undocumented register-ID decode; an unfused dev kit
  probably accepts a locally built BCT.
- **B. Secure boot chain integration** (#31, open): sign SLM-OS into the
  boot chain. An identity mechanism, not an authorization one: on its own it
  grants nothing the BCT does not.
- **C. Run SLM-OS as a guest** under Linux KVM with devices passed through.
  No longer bare metal.
- **D. A SiP SMC service in a modified BL31** that performs specific blocked
  accesses at EL3. SLM-OS already runs a patched tegra234 BL31 for hardware
  timer interrupts (`tools/tfa-patches/0004-*`, CLAUDE.md "Preemptive
  multitasking"), so the build and flash path exists; how to build, flash and
  verify it is open in #976. Flashing BL31 is not part of any routine
  procedure.

ADR 0009 and older notes cite these as "§6" of the April report; that
section is §6 of the archived copy.

#24 (USB serial console through XUSB device mode, open) is not blocked by
the CBB: XUSB is reachable and powered through BPMP.

---

*Created: 17 April 2026 (as the CBB report). Rewritten: 8 December 2026,
docs refresh D2 batch 8: current reachability, the power rule, April body
archived.*
