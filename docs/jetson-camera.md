# Jetson Camera (IMX219 through RCE)

How SLM-OS captures frames from the IMX219 camera on the Jetson Orin Nano
Super Developer Kit: the blocks involved, how each is brought up from cold
after a UEFI-direct boot, the guards and refusal codes, the RCE transport and
VI wire format, the GPIO and pinmux facts, the shell and Lua entry points, and
what is measured and still open. Audience: developers changing the camera
path, or porting it to another Tegra234 carrier board.

The Lua API (`slm.camera.*`, its return codes and the embedded scripts) is
specified in [`lua.md`](lua.md#camera-capture). The other per-block cold
bring-ups are in [`jetson-bringup.md`](jetson-bringup.md); why every
peripheral has to be powered before its first register access is in
[`jetson-cbb-report.md`](jetson-cbb-report.md).

---

## Current state

Works after a UEFI-direct boot, the only Jetson entry
([ADR 0018](adr/0018-jetson-uefi-direct-only.md)), since #1235 (closed):
`imx219` reads CHIP_ID 0x0219, `csidiag` captures a frame (status 1), and the
Lua capture, `camera_sweep.lua`, `camera_flatfield.lua`, `camera_metrics.lua`
and the MNIST camera demo `demo_imx219_mnist.lua` run.

| Board | Camera |
|---|---|
| jetson-nano-1 | IMX219 on connector A (J17); the only lab board with a camera |
| jetson-nano-2 | none fitted |

Open issues:

- **#1298:** in every frame, the odd (Gb/B) rows of a right-edge band,
  columns 1616-1639, read zero; cause not established (see
  [Measured](#measured-on-jetson-nano-1)).
- **Capture rate (#1402).** The sensor runs at 30 fps in the binned mode, as
  the code says (`kernel/drivers/camera/imx219.c`, VTS 1763): SOF to EOF is
  23.279 ms for 1232 of the 1763 lines, so a frame is 33.3 ms. Back-to-back
  captures arrive 66.65 ms apart because each one takes every other frame:
  `frame_id` advances by 2 per capture (218, 220, ... in the 2026-12-08
  metrics). So captures run at 15 per second; why every other frame is
  skipped is not established. #1402 recorded this as a 15 fps sensor; that
  reading is corrected there. The same issue records
  two stale shell help strings: `csidiag` says "Open NVCSI port A" (it runs a
  full capture on port B) and `nvcsi` says "Bring up NVCSI receiver" (it is a
  diagnostic of a path that cannot work, see below).
- Each `slm.camera.imx219_session_reset()` leaks one RCE VI channel; the pool
  holds about 35, and only a power cycle returns them (no RCE release message
  is sent).

---

## The pipeline

```
 IMX219 (Sony, 2-lane MIPI CSI-2 D-PHY, 456 MHz link, RAW10)
   │ control: I2C (addr 0x10) on cam_i2c = I2C3 @ 0x03180000,
   │          through the cam_i2cmux GPIO mux (PCC.03), connector A
   │ clock:   XCLK 24 MHz from extperiph1 (BPMP)
   │ reset:   XCLR on PH.06
   ▼
 NVCSI port B, stream 1 ──► VI (channel picked by RCE)        no AP access
   ▲                         │ writes T_R16 (RAW10 in u16)
   │ programmed by           ▼
 RCE (camera R5 + firmware, MB2-loaded) ◄── IVC over HSP ──► SLM-OS
                             │
                             ▼
 frame carveout 0xA1000000 (4 MB) ──► preprocess (crop, green, 28x28) ──► MNIST
```

Files: `kernel/drivers/i2c/` (`i2c_tegra.c` init, `i2c_tegra_xfer.c` transfer
engine and guard, `i2c_tegra_cold.c` cold bring-up), `kernel/drivers/camera/imx219.c`
(sensor, capture ops), `kernel/drivers/camera/imx219_session.c` (session state
machine and the register-write funnel), `kernel/drivers/camrtc/` (`camrtc.c`
RCE power-on, HSP-VM handshake and CH_SETUP; `camrtc_ivc.c` IVC rings;
`camrtc_capture.c` capture messages), `kernel/src/camera.c` (`camera_open`,
the mock backend, preprocessing), `kernel/include/camrtc_layout.h` (shared
geometry). Built in PRs #813 (first light), #814 (`camera_open("imx219-0")`),
#818 (Lua demo), #827 (gain and exposure), #836 (flat-field, cached session)
and #1235 (UEFI-direct).

### Why everything goes through RCE

Two direct paths were tried and are dead ends on Tegra234:

- **VI is not programmable from the CPU.** L4T's VI5 driver has no register
  map and touches no VI MMIO: channel setup, capture requests and completion
  are all IVC messages to the camera RTCPU (RCE). Completion is a
  `CAPTURE_STATUS_IND` message, signalled through an HSP doorbell, not a VI
  interrupt. Surface addresses are RCE IOVAs (RCE's SMMU domain) and must lie
  in RCE's VM1 aperture (below). SLM-OS programs no SMMU and relies on the
  bypass state UEFI leaves, so in practice the IOVA SLM-OS hands RCE is the
  physical address (`pmm.c`, `camrtc.c`); captures landing at `0xA1000000`
  on 2026-12-08 are consistent with that.
- **NVCSI is RTCPU-exclusive.** Every direct MMIO read of NVCSI at
  `0x15A00000` returns all ones, from SLM-OS at NS EL2 and from Linux at EL1
  alike (April 2026). `kernel/drivers/camera/nvcsi.c` and the `nvcsi` shell
  command remain only as a diagnostic that shows this; the capture path never
  calls them.

So SLM-OS drives the sensor over I2C itself and asks RCE for everything on the
CSI/VI side. The code-reads behind this are archived:
[VI](archive/investigations/jetson-camera-vi-driver-notes.md),
[NVCSI](archive/investigations/jetson-camera-nvcsi-driver-notes.md),
[RTCPU/IVC](archive/investigations/jetson-camera-rtcpu-ivc-driver-notes.md).

---

## What UEFI leaves, and what SLM-OS powers

After ExitBootServices, BPMP reports the I2C3 clock, extperiph1, VI,
VI_CONST, NVCSI, NVCSILP and the VI and ISPA power domains off. The RCE
firmware is loaded by MB2 before UEFI runs and stays in its DRAM carveout. The
camera rails are on without any SLM-OS action. Touching a block that is not
powered raises "Unhandled Exception in EL3" in BL31 and stops the board, so
each step below powers its block through BPMP before the first register
access:

| Block | Powered by | When | Guard before MMIO |
|---|---|---|---|
| cam_i2c (I2C3) | `tegra_i2c_cold_run()`: parent, rate, clock enable, reset pulse, then `tegra_i2c_init` | at boot, `tegra_i2c_cam_boot_hook(bpmp_rc)` right after `bpmp_init`; retried by the first `imx219` or capture if a BPMP step failed | `tegra_i2c_bus_is_powered` inside `i2c_bus_acquire()` |
| Sensor XCLK | BPMP: extperiph1 set to 24 MHz, enabled | sensor power-on (`imx219_power_on`) | none needed (BPMP only) |
| RCE | `camrtc_init`: BPMP enables `RCE_CPU_NIC`, `RCE_NIC`, `RCE_CPU`, deasserts `RESET_RCE_ALL`, waits 10 ms | first use: `camrtc_capture_init` (first capture or `csidiag`), or the `rcediag` diagnostic (`nvcsi` does not power RCE) | the clocks and reset come first; the first RCE HSP read (`DIMENSIONING`) afterwards is a sanity check, not a power test: 0 or all ones returns -1 |
| NVCSI, VI | RCE, on `CAPTURE_PHY_STREAM_OPEN` and `CHANNEL_SETUP` | capture plan `FULL_BRINGUP` | never touched by SLM-OS |

`camstate` prints the camera clocks (I2C2, I2C3, extperiph1, VI, VI_CONST,
NVCSI, NVCSILP, the three RCE clocks) and the VI/ISPA power domains from BPMP
queries only, so it is safe at any time. It is BPMP's view, not every
block's real state: VI, NVCSI and the VI/ISPA domains read off after 54
successful captures (`csidiag`, the Lua capture, the demo and the 51 metrics
captures) with the capture session still open (2026-12-08 live
check), and BPMP queries read "off" for
an XUSB that Linux had left running
([`jetson-bringup.md`](jetson-bringup.md#findings), finding 4). That is why the
I2C guard below is a software flag, not a BPMP query. The three RCE clocks
already read on before `camrtc_init` has run (the boot firmware leaves them
on); `camrtc_init` enables them anyway. MRQ_RESET has
no state query, so reset lines are not shown.

---

## cam_i2c bring-up and its guard

**cam_i2c is I2C3.** The camera connectors (J17 and J20, behind the
`cam_i2cmux` GPIO mux) share the controller at `0x03180000` (DT label
`cam_i2c`, Linux alias `i2c2`). tegra234.dtsi gives it `TEGRA234_CLK_I2C3`
(id 50) with parent `PLLP_OUT0` (102) and `TEGRA234_RESET_I2C3` (30), and its
pads (`CAM_I2C_SCL_PP2` / `CAM_I2C_SDA_PP3`) select function I2C3
(`kernel/include/i2c_tegra.h`). SLM-OS used I2C2's ids (clock 49, reset 29,
the controller at `0x0C240000`) until #1235; the kexec boot hid that, because
Linux had left I2C3 clocked.

**Cold run** (`tegra_i2c_cold_run()`, `kernel/drivers/i2c/i2c_tegra_cold.c`,
all through `struct tegra_i2c_cold_ops` so the QEMU suite runs it against a
mock):

1. `clk_set_parent(I2C3, PLLP_OUT0)`; the parent BPMP reports back must match.
2. `clk_set_rate(I2C3, 136 MHz)`; a granted rate more than 1 % off is refused,
   because the 100 kHz bus timing (divisor 0x4F) depends on it. Set before
   the enable, so the controller never runs on a rate UEFI left.
3. `clk_enable`, then `CMD_CLK_IS_ENABLED` must read on.
4. Reset pulse, or a plain deassert if BPMP refuses the pulse.
5. `tegra_i2c_init`, the first controller register access.

Steps 1-4 are BPMP calls, so a refusal leaves the controller untouched; its
WARN says `controller left unpowered, no MMIO touched`. Without BPMP the boot
hook does nothing. On success the boot log prints:

```
cam_i2c cold: I2C3 parent=102 rate=136000000 Hz, clock on, reset pulsed, controller programmed
```

**T194/T234 HSI2C register set.** `tegra_i2c_init` programs the Tegra194/234
variant, not Tegra210's: the master FIFO is `MST_FIFO_CONTROL` /
`MST_FIFO_STATUS` at `0x0B4` / `0x0B8` (the legacy `0x05C` / `0x060` still
exist but are unused); writes to `I2C_CNFG`, `I2C_CLK_DIVISOR` and
`I2C_INTERFACE_TIMING_*` take effect only after `MSTR_CONFIG_LOAD` (bit 0 of
`I2C_CONFIG_LOAD`, `0x08C`) self-clears; standard mode needs divisor `0x4F`
with tlow 8 / thigh 7 written explicitly to `I2C_INTERFACE_TIMING_0`
(`0x094`; its reset value 0 is invalid). With the Tegra210 set, transfers
complete but RX stays empty: `chip_id read rc=-5`, `INT_STATUS` bit 1 stuck,
`MST_FIFO_STATUS = 0x00800080`. The T194 register offsets are the
unprefixed `I2C_CONFIG_LOAD`, `I2C_INTERFACE_TIMING_0`, `I2C_MST_FIFO_CONTROL`
and `I2C_MST_FIFO_STATUS`, and the divisor and tlow/thigh values the
`I2C_T194_*` constants, all in `kernel/drivers/i2c/i2c_tegra_regs.h`; no test
pins them
(`kernel/tests/test_camera.c` pins the clock and reset ids, the 136 MHz rate
and the MST_FIFO_CONTROL flush bit).

**The guard.** A bus counts as powered only once `tegra_i2c_init` has
succeeded on it (`tegra_i2c_bus_is_powered`). `i2c_bus_acquire()`
(`i2c_tegra_xfer.c`) is the only way into the transfer engine:
`tegra_i2c_write_reg16`, `tegra_i2c_write_reg16_val16`,
`tegra_i2c_read_reg16` and `tegra_i2c_dump_status` take it before their first
register access and refuse an unpowered bus without MMIO. The check is made
under the bus lock, the same lock `tegra_i2c_init` sets the flag under; its
WARN prints once per bus, after the lock is released.
`tegra_i2c_init` itself is not guarded (it is what programs the controller),
so after a UEFI-direct boot it must only be reached through the cold run.

| Layer | Not powered (no MMIO made) | Reached, but init timed out |
|---|---|---|
| `tegra_i2c_*` transfer functions | -6 `TEGRA_I2C_ERR_NOT_POWERED` | `tegra_i2c_init` returns -4 (FIFO flush or CONFIG_LOAD timeout) |
| `imx219_*` | -6 `IMX219_ERR_NOT_POWERED` | -7 `IMX219_ERR_BUS_WEDGED` |
| `camera_open`, `slm.camera.open` / `capture` | -4 `CAMERA_ERR_NOT_POWERED` (`slm.camera.ERR_NOT_POWERED`) | -3 (capture failed) |

`tegra_i2c_init`'s -1..-3 (bad argument, BPMP clock or reset failure) and the
cold run's BPMP refusals happen before any controller MMIO, so they map to
"not powered". Wedged (-7) is sticky: later calls return it without re-running
the init (up to 1 s of polling with IRQs off) until
`slm.camera.imx219_session_reset()` (admin Lua), which also marks the bus
unpowered so the next use reruns the cold sequence. A boot whose cold run
failed before the controller (a refused BPMP step) is retried by the first
`imx219` or capture; a boot whose `tegra_i2c_init` timed out is wedged from
boot (`imx219_cam_bus_note_boot_bring_up`).

Host checks (both in `make test`): `make check-cam-i2c-cold-order` (the cold
sequence reaches BPMP and the controller only through its ops table, and
`main.c` / `imx219.c` call the right entry points; `imx219_power_on` does not
call `tegra_i2c_init` directly) and `make check-imx219-session` (below).
`kernel/tests/test_camera.c` points a bus at a RAM register file and counts
accesses (`tegra_i2c_test_mmio_accesses`, test kernels only), so a removed
guard fails named tests instead of stopping a board.

---

## Sensor power-on

`imx219_power_on` (from the `imx219` command and from any capture whose plan
needs it):

1. XCLK: extperiph1 set to 24 MHz, then enabled.
2. Pinmux: PH.06 (`cam_reset`) and PCC.03 (`cam_i2cmux_sel`) forced to GPIO
   mode; the mux driven low, which selects channel 0 = connector A (J17).
3. XCLR (PH.06) low for 20 µs, then high: after UEFI the pad comes out of SFIO
   mode at an unknown level, so the low phase gives the sensor a clean edge.
4. Wait 6.2 ms.
5. cam_i2c, if it is not powered yet: the cold run above.
6. CHIP_ID (register 0x0000) must read 0x0219.
7. LP-11 kick: MODE_SELECT (0x0100) 1, then 0, 110 µs each, so the CSI-2 lanes
   park in LP-11. The sensor is left in standby.

`cam_pwr` (PH.03) is not driven: Linux keeps it low even while streaming on
this carrier.

### GPIO and pinmux

Tegra234 has two GPIO controllers with the same per-pin layout. Each has a
security window (per-pin SCR/VM registers, owned by TF-A; reads return all
ones at runtime) and a data window; SLM-OS uses the data window
(`kernel/include/platform.h`):

| Controller | Security window | Data window (`TEGRA234_GPIO_*_BASE`) |
|---|---|---|
| Main (`gpiochip0`) | `0x02200000` | `0x02210000` |
| AON (`gpiochip1`) | `0x0C2F0000` | `0x0C2F1000` |

A pin's 32-byte register block is at
`data_base + bank * 0x1000 + port * 0x200 + pin * 0x20`, with `bank` and
`port` from the SoC port table (not the flat DT line number). In it:
`ENABLE_CONFIG` +0x00 (bit 0 ENABLE, bit 1 OUT), `INPUT` +0x08,
`OUTPUT_CONTROL` +0x0C (bit 0 FLOATED), `OUTPUT_VALUE` +0x10. To drive a pin:
write `OUTPUT_VALUE`, clear `OUTPUT_CONTROL.FLOATED`, then set
`ENABLE | OUT`.

| Pin | Use | Controller, bank/port/pin | `ENABLE_CONFIG` | Pinmux register |
|---|---|---|---|---|
| PH.06 | `cam_reset` (XCLR); 0 = held in reset, 1 = running | main, 4/1/6 | `0x022142C0` | `0x02434008` (pad `uart4_cts_ph6`) |
| PCC.03 | `cam_i2cmux` select; low selects mux channel 0 = connector A (J17); high selects channel 1, the other connector | AON, 0/2/3 | `0x0C2F1460` | `0x0C302038` (pad `spi2_cs0_pcc3`) |
| PH.03 | `cam_pwr`, not driven | main | | `0x02434020` |

A pinmux register selects the pad function: bit 10 `GPIO_SFIO_SEL` (0 = GPIO,
1 = SFIO), bit 4 `TRISTATE` (0 to drive), bit 6 `E_INPUT`. Until bit 10 is
cleared, `OUTPUT_VALUE` writes are ignored and the pad stays on its SFIO
function (UART4_CTS for PH.06, SPI2_CS0 for PCC.03);
`gpio_tegra_pinmux_set_gpio()` clears it. The pinmux offsets come from
Linux's `tegra234_groups[]`, not the Tegra194 table, whose offsets differ for
the same pad names. The cam_i2c pads (`0x02430010` SDA, `0x02430018` SCL) keep
the bootloader's I2C3 function; `imx219` reads them back and prints whether
they are in I2C3 function. (The archived GPIO notes give absolute addresses in
the security window, `0x022042C0` and `0x0C2F0460`; those are not the
registers SLM-OS writes.)

---

## RCE and the IVC transport

**Power-on.** `camrtc_init` (`kernel/drivers/camrtc/camrtc.c`) mirrors L4T's
`tegra_camrtc_poweron`: BPMP enables the clocks `RCE_CPU_NIC`, `RCE_NIC` and
`RCE_CPU` and deasserts `RESET_RCE_ALL`, which restarts the firmware in place
from its DRAM carveout (no firmware load); then a 10 ms wait. A clock-gated R5
leaves the HELLO in the mailbox forever even though `R5_CTRL_0.FWLOADDONE`
(`0x0B9F0040` bit 1) reads set. Then the HSP-VM handshake on the RCE HSP at
`0x0B950000`: HELLO, PROTOCOL, RESUME (`rcediag` runs exactly this, plus PING
and CH_SETUP).

**CH_SETUP and the control region.** One `CAMRTC_HSP_CH_SETUP` message binds
both IVC channels (capture-control and capture, both group 1, as L4T's DT
`ivccontrol@3` / `ivccapture@4`) from a TLV array in a 64 KB region at
`0xBDFE0000`:

| Offset | Size | Contents |
|---:|---:|---|
| 0x0000 | 88 B | TLV[0] capture-control |
| 0x0058 | 88 B | TLV[1] capture |
| 0x00B0 | | zero terminator |
| 0x1000 | 20608 B | capture-control rx (RCE to AP): 64 frames x 320 B + headers |
| 0x6080 | 20608 B | capture-control tx (AP to RCE) |
| 0xB100 | 4224 B | capture rx: 64 frames x 64 B + headers |
| 0xC180 | 4224 B | capture tx |

The region and the VI request region below lie inside the 2 MB
Non-Cacheable block at `0xBDE00000` (the Jetson NC DMA pool), which is also
inside RCE's VM1 IOVA aperture (`0xA0000000`-`0xC0000000`); RCE rejects
IOVAs outside it (`RTCPU_CH_ERR_INVALID_IOVA`). Being NC, CPU/RCE ordering
needs only `dsb sy`. (A cacheable region at `0xA0000000` with `DC CVAC` did
not work, #458.) The ring geometry is in `kernel/include/camrtc_layout.h`,
shared by `camrtc.c` and `camrtc_capture.c` and pinned by `_Static_assert`s.

**IVC gotchas** (both found on jetson-nano-1, April 2026):

1. **Zero only the AP's half of each queue header.** Each 128-byte header is
   two 64-byte halves, one owned by each side. On the TX queue the AP owns
   bytes 0-63 (`tx_count`, `tx_state`) and RCE bytes 64-127 (`rx_count`); on
   the RX queue the reverse. RCE writes its `tx_state` during CH_SETUP, so
   zeroing the whole header made it ignore every frame.
   `camrtc_ivc_init` zeroes only `tx[0..63]` and `rx[64..127]`.
2. **Rate-limit the SYNC handshake.** Every notify sets a shared-semaphore bit
   and sends a `CAMRTC_HSP_IRQ` mailbox message; a tight poll loop floods
   RCE's mailbox ISR and trips its heartbeat watchdog (`RCE WATCHDOG FAILURE:
   HALTING`). SLM-OS writes `tx_state = SYNC` and notifies once, then polls
   every 1 ms, notifying only on a state change, and gives up with -2 after
   100 ms.

**Notify path.** `notify_rce(group)` writes `(group & 0xFF) << 16` to the
shared semaphore SS[0] set register and sends `CAMRTC_HSP_IRQ`; RCE answers by
setting bit 0 of SS[0] and, optionally, an IRQ message of its own, which
`camrtc_send_msg` drains (opcodes below 0x40 are one-way notifications).

**Late replies (#1874).** RCE can answer after the caller has given up. Each
ring and the HSP mailbox then record that a reply is owed, and nothing more is
sent there until it has come, so it can't pass for the answer to the next
request. The next caller waits for it once; if it does not come, that caller
and later ones fail (later ones at once), with -6 on a ring and -4 on the
mailbox.
`slm.camera.imx219_session_reset()` forgets the owed replies, for an RCE that
dropped a request. A ring reply that comes after that is recognised and
dropped: control replies carry the request's transaction number, captures the
VI channel id (word 1 of the message header, as in L4T) and the buffer index.
Every session reset also halts the VI channel with `CAPTURE_CHANNEL_RESET_REQ`,
and the reply to a capture is forgotten only if RCE confirms that. Until then
VI may still write the frame buffer that all captures share, so captures stay
refused, and so does a new channel; the reset can be repeated.
A CH_SETUP that got no answer leaves the region as it is, because RCE may have
bound it; the retry then takes `RTCPU_CH_ERR_ALREADY` (129) for success. The
wait for a capture is 3.5 s: both 1.5 s timeouts of the descriptor plus 0.5 s.

---

## VI capture wire format

Messages (structs in `kernel/include/camrtc_capture.h`, ported from L4T's
`camrtc-capture-messages.h`; sizes and offsets pinned by `_Static_assert`s in
`kernel/tests/test_camera.c`):

| Message | Opcode | Channel | Sent with |
|---|---|---|---|
| `CAPTURE_PHY_STREAM_OPEN_REQ` / `_RESP` | 0x36 / 0x37 | capture-control | stream 1, NVCSI port B, D-PHY |
| `CAPTURE_CSI_STREAM_SET_CONFIG_REQ` / `_RESP` | 0x40 / 0x41 | capture-control | 2 lanes, 456000 kHz; the 104 B body zeroed so unused error masks are 0 |
| `CAPTURE_CHANNEL_SETUP_REQ` / `_RESP` | 0x1E / 0x11 | capture-control | 272 B config: flags VIDEO, RAW, EMBDATA, CSI (0x10043; EMBDATA because the IMX219 sends embedded-data lines); VI unit 0; `vi_channel_mask = ~0` (RCE picks; it has returned channel 35, `vi_mask=0x800000000`); queue depth 16; no syncpoints, no GOS tables |
| `CAPTURE_RESET_BARRIER_IND` | 0x03 | capture | header only, with the VI channel id; sent before `CHANNEL_RESET`, gets no reply |
| `CAPTURE_CHANNEL_RESET_REQ` / `_RESP` | 0x12 / 0x13 | capture-control | the VI channel id in the header instead of a transaction (the reply carries it too); flag IMMEDIATE; answered once RCE's cleanup is complete |
| `CAPTURE_REQUEST_REQ` | 0x01 | capture | the VI channel id in the header; the next of the 16 slots, with the channel's next sequence number |
| `CAPTURE_STATUS_IND` | 0x02 | capture | RCE's completion; the slot's `capture_status` holds the result |

The port matters: NVCSI port A was the no-SOF cause of #518, fixed in PR #813.
For ports A-D, `csi5_port_to_stream()` returns the port number, so port B is
stream 1.

**VI request region** (64 KB at `0xBDFD0000`): the request ring at offset 0
(queue depth 16, 1024-byte slots) and the memoryinfo ring at `0x4000`
(128-byte slots). One capture runs at a time; the slots are used in turn so
that a late `CAPTURE_STATUS_IND` names another slot than the next capture.

**Descriptor** (`vi_channel_config`, 160 B, at offset 64 of the capture
descriptor; status block at offset 272):

- frame 1640 x 1232, pixel format `T_R16` (196: RAW10 in 16-bit words), stride
  3280 bytes;
- 2 lines of embedded metadata (`embed_y = 2`, the sensor default), routed to
  a second surface parked after the image in the same carveout; without it VI
  raises `CHANSEL_EMBED_INFRINGE`;
- channel selector: datatype 43 (0x2B, RAW10) with mask `0x3f`;
  `stream = 1 << 1` and `vc = 1 << 0` (**one-hot**, not the raw number; the
  raw number makes RCE report the match as already in use); `stream_mask =
  0x3f`, `vc_mask = 0xffff`; frame-id and DOL fields zero.

**Surface addresses go in the memoryinfo ring**, not in
`atomp.surface[].offset`, which VI5 ignores: the slot's `surface[0]` gets the
frame carveout IOVA `0xA1000000` and size, `surface[3]` (`VI_ATOMP_SURFACE_EMBEDDED`)
the embedded-data surface. Only `atomp.surface_stride[]` goes in the descriptor.

**Frame carveout:** 4 MB at `0xA1000000` (`CAMRTC_FRAME_BUFFER_PHYS`), split
out of PMM region 1 (`pmm_add_region_split` around it), inside RCE's aperture
and outside the NC block. The image takes 1640 x 1232 x 2 = 4,040,960 bytes.

**Status codes** (`capture_status.status`):

| Code | Name | Code | Name |
|---:|---|---:|---|
| 0 | UNKNOWN | 8 | ATOMP_PACKER_OVERFLOW |
| 1 | SUCCESS | 9 | ATOMP_FRAME_TRUNCATED |
| 2 | CSIMUX_FRAME | 10 | ATOMP_FRAME_TOSSED |
| 3 | CSIMUX_STREAM | 11 | ISPBUF_FIFO_OVERFLOW |
| 4 | CHANSEL_FAULT | 12 | SYNC_FAILURE |
| 5 | CHANSEL_FAULT_FE | 13 | NOTIFIER_BACKEND_DOWN |
| 6 | CHANSEL_COLLISION | 14 | FALCON_ERROR |
| 7 | CHANSEL_SHORT_FRAME | 15 | CHANSEL_NOMATCH |

`notify_bits` adds finer events; the useful ones are bit 25
`FRAME_START_TIMEOUT`, 26 `FRAME_COMPLETION_TIMEOUT`, 46 `CHANSEL_NO_MATCH`
and 51 `ATOMP_FRAME_TOSSED`. A successful capture on jetson-nano-1 also
carries bit 46 (`notify_bits=0x400000000000` with status 1, 2026-12-08), so
read the status first. Status 14 with bits 25 and 46 is what a capture from a
sensor in standby looks like (below).

---

## Capture session

`camera_open("imx219-0")` and `slm.camera.capture` call
`imx219_capture_one_frame`, which runs under the session lock:

1. The cam_i2c bus check (`imx219_cam_bus_check`): an unpowered bus is brought
   up, or the capture is refused, before anything touches RCE.
2. `camrtc_capture_init` (RCE power-on, handshake, CH_SETUP, both IVC rings; a
   no-op once up).
3. The steps the session plan needs (table below): power-on; RCE open
   (`PHY_STREAM_OPEN`, `CSI_SET_CONFIG`, `CHANNEL_SETUP`); mode-init (the
   common table, lane mode, the 1640 x 1232 binning table, VTS, then the staged
   gain and exposure); stream-on (MODE_SELECT 1); a 50 ms settle.
4. `CAPTURE_REQUEST`, then a wait for `CAPTURE_STATUS_IND`.

The session (`struct imx219_session`, `kernel/include/imx219_session.h`)
keeps the RCE channel and the sensor state apart, because `CHANNEL_SETUP` must
run once (the VI channel pool has no release) while `csidiag` and the `imx219`
command put the sensor in standby on an open channel. Before #1235 one flag
stood for both, and a capture after `csidiag` or `imx219` skipped the sensor
restart and failed with status 14, `notify_bits=0x400002000000`.

| Channel | Sensor | Plan | Steps before `CAPTURE_REQUEST` |
|---|---|---|---|
| closed | any | `FULL_BRINGUP` (0) | power-on, RCE open, mode-init, stream-on |
| open | OFF | `POWER_AND_STREAM` | power-on, mode-init, stream-on |
| open | STANDBY | `RESTREAM` (2) | mode-init, stream-on |
| open | STREAMING | `CAPTURE_ONLY` | none |

A failed step leaves the state so the next call retries from it, with no
second `CHANNEL_SETUP`; a capture with no frame marks the stream stopped. The
gain and exposure setters write the sensor only while it streams; otherwise
the next mode-init applies the staged values (the first frame after a live
setter still has the previous setting).

**Locking.** A sleeping, priority-inheriting `pi_mutex`, because callers are
concurrent (`csidiag`, `imx219`, the serial, telnet and SSH shells, and the
non-admin Lua library) and a capture can wait up to 3.5 s on RCE, and as long
again for an earlier capture whose reply is late. A task
that already holds it is refused (`IMX219_SESS_ERR_RECURSIVE`) instead of
hanging. A task killed while holding it leaves the camera locked until reboot
(`pi_mutex` has no owner-death recovery). `camera_last_frame` (behind
`bayer_stats`) is read without the lock: a concurrent capture can mix two
frames' pixels, never an access outside the carveout.

**One register-write funnel.** Every IMX219 register write goes through
`imx219_session_write_table`, which refuses a table with a width other than 1
or 2 bytes, a 1-byte value above 0xFF, or a 2-byte write at 0x0100 or 0x00FF
(either would put another byte in MODE_SELECT). The byte written to
MODE_SELECT is then exactly the entry's value, so the funnel can record stream
start (0x01) and stop (anything else, or a write touching SW_RESET 0x0103) in
the session. Every public `imx219_*` function is a thin lock-call-unlock
wrapper, except the three bus-level functions `imx219_cam_bus_rc_from_init`,
`_is_wedged` and `_note_boot_bring_up`. `make check-imx219-session` enforces
the funnel, the wrapper shape and the bring-up call chain: the cam_i2c
bring-up is reached only through `imx219_cam_bus_check`, whose only callers
are `imx219_capture_locked`, `imx219_cam_bus_ensure_powered` and
`imx219_power_on_hw`.

---

## Running the checks on a board

On jetson-nano-1 after a UEFI-direct boot
([`deploy/jetson-uefi-direct.md`](deploy/jetson-uefi-direct.md)), from the
serial shell:

| Step | Command | Expected |
|---|---|---|
| Clocks as BPMP sees them | `camstate` | I2C3 `enabled=1` at 136 MHz (the boot's cold run); extperiph1 `enabled=1` at 24 MHz once a sensor power-on has run; VI, NVCSI and the power domains read off throughout |
| Sensor ID | `imx219` | `chip_id=0x0219`, `cam_i2c_powered=1`, pads in I2C3 function |
| One frame through RCE | `csidiag` | status=1 (SUCCESS), 1640x1232 T_R16 |
| RCE handshake only | `rcediag` | HELLO, PROTOCOL, RESUME, PING and `CH_SETUP` (not run in the 2026-12-08 check) |
| Lua capture | `lua-admin -e "local f,w,h,b = slm.camera.capture('imx219-0'); print(f,w,h,b)"` | `0 1640 1232 0` |
| MNIST camera demo | `lua-admin /mnt/files/demo_imx219_mnist.lua` | open, capture, preprocess and inference times, then a digit and its logits |
| Reliability and statistics | `lua-admin /mnt/files/camera_metrics.lua 20 imx219-0` | `metrics` rows; every capture status 1 |

`camera_metrics.lua [N] [camera] [reopen] [zeros]` prints N back-to-back
captures (status, `notify_bits`, frame_id, SOF/EOF timestamps), per-Bayer
statistics over 10 frames, the gain/exposure response and the MNIST result.
`reopen` adds a close and re-open phase (each re-open leaks an RCE channel);
`zeros` reports where zero samples sit. Off Jetson, `camera_open("mock")`
returns a baked-in 1640 x 1232 RAW10 frame of an MNIST digit
(`MOCK_CAMERA_FRAME=ON`, `scripts/generate-mock-camera-frame.py`), which the
QEMU suite uses.

### Live check, 2026-12-08

jetson-nano-1, main `22ac4784`, default build, one UEFI-direct boot of a
session image after a warm reset from SD Linux, dark lab. Full transcript:
[`evidence/camera-d2-batch8/nano1-2026-12-08.txt`](evidence/camera-d2-batch8/nano1-2026-12-08.txt).

```
slmos> imx219
  cam_i2c_cold=rc:0,parent:102,rate:136000000,reset:pulsed
  cam_i2c_powered=1
  i2c_CLK_DIVISOR=0x004f0001
  pinmux_cam_i2c_scl=0x00001460 pm:0 sfio:1 tristate:0 e_input:1 (I2C3)
  CHIP_ID:              0x0219 (expect 0x0219)
slmos> csidiag
[INFO] phy_stream_open: send REQ tx=0x1 stream=1 port=1 phy=0
[INFO] csi_stream_set_config: send REQ tx=0x2 stream=1 port=1 lanes=2 mipi_kHz=456000
[INFO] channel_setup: RESP tx=0x3 result=0x0 channel_id=0 vi_channel_mask=0x800000000
  *** CAPTURE SUCCESS — 1640x1232 T_R16, 4040960 bytes @ 0xa1000000 ***
  capture_status: status=1 frame_id=2 src_stream=1 vc=0
slmos> lua-admin -e "local f,w,h,b = slm.camera.capture('imx219-0'); print(f,w,h,b); ..."
[INFO] imx219_capture: sensor streaming restarted on the open channel (plan=2)
0	1640	1232	0
1	0x400000000000	23278976
slmos> lua-admin /mnt/files/demo_imx219_mnist.lua
  camera.open: 59 ms
  capture:     65 ms  (frame_id=0, 1640x1232, bayer=0)
  preprocess:  46 ms  (3136 bytes = 784 fp32 samples)
  inference:   2 ms
  Predicted digit: 6
slmos> lua-admin /mnt/files/camera_metrics.lua 20 imx219-0
metrics summary phase=b2b n=20 success=20 status_hist=1:20 frame_id_monotonic=yes sof_eof_mean_ns=23278992 sof_eof_std_ns=34 ... sof_gap_mean_us=66651.7 capture_wall_mean_us=53036
metrics end ok=yes captures=51
```

Every step passed: CHIP_ID read, `csidiag` status 1 on port B / stream 1,
the Lua capture after `csidiag` restreamed on the open channel (plan 2, the
#1235 fix), the demo ran every stage (inference on the CPU; no digit was in
front of the camera, so the prediction means nothing), and 51 of 51 metrics
captures returned status 1. The dark-scene figures repeat #1235's: SOF to EOF
23.279 ms (std 34 ns), back-to-back captures 66.65 ms apart (every other 33.3 ms frame, #1402). `rcediag` was not
run (`csidiag` covers the same handshake). Before the first camera command
`camstate` read I2C3 on, extperiph1 off (51 MHz), the three RCE clocks
already on, and VI, VI_CONST, NVCSI, NVCSILP and both power domains off; after
the captures only extperiph1 had changed (on, 24 MHz).

---

## Measured on jetson-nano-1

At `31c64b4d` (#1235), two UEFI-direct boots with the commands in different
orders, camera facing an evenly lit light-grey card (dates and clocks were not
recorded with that run; GPU and EMC were at SLM-OS's cold bring-up defaults):

| Check | Result |
|---|---|
| `boot_test --count 10` | 10/10 (56.6 s each to `slmos>`, before the caches-on stub copy of 2026-12-01) |
| `camera_metrics.lua 20 imx219-0 reopen zeros` | 57/57 captures per boot; 20/20 back-to-back, 5/5 after a re-open; SOF to EOF 23.279 ms, std 18-45 ns |
| Gain/exposure | green mean 366 / 658 / 914 at analog 192 with digital 0x100 / 0x200 / 0x400; 460 / 790 / 940 at A=232 D=0x200 with exposure 400 / 800 / 1600 lines |
| `demo_imx219_mnist.lua` | open 327 ms cold (first use after boot; measured on the earlier build `2d1a3568`, #1235), 47 ms warm; capture 65 ms; preprocess 47 ms; inference 2 ms |
| `camera_sweep.lua` | 6/6 trials |
| `camera_flatfield.lua` | a reference at A=192 D=0x100 gives a vignette of 44.0 % / 44.4 % |

An earlier dark-scene run (`6c8b7dba`) measured 66.65 ms between captures (see
#1402) and about 53 ms wall time per capture.

**Zero samples (#1298).** In each frame the Gb and B channels hold 3,696 zero
samples each: 12 per row on 308 rows between rows 3 and 1231, at columns
1616-1638 (Gb) and 1617-1639 (B), the last 24 columns. R and Gr have none. The
same on a lit scene, so these are real zeros. The MNIST preprocess crops the
centre and never reads them.

---

## Troubleshooting

| Symptom | Likely cause |
|---|---|
| `cam_i2c cold: ... controller left unpowered` at boot, or `imx219: cam_i2c not powered` | BPMP refused a cold-run step (the line names it); no controller register was touched. `camstate` shows the I2C3 clock |
| `imx219: cam_i2c controller wedged after init` / `... wedged at boot` | `tegra_i2c_init` timed out (-7); sticky until `slm.camera.imx219_session_reset()` from `lua-admin` |
| `chip_id read rc=-5` with `MST_FIFO_STATUS = 0x00800080` | Controller programmed with the wrong register set or timing (see the T194/T234 note above) |
| Capture status 14, `notify_bits` bits 25 and 46 | Frame-start timeout: the sensor is not streaming (the #1235 bug if the session plan skipped the restart) or the wrong NVCSI port |
| `camrtc: hsp_rce DIMENSIONING=0x... — block unreachable` (WARN; the same register also prints as an INFO line on every good init) | The RCE HSP read 0 or all ones: RCE not powered or reset not released |
| `RCE WATCHDOG FAILURE` on the console | The IVC handshake notified too fast (gotcha 2) |
| `RCE still owes the reply to an earlier ...` | A request timed out and its answer has not come (#1874). Captures resume by themselves once it does; if they don't, `slm.camera.imx219_session_reset()` from `lua-admin`. If that prints `VI channel ... not halted`, repeat it: RCE can time out on one reset and accept the next. Power-cycle only if it keeps failing |
| Captures fail after many `imx219_session_reset()` calls | The RCE VI channel pool (about 35) is used up; power-cycle |

---

*Created: 8 December 2026 (docs refresh D2 batch 8), from the IMX219 driver
notes, the RTCPU/IVC, VI and NVCSI notes and the GPIO notes (now archived), checked
against the code at 22ac4784.*
