/*
 * i2c_tegra_regs.h — Tegra234 HSI2C register layout and MMIO helpers,
 * shared by i2c_tegra.c (Jetson-only controller bring-up) and
 * i2c_tegra_xfer.c (the guarded transfer engine, built on every
 * platform so QEMU tests can drive it against a RAM register file).
 *
 * Internal to kernel/drivers/i2c/. Every helper here touches controller
 * MMIO. Callers hold bus->lock and have checked that the bus is powered
 * (tegra_i2c_init succeeded); the one exception is tegra_i2c_init
 * itself, which is what powers it (#1235).
 */

#pragma once

#include <stdint.h>

#include "i2c_tegra.h"
#include "timer.h"

/* ---- Register offsets (subset; full set in linux-i2c-tegra.c) ---- */

#define I2C_CNFG                 0x000u
#define I2C_TX_FIFO              0x050u
#define I2C_RX_FIFO              0x054u
#define I2C_INT_MASK             0x064u
#define I2C_INT_STATUS           0x068u
#define I2C_CLK_DIVISOR          0x06Cu
/* Tegra194/234-only: MST_FIFO_* replaces the legacy FIFO_CONTROL/STATUS
 * at 0x05C/0x060. The legacy registers exist but stay zeroed; using them
 * leaves the controller in an unconfigured state where a READ packet
 * completes (PACKET_XFER_COMPLETE fires) without the controller ever
 * popping the slave's response byte into RX_FIFO. */
#define I2C_CONFIG_LOAD          0x08Cu
#define I2C_INTERFACE_TIMING_0   0x094u
#define I2C_MST_FIFO_CONTROL     0x0B4u
#define I2C_MST_FIFO_STATUS      0x0B8u

/* I2C_CNFG bits */
#define I2C_CNFG_PACKET_MODE_EN  (1u << 10)
#define I2C_CNFG_NEW_MASTER_FSM  (1u << 11)
#define I2C_CNFG_DEBOUNCE_CNT_2  (2u << 12)         /* DEBOUNCE_CNT field, 2 cycles */

/* I2C_MST_FIFO_CONTROL bits (T194/T234) */
#define I2C_MST_FIFO_CTRL_RX_FLUSH   (1u << 0)
#define I2C_MST_FIFO_CTRL_TX_FLUSH   (1u << 1)
#define I2C_MST_FIFO_CTRL_RX_TRIG(x) (((x) - 1u) << 4)   /* bits[10:4] */
#define I2C_MST_FIFO_CTRL_TX_TRIG(x) (((x) - 1u) << 16)  /* bits[22:16] */

/* I2C_MST_FIFO_STATUS layout (T194/T234) */
#define I2C_MST_FIFO_STATUS_RX_MASK  0xFFu              /* bits[7:0]: RX byte count */
#define I2C_MST_FIFO_STATUS_TX_MASK  0xFF0000u          /* bits[23:16]: TX free count */
#define I2C_MST_FIFO_STATUS_TX_SHIFT 16u

/* I2C_CONFIG_LOAD: write MSTR_CONFIG_LOAD, poll until cleared. Required
 * after writing CNFG/CLK_DIVISOR/INTERFACE_TIMING_* on T194/T234 — the
 * controller staging registers don't take effect otherwise. */
#define I2C_MSTR_CONFIG_LOAD     (1u << 0)

/* I2C_INTERFACE_TIMING_0 layout: TLOW in bits[5:0], THIGH in bits[13:8]. */
#define I2C_INTERFACE_TIMING_TLOW_SHIFT   0u
#define I2C_INTERFACE_TIMING_THIGH_SHIFT  8u

/* Standard-mode (100 kHz) clock-divisor / interface-timing values from
 * Linux's tegra194_i2c_hw struct (`~/slmos-ref/linux/linux-i2c-tegra.c`). */
#define I2C_T194_CLK_DIVISOR_STD_MODE  0x4Fu
#define I2C_T194_TLOW_STD_MODE         0x08u
#define I2C_T194_THIGH_STD_MODE        0x07u

/* I2C_INT_STATUS / INT_MASK bits */
#define I2C_INT_RX_FIFO_DATA_REQ      (1u << 0)
#define I2C_INT_TX_FIFO_DATA_REQ      (1u << 1)
#define I2C_INT_ARBITRATION_LOST      (1u << 2)
#define I2C_INT_NO_ACK                (1u << 3)
#define I2C_INT_PACKET_XFER_COMPLETE  (1u << 7)
#define I2C_INT_ALL_PACKET_BITS \
    (I2C_INT_PACKET_XFER_COMPLETE | I2C_INT_NO_ACK | I2C_INT_ARBITRATION_LOST)

/* PACKET_HEADER0 fields */
#define PACKET_HEADER0_PROTOCOL_I2C   1u
#define PACKET_HEADER0_PROTOCOL_SHIFT 4u
#define PACKET_HEADER0_PACKET_ID_SHIFT 16u
#define PACKET_HEADER0_PACKET_ID_DEFAULT \
    ((PACKET_HEADER0_PROTOCOL_I2C << PACKET_HEADER0_PROTOCOL_SHIFT) \
     | (1u << PACKET_HEADER0_PACKET_ID_SHIFT))      /* protocol=I2C, pid=1 */

/* I2C_HEADER (the third word of every transfer's packet header) */
#define I2C_HEADER_REPEAT_START      (1u << 16)
/* IE_ENABLE is set on every packet despite I2C_INT_MASK = 0 (we poll).
 * Tegra TRM requires the IE bit for INT_STATUS to latch
 * PACKET_XFER_COMPLETE / NO_ACK / ARBITRATION_LOST — the mask only
 * suppresses CPU IRQ delivery, not the status register update. */
#define I2C_HEADER_IE_ENABLE         (1u << 17)
#define I2C_HEADER_READ              (1u << 19)
#define I2C_HEADER_SLAVE_ADDR_SHIFT  1u             /* 7-bit addr in bits[7:1] */

/* Standard-mode clock-divisor word: STD_FAST_MODE goes in bits[31:16],
 * HSMODE in bits[15:0]. Tegra194/234 standard-mode value is 0x4F (≈ 80);
 * the older 0x19 (Tegra210 generation) leaves bus timing too fast for
 * the controller's internal load-config to settle, so packet completion
 * fires before the slave's response byte is captured into RX_FIFO. */
#define I2C_CLK_DIVISOR_VALUE \
    (((uint32_t)I2C_T194_CLK_DIVISOR_STD_MODE << 16) | 1u)

#define I2C_INTERFACE_TIMING_VALUE \
    (((uint32_t)I2C_T194_THIGH_STD_MODE << I2C_INTERFACE_TIMING_THIGH_SHIFT) \
   | ((uint32_t)I2C_T194_TLOW_STD_MODE  << I2C_INTERFACE_TIMING_TLOW_SHIFT))

#define POLL_TIMEOUT_US  100000u                    /* 100 ms — generous */

/* ---- MMIO accessors ---- */

static inline uint32_t i2c_read(struct tegra_i2c_bus *bus, uint32_t off)
{
#if defined(ENABLE_BOOT_TESTS)
    __atomic_fetch_add(&tegra_i2c_test_mmio_accesses, 1u, __ATOMIC_RELAXED);
#endif
    return *(volatile uint32_t *)(bus->base + off);
}

static inline void i2c_write(struct tegra_i2c_bus *bus, uint32_t off, uint32_t v)
{
#if defined(ENABLE_BOOT_TESTS)
    __atomic_fetch_add(&tegra_i2c_test_mmio_accesses, 1u, __ATOMIC_RELAXED);
#endif
    *(volatile uint32_t *)(bus->base + off) = v;
    /* Linux issues a read-back on every write to defeat write merging
     * and force the access to actually leave the CPU; mirror that. */
    (void)i2c_read(bus, I2C_CNFG);
}

/* ---- Poll helpers ---- */

static inline int wait_until_clear(struct tegra_i2c_bus *bus, uint32_t off,
                                   uint32_t bits, uint64_t timeout_us)
{
    uint64_t freq = timer_get_frequency();
    if (freq == 0u) {
        return -2;
    }
    uint64_t deadline = timer_get_count() + (timeout_us * freq + 999999ULL) / 1000000ULL;
    while ((i2c_read(bus, off) & bits) != 0u) {
        if (timer_get_count() >= deadline) {
            return -2;
        }
    }
    return 0;
}

static inline int wait_until_set(struct tegra_i2c_bus *bus, uint32_t off,
                                 uint32_t bits, uint64_t timeout_us,
                                 uint32_t *out_val)
{
    uint64_t freq = timer_get_frequency();
    if (freq == 0u) {
        return -2;
    }
    uint64_t deadline = timer_get_count() + (timeout_us * freq + 999999ULL) / 1000000ULL;
    for (;;) {
        uint32_t v = i2c_read(bus, off);
        if ((v & bits) != 0u) {
            if (out_val) {
                *out_val = v;
            }
            return 0;
        }
        if (timer_get_count() >= deadline) {
            if (out_val) {
                *out_val = v;
            }
            return -2;
        }
    }
}

static inline int flush_fifos(struct tegra_i2c_bus *bus)
{
    /* Read-modify-write so we don't clobber TX_TRIG/RX_TRIG that
     * tegra_i2c_init has already programmed. The flush bits are
     * write-1-to-trigger, hardware-cleared when the flush completes. */
    uint32_t v = i2c_read(bus, I2C_MST_FIFO_CONTROL);
    v |= I2C_MST_FIFO_CTRL_TX_FLUSH | I2C_MST_FIFO_CTRL_RX_FLUSH;
    i2c_write(bus, I2C_MST_FIFO_CONTROL, v);
    return wait_until_clear(bus, I2C_MST_FIFO_CONTROL,
                            I2C_MST_FIFO_CTRL_TX_FLUSH
                          | I2C_MST_FIFO_CTRL_RX_FLUSH,
                            10000u);   /* 10 ms */
}
