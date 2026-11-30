/*
 * imx219_session.c — IMX219 capture-session state machine (#1235).
 * See kernel/include/imx219_session.h for why the RCE channel and the
 * sensor state are tracked separately.
 */

#include "imx219_session.h"

#include <stddef.h>

#include "debug.h"

static bool imx219_recursive_warned = false;

int imx219_session_lock(struct imx219_session *s)
{
    if (s == NULL) {
        return IMX219_SESS_ERR_ARGS;
    }
    if (pi_mutex_held_by_self(&s->lock)) {
        if (!__atomic_exchange_n(&imx219_recursive_warned, true, __ATOMIC_RELAXED)) {
            WARN("imx219: session lock taken again by its holder; refused "
                 "(a helper called a public imx219_* function)");
        }
        return IMX219_SESS_ERR_RECURSIVE;
    }
    pi_mutex_lock(&s->lock);
    return 0;
}

void imx219_session_unlock(struct imx219_session *s)
{
    if (s != NULL) {
        pi_mutex_unlock(&s->lock);
    }
}

int imx219_session_capture_locked(struct imx219_session *s,
                                  const struct imx219_session_ops *ops,
                                  void *ctx,
                                  enum imx219_capture_plan *plan_out)
{
    if (s == NULL || ops == NULL || ops->power_on == NULL
        || ops->rce_open == NULL || ops->mode_init == NULL
        || ops->stream_on == NULL || ops->capture == NULL) {
        return IMX219_SESS_ERR_ARGS;
    }
    if (!pi_mutex_held_by_self(&s->lock)) {
        return IMX219_SESS_ERR_NOT_LOCKED;
    }

    enum imx219_capture_plan plan = imx219_session_plan(s);
    if (plan_out != NULL) {
        *plan_out = plan;
    }
    int rc;

    /* Sensor power. Its LP-11 step (MODE_SELECT 1->0) parks the lanes
     * for NVCSI training and leaves the sensor in standby. */
    if (plan == IMX219_PLAN_FULL_BRINGUP
        || plan == IMX219_PLAN_POWER_AND_STREAM) {
        rc = ops->power_on(ctx);
        imx219_session_note_power_on(s, rc == 0);
        if (rc != 0) {
            return rc;
        }
    }

    /* RCE channel, once per session: the pool has no release. */
    if (plan == IMX219_PLAN_FULL_BRINGUP) {
        rc = ops->rce_open(ctx);
        if (rc != 0) {
            return rc;
        }
        /* Recorded before the sensor steps, so a failure below retries
         * on this channel instead of leaking another CHANNEL_SETUP. */
        imx219_session_note_channel_open(s);
    }

    /* Sensor mode-init + stream-on whenever the sensor isn't streaming.
     * Mode-init starts with MODE_SELECT=0, so it is safe from any state. */
    if (plan != IMX219_PLAN_CAPTURE_ONLY) {
        imx219_session_note_stream_off(s);
        rc = ops->mode_init(ctx);
        if (rc != 0) {
            return rc;
        }
        rc = ops->stream_on(ctx);
        imx219_session_note_stream_on(s, rc == 0);
        if (rc != 0) {
            return rc;
        }
        if (ops->settle != NULL) {
            ops->settle(ctx);
        }
    }

    rc = ops->capture(ctx, imx219_session_next_seq(s));
    if (rc == IMX219_CAPTURE_NO_FRAME) {
        /* No frame (status != SUCCESS or no STATUS_IND): the stream may
         * be dead. Restart it on the next call rather than wait on it
         * forever. */
        imx219_session_note_stream_off(s);
    }
    return rc;
}

enum imx219_capture_plan imx219_session_plan(const struct imx219_session *s)
{
    if (s == NULL || !s->channel_open) {
        return IMX219_PLAN_FULL_BRINGUP;
    }
    switch (s->sensor) {
    case IMX219_SENSOR_STREAMING:
        return IMX219_PLAN_CAPTURE_ONLY;
    case IMX219_SENSOR_STANDBY:
        return IMX219_PLAN_RESTREAM;
    case IMX219_SENSOR_OFF:
    default:
        return IMX219_PLAN_POWER_AND_STREAM;
    }
}

void imx219_session_note_power_on(struct imx219_session *s, bool ok)
{
    if (s == NULL) {
        return;
    }
    /* imx219_power_on ends with the LP-11 step (MODE_SELECT 1->0), so
     * a successful power-on always leaves the sensor in standby, even
     * if it was streaming before. A failed one leaves it unknown;
     * treat that as off so the next capture powers it on again. */
    s->sensor = ok ? IMX219_SENSOR_STANDBY : IMX219_SENSOR_OFF;
}

void imx219_session_note_power_off(struct imx219_session *s)
{
    if (s == NULL) {
        return;
    }
    s->sensor = IMX219_SENSOR_OFF;
}

void imx219_session_note_stream_on(struct imx219_session *s, bool ok)
{
    if (s == NULL) {
        return;
    }
    if (ok && s->sensor != IMX219_SENSOR_OFF) {
        s->sensor = IMX219_SENSOR_STREAMING;
    }
}

void imx219_session_note_stream_off(struct imx219_session *s)
{
    if (s == NULL) {
        return;
    }
    if (s->sensor == IMX219_SENSOR_STREAMING) {
        s->sensor = IMX219_SENSOR_STANDBY;
    }
}

void imx219_session_note_channel_open(struct imx219_session *s)
{
    if (s == NULL) {
        return;
    }
    s->channel_open = true;
    s->capture_seq  = 0u;
}

void imx219_session_note_close(struct imx219_session *s)
{
    if (s == NULL) {
        return;
    }
    s->channel_open = false;
    s->capture_seq  = 0u;
}

void imx219_session_note_reg_write(struct imx219_session *s, uint16_t reg,
                                   uint16_t val, uint8_t width, bool ok)
{
    if (s == NULL) {
        return;
    }
    /* A write that touches SW_RESET (0x0103) — one byte there, or a
     * 16-bit write at 0x0102 or 0x0103 — may reset the sensor to
     * standby, so it counts as a stop, attempted or successful. */
    if (reg == IMX219_REG_SW_RESET
        || (width == 2u && reg == IMX219_REG_SW_RESET - 1u)) {
        imx219_session_note_stream_off(s);
        return;
    }
    /* MODE_SELECT is only ever written as one byte (the funnel refuses
     * anything else), so `val` is the byte the sensor got. */
    if (reg != IMX219_REG_MODE_SELECT) {
        return;
    }
    if (val == IMX219_MODE_STREAMING) {
        imx219_session_note_stream_on(s, ok);
    } else {
        imx219_session_note_stream_off(s);
    }
}

int imx219_session_write_table(struct imx219_session *s,
                               const struct imx219_reg_seq *seq, size_t n,
                               imx219_reg_write_fn write, void *ctx,
                               size_t *failed_index)
{
    if (s == NULL || write == NULL || (seq == NULL && n > 0u)) {
        return IMX219_SESS_ERR_ARGS;
    }
    /* Validate the whole table before writing anything. MODE_SELECT may
     * only be written as one byte: a 16-bit write at 0x0100 puts the
     * value's high byte there, and one at 0x00FF its low byte, so the
     * byte the sensor gets in 0x0100 would not be the value reported
     * below. A 1-byte entry must hold a value that fits in the byte the
     * writer sends. Widths other than 1 or 2 bytes don't exist. */
    for (size_t i = 0; i < n; i++) {
        uint8_t w = seq[i].width;
        bool bad_width = (w != 1u && w != 2u)
                      || (w == 1u && seq[i].val > 0xFFu);
        bool wide_mode = (w == 2u && (seq[i].reg == IMX219_REG_MODE_SELECT
                                      || seq[i].reg == IMX219_REG_MODE_SELECT - 1u));
        if (bad_width || wide_mode) {
            if (failed_index != NULL) {
                *failed_index = i;
            }
            return IMX219_SESS_ERR_ARGS;
        }
    }
    for (size_t i = 0; i < n; i++) {
        int rc = write(ctx, seq[i].reg, seq[i].val, seq[i].width);
        imx219_session_note_reg_write(s, seq[i].reg, seq[i].val, seq[i].width,
                                      rc == 0);
        if (rc != 0) {
            if (failed_index != NULL) {
                *failed_index = i;
            }
            return rc;
        }
    }
    return 0;
}

uint32_t imx219_session_next_seq(struct imx219_session *s)
{
    if (s == NULL) {
        return 0u;
    }
    s->capture_seq++;
    return s->capture_seq;
}
