/*
 * i2c_tegra_xfer.c — Tegra234 HSI2C packet-mode transfer engine and the
 * public register-access entry points, behind one "bus powered" guard.
 *
 * Every tegra_i2c_* entry point that touches controller MMIO outside
 * tegra_i2c_init goes through i2c_bus_acquire() before its first
 * register access. A bus that tegra_i2c_init has not powered is refused
 * with TEGRA_I2C_ERR_NOT_POWERED and no MMIO at all. After a UEFI-direct
 * boot the camera I2C controller (0x03180000) is unclocked until the
 * cold bring-up (i2c_tegra_cold.c) runs, and one access to it before
 * then stops the board with "Unhandled Exception in EL3" or a TF-A RAS
 * error (#1235).
 *
 * Built on every platform. Only tegra_i2c_init and the cam_i2c bus
 * instance are Jetson-specific (i2c_tegra.c). On other platforms nothing
 * powers tegra_i2c_cam_bus, so every call on it is refused, and the
 * QEMU tests drive this engine against a RAM register file through a
 * test bus (kernel/tests/test_camera.c).
 *
 * Packet-mode wire protocol: see the header comment of i2c_tegra.c.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "debug.h"
#include "i2c_tegra.h"
#include "spinlock.h"

#include "i2c_tegra_regs.h"

#if defined(ENABLE_BOOT_TESTS)
uint32_t tegra_i2c_test_mmio_accesses;
uint32_t tegra_i2c_test_init_calls;
#endif

/* ---- The guard ---- */

/*
 * Take bus->lock and check that the bus is powered. Returns 0 with the
 * lock held (IRQs off, *flags set) when it is. Otherwise releases the
 * lock, restores IRQs, warns once per bus, and returns
 * TEGRA_I2C_ERR_NOT_POWERED; the caller then returns that code without
 * touching MMIO.
 *
 * The check is made inside the lock, not before it. tegra_i2c_init sets
 * `powered` while holding the same lock, so a caller that passes the
 * check holds the lock for its whole transfer and the bus cannot change
 * state under it. A check made before taking the lock would leave a
 * window between the check and the first access (it would matter as
 * soon as a power-down path clears `powered`), and the extra load costs
 * nothing next to the lock itself.
 *
 * The WARN is printed after the lock is released, so no UART output
 * happens with IRQs masked, and only on the first refusal per bus
 * (`not_powered_warned`): a caller that polls an unpowered bus prints
 * one line, not one per call.
 */
static int i2c_bus_acquire(struct tegra_i2c_bus *bus, irq_flags_t *flags)
{
    *flags = spin_lock_irqsave(&bus->lock);
    if (__atomic_load_n(&bus->powered, __ATOMIC_ACQUIRE)) {
        return 0;
    }
    spin_unlock_irqrestore(&bus->lock, *flags);
    if (!__atomic_exchange_n(&bus->not_powered_warned, true, __ATOMIC_RELAXED)) {
        WARN("i2c_tegra: %s not powered (tegra_i2c_init has not succeeded); "
             "refusing register access, rc=%d",
             bus->name ? bus->name : "?", TEGRA_I2C_ERR_NOT_POWERED);
    }
    return TEGRA_I2C_ERR_NOT_POWERED;
}

/* ---- Packet-mode transfer engine (bus->lock held, bus powered) ---- */

/* Push a packet header for one message of `len` bytes. */
static void push_packet_header(struct tegra_i2c_bus *bus,
                               uint8_t  slave_7bit,
                               uint32_t len,
                               int      is_read,
                               int      repeat_start)
{
    uint32_t hdr2 = I2C_HEADER_IE_ENABLE
                  | ((uint32_t)slave_7bit << I2C_HEADER_SLAVE_ADDR_SHIFT);
    if (is_read) {
        hdr2 |= I2C_HEADER_READ;
    }
    if (repeat_start) {
        hdr2 |= I2C_HEADER_REPEAT_START;
    }

    i2c_write(bus, I2C_TX_FIFO, PACKET_HEADER0_PACKET_ID_DEFAULT);
    i2c_write(bus, I2C_TX_FIFO, len - 1u);   /* msg length - 1 */
    i2c_write(bus, I2C_TX_FIFO, hdr2);
}

/* Push `len` payload bytes into TX_FIFO, packed LE into u32 words.
 * Tail bytes (len % 4 != 0) ride in the upper bits of the final word
 * — the controller knows from the packet header how many bytes are
 * actually meaningful and ignores the rest. No length cap; a future
 * sensor-mode-set burst can call this with len up to 32 KB before
 * the FIFO depth becomes a concern. */
static void push_payload(struct tegra_i2c_bus *bus,
                         const uint8_t *buf, uint32_t len)
{
    uint32_t i = 0u;
    while (i < len) {
        uint32_t w = 0u;
        uint32_t chunk = (len - i) > 4u ? 4u : (len - i);
        for (uint32_t k = 0; k < chunk; k++) {
            w |= (uint32_t)buf[i + k] << (k * 8u);
        }
        i2c_write(bus, I2C_TX_FIFO, w);
        i += chunk;
    }
}

/* Wait for the current packet to complete. Returns 0 on success, or
 * -3 (NACK) / -4 (arbitration lost) / -2 (timeout). */
static int wait_packet_complete(struct tegra_i2c_bus *bus)
{
    uint32_t status = 0;
    int rc = wait_until_set(bus, I2C_INT_STATUS, I2C_INT_ALL_PACKET_BITS,
                            POLL_TIMEOUT_US, &status);
    /* Always clear whatever set bits we observed, even on timeout. */
    i2c_write(bus, I2C_INT_STATUS, status);
    if (rc != 0) {
        return -2;
    }
    if (status & I2C_INT_ARBITRATION_LOST) {
        return -4;
    }
    if (status & I2C_INT_NO_ACK) {
        return -3;
    }
    if (status & I2C_INT_PACKET_XFER_COMPLETE) {
        return 0;
    }
    return -2;
}

/* Maximum payload bytes per packet, computed from the controller's
 * FIFO depth: TX_FIFO is 64 bytes (16 words) and each packet header
 * eats 12 bytes (3 words), leaving 52 bytes for data before the
 * controller's hardware drain rate is the only thing keeping us from
 * a FIFO overrun. The IMX219 register-write path passes 3 bytes; this
 * cap is here to keep a future burst-write caller correct-by-default. */
#define I2C_PACKET_PAYLOAD_MAX  52u

/* Issue one write message. `repeat_start` controls whether the
 * controller follows this message with REPEAT-START (1) or STOP (0). */
static int xfer_write(struct tegra_i2c_bus *bus, uint8_t slave,
                      const uint8_t *buf, uint32_t len, int repeat_start)
{
    if (len == 0u || len > I2C_PACKET_PAYLOAD_MAX) {
        return -1;
    }
    if (flush_fifos(bus) != 0) {
        return -2;
    }
    push_packet_header(bus, slave, len, 0 /*is_read*/, repeat_start);
    push_payload(bus, buf, len);
    return wait_packet_complete(bus);
}

/* Issue one read message of `len` bytes (≤ 4). REPEAT-START is implied
 * if the previous message left the bus claimed; STOP is issued at the
 * end of this read. */
static int xfer_read(struct tegra_i2c_bus *bus, uint8_t slave,
                     uint8_t *buf, uint32_t len)
{
    if (len == 0u || len > 4u) {
        return -1;
    }
    /* Don't flush before a read — we may have just left the bus
     * mid-transaction with REPEAT_START from the preceding write. */
    push_packet_header(bus, slave, len, 1 /*is_read*/, 0 /*no rs after read*/);

    int rc = wait_packet_complete(bus);
    if (rc != 0) {
        return rc;
    }

    /* RX FIFO has the response bytes packed LE in u32 words. We
     * always read exactly one word here because len ≤ 4. */
    uint32_t fs = i2c_read(bus, I2C_MST_FIFO_STATUS);
    uint32_t rx_count = fs & I2C_MST_FIFO_STATUS_RX_MASK;
    if (rx_count == 0u) {
        return -5;
    }

    uint32_t w = i2c_read(bus, I2C_RX_FIFO);
    for (uint32_t i = 0; i < len; i++) {
        buf[i] = (uint8_t)((w >> (i * 8u)) & 0xFFu);
    }
    return 0;
}

/* ---- Public 16-bit-register API ---- */

int tegra_i2c_write_reg16(struct tegra_i2c_bus *bus, uint8_t slave,
                          uint16_t reg, uint8_t val)
{
    if (!bus || slave > 0x7Fu) {
        return -1;
    }
    uint8_t buf[3] = {
        (uint8_t)(reg >> 8),
        (uint8_t)(reg & 0xFFu),
        val,
    };
    irq_flags_t flags;
    int rc = i2c_bus_acquire(bus, &flags);
    if (rc != 0) {
        return rc;
    }
    rc = xfer_write(bus, slave, buf, 3u, 0 /*final, send STOP*/);
    spin_unlock_irqrestore(&bus->lock, flags);
    return rc;
}

int tegra_i2c_write_reg16_val16(struct tegra_i2c_bus *bus, uint8_t slave,
                                uint16_t reg, uint16_t val)
{
    if (!bus || slave > 0x7Fu) {
        return -1;
    }
    /* IMX219 (and most CCI sensors) latch multi-byte values
     * big-endian: high byte at the lower-numbered register, low
     * byte at reg+1. Same wire pattern L4T's `cci_write` uses
     * via CCI_REG16. */
    uint8_t buf[4] = {
        (uint8_t)(reg >> 8),
        (uint8_t)(reg & 0xFFu),
        (uint8_t)(val >> 8),
        (uint8_t)(val & 0xFFu),
    };
    irq_flags_t flags;
    int rc = i2c_bus_acquire(bus, &flags);
    if (rc != 0) {
        return rc;
    }
    rc = xfer_write(bus, slave, buf, 4u, 0 /*final, send STOP*/);
    spin_unlock_irqrestore(&bus->lock, flags);
    return rc;
}

int tegra_i2c_read_reg16(struct tegra_i2c_bus *bus, uint8_t slave,
                         uint16_t reg, uint8_t *out)
{
    if (!bus || !out || slave > 0x7Fu) {
        return -1;
    }
    uint8_t addr[2] = {
        (uint8_t)(reg >> 8),
        (uint8_t)(reg & 0xFFu),
    };
    irq_flags_t flags;
    int rc = i2c_bus_acquire(bus, &flags);
    if (rc != 0) {
        return rc;
    }
    rc = xfer_write(bus, slave, addr, 2u, 1 /*REPEAT_START*/);
    if (rc == 0) {
        rc = xfer_read(bus, slave, out, 1u);
    }
    spin_unlock_irqrestore(&bus->lock, flags);
    return rc;
}

/* Live snapshot of the controller's status registers, taken under the
 * bus lock like every other entry point: the dump is ten MMIO reads,
 * and holding the lock keeps it from interleaving with a transfer on
 * another CPU. */
int tegra_i2c_dump_status(struct tegra_i2c_bus *bus,
                          struct tegra_i2c_regdump_entry *out, uint32_t n)
{
    static const struct {
        const char *name;
        uint32_t    off;
    } regs[] = {
        { "CNFG",            0x000 },
        { "STATUS",          0x01C },  /* I2C controller bus state */
        { "INT_STATUS",      0x068 },
        { "CLK_DIVISOR",     0x06C },
        { "CONFIG_LOAD",     0x08C },
        { "INTERFACE_TIM_0", 0x094 },
        { "MST_FIFO_CTRL",   0x0B4 },
        { "MST_FIFO_STAT",   0x0B8 },
        { "FIFO_STATUS",     0x060 },  /* legacy view, useful for diff */
        { "INT_MASK",        0x064 },
    };
    if (!bus || (!out && n != 0u)) {
        return -1;
    }
    irq_flags_t flags;
    int rc = i2c_bus_acquire(bus, &flags);
    if (rc != 0) {
        return rc;
    }
    uint32_t cap = (uint32_t)(sizeof(regs) / sizeof(regs[0]));
    if (n > cap) {
        n = cap;
    }
    for (uint32_t i = 0; i < n; i++) {
        out[i].name  = regs[i].name;
        out[i].value = i2c_read(bus, regs[i].off);
    }
    spin_unlock_irqrestore(&bus->lock, flags);
    return 0;
}
