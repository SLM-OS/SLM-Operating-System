/*
 * i2c_tegra_cold.c — cam_i2c cold bring-up after a UEFI-direct boot (#1235).
 *
 * UEFI leaves the camera I2C controller (I2C3, 0x03180000) unclocked;
 * after kexec Linux has left it running. The sequence follows Linux's
 * order for a Tegra I2C controller: the clock framework applies
 * assigned-clock-parents at probe, runtime resume enables the clocks,
 * tegra_i2c_init pulses the reset (reset_control_reset) and programs
 * the controller, then sets the div-clk rate. Here the rate is set
 * before the clock is enabled, so the controller never runs on a rate
 * UEFI left.
 *
 * tegra_i2c_cold_run and tegra_i2c_bring_up_ops reach BPMP and the
 * controller only through a struct tegra_i2c_cold_ops, and are built on
 * every platform, so the QEMU suite runs the real sequence against a
 * mock (test_camera.c). The real ops table and the cam_i2c entry
 * points are built on every platform too, so QEMU tests also pin the
 * table's wiring and the boot-source decision; off Jetson the BPMP
 * stubs make tegra_i2c_cam_cold / tegra_i2c_cam_bring_up refuse.
 * scripts/check-cam-i2c-cold-order.py checks that both functions use
 * `ops` only and that main.c / imx219.c call the right entry points.
 */

#include "i2c_tegra.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "boot_source.h"
#include "bpmp.h"
#include "debug.h"

/* A refused cold run WARNs once per distinct failure: the shell retries
 * it on every `imx219`, and the same reason need not be repeated, but a
 * later, different failure is reported, and a failure after the
 * controller registers were written always is. Written from the boot
 * path and from shell tasks, hence atomic. */
static int g_cam_cold_last_warned;   /* last key warned about, 0 = none */

/* Dedup key for "BPMP granted another rate": shares TEGRA_I2C_COLD_ERR_RATE
 * with a refused set_rate, so it needs a key of its own. */
#define COLD_WARN_KEY_RATE_MISMATCH 1000

static void cold_warn(int code, const char *what, int rc, bool mmio_touched)
{
    int prev = __atomic_exchange_n(&g_cam_cold_last_warned, code, __ATOMIC_ACQ_REL);
    if (prev == code && !mmio_touched) {
        return;
    }
    if (mmio_touched) {
        WARN("cam_i2c cold: %s (rc=%d) after clock on and reset released; "
             "controller registers were written, bus left unpowered", what, rc);
    } else {
        WARN("cam_i2c cold: %s (rc=%d); controller left unpowered, no MMIO touched",
             what, rc);
    }
}

static int cold_fail(struct tegra_i2c_cold_result *r, int code,
                     const char *what, int rc, bool mmio_touched)
{
    r->rc = code;
    cold_warn(code, what, rc, mmio_touched);
    return code;
}

/* True when BPMP's rate is within 1% of the one asked for. */
static bool rate_close(uint64_t got, uint64_t want)
{
    uint64_t diff = got > want ? got - want : want - got;
    return diff * 100u <= want;
}

int tegra_i2c_cold_run(const struct tegra_i2c_cold_ops *ops,
                       struct tegra_i2c_bus *bus,
                       struct tegra_i2c_cold_result *result)
{
    struct tegra_i2c_cold_result local;
    struct tegra_i2c_cold_result *r = result ? result : &local;
    *r = (struct tegra_i2c_cold_result){ .ran = true, .rc = 0 };

    if (ops == NULL || bus == NULL || bus->reset_id < 0) {
        r->rc = -1;
        return -1;
    }

    if (ops->bpmp_init() != 0) {
        return cold_fail(r, TEGRA_I2C_COLD_ERR_BPMP, "BPMP not available", -1, false);
    }

    uint32_t parent = 0;
    int rc = ops->clk_set_parent(bus->clk_id, bus->parent_clk_id, &parent);
    r->parent = parent;
    if (rc != 0 || parent != bus->parent_clk_id) {
        return cold_fail(r, TEGRA_I2C_COLD_ERR_PARENT, "clk_set_parent(PLLP_OUT0)",
                         rc != 0 ? rc : (int)parent, false);
    }

    uint64_t rate = 0;
    rc = ops->clk_set_rate(bus->clk_id, bus->clk_rate_hz, &rate);
    r->rate_hz = rate;
    if (rc != 0) {
        return cold_fail(r, TEGRA_I2C_COLD_ERR_RATE, "clk_set_rate", rc, false);
    }
    if (!rate_close(rate, bus->clk_rate_hz)) {
        r->rc = TEGRA_I2C_COLD_ERR_RATE;
        int prev = __atomic_exchange_n(&g_cam_cold_last_warned, COLD_WARN_KEY_RATE_MISMATCH,
                                       __ATOMIC_ACQ_REL);
        if (prev != COLD_WARN_KEY_RATE_MISMATCH) {
            WARN("cam_i2c cold: BPMP granted a %llu Hz div-clk, asked for %llu Hz "
                 "(the 100 kHz timing needs it within 1%%); controller left unpowered, "
                 "no MMIO touched",
                 (unsigned long long)rate, (unsigned long long)bus->clk_rate_hz);
        }
        return TEGRA_I2C_COLD_ERR_RATE;
    }

    rc = ops->clk_enable(bus->clk_id);
    if (rc != 0) {
        return cold_fail(r, TEGRA_I2C_COLD_ERR_ENABLE, "clk_enable", rc, false);
    }

    int on = 0;
    rc = ops->clk_is_enabled(bus->clk_id, &on);
    if (rc != 0 || on != 1) {
        return cold_fail(r, TEGRA_I2C_COLD_ERR_CLK_OFF,
                         "clock reads off after clk_enable", rc != 0 ? rc : on, false);
    }

    /* The reset pulse needs the clock running, as in Linux. If BPMP
     * refuses the pulse, a plain deassert still releases the reset. */
    int reset_rc = ops->reset_module((uint32_t)bus->reset_id);
    r->reset_pulsed = (reset_rc == 0);
    if (reset_rc != 0) {
        int deassert_rc = ops->reset_deassert((uint32_t)bus->reset_id);
        if (deassert_rc != 0) {
            return cold_fail(r, TEGRA_I2C_COLD_ERR_RESET, "reset pulse and deassert",
                             reset_rc, false);
        }
    }

    /* First controller register access. tegra_i2c_init's -1..-3 are
     * returned before any register is written (bad argument, BPMP clock
     * enable, BPMP reset deassert); only -4 (FIFO flush or CONFIG_LOAD
     * timeout) comes after the registers were written. */
    rc = ops->init(bus);
    if (rc != 0) {
        return cold_fail(r, rc, "controller programming (tegra_i2c_init) failed", rc,
                         rc == -4);
    }
    r->rc = 0;
    /* A success clears the dedup key, so the next failure always warns. */
    __atomic_store_n(&g_cam_cold_last_warned, 0, __ATOMIC_RELEASE);
    return 0;
}

int tegra_i2c_bring_up_ops(const struct tegra_i2c_cold_ops *ops,
                           struct tegra_i2c_bus *bus, bool uefi_boot,
                           struct tegra_i2c_cold_result *result)
{
    if (ops == NULL || bus == NULL) {
        return -1;
    }
    if (uefi_boot && !tegra_i2c_bus_is_powered(bus)) {
        return tegra_i2c_cold_run(ops, bus, result);
    }
    return ops->init(bus);
}

/*
 * The real ops and the cam_i2c entry points. Built on every platform so
 * QEMU tests check the table and the boot-source decision; off Jetson
 * the BPMP functions are stubs (set_rate reports 0 Hz and is_enabled
 * reads off), so a cold run refuses before tegra_i2c_init, and the
 * tegra_i2c_init stub touches nothing.
 */
static const struct tegra_i2c_cold_ops g_bpmp_cold_ops = {
    .bpmp_init      = bpmp_init,
    .clk_set_parent = bpmp_clk_set_parent,
    .clk_set_rate   = bpmp_clk_set_rate,
    .clk_enable     = bpmp_clk_enable,
    .clk_is_enabled = bpmp_clk_is_enabled,
    .reset_module   = bpmp_reset_module,
    .reset_deassert = bpmp_reset_deassert,
    .init           = tegra_i2c_init,
};

const struct tegra_i2c_cold_ops *tegra_i2c_cam_cold_ops(void)
{
    return &g_bpmp_cold_ops;
}

/* Last cold run, for the `imx219` shell command. Written by the boot
 * path and by any shell task whose `imx219` retries the cold run, with
 * no lock, so a read racing a write can return a torn mix of two runs.
 * It is a diagnostic only; nothing decides on it. */
static struct tegra_i2c_cold_result g_cam_cold_result;

static int cam_record(int rc, const struct tegra_i2c_cold_result *r)
{
    g_cam_cold_result = *r;
    if (rc == 0) {
        INFO("cam_i2c cold: I2C3 parent=%u rate=%llu Hz, clock on, reset %s, "
             "controller programmed",
             (unsigned)r->parent, (unsigned long long)r->rate_hz,
             r->reset_pulsed ? "pulsed" : "deasserted (pulse refused)");
    }
    return rc;
}

int tegra_i2c_cam_cold(void)
{
    struct tegra_i2c_cold_result r;
    int rc = tegra_i2c_cold_run(tegra_i2c_cam_cold_ops(), &tegra_i2c_cam_bus, &r);
    return cam_record(rc, &r);
}

int tegra_i2c_cam_bring_up(void)
{
    struct tegra_i2c_cold_result r = { .ran = false };
    int rc = tegra_i2c_bring_up_ops(tegra_i2c_cam_cold_ops(), &tegra_i2c_cam_bus,
                                    boot_source_is_uefi(), &r);
    if (r.ran) {
        (void)cam_record(rc, &r);
    }
    return rc;
}

int tegra_i2c_cam_boot_hook_ops(const struct tegra_i2c_cold_ops *ops,
                                struct tegra_i2c_bus *bus, int bpmp_rc, bool uefi_boot,
                                struct tegra_i2c_cold_result *result)
{
    /* After kexec Linux has left the controller clocked: a cold run would
     * re-parent and pulse the reset under it. Without BPMP there is
     * nothing to ask. Neither case touches BPMP or the controller. */
    if (bpmp_rc != 0 || !uefi_boot) {
        return TEGRA_I2C_CAM_HOOK_SKIPPED;
    }
    return tegra_i2c_cold_run(ops, bus, result);
}

int tegra_i2c_cam_boot_hook(int bpmp_rc)
{
    struct tegra_i2c_cold_result r = { .ran = false };
    int rc = tegra_i2c_cam_boot_hook_ops(tegra_i2c_cam_cold_ops(), &tegra_i2c_cam_bus,
                                         bpmp_rc, boot_source_is_uefi(), &r);
    if (r.ran) {
        (void)cam_record(rc, &r);
    }
    return rc;
}

void tegra_i2c_cam_cold_result(struct tegra_i2c_cold_result *out)
{
    if (out) {
        *out = g_cam_cold_result;
    }
}

void tegra_i2c_cam_cold_state_save(struct tegra_i2c_cold_state *out)
{
    if (out) {
        out->result = g_cam_cold_result;
        out->warn_key = __atomic_load_n(&g_cam_cold_last_warned, __ATOMIC_ACQUIRE);
    }
}

void tegra_i2c_cam_cold_state_restore(const struct tegra_i2c_cold_state *in)
{
    if (in) {
        g_cam_cold_result = in->result;
        __atomic_store_n(&g_cam_cold_last_warned, in->warn_key, __ATOMIC_RELEASE);
    }
}
