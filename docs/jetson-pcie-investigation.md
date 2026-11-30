# Jetson Orin Nano PCIe Investigation (#25)

Bare-metal access to the Tegra T234 PCIe root complex C8 from SLM-OS
at EL2, needed to drive the RTL8168 NIC on the Super Developer Kit.

**Status (30 November 2026):** The link trains after a UEFI-direct
boot. SLM-OS brings C8 up from cold and reaches L0 (LTSSM 0x11, Gen1
x1). It enumerates the RTL8168 (10EC:8168), puts its BARs where Linux
does, and gets an MSI-X interrupt delivered. This held on 10 of 10
cold boots on jetson-nano-2. The VDD_3V3_PCIE experiment shows why
the April attempts stalled: with the supply off, the link stops at
LTSSM 0x03, with the same APPL_DEBUG value 0x18 those attempts
recorded. See "Cold bring-up after UEFI-direct boot (30 November
2026)" at the end of this file. The paragraphs below describe the
kexec path in April.

**Status (25 April 2026):** Still blocked for the internal-RJ45 /
PCIe route. Root cause remains **clock gating during kexec**, not CBB
firewall as initially assumed. Linux's `pex2_c8_core` clock (via BPMP)
reads `0xFFFFFFFF` from APPL when disabled, matching exactly what
SLM-OS sees post-kexec. User-space mitigations (refcount bumps,
runtime-PM override, `mrq_rate_locked`) don't survive the kexec
transition — something at the BPMP or TF-A firmware level re-gates the
clock regardless of Linux's refcount.

Jetson USB CDC-ECM no longer belongs in the blocked set: that path later
landed separately via retained XHCI/root-hub handoff (#266). This
document now applies only to the internal Ethernet / PCIe RTL8168 path
tracked in #25. BCT firewall override no longer looks like the fix —
this is a kexec-shutdown-path issue, not a security-policy issue.

**Update (20 April 2026, evening):** Step 2 landed on branch
`jetson-bpmp-ipc`. SLM-OS can now reach BPMP over HSP + IVC + MRQ
directly, resolving #190 (BPMP MRQ rejection was a set of driver
bugs, not firmware policy). `bpmp pcie` from the SLM-OS shell
walks `CLK_ENABLE(PEX2_C8_CORE)` + `RESET_DEASSERT(PEX2_CORE_8)` +
`RESET_DEASSERT(PEX2_CORE_8_APB)`, all returning rc=0. APPL comes
alive: `APPL_CTRL` reads `0x00449000` instead of `0xffffffff` —
the controller wrapper is powered and held in a pre-link-training
state (LTSSM_EN bit 7 = 0). DBI still returns all-ones because the
link hasn't trained yet. That's Step 3 scope: toggle LTSSM_EN plus
whatever UPHY bring-up is required to complete link training.

**Update (20 April 2026):** Gen1 link-speed fallback (Step 1 of the
#25 revived plan) is **ruled out**. The RTL8168 endpoint is a
Gen1-only device, so the link already trains at Gen1 natively —
there is no higher speed to fall back from. An empirical
confirmation via `setpci CAP_EXP+30.w=0001` on the RC still left
APPL reading `0xffffffff` post-kexec. Next action is Step 2: port
the edk2-nvidia BPMP IPC client to SLM-OS so the PCIe RC can be
re-initialised from bare metal. See §"Gen1 link-speed fallback
experiment" below.

---

## Hardware

The Super Developer Kit carrier board wires the RJ45 to a **PCIe
RTL8168** (Realtek 0x10EC:0x8168 rev 0x15), not to an integrated
Tegra MAC. All five integrated Ethernet controllers
(`nveqos@2310000` + 4× `mgbe@6800000..6b00000`) are marked
`status = "disabled"` in the carrier-board device tree. The NIC sits
behind Tegra PCIe root complex C8 (`pcie@140a0000`), with the
bridge at bus 0 dev 0 and the endpoint at bus 1 dev 0.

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

## Evidence chain

### 1. From Linux (EL1), the RC is alive and the RTL8168 is visible

```
peek 0x140a0004    # APPL_CTRL:  0x009490e0   (LTSSM_EN set — link up)
peek 0x2a080000    # DBI bus0:   0x229c10de   (NVIDIA bridge 10DE:229c)
peek 0x2a000000    # CFG bus1:   0x816810ec   (Realtek 10EC:8168 ✓)
```

Linux's iATU programming is in place at `0x2a000000` and forwards
config reads to bus 1. Endpoint responds normally.

### 2. `pcie_tegra194.ko` has `.shutdown = NULL`

The L4T 5.15 variant of the Tegra PCIe driver does not install a
`.shutdown` callback in its `platform_driver` struct. Verified by
inspecting the module's `.data` relocations:

```
.rela.data at offset 0xf288, 9 entries:
  0x28 → .text+0x23b0   (probe)
  0x30 → .text+0x1ca0   (remove)
  [no reloc at 0x38]     (shutdown — stays NULL)
  0x40 → .text+0x1bb0   (suspend)
```

`platform_drv_shutdown()` in `drivers/base/platform.c` dispatches via
`drv->shutdown(dev)` only when that pointer is non-NULL. With it
NULL, `device_shutdown()` during kexec is a no-op for this driver.
The RC hardware state therefore **survives** the kexec transition.

### 3. From SLM-OS at EL2 post-kexec, every PCIe MMIO read returns 0xFFFFFFFF

```
APPL_CTRL:   0xffffffff  (expected 0x009490e0)
APPL_DEBUG:  0xffffffff
DBI bus0:    vendor=0xffff  device=0xffff  (expected 0x10DE:0x229c)
```

No SError, no RAS report in the serial log — the reads *complete*
with all-ones. This is the same pattern as the GPU read at
`0x17000000`, documented in `CLAUDE.md` and `docs/archive/investigations/jetson-nvidia-support.md`
as **CBB firewall** silently rejecting unauthenticated EL2 accesses.

### 4. Elimination

Since (2) shows the RC state is preserved through kexec, and (1)
shows the RC is alive in the moment before kexec, and (3) shows the
RC is unreadable from SLM-OS at EL2 — the remaining explanation is
that the CBB firewall blocks PCIe MMIO for non-secure EL2 accesses
on this board's fusing. The same hardware-enforced restriction that
blocks UARTA and the GPU register bank applies here.

## What this rules out

- **The slmos-kexec `.shutdown`-skip hack** — the shutdown doesn't
  run in the first place; skipping it changes nothing.
- **An SLM-OS r8169 driver** — even if perfectly ported, every MMIO
  read into APPL/DBI/CFG/BAR2 returns all-ones from EL2.
- **The "port tegra194-pcie init to SLM-OS" Option C from the
  previous sync** — the BPMP path is blocked (#190) *and* the MMIO
  path is firewalled. Both layers of the problem need solving.

## What remains on the table

### Path A — Drop SLM-OS to EL1 — **RULED OUT (17 April 2026)**

Ran a one-shot smoke test (`kernel/tests/jetson_el1_smoke.S`, gated
on `JETSON_EL1_SMOKE=ON`) that at boot:

1. Reads APPL[4] + XHCI[0] from EL2+VHE (for reference).
2. Exits VHE (clears HCR_EL2.E2H + TGE).
3. `ERET`s to EL1.
4. Writes 'ABCD' via raw UARTC MMIO (tests write-at-EL1).
5. Reads UARTC LSR (tests read-at-EL1 on an unfirewalled peripheral).
6. Reads APPL[4] and prints as 8 hex digits.

Captured output on jetson-nano-1:

```
EL2:APPL=0xffffffff
EL2:XHCI=0xffffffff
EL2:PRE-ERET
ABCD                     (EL1 writes work)
LSR=0                    (EL1 LSR read works — returns expected value)
P=ffffffff               (EL1 APPL[4] read — still firewalled)
```

Same APPL address from Linux via `/dev/mem` returns `0x009490e0`.
Linux and SLM-OS are both running at EL1 when they make that read
(Linux normally, SLM-OS via the smoke test). Same EL, same address,
different result → the firewall is **not** EL-gated; it's
trust-chain-gated.

The `docs/archive/investigations/jetson-nvidia-support.md` doc already phrased this correctly —
"blocks all peripheral access from unsigned/unauthenticated code" —
it was EL2-specific only by coincidence because SLM-OS happens to
run at EL2. Rephrasing the boot model would have no effect.

### Path B — USB CDC-ECM — **RULED OUT (17 April 2026)**

Plan §4.2. Relied on Tegra XHCI at `0x03610000`. Empirically tested
via the `xhcidiag` shell command:

Linux at EL1 (via `/dev/mem`):
```
HCD CAPLENGTH|HCIVER: 0x01200020   (xHCI 1.20, caplen 0x20)
HCD HCSPARAMS1:       0x08000524
FPCI dev/vendor:      0x229810de   (NVIDIA Tegra xHCI)
```

SLM-OS at EL2 post-kexec (same MMIO addresses):
```
HCD CAPLENGTH|HCIVER: 0xffffffff
HCD HCSPARAMS1:       0xffffffff
FPCI dev/vendor:      0xffffffff
```

Every XHCI register returns the CBB all-ones signature, exactly like
PCIe. The firewall rejects DMA-capable peripherals *as a class* at
EL2 — not peripheral-by-peripheral. Path B is off the table for the
same reason as the full r8169 port.

### Path C — OEM BCT firewall override

NVIDIA Forum thread referenced in `docs/archive/investigations/jetson-nvidia-support.md`
(`tegra234-mb2-bct-scr-p3701-0000-override.dts`) documents
per-peripheral firewall permission overrides. Adding PCIe C8 to the
allow-list at EL2 would require a custom BCT flash. Out of scope for
a kexec-based workflow.

### Path D — Abandon Jetson NIC; close #25 as infeasible under EL2

Document what was learned, leave the branch's scaffolding + diagnostic
commands as infrastructure for future work if/when CBB access is
widened, and stop.

## Clock teardown investigation (follow-up, 17 April 2026)

Rebuttal of the CBB-firewall diagnosis, prompted by research into
BCT overrides that pointed at non-firewall root causes:

1. **`echo 0 > /sys/kernel/debug/bpmp/debug/clk/pex2_c8_core/state`
   from Linux at EL1** → APPL[0x04] flips from `0x009490e0` to
   `0xffffffff`. The same symptom SLM-OS sees post-kexec.

2. **Refcount can be bumped to 100+** via repeated
   `echo 1 > .../state` writes. Linux respects the user ref and
   keeps the clock enabled in steady state.

3. **Pre-kexec clock ref bump does NOT survive.** Tested:
   - Bump refcount to 108
   - Set PCIe RC `power/control = on` (runtime PM disabled)
   - Set `mrq_rate_locked = 1` on the clock
   - `kexec -e`
   - SLM-OS post-kexec still reads APPL = `0xffffffff`

Something in the kexec shutdown path (BPMP firmware or TF-A SMC
handler) forcibly gates `pex2_c8_core` regardless of the Linux
clock framework's refcount. User-space mitigations don't reach it.

## Kernel-module clock-hold experiment (17 April 2026)

**Result: NEGATIVE.** Added `scripts/slmos-pcie-keepalive/`
containing a minimal Linux kernel module
(`pcie_clk_keepalive.ko`) that does `clk_get("core")` +
`clk_prepare_enable()` on the PCIe C8 platform device at init and
deliberately skips the release on `exit`. Tested on the target
(nvidia-l4t-kernel-headers installed, module built on-board and
insmod'd). Module successfully grabs the clock — `dmesg` shows
"holding core clock at 62500000 Hz".

Post-kexec, SLM-OS's `rtldiag` still shows APPL = `0xffffffff`,
DBI = `0xffffffff`. Combinations also tested, all negative:

- Module + sysfs refcount bump (100+).
- Module + `echo on > power/control` (runtime-PM override).
- Module + `mrq_rate_locked = 1`.
- Module + `echo 1 > powergate/pciex8a/state` (and pciex8b).
- All of the above combined.

**Interpretation:** BPMP firmware, not Linux's clock framework, is
what gates the clock during the kexec transition. No Linux-side
intervention — sysfs, kernel module, runtime PM, or per-domain
powergate override — reaches the point where BPMP makes its
decision.

The module source, Makefile, and a README with the negative result
are kept in `scripts/slmos-pcie-keepalive/` as documented
infrastructure for anyone revisiting this problem.

## Gen1 link-speed fallback experiment (20 April 2026)

**Result: NEGATIVE — and hypothesis was structurally wrong for this
hardware.**

Issue #25's revived plan proposed a cheap-first "Gen1 fallback"
experiment, on the theory (borrowed from NVIDIA's kdump-on-Orin-NX
workaround, forum thread 365485) that forcing PCIe to Gen1
sidesteps BPMP's retrain step and therefore its clock teardown.

Probing the actual link before running the experiment invalidated
the premise: **the RTL8168 endpoint is a Gen1-only device.**

```
# Endpoint (RTL8168, 0008:01:00.0)
LnkCap:   Port #0, Speed 2.5GT/s, Width x1
LnkCap2:  Supported Link Speeds: 2.5GT/s          ← Gen1 only

# RC (0008:00:00.0)
LnkCap:   Port #0, Speed 8GT/s, Width x2          ← Gen3 capable
LnkCtl2:  Target Link Speed: 8GT/s                ← RC default target
LnkSta:   Speed 2.5GT/s (downgraded), Width x1    ← trained to EP's cap
```

The link is already trained at Gen1 naturally because the endpoint
caps it there. Nothing in the kexec path needs to "retrain to Gen1"
because there is no higher speed to come down from. The NVIDIA
workaround targeted Orin-NX boards with Gen2/Gen3 NICs where Gen1
was a fallback speed; on the Super Dev Kit carrier, Gen1 is the
only operating speed.

Ran the experiment anyway for rigor:

1. `setpci -s 0008:00:00.0 CAP_EXP+30.w=0001` — forced RC
   `LnkCtl2.TLS = 2.5GT/s`.
2. `setpci -s 0008:00:00.0 CAP_EXP+10.w=0460` — triggered
   `LnkCtl.RL` (Retrain Link).
3. Confirmed both sides still trained at Gen1; RC `LnkCtl2` now
   reads `Target Link Speed: 2.5GT/s` (was `8GT/s`).
4. `busybox devmem 0x140a0004 32` → `0x009490E0` (APPL live).
5. `slmos-kexec /root/slmos.elf`.
6. `rtldiag` in SLM-OS shell → `APPL_CTRL: 0xffffffff`,
   `DBI bus0: vendor=0xffff device=0xffff` — identical
   post-kexec symptom.

**Interpretation:** forcing the RC's target link speed to Gen1
pre-kexec does not change anything about the post-kexec MMIO
symptom. The BPMP teardown path is indifferent to link speed —
this was always plausible in hindsight (clock gating is per-domain,
not per-trained-speed), and empirically confirmed here.

**Cost:** ~15 minutes including probing, experiment, and writeup.
**Value:** Step 1 of the #25 revived plan is foreclosed. Move
directly to Step 2 (port the edk2-nvidia BPMP IPC client to
SLM-OS) as the actual unblocking work.

## BPMP IPC port (Step 2 landed, 20 April 2026)

**Result: POSITIVE.** Port complete on branch `jetson-bpmp-ipc`.
Four-file driver under `kernel/drivers/bpmp/` (hsp, ivc, mrq, bpmp)
that correctly implements the Tegra234 BPMP IPC protocol.

### Three bugs in the previous driver

Inherited from #190 (`kernel/drivers/bpmp.c`, 455 LOC, deleted in
this branch). Each was load-bearing on its own — no single fix
would have worked.

1. **IVC channel struct layout wrong.** Offset 0x04 is `tx.state`,
   not `r_count`. `rx.count` is at 0x40. The frame's `mrq` word is
   at 0x80, data at 0x88. The old driver treated the whole header
   as packed at offsets 0, 4, 8, 12 — so `bpmp_init`'s counter
   reset was clobbering `State`, which the handshake state machine
   reads. BPMP firmware saw garbage and returned silent failures
   (which on some kexec boots escalated to a TF-A RAS Uncorrectable
   Error, the symptom that made `bpmp_init` look actively dangerous).

2. **Doorbell offset hardcoded.** Old code used `HSP + 0x10000 +
   master * 0x100`. Correct formula (from edk2-nvidia's
   `HspDoorbellInit` and Linux's `tegra_hsp_doorbell_setup`) reads
   `HSP_DIMENSIONING` at `HSP + 0x380` and computes
   `HSP + (1 + num_sm/2 + num_ss + num_as) * 0x10000 + master_idx * 0x100`.
   On Tegra234 the dimensioning register reads `0x0008a228`
   (num_sm=8, num_ss=2, num_as=2), producing a doorbell region at
   `HSP + 0x90000`, not `HSP + 0x10000`. The old code was writing
   `TRIGGER` into a shared-mailbox register — no BPMP notification
   happened, and every MRQ timed out.

3. **No IVC handshake.** The Sync → Ack → Established protocol from
   `linux-tegra-ivc.c` was not implemented. A post-kexec BPMP keeps
   Linux's `tx.count` / `rx.count` values (observed as 70400 on a
   hot kexec; 11729 on a cold boot) and will silently discard frames
   whose counter looks ancient compared to its internal state. The
   new driver drives `Sync → (wait for peer Ack) → Established` via
   `hsp_ring_bpmp()` and waits for the peer's `tx.state` transition
   to Ack before declaring success — catching the initial
   "peer=Established" condition as "BPMP hasn't reacted yet" rather
   than "handshake done".

### End-to-end validation

SLM-OS boot log on jetson-nano-1 (after slmos-kexec from Linux,
no PCIe clock pre-hold in the helper):

```
[INFO] HSP@0x3c00000: DIMENSIONING=0x0008a228 (SM=8 SS=2 AS=2)
[INFO] HSP doorbells: CCPLEX@0x3c90100 BPMP@0x3c90300
[INFO] BPMP/IVC: TX@0x40070000 RX@0x40071000 (pre-handshake)
[INFO] IVC: handshake complete (us=Established, peer observed Ack)
[INFO] BPMP init: rc=0
[INFO] BPMP: MRQ_PING OK (reply=0xbd5b7dde)
```

Then from the shell:

```
slmos> bpmp pcie
  CLK_ENABLE(PEX2_C8_CORE):          rc=0
  RESET_DEASSERT(PEX2_CORE_8):       rc=0
  RESET_DEASSERT(PEX2_CORE_8_APB):   rc=0
  PEX2_C8_CORE post-enable state:    1

slmos> rtldiag
  APPL_CTRL:   0x00449000  (LTSSM_EN=0)
  APPL_DEBUG:  0x00002000
  DBI bus0:    vendor=0xffff  device=0xffff
```

APPL is alive (was `0xffffffff` pre-enable). DBI still reads all-ones
because `LTSSM_EN` hasn't been set — the controller is powered but
not yet training the link. That is Step 3's problem.

### Step 3 partial result (20 April 2026, late)

Wrote `kernel/drivers/pcie/pcie_tegra194.c` + `pcie_tegra194.h`
(~350 LOC). Covers BPMP UPHY/clock/reset, APPL RP programming
(DM_TYPE, SYS_PRE_DET_STATE, ARCACHE, CFG_BASE_ADDR,
CFG_IATU_DMA_BASE_ADDR), P2U PHY init on both lanes of PCIe C8,
CLKREQ override, 100 ms PEX_RST assertion, LTSSM_EN set, and iATU
region-0 CFG1 programming for bus-1 endpoint access.

Added `pcietrain` shell command to drive the full sequence and
report state.

**Hardware result:** partial. LTSSM stalls at `0x03 (POLLING.COMPLIANCE)` —
the RC is sending training ordered-sets but the RTL8168 endpoint
isn't ACKing them. Final state after the sequence on jetson-nano-1:

```
slmos> pcietrain
  pcie host init:       rc=0
  pcie-tegra: P2U lane 0 + lane 1 init OK
  APPL_CTRL:            0x004490e0  (LTSSM_EN=1)
  APPL_DEBUG:           0x00002018  (LTSSM=0x03)
  APPL_PINMUX:          0x00001807  (PEX_RST=1, CLKREQ_OVERRIDE_EN=1)
  APPL_LINK_STATUS:     0x00000002  (RDLH_LINK_UP=0)
  DBI bus0 VID:DID:     0x229c10de  (RC bridge alive)
```

Things verified to work:
- BPMP IPC (MRQ_UPHY, MRQ_CLK, MRQ_RESET)
- UPHY controller power-up (CMD 4) accepted
- Clock and reset deassertion accepted
- P2U lane 0 + lane 1 MMIO writes complete cleanly
- APPL writes stick (including LTSSM_EN at APPL_CTRL bit 7)
- DBI RC bridge identity is read-valid (`0x229c10de`)

Things tried that did NOT fix the `LTSSM=0x03` stall:
- Longer PEX_RST assertion (200 µs → 100 ms)
- Longer L0 timeout (500 ms → 2 s)
- Explicit PEX_RST de-assert in host_init (so `start_link`'s
  clear-then-set generates a real edge)
- CLKREQ override: force CCPLEX to supply RefClk regardless of
  endpoint CLKREQ# (Linux's !supports_clkreq path)

Left for a future Step 3.5 session:
1. **DBI RC setup from `dw_pcie_setup_rc`.** Linux programs
   PCIE_PORT_LINK_CONTROL (link-capable width), GEN2_CTRL,
   LINK_CAPABILITIES, and the PCI Type 1 header before LTSSM_EN.
   Reference: `~/slmos-ref/linux/linux-pcie-designware-host.c`.
   Most plausible missing piece — if the RC's advertised link width
   doesn't match the endpoint's x1, training doesn't complete.
2. **Force endpoint power cycle.** The RTL8168 is soldered on the
   carrier board, always-powered from 3.3 V. PEX_RST brings its
   PCIe side to DETECT but its internal state machine might be
   wedged from Linux's driver. No software-reachable power control
   on this board, but worth exploring whether BPMP can gate +3V3
   via MRQ_POWERGATE.
3. **Signal-integrity / lane ordering.** Multiple P2U lanes
   configured but DT uses two (`p2u_nvhs_0` @ 0x3F40000,
   `p2u_nvhs_1` @ 0x3F50000). The RTL8168 is x1 — might be lane
   selection or polarity issue on the board.
4. **Compare APPL_DEBUG bits to Linux trace.** Bit 13 is set
   (undocumented in tegra194 header). Could indicate PM_LINKST
   or training-specific status.

The `pcie_tegra_*` driver + `pcietrain` shell command stay in
tree. Anyone revisiting this has empirical evidence that:
- The RC starts, reaches POLLING, and sends training sequences.
- The RTL8168 is NOT responding to those sequences.

That's a narrower scoping than "PCIe is gated off" — Step 2 cleared
that question entirely.

### Step 3.5 attempt (20 April 2026, evening)

Ported `dw_pcie_setup_rc` (DBI RC Type-1 header + link-capable
configuration), added a full core-reset cycle before APPL
programming (matching Linux's retry path at
`linux-pcie-tegra194.c:1020-1021`), disabled DLF exchange (cleared
bit 31 at `DBI+0x2F8`, matching `linux-pcie-tegra194.c:1023-1026`),
and forced the RC's target link speed to Gen1 via `LNKCTL2.TLS = 1`
at `DBI+0xA0`.

```
slmos> pcietrain
  bpmp_init: rc=0
  pcie-tegra: configuring PCIe C8 root complex
  pcie-tegra: P2U lane 0 + lane 1 init OK
  pcie-tegra: DLF exchange disabled (DLF_CAP=0x00000001)
  pcie-tegra: DBI RC setup done (PORT_LINK_CTRL=0x00070120
              LWSC=0x00030134 PCI_CMD=0x00100107)
  pcie-tegra: host init OK (APPL_CTRL=0x00449060 CFG_MISC=0x0000cc00)
  APPL_CTRL:   0x004490e0  (LTSSM_EN=1)
  APPL_DEBUG:  0x00000018  (LTSSM=0x03 POLLING.COMPLIANCE)
  DBI bus0:    0x229c10de  (RC bridge alive)
```

**Still stuck at LTSSM=0x03.** DBI_DLF_CAP reads `0x00000001` — the
DLF exchange enable bit is confirmed cleared. PORT_LINK_CTRL reads
`0x00070120` — 4-lane capable, DLL link enable, fast-link off.
PCI_COMMAND reads `0x00100107` — IO/MEM/MASTER/SERR enabled.

Every software hypothesis now eliminated:
- ✗ Wrong doorbell offset (Step 2 fixed)
- ✗ Missing IVC handshake (Step 2 fixed)
- ✗ Clock/reset gating (Step 2 fixed)
- ✗ Missing P2U PHY init (this section fixed)
- ✗ PEX_RST too short (tried 100 ms — no change)
- ✗ CLKREQ gating refclk (tried override — no change)
- ✗ Wrong target link speed (forced Gen1 — no change)
- ✗ DLF incompatibility (disabled — no change)
- ✗ Missing core reset cycle (added — no change)
- ✗ Missing DBI RC setup (ported — no change)

The RC is transmitting training ordered sets (POLLING.COMPLIANCE is
the state the LTSSM enters when it sends TS1/TS2 but gets no valid
response). The RTL8168 endpoint isn't ACKing.

**Unresolved hypotheses (board-level, not software-addressable
without more investigation):**

1. **RTL8168 firmware wedge.** The chip runs its own firmware on
   internal ARM or RISC-like CPU. PERST# may not fully reset its
   state — Linux's initial training works from a cold power-up.
   A full VDD_3V3_PCIE cycle would fix this, but we haven't found
   a software path to power-cycle it. Possible routes:
     - MRQ_POWERGATE (BPMP may own a powergate domain for the PCIe
       slot).
     - Writing `0` to `/sys/class/regulator/VDD_3V3_PCIE/state`
       pre-kexec, then restoring.
     - Full Jetson reboot (hard power cycle) — known to train
       cleanly. This is what we fall back to for fresh-boot Linux.

2. **UPHY-level calibration we haven't invoked.** `CMD_UPHY_PCIE_CONTROLLER_STATE`
   (sub-cmd 4) succeeded but the doc also lists
   `CMD_UPHY_PCIE_EP_CONTROLLER_PLL_INIT` (sub-cmd 3) — documented
   as for EP-mode controllers, but the T234 valid list includes
   id 10 (and possibly more). Worth testing an empirical probe.

3. **Secure-world (TF-A) gating.** The Jetson's TF-A manages some
   peripheral access permissions; some PHY-side state may be
   gated such that non-secure writes don't reach the actual pins.

**Code shape is correct.** `kernel/drivers/pcie/pcie_tegra194.c` is
now a faithful mirror of the software-visible parts of Linux's
`tegra_pcie_config_controller` + `dw_pcie_setup_rc` +
`tegra_pcie_dw_start_link`. If the underlying hardware blocker
is ever lifted (power cycle, different board, firmware fix), the
driver should train the link without further modification.

### Step 3.6 attempt — edk2-nvidia cross-check (20 April 2026, late)

Fetched `~/slmos-ref/tegra-l4t/edk2-nvidia-pciecontrollerdxe.c` (2368 LOC)
and compared against our driver. Found three additional pieces
edk2's UEFI bring-up does that Linux's probe either handles
implicitly via kernel frameworks or doesn't do at all:

1. **MRQ_PG SET_STATE(PCIEX4CA, ON).** Linux handles the
   `power-domains = <&bpmp 13>` DT property via the power-domains
   + runtime_pm frameworks. edk2's `AssertPgNodes(Assert=FALSE)`
   does it explicitly via a BPMP MRQ_PG. We added
   `bpmp_pg_set_state()` to the BPMP API and invoke it at the
   start of `pcie_tegra_host_init` — rc=0, but no effect on LTSSM.

2. **APPL_CTRL.HW_HOT_RST_EN + HW_HOT_RST_MODE=IMDT_RST_LTSSM_EN.**
   edk2 sets bit 20 + bits [23:22]=0x2 unconditionally on T234.
   Linux sets the same bits conditionally under `has_sbr_reset_fix`
   which is `true` for T234. We matched — APPL_CTRL after host
   init reads `0x00949060` confirming the bits stick.

3. **Full `PrepareHost` DBI programming.** I/O base decode
   disable at `DBI+0x1C`, prefetchable memory base decode enable
   at `DBI+0x24`, longer (200 ms) post-PEX_RST de-assertion
   delay. All applied.

Separately, tested a **Linux pre-kexec unbind** to force a true
VDD_3V3_PCIE power-cycle of the RTL8168:

```
# On jetson-nano-1 Linux, before kexec:
echo 140a0000.pcie > /sys/bus/platform/drivers/tegra194-pcie/unbind
# Regulator state drops to "disabled". SSH disconnects (expected —
# we're sshing through the RTL8168). Serial console still works.
slmos-kexec /root/slmos.elf
# After boot, from SLM-OS shell:
slmos> pcietrain
```

Expected: RTL8168 was without VDD for ~15 s before SLM-OS's
`bpmp_pg_set_state` + `bpmp_clk_enable` reopened the power path.
The endpoint should be in a fresh cold-boot state.

Actual: **still LTSSM=0x03**. Same as every other attempt.

This empirically rules out "endpoint firmware was left in a bad
state by Linux kexec" as the cause. The endpoint gets a true VDD
cycle and still doesn't respond to the RC's training ordered
sets.

### Definitive conclusion

Linux's own source code (`~/slmos-ref/linux/linux-pcie-designware.c:
dw_pcie_wait_for_link`, line 791) documents:

> *"If the link is in POLL.{Active/Compliance} state, then the
> device is found to be connected to the bus, but it is not active
> i.e., **the device firmware might not yet initialized**."*

Every software-reachable initialization sequence has been
performed. Both Linux's `pcie-tegra194` driver (via kernel
frameworks) and edk2-nvidia's `PcieControllerDxe` (UEFI-time
bare-metal) have their visible logic fully mirrored in
`kernel/drivers/pcie/pcie_tegra194.c`. The VDD rail has been
power-cycled. The BPMP power domain has been explicitly
re-asserted. The DW core has been hard-reset. DLF is disabled.
Gen1 is forced.

The remaining cause is either:
1. **Secure-world / TF-A PCIe enablement.** The Tegra secure
   monitor may gate some PCIe-related hardware state that
   non-secure software cannot reach. Linux runs at EL1 with a
   secure monitor privilege grant path that SLM-OS at EL2 may
   not share. Investigating this would require access to
   NVIDIA's TF-A source or Orin TRM volume that documents
   secure-state filtering for PCIe controllers.
2. **Board-level signal-integrity / refclk routing that only
   works from a full cold-boot.** The RTL8168 on the Super Dev
   Kit carrier might require a specific power-up sequence with
   the Tegra PCIe lanes that only the MB1→UEFI→Linux boot path
   generates.

Without physical access to an oscilloscope or a full cold-boot
path into SLM-OS (which requires the unrelated "jetson-uefi-direct"
effort to land), further progress on #25 Step 3 is blocked on
either:
- Access to NVIDIA internal PCIe bring-up documentation, or
- A direct-boot-into-SLM-OS path (skipping Linux entirely, so
  PCIe bring-up is the first software action after MB1/UEFI).

### r8169 driver (Step 4, not yet started)

Scaffolding is in `kernel/drivers/eth_rtl8169.c`. Stage 2+ work
blocked on Step 3.5 landing.

## Immediate next steps

BCT firewall override is no longer the clear option — the problem
isn't firewall policy. Kernel-module clock-hold has been tried and
doesn't help. The remaining mitigations are all non-trivial:

- **Kernel module with `clk_force_enable`** — may prevent the
  teardown by using kernel-level clock-flag semantics beyond
  refcount. Needs on-board cross-compilation (kernel headers not
  installed). [RULED OUT — see experiment above. Standard
  `clk_prepare_enable` doesn't help; `clk_force_enable` isn't
  exported in the L4T 5.15 kernel, and even if it were, the
  teardown is in BPMP firmware, not in the Linux clock framework.]
- **Crash-kernel path (`kexec -p` + sysrq-c)** — skips
  `device_shutdown()` entirely. Needs `crashkernel=` on kernel
  cmdline (requires editing `/boot/extlinux.conf` + reboot + SLM-OS
  adaptation for the reserved-memory boot location).
- **Port the full Tegra PCIe RC bring-up sequence** — complex
  because BPMP MRQs don't work from SLM-OS (#190). Would need to
  either fix #190 or replace the MRQ-dependent steps with direct
  MMIO (if those registers aren't CBB-gated at EL2 — UNTESTED).

Alternative: close #25 and document bare-metal networking on the
Jetson Orin Nano Super Developer Kit as infeasible without one of
the above. The `rtldiag` / `xhcidiag` / `JETSON_EL1_SMOKE`
scaffolding stays in the tree as diagnostic infrastructure — anyone
revisiting the problem can re-run the clock-gate correlation test
without re-discovering it.

---

*Investigation: 17 April 2026. Branch `jetson-rtl8169-driver`.
 Cached Linux references: `~/slmos-ref/linux/linux-pcie-tegra194.c`,
 `~/slmos-ref/linux/linux-r8169-main.c`. See commits 856d6d2
 (scaffolding), ec979df (correct addressing + RC-cold evidence),
 1e02b78 (investigation doc + shutdown-is-NULL finding), plus this
 update adding the XHCI test.*

---

## Cold bring-up after UEFI-direct boot (30 November 2026)

Builder C1 of the #25 loop, on jetson-nano-2 (UEFI 36.4.7, patched
BL31), branch `nic-25/rtl8168-uefi`. Code:
`kernel/drivers/pcie/pcie_tegra234_c8_cold.c` (sequence, ops table),
`pcie_tegra194.c` (real ops), boot hook in `kernel/src/main.c` after
`bpmp_init`, shell command `c8`. Evidence:
`docs/evidence/nic-25/slmos/c1/`.

### Sequence

Linux's order: `tegra_pcie_config_controller`, `tegra_pcie_dw_host_init`,
`dw_pcie_setup_rc` and `tegra_pcie_dw_start_link`. The order of the
steps matters as much as the steps themselves:

1. BPMP: power domain PCIEX4CA on, then MRQ_UPHY controller state 8 on.
2. Turn vpcie3v3 on. Take the supply phandle from the firmware DTB
   (`vpcie3v3-supply` → `regulator-vdd-3v3-pcie` → `gpio = <&gpio_aon 5 0>`
   with `enable-active-high`, which is AON PAA.05) and drive the pin
   high. Then wait 100 ms (T_PVPERL).
3. Turn the core clock on and release the APB reset. APPL is
   reachable from this point.
4. Set HW_HOT_RST, run P2U power-on and calibration on both lanes, set
   CFG_BASE, DM_TYPE=RP, SLCG, SYS_PRE_DET_STATE, ARCACHE and the
   PINMUX REFCLK/CLKREQ bits, and set IATU_DMA_BASE.
5. Release the core reset. DBI and the iATU are reachable from this
   point.
6. DBI host setup: the AMBA RRS response, EQ presets, ASPM timing,
   speed (`max-link-speed` 3), width (`num-lanes` 2), N_FTS, iMSI-RX,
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

### Hypotheses, tests, results (one variable at a time)

| # | Hypothesis | Test | Result |
|---|------------|------|--------|
| 1 | edk2 leaves APPL_PINMUX CLK_OUTPUT_IN_OVERRIDE_EN set, cutting REFCLK | Read APPL_PINMUX right after the APB reset release, before writing it | **Not the cause on this path.** It reads `0x00003800`: the APB reset returns APPL to its reset value, and bits 4/5 are clear. The cold run still clears both bits, as Linux leaves them (`0x1805`). |
| 2 | VDD_3V3_PCIE (PAA.05) is off after UEFI and SLM-OS never turns it on | As found, before any write: GPIO ENABLE_CONFIG=0x3, OUTPUT_CONTROL=0x0, OUTPUT_VALUE=0x1 | UEFI leaves the supply **on** (`was_on=1` on every boot). Driving it is still needed on any path where it may be off (next row). |
| 3 | The April "VDD cycle" experiment ran with the endpoint unpowered | `c8 off supply` (PAA.05 low), then `c8 up novreg noirq` | **Confirmed.** LTSSM 0x03, APPL_DEBUG `0x00000018`, LINK_STATUS `0x2`: the same values as April. With the next run, `c8 up noirq`, SLM-OS drives PAA.05 high and the link comes up at L0 in 100 ms. In April, unbinding `140a0000.pcie` turned the regulator off and nothing turned it back on. That experiment showed that a powered-down endpoint does not train. It did not show a firmware wedge. |
| 4 | MSI delivery | First self-test (FSWInt) failed. Readback: the MSI-X table and control were correct, IntrStatus stayed 0, then a manual TimeInt0 run latched PCSTimeout | The RTL8168 did not raise SWInt; the route itself works. Switched to the timer interrupt: delivered on 10 of 10 boots, 6.95 ms after arming. |

The kexec path stays as C4 implemented it: the guard refuses there.
On a kexec boot `c8 up` refuses through `pcie_c8_bringup_guard`.

### Measured (10 cold boots, labctl power_cycle → UEFI-direct)

- L0 on 10 of 10 boots, Gen1 x1. RC 10de:229c, EP 10ec:8168. BAR4
  `0x35_2800_0000` (16 KiB), BAR2 `0x35_2800_4000` (4 KiB), I/O BAR0
  `0x2a10_1000`. MSI-X vector 0 was delivered on every boot.
- From power_cycle return to the `pcie-c8: link up` line, on the host
  clock: 57.6 / 60.8 / 61.7 s (min / median / max). The SLM-OS counter
  at L0, which counts from SoC reset: 58.5 / 59.2 / 60.1 s. UEFI takes
  most of that time.
- The register dumps match Linux's field for field wherever SLM-OS
  sets the field. The remaining differences are OS-assigned or live:
  - interrupt line: Linux writes its virq number 189, SLM-OS leaves 255;
  - MSI target address;
  - PORT_DEBUG0, a live counter;
  - APPL interrupt status bits: Linux has an "intr" handler that clears
    them, SLM-OS does not;
  - the endpoint's DevCtl MRRS: Linux's r8168 driver sets 4096, which
    is C2's job.

### Notes

- After the board ran Linux, `jetson-uefi-deploy.sh` reboots it with
  BootNext. That is a warm reset and the counter keeps running, so
  the L0 time there is not comparable to a cold boot.
- The MSI self-test interrupt arrives before `preempt_init`, so the IRQ
  path prints `[preempt] IRQ taken pre-preempt_init ... bail` once per
  boot. The handler still runs.
- labctl: on boot 8 of the run, one `power_cycle` returned "Error
  executing tool" and left the board off. A `power_on` recovered it, so
  boot 8 is a power_on after more than 2 minutes off.

### Iteration 2 (30 November 2026, later): link-up time, interrupts, root port

**Boot timeline.** SLM-OS now records the generic counter (from SoC
reset) at seven points and prints them on the L0 line:
`efi_entry`, `efi_exit` (after ExitBootServices), `kernel_entry`,
`c8_start`, `c8_powered`, `perst_deassert` and `l0`. Before the fix
these were 25.9 / 31.2 / **52.8** / 58.9 / 59.0 / 59.0 / 59.1 s. That
leaves 21.6 s between ExitBootServices and kernel_main. In that window
boot.S copied the ~9 MB image to the link address and zeroed the ~36 MB
BSS with the MMU off, where every store is Device-nGnRnE and waits for
DRAM. `efi_stub_entry` now does both with UEFI's caches still on,
before its existing clean of the destination, when
`efi_prereloc_allowed()` permits it: every memory-map descriptor under
the destination must be EfiConventionalMemory and the stack (± 64 KB)
outside it, checked before ExitBootServices and again on the map
ExitBootServices accepted. It then sets `slmos_efi_prerelocated` to 2,
so boot.S skips its two caches-off loops. Otherwise the flag stays 1
and boot.S copies and clears with the caches off as before (the
fallback, exercised by the third `make test-qemu-uefi` boot); kernel_main
prints `prerelocated flag:` and `prerelocated:` with the reason. The
kexec and in-place paths are unchanged. The same window now takes
16 ms. Over 10 cold boots, L0 comes at 37.29-37.59 s on the counter
and 38.9-39.3 s on the host clock from power_cycle (spread 0.32 s);
the Linux-derived figure is a median of 51.65 s. Where the rest of the
time goes (medians):

- 25.9 s of UEFI;
- 5.5 s in the stub, most of it reading the 1 GB GGUF model from
  `\slmos\models`;
- 5.9 s from kernel entry to the C8 hook (VMM, PMM, SMP, VFS, Rust heap,
  model memory, BPMP);
- 0.11 s to power and configure C8;
- 0.10 s from PERST# release to L0.

`raw/boot_timeline_c1.txt` has the per-boot numbers.

**Interrupt evidence.** After the first delivery, the self-test raises
500 more RTL8168 timer interrupts (TimeInt0 = 0x10) on MSI-X vector 0,
one at a time. Each round W1Cs the NIC status, and the SPI handler
W1Cs DBI MSI_INTR0_STATUS. Result: 500/500 on 10 of 10 boots.

- Latency definition: handler entry minus the last CPU read of the
  NIC's IntrStatus that still showed the bit clear, an upper bound on
  device-event-to-handler time. Per-boot medians are 16.5-17.4 us and
  p99 is at most 19.9 us.
- A reported minimum of 0 means the handler ran before the first poll.
- The 6.95 ms of iteration 1 was the timer period for TimeInt0 = 0x100
  (arming to expiry), not delivery latency.

**Root port and endpoint configuration (critic round 1):**
- AER Root Error Command = 0x7. A handler on the C8 "intr" SPI 356 W1Cs
  every APPL status source and the RC bandwidth bits, counts AER root
  errors and logs on the 1st, 2nd, 4th, ... error. It has a storm guard
  of 1000 interrupts per second. 0 root errors were seen on 10 boots.
- RC L1SS capability is 0x00A03C13: ASPM L1.1 and L1.2 are not
  advertised, because the board has no CLKREQ#.
- L1SS timing is RC 0x1B4=0x9600 / 0x1B8=0x79 and EP 0x180=0x60090010 /
  0x184=0x79. The enables stay 0, so ASPM stays off.
- EP MRRS is 4096 (DevCtl 0x5010), and the EP AER UR mask reads
  0x00500000.
- APPL_INTR_STATUS_L1_0_0 is W1C'd after link-up and now reads 0.
  APPL_INTR_STATUS_L0 reads 0.
- MSI groups 1-7 are enabled and masked.
- I/O space is not used: RC and EP I/O decode are off, the EP I/O BAR is
  unassigned and the bridge I/O window is closed. Linux puts BAR0 at
  0x2a10_1000, outside its own forwarded window (0x1000-0x1fff), with
  RC I/O decode on.
- Offset 0xB30 (Linux 0x90039003 on RC and EP) is left alone. It sits in
  the DesignWare port-logic space of both cores and holds an LTR latency
  in message format. A config write to the EP copy has no effect, so it
  reflects the LTR message that the NIC driver triggers (C2). Writing
  the RC copy would fake a message that was never sent.
