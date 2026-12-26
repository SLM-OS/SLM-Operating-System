# Jetson Orin Nano PCIe C8 and the Onboard RJ45: Cold Bring-up (#25)

How SLM-OS brings up the Tegra234 PCIe root complex C8 from cold after a
UEFI-direct boot, to drive the RTL8168 behind the RJ45 of the Super
Developer Kit: the sequence, its guards and error codes, the evidence, and
the cause of the April 2026 stall. Audience: developers changing the C8 or
NIC driver, or porting it to another Tegra234 board. The NIC driver and the
network stack above it are in [`networking.md`](networking.md) ("Onboard
RJ45"); the other blocks' cold bring-ups are tabulated in
[`jetson-bringup.md`](jetson-bringup.md#cold-bring-up-at-a-glance).

**Status (December 2026): resolved on jetson-nano-2; on jetson-nano-1 some boots failed until 2026-12-18, cause not known (below); UEFI-direct is the only Jetson boot (ADR 0018, #1252).** SLM-OS
brings C8 up from cold after a UEFI-direct boot, reaches L0 (LTSSM
0x11, Gen1 x1), enumerates the RTL8168 (10EC:8168), places its BARs
where Linux does and gets MSI-X interrupts delivered: 10 of 10 cold
boots in the C1 run, 10 of 10 cold and 10 of 10 warm boots in the C4
run on jetson-nano-2 (C1 and C4 are the #25 work items "PCIe C8 cold
bring-up" and "robustness and boot paths"; records in
`docs/evidence/nic-25/PROGRESS.md` and `docs/evidence/nic-25/slmos/c1/`,
`.../c4/`). **On jetson-nano-1 the bring-up has failed on some boots (#1340, open):** the
cold run reached L0 and enumerated the NIC, then stopped at the MSI self-test
with -35 (`TEGRA_PCIE_ERR_IRQ`), and the RJ45 driver was not registered. The
first 4 recorded boots after a warm reset from SD Linux did this: 3 of 3 in the
issue and one more on 2026-12-08. The first cold power-on boots (2026-12-17, #1539,
`--session --no-reboot`, build `9f8d184f`, evidence
`docs/evidence/1539-no-reboot/`) differed: boot 1 passed the self-test
(`MSI-X vector 0 -> iMSI-RX -> SPI: 500/500 delivered`) and the RTL8168
driver came up (`rtl8168: up`), the first passing nano-1 boot on record;
boots 2 and 3 stopped at the self-test with -35, `no interrupt delivered`
(not one of the 500, unlike the 498 of 2026-12-08). A second cold series
the same night (build `69a8255a`) passed the self-test on 3 of 3 (500/500,
`rtl8168: up`, `eth0` registered; the RJ45 link was down, no carrier). With a
cable in the port, 3 of 3 cold boots passed on 2026-12-18, each with link at
1000 Mb/s, DHCP and ping (#1340). By then 7 of 9 cold boots had passed and 0 of 4
warm ones. No later capture in `docs/evidence/` shows the failure, and a warm reset on
2026-12-23 passed (`docs/evidence/gpu-speed-1488/warm-reset/nano-1/`). On 2026-12-08 the first interrupt was delivered
and 498 of the 500 burst interrupts counted, while the self-test requires all
500 (`pcie_tegra234_c8_cold.c`, `irq_burst_ok == irq_burst_n`; evidence
`docs/evidence/camera-d2-batch8/nano1-2026-12-08.txt`). Cause not
established. The RTL8168 driver and the network stack on top
of it are described in [`networking.md`](networking.md) (section
"Onboard RJ45"). C8 is brought up on every Jetson boot. The -21
refusal (`PCIE_C8_REFUSED_NOT_UEFI`, not a UEFI boot) is reachable only
on QEMU DIRECT; Jetson halts at boot on any non-UEFI entry. (While the
kexec boot existed, -21 refused the RJ45 there, because Linux had torn
C8 down.)

**What the cause was.** The April 2026 attempts (kexec path) stalled at
LTSSM 0x03 (POLLING.COMPLIANCE) with `APPL_DEBUG` 0x18. With
`VDD_3V3_PCIE` (the endpoint's 3.3 V supply, switched by AON GPIO
PAA.05) turned off, the UEFI-direct cold bring-up stops at exactly that
state, `APPL_DEBUG` `0x00000018`, `APPL_LINK_STATUS` 0x2; driving
PAA.05 high gives L0 within 100 ms. A powered-down endpoint does not
train. In the April "VDD cycle" experiment, unbinding the Linux PCIe
driver turned the regulator off and nothing turned it back on; the
other April runs did not record the PAA.05 state, so the match of the
stall signature is the evidence that ties them to the same cause. The
other leads were not causal on the UEFI-direct path: the REFCLK
override that edk2 sets at ExitBootServices is cleared by the APB reset
release (lead 1), and UEFI leaves PAA.05 driven high (lead 2), so the
cold run drives it only to be safe on any path where it may be off.
Separately, the old endpoint probe used Type 1 configuration requests
for bus 1, which the endpoint answers with Unsupported Request; bus 1
needs Type 0. Details: "Resolution" below.

The earlier diagnoses recorded in "History" (CBB firewall, then BPMP
clock gating during kexec, then an endpoint firmware wedge) were each
superseded; they are kept because the experiments behind them are still
valid observations.

---

## Hardware

The Super Developer Kit carrier board wires the RJ45 to a **PCIe
RTL8168** (Realtek 0x10EC:0x8168 rev 0x15), not to an integrated
Tegra MAC. All five integrated Ethernet controllers
(`nveqos@2310000` + 4× `mgbe@6800000..6b00000`) are marked
`status = "disabled"` in the carrier-board device tree. The NIC sits
behind Tegra PCIe root complex C8 (`pcie@140a0000`), with the
bridge at bus 0 dev 0 and the endpoint at bus 1 dev 0. The endpoint is
Gen1-only (LnkCap2 2.5 GT/s), so the link always trains at Gen1 x1.

Supplies (live DT under L4T 36.4.7): `vddio-pex-ctl-supply` =
`VDD_1V8_AO` (fixed, always on); `vpcie3v3-supply` = `VDD_3V3_PCIE`, a
fixed regulator enabled by AON GPIO PAA.05, active high. There is no
`vpcie12v-supply` on this board.

This supersedes an earlier revision of
`docs/archive/plans/networking-expansion-plan.md`, which targeted an EQOS+RTL8211F
MDI path. That target is accurate for some Jetson Orin Nano Dev Kit
variants but not for the Super Dev Kit in the lab.

## Tegra PCIe register layout

From DT (`/proc/device-tree/bus@0/pcie@140a0000/reg`) and verified by
reading from Linux via `/dev/mem`:

| Region | CPU physical | Size | Purpose |
|---|---|---|---|
| APPL | `0x140a0000` | 128 KB | Controller wrapper registers (LTSSM_EN, link debug) |
| CFG  | `0x2a000000` | 256 KB | iATU-retargeted config window (bus 1+ goes here) |
| ATU  | `0x2a040000` | 256 KB | iATU + eDMA registers |
| DBI  | `0x2a080000` | 256 KB | DesignWare native regs (bus 0 dev 0 fn 0 config) |
| MEM  | `0x3528000000` | 128 MB | Non-prefetchable MEM BAR window (RTL8168 BAR2/BAR4 land here) |
| P2U  | `0x03f40000`, `0x03f50000` | | PHY-to-UPHY lanes 0 and 1 |

Every one of these windows is in a block that is unpowered and
unclocked unless something in the current boot powered it. A load or
store to it while C8 is down is answered with an external abort that
BL31 turns into "Unhandled Exception in EL3", which stops the board.
SLM-OS reaches C8 MMIO only through the guard and the access bracket
described below.

---

## Resolution: cold bring-up after UEFI-direct boot (November 2026)

Work done by the #25 builder loop on jetson-nano-2 (UEFI 36.4.7,
patched BL31), branch `nic-25/rtl8168-uefi`. Code:
`kernel/drivers/pcie/pcie_tegra234_c8_cold.c` (the sequence, driven
through an ops table so the QEMU suite runs it against a mock),
`kernel/drivers/pcie/pcie_tegra194.c` (the real ops; the name follows
Linux's `pcie-tegra194.c`, the DesignWare Tegra driver that also serves
Tegra234),
`kernel/drivers/pcie/pcie_c8_guard.{h,c}` (refusals), the boot hook
`tegra_pcie_c8_boot_hook()` in `kernel/src/main.c` right after
`bpmp_init`, and the shell commands `c8`, `pcietrain` and `rtldiag`.
Evidence: `docs/evidence/nic-25/slmos/c1/` (bring-up, registers,
interrupts) and `docs/evidence/nic-25/slmos/c4/` (boot reliability,
and the -21 refusal measured on the kexec boot that ADR 0018 removed).

### Why a cold bring-up is needed

UEFI drives the NIC itself (the PXE and HTTP boot entries on
jetson-nano-2 use it), and edk2's `OnExitBootServices` handler in
`PcieControllerDxe` then tears C8 down: link to L2, REFCLK cut through
`APPL_PINMUX` (CLK_OUTPUT_IN_OVERRIDE_EN set, bit 5 clear), core and APB
resets asserted, core clock gated, controller disabled through BPMP,
power domain off. SLM-OS therefore starts from a powered-off block, as
it does for XUSB and GA10B.

### Sequence

Linux's order: `tegra_pcie_config_controller`, `tegra_pcie_dw_host_init`,
`dw_pcie_setup_rc` and `tegra_pcie_dw_start_link`. The order of the
steps matters as much as the steps themselves:

1. BPMP: power domain PCIEX4CA (id 13) on, then MRQ_UPHY "controller state" on for PCIe controller 8 (C8).
2. Turn vpcie3v3 on. Take the supply phandle from the firmware DTB
   (`vpcie3v3-supply` → `regulator-vdd-3v3-pcie` → `gpio = <&gpio_aon 5 0>`
   with `enable-active-high`, which is AON PAA.05) and drive the pin
   high. Then wait 100 ms (T_PVPERL).
3. Turn the core clock on and release the APB reset. APPL is
   reachable from this point.
4. Set HW_HOT_RST, run P2U power-on and calibration on both lanes, set
   CFG_BASE, DM_TYPE=RP, SLCG, SYS_PRE_DET_STATE, ARCACHE and the
   PINMUX REFCLK/CLKREQ bits (CLK_OUTPUT_IN_OVERRIDE_EN cleared, as
   Linux leaves it), and set IATU_DMA_BASE.
5. Release the core reset. DBI and the iATU are reachable from this
   point.
6. DBI host setup: the AMBA RRS response, EQ presets, ASPM timing,
   speed (`max-link-speed` 3, i.e. Gen3 allowed) and width (`num-lanes` 2)
   as the DT node allows (the RTL8168 then trains at Gen1 x1), N_FTS, iMSI-RX,
   the type 1 header, and iATU OB1 (prefetchable), OB2 (MEM) and OB3
   (I/O). Then set the core clock rate (BPMP grants 250 MHz) and enable
   the APPL interrupts.
7. Pulse PERST# with LTSSM_EN set, wait 100 ms, then poll LnkSta.DLLLA.
8. Enumerate bus 1 through iATU OB0 with **Type 0** config, size and
   assign the BARs, open the bridge windows, set common clock with a
   retrain, and enable LTR. The old `pcie_tegra_probe_endpoint` used
   Type 1 (CFG1) for bus 1, which the endpoint answers with UR.
9. Self-test: set MSI-X entry 0 to the iMSI-RX address, enable MSI-X,
   then raise the RTL8168 timer interrupt (TimeInt0/TCTR, IntrStatus
   PCSTimeout). The DWC iMSI-RX vector 0 fires on GIC SPI 357 and the
   handler counts it. TxPoll.FSWInt does not latch SWInt on this chip
   while the MAC is idle, so the first self-test, which used FSWInt,
   saw nothing.

The iMSI-RX target is a dedicated, page-aligned 4 KiB object inside the
kernel image (`g_c8_msi_page`), below the PMM heap start and outside
the non-cacheable DMA pool, so no allocation can ever share the page the
controller snoops for MSI writes
(`docs/evidence/nic-25/slmos/c1/raw/msi_target.txt`; QEMU test
`test_c8_msi_page_reserved_from_pmm`).

`make check-pcie-c8-cold-order` checks the order on the source:
vpcie3v3 and the REFCLK un-override before PERST# release, BPMP power
and the power predicate before the first C8 MMIO access, and the boot
hook once after `bpmp_init`, deciding UEFI-direct only.

### Hypotheses, tests, results (one variable at a time)

| # | Hypothesis | Test | Result |
|---|------------|------|--------|
| 1 | edk2 leaves APPL_PINMUX CLK_OUTPUT_IN_OVERRIDE_EN set, cutting REFCLK | Read APPL_PINMUX right after the APB reset release, before writing it | **Not the cause on this path.** It reads `0x00003800`: the APB reset returns APPL to its reset value, and bits 4/5 are clear. The cold run still clears both bits, as Linux leaves them (`0x1805`). |
| 2 | VDD_3V3_PCIE (PAA.05) is off after UEFI and SLM-OS never turns it on | As found, before any write: GPIO ENABLE_CONFIG=0x3, OUTPUT_CONTROL=0x0, OUTPUT_VALUE=0x1 | UEFI leaves the supply **on** (`was_on=1` on every boot). Driving it is still needed on any path where it may be off (next row). |
| 3 | The April stall was the endpoint running without its supply | `c8 off supply` (PAA.05 low), then `c8 up novreg noirq` | **Confirmed.** LTSSM 0x03, APPL_DEBUG `0x00000018`, LINK_STATUS `0x2`: the same values as April. With the next run, `c8 up noirq`, SLM-OS drives PAA.05 high and the link comes up at L0 in 100 ms. In April, unbinding `140a0000.pcie` turned the regulator off and nothing turned it back on. That experiment showed that a powered-down endpoint does not train. It did not show a firmware wedge. |
| 4 | MSI delivery | First self-test (FSWInt) failed. Readback: the MSI-X table and control were correct, IntrStatus stayed 0, then a manual TimeInt0 run latched PCSTimeout | The RTL8168 did not raise SWInt; the route itself works. Switched to the timer interrupt: delivered on every boot. |
| 5 | Bus 1 configuration requests | Endpoint VID/DID read through iATU OB0 as Type 1 (old probe) vs Type 0 | Type 1 is answered with UR; Type 0 reads 10EC:8168. Bus 1 is the directly attached bus, so it takes Type 0. |

### Guard and access bracket

Every C8 register access goes through two layers:

- **Power guard** (`pcie_c8_guard.h`, host check `make check-c8-guard`):
  callers ask `pcie_c8_mmio_check()` / `pcie_c8_mmio_guard()` before any
  MMIO. Refusals touch no register and return a distinct code; failures
  mean an attempt was made and did not complete:

  | Code | Name | Meaning |
  |---|---|---|
  | -20 | `PCIE_C8_REFUSED_NOT_POWERED` | UEFI-direct boot, C8 not powered |
  | -21 | `PCIE_C8_REFUSED_NOT_UEFI` | not a UEFI boot: QEMU DIRECT only (Jetson refuses any non-UEFI entry at boot) |
  | -22 | `PCIE_C8_REFUSED_NO_BPMP` | BPMP unavailable, C8 cannot be powered |
  | -23 | `PCIE_C8_FAILED_BRINGUP` | host init (clocks, resets, APPL) failed |
  | -24 | `PCIE_C8_FAILED_LINK` | LTSSM never reached L0 |

  -23 and -24 are returned only by the `pcietrain` shell command; the boot-time
  cold run reports the `TEGRA_PCIE_ERR_*` codes in [Error codes](#error-codes).

- **Endpoint-ready gate and access bracket** (`pcie_tegra194.h`):
  `tegra_pcie_c8_is_powered()` and `tegra_pcie_c8_link_is_up()` are
  software flags (no MMIO). The NIC driver wraps every BAR access
  sequence in `tegra_pcie_c8_access_begin()` / `_access_end()`; begin
  succeeds only while the endpoint is enumerated and its interrupt
  route is up, and a power-down drains the open brackets before it
  cuts power. Commands that need the endpoint refuse with -39
  (`TEGRA_PCIE_ERR_NO_LINK`) while it is not usable.

On a boot that is not UEFI (QEMU DIRECT) the boot hook, `c8 up`,
`pcietrain`, `rtldiag` and `rtl` all refuse with -21 before any
register access; `test_c8_guard.c` covers it. Measured on hardware
before ADR 0018, on kexec boots: 3 of 3 refused cleanly (C4,
`docs/evidence/nic-25/slmos/c4/raw/kexec_refusal.txt`).

### Error codes

The power guard's codes are in the table above. The cold run itself
(`pcie_tegra194.h`) returns:

| Code | Name | Kind | Meaning |
|---|---|---|---|
| -20 | `TEGRA_PCIE_ERR_NOT_POWERED` | refused | C8 not powered in this boot; no MMIO (same value as `PCIE_C8_REFUSED_NOT_POWERED`) |
| -30 | `TEGRA_PCIE_ERR_ALREADY` | refused | already powered; power off first (a cold run only touches a block it just powered) |
| -31 | `TEGRA_PCIE_ERR_BPMP` | failed | BPMP unavailable, or a BPMP power, UPHY, clock or reset step failed |
| -32 | `TEGRA_PCIE_ERR_LINK` | failed | no L0 within the timeout |
| -33 | `TEGRA_PCIE_ERR_NO_DEVICE` | failed | link up, bus 1 dev 0 reads all ones |
| -34 | `TEGRA_PCIE_ERR_BAR` | failed | BARs do not fit the windows |
| -35 | `TEGRA_PCIE_ERR_IRQ` | failed | the interrupt stage failed: the IRQ handler could not be attached, the endpoint has no usable MSI-X capability (no capability, bad table BIR/BAR, no 4 KB register BAR, not a Realtek endpoint), or the self-test fell short (no first interrupt, or fewer than 500 of the 500-interrupt burst; `c8 status` prints `first=` and `burst=`) |
| -36 | `TEGRA_PCIE_ERR_BUSY` | refused | another bring-up or power-down is running |
| -37 | `TEGRA_PCIE_ERR_ARG` | refused | bad argument |
| -38 | `TEGRA_PCIE_ERR_SUPPLY` | failed | the `vpcie3v3` regulator or its GPIO could not be found or driven |
| -39 | `TEGRA_PCIE_ERR_NO_LINK` | refused | link not up: the endpoint's config space and BARs are unreachable; no MMIO |

A boot-time failure is printed as `pcie-c8: cold bring-up stopped at <step>:
<reason> (rc=<n>, bpmp=<n>)`, and `c8 status` shows the last run's code and
step, the BPMP power and clock state, the supply GPIO, LTSSM, the BARs, the
MSI self-test counts and a boot timeline.

### Measured

**C1, 10 cold boots (labctl power_cycle, UEFI-direct):** L0 on 10 of 10
boots, Gen1 x1. RC 10de:229c, EP 10ec:8168. BAR4 `0x35_2800_0000`
(16 KiB), BAR2 `0x35_2800_4000` (4 KiB), I/O decode off on RC and EP
(the EP I/O BAR stays unassigned; Linux puts it at 0x2a10_1000, outside
its own forwarded I/O window). 500/500 MSI-X self-test interrupts on
every boot, per-boot median latency 16.5-17.4 us, p99 at most 19.9 us
(upper bound: handler entry minus the last CPU read of IntrStatus that
still showed the bit clear). L0 at 37.29-37.59 s on the counter from
SoC reset and 38.93 / 39.16 / 39.25 s (min / median / max) on the host
clock from power_cycle; the Linux-derived figure is a median of
51.65 s (`docs/evidence/nic-25/slmos/c1/bundle.json`,
`raw/boot_timeline_c1.txt`).

**C4, boot reliability:** 10 of 10 cold boots linked, power-on to first
ping on the RJ45 47.25 s median (46.70-48.86; Linux 61.05 s median);
10 of 10 warm reboots, 41.51 s median
(`docs/evidence/nic-25/slmos/c4/bundle.json`).

The register dumps match Linux's field for field wherever SLM-OS sets
the field. The remaining differences are OS-assigned or live: the
interrupt line (Linux writes its virq 189, SLM-OS leaves 255), the MSI
target address, PORT_DEBUG0 (a live counter), APPL interrupt status
bits (cleared by SLM-OS's handler after link-up), and offset 0xB30, an
LTR latency in message format that reflects the LTR message the NIC
driver triggers; writing the RC copy would fake a message that was
never sent.

### Boot time: the stub relocation fast path

The first cold-boot run reached L0 at a 60.8 s median from power_cycle.
The boot timeline (generic counter at `efi_entry`, `efi_exit`,
`kernel_entry`, `c8_start`, `c8_powered`, `perst_deassert`, `l0`)
showed 21.6 s between ExitBootServices and `kernel_main`: boot.S copied
the ~9 MB image to the link address and zeroed the ~36 MB BSS with the
MMU off, where every store is Device-nGnRnE. `efi_stub_entry` now does
both with UEFI's caches on when `efi_prereloc_allowed()` permits it
(every memory-map descriptor under the destination is
EfiConventionalMemory and the stack ± 64 KB is outside it), checked
before ExitBootServices and again on the map ExitBootServices accepted
(`efi_prereloc_final()`, which downgrades the decision if the final map
no longer allows it). Otherwise boot.S copies and clears with the caches
off as before. The window now takes 16 ms. All 20 C4 boots took the
stub path (`docs/evidence/nic-25/slmos/c4/boot_checks.txt`); the
fallback is exercised by the third `make test-qemu-uefi` boot. Details:
[`deploy/jetson-uefi-direct.md`](deploy/jetson-uefi-direct.md).

### Root port and endpoint configuration

- AER Root Error Command = 0x7. A handler on the C8 "intr" SPI 356 W1Cs
  every APPL status source and the RC bandwidth bits, counts AER root
  errors and logs on the 1st, 2nd, 4th, ... error, with a storm guard of
  1000 interrupts per second. 0 root errors were seen on 10 boots.
- RC L1SS capability is 0x00A03C13: ASPM L1.1 and L1.2 are not
  advertised, because the board has no CLKREQ#. L1SS timing is RC
  0x1B4=0x9600 / 0x1B8=0x79 and EP 0x180=0x60090010 / 0x184=0x79; the
  enables stay 0, so ASPM stays off.
- EP MRRS is 4096 (DevCtl 0x5010), as r8168 sets it; the EP AER UR mask
  reads 0x00500000.
- MSI groups 1-7 are enabled and masked.

### Notes

- After the board ran Linux, a BootNext reboot is a warm reset and the
  counter keeps running, so L0 times there are not comparable to a cold
  boot.
- The first MSI self-test interrupt arrives before `preempt_init`, so the
  IRQ path prints `[preempt] IRQ taken pre-preempt_init ... bail` once
  per boot. The handler still runs.
- labctl: on boot 8 of the C1 run, one `power_cycle` returned "Error
  executing tool" and left the board off; `power_on` recovered it.

---

## History

The April 2026 kexec-path investigation (CBB firewall, then BPMP clock
gating during kexec, then an endpoint firmware wedge, each superseded) is
archived in
[`archive/investigations/jetson-pcie-kexec-2026-04.md`](archive/investigations/jetson-pcie-kexec-2026-04.md).
Its experiments are still valid observations; the conclusions are not.

---

*Created: April 2026. Last updated: 25 December 2026: jetson-nano-1's cold boots with a cable; 8 December 2026: the April kexec history moved to the
archive, the C8 error codes and jetson-nano-1's MSI-stage stop (#1340) added (docs refresh
D2 batch 8).*
