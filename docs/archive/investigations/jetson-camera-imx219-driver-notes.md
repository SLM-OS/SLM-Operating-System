# IMX219 Sensor Driver Notes

> **Archived 2026-12-08 (docs refresh D2 batch 8).** History: the Linux imx219.c code-read (register contract, mode-table derivation) and the first write-up of the SLM-OS driver. The driver half was rewritten into the camera reference; the Linux code-read stays here. (Its licence remark is out of date: the repository has had an MIT `LICENSE` since 2026-05-14).
> The current camera reference is [`docs/jetson-camera.md`](../../jetson-camera.md). This
> text is kept as written; paths and section references in it are as of its last edit.


Two parts. The first is a code-read of the Linux mainline IMX219
driver, distilled into what SLM-OS needed for a minimal bring-up (pure
I2C-side state machine; no CSI lane manipulation lives in that driver).
The second, "SLM-OS driver (as built)", records what the SLM-OS driver
does on Jetson (UEFI-direct only since ADR 0018; notes on the removed kexec
path are marked as such): bring-up order, the cam_i2c bus guard,
session state and locking, the register-write funnel and the metrics
(PRs #813-#836, #1235). Companion to `docs/jetson-camera-imx219-plan.md`.

---

## Source and license

- Upstream URL:
  `https://raw.githubusercontent.com/torvalds/linux/v6.12/drivers/media/i2c/imx219.c`
- Ref used: `v6.12` (tag, fetched 2026-04-25). 1258 lines. The
  `master`-branch fallback was not needed.
- Local cache:
  `~/slmos-ref/linux/linux-imx219.c`
- License header (verbatim from the file):
  `// SPDX-License-Identifier: GPL-2.0`
- Copyright: 2019 Raspberry Pi (Trading) Ltd, with derivation notices
  for imx258 (Intel), imx214 (Qtechnology), and imx319 (Intel).

### Re-use posture

Sony's IMX219 register-write sequences are hardware facts derived from
the datasheet and are not copyrightable by Linux's authors. The
`imx219_common_regs[]` table can be re-stated in SLM-OS as a register
sequence without needing to inherit GPL-2.0. However, **verbatim
copies of the C source (including comments, control-flow, and the
exact symbol-naming layout)** carry GPL-2.0 obligations. SLM-OS code
should:

1. Re-state the register tables in its own struct layout (this doc
   already does so for the 1640x1232 mode, see "Mode tables" below).
2. Re-implement bring-up control flow from the spec, not copy
   `imx219_start_streaming` / `imx219_power_on` line-for-line.
3. Cite Linux as the cross-check reference in source-file comments.

The repository has no top-level `LICENSE` / `COPYING` file at the time
of this read; `README.md` says "See repository root" but no such file
is present. Confirming the canonical SLM-OS license text is an open
question (see "Open questions").

---

## Tegra HSI2C controller (cached for context)

- Upstream URL:
  `https://raw.githubusercontent.com/torvalds/linux/v6.12/drivers/i2c/busses/i2c-tegra.c`
- Local cache: `~/slmos-ref/linux/linux-i2c-tegra.c` (1979 lines, GPL-2.0)
- Why cached: the SLM-OS Tegra HSI2C controller driver
  (`kernel/drivers/i2c/`) was written from its `I2C_CNFG`,
  `I2C_STATUS`, `I2C_TX_FIFO`, `I2C_RX_FIFO`, packet-mode header
  format, and FIFO-word layout. This file is the only practical
  programmer's reference for the Tegra234 packet-mode HSI2C block;
  the Orin TRM is partial. Read the cache instead of re-fetching.

---

## I2C contract

| Property | Value | Notes |
|----------|-------|-------|
| Default 7-bit slave address | `0x10` | Standard IMX219 boot address |
| Alternate 7-bit slave address | `0x36` | Used when ADDR_SEL pin is strapped high; the Raspberry Pi Camera v2 board uses 0x10. The Jetson camera connector follows the same wiring. |
| Register addressing width | 16 bits, big-endian on the wire | Most writes are 8-bit data; some are 16-bit data MSB-first. Linux uses `devm_cci_regmap_init_i2c(client, 16)` (16-bit reg width). |
| Bus speed | 100 kHz works (standard mode); 400 kHz nominally supported | Linux gets the rate from DT; the sensor's CCI block tolerates either. SLM-OS bring-up should use 100 kHz to keep the Tegra HSI2C state machine simple. |
| Max single-burst length | ~6-7 bytes per logical write (1 reg = 2 addr + 1-2 data) | The "common register" table is 33 entries. Linux uses `cci_multi_reg_write()` which issues one I2C transaction per entry, **not** a true burst. SLM-OS can do the same: 33 separate write transactions is fine. |
| Longest contiguous write needed | None — every entry in every table is a discrete (reg, val) pair | No mode table requires a true block write. SLM-OS can implement only `i2c_write_reg16(slave, reg, val8)` and `i2c_write_reg16_16(slave, reg, val16)` and never need `i2c_write_burst`. |

A `i2c_write_burst(...)` API is still useful for general I2C device
support, but the IMX219 itself does not exercise it.

---

## Key registers

Extracted from `imx219.c` `#define`s (lines 33-130). All addresses are
16-bit. "Width" is the register's data payload width.

| Offset  | Width | Name                  | Purpose |
|---------|-------|-----------------------|---------|
| `0x0000` | 16    | CHIP_ID               | Returns `0x0219`. Used to verify the part responds. |
| `0x0100` | 8     | MODE_SELECT           | `0x00` = software standby, `0x01` = streaming. The "go" register. |
| `0x0114` | 8     | CSI_LANE_MODE         | `0x01` = 2-lane, `0x03` = 4-lane. Set once before streaming. |
| `0x0128` | 8     | DPHY_CTRL             | `0x00` = auto D-PHY timing (use this), `0x01` = manual. |
| `0x012a` | 16    | EXCK_FREQ             | External clock freq, format `MHz << 8` (e.g. 24 MHz = `0x1800`). |
| `0x0157` | 8     | ANALOG_GAIN           | Analog gain, 0..232. `gain = 256 / (256 - val)`. |
| `0x0158` | 16    | DIGITAL_GAIN          | Digital gain, `0x0100`..`0x0fff`. `0x0100` = unity. |
| `0x015a` | 16    | EXPOSURE              | Coarse exposure in lines. Min 4, max 65535. **No separate fine-exposure register on this part.** |
| `0x0160` | 16    | FRAME_LENGTH_LINES (VTS) | Sets vertical period (height + vblank). |
| `0x0162` | 16    | LINE_LENGTH_PCK (HTS) | Pixel-clock cycles per line. Always 3448 in Linux. |
| `0x0164` | 16    | X_ADD_STA_A           | Crop window start X (relative to pixel array). |
| `0x0166` | 16    | X_ADD_END_A           | Crop window end X (inclusive). |
| `0x0168` | 16    | Y_ADD_STA_A           | Crop window start Y. |
| `0x016a` | 16    | Y_ADD_END_A           | Crop window end Y (inclusive). |
| `0x016c` | 16    | X_OUTPUT_SIZE         | Width of frame after binning, in pixels. |
| `0x016e` | 16    | Y_OUTPUT_SIZE         | Height of frame after binning, in lines. |
| `0x0170` | 8     | X_ODD_INC_A           | Pixel skip (1 = no skip). |
| `0x0171` | 8     | Y_ODD_INC_A           | Line skip (1 = no skip). |
| `0x0172` | 8     | ORIENTATION           | `bit0=hflip`, `bit1=vflip`. Affects Bayer order. |
| `0x0174` | 8     | BINNING_MODE_H        | `0x00` none, `0x01` x2, `0x03` x2 analog (8bpp only). |
| `0x0175` | 8     | BINNING_MODE_V        | Same encoding as `_H`. |
| `0x018c` | 16    | CSI_DATA_FORMAT_A     | `(bpp << 8) \| bpp`. RAW10 = `0x0a0a`, RAW8 = `0x0808`. |
| `0x0301` | 8     | VTPXCK_DIV            | PLL: video-timing pixel-clock divider. |
| `0x0303` | 8     | VTSYCK_DIV            | PLL: video-timing system-clock divider. |
| `0x0304` | 8     | PREPLLCK_VT_DIV       | PLL: pre-PLL VT divider. |
| `0x0305` | 8     | PREPLLCK_OP_DIV       | PLL: pre-PLL OP divider. |
| `0x0306` | 16    | PLL_VT_MPY            | PLL: VT multiplier. |
| `0x0309` | 8     | OPPXCK_DIV            | Output pixel-clock divider, equals bpp. |
| `0x030b` | 8     | OPSYCK_DIV            | Output system-clock divider. |
| `0x030c` | 16    | PLL_OP_MPY            | PLL: OP multiplier. |
| `0x0600` | 16    | TEST_PATTERN          | 0=disabled, 1=solid color, 2=color bars, 3=grey bars, 4=PN9. Useful for first-light sanity. |
| `0x0624` | 16    | TP_WINDOW_WIDTH       | Test-pattern window width. Set equal to X_OUTPUT_SIZE. |
| `0x0626` | 16    | TP_WINDOW_HEIGHT      | Test-pattern window height. Set equal to Y_OUTPUT_SIZE. |

Plus a set of "extended access" magic writes (`0x30eb`, `0x300a`,
`0x300b`) that unlock writes to the `0x3000`-`0x5fff` range. These
appear at the head of `imx219_common_regs[]` and are mandatory.

---

## Bring-up sequence

Power supplies (VANA 2.8V, VDIG 1.8V, VDDL 1.2V) must be on before
XCLR is toggled, or the part will brown out. On the Orin Nano carrier
they are on without any action from Linux or SLM-OS after a UEFI-direct
boot (also seen after the removed kexec boot; see "SLM-OS driver (as built)"). Steps below are the Linux
sequence; SLM-OS's version is under "Bring-up order".

1. **XCLK, then the XCLR edge.** Linux applies the DT's 24 MHz
   assigned-clock-rate at probe and enables xclk in `imx219_power_on`;
   its `imx219_power_off` drives the reset GPIO to 0, so every Linux
   power-on starts from XCLR low with XCLK running before the 0 -> 1
   edge. SLM-OS's `imx219_power_on` sets extperiph1 to 24 MHz, enables
   it, then drives XCLR low for 20 us and high (#1235). After a
   UEFI-direct boot PH.06 leaves SFIO mode at an unknown level, so the
   low phase is what gives the sensor a clean edge (on the removed
   kexec path Linux had left XCLR low).
   *Shape:* GPIO writes (no I2C).

2. **Wait `t4 + t5` = 6200 us.** The IMX219 datasheet calls out
   this minimum delay between XCLR rising edge and the first I2C
   write. (Linux uses `usleep_range(6200, 7200)`.) On the former
   kexec boot SLM-OS could inherit an already-running sensor from Linux,
   which had satisfied this delay; after a UEFI-direct boot the sensor
   starts off, so the wait is needed.
   *Shape:* `udelay(6200)`.

3. **Read CHIP_ID at `0x0000` and verify == `0x0219`.**
   *Shape:* `i2c_read_reg16(bus, 0x10, 0x0000, &val16)` — returns
   `0x02` and `0x19` as two consecutive bytes, MSB first.

4. **Apply common register table.** This is the 33-entry list
   reproduced below as `imx219_common_regs[]`. Includes:
   - MODE_SELECT = 0 (force standby first)
   - 6 magic writes to unlock the `0x3000-0x5fff` region
   - PLL configuration (7 writes, hard-coded for 24 MHz xclk)
   - 12 "undocumented" register writes (tracked in the Linux
     comment as such — see "What's left out" / "Surprises")
   - LINE_LENGTH_A = 3448
   - X_ODD_INC_A = 1, Y_ODD_INC_A = 1
   - DPHY_CTRL = 0 (auto)
   - EXCK_FREQ = 24 << 8 = `0x1800`

   *Shape:* a loop of `i2c_write_reg16(...)` calls — 33 separate
   transactions. Linux's `cci_multi_reg_write` is just a wrapper
   around exactly this loop.

5. **Configure CSI lane count.** Write `0x0114` = `0x01` (2-lane).
   *Shape:* `i2c_write_reg16(bus, 0x10, 0x0114, 0x01)`.

6. **Write the per-mode register set** (see "Mode tables" below
   for the 1640x1232 binned-RAW10 mode, 13 writes).
   *Shape:* same as step 4 but shorter.

7. **Set initial controls.** At minimum:
   - EXPOSURE (`0x015a`) = `0x0640` (Linux default; 1600 lines)
   - ANALOG_GAIN (`0x0157`) = `0x00`
   - DIGITAL_GAIN (`0x0158`) = `0x0100` (unity)
   - VTS (`0x0160`) = `0x06E3` (1763 = vts_def for the chosen mode)

   *Shape:* `i2c_write_reg16` per control.

8. **Quirk: streaming/standby kick.** Linux writes
   `MODE_SELECT = 1` then 100 us later writes `MODE_SELECT = 0`
   (then later writes `1` again at real stream-start). The comment
   reads: "Sensor doesn't enter LP-11 state upon power up until and
   unless streaming is started, so upon power up switch the modes
   to: streaming -> standby". SLM-OS must do the same kick; the
   downstream NVCSI receiver requires LP-11 to negotiate D-PHY
   bring-up.
   *Shape:* `i2c_write_reg16(bus, 0x10, 0x0100, 0x01); udelay(110);
   i2c_write_reg16(bus, 0x10, 0x0100, 0x00); udelay(110);`

9. **MODE_SELECT = 1 -> streaming.** This is the actual go signal.
   First MIPI-CSI2 frame begins after a few line periods.
   *Shape:* `i2c_write_reg16(bus, 0x10, 0x0100, 0x01)`.

To stop: `MODE_SELECT = 0` (`0x0100` <- `0x00`). The sensor returns
to software standby; supplies and clocks remain on.

---

## Mode tables

### Common register table (apply once at probe, before mode-specific writes)

Translated from `imx219_common_regs[]` at `linux-imx219.c` lines
161-203. Shown as a C array literal SLM-OS can drop into a header.

```c
/*
 * IMX219 common bring-up register sequence (apply once after CHIP_ID
 * read, before any per-mode register writes). Hard-coded for 24 MHz
 * external clock, which is what Sony specs and what the Jetson Orin
 * Nano dev kit drives the camera connector at.
 *
 * Order matters: the 0x30eb / 0x300a / 0x300b sequence at the head
 * unlocks writes to the 0x3000-0x5fff register range.
 */
static const struct imx219_reg imx219_common_regs[] = {
    /* Force standby (in case the sensor was streaming) */
    { 0x0100, 0x00 },

    /* Unlock 0x3000-0x5fff register access */
    { 0x30eb, 0x05 },
    { 0x30eb, 0x0c },
    { 0x300a, 0xff },
    { 0x300b, 0xff },
    { 0x30eb, 0x05 },
    { 0x30eb, 0x09 },

    /* PLL configuration (24 MHz xclk -> 456 MHz link freq, 2-lane) */
    { 0x0301, 0x05 },  /* VTPXCK_DIV   = 5  */
    { 0x0303, 0x01 },  /* VTSYCK_DIV   = 1  */
    { 0x0304, 0x03 },  /* PREPLLCK_VT_DIV = 3 (auto) */
    { 0x0305, 0x03 },  /* PREPLLCK_OP_DIV = 3 (auto) */
    { 0x0306, 0x00 },  /* PLL_VT_MPY high byte  */
    { 0x0307, 0x39 },  /* PLL_VT_MPY low byte  = 57 */
    { 0x030b, 0x01 },  /* OPSYCK_DIV   = 1  */
    { 0x030c, 0x00 },  /* PLL_OP_MPY high byte  */
    { 0x030d, 0x72 },  /* PLL_OP_MPY low byte  = 114 */

    /* Undocumented Sony-magic registers (DO NOT REMOVE; see notes) */
    { 0x455e, 0x00 },
    { 0x471e, 0x4b },
    { 0x4767, 0x0f },
    { 0x4750, 0x14 },
    { 0x4540, 0x00 },
    { 0x47b4, 0x14 },
    { 0x4713, 0x30 },
    { 0x478b, 0x10 },
    { 0x478f, 0x10 },
    { 0x4793, 0x10 },
    { 0x4797, 0x0e },
    { 0x479b, 0x0e },

    /* Frame Bank "A" common settings */
    { 0x0162, 0x0d },  /* LINE_LENGTH_A high = 3448 (0x0d78) */
    { 0x0163, 0x78 },  /* LINE_LENGTH_A low  */
    { 0x0170, 0x01 },  /* X_ODD_INC_A = 1 */
    { 0x0171, 0x01 },  /* Y_ODD_INC_A = 1 */

    /* D-PHY auto timing, advertise 24 MHz external clock */
    { 0x0128, 0x00 },  /* DPHY_CTRL = AUTO */
    { 0x012a, 0x18 },  /* EXCK_FREQ high (24 MHz << 8) */
    { 0x012b, 0x00 },  /* EXCK_FREQ low  */
};

/*
 * NOTE on translation: Linux uses CCI macros (CCI_REG8 / CCI_REG16)
 * that hide whether a value is one or two I2C bytes. The list above
 * splits every 16-bit Sony register into two 8-bit (addr, val) pairs
 * in MSB-first order, which is the format the IMX219 expects on the
 * wire and makes the SLM-OS i2c_write_reg16(reg, val8) shape direct.
 * If SLM-OS prefers a 16-bit-data write helper, collapse the two
 * halves back together (e.g. 0x0162 <- 0x0d78).
 */
```

### 1640 x 1232 binned RAW10 @ 30 fps (target mode)

The Linux driver does not store this as a literal table. It computes
the registers from `supported_modes[2]` plus the V4L2 selection
("crop") rectangle, in `imx219_set_framefmt()` and
`imx219_set_pad_format()`. The values below were derived by walking
that code with `width=1640, height=1232, vts_def=1763,
bpp=10, bin_h=2, bin_v=2`. Centred crop computation:
- `crop.width = format.width * bin_h = 3280`
- `crop.height = format.height * bin_v = 2464`
- `crop.left = (NATIVE_WIDTH - crop.width) / 2 = (3296 - 3280) / 2 = 8`
- `crop.top  = (NATIVE_HEIGHT - crop.height) / 2 = (2480 - 2464) / 2 = 8`
- `X_ADD_STA = crop.left - PIXEL_ARRAY_LEFT = 0`
- `X_ADD_END = X_ADD_STA + crop.width  - 1 = 3279 = 0x0CCF`
- `Y_ADD_STA = crop.top  - PIXEL_ARRAY_TOP  = 0`
- `Y_ADD_END = Y_ADD_STA + crop.height - 1 = 2463 = 0x099F`

```c
/*
 * IMX219 mode: 1640 x 1232 RAW10, 2x2 binned, full FoV, 30 fps,
 * 2-lane CSI-2 at 456 MHz link rate.
 *
 * Apply AFTER imx219_common_regs[] and AFTER writing CSI_LANE_MODE.
 */
static const struct imx219_reg imx219_mode_1640x1232_raw10[] = {
    /* Crop rectangle = full pixel array (3280 x 2464) */
    { 0x0164, 0x00 }, { 0x0165, 0x00 },  /* X_ADD_STA = 0      */
    { 0x0166, 0x0c }, { 0x0167, 0xcf },  /* X_ADD_END = 3279   */
    { 0x0168, 0x00 }, { 0x0169, 0x00 },  /* Y_ADD_STA = 0      */
    { 0x016a, 0x09 }, { 0x016b, 0x9f },  /* Y_ADD_END = 2463   */

    /* Output frame size (post-binning) */
    { 0x016c, 0x06 }, { 0x016d, 0x68 },  /* X_OUTPUT_SIZE = 1640 */
    { 0x016e, 0x04 }, { 0x016f, 0xd0 },  /* Y_OUTPUT_SIZE = 1232 */

    /* 2x2 digital binning (RAW10 -> use BINNING_X2, not X2_ANALOG) */
    { 0x0174, 0x01 },                    /* BINNING_MODE_H = X2 */
    { 0x0175, 0x01 },                    /* BINNING_MODE_V = X2 */

    /* No flip (Bayer: SRGGB10) */
    { 0x0172, 0x00 },                    /* ORIENTATION = 0 */

    /* CSI data format = RAW10 in / RAW10 out */
    { 0x018c, 0x0a }, { 0x018d, 0x0a },  /* CSI_DATA_FORMAT_A = 0x0A0A */
    { 0x0309, 0x0a },                    /* OPPXCK_DIV = 10 */

    /* Frame timing: VTS = 1763 -> 30 fps with HTS=3448 */
    { 0x0160, 0x06 }, { 0x0161, 0xe3 },  /* FRAME_LENGTH_LINES = 1763 */

    /* Test-pattern window matches output (cosmetic, but Linux writes it) */
    { 0x0624, 0x06 }, { 0x0625, 0x68 },  /* TP_WINDOW_WIDTH  = 1640 */
    { 0x0626, 0x04 }, { 0x0627, 0xd0 },  /* TP_WINDOW_HEIGHT = 1232 */
};

/*
 * The 1640x1232 mode produces ~2.5 MB per frame
 * (1640 * 1232 * 10 / 8 = 2,525,200 bytes), which fits comfortably
 * in any of the usable DRAM regions on Orin Nano.
 *
 * For first-light bring-up, also write TEST_PATTERN = 2 (color bars)
 * before MODE_SELECT = 1, then read it back as 0x0002 -> if the I2C
 * round-trip works, color bars confirm sensor->NVCSI->VI is alive
 * without depending on optics or ambient light.
 */
```

---

## What's left out

The SLM-OS port deliberately omits most of the upstream driver:

- **V4L2 control framework** (`v4l2_ctrl_handler`, `s_ctrl`, all of
  the `v4l2_ctrl_new_std` plumbing). SLM-OS exposes exposure and gain
  as direct function calls or a tiny RPC, not as a generic control
  graph.
- **Media controller pads / subdev / async-register**. SLM-OS has
  one IMX219, hard-wired to one NVCSI port, hard-wired to one VI
  channel. Pipeline is static.
- **Runtime PM** (`pm_runtime_*`). SLM-OS keeps the sensor powered
  for the lifetime of the camera task; no idle/resume cycle.
- **Regulator framework** (`regulator_bulk_enable`). The supplies
  are on without any software action on this carrier (after a
  UEFI-direct boot, and also after the removed kexec boot); SLM-OS does not own a
  regulator state machine.
- **Multi-format / flip / multi-mode selection logic**
  (`imx219_get_format_code`, `imx219_set_pad_format`, the four-deep
  `imx219_mbus_formats[]` array). SLM-OS hard-codes
  SRGGB10 + 1640x1232. Adding 640x480 later is a second mode table.
- **Test-pattern colour controls** (4 `V4L2_CID_TEST_PATTERN_*`
  entries). SLM-OS can keep the bare `TEST_PATTERN` register write
  for first-light, drop the per-channel colour controls.
- **DT/fwnode parsing** (`imx219_check_hwcfg`,
  `v4l2_fwnode_endpoint_alloc_parse`). SLM-OS hard-codes lane
  count, link frequency, and I2C address.

What SLM-OS does need to recreate from scratch:

- **The 6200 us power-on delay** between XCLR rising edge and the
  first I2C transaction. Even with supplies already on, if SLM-OS
  ever toggles XCLR (e.g. for sensor reset on probe failure), the
  delay applies. Linux's `usleep_range` becomes a busy-wait
  `udelay(6200)` in SLM-OS unless a sleep primitive is available.
- **The streaming/standby kick** (write `0x0100`=`0x01` then
  `0x00`) at the end of probe — this is what enables LP-11 on the
  D-PHY lanes so NVCSI can train against them.
- **Centred-crop computation**, if SLM-OS ever wants to support
  more than the one hard-coded mode. The math is in
  `imx219_set_pad_format()` lines 821-842.
- **Power-supply ordering invariant**. Linux comments
  (`imx219_supply_name[]` line 231) say "Supplies can be enabled
  in any order" — but Sony's datasheet specifies VDIG before VANA
  before VDDL is safest. The supplies are already on at boot (after
  UEFI; also seen after the removed kexec boot), so this doesn't matter today, but if SLM-OS ever
  power-cycles the camera the order must be respected.

---

## Surprises / quirks worth remembering

- **Twelve "undocumented registers"** at `0x4540`-`0x479b` are
  required and Linux's only comment is `/* Undocumented registers */`.
  These are Sony-internal and there is no public datasheet entry
  for them. Removing any of them risks silently breaking image
  quality or stream stability. Treat them as opaque magic.
- **The streaming/standby kick at probe** is not in the datasheet
  excerpts visible in the driver — it is a workaround for the D-PHY
  refusing to enter LP-11 until the sensor has been told to stream
  at least once. Without this, the downstream NVCSI receiver will
  never see valid lane state and will time out on D-PHY calibration.
- **Pixel rate and link frequency are hard-coded in the driver**
  (182.4 Mpix/s, 456 MHz link freq for 2-lane). These are not
  programmed into the sensor — they are advertised to Linux's
  V4L2 layer for downstream rate negotiation. SLM-OS must encode
  them in the NVCSI driver's link-config, not in the IMX219 driver.
- **No separate fine-exposure register on this part** despite the
  plan doc's note about "coarse + fine if separate". `EXPOSURE`
  at `0x015a` is the only exposure register (16 bits, in lines).
  Sub-line exposure is not supported by IMX219.
- **`PPL` (pixel-per-line) is fixed at 3448** for all modes. The
  driver comment at line 864 says "Currently PPL is fixed to
  IMX219_PPL_DEFAULT, so hblank depends on mode->width only". So
  HTS is a constant the SLM-OS driver can hard-code, not derive.
- **Bayer order shifts with flip**: the `imx219_mbus_formats[]`
  array is structured 4-deep specifically to encode the Bayer
  permutations under H/V flip. SLM-OS hard-codes ORIENTATION=0
  and gets SRGGB10, but if anyone ever turns on flip the
  consumer (MNIST input pipeline) needs to know the Bayer order
  changed.
- **Pixel array vs native size mismatch**: the sensor pixel array
  is 3280x2464, but the "native" size advertised to userspace is
  3296x2480 — there are 8-pixel-wide black borders on every side
  used for OB (optical black) clamp. The crop registers are
  measured **relative to the pixel array (8,8)**, not the native
  origin (0,0). The bring-up math in this doc assumes that
  convention.

---

## SLM-OS driver (as built)

The sections above are the Linux reference read the driver was written
from. This part records what SLM-OS does. The code is in
`kernel/drivers/i2c/` (`i2c_tegra.c` init, `i2c_tegra_xfer.c` transfer
engine, `i2c_tegra_cold.c` cold bring-up), `kernel/drivers/camera/imx219.c`
(sensor and capture ops), `kernel/drivers/camera/imx219_session.c`
(session state machine) and `kernel/src/camera.c` (`camera_open`). It
was built in these steps: first light in PR #813, the
`camera_open("imx219-0")` backend in PR #814, the Lua demo in PR #818,
runtime gain and exposure in PR #827, flat-field and the cached RCE
session in PR #836, and UEFI-direct support in #1235.

### cam_i2c is I2C3

The camera connectors (J17/J20, behind the `cam_i2cmux` GPIO mux) sit
on the controller at `0x03180000`, DT label `cam_i2c`, Linux alias
`i2c2`. That controller is the **I2C3** instance: tegra234.dtsi
(`i2c@3180000`) gives it `TEGRA234_CLK_I2C3` with parent
`TEGRA234_CLK_PLLP_OUT0`, and `TEGRA234_RESET_I2C3`, and its pads
(`CAM_I2C_SCL_PP2` / `CAM_I2C_SDA_PP3`) select function I2C3. Until #1235,
`tegra_i2c_cam_bus` used I2C2's ids (clock 49, reset 29), which
belong to the controller at `0x0c240000`. That worked after kexec only
because Linux had left I2C3 clocked. After a UEFI-direct boot BPMP
reports the I2C3 clock off, and the first register access to the
controller stopped the board ("Unhandled Exception in EL3", or a TF-A
RAS error in IOB with `ADDR = 0x8000000003180040`).

### Tegra HSI2C: T194/T234 register set vs T210 (April 2026)

Live debugging of the CHIP_ID readback turned up a non-obvious
register-set difference between the Tegra210-era and Tegra194/234
HSI2C controllers. The original SLM-OS port mirrored Tegra210 — and
that's why CHIP_ID reads completed with `PACKET_XFER_COMPLETE` set
but `RX_FIFO` empty (rc=-5). Pinned regression is in
`kernel/tests/test_camera.c` (`I2C_T194_*` constants); cross-
checked against `~/slmos-ref/linux/linux-i2c-tegra.c` `tegra194_i2c_hw`.

What changed on T194/T234:

- **Master FIFO interface moved.** Legacy `FIFO_CONTROL`/`FIFO_STATUS`
  at `0x05C`/`0x060` still exist but are unused — the controller now
  reads `MST_FIFO_CONTROL`/`MST_FIFO_STATUS` at `0x0B4`/`0x0B8`.
  Polling RX count from the legacy view returns 0 even when the
  slave responded.
- **Mandatory CONFIG_LOAD.** Writes to `I2C_CNFG`, `I2C_CLK_DIVISOR`,
  and `I2C_INTERFACE_TIMING_*` land in staging registers and don't
  take effect until a write of `MSTR_CONFIG_LOAD` (bit 0) to
  `I2C_CONFIG_LOAD` at `0x08C` and poll until it self-clears.
  Skipping this leaves the bus-timing FSM running on whatever
  Linux (or the chip default) had loaded — packets complete but
  the RX path captures nothing.
- **Different std-mode timing.** Tegra210 uses `clk_divisor_std_mode = 0x19`
  with `tlow=4`, `thigh=2`. Tegra194/234 needs `0x4F` with
  `tlow=8`, `thigh=7`, programmed into `I2C_INTERFACE_TIMING_0`
  (`0x094`). The interface-timing register *must* be written
  explicitly — chip default is 0 which is an invalid bus-timing
  config.

Symptom signature when this is wrong (preserve for future Tegra
bring-up): `imx219` shell command logs `chip_id read rc=-5`, the
diagnostic dump shows `INT_STATUS` with bit 1 (TX_FIFO_DATA_REQ)
stuck on, `MST_FIFO_STATUS = 0x00800080` (RX count 0, TX 8 free),
and `RX_FIFO` reads back 0x02 (residual or bus capacitance, not
real data). All four signals together = "controller is alive but
running on wrong timing config."

### Bring-up order

**At boot** (`main.c`, right after `bpmp_init`):
`tegra_i2c_cam_boot_hook(bpmp_rc)`. Without BPMP it does nothing;
otherwise (every Jetson boot, which is UEFI-direct only since ADR 0018)
it runs `tegra_i2c_cold_run()` through `tegra_i2c_cam_boot_hook_ops`.
(On the removed kexec path it did nothing, because a cold run would have
re-parented the clock and pulsed the reset under a controller Linux left
running.)

1. `clk_set_parent(I2C3, PLLP_OUT0)`; the parent BPMP reports back
   must match.
2. `clk_set_rate(I2C3, 136 MHz)`; a granted rate more than 1% off is
   refused, because the 100 kHz bus timing (divisor 0x4F) depends on
   it. The rate is set before the enable, so the controller never runs
   on a rate UEFI left.
3. `clk_enable`, then `CMD_CLK_IS_ENABLED` must read on.
4. Reset pulse (`reset_module`), or a plain deassert if BPMP refuses
   the pulse. Linux also pulses the reset with the clock running.
5. `tegra_i2c_init`, the first controller register access.

Steps 1-4 are BPMP calls, so a refusal leaves the controller untouched
and its WARN says so (`controller left unpowered, no MMIO touched`).
A failure at the same step as the previous failure (with no success in
between) does not WARN again, whatever BPMP's rc; a failure at another
step, or any failure after the controller registers were written,
WARNs. On success the boot log shows:

```
cam_i2c cold: I2C3 parent=102 rate=136000000 Hz, clock on, reset pulsed, controller programmed
```

The sequence reaches BPMP and the controller only through a
`struct tegra_i2c_cold_ops`. The QEMU suite runs it against a mock and
pins the real table and the boot-source decision. `make
check-cam-i2c-cold-order` checks that the sequence uses only `ops`, and
that `main.c` and `imx219.c` call the right entry points.

**Sensor power-on** (`imx219_power_on`, from the `imx219` shell command
and from any capture whose plan needs it, see below):

1. XCLK: extperiph1 set to 24 MHz, then enabled. BPMP reports it off
   after a UEFI-direct boot (also seen after the removed kexec boot and
   under idle Linux, 51 MHz there), so SLM-OS sets it.
2. PH.06 (`cam_reset`) and PCC.03 (`cam_i2cmux_sel`) pinmux forced to
   GPIO mode; the mux set to connector A.
3. XCLR low for 20 µs, then high. After UEFI PH.06 comes out of SFIO
   mode at an unknown level, so the low phase gives the sensor a clean
   edge (the removed kexec path found it low, left so by Linux).
4. Wait 6.2 ms (t4 + t5).
5. cam_i2c, if it is not powered yet: `tegra_i2c_cam_bring_up()` runs
   the cold sequence above (on the removed kexec path it ran
   `tegra_i2c_init` alone). A powered bus is not re-initialised here;
   `slm.camera.imx219_session_reset()` marks it unpowered
   (`imx219_cam_bus_reset`), so the next power-on or capture
   reprograms a controller that faulted mid-session.
6. CHIP_ID must read 0x0219.
7. LP-11 kick: MODE_SELECT 1 then 0, 110 µs each (step 8 of the Linux
   sequence above). The sensor is left in standby.

`cam_pwr` (PH.03) is not driven: Linux keeps it low even while
streaming on this carrier, and driving it high did not change the
no-SOF symptom of #518. The camera rails are on without any SLM-OS
action after a UEFI-direct boot (also seen after the removed kexec boot).

**A capture** (`imx219_capture_one_frame`, behind
`camera_open("imx219-0")`, all under the session lock):

1. The cam_i2c bus check (`imx219_cam_bus_check`): an unpowered bus is
   brought up as in power-on step 5, or the capture is refused, before
   anything touches RCE.
2. `camrtc_capture_init` (RCE HSP/IVC; a no-op once up).
3. The steps the session plan needs: power-on; RCE open
   (`PHY_STREAM_OPEN`, `CSI_SET_CONFIG`, `CHANNEL_SETUP` on NVCSI port
   B); mode-init (common table, lane mode, 1640x1232 binning table,
   VTS, then the runtime gain and exposure); stream-on
   (MODE_SELECT=1); a 50 ms settle.
4. `CAPTURE_REQUEST` in slot 0 with the channel's next sequence number,
   then a wait for `CAPTURE_STATUS_IND`.

### The bus guard

A bus counts as powered only once `tegra_i2c_init` has succeeded on it
(`struct tegra_i2c_bus.powered`, read with `tegra_i2c_bus_is_powered`).
Nothing may touch cam_i2c MMIO before that.

- **One guard, at the bus.** `i2c_bus_acquire()`
  (`kernel/drivers/i2c/i2c_tegra_xfer.c`) is the only way into the
  transfer engine. `tegra_i2c_write_reg16`, `tegra_i2c_write_reg16_val16`,
  `tegra_i2c_read_reg16` and `tegra_i2c_dump_status` all take it before
  their first register access. An unpowered bus returns
  `TEGRA_I2C_ERR_NOT_POWERED` (-6) with no MMIO. The check is made under
  the bus lock (`spin_lock_irqsave`), the same lock `tegra_i2c_init`
  sets the flag under. Its WARN prints once per bus, after the lock is
  released, so nothing is printed with IRQs masked.
- **Codes end to end.**

  | Layer | Not powered | Reached but wedged |
  |---|---|---|
  | `tegra_i2c_*` transfer functions | -6 `TEGRA_I2C_ERR_NOT_POWERED` | `tegra_i2c_init` -4 (FIFO flush or CONFIG_LOAD timeout) |
  | `imx219_*` | -6 `IMX219_ERR_NOT_POWERED` | -7 `IMX219_ERR_BUS_WEDGED` |
  | `camera_open`, `slm.camera.open` / `capture` | -4 `CAMERA_ERR_NOT_POWERED` (`slm.camera.ERR_NOT_POWERED`) | -3 (capture failed) |
  | `slm.camera.imx219_set_*` | 0 while the sensor is not streaming (value staged); while streaming, the funnel/I2C rc (-6 `slm.camera.IMX219_ERR_NOT_POWERED` or an I2C error); -103 on recursion | not returned (no bus bring-up) |

  `tegra_i2c_init`'s -1..-3 (bad argument, BPMP clock or reset failure)
  and the cold run's BPMP refusals all happen before any controller
  MMIO, so they map to "not powered". Only -4 comes after the registers
  were written.
- **Wedged is sticky.** After a -7, later calls return -7 without
  re-running the init (up to 1 s of polling with IRQs off) until
  `slm.camera.imx219_session_reset()` clears it. `csidiag` then reports
  "controller wedged" instead of decoding a stale descriptor.
- **The shell.** `csidiag` and `imx219` print `imx219: cam_i2c not
  powered`, and `csidiag`'s unconditional stream-off is refused without
  MMIO. A capture refused by the guard never starts RCE.
- **Tested on QEMU.** The transfer engine and the imx219 register
  functions are built on every platform. `kernel/tests/test_camera.c`
  points a bus at a RAM register file and counts accesses through
  `tegra_i2c_test_mmio_accesses` (test kernels only), so removing the
  guard fails named tests instead of stopping a board. Other tests pin
  that a powered bus is never refused, and the wedged transition and
  its Lua reset.
- **`tegra_i2c_init` is not guarded.** It writes the controller
  registers to program it, so it cannot wait for `powered`. After a
  UEFI-direct boot it must only be reached through the cold run, which
  calls it last. `make check-cam-i2c-cold-order` checks that the cold
  sequence reaches it only through its ops table and that
  `imx219_power_on` does not call it directly; other callers are not
  checked.

`camstate` prints the camera clocks (I2C2, I2C3, extperiph1, VI,
VI_CONST, NVCSI, NVCSILP, the three RCE clocks) and the VI/ISPA power
domains from BPMP queries only. It reads no camera MMIO, so it is safe
before the camera blocks are powered. MRQ_RESET has no state query, so reset lines are
not shown. On jetson-nano-1 it showed I2C3 off after UEFI-direct (and on
after the removed kexec boot), and extperiph1, VI, NVCSI, NVCSILP and both power domains
off after UEFI-direct (also after the removed kexec boot and under idle Linux).

### Session state and locking

PR #836 cached the capture session so that `CHANNEL_SETUP` runs once:
the RCE VI channel pool has no release and runs out after about 35
setups. `imx219_session_close` (Lua `imx219_session_reset`) only forgets
the channel, which then leaks until a power cycle. PR #836's single
"session open" flag stood both for "the channel exists" and for "the
sensor is streaming". Two callers put the sensor in standby without
clearing it: `csidiag` (stream-off at its end) and the `imx219` command
(the LP-11 kick, MODE_SELECT 1->0). The next capture skipped sensor
bring-up and timed out after the 1.5 s frame-start timeout:

```
status=14 (FALCON_ERROR) err_data=0x1
notify_bits=0x400002000000 = FRAME_START_TIMEOUT (bit 25) | CHANSEL_NO_MATCH (bit 46)
```

This was reproduced on jetson-nano-1 after a UEFI-direct boot, with
`csidiag` run twice and with `imx219` followed by a Lua capture.
Closing the session first made the next capture succeed, which
isolated the cause to the skipped sensor restart. The hardware
evidence for the fix covers the `csidiag` case (the first Lua capture
after it ran plan=2, a restream on the open channel); the `imx219`
then capture case is covered by the QEMU session runner tests.

`struct imx219_session` (`kernel/include/imx219_session.h`) now keeps
`channel_open` and `sensor` (OFF, STANDBY, STREAMING) apart, plus the
per-channel `capture_seq`, which RCE wants rising. `imx219_session_plan()`
picks one of four plans:

| Channel | Sensor | Plan | Steps before `CAPTURE_REQUEST` |
|---|---|---|---|
| closed | any | `FULL_BRINGUP` | power-on, RCE open, mode-init, stream-on |
| open | OFF | `POWER_AND_STREAM` | power-on, mode-init, stream-on |
| open | STANDBY | `RESTREAM` | mode-init, stream-on |
| open | STREAMING | `CAPTURE_ONLY` | none; no sensor-side I2C |

`imx219_session_capture_locked` runs the plan over an ops table
(`struct imx219_session_ops`) that `imx219.c` fills with its real steps,
so the QEMU suite drives the step selection with fake ops. A failed step
leaves the state so the next call retries from it: a failed power-on
leaves the sensor OFF, a failed RCE open leaves the channel closed, and
a failed mode-init or stream-on leaves the sensor in standby on the open
channel, with no second `CHANNEL_SETUP`. A capture that ends with no
frame (status != SUCCESS or no STATUS_IND) marks the stream stopped, so
the next capture restarts it. The gain and exposure setters write the
sensor only when it is streaming; otherwise the next mode-init applies
the staged values. `csidiag` reads the capture status through the locked
accessor. Its `frame_id` is the sensor's 8-bit frame counter, so it
counts frames since streaming last started (2 right after a restart,
more after a Lua session left the sensor streaming).

**Locking.** The session carries a sleeping, priority-inheriting
`pi_mutex`, because the callers really are concurrent: `csidiag`,
`imx219` and plain `lua` are not serialized by the shell dispatcher,
telnet and SSH shells run in their own tasks, and `slm.camera.open` /
`capture` / `bayer_stats` are in the non-admin Lua library. A capture
can hold the lock for up to about 2 s waiting on RCE, so the lock cannot
be an IRQs-off spinlock. The bus check runs under it as the capture's
first step, so a bus bring-up never races another task's capture or
sensor write. `imx219_cam_bus_ensure_powered` takes the session lock;
the capture path uses `imx219_cam_bus_check` under its own lock.

Every public `imx219_*` function is a thin wrapper: take the lock, call
one static helper, unlock, return the helper's value. The helpers expect
the lock held, never take it and never call a public function. The
exceptions are the three bus-level functions `imx219_cam_bus_rc_from_init`,
`imx219_cam_bus_is_wedged` and `imx219_cam_bus_note_boot_bring_up`: they take
no lock and touch only the bus and its wedged flag. `make
check-imx219-session` enforces the shape and pins the bring-up callers
within `imx219.c`: `tegra_i2c_cam_bring_up` is reached only from
`imx219_cam_bus_bring_up` (called only by `imx219_cam_bus_check`) and
`imx219_power_on_hw`. The session-lock fix for the bus bring-up
(`afa36cb5`) is verified by QEMU and the host checks only; the hardware
evidence predates it (`6c8b7dba`).
`pi_mutex` has no recursion check, so `imx219_session_lock` refuses
(one WARN, `IMX219_SESS_ERR_RECURSIVE`) when the calling task already
holds the lock, instead of hanging it. `pi_mutex` has no owner-death
recovery either: a task killed while holding the lock leaves the camera
locked, and every later camera call blocks until reboot.

`camera_last_frame` (behind `bayer_stats`) is not under the session
lock: a capture in another task can overwrite the pixels while the
statistics are computed, which costs a mixed frame, never a stray
access (the buffer is a fixed carveout).

### The register-write funnel

Every IMX219 register write goes through one funnel,
`imx219_session_write_table` (driver side: `imx219_write_table`, and the
single I2C writer `imx219_i2c_write_reg`), and the funnel reports each
write to the session itself. Before writing anything, it refuses a table
with:

- a width other than 1 or 2 bytes;
- a 1-byte entry whose value does not fit in a byte;
- a 2-byte entry at 0x0100 or 0x00FF, either of which would put a byte
  other than the entry's value in MODE_SELECT.

So the byte written to MODE_SELECT (0x0100) is exactly the entry's
value: 0x01 is a stream start once the write succeeded, and any other
byte is a stop. A write that touches SW_RESET (0x0103 itself, or a
2-byte write at 0x0102) is a stop too, whether or not it succeeded. The
session state is then right however a register table is declared.
Stream start and stop (`imx219_mode_select_write`) is a one-entry table.
Mode-init's stream-off comes from `imx219_common_regs[0]`
(MODE_SELECT=0) through the same funnel, and the capture runner also
marks the stop before mode-init in its own platform-independent state.
`make check-imx219-session` keeps every write on the funnel and checks
the wrapper shape, including the refusal value each wrapper returns.

### Metrics

`lua-admin /mnt/files/camera_metrics.lua [N] [camera] [reopen] [zeros]`
(`scripts/camera_metrics.lua`, #1235) prints `metrics <kind> key=value`
rows:

- N back-to-back captures: status, err_data, notify_bits, frame_id,
  SOF/EOF in ns and wall time, then a per-phase summary. frame_id is the
  sensor's 8-bit counter, so "monotonic" is judged modulo 256.
- Per-Bayer-channel mean, variance and 16-bin histogram over 10 frames,
  plus the standard deviation of the per-frame means
  (`slm.camera.bayer_stats`, computed in C on the last frame without a
  second capture).
- The gain/exposure response over the `camera_sweep.lua` grid, plus
  E=400/800/1600 at A=232 D=0x0200. Each setting is written live, and
  the first frame after it is reported separately.
- The MNIST argmax and logits.
- `metrics end`, which counts every capture the script made.

The close/re-open phase is opt-in (`reopen`) because each re-open leaks
an RCE channel. `zeros` adds, per Bayer frame and channel, the count,
distinct rows and row/column range of zero samples, to tell a VI or
packer artefact (whole rows, a band) from sensor pixels.
`slm.camera.imx219_capture_status()` returns the raw capture status of
the last request; `docs/lua.md` lists the fields.

Measured after a UEFI-direct boot (jetson-nano-1, `6c8b7dba`, lab
lights off): 57/57 captures, 20/20 back-to-back and 5/5 after a re-open,
every capture ok, status 1 on all 25 timed captures, frame_id monotonic, SOF to EOF 23.279 ms with a
standard deviation of 38 ns, SOF spacing 66.65 ms, about 53 ms wall time
per capture. In the dark the frame means sit at the 64-count black-level
pedestal, so that run does not show the gain/exposure response.

On a lit grey card (`31c64b4d`, two boots) the same counts hold, and the
sweep shows the response: green mean 366 / 658 / 914 at A=192 with D
0x100 / 0x200 / 0x400, 793 / 940 / 965 at A=232 (compressing near the
1023 clip), and 460 / 790 / 940 at A=232 D=0x200 with E 400 / 800 /
1600. `first_green_mean` shows that the first frame after a setter still
carries the previous setting, so the script measures the second.

**Zero samples (open, #1298).** In each of the 10 frames, the Gb and B
channels (the odd sensor rows) hold 3,696 zero samples each: 12 per row
on 308 rows between rows 3 and 1231, in a right-edge band at columns
1616-1638 (Gb) and 1617-1639 (B). R and Gr have none. The frame is 1640
columns wide, so the band is the last 24 columns. It is the same on a
lit scene, so these are real zeros, not dark samples. The cause (sensor,
VI, or the T_R16 packing) is not established. The MNIST preprocess samples a
centred crop that does not reach those columns.

---

## Open questions

Questions 1, 2, 3 and 6 have been answered by the hardware work; the
answers follow each one.

1. Does the Jetson Orin Nano dev kit's CSI carrier auto-enable VANA
   (2.8V), VDIG (1.8V), and VDDL (1.2V) regulators at board power-on,
   or do they require an explicit Linux regulator-fixed enable that
   SLM-OS must mirror? Linux uses `regulator_bulk_enable` here, but
   if the regulators are board-strapped "always on" then the inherit-
   from-Linux model is safe even after kexec.
   *Answered:* on. Linux keeps `cam_pwr` (PH.03) low even while
   streaming, and capture works after a UEFI-direct boot with no
   regulator enable from anyone (#1235).

2. Which Tegra234 I2C controller instance is wired to the camera
   connector on the Orin Nano dev kit (CAM_I2C, GEN1_I2C, etc.), and
   what is its base MMIO address? The plan doc notes "n depends on
   which bus the camera connector uses; identify from DT" — but the
   carrier-board schematic page or the `tegra234-p3768-0000+p3767-*`
   device tree should make this concrete before SLM-OS writes the
   HSI2C base into a header.
   *Answered:* `cam_i2c` at `0x03180000`, the I2C3 instance (see
   "cam_i2c is I2C3"), shared by both connectors through
   `cam_i2cmux`.

3. Is the IMX219's XCLK (24 MHz) sourced from a Tegra234 PLL output
   that BPMP can enable/disable, or from a fixed crystal on the camera
   module itself? If BPMP-controlled, SLM-OS must hold the clock on;
   if module-local, no action is needed.
   *Answered:* BPMP-controlled (extperiph1). `imx219_power_on` sets it
   to 24 MHz and enables it; UEFI leaves it off.

4. Does the canonical SLM-OS license live in `LICENSE` / `COPYING` at
   the repo root (currently absent), or is it implicit-by-context?
   This needs to be resolved before SLM-OS can ship a derived register
   table that cites Linux as the cross-check reference.

5. The Linux driver's `imx219_check_hwcfg` insists on link-frequency
   == 456 MHz for 2-lane. Is that a hard sensor PLL constraint (i.e.
   no other 2-lane link rate is achievable with a 24 MHz xclk and the
   PLL_VT_MPY=57 / PLL_OP_MPY=114 values), or is it an arbitrary
   policy choice? SLM-OS needs the answer to pick downstream NVCSI
   D-PHY timing.

6. (Kexec boot; moot since ADR 0018.) After Linux kexec hands off to SLM-OS with the camera *not*
   currently streaming, is the sensor in software standby (mode 0) or
   fully off? If Linux runs `imx219_power_off` as part of teardown,
   XCLR is low and SLM-OS must drive it high then re-run the full
   bring-up. If Linux leaves it in software standby, SLM-OS skips
   steps 1-3 above and starts at the common-regs table. Determining
   which case applies requires either a kexec-time GPIO snapshot or
   an unconditional XCLR drive on the SLM-OS side.
   *Answered:* SLM-OS drives XCLR low then high and runs the full
   bring-up unconditionally (see "Bring-up order"), so the inherited
   state does not matter.
