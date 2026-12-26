/*
 * imx219.h — IMX219 sensor driver (Jetson Orin Nano carrier).
 *
 * Wraps the existing HSI2C / GPIO / BPMP layers to bring the Sony
 * IMX219 image sensor up from a fully-off state. Today's surface is
 * the minimum needed for the #396 Hardware Task 2 verification gate:
 * power-on + CHIP_ID readback. Streaming, mode-table programming,
 * exposure / gain control all live in the next task.
 *
 * Power-up sequence (matches the L4T tegracam IMX219 driver order):
 *
 *   1. Enable XCLK source (TEGRA234_CLK_EXTPERIPH1 at 24 MHz) via BPMP.
 *   2. Force PH.06 (cam_reset) and PCC.03 (cam_i2cmux_sel) pinmux to
 *      GPIO mode — Linux's pinctrl framework does this transparently
 *      at boot; after a UEFI-direct boot SLM-OS sets it itself.
 *   3. Pre-position the cam_i2cmux selector (gpiochip1 CC.3) LOW so the
 *      bus routes to connector A. Linux's i2c-mux-gpio toggles this
 *      per-transaction; SLM-OS just nails it to channel-0.
 *   4. Drive cam_reset GPIO HIGH (release IMX219 from reset).
 *   5. Wait 6.2 ms (per IMX219 datasheet: max time from XCLR=HIGH to
 *      I²C ready).
 *   6. Bring the cam_i2c controller up through imx219_cam_bus_check
 *      (tegra_i2c_cam_bring_up: the cold run after a UEFI-direct
 *      boot, tegra_i2c_init on QEMU DIRECT), unless it is already powered.
 *   7. Read CHIP_ID at registers 0x0000+0x0001 over cam_i2c. Expect
 *      0x0219.
 *
 * Power-off reverses 4→1 (drive cam_reset LOW, then disable XCLK).
 * cam_pwr (PH.03) is intentionally NOT touched: live observation on
 * the Orin Nano dev kit showed Linux leaves PH.03 LOW even during
 * active streaming, so the camera rails are fed from a fixed
 * always-on regulator and PH.03 controls something else on this
 * carrier. Driving it would risk an unrelated side effect.
 *
 * Sensor power (imx219_power_on/off) and the capture pipeline are
 * Jetson-only (`PLATFORM_JETSON_ORIN_NANO`); other platforms get stubs
 * that return -1. The register-access functions (CHIP_ID, mode table,
 * gain/exposure, streaming on/off, session close) only talk to the
 * sensor through tegra_i2c_* and are built on every platform. They
 * return IMX219_ERR_NOT_POWERED when the cam_i2c bus is not powered,
 * which on QEMU is always.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

/*
 * Returned when the cam_i2c controller is not powered (tegra_i2c_init
 * has not succeeded on tegra_i2c_cam_bus), with no I2C MMIO done
 * (#1235). Equal to TEGRA_I2C_ERR_NOT_POWERED, so the register-access
 * functions below pass the bus refusal through unchanged; distinct from
 * every other imx219_* error code. camera_open maps it to
 * CAMERA_ERR_NOT_POWERED.
 */
#define IMX219_ERR_NOT_POWERED       (-6)

/*
 * Returned by imx219_cam_bus_check (and so by imx219_capture_one_frame
 * and imx219_cam_bus_ensure_powered) when tegra_i2c_init reached the cam_i2c
 * controller but its FIFO flush or CONFIG_LOAD timed out: clocked and
 * accessed, but wedged. A real failure, not a refusal; camera_open
 * maps it to -3.
 */
#define IMX219_ERR_BUS_WEDGED        (-7)

/* I²C slave address of the IMX219 on cam_i2c (default; the L4T
 * overlay confirms this for the J17/J20 connectors on the Orin Nano
 * carrier). The IMX219 datasheet allows an alternate 0x36 via the
 * SADDR pin but this carrier strapping uses 0x10. */
#define IMX219_I2C_ADDR              0x10u

/* CHIP_ID register pair and expected value. */
#define IMX219_REG_CHIP_ID_HI        0x0000u
#define IMX219_REG_CHIP_ID_LO        0x0001u
#define IMX219_CHIP_ID               0x0219u

/* MODE_SELECT controls software standby (0x00) vs streaming (0x01).
 * Per IMX219 datasheet §10. The transition from standby → streaming
 * takes effect on the next frame's sensor clock; expect ~33 ms of
 * settling at 30 fps before the first SOF appears on CSI-2. */
#define IMX219_REG_MODE_SELECT       0x0100u
#define IMX219_REG_SW_RESET          0x0103u   /* 0x01 = software reset */
#define IMX219_MODE_STANDBY          0x00u
#define IMX219_MODE_STREAMING        0x01u

/* Pixel array geometry (IMX219 datasheet §6.1).
 * Full active-pixel array is 3280×2464 starting at (8,8). */
#define IMX219_PIXEL_ARRAY_LEFT      8u
#define IMX219_PIXEL_ARRAY_TOP       8u
#define IMX219_PIXEL_ARRAY_WIDTH     3280u
#define IMX219_PIXEL_ARRAY_HEIGHT    2464u

/* Required external clock frequency. The PLL multipliers in
 * `imx219_common_regs` assume exactly 24 MHz at EXTPERIPH1. */
#define IMX219_XCLK_FREQ_HZ          24000000u

/* Binning mode register values for BINNING_MODE_H / BINNING_MODE_V. */
#define IMX219_BINNING_NONE          0x00u
#define IMX219_BINNING_X2            0x01u  /* 2× digital binning, RAW10 path */
#define IMX219_BINNING_X2_ANALOG     0x03u  /* 2× analog binning, RAW8 path */

/*
 * Power the sensor up through the full sequence described in the file
 * header, then force the CSI-2 D-PHY lanes into LP-11. Idempotent —
 * calling twice in a row is safe and runs the sequence each time
 * (BPMP clock_enable is itself idempotent; GPIOs are simply re-driven
 * to the same state).
 *
 * The trailing LP-11 force step writes MODE_SELECT=1 then MODE_SELECT=0
 * with 100-110 µs between (per L4T linux-imx219.c:1145-1162). Without
 * this, NVCSI's DPHY can't train its receivers — see issue #518 for
 * the failure mode it caused before this fix.
 *
 * Returns 0 on success, negative on error:
 *   -1  any prerequisite failed (see kprintf for the specific stage),
 *       including a cam_i2c bus that is not powered or is wedged
 *   -2  CHIP_ID readback failed (sensor not responding after power-up)
 *   -3  CHIP_ID mismatch (sensor responded but with wrong identity)
 *   -4  LP-11 force I²C write failed (sensor wedged after CHIP_ID OK;
 *       sensor state is undefined — caller must power-cycle before
 *       any subsequent use)
 *   IMX219_SESS_ERR_RECURSIVE (-103)  the caller already holds the
 *       session lock; nothing was done
 *
 * On success the caller may immediately issue `tegra_i2c_*` reads /
 * writes to `IMX219_I2C_ADDR` on `tegra_i2c_cam_bus`, and the sensor
 * is left in software standby (MODE_SELECT=0) with CSI-2 lanes in
 * LP-11.
 */
int imx219_power_on(void);

/*
 * Make sure the cam_i2c controller is powered before sensor I2C:
 * returns 0 at once if tegra_i2c_init already succeeded on
 * tegra_i2c_cam_bus. Otherwise, on a non-UEFI boot (QEMU DIRECT) it
 * runs tegra_i2c_init; after a UEFI-direct boot
 * the controller is unclocked and tegra_i2c_init alone would touch its
 * MMIO, so it is only reached through the cold bring-up that clocks the
 * controller first (tegra_i2c_cam_bring_up -> tegra_i2c_cold_run,
 * i2c_tegra_cold.c; #1235).
 *
 * Returns 0 when the bus is powered, IMX219_ERR_NOT_POWERED when the
 * bring-up was skipped or failed before any controller MMIO, and
 * IMX219_ERR_BUS_WEDGED when tegra_i2c_init reached the controller but
 * timed out (see imx219_cam_bus_rc_from_init). On QEMU it always
 * returns IMX219_ERR_NOT_POWERED.
 */
int imx219_cam_bus_ensure_powered(void);

/*
 * imx219_cam_bus_ensure_powered's mapping of a bring-up result
 * (`init_rc`, a tegra_i2c_init code or IMX219_ERR_NOT_POWERED for a
 * skipped bring-up) plus the bus's powered state afterwards:
 *   0 and powered                          → 0
 *   0 but not powered                      → IMX219_ERR_NOT_POWERED
 *   -4 (flush / CONFIG_LOAD timeout, MMIO done) → IMX219_ERR_BUS_WEDGED
 *   -1..-3, IMX219_ERR_NOT_POWERED (no MMIO)   → IMX219_ERR_NOT_POWERED
 * Pure; exposed for kernel/tests/test_camera.c.
 */
int imx219_cam_bus_rc_from_init(int init_rc, bool powered);

/*
 * True once a cam_i2c bring-up returned IMX219_ERR_BUS_WEDGED and the
 * bus is still not powered (a bus powered since then is not reported
 * wedged). The state is sticky: imx219_cam_bus_ensure_powered then returns
 * IMX219_ERR_BUS_WEDGED without re-running tegra_i2c_init (up to 1 s
 * of polling with IRQs off) until imx219_cam_bus_reset() is called,
 * which slm.camera.imx219_session_reset() does. A boot-time cold run
 * that timed out enters the same state (imx219_cam_bus_note_boot_bring_up).
 * csidiag checks it to report a wedged controller instead of a capture
 * failure.
 */
bool imx219_cam_bus_is_wedged(void);

/*
 * Record the boot hook's result (tegra_i2c_cam_boot_hook, main.c): a
 * cold run whose tegra_i2c_init timed out (-4) sets the wedged state,
 * so the first imx219 / capture / slm.camera.open does not repeat that
 * up-to-1 s IRQs-off poll. Other results change nothing. Takes no
 * session lock (boot, single CPU); touches only the wedged flag.
 */
void imx219_cam_bus_note_boot_bring_up(int hook_rc);

/*
 * Reset the cam_i2c bus state, under the session lock: clear the wedged
 * flag and mark the bus unpowered, so the next bus check brings the
 * controller up again (the cold run after UEFI, tegra_i2c_init on
 * QEMU DIRECT). The recovery for a controller that faults mid-session;
 * slm.camera.imx219_session_reset() calls it. Returns 0, or
 * IMX219_SESS_ERR_RECURSIVE when the caller already holds the lock.
 */
int imx219_cam_bus_reset(void);

#if defined(ENABLE_BOOT_TESTS)
/* Test kernels only. QEMU cannot produce a tegra_i2c_init -4, so:
 * set_cam_bus_wedged enters the wedged state directly and
 * clear_cam_bus_wedged leaves it (without touching the bus's powered
 * flag, as imx219_cam_bus_reset would); wedged_flag reads the raw flag
 * (without the powered check); override_bring_up_rc makes
 * the next ensure_powered bring-up return `rc` instead of calling the
 * UEFI arm or tegra_i2c_init (one-shot, 0 = no override). */
void imx219_test_set_cam_bus_wedged(void);
void imx219_test_clear_cam_bus_wedged(void);
bool imx219_test_cam_bus_wedged_flag(void);
void imx219_test_override_bring_up_rc(int rc);
#endif

/*
 * Power the sensor down: drive cam_reset LOW, then disable
 * extperiph1 XCLK. cam_pwr (PH.03) is intentionally NOT touched —
 * see the file-level comment above for the carrier-specific reason
 * (Linux leaves PH.03 LOW even during streaming, so the camera
 * rails are always-on and PH.03 controls something else).
 *
 * Best-effort: errors logged but ignored, so a partial failure
 * doesn't leave the sensor in a wedged state.
 */
void imx219_power_off(void);

/*
 * Shortcut: assume the sensor is already powered (a previous call to
 * imx219_power_on returned 0) and just read CHIP_ID. Used by the
 * `imx219` shell command for repeat probes without re-running the
 * full power-up sequence.
 *
 * Returns 0 on success, negative on I²C error (see
 * tegra_i2c_read_reg16's rc table; IMX219_ERR_NOT_POWERED when the bus
 * is not powered). On success *out_chip_id is set to the combined u16
 * value.
 */
int imx219_read_chip_id(uint16_t *out_chip_id);

/*
 * Apply the full register-bank init sequence for IMX219 binning
 * mode: 1640×1232 RAW10 @ 30 fps. Writes ~45 registers in three
 * groups (per L4T's `imx219_start_streaming` callback in
 * `~/slmos-ref/linux/linux-imx219.c:671`):
 *
 *   1. Common init (31 writes) — PLL clock table, undocumented
 *      tuning registers, frame-bank baseline. Registers in this
 *      block are sensor-mode-independent.
 *   2. Lane mode (1 write) — IMX219 on the Orin Nano dev kit
 *      uses 2 D-PHY lanes (CSI_LANE_MODE = 0x01).
 *   3. Mode-specific (12 writes) — crop window, binning factor,
 *      output dimensions, pixel format, OPPXCK divider for
 *      1640×1232 RAW10 binning mode.
 *
 * Caller must have:
 *   - Run `imx219_power_on()` so the sensor responds on I²C.
 *   - NOT yet called `imx219_streaming_enable()` — this routine
 *     leaves MODE_SELECT at 0 (standby); enable streaming
 *     separately with `imx219_streaming_enable()`.
 *
 * Total runtime: ~45 × ~100 µs = ~5 ms at 400 kHz I²C.
 *
 * Returns 0 on success, negative on the first failing I²C write
 * (see `tegra_i2c_write_reg16` for the rc table). Partial writes
 * leave the sensor in a half-configured state — caller should
 * power-cycle and retry on failure.
 */
int imx219_set_mode_binning_1640x1232(void);

/*
 * Write IMX219 MODE_SELECT (0x0100) to STREAMING (0x01). Sensor
 * starts emitting CSI-2 frames on the next sensor-clock boundary
 * (~33 ms at 30 fps). Caller must have already called
 * `imx219_power_on()` AND `imx219_set_mode_binning_1640x1232()`
 * successfully — without the mode-init the sensor stays in
 * default state and never produces a SOF (verified hardware
 * blocker on jetson-nano-1, PR #513). Call it only after set_mode:
 * the session then records STREAMING (#1235), so calling it on an
 * unconfigured sensor would make the next capture skip the mode-init it
 * needs. Nothing in the tree calls it today; the capture path starts
 * streaming through the session runner.
 *
 * Returns 0 on success, negative on I²C write error (see
 * `tegra_i2c_write_reg16` for the rc table).
 */
int imx219_streaming_enable(void);

/*
 * Write IMX219 MODE_SELECT (0x0100) to STANDBY (0x00). Use
 * before `imx219_power_off()` to stop CSI emission cleanly. Safe on
 * an open capture session: the session records the stop, and the
 * next imx219_capture_one_frame restarts streaming on the same RCE
 * channel (#1235).
 *
 * Returns 0 on success, negative on I²C write error;
 * IMX219_ERR_NOT_POWERED (no MMIO) when the cam_i2c bus is not powered,
 * which `csidiag` hits when camera_open was refused.
 */
int imx219_streaming_disable(void);

/* Forward declaration to avoid pulling camera.h into the IMX219
 * header. Defined in `kernel/include/camera.h`. */
struct camera_frame;

/*
 * Set the runtime ANALOG_GAIN (reg 0x0157, 8-bit) and DIGITAL_GAIN
 * (reg 0x0158, 16-bit) values. Stored in module-scope statics. When
 * the sensor is streaming on an open capture session, the new values
 * are pushed to the sensor over I²C immediately so the next capture
 * uses them; otherwise they're applied by the mode-init the next
 * capture runs before it starts streaming.
 *
 * ANALOG_GAIN encoding: register value n maps to gain factor
 * 256/(256-n). Useful values: 0 (1×), 192 (4×), 224 (8×), 232
 * (~10.67×, the IMX219 max).
 *
 * DIGITAL_GAIN is fixed-point: 0x0100 = 1.0×, 0x0200 = 2.0×,
 * 0x0400 = 4.0×. Caps at 0x0FFF per the datasheet.
 *
 * Returns 0 on success, or the I²C write rc when a live update
 * fails (IMX219_ERR_NOT_POWERED if the bus is not powered). While the
 * sensor is not streaming nothing is written, so this returns 0 on
 * every platform.
 */
int imx219_set_runtime_gain(uint8_t analog, uint16_t digital);

/* Read back the current runtime gain values. Either pointer may
 * be NULL to skip; both NULL is a no-op. */
void imx219_get_runtime_gain(uint8_t *analog_out, uint16_t *digital_out);

/*
 * Set the runtime EXPOSURE (reg 0x015a, 16-bit, in sensor lines).
 * Pushed live while the sensor is streaming, otherwise deferred to
 * the next mode-init (same model as the gain setters).
 * Useful range for 1640×1232 binning mode is 1..VTS-4 (VTS=1763).
 * Same return codes as imx219_set_runtime_gain. */
int imx219_set_runtime_exposure(uint16_t lines);

/* Read back the current runtime exposure (in lines). */
uint16_t imx219_get_runtime_exposure(void);

/*
 * Capture exactly one frame end-to-end and fill *out with a pointer
 * into the kernel-owned IMX219 frame-buffer carveout at
 * `CAMRTC_FRAME_BUFFER_PHYS`.
 *
 * Every call takes the session lock and first checks the cam_i2c bus
 * with imx219_cam_bus_check() under it; if the bus cannot be powered
 * it returns IMX219_ERR_NOT_POWERED (IMX219_ERR_BUS_WEDGED for a wedged
 * controller) before step 1, so neither I2C MMIO nor the RCE session
 * bring-up happens.
 *
 * The first call after boot (or after `imx219_session_close`) walks
 * the full bring-up pipeline:
 *
 *   1. camrtc_capture_init() to bring up the RCE HSP/IVC session
 *      (idempotent — returns immediately if already up).
 *   2. imx219_power_on() — XCLK + GPIOs + I²C + CHIP_ID +
 *      LP-11 force.
 *   3. CAPTURE_PHY_STREAM_OPEN_REQ on NVCSI_PORT_B.
 *   4. CAPTURE_CSI_STREAM_SET_CONFIG_REQ — D-PHY, 2 lanes,
 *      lp_bypass_mode=1, IMX219-A lane_polarity from the L4T DT.
 *   5. CAPTURE_CHANNEL_SETUP_REQ with EMBDATA enabled.
 *   6. imx219_set_mode_binning_1640x1232() + streaming_enable +
 *      ~50 ms PLL/AGC settle.
 *
 * Subsequent calls reuse the open VI channel and skip steps 3-5,
 * which avoids exhausting the small RCE channel pool (~35 channels
 * per power-on with no CHANNEL_RELEASE op available). Steps 2 and 6
 * depend on the sensor state (`imx219_session.h`, #1235): on a
 * streaming sensor both are skipped, because the LP-11 force at the
 * tail of power_on writes MODE_SELECT=1 then MODE_SELECT=0 and would
 * knock it into standby; on a sensor that something stopped
 * (`imx219_streaming_disable`, e.g. from csidiag, or the `imx219`
 * command's power_on) step 6 runs again, with step 2 first if the
 * sensor was powered off. Every call then:
 *
 *   7. Builds the per-frame descriptor (vi_channel_config +
 *      memoryinfo) in the next request slot with a monotonically-
 *      increasing sequence and fires CAPTURE_REQUEST_REQ. If an earlier
 *      capture's STATUS_IND is still owed, it first waits for that one,
 *      up to 3.5 s.
 *   8. Blocks up to 3.5 s on the STATUS_IND. On
 *      CAPTURE_STATUS_SUCCESS, populates `*out` and returns 0.
 *
 * On success `*out` is set to:
 *   data   = `camrtc_frame_buffer_iova()` (kernel-owned; pointer
 *            remains valid until the next call to
 *            `imx219_capture_one_frame`, which overwrites it).
 *   size   = width × height × 2  (T_R16, ~4 MB)
 *   width  = 1640
 *   height = 1232
 *   bayer  = CAMERA_BAYER_RGGB
 *   format = CAMERA_FORMAT_T_R16
 *
 * Returns 0 on success, IMX219_ERR_NOT_POWERED when the cam_i2c bus is
 * not powered (no I2C MMIO, no RCE bring-up), IMX219_ERR_BUS_WEDGED
 * when the controller was reached but timed out during init, -1 on
 * NULL `out` or any other failure, IMX219_SESS_ERR_RECURSIVE (-103)
 * when the caller already holds the session lock (errors logged via
 * `WARN(...)` along the way; see the file-level comment in
 * `kernel/drivers/camera/imx219.c` for the specific RCE status
 * codes that can fire). *out is only written on success.
 *
 * QEMU: the cam_i2c bus is never powered, so this returns
 * IMX219_ERR_NOT_POWERED.
 */
int imx219_capture_one_frame(struct camera_frame *out);

/*
 * Drop the cached capture session: stop streaming and forget the RCE
 * channel so the next imx219_capture_one_frame re-runs the full RCE
 * bring-up. Not needed to recover from a stream-off: the next
 * capture restarts streaming on the open channel by itself. The RCE-side VI channel currently leaks
 * (no CHANNEL_RELEASE / STREAM_CLOSE op wired up in
 * camrtc_capture); after roughly 35 closes-then-opens, RCE will
 * refuse the next CHANNEL_SETUP and capture wedges until the next
 * power-cycle. Useful for the case where a different sensor mode
 * or descriptor shape needs to be programmed; not useful as a
 * defensive "reset between captures" — that would just burn through
 * the channel pool faster.
 *
 * The stream-off write is best-effort: on an unpowered bus it is
 * refused (no MMIO) and the session is still marked closed.
 *
 * With or without an open session, this also halts the RCE-side VI channel
 * and forgets the replies RCE still owes to requests that timed out, that
 * to a capture only if RCE confirms the halt; otherwise captures stay
 * refused and the close can be repeated (camrtc_capture_session_reset).
 */
void imx219_session_close(void);

/* True if a capture session is currently open (i.e. the next
 * imx219_capture_one_frame will skip the RCE bring-up). */
bool imx219_session_is_open(void);

/* Defined in `kernel/include/camrtc_capture.h`. */
struct camrtc_capture_status;

/*
 * Copy the capture_status RCE wrote for the most recent
 * CAPTURE_REQUEST (successful or not): status, err_data, notify_bits,
 * frame_id, SOF/EOF timestamps (ns), stream, VC, flags. The
 * nvcsi_err_status member is not copied. Used by
 * scripts/camera_metrics.lua through slm.camera.imx219_capture_status
 * (#1235).
 *
 * Returns 0 on success, -1 on NULL, or if the most recent
 * imx219_capture_one_frame call failed before its CAPTURE_REQUEST got
 * a STATUS_IND (or none has run since boot). QEMU stub returns -1.
 */
int imx219_last_capture_status(struct camrtc_capture_status *out);
