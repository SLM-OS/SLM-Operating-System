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
 * Lifecycle for the IMX219 use case:
 *
 *   tegra_i2c_init(&tegra_i2c_cam_bus);
 *   uint8_t hi = 0, lo = 0;
 *   tegra_i2c_read_reg16(&tegra_i2c_cam_bus, 0x10, 0x0000, &hi);
 *   tegra_i2c_read_reg16(&tegra_i2c_cam_bus, 0x10, 0x0001, &lo);
 *   uint16_t chip_id = ((uint16_t)hi << 8) | lo;
 *   // expect chip_id == 0x0219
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
 *              clock (e.g. TEGRA234_CLK_I2C2). Enabled idempotently on
 *              first tegra_i2c_init().
 *   reset_id   BPMP MRQ_RESET identifier, or -1 if the controller has
 *              no MRQ_RESET pair (I2C5 / CAM_I2C is BPMP-internal —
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
 *              wait) would reintroduce the race. BPMP IPC called
 *              during init is itself lock-free polled and the
 *              CONFIG_LOAD poll only re-reads a single MMIO
 *              register, so no deadlock window in either case.
 *
 *              Acquired with `spin_lock_irqsave` so IRQs stay
 *              disabled across the poll — fine today because the
 *              shell command is the only caller and SLM-OS uses
 *              cooperative preemption on Jetson, so no timer
 *              preemption is missed. If a non-shell-task caller is
 *              added later (Lua bindings, an interrupt-driven
 *              completion path), relax to plain `spin_lock` and
 *              audit any potential IRQ-handler that might want the
 *              same lock for re-entrancy.
 */
struct tegra_i2c_bus {
    uintptr_t   base;
    uint32_t    clk_id;
    int32_t     reset_id;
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

/*
 * Pre-configured handle for `cam_i2c` (= HSI2C-2 = i2c2 alias on the
 * live Jetson Orin Nano DT). Both J17 (CAM-A) and J20 (CAM-C)
 * connectors share this controller through a GPIO-controlled MUX
 * (cam_i2cmux on AON GPIO line 19); selecting which connector is
 * active is the GPIO MUX's job, not the I²C controller's.
 *
 * Defined in kernel/drivers/i2c/i2c_tegra.c, only on Jetson builds.
 */
extern struct tegra_i2c_bus tegra_i2c_cam_bus;

/*
 * Bring the controller up: enable the BPMP clock, deassert reset (if
 * applicable), program packet mode + standard-mode (100 kHz)
 * timings, flush FIFOs. Idempotent — Linux's pre-kexec configuration
 * is overwritten with SLM-OS's known-good defaults.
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
