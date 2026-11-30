/*
 * i2c_tegra.c — Tegra234 HSI2C controller driver (polled).
 *
 * Reference: Linux v6.12 `drivers/i2c/busses/i2c-tegra.c`, cached at
 * `~/slmos-ref/linux/linux-i2c-tegra.c`. SLM-OS port is intentionally
 * minimal — polled, no DMA, no IRQ, single-master, 7-bit addressing,
 * standard-mode (100 kHz). Sufficient for IMX219 register access.
 *
 * Packet-mode wire protocol (per Tegra234 TRM § HSI2C):
 *   1. Push a 12-byte (3 × u32) packet header into TX_FIFO:
 *        word 0: PACKET_HEADER0 — protocol=I2C, packet_id=1
 *        word 1: msg_len - 1 (byte count)
 *        word 2: I2C_HEADER  — IE_ENABLE | (slave<<1) | flags
 *   2. For writes: push the data bytes (LE-packed into u32 words).
 *      For reads:  poll RX_FIFO for the response bytes.
 *   3. Wait for I2C_INT_PACKET_XFER_COMPLETE in I2C_INT_STATUS.
 *      Check NO_ACK / ARBITRATION_LOST for transport errors.
 *   4. Clear status, flush FIFOs, ready for next message.
 *
 * Multi-message transfers (e.g. read-after-write for register reads)
 * set I2C_HEADER_REPEAT_START on all but the last message so the
 * controller skips STOP+START between them.
 */

#include "i2c_tegra.h"

#if defined(PLATFORM_JETSON_ORIN_NANO)

#include <stddef.h>
#include <stdint.h>

#include "bpmp.h"
#include "platform.h"
#include "spinlock.h"
#include "tegra234_clocks.h"
#include "timer.h"
#include "uart.h"

/* Register layout, MMIO accessors and poll helpers shared with the
 * transfer engine in i2c_tegra_xfer.c. */
#include "i2c_tegra_regs.h"

/* ---- Module-scope bus instances ---- */

struct tegra_i2c_bus tegra_i2c_cam_bus =
    TEGRA_I2C_CAM_BUS_INIT(TEGRA234_CAM_I2C_BASE);

/* The header's raw ids must stay the DT's I2C3 pair (#1235). */
_Static_assert(TEGRA_I2C_CAM_CLK_ID == TEGRA234_CLK_I2C3, "cam_i2c is I2C3");
_Static_assert(TEGRA_I2C_CAM_RESET_ID == (int)TEGRA234_RESET_I2C3, "cam_i2c is I2C3");
_Static_assert(TEGRA_I2C_CAM_CLK_PARENT_ID == TEGRA234_CLK_PLLP_OUT0, "I2C parent is PLLP_OUT0");

/* Tegra194/234: writes to I2C_CNFG / I2C_CLK_DIVISOR / I2C_INTERFACE_TIMING_*
 * land in staging registers and don't take effect until MSTR_CONFIG_LOAD
 * is written and self-clears. Skipping this is the bug that caused
 * IMX219 reads to complete with PACKET_XFER_COMPLETE but RX_FIFO empty —
 * the controller's bus-timing FSM was running on stale (zero) defaults. */
static int wait_for_config_load(struct tegra_i2c_bus *bus)
{
    i2c_write(bus, I2C_CONFIG_LOAD, I2C_MSTR_CONFIG_LOAD);
    return wait_until_clear(bus, I2C_CONFIG_LOAD,
                            I2C_MSTR_CONFIG_LOAD,
                            1000000u);  /* 1 s, matches Linux */
}

int tegra_i2c_init(struct tegra_i2c_bus *bus)
{
#if defined(ENABLE_BOOT_TESTS)
    __atomic_fetch_add(&tegra_i2c_test_init_calls, 1u, __ATOMIC_RELAXED);
#endif
    if (!bus) {
        return -1;
    }

    /* Idempotent — bpmp_clk_enable is a no-op if Linux already left the
     * clock running, which is the normal post-kexec state for cam_i2c.
     * Done before `bus->lock` is taken so no BPMP round trip (nor the
     * boot-time BPMP post-op hook, emc_hold.c) runs with IRQs off; both
     * requests are idempotent, so two racing callers are harmless. */
    int rc = bpmp_init();
    if (rc != 0) {
        return -2;
    }
    rc = bpmp_clk_enable(bus->clk_id);
    if (rc != 0) {
        return -2;
    }
    if (bus->reset_id >= 0) {
        rc = bpmp_reset_deassert((uint32_t)bus->reset_id);
        if (rc != 0) {
            return -3;
        }
    }

    irq_flags_t flags = spin_lock_irqsave(&bus->lock);

    /* Mask all interrupts (we poll). */
    i2c_write(bus, I2C_INT_MASK, 0u);

    /* Configure controller. NEW_MASTER_FSM + PACKET_MODE_EN are the
     * Tegra-194/234 baseline; DEBOUNCE_CNT=2 matches Linux's default. */
    i2c_write(bus, I2C_CNFG,
              I2C_CNFG_NEW_MASTER_FSM | I2C_CNFG_PACKET_MODE_EN
              | I2C_CNFG_DEBOUNCE_CNT_2);

    i2c_write(bus, I2C_CLK_DIVISOR, I2C_CLK_DIVISOR_VALUE);

    /* T194/T234 needs the interface-timing register written explicitly;
     * the chip default is 0 which produces an invalid bus-timing FSM. */
    i2c_write(bus, I2C_INTERFACE_TIMING_0, I2C_INTERFACE_TIMING_VALUE);

    /* Program MST_FIFO trigger thresholds before issuing the flush —
     * flush_fifos() does an RMW that preserves these. RX_TRIG=1 fires
     * RX_FIFO_DATA_REQ as soon as one byte lands; TX_TRIG=8 fires
     * TX_FIFO_DATA_REQ when ≥ 8 slots are free. */
    i2c_write(bus, I2C_MST_FIFO_CONTROL,
              I2C_MST_FIFO_CTRL_RX_TRIG(1) | I2C_MST_FIFO_CTRL_TX_TRIG(8));

    /* Clear any latched interrupt status (write-1-to-clear semantics). */
    i2c_write(bus, I2C_INT_STATUS, 0xFFFFFFFFu);

    int flush_rc = flush_fifos(bus);
    if (flush_rc != 0) {
        spin_unlock_irqrestore(&bus->lock, flags);
        return -4;
    }

    /* Commit the staging-register writes above. Without this, the
     * controller continues to run on whatever Linux (or the chip
     * default) had loaded, and our timing/divisor values are ignored. */
    int load_rc = wait_for_config_load(bus);
    if (load_rc == 0) {
        __atomic_store_n(&bus->powered, true, __ATOMIC_RELEASE);
    }
    spin_unlock_irqrestore(&bus->lock, flags);
    return load_rc != 0 ? -4 : 0;
}

bool tegra_i2c_bus_is_powered(const struct tegra_i2c_bus *bus)
{
    return bus != NULL && __atomic_load_n(&bus->powered, __ATOMIC_ACQUIRE);
}

#else /* !PLATFORM_JETSON_ORIN_NANO — stubs for cross-platform builds */

/* No controller on non-Jetson; the descriptor carries the real
 * clock/reset ids (base 0) so test files can check it and link
 * cleanly. The stubs return errors so a stray caller fails loudly. */
struct tegra_i2c_bus tegra_i2c_cam_bus = TEGRA_I2C_CAM_BUS_INIT(0);

int tegra_i2c_init(struct tegra_i2c_bus *bus)
{
#if defined(ENABLE_BOOT_TESTS)
    __atomic_fetch_add(&tegra_i2c_test_init_calls, 1u, __ATOMIC_RELAXED);
#endif
    (void)bus;
    return -1;
}
bool tegra_i2c_bus_is_powered(const struct tegra_i2c_bus *bus)
{ return bus != NULL && __atomic_load_n(&bus->powered, __ATOMIC_ACQUIRE); }

#endif /* PLATFORM_JETSON_ORIN_NANO */

void tegra_i2c_bus_mark_unpowered(struct tegra_i2c_bus *bus)
{
    if (bus == NULL) {
        return;
    }
    irq_flags_t flags = spin_lock_irqsave(&bus->lock);
    __atomic_store_n(&bus->powered, false, __ATOMIC_RELEASE);
    spin_unlock_irqrestore(&bus->lock, flags);
}
