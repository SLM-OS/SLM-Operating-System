/*
 * imx219_session.h — IMX219 capture-session state machine (#1235).
 *
 * PR #836 cached the RCE capture session: CHANNEL_SETUP runs once and
 * later captures reuse the VI channel. It tracked a single flag
 * ("session open") that stood for two different facts at once: the
 * RCE channel exists, and the sensor is streaming. Anything that put
 * the sensor in standby while the channel stayed open — `csidiag`'s
 * stream-off at the end, the `imx219` shell command's LP-11 step
 * (MODE_SELECT 1->0) — left the flag set, so the next capture skipped
 * sensor bring-up and timed out waiting for a SOF:
 *
 *   status=14 (FALCON_ERROR) err_data=0x1
 *   notify_bits=0x400002000000 (FRAME_START_TIMEOUT | CHANSEL_NO_MATCH)
 *
 * This module keeps the two facts apart and runs the capture sequence
 * itself (imx219_session_capture_locked) over an ops table, so the
 * decision of which steps a capture needs lives in platform-independent
 * code the QEMU suite drives with fake ops (kernel/tests/test_camera.c).
 * kernel/drivers/camera/imx219.c owns the one live instance, supplies
 * the real ops (I2C, RCE), and reports every sensor-state change it
 * makes outside a capture (stream-off, power-on, ...).
 *
 * Locking: struct imx219_session carries a sleeping, priority-
 * inheriting mutex (pi_mutex). Every caller that reads or changes the
 * session, or talks to the sensor, holds it: a capture can block for
 * up to ~2 s on the RCE, so it must not be an IRQs-off spinlock. The
 * runner refuses to run unless the calling task holds the lock.
 * pi_mutex has no owner-death recovery: a task killed while it holds
 * the lock (scheduler_terminate_task mid-capture, for example) leaves
 * it held, and every later camera call from any task blocks for the
 * rest of the boot without a WARN. Recovery is a reboot.
 */

#ifndef SLMOS_IMX219_SESSION_H
#define SLMOS_IMX219_SESSION_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "imx219.h"     /* IMX219_REG_MODE_SELECT, IMX219_MODE_* */
#include "pi_mutex.h"

/* What the sensor is doing, as far as SLM-OS last told it. */
enum imx219_sensor_state {
    IMX219_SENSOR_OFF       = 0,  /* never powered, or reset asserted */
    IMX219_SENSOR_STANDBY   = 1,  /* powered, MODE_SELECT=0 */
    IMX219_SENSOR_STREAMING = 2,  /* MODE_SELECT=1 after mode-init */
};

/* What a capture has to do before CAPTURE_REQUEST. */
enum imx219_capture_plan {
    /* No RCE channel: power-on, RCE open (PHY_STREAM_OPEN,
     * CSI_SET_CONFIG, CHANNEL_SETUP), mode-init, stream-on. */
    IMX219_PLAN_FULL_BRINGUP     = 0,
    /* Channel open, sensor powered off: power-on, mode-init,
     * stream-on (no RCE calls). */
    IMX219_PLAN_POWER_AND_STREAM = 1,
    /* Channel open, sensor in standby: mode-init, stream-on. */
    IMX219_PLAN_RESTREAM         = 2,
    /* Channel open, sensor streaming: capture only. */
    IMX219_PLAN_CAPTURE_ONLY     = 3,
};

struct imx219_session {
    pi_mutex_t               lock;
    bool                     channel_open;
    enum imx219_sensor_state sensor;
    /* Per-channel capture_descriptor.sequence; RCE wants it to rise
     * monotonically per channel, so it resets only with the channel. */
    uint32_t                 capture_seq;
};

#define IMX219_SESSION_INIT                                     \
    { .lock = PI_MUTEX_INIT, .channel_open = false,             \
      .sensor = IMX219_SENSOR_OFF, .capture_seq = 0u }

/*
 * Steps of a capture, supplied by the driver (or a QEMU fake). Each
 * returns 0 on success or a negative rc. `capture` builds the
 * descriptor with sequence `seq`, fires CAPTURE_REQUEST and decodes the
 * result: 0 = frame in the buffer, IMX219_CAPTURE_NO_FRAME = the request
 * completed or timed out without a frame (status != SUCCESS, or no
 * STATUS_IND), any other negative = an error before the request went out.
 * `settle` (may be NULL) waits for PLL lock after stream-on.
 */
#define IMX219_CAPTURE_NO_FRAME (-100)

struct imx219_session_ops {
    int  (*power_on)(void *ctx);
    int  (*rce_open)(void *ctx);
    int  (*mode_init)(void *ctx);
    int  (*stream_on)(void *ctx);
    void (*settle)(void *ctx);
    int  (*capture)(void *ctx, uint32_t seq);
};

/* imx219_session_capture_locked() return codes besides 0 / step rcs. */
#define IMX219_SESS_ERR_NOT_LOCKED (-101)
#define IMX219_SESS_ERR_ARGS       (-102)
/* imx219_session_lock() refused: the calling task already holds the
 * lock (a helper called a public, locking function). pi_mutex has no
 * recursion check, so taking it again would hang that task forever. */
#define IMX219_SESS_ERR_RECURSIVE  (-103)

/*
 * Take the session lock. Returns 0, or IMX219_SESS_ERR_RECURSIVE (with
 * one WARN per boot) if the calling task already holds it; the caller
 * must then return an error without touching the session or unlocking.
 * IMX219_SESS_ERR_ARGS for NULL.
 */
int  imx219_session_lock(struct imx219_session *s);
void imx219_session_unlock(struct imx219_session *s);

/*
 * Run one capture: work out the plan from the session state, run the
 * steps it needs through `ops`, record each transition, and capture.
 * The caller must hold s->lock (IMX219_SESS_ERR_NOT_LOCKED otherwise,
 * with nothing run). A step failure returns that step's rc and leaves
 * the state so the next call retries from the failed step: a failed
 * power-on leaves the sensor OFF, a failed RCE open leaves the channel
 * closed, a failed mode-init / stream-on leaves the sensor in standby
 * on the open channel (no second CHANNEL_SETUP). A capture that ends
 * with IMX219_CAPTURE_NO_FRAME marks the sensor as stopped, so the next
 * call restarts streaming instead of waiting on the same dead stream.
 * `plan_out` (may be NULL) receives the plan that ran.
 */
int imx219_session_capture_locked(struct imx219_session *s,
                                  const struct imx219_session_ops *ops,
                                  void *ctx,
                                  enum imx219_capture_plan *plan_out);

enum imx219_capture_plan imx219_session_plan(const struct imx219_session *s);

/* Sensor-side transitions. `ok` is the I2C result of the step. */
void imx219_session_note_power_on(struct imx219_session *s, bool ok);
void imx219_session_note_power_off(struct imx219_session *s);
void imx219_session_note_stream_on(struct imx219_session *s, bool ok);
/* Any attempt to stop streaming, successful or not, counts as a stop:
 * a failed MODE_SELECT=0 write leaves the sensor in an unknown state,
 * and the restart path (mode-init starts with MODE_SELECT=0) is safe
 * from either. */
void imx219_session_note_stream_off(struct imx219_session *s);

/* RCE-side transitions. */
void imx219_session_note_channel_open(struct imx219_session *s);
void imx219_session_note_close(struct imx219_session *s);

/* Next capture_descriptor.sequence for the open channel (1, 2, ...). */
uint32_t imx219_session_next_seq(struct imx219_session *s);

/* ---- The register-write funnel (#1235) ----
 *
 * Every IMX219 register write in the driver goes through
 * imx219_session_write_table(), and the funnel itself reports MODE_SELECT
 * writes to the session. MODE_SELECT (0x0100) may only be written as one
 * byte: the funnel refuses, before writing anything, a table with a
 * 16-bit entry at 0x0100 or 0x00FF (either would land a different byte
 * in 0x0100), and any 1-byte entry whose value doesn't fit in a byte.
 * So the byte written to 0x0100 is exactly the entry's value, and it
 * decides: 0x01 (IMX219_MODE_STREAMING) is a stream start once the
 * write succeeded, any other byte a stop (whether or not the write went
 * through, see note_stream_off). A write touching SW_RESET (0x0103) is
 * a stop too, attempted or successful. The session state is then right
 * however a table is declared: sized, const-qualified, typedef'd, a
 * compound literal or a one-entry local.
 */
struct imx219_reg_seq {
    uint16_t reg;        /* 16-bit register address */
    uint16_t val;        /* up to 16-bit value */
    uint8_t  width;      /* 1 or 2 — bytes to write big-endian */
};

/* Writes one register; returns 0 or a negative rc. */
typedef int (*imx219_reg_write_fn)(void *ctx, uint16_t reg, uint16_t val,
                                   uint8_t width);

/* Report one register write (reg, val, width) with outcome `ok`. Only
 * MODE_SELECT and SW_RESET change the session: MODE_SELECT byte 0x01 is
 * a start once written, any other byte a stop; any write touching
 * SW_RESET (0x0103) is a stop, attempted or successful. */
void imx219_session_note_reg_write(struct imx219_session *s, uint16_t reg,
                                   uint16_t val, uint8_t width, bool ok);

/*
 * Write `n` entries in order through `write`, reporting each to the
 * session. Stops at the first failure and returns its rc, with its
 * index in *failed_index (may be NULL); returns 0 when all succeed.
 * IMX219_SESS_ERR_ARGS for NULL s/write, or NULL seq with n > 0, and,
 * with no write issued and the session unchanged, for a table holding
 * an entry of width other than 1 or 2, a 1-byte entry with a value above
 * 0xFF, or a width-2 entry at 0x0100 or 0x00FF (*failed_index names the
 * first such entry).
 */
int imx219_session_write_table(struct imx219_session *s,
                               const struct imx219_reg_seq *seq, size_t n,
                               imx219_reg_write_fn write, void *ctx,
                               size_t *failed_index);

#endif /* SLMOS_IMX219_SESSION_H */
