/*
 * i2c_tegra.h — Tegra234 HSI2C controller driver (polled).
 *
 * Minimal API for IMX219 sensor bring-up. Polled-only, no IRQ, no DMA,
 * single-master. Supports only what the camera path needs: 7-bit
 * addressing, 8-bit register values, 16-bit register addresses (the
 * IMX219 layout), standard-mode (100 kHz) bus speed.
 *
 * The Tegra234 controller speaks "packet mode": every transfer is
 * preceded by a 12-byte header (3 × u32 words pushed into TX_FIFO).
 * `i2c-tegra.c` from Linux v6.12 is the reference implementation;
 * the cached copy lives at `~/slmos-ref/linux/linux-i2c-tegra.c`.
 *
 * Lifecycle for the IMX219 use case (imx219.h; the sensor must already
 * be out of reset, which imx219_power_on does):
 *
 *   if (imx219_cam_bus_ensure_powered() != 0) return;
 *   uint8_t hi = 0, lo = 0;
 *   tegra_i2c_read_reg16(&tegra_i2c_cam_bus, 0x10, 0x0000, &hi);
 *   tegra_i2c_read_reg16(&tegra_i2c_cam_bus, 0x10, 0x0001, &lo);
 *   uint16_t chip_id = ((uint16_t)hi << 8) | lo;
 *   // expect chip_id == 0x0219
 *
 * Never call tegra_i2c_init on tegra_i2c_cam_bus directly. It writes
 * controller registers unguarded, and after a UEFI-direct boot I2C3 is
 * unclocked until the cold run has set it up: MMIO then stops the board
 * with "Unhandled Exception in EL3". It is reached only through
 * tegra_i2c_cam_bring_up (the cold run after UEFI, tegra_i2c_init
 * after kexec), which imx219_cam_bus_ensure_powered and the other
 * imx219_* entry points call under the session lock after checking the
 * wedged state, and main.c's tegra_i2c_cam_boot_hook.
 *
 * Controller bring-up (tegra_i2c_init) and the cam_i2c bus instance are
 * Jetson-only; other platforms link an init stub that returns -1. The
 * transfer entry points (kernel/drivers/i2c/i2c_tegra_xfer.c) are built
 * on every platform and refuse any bus that tegra_i2c_init has not
 * powered with TEGRA_I2C_ERR_NOT_POWERED, before any MMIO (#1235).
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "spinlock.h"

/*
 * Description of one HSI2C controller instance. Constructed at module
 * scope (e.g. `tegra_i2c_cam_bus` for the camera bus) — callers don't
 * fill these in by hand.
 *
 *   base       MMIO base of the controller (e.g. TEGRA234_CAM_I2C_BASE).
 *   clk_id     BPMP MRQ_CLK identifier for the controller's functional
 *              clock, the DT "div-clk" (e.g. TEGRA234_CLK_I2C3 for
 *              cam_i2c). Enabled idempotently by every tegra_i2c_init().
 *   parent_clk_id  The DT assigned-clock-parents entry for clk_id
 *              (TEGRA234_CLK_PLLP_OUT0 for every Tegra234 I2C). Only the
 *              cold run (tegra_i2c_cold_run) selects it.
 *   clk_rate_hz    div-clk rate the cold bring-up asks BPMP for.
 *   reset_id   BPMP MRQ_RESET identifier, or -1 if the controller has
 *              no MRQ_RESET pair (I2C5, the BPMP-owned power I2C —
 *              see kernel/include/tegra234_clocks.h header comment).
 *   name       Short label, used in error messages and the `imx219`
 *              shell command.
 *   lock       Per-bus spinlock taken around every tegra_i2c_*
 *              public call. Required because each call mutates
 *              controller state (FIFOs, INT_STATUS, CNFG) and any
 *              two concurrent transactions on the same bus would
 *              race. Held across the up-to-100 ms packet poll AND
 *              the up-to-1 s I2C_CONFIG_LOAD self-clear poll inside
 *              tegra_i2c_init — long but acceptable for a polled
 *              driver, and the alternative (releasing across either
 *              wait) would reintroduce the race. The BPMP requests
 *              (clock enable, reset) are made before the lock is
 *              taken, so no BPMP round trip or BPMP post-op hook runs
 *              with IRQs off; the CONFIG_LOAD poll only re-reads a
 *              single MMIO register.
 *
 *              Acquired with `spin_lock_irqsave`, so IRQs stay
 *              disabled across the poll. The callers are tasks: the
 *              `imx219` / `csidiag` shell commands and the Lua camera
 *              bindings (slm.camera.open / capture / the imx219
 *              setters), serialised above this lock by the imx219
 *              session mutex. Jetson runs hardware timer preemption
 *              (JETSON_HW_TICK=ON), so the lock must stay IRQ-saving:
 *              never relax it to a plain `spin_lock`. A plain lock
 *              held by a preempted task is the #1093 deadlock pattern
 *              (runtime/CLAUDE.md, kernel/CLAUDE.md). No IRQ handler
 *              takes this lock. The cost is the IRQs-off poll above;
 *              the sticky IMX219_ERR_BUS_WEDGED state (set by a timed-out
 *              boot-time cold run too) bounds a failing
 *              tegra_i2c_init to one attempt per
 *              slm.camera.imx219_session_reset().
 */
struct tegra_i2c_bus {
    uintptr_t   base;
    uint32_t    clk_id;
    int32_t     reset_id;
    uint32_t    parent_clk_id;
    uint64_t    clk_rate_hz;
    const char *name;
    spinlock_t  lock;
    /* True once SLM-OS itself has clocked the controller, taken it out
     * of reset and programmed it (a successful tegra_i2c_init). Until
     * then the controller's MMIO may be unpowered (UEFI-direct boot,
     * #1235): touching it raises "Unhandled Exception in EL3" and stops
     * the board. Read with tegra_i2c_bus_is_powered(). */
    bool        powered;
    /* Set by the first TEGRA_I2C_ERR_NOT_POWERED refusal on this bus so
     * its WARN prints once, not once per call. */
    bool        not_powered_warned;
};

/*
 * Returned by every tegra_i2c_* entry point that would touch controller
 * MMIO while the bus is not powered (#1235): tegra_i2c_write_reg16,
 * tegra_i2c_write_reg16_val16, tegra_i2c_read_reg16 and
 * tegra_i2c_dump_status. Distinct from every transfer error code
 * (-1..-5) so a refusal can be told apart from a NACK or timeout. The
 * argument checks (-1) come first; the powered check is made under the
 * bus lock, and the refusal does no MMIO. The first refusal on a bus
 * prints one WARN, after the lock is released; later ones are silent.
 */
#define TEGRA_I2C_ERR_NOT_POWERED (-6)

/* True once tegra_i2c_init has succeeded on `bus` (see `powered`). */
bool tegra_i2c_bus_is_powered(const struct tegra_i2c_bus *bus);

/* Clear `powered` under bus->lock, so the next bring-up reprograms the
 * controller (tegra_i2c_init after kexec, the cold run after UEFI) and
 * no transfer is in flight when it changes. No MMIO. The cam_i2c
 * caller is imx219_cam_bus_reset, under the imx219 session lock. */
void tegra_i2c_bus_mark_unpowered(struct tegra_i2c_bus *bus);

/*
 * Clock and reset of the camera bus controller (0x03180000, DT label
 * `cam_i2c`, alias i2c2). It is the I2C3 instance: tegra234.dtsi gives
 * it clocks <TEGRA234_CLK_I2C3>, <TEGRA234_CLK_PLLP_OUT0> with
 * assigned-clock-parents PLLP_OUT0, and resets <TEGRA234_RESET_I2C3>
 * (#1235; the driver used I2C2's ids before, which left the controller
 * unclocked after a UEFI-direct boot). Values from
 * kernel/include/tegra234_clocks.h; test_camera.c pins them.
 *
 * TEGRA_I2C_CAM_CLK_RATE_HZ is the div-clk rate Linux's tegra_i2c_init
 * asks for in standard mode (100 kHz): bus_freq * (tlow + thigh + 2) *
 * (clk_divisor_std + 1) = 100000 * (8 + 7 + 2) * (0x4F + 1), with
 * tegra194_i2c_hw's values. PLLP_OUT0 (408 MHz) / 3 gives it exactly.
 */
#define TEGRA_I2C_CAM_CLK_ID         50u    /* TEGRA234_CLK_I2C3 */
#define TEGRA_I2C_CAM_CLK_PARENT_ID  102u   /* TEGRA234_CLK_PLLP_OUT0 */
#define TEGRA_I2C_CAM_RESET_ID       30     /* TEGRA234_RESET_I2C3 */
#define TEGRA_I2C_CAM_CLK_RATE_HZ    136000000u

/*
 * Pre-configured handle for `cam_i2c`. Both J17 (CAM-A) and J20 (CAM-C)
 * connectors share this controller through a GPIO-controlled MUX
 * (cam_i2cmux on AON GPIO line 19); selecting which connector is
 * active is the GPIO MUX's job, not the I²C controller's.
 *
 * Defined in kernel/drivers/i2c/i2c_tegra.c on every platform from
 * TEGRA_I2C_CAM_BUS_INIT, so the clock/reset ids are the same off
 * Jetson (base 0 there, where every entry point is a stub) and QEMU
 * tests can check the descriptor.
 */
#define TEGRA_I2C_CAM_BUS_INIT(base_) {                 \
        .base          = (base_),                       \
        .clk_id        = TEGRA_I2C_CAM_CLK_ID,          \
        .reset_id      = TEGRA_I2C_CAM_RESET_ID,        \
        .parent_clk_id = TEGRA_I2C_CAM_CLK_PARENT_ID,   \
        .clk_rate_hz   = TEGRA_I2C_CAM_CLK_RATE_HZ,     \
        .name          = "cam_i2c",                     \
        .lock          = SPINLOCK_INIT,                 \
    }
extern struct tegra_i2c_bus tegra_i2c_cam_bus;

/*
 * Cold bring-up of cam_i2c after a UEFI-direct boot (#1235), where
 * nothing has clocked the controller: what tegra_i2c_cold_run (below)
 * does, reached in production only through tegra_i2c_cam_boot_hook and
 * tegra_i2c_cam_bring_up. In order, through BPMP only:
 * select the clock parent (PLLP_OUT0, the DT assigned-clock-parents),
 * set the div-clk rate (refused unless BPMP grants it within 1%: the
 * 100 kHz timing assumes 136 MHz), enable the clock, check that BPMP
 * reports it enabled, release the reset (a CMD_RESET_MODULE pulse, as
 * Linux's reset_control_reset does; if BPMP refuses the pulse, a plain
 * deassert); then tegra_i2c_init. No controller MMIO is touched before
 * the clock reads enabled and the reset has been released by the pulse
 * or the deassert. Must be called with IRQs on and not from an IRQ
 * handler (BPMP round trips are polled): from a task, or from
 * kernel_main for the boot hook.
 *
 * Returns 0 with the bus powered, or (bus left unpowered):
 *   TEGRA_I2C_COLD_ERR_BPMP     BPMP not available. Off Jetson the
 *                               bpmp_init stub returns 0 and the stub
 *                               set_rate reports 0 Hz, so the real ops
 *                               table stops at TEGRA_I2C_COLD_ERR_RATE
 *   TEGRA_I2C_COLD_ERR_PARENT   set_parent failed or reported another parent
 *   TEGRA_I2C_COLD_ERR_RATE     set_rate failed or BPMP chose another rate
 *   TEGRA_I2C_COLD_ERR_ENABLE   clk_enable failed
 *   TEGRA_I2C_COLD_ERR_CLK_OFF  clock reads off (or unreadable) after enable
 *   TEGRA_I2C_COLD_ERR_RESET    reset pulse and plain deassert both failed
 *   -1..-3                      tegra_i2c_init refused before writing any
 *                               controller register (argument, BPMP clock
 *                               enable, BPMP reset deassert)
 *   -4                          tegra_i2c_init timed out on FIFO flush or
 *                               CONFIG_LOAD; the registers were written
 */
#define TEGRA_I2C_COLD_ERR_BPMP     (-10)
#define TEGRA_I2C_COLD_ERR_PARENT   (-11)
#define TEGRA_I2C_COLD_ERR_RATE     (-12)
#define TEGRA_I2C_COLD_ERR_ENABLE   (-13)
#define TEGRA_I2C_COLD_ERR_CLK_OFF  (-14)
#define TEGRA_I2C_COLD_ERR_RESET    (-15)

/*
 * The cold sequence, with BPMP and the first controller access
 * (tegra_i2c_init) behind an ops table so QEMU tests can run the real
 * order against a mock (kernel/drivers/i2c/i2c_tegra_cold.c). The
 * sequence reaches BPMP and the controller only through `ops`;
 * check-cam-i2c-cold-order.py enforces that.
 */
struct tegra_i2c_cold_ops {
    int (*bpmp_init)(void);
    int (*clk_set_parent)(uint32_t clk, uint32_t parent, uint32_t *parent_out);
    int (*clk_set_rate)(uint32_t clk, uint64_t hz, uint64_t *hz_out);
    int (*clk_enable)(uint32_t clk);
    int (*clk_is_enabled)(uint32_t clk, int *on_out);
    int (*reset_module)(uint32_t reset);
    int (*reset_deassert)(uint32_t reset);
    int (*init)(struct tegra_i2c_bus *bus);   /* first controller MMIO */
};

/* What the last cold run did, for the `imx219` shell command. */
struct tegra_i2c_cold_result {
    bool     ran;            /* false: never run (kexec boot, or off Jetson) */
    int      rc;
    uint32_t parent;         /* parent BPMP reported */
    uint64_t rate_hz;        /* rate BPMP reported after set_rate */
    bool     reset_pulsed;   /* false: plain deassert after a refused pulse */
};

int tegra_i2c_cold_run(const struct tegra_i2c_cold_ops *ops,
                       struct tegra_i2c_bus *bus,
                       struct tegra_i2c_cold_result *result);

/*
 * Bring a bus up for use: after a UEFI-direct boot with the bus not yet
 * powered (boot-time cold run failed or never ran), the cold sequence;
 * otherwise (kexec boot, where Linux left the controller clocked, or a
 * bus already powered) ops->init alone. tegra_i2c_cam_bring_up() is the
 * cam_i2c instance with the real ops and boot_source_is_uefi();
 * imx219_power_on uses it.
 */
int tegra_i2c_bring_up_ops(const struct tegra_i2c_cold_ops *ops,
                           struct tegra_i2c_bus *bus, bool uefi_boot,
                           struct tegra_i2c_cold_result *result);
int tegra_i2c_cam_bring_up(void);
/*
 * Boot-time entry for main.c, called unconditionally right after
 * bpmp_init() with its result: runs the cold bring-up only when BPMP came
 * up (bpmp_rc == 0) AND the boot is UEFI-direct; otherwise returns
 * TEGRA_I2C_CAM_HOOK_SKIPPED without touching BPMP or the controller
 * (after kexec Linux has left cam_i2c clocked). On a cold run it returns
 * tegra_i2c_cold_run()'s codes. The _ops form takes the ops table, bus
 * and boot source explicitly, so QEMU tests run the decision on a mock.
 */
#define TEGRA_I2C_CAM_HOOK_SKIPPED  1
int tegra_i2c_cam_boot_hook(int bpmp_rc);
int tegra_i2c_cam_boot_hook_ops(const struct tegra_i2c_cold_ops *ops,
                                struct tegra_i2c_bus *bus, int bpmp_rc, bool uefi_boot,
                                struct tegra_i2c_cold_result *result);

/* The ops table tegra_i2c_cam_boot_hook / tegra_i2c_cam_bring_up use (BPMP
 * driver + tegra_i2c_init), exposed so a test can check its wiring. */
const struct tegra_i2c_cold_ops *tegra_i2c_cam_cold_ops(void);
void tegra_i2c_cam_cold_result(struct tegra_i2c_cold_result *out);

/* Module state (last recorded cold run, warn dedup key), saved and
 * restored by tests that drive the real cam_i2c entry points so later
 * tests and the shell see what they saw before. */
struct tegra_i2c_cold_state {
    struct tegra_i2c_cold_result result;
    int                          warn_key;
};
void tegra_i2c_cam_cold_state_save(struct tegra_i2c_cold_state *out);
void tegra_i2c_cam_cold_state_restore(const struct tegra_i2c_cold_state *in);

/*
 * Bring the controller up: enable the BPMP clock, deassert reset (if
 * applicable), program packet mode + standard-mode (100 kHz)
 * timings, flush FIFOs. Idempotent — Linux's pre-kexec configuration
 * is overwritten with SLM-OS's known-good defaults. It does not select
 * the clock parent or rate: after a UEFI-direct boot the cold run
 * (tegra_i2c_cold_run, via tegra_i2c_cam_boot_hook or
 * tegra_i2c_cam_bring_up) does both and then calls this.
 *
 * Returns 0 on success, negative on error:
 *   -1  bus pointer NULL (the non-Jetson stub also returns -1)
 *   -2  BPMP clock enable failed
 *   -3  BPMP reset deassert failed
 *   -4  FIFO flush or CONFIG_LOAD timed out (controller wedged)
 * -1..-3 are returned before any controller MMIO; -4 after it.
 */
int tegra_i2c_init(struct tegra_i2c_bus *bus);

/*
 * Write a single byte to a 16-bit register address on a 7-bit slave.
 * Wire format: START | (slave<<1)|W ack | reg_hi ack | reg_lo ack |
 * val ack | STOP. Matches Sony IMX219 register-write semantics.
 *
 * Returns 0 on success, negative on error:
 *   -1  bus pointer NULL or slave > 0x7F
 *   -2  controller wedged (FIFO flush or completion timeout)
 *   -3  NACK from slave (sensor absent, wrong address, or rejecting)
 *   -4  arbitration lost (multi-master conflict — shouldn't happen)
 *   -6  TEGRA_I2C_ERR_NOT_POWERED: bus not powered, no MMIO done
 */
int tegra_i2c_write_reg16(struct tegra_i2c_bus *bus,
                          uint8_t  slave_7bit,
                          uint16_t reg,
                          uint8_t  val);

/*
 * Write a 16-bit big-endian value to a 16-bit register address.
 * Wire format: START | (slave<<1)|W ack | reg_hi ack | reg_lo ack |
 * val_hi ack | val_lo ack | STOP. Matches Sony IMX219's CCI_REG16
 * (and Linux's `cci_write` for 16-bit registers) semantics.
 *
 * Same return codes as `tegra_i2c_write_reg16`.
 */
int tegra_i2c_write_reg16_val16(struct tegra_i2c_bus *bus,
                                uint8_t  slave_7bit,
                                uint16_t reg,
                                uint16_t val);

/*
 * Read a single byte from a 16-bit register address on a 7-bit slave.
 * Two-message transfer: write reg_hi+reg_lo with REPEAT_START, then
 * read 1 byte and STOP. Same error codes as tegra_i2c_write_reg16,
 * plus -5 if the read FIFO times out delivering the byte.
 */
int tegra_i2c_read_reg16(struct tegra_i2c_bus *bus,
                         uint8_t  slave_7bit,
                         uint16_t reg,
                         uint8_t *out);

/*
 * Diagnostic register dump. Reads the controller's status registers
 * (CNFG, FIFO_STATUS, INT_STATUS, packet status if available) into
 * `out` as up to `n` u32 values, each labelled by its `name`. Used by
 * imx219_power_on when a CHIP_ID readback fails, to give a post-mortem
 * of what the controller observed.
 *
 * Returns 0 on success (min(n, 10) entries filled), -1 for a NULL bus
 * or a NULL `out` with n > 0, or TEGRA_I2C_ERR_NOT_POWERED when the bus
 * is not powered. On any error `out` is left untouched.
 */
struct tegra_i2c_regdump_entry {
    const char *name;
    uint32_t    value;
};

int tegra_i2c_dump_status(struct tegra_i2c_bus *bus,
                          struct tegra_i2c_regdump_entry *out,
                          uint32_t n);

#if defined(ENABLE_BOOT_TESTS)
/*
 * Test kernels only: count of controller register accesses (reads and
 * writes) made through the shared MMIO accessors in
 * kernel/drivers/i2c/i2c_tegra_regs.h, on any bus. kernel/tests/
 * test_camera.c reads it before and after a call to show that a refused
 * call did no MMIO and that a powered bus does.
 */
extern uint32_t tegra_i2c_test_mmio_accesses;

/* Test kernels only: number of tegra_i2c_init calls (real and stub).
 * tegra_i2c_init does MMIO with no powered check by design, so the
 * tests use this to show it is not reached on an unpowered bus after a
 * UEFI-direct boot unless a cold bring-up powered the controller. */
extern uint32_t tegra_i2c_test_init_calls;
#endif
