/*
 * test_rtl8168_hw.c - RTL8168H chip core against a fake register file (#25).
 *
 * Drives kernel/drivers/eth_rtl8169_hw.c through struct rtl_io on a
 * software model of the RTL8168H registers the driver touches:
 * ERIAR/OCP/EPHY/CSI flag handshakes, CmdReset self-clear, W1C
 * IntrStatus, read-only TxConfig chip-ID bits, PHY reset self-clear and
 * the PHY MCU patch-request handshake. The model is just enough for the
 * driver's waits to complete; it checks what the driver programs and
 * how it handles descriptors, interrupts, link changes and recovery.
 *
 * Register values the bring-up must produce are the ones stock Jetson
 * Linux's r8168 leaves after link-up
 * (docs/evidence/nic-25/linux-reference/raw/rtl_mmio.txt):
 * TxConfig 0x57100F80, RxConfig 0x0002CF4E, CPlusCmd 0x2061,
 * IntrMitigate 0x5F51, RxMaxSize 0x05F2, MaxTxPacketSize 0x3F.
 */
#include "unity.h"
#include "test_harness.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "../drivers/eth_rtl8169_hw.h"

/* ------------------------------------------------------------------ */
/* Fake RTL8168H                                                        */
/* ------------------------------------------------------------------ */
struct fake_nic {
    uint8_t  regs[0x100];
    uint8_t  eri[0x1000];          /* ERI addresses are 12 bits */
    uint16_t mac_ocp[0x8000];      /* indexed by reg / 2 */
    uint16_t phy_ocp[0x8000];
    uint16_t ephy[32];
    uint32_t csi[0x400];           /* indexed by addr / 4 */
    uint32_t txconfig_ro;          /* read-only TxConfig bits */
    uint32_t rxconfig_ro;          /* read-only RxConfig bits */
    bool     dead;                 /* every read returns all-ones */
    uint32_t mmio_accesses;
    uint32_t txpoll_writes;
    uint64_t delay_us;
    uint32_t intr_mask_writes;
    uint32_t seq;                  /* every MMIO access, in order */
    uint32_t reset_seq;            /* seq of the last CmdReset write */
    bool     mark;                 /* record the first CmdReset from now on */
    uint32_t first_reset_seq;
    bool     reset_stuck;          /* CmdReset never self-clears */
    bool     eri_stuck;            /* ERIAR reads never complete */
    uint32_t eri_writes;           /* ERI write commands issued */
    uint16_t mmd_ctl;              /* PHY reg 13 */
    int      latch_reads[32];      /* page-0 reg n: next reads return latched_val */
    uint16_t latched_val[32];
    uint16_t mmd_addr[32];
    uint16_t mmd[32][64];
};

static struct fake_nic nic;

static uint32_t r32(uint32_t off)
{
    uint32_t v;
    memcpy(&v, &nic.regs[off], 4);
    return v;
}

static void w32(uint32_t off, uint32_t v)
{
    memcpy(&nic.regs[off], &v, 4);
}

static uint16_t r16(uint32_t off)
{
    uint16_t v;
    memcpy(&v, &nic.regs[off], 2);
    return v;
}

static void w16(uint32_t off, uint16_t v)
{
    memcpy(&nic.regs[off], &v, 2);
}

static uint32_t f_rd32(void *ctx, uint32_t off)
{
    (void)ctx;
    nic.mmio_accesses++;
    nic.seq++;
    if (nic.dead) {
        return 0xFFFFFFFFu;
    }
    if (off == RTL_TXCONFIG) {
        return r32(off) | nic.txconfig_ro | RTL_TXCFG_EMPTY;
    }
    if (off == RTL_RXCONFIG) {
        return r32(off) | nic.rxconfig_ro;
    }
    return r32(off & 0xFCu);
}

static uint16_t f_rd16(void *ctx, uint32_t off)
{
    (void)ctx;
    nic.mmio_accesses++;
    nic.seq++;
    if (nic.dead) {
        return 0xFFFFu;
    }
    return r16(off);
}

static uint8_t f_rd8(void *ctx, uint32_t off)
{
    (void)ctx;
    nic.mmio_accesses++;
    nic.seq++;
    if (nic.dead) {
        return 0xFFu;
    }
    if (off == RTL_MCU) {
        return nic.regs[off] | RTL_MCU_LL_RDY | RTL_MCU_TX_EMPTY | RTL_MCU_RX_EMPTY;
    }
    return nic.regs[off];
}

static void phy_write(uint32_t reg, uint16_t v)
{
    if (reg == 0xA41A) {                /* reg 13: MMD control */
        nic.mmd_ctl = v;
    }
    if (reg == 0xA41C) {                /* reg 14: MMD address / data */
        uint32_t dev = nic.mmd_ctl & 0x1Fu;
        if ((nic.mmd_ctl & 0xC000u) == 0) {
            nic.mmd_addr[dev] = v;
        } else {
            nic.mmd[dev][nic.mmd_addr[dev] & 63u] = v;
            return;
        }
    }
    if (reg == 0xA400) {
        v &= (uint16_t)~0x8000u;        /* BMCR reset completes at once */
    }
    if (reg == 0xB820) {                /* patch request -> 0xB800 bit 6 */
        uint16_t st = nic.phy_ocp[0xB800 / 2];
        nic.phy_ocp[0xB800 / 2] = (v & 0x10u) ? (st | 0x40u) : (st & (uint16_t)~0x40u);
    }
    nic.phy_ocp[reg / 2] = v;
}

static void f_wr32(void *ctx, uint32_t off, uint32_t v)
{
    (void)ctx;
    nic.mmio_accesses++;
    nic.seq++;
    switch (off) {
    case RTL_ERIAR: {
        uint32_t addr = v & 0xFFCu;
        if (v & RTL_ERIAR_FLAG) {
            nic.eri_writes++;
            uint32_t mask = (v >> 12) & 0xFu, d = r32(RTL_ERIDR);
            for (int b = 0; b < 4; b++) {
                if (mask & (1u << b)) {
                    nic.eri[addr + (uint32_t)b] = (uint8_t)(d >> (8 * b));
                }
            }
            w32(RTL_ERIAR, v & ~RTL_ERIAR_FLAG);
        } else if (nic.eri_stuck) {
            w32(RTL_ERIAR, v);             /* never completes */
        } else {
            uint32_t d;
            memcpy(&d, &nic.eri[addr], 4);
            w32(RTL_ERIDR, d);
            w32(RTL_ERIAR, v | RTL_ERIAR_FLAG);
        }
        return;
    }
    case RTL_MACOCP: {
        uint32_t reg = (v >> 15) & 0xFFFEu;
        if (v & RTL_OCP_FLAG) {
            nic.mac_ocp[reg / 2] = (uint16_t)v;
            w32(off, v & ~RTL_OCP_FLAG);
        } else {
            w32(off, (v & 0xFFFF0000u) | nic.mac_ocp[reg / 2]);
        }
        return;
    }
    case RTL_PHYOCP: {
        uint32_t reg = (v >> 15) & 0xFFFEu;
        if (v & RTL_OCP_FLAG) {
            phy_write(reg, (uint16_t)v);
            w32(off, v & ~RTL_OCP_FLAG);
        } else {
            uint16_t d = nic.phy_ocp[reg / 2];
            if (reg == 0xA41C && (nic.mmd_ctl & 0xC000u) != 0) {
                uint32_t dev = nic.mmd_ctl & 0x1Fu;
                d = nic.mmd[dev][nic.mmd_addr[dev] & 63u];
            }
            if (reg == 0xA420) {
                d = (uint16_t)((d & ~7u) | 3u);     /* PHY state LAN_ON */
            }
            if (reg >= 0xA400 && reg < 0xA440 && nic.latch_reads[(reg - 0xA400) / 2] > 0) {
                nic.latch_reads[(reg - 0xA400) / 2]--;
                d = nic.latched_val[(reg - 0xA400) / 2];
            }
            w32(off, (v & 0x7FFF0000u) | RTL_OCP_FLAG | d);
        }
        return;
    }
    case RTL_EPHYAR: {
        uint32_t reg = (v >> 16) & 0x1Fu;
        if (v & RTL_EPHYAR_FLAG) {
            nic.ephy[reg] = (uint16_t)v;
            w32(off, v & ~RTL_EPHYAR_FLAG);
        } else {
            w32(off, (v & 0x7FFF0000u) | RTL_EPHYAR_FLAG | nic.ephy[reg]);
        }
        return;
    }
    case RTL_CSIAR: {
        uint32_t addr = v & 0xFFCu;
        if (v & RTL_CSIAR_FLAG) {
            nic.csi[addr / 4] = r32(RTL_CSIDR);
            w32(off, v & ~RTL_CSIAR_FLAG);
        } else {
            w32(RTL_CSIDR, nic.csi[addr / 4]);
            w32(off, v | RTL_CSIAR_FLAG);
        }
        return;
    }
    default:
        w32(off, v);
        return;
    }
}

static void f_wr16(void *ctx, uint32_t off, uint16_t v)
{
    (void)ctx;
    nic.mmio_accesses++;
    nic.seq++;
    if (off == RTL_INTR_STATUS) {
        w16(off, (uint16_t)(r16(off) & ~v));       /* W1C */
        return;
    }
    if (off == RTL_INTR_MASK) {
        nic.intr_mask_writes++;
    }
    w16(off, v);
}

static void f_wr8(void *ctx, uint32_t off, uint8_t v)
{
    (void)ctx;
    nic.mmio_accesses++;
    nic.seq++;
    if (off == RTL_CHIPCMD && (v & RTL_CMD_RESET)) {
        nic.reset_seq = nic.seq;
        if (nic.mark && nic.first_reset_seq == 0) {
            nic.first_reset_seq = nic.seq;
        }
        if (!nic.reset_stuck) {
            v &= (uint8_t)~RTL_CMD_RESET;          /* reset self-clears */
        }
    }
    if (off == RTL_TXPOLL) {
        nic.txpoll_writes++;
        return;
    }
    nic.regs[off] = v;
}

static void f_udelay(void *ctx, uint32_t us)
{
    (void)ctx;
    nic.delay_us += us;
}

static const struct rtl_io fake_io = {
    .ctx = NULL,
    .rd8 = f_rd8, .rd16 = f_rd16, .rd32 = f_rd32,
    .wr8 = f_wr8, .wr16 = f_wr16, .wr32 = f_wr32,
    .udelay = f_udelay,
};

static const uint8_t BOARD_MAC[6] = { 0x3c, 0x6d, 0x66, 0xb5, 0x49, 0x08 };

static void nic_power_on(void)
{
    memset(&nic, 0, sizeof(nic));
    nic.txconfig_ro = 0x54100000u;      /* jetson-nano-2: 0x57100F80 after init */
    /* RxConfig bits 17 and 6 survive r8168's RxConfig writes on the
     * board (Linux dump 0x0002CF4E); modelled as read-only. */
    nic.rxconfig_ro = 0x00020040u;
    w16(RTL_CPLUSCMD, 0x2000u);         /* Normal_mode out of reset */
    memcpy(&nic.regs[RTL_MAC0], BOARD_MAC, 6);
    nic.phy_ocp[0xA400 / 2] = 0x1140;
    nic.phy_ocp[0xA408 / 2] = 0x01E1;
    nic.phy_ocp[0xA412 / 2] = 0x0200;
}

/* ------------------------------------------------------------------ */
/* Device with small rings and fake DMA                                 */
/* ------------------------------------------------------------------ */
#define T_TX 8u
#define T_RX 8u

static struct rtl_desc t_txd[T_TX] __attribute__((aligned(256)));
static struct rtl_desc t_rxd[T_RX] __attribute__((aligned(256)));
static uint8_t t_bufmem[(T_TX + T_RX) * RTL_BUF_STRIDE] __attribute__((aligned(64)));
static uint8_t *t_txb[T_TX];
static uint8_t *t_rxb[T_RX];
static uint16_t t_txlen[T_TX];
static void *t_txtok[T_TX];
static void *t_txpend[2u * T_TX];
static struct rtl_dev dev;
static int released;
static void *last_released;

static void on_release(void *token)
{
    released++;
    last_released = token;
}

static uint32_t cleans, invals;
static size_t last_clean_len;
static int link_events_up, link_events_down;

static void d_clean(const void *p, size_t n)
{
    (void)p;
    cleans++;
    last_clean_len = n;
}

static void d_inval(const void *p, size_t n)
{
    (void)p;
    (void)n;
    invals++;
}

static uint32_t first_arm_seq;             /* seq at the first to_dma after arming */
static bool watch_arm;

static uint64_t d_to_dma(const void *p)
{
    if (watch_arm && first_arm_seq == 0) {
        first_arm_seq = nic.seq;
    }
    return (uint64_t)(uintptr_t)p + 0x100000000ull;   /* distinct bus space */
}

static const struct rtl_dma_ops t_dma = { d_clean, d_inval, d_to_dma };

/* Set: the next link-up report finds the PHY link already gone, as if
 * the IRQ's link-down ran between link_on()'s carrier store and its
 * re-check (link_up cleared, carrier not yet). */
static bool drop_link_during_up_event;

static void on_link(bool up)
{
    if (up) {
        link_events_up++;
        if (drop_link_during_up_event) {
            drop_link_during_up_event = false;
            dev.link_up = 0;
        }
    } else {
        link_events_down++;
    }
}

static void dev_setup(void)
{
    nic_power_on();
    memset(&dev, 0, sizeof(dev));
    rtl_hw_bind(&dev.hw, &fake_io);
    for (uint32_t i = 0; i < T_TX; i++) {
        t_txb[i] = &t_bufmem[i * RTL_BUF_STRIDE];
    }
    for (uint32_t i = 0; i < T_RX; i++) {
        t_rxb[i] = &t_bufmem[(T_TX + i) * RTL_BUF_STRIDE];
    }
    dev.dma = &t_dma;
    dev.tx_buf = t_txb;
    dev.rx_buf = t_rxb;
    dev.tx_len = t_txlen;
    memset(t_txtok, 0, sizeof(t_txtok));
    memset(t_txpend, 0, sizeof(t_txpend));
    dev.tx_token = t_txtok;
    dev.tx_pend = t_txpend;
    dev.tx_pend_cap = 2u * T_TX;
    dev.tx_release = on_release;
    released = 0;
    last_released = NULL;
    dev.link_event = on_link;
    dev.cfg.accept_mcast = true;                 /* as the glue: 224.0.0.1 */
    dev.cfg.mar[1] = 0x80;
    TEST_ASSERT_EQUAL_INT(RTL_OK, rtl_dev_set_rings(&dev, t_txd, T_TX, t_rxd, T_RX));
    cleans = invals = 0;
    link_events_up = link_events_down = 0;
}

/* Opened with the cable in: link up at 1000/full, so the open runs the
 * link-up patch and the carrier is on. Event counters start at 0. */
static void dev_up(void)
{
    dev_setup();
    nic.regs[RTL_PHYSTATUS] = 0xF3;
    TEST_ASSERT_EQUAL_INT(RTL_OK, rtl_dev_open(&dev));
    TEST_ASSERT_TRUE(rtl_dev_carrier(&dev));
    link_events_up = link_events_down = 0;
}

/* Opened with no cable: link down, carrier off. */
static void dev_up_nolink(void)
{
    dev_setup();
    nic.regs[RTL_PHYSTATUS] = 0;
    TEST_ASSERT_EQUAL_INT(RTL_OK, rtl_dev_open(&dev));
    TEST_ASSERT_FALSE(rtl_dev_carrier(&dev));
}

/* The NIC writes a received frame into RX slot `slot`. */
static void nic_rx(uint32_t slot, const uint8_t *data, uint32_t len, uint32_t extra_opts1,
                   uint32_t opts2)
{
    memcpy(t_rxb[slot], data, len);
    t_rxd[slot].opts2 = opts2;
    uint32_t eor = t_rxd[slot].opts1 & RTL_DESC_RING_END;
    t_rxd[slot].opts1 = eor | RTL_DESC_FIRST_FRAG | RTL_DESC_LAST_FRAG |
                        ((len + 4u) & RTL_RX_LEN_MASK) | extra_opts1;
}

/* The NIC finishes TX slot `slot`. */
static void nic_tx_done(uint32_t slot)
{
    t_txd[slot].opts1 &= ~RTL_DESC_OWN;
}

/* ------------------------------------------------------------------ */
/* Tests                                                                */
/* ------------------------------------------------------------------ */
static void test_rtl_chip_identify_8168h(void)
{
    struct rtl_chip c;
    TEST_ASSERT_EQUAL_INT(RTL_OK, rtl_chip_identify(0x57100F80u, &c));
    TEST_ASSERT_TRUE(c.supported);
    TEST_ASSERT_EQUAL_UINT8(30, c.r8168_cfg);
    TEST_ASSERT_EQUAL_UINT8(46, c.r8169_mac_ver);
    TEST_ASSERT_EQUAL_HEX16(0x541, c.xid);
    TEST_ASSERT_EQUAL_INT(RTL_OK, rtl_chip_identify(0x54000000u, &c));
    TEST_ASSERT_EQUAL_UINT8(29, c.r8168_cfg);
    TEST_ASSERT_EQUAL_INT(RTL_E_DEAD, rtl_chip_identify(0xFFFFFFFFu, &c));
    TEST_ASSERT_EQUAL_INT(RTL_E_UNSUPPORTED, rtl_chip_identify(0x30000000u, &c));
    TEST_ASSERT_EQUAL_INT(RTL_E_UNSUPPORTED, rtl_chip_identify(0x5C800000u, &c));
}

static void test_rtl_identify_refines_method_from_d006(void)
{
    dev_setup();
    nic.mac_ocp[0xD006 / 2] = 0x0100;
    TEST_ASSERT_EQUAL_INT(RTL_OK, rtl_hw_identify(&dev.hw));
    TEST_ASSERT_EQUAL_UINT8(35, dev.hw.chip.r8168_cfg);
    nic.mac_ocp[0xD006 / 2] = 0x0000;
    TEST_ASSERT_EQUAL_INT(RTL_OK, rtl_hw_identify(&dev.hw));
    TEST_ASSERT_EQUAL_UINT8(30, dev.hw.chip.r8168_cfg);
}

static void test_rtl_eri_byte_lanes(void)
{
    dev_setup();
    rtl_eri_write(&dev.hw, 0xDE, 1, 0xA5);
    TEST_ASSERT_EQUAL_HEX8(0xA5, nic.eri[0xDE]);
    TEST_ASSERT_EQUAL_HEX8(0x00, nic.eri[0xDC]);
    TEST_ASSERT_EQUAL_HEX32(0x000040DCu, r32(RTL_ERIAR));   /* byte 2 of dword 0xDC */
    rtl_eri_write(&dev.hw, 0x174, 2, 0x8001);
    TEST_ASSERT_EQUAL_HEX32(0x8001, rtl_eri_read(&dev.hw, 0x174, 2));
    TEST_ASSERT_EQUAL_HEX32(0xA5, rtl_eri_read(&dev.hw, 0xDE, 1));
    TEST_ASSERT_EQUAL_HEX32(0x00A50000u, rtl_eri_read(&dev.hw, 0xDC, 4));
    /* A write crossing a dword is refused, not split wrongly. */
    rtl_eri_write(&dev.hw, 0x1E3, 2, 0xFFFF);
    TEST_ASSERT_EQUAL_HEX8(0, nic.eri[0x1E4]);
    TEST_ASSERT_EQUAL_UINT32(0, dev.hw.flag_timeouts);
}

static void test_rtl_mdio_paging_maps_to_phy_ocp(void)
{
    dev_setup();
    rtl_mdio_write(&dev.hw, 0x1F, 0x0A43);
    rtl_mdio_write(&dev.hw, 0x13, 0x801E);
    TEST_ASSERT_EQUAL_HEX16(0x801E, nic.phy_ocp[0xA436 / 2]);   /* page<<4 + (reg-16)*2 */
    TEST_ASSERT_EQUAL_HEX16(0x0A43, rtl_mdio_read(&dev.hw, 0x1F));
    rtl_mdio_write(&dev.hw, 0x1F, 0);
    rtl_mdio_write(&dev.hw, 0x04, 0x0DE1);
    TEST_ASSERT_EQUAL_HEX16(0x0DE1, nic.phy_ocp[0xA408 / 2]);
    TEST_ASSERT_EQUAL_HEX16(0x0DE1, rtl_phy_std_read(&dev.hw, 4));
    TEST_ASSERT_EQUAL_HEX16(0, rtl_phy_std_read(&dev.hw, 31));
}

static void test_rtl_open_programs_linux_reference_values(void)
{
    dev_up();
    TEST_ASSERT_EQUAL_UINT32(RTL_ST_RUNNING, dev.state);
    TEST_ASSERT_EQUAL_HEX32(0x57100F80u, f_rd32(NULL, RTL_TXCONFIG));
    TEST_ASSERT_EQUAL_HEX32(0x0002CF4Eu, f_rd32(NULL, RTL_RXCONFIG));
    TEST_ASSERT_EQUAL_HEX16(0x2061, r16(RTL_CPLUSCMD));
    TEST_ASSERT_EQUAL_HEX16(0x5F51, r16(RTL_INTR_MITIGATE));
    TEST_ASSERT_EQUAL_HEX16(0x05F2, r16(RTL_RXMAXSIZE));
    TEST_ASSERT_EQUAL_HEX8(0x3F, nic.regs[RTL_MTPS]);
    TEST_ASSERT_EQUAL_HEX8(RTL_CMD_TX_ENB | RTL_CMD_RX_ENB, nic.regs[RTL_CHIPCMD]);
    TEST_ASSERT_EQUAL_HEX16(RTL_IRQ_MASK, r16(RTL_INTR_MASK));
    TEST_ASSERT_EQUAL_HEX16(0x013F, RTL_IRQ_MASK);
    /* EEE as r8168 METHOD_30: MAC side (ERI 0x1B0 bits 0-1), PHY 0xA432
     * bit 4, MMD 7.60 advertisement 100TX|1000T, 0xA4A2 bit 9, 0xA428 bit 7. */
    TEST_ASSERT_EQUAL_HEX8(0x03, nic.eri[0x1B0] & 0x03u);
    TEST_ASSERT_EQUAL_HEX8(0x00, nic.eri[0x1B1] & 0x10u);
    TEST_ASSERT_TRUE((nic.phy_ocp[0xA432 / 2] & 0x0010u) != 0);
    TEST_ASSERT_EQUAL_HEX16(RTL_EEE_ADV, nic.phy_ocp[0xA5D0 / 2]);
    TEST_ASSERT_TRUE((nic.phy_ocp[0xA4A2 / 2] & 0x0200u) != 0);
    TEST_ASSERT_TRUE((nic.phy_ocp[0xA428 / 2] & 0x0080u) != 0);
    TEST_ASSERT_EQUAL_HEX16(0, nic.phy_ocp[0xA430 / 2] & 0x8000u);   /* adv EEE off */
    /* LTR latencies (0xB30 on the Linux side). */
    TEST_ASSERT_EQUAL_HEX8(0x03, nic.eri[0x2E8]);
    TEST_ASSERT_EQUAL_HEX8(0x90, nic.eri[0x2E9]);
    /* Config registers locked again, ASPM and CLKREQ off. */
    TEST_ASSERT_EQUAL_HEX8(0, nic.regs[RTL_CFG9346] & RTL_CFG9346_UNLOCK);
    TEST_ASSERT_EQUAL_HEX8(0, nic.regs[RTL_CONFIG2] & 0x80u);
    TEST_ASSERT_EQUAL_HEX8(0, nic.regs[RTL_CONFIG5] & 0x01u);
    /* Rings at their bus addresses, high word first. */
    TEST_ASSERT_EQUAL_HEX32((uint32_t)d_to_dma(t_txd), r32(RTL_TXDESC_LO));
    TEST_ASSERT_EQUAL_HEX32((uint32_t)(d_to_dma(t_txd) >> 32), r32(RTL_TXDESC_HI));
    TEST_ASSERT_EQUAL_HEX32((uint32_t)d_to_dma(t_rxd), r32(RTL_RXDESC_LO));
    /* EPHY per r8168 METHOD_30. */
    TEST_ASSERT_EQUAL_HEX16(0x2089, nic.ephy[0x05]);
    TEST_ASSERT_EQUAL_HEX16(0x5881, nic.ephy[0x06]);
    TEST_ASSERT_EQUAL_HEX16(0x854A, nic.ephy[0x04]);
    TEST_ASSERT_EQUAL_HEX16(0x068B, nic.ephy[0x01]);
    /* L0s/L1 entrance latency 0x27 at config 0x70F, UR masked in AER. */
    TEST_ASSERT_EQUAL_HEX32(0x27000000u, nic.csi[0x70C / 4] & 0xFF000000u);
    TEST_ASSERT_TRUE((nic.csi[0x108 / 4] & (1u << 20)) != 0);
    /* Autoneg: 10/100 + pause, 1000-full, restarted (Linux PHY regs 4/9). */
    TEST_ASSERT_EQUAL_HEX16(0x0DE1, nic.phy_ocp[0xA408 / 2]);
    TEST_ASSERT_EQUAL_HEX16(0x0200, nic.phy_ocp[0xA412 / 2] & 0x0300u);
    TEST_ASSERT_EQUAL_HEX16(0x1200, nic.phy_ocp[0xA400 / 2]);
    /* OCP PHY power saving off. */
    TEST_ASSERT_EQUAL_HEX16(0x0500, nic.phy_ocp[(0x0C41u * 16u + 6u) / 2]);
    TEST_ASSERT_EQUAL_UINT32(0, dev.hw.flag_timeouts);
    /* Every RX slot armed with its buffer. */
    for (uint32_t i = 0; i < T_RX; i++) {
        uint32_t want = RTL_DESC_OWN | RTL_RX_BUF_SZ | (i == T_RX - 1u ? RTL_DESC_RING_END : 0u);
        TEST_ASSERT_EQUAL_HEX32(want, t_rxd[i].opts1);
        TEST_ASSERT_EQUAL_HEX64(d_to_dma(t_rxb[i]), t_rxd[i].addr);
    }
    TEST_ASSERT_EQUAL_UINT32(T_RX, invals);    /* RX buffers cleaned+invalidated once */
    /* Bounded bring-up: well under 100 ms of busy-waits on this model. */
    TEST_ASSERT_TRUE(nic.delay_us < 100000u);
}

static void test_rtl_open_reads_mac_with_eri_fallback(void)
{
    dev_up();
    TEST_ASSERT_EQUAL_MEMORY(BOARD_MAC, dev.mac, 6);
    TEST_ASSERT_EQUAL_MEMORY(BOARD_MAC, &nic.regs[RTL_MAC0], 6);

    dev_setup();
    memset(&nic.regs[RTL_MAC0], 0, 6);
    memcpy(&nic.eri[0xE0], BOARD_MAC, 6);
    TEST_ASSERT_EQUAL_INT(RTL_OK, rtl_dev_open(&dev));
    TEST_ASSERT_EQUAL_MEMORY(BOARD_MAC, dev.mac, 6);
    TEST_ASSERT_EQUAL_MEMORY(BOARD_MAC, &nic.regs[RTL_MAC0], 6);

    dev_setup();
    memset(&nic.regs[RTL_MAC0], 0xFF, 6);
    TEST_ASSERT_EQUAL_INT(RTL_E_INVAL, rtl_dev_open(&dev));
}

static void test_rtl_open_refuses_dead_and_unsupported(void)
{
    dev_setup();
    nic.dead = true;
    TEST_ASSERT_EQUAL_INT(RTL_E_DEAD, rtl_dev_open(&dev));
    TEST_ASSERT_EQUAL_UINT32(RTL_ST_DEAD, dev.state);
    dev_setup();
    nic.txconfig_ro = 0x2C000000u;
    TEST_ASSERT_EQUAL_INT(RTL_E_UNSUPPORTED, rtl_dev_open(&dev));
    TEST_ASSERT_EQUAL_UINT32(RTL_ST_DOWN, dev.state);
}

static void test_rtl_send_posts_owned_descriptor_and_rings_doorbell(void)
{
    dev_up();
    uint8_t frame[100];
    for (int i = 0; i < 100; i++) {
        frame[i] = (uint8_t)i;
    }
    uint32_t polls = nic.txpoll_writes;
    cleans = 0;
    TEST_ASSERT_EQUAL_INT(RTL_OK, rtl_dev_send(&dev, frame, sizeof(frame)));
    TEST_ASSERT_EQUAL_HEX32(RTL_DESC_OWN | RTL_DESC_FIRST_FRAG | RTL_DESC_LAST_FRAG | 100u,
                            t_txd[0].opts1);
    TEST_ASSERT_EQUAL_HEX64(d_to_dma(t_txb[0]), t_txd[0].addr);
    TEST_ASSERT_EQUAL_UINT32(0, t_txd[0].opts2);
    TEST_ASSERT_EQUAL_MEMORY(frame, t_txb[0], sizeof(frame));
    TEST_ASSERT_EQUAL_UINT32(1, cleans);
    TEST_ASSERT_EQUAL_UINT32(100, last_clean_len);
    TEST_ASSERT_EQUAL_UINT32(polls + 1u, nic.txpoll_writes);

    /* Runts are padded to 60 bytes with zeros. */
    memset(t_txb[1], 0xEE, 64);
    TEST_ASSERT_EQUAL_INT(RTL_OK, rtl_dev_send(&dev, frame, 20));
    TEST_ASSERT_EQUAL_UINT32(60u, t_txd[1].opts1 & RTL_TX_LEN_MASK);
    TEST_ASSERT_EQUAL_HEX8(0, t_txb[1][59]);
    TEST_ASSERT_EQUAL_UINT32(60, last_clean_len);

    TEST_ASSERT_EQUAL_INT(RTL_E_INVAL, rtl_dev_send(&dev, frame, 0));
    TEST_ASSERT_EQUAL_INT(RTL_E_INVAL, rtl_dev_send(&dev, frame, RTL_TX_MAX_FRAME + 1u));
}

static void test_rtl_tx_full_ring_busy_then_reap_frees(void)
{
    dev_up();
    uint8_t frame[64] = { 0 };
    for (uint32_t i = 0; i < T_TX; i++) {
        TEST_ASSERT_EQUAL_INT(RTL_OK, rtl_dev_send(&dev, frame, sizeof(frame)));
    }
    TEST_ASSERT_EQUAL_INT(RTL_E_BUSY, rtl_dev_send(&dev, frame, sizeof(frame)));
    TEST_ASSERT_EQUAL_UINT64(1, dev.st.tx_busy);
    nic_tx_done(0);
    nic_tx_done(1);
    uint32_t polls = nic.txpoll_writes;
    TEST_ASSERT_EQUAL_UINT32(2, rtl_dev_tx_reap(&dev));
    TEST_ASSERT_EQUAL_UINT64(2, dev.st.tx_packets);
    TEST_ASSERT_EQUAL_UINT64(128, dev.st.tx_bytes);
    /* Frames still queued: the 8168 doorbell is kicked again. */
    TEST_ASSERT_EQUAL_UINT32(polls + 1u, nic.txpoll_writes);
    TEST_ASSERT_EQUAL_UINT64(1, dev.st.tx_doorbell_kicks);
    TEST_ASSERT_EQUAL_INT(RTL_OK, rtl_dev_send(&dev, frame, sizeof(frame)));
    /* A full ring reclaims inside send, and those frames count too. */
    for (uint32_t i = 0; i < 1; i++) {
        TEST_ASSERT_EQUAL_INT(RTL_OK, rtl_dev_send(&dev, frame, sizeof(frame)));
    }
    nic_tx_done(2);
    TEST_ASSERT_EQUAL_INT(RTL_OK, rtl_dev_send(&dev, frame, sizeof(frame)));
    TEST_ASSERT_EQUAL_UINT64(3, dev.st.tx_packets);
    /* Slot 0 reused at the wrap: RingEnd only on the last slot. */
    TEST_ASSERT_EQUAL_HEX32(0, t_txd[0].opts1 & RTL_DESC_RING_END);
    TEST_ASSERT_TRUE((t_txd[T_TX - 1u].opts1 & RTL_DESC_RING_END) != 0);
}

static void test_rtl_recv_copies_frame_and_rearms(void)
{
    dev_up();
    uint8_t pkt[200], out[1600];
    for (int i = 0; i < 200; i++) {
        pkt[i] = (uint8_t)(i * 3);
    }
    TEST_ASSERT_EQUAL_INT(0, rtl_dev_recv(&dev, out, sizeof(out)));
    nic_rx(0, pkt, sizeof(pkt), 0, 0);
    invals = 0;
    TEST_ASSERT_EQUAL_INT(200, rtl_dev_recv(&dev, out, sizeof(out)));
    TEST_ASSERT_EQUAL_MEMORY(pkt, out, 200);
    TEST_ASSERT_EQUAL_UINT32(1, invals);
    TEST_ASSERT_EQUAL_HEX32(RTL_DESC_OWN | RTL_RX_BUF_SZ, t_rxd[0].opts1);
    TEST_ASSERT_EQUAL_UINT64(1, dev.st.rx_packets);
    TEST_ASSERT_EQUAL_UINT64(200, dev.st.rx_bytes);
    TEST_ASSERT_EQUAL_INT(0, rtl_dev_recv(&dev, out, sizeof(out)));
}

/* RX opts2 for a stripped tag: TCI byte-swapped, as the NIC writes it. */
static uint32_t vlan_opts2(uint16_t vid, uint16_t pcp)
{
    uint16_t tci = (uint16_t)((pcp << 13) | (vid & 0x0FFFu));
    return RTL_RX_VLAN_TAG | (uint32_t)(((tci & 0xFFu) << 8) | (tci >> 8));
}

static void test_rtl_rx_vlan_id_decode(void)
{
    TEST_ASSERT_EQUAL_UINT16(5, rtl_rx_vlan_id(vlan_opts2(5, 0)));
    TEST_ASSERT_EQUAL_UINT16(0x123, rtl_rx_vlan_id(vlan_opts2(0x123, 7)));
    TEST_ASSERT_EQUAL_UINT16(0, rtl_rx_vlan_id(vlan_opts2(0, 5)));
    TEST_ASSERT_EQUAL_UINT16(4095, rtl_rx_vlan_id(vlan_opts2(4095, 0)));
}

/* A frame for VLAN 5 is not for SLM-OS (no VLAN stack): dropped and
 * counted, never delivered as native. A priority-tagged frame (VID 0,
 * PCP 5) is the untagged network's: delivered. */
static void test_rtl_recv_vlan_filter_drops_vid_keeps_priority_tag(void)
{
    dev_up();
    uint8_t vid5[80], prio[90], out[1600];
    memset(vid5, 0x55, sizeof(vid5));
    memset(prio, 0x66, sizeof(prio));
    nic_rx(0, vid5, sizeof(vid5), 0, vlan_opts2(5, 0));
    nic_rx(1, prio, sizeof(prio), 0, vlan_opts2(0, 5));
    TEST_ASSERT_EQUAL_INT((int)sizeof(prio), rtl_dev_recv(&dev, out, sizeof(out)));
    TEST_ASSERT_EQUAL_MEMORY(prio, out, sizeof(prio));
    TEST_ASSERT_EQUAL_INT(0, rtl_dev_recv(&dev, out, sizeof(out)));
    TEST_ASSERT_EQUAL_UINT64(1, dev.st.rx_vlan_dropped);
    TEST_ASSERT_EQUAL_UINT64(1, dev.st.rx_packets);
    TEST_ASSERT_EQUAL_UINT32(2, dev.rx.cur);
    TEST_ASSERT_TRUE((t_rxd[0].opts1 & RTL_DESC_OWN) != 0);   /* slot back to the NIC */
}

/* RX descriptors exhausted with the consumer (net_poll) stalled: the
 * first interrupt masks IntrMask (NAPI) and nothing unmasks it until the
 * ring is drained, so RxDescUnavail cannot raise an interrupt storm. */
static void test_rtl_rdu_with_stalled_consumer_raises_no_irq_storm(void)
{
    dev_up();
    uint8_t pkt[60] = { 0 }, out[1600];
    for (uint32_t i = 0; i < T_RX; i++) {
        nic_rx(i, pkt, sizeof(pkt), 0, 0);       /* every slot host-owned */
    }
    w16(RTL_INTR_STATUS, RTL_INT_RX_OK | RTL_INT_RX_DESC_UNAV);
    rtl_dev_irq(&dev);
    TEST_ASSERT_EQUAL_HEX16(0, r16(RTL_INTR_MASK));
    /* The NIC keeps flagging RDU; TX reaps and watch steps run; the RX
     * consumer does not. IntrMask stays 0 (no interrupt can fire). */
    for (uint32_t t = 0; t < 20; t++) {
        w16(RTL_INTR_STATUS, RTL_INT_RX_DESC_UNAV);
        (void)rtl_dev_tx_reap(&dev);
        (void)rtl_dev_watch(&dev, 100u * t);
        TEST_ASSERT_EQUAL_HEX16(0, r16(RTL_INTR_MASK));
    }
    TEST_ASSERT_EQUAL_UINT64(0, dev.st.resets);   /* host-owned ring head: not a stall */
    /* The consumer drains: interrupts come back on. */
    while (rtl_dev_recv(&dev, out, sizeof(out)) > 0) {
    }
    TEST_ASSERT_EQUAL_HEX16(RTL_IRQ_MASK, r16(RTL_INTR_MASK));
}

static void test_rtl_recv_drops_errors_vlan_fragments_and_oversize(void)
{
    dev_up();
    uint8_t pkt[100] = { 1 }, out[64];
    nic_rx(0, pkt, 100, RTL_RX_RES | RTL_RX_CRC, 0);
    nic_rx(1, pkt, 100, 0, vlan_opts2(5, 0));
    nic_rx(2, pkt, 100, 0, 0);
    t_rxd[2].opts1 &= ~RTL_DESC_LAST_FRAG;
    nic_rx(3, pkt, 100, 0, 0);                    /* too big for `out` */
    nic_rx(4, pkt, 40, 0, 0);
    TEST_ASSERT_EQUAL_INT(40, rtl_dev_recv(&dev, out, sizeof(out)));
    TEST_ASSERT_EQUAL_UINT64(1, dev.st.rx_errors);
    TEST_ASSERT_EQUAL_UINT64(1, dev.st.rx_crc_errors);
    TEST_ASSERT_EQUAL_UINT64(1, dev.st.rx_vlan_dropped);
    TEST_ASSERT_EQUAL_UINT64(2, dev.st.rx_dropped);
    TEST_ASSERT_EQUAL_UINT64(1, dev.st.rx_length_errors);
    for (uint32_t i = 0; i <= 4; i++) {
        TEST_ASSERT_TRUE((t_rxd[i].opts1 & RTL_DESC_OWN) != 0);
    }
    TEST_ASSERT_EQUAL_UINT32(5, dev.rx.cur);
}

static void test_rtl_recv_budget_and_napi_irq_reenable(void)
{
    dev_up();
    uint8_t pkt[60] = { 0 }, out[1600];
    /* IRQ masked by the handler. */
    w16(RTL_INTR_STATUS, RTL_INT_RX_OK);
    rtl_dev_irq(&dev);
    TEST_ASSERT_EQUAL_HEX16(0, r16(RTL_INTR_MASK));
    TEST_ASSERT_EQUAL_UINT32(1, dev.irq_masked);
    dev.rx_budget_left = 3;
    for (uint32_t i = 0; i < 5; i++) {
        nic_rx(i, pkt, sizeof(pkt), 0, 0);
    }
    for (int i = 0; i < 3; i++) {
        TEST_ASSERT_EQUAL_INT(60, rtl_dev_recv(&dev, out, sizeof(out)));
    }
    /* Budget spent: frames wait, IRQ stays masked. */
    TEST_ASSERT_EQUAL_INT(0, rtl_dev_recv(&dev, out, sizeof(out)));
    TEST_ASSERT_EQUAL_UINT64(1, dev.st.rx_budget_stops);
    TEST_ASSERT_EQUAL_HEX16(0, r16(RTL_INTR_MASK));
    /* Next poll: tx_reap refills the budget. */
    (void)rtl_dev_tx_reap(&dev);
    TEST_ASSERT_EQUAL_UINT32(RTL_RX_BUDGET, dev.rx_budget_left);
    TEST_ASSERT_EQUAL_INT(60, rtl_dev_recv(&dev, out, sizeof(out)));
    TEST_ASSERT_EQUAL_INT(60, rtl_dev_recv(&dev, out, sizeof(out)));
    TEST_ASSERT_EQUAL_INT(0, rtl_dev_recv(&dev, out, sizeof(out)));
    /* Ring drained: interrupts back on. */
    TEST_ASSERT_EQUAL_HEX16(RTL_IRQ_MASK, r16(RTL_INTR_MASK));
    TEST_ASSERT_EQUAL_UINT32(0, dev.irq_masked);
}

static void test_rtl_irq_acks_and_reports_link_once(void)
{
    dev_up_nolink();
    TEST_ASSERT_FALSE(rtl_dev_link_up(&dev));
    nic.regs[RTL_PHYSTATUS] = 0xF3;
    w16(RTL_INTR_STATUS, RTL_INT_LINKCHG | RTL_INT_RX_OK);
    rtl_dev_irq(&dev);
    TEST_ASSERT_EQUAL_HEX16(0, r16(RTL_INTR_STATUS));
    TEST_ASSERT_TRUE(rtl_dev_link_up(&dev));
    /* The carrier opens in the watch step, after the link-up patch. */
    TEST_ASSERT_FALSE(rtl_dev_carrier(&dev));
    TEST_ASSERT_EQUAL_INT(0, link_events_up);
    TEST_ASSERT_EQUAL_UINT64(1, dev.st.irq_linkchg);
    TEST_ASSERT_TRUE((dev.pending & RTL_INT_RX_OK) != 0);
    (void)rtl_dev_watch(&dev, 0);
    TEST_ASSERT_TRUE(rtl_dev_carrier(&dev));
    TEST_ASSERT_EQUAL_INT(1, link_events_up);
    /* Same carrier again: no second event. */
    w16(RTL_INTR_STATUS, RTL_INT_LINKCHG);
    rtl_dev_irq(&dev);
    TEST_ASSERT_EQUAL_INT(1, link_events_up);
    /* Cable pulled. */
    nic.regs[RTL_PHYSTATUS] = 0x00;
    w16(RTL_INTR_STATUS, RTL_INT_LINKCHG);
    rtl_dev_irq(&dev);
    TEST_ASSERT_FALSE(rtl_dev_link_up(&dev));
    TEST_ASSERT_EQUAL_INT(1, link_events_down);
    TEST_ASSERT_EQUAL_UINT64(1, dev.st.link_down_events);
}

static void test_rtl_link_status_reads_no_registers(void)
{
    dev_up();
    nic.regs[RTL_PHYSTATUS] = 0xF3;
    (void)rtl_dev_link_check(&dev);
    uint32_t before = nic.mmio_accesses;
    for (int i = 0; i < 100; i++) {
        TEST_ASSERT_TRUE(rtl_dev_link_up(&dev));
    }
    TEST_ASSERT_EQUAL_UINT32(before, nic.mmio_accesses);
}

static void test_rtl_irq_spurious_and_dead(void)
{
    dev_up();
    nic.regs[RTL_PHYSTATUS] = 0xF3;
    (void)rtl_dev_link_check(&dev);
    rtl_dev_irq(&dev);                            /* status 0 */
    TEST_ASSERT_EQUAL_UINT64(1, dev.st.irqs_spurious);
    TEST_ASSERT_EQUAL_UINT64(0, dev.st.irqs);
    nic.dead = true;
    rtl_dev_irq(&dev);
    TEST_ASSERT_EQUAL_UINT32(RTL_ST_DEAD, dev.state);
    TEST_ASSERT_FALSE(rtl_dev_link_up(&dev));
    TEST_ASSERT_EQUAL_INT(1, link_events_down);
    uint8_t f[64] = { 0 }, out[64];
    TEST_ASSERT_EQUAL_INT(RTL_E_DEAD, rtl_dev_send(&dev, f, sizeof(f)));
    TEST_ASSERT_EQUAL_INT(0, rtl_dev_recv(&dev, out, sizeof(out)));
    uint32_t n = nic.mmio_accesses;
    rtl_dev_irq(&dev);
    (void)rtl_dev_watch(&dev, 100);
    TEST_ASSERT_EQUAL_UINT32(n, nic.mmio_accesses);   /* nothing touched again */
}

static void test_rtl_watch_link_on_patch_and_single_event(void)
{
    dev_up_nolink();
    nic.regs[RTL_PHYSTATUS] = RTL_PHY_100 | RTL_PHY_LINK;    /* 100 half */
    TEST_ASSERT_EQUAL_INT(RTL_RESET_NONE, rtl_dev_watch(&dev, 0));
    TEST_ASSERT_EQUAL_INT(1, link_events_up);
    TEST_ASSERT_EQUAL_HEX32(0, f_rd32(NULL, RTL_TXCONFIG) & (1u << 24));
    TEST_ASSERT_TRUE((f_rd32(NULL, RTL_TXCONFIG) & (1u << 25)) != 0);
    /* The IRQ seeing the same level reports nothing more. */
    w16(RTL_INTR_STATUS, RTL_INT_LINKCHG);
    rtl_dev_irq(&dev);
    TEST_ASSERT_EQUAL_INT(1, link_events_up);
    /* Renegotiated at 1000 full: duplex bits follow. */
    nic.regs[RTL_PHYSTATUS] = 0;
    (void)rtl_dev_watch(&dev, 100);
    nic.regs[RTL_PHYSTATUS] = 0xF3;
    (void)rtl_dev_watch(&dev, 200);
    TEST_ASSERT_EQUAL_INT(2, link_events_up);
    TEST_ASSERT_EQUAL_HEX32(0x57100F80u, f_rd32(NULL, RTL_TXCONFIG));
}

static void test_rtl_recovery_tx_timeout_resets(void)
{
    dev_up();
    nic.regs[RTL_PHYSTATUS] = 0xF3;
    uint8_t f[64] = { 0 };
    TEST_ASSERT_EQUAL_INT(RTL_OK, rtl_dev_send(&dev, f, sizeof(f)));
    TEST_ASSERT_EQUAL_INT(RTL_RESET_NONE, rtl_dev_watch(&dev, 1000));
    TEST_ASSERT_EQUAL_INT(RTL_RESET_NONE, rtl_dev_watch(&dev, 1000 + RTL_TX_TIMEOUT_MS - 1u));
    w16(RTL_INTR_MASK, 0);
    TEST_ASSERT_EQUAL_INT(RTL_RESET_TX_TIMEOUT, rtl_dev_watch(&dev, 1000 + RTL_TX_TIMEOUT_MS));
    TEST_ASSERT_EQUAL_UINT64(1, dev.st.resets);
    TEST_ASSERT_EQUAL_UINT64(1, dev.st.tx_timeouts);
    TEST_ASSERT_EQUAL_UINT32(RTL_ST_RUNNING, dev.state);
    TEST_ASSERT_EQUAL_UINT32(dev.tx.cur, dev.tx.dirty);
    TEST_ASSERT_EQUAL_HEX32(0, t_txd[0].opts1 & RTL_DESC_OWN);
    TEST_ASSERT_EQUAL_HEX16(RTL_IRQ_MASK, r16(RTL_INTR_MASK));
    TEST_ASSERT_EQUAL_HEX8(RTL_CMD_TX_ENB | RTL_CMD_RX_ENB, nic.regs[RTL_CHIPCMD]);
    TEST_ASSERT_TRUE(rtl_dev_link_up(&dev));          /* PHY left alone */
    TEST_ASSERT_EQUAL_INT(RTL_OK, rtl_dev_send(&dev, f, sizeof(f)));
}

static void test_rtl_recovery_ignores_completed_but_unreaped_tx(void)
{
    dev_up();
    nic.regs[RTL_PHYSTATUS] = 0xF3;
    uint8_t f[64] = { 0 };
    TEST_ASSERT_EQUAL_INT(RTL_OK, rtl_dev_send(&dev, f, sizeof(f)));
    nic_tx_done(0);
    TEST_ASSERT_EQUAL_INT(RTL_RESET_NONE, rtl_dev_watch(&dev, 0));
    TEST_ASSERT_EQUAL_INT(RTL_RESET_NONE, rtl_dev_watch(&dev, 3 * RTL_TX_TIMEOUT_MS));
    /* Stuck TX with the link down is not a timeout either. */
    TEST_ASSERT_EQUAL_UINT32(1, rtl_dev_tx_reap(&dev));
    TEST_ASSERT_EQUAL_INT(RTL_OK, rtl_dev_send(&dev, f, sizeof(f)));
    nic.regs[RTL_PHYSTATUS] = 0;
    TEST_ASSERT_EQUAL_INT(RTL_RESET_NONE, rtl_dev_watch(&dev, 4 * RTL_TX_TIMEOUT_MS));
    TEST_ASSERT_EQUAL_INT(RTL_RESET_NONE, rtl_dev_watch(&dev, 6 * RTL_TX_TIMEOUT_MS));
    TEST_ASSERT_EQUAL_UINT64(0, dev.st.resets);
}

static void test_rtl_recovery_rx_stall_only_when_nic_owns_head(void)
{
    dev_up();
    nic.regs[RTL_PHYSTATUS] = 0xF3;
    /* Ring full but undrained by the host: not a hardware stall. */
    uint8_t p[60] = { 0 };
    for (uint32_t i = 0; i < T_RX; i++) {
        nic_rx(i, p, sizeof(p), 0, 0);
    }
    w16(RTL_INTR_STATUS, RTL_INT_RX_DESC_UNAV);
    TEST_ASSERT_EQUAL_INT(RTL_RESET_NONE, rtl_dev_watch(&dev, 0));
    TEST_ASSERT_EQUAL_INT(RTL_RESET_NONE, rtl_dev_watch(&dev, 5000));
    /* Host drains; the NIC owns every slot and keeps reporting FIFO
     * overflow while nothing arrives: reset after RTL_RX_STALL_MS. */
    uint8_t out[1600];
    (void)rtl_dev_tx_reap(&dev);
    while (rtl_dev_recv(&dev, out, sizeof(out)) > 0) {
    }
    /* RxFIFOOver is outside IntrMask, so the watch step acks it after
     * sampling: a lasting stall shows as the bit set again each period. */
    w16(RTL_INTR_STATUS, RTL_INT_RX_FIFO_OVER);
    TEST_ASSERT_EQUAL_INT(RTL_RESET_NONE, rtl_dev_watch(&dev, 6000));   /* RX count synced */
    w16(RTL_INTR_STATUS, RTL_INT_RX_FIFO_OVER);
    TEST_ASSERT_EQUAL_INT(RTL_RESET_NONE, rtl_dev_watch(&dev, 6100));   /* stall armed */
    w16(RTL_INTR_STATUS, RTL_INT_RX_FIFO_OVER);
    TEST_ASSERT_EQUAL_INT(RTL_RESET_NONE, rtl_dev_watch(&dev, 6100 + RTL_RX_STALL_MS - 1u));
    w16(RTL_INTR_STATUS, RTL_INT_RX_FIFO_OVER);
    TEST_ASSERT_EQUAL_INT(RTL_RESET_RX_STALL, rtl_dev_watch(&dev, 6100 + RTL_RX_STALL_MS));
    TEST_ASSERT_EQUAL_UINT64(1, dev.st.rx_stalls);
    TEST_ASSERT_EQUAL_UINT32(RTL_ST_RUNNING, dev.state);
}

static void test_rtl_syserr_requests_reset_in_watch(void)
{
    dev_up();
    w16(RTL_INTR_STATUS, RTL_INT_SYSERR);
    rtl_dev_irq(&dev);
    TEST_ASSERT_EQUAL_UINT32(RTL_RESET_SYSERR, dev.reset_request);
    TEST_ASSERT_EQUAL_UINT64(0, dev.st.resets);       /* not in IRQ context */
    TEST_ASSERT_EQUAL_INT(RTL_RESET_SYSERR, rtl_dev_watch(&dev, 0));
    TEST_ASSERT_EQUAL_UINT64(1, dev.st.resets);
    TEST_ASSERT_EQUAL_UINT32(RTL_RESET_NONE, dev.reset_request);
}

static void test_rtl_reset_waits_for_data_path_and_requeues(void)
{
    dev_up();
    dev.dp_owner = 1;                                  /* a send in flight */
    uint64_t d0 = nic.delay_us;
    TEST_ASSERT_EQUAL_INT(RTL_E_BUSY, rtl_dev_reset(&dev, RTL_RESET_MANUAL));
    TEST_ASSERT_TRUE(nic.delay_us - d0 <= 20000u);     /* bounded wait */
    TEST_ASSERT_EQUAL_UINT32(RTL_ST_RUNNING, dev.state);
    w16(RTL_INTR_STATUS, RTL_INT_SYSERR);
    rtl_dev_irq(&dev);
    TEST_ASSERT_EQUAL_INT(RTL_RESET_SYSERR, rtl_dev_watch(&dev, 0));
    TEST_ASSERT_EQUAL_UINT32(RTL_RESET_SYSERR, dev.reset_request);   /* re-queued */
    dev.dp_owner = 0;
    TEST_ASSERT_EQUAL_INT(RTL_RESET_SYSERR, rtl_dev_watch(&dev, 100));
    TEST_ASSERT_EQUAL_UINT64(1, dev.st.resets);
    /* While recovery holds the rings the data path backs off. */
    dev.dp_owner = 2;
    uint8_t f[64] = { 0 }, out[64];
    TEST_ASSERT_EQUAL_INT(RTL_E_BUSY, rtl_dev_send(&dev, f, sizeof(f)));
    TEST_ASSERT_EQUAL_INT(0, rtl_dev_recv(&dev, out, sizeof(out)));
    TEST_ASSERT_EQUAL_UINT32(0, rtl_dev_tx_reap(&dev));
    dev.dp_owner = 0;
}

static void test_rtl_reset_of_dead_chip_reports_down(void)
{
    dev_up();
    nic.regs[RTL_PHYSTATUS] = 0xF3;
    (void)rtl_dev_link_check(&dev);
    nic.dead = true;
    TEST_ASSERT_EQUAL_INT(RTL_E_DEAD, rtl_dev_reset(&dev, RTL_RESET_MANUAL));
    TEST_ASSERT_EQUAL_UINT32(RTL_ST_DEAD, dev.state);
    TEST_ASSERT_EQUAL_UINT64(1, dev.st.reset_failures);
    TEST_ASSERT_EQUAL_INT(1, link_events_down);
}

static void test_rtl_link_decode_table(void)
{
    struct rtl_link l = rtl_link_decode(0xF3);
    TEST_ASSERT_TRUE(l.up && l.full_duplex && l.tx_pause && l.rx_pause);
    TEST_ASSERT_EQUAL_UINT16(1000, l.speed_mbps);
    l = rtl_link_decode(RTL_PHY_100 | RTL_PHY_LINK);
    TEST_ASSERT_TRUE(l.up && !l.full_duplex);
    TEST_ASSERT_EQUAL_UINT16(100, l.speed_mbps);
    l = rtl_link_decode(RTL_PHY_10 | RTL_PHY_LINK | RTL_PHY_FULLDUP);
    TEST_ASSERT_EQUAL_UINT16(10, l.speed_mbps);
    TEST_ASSERT_FALSE(rtl_link_decode(0xF1).up);
    TEST_ASSERT_FALSE(rtl_link_decode(0xFF).up);      /* all-ones read */
}

static void test_rtl_mcast_hash_matches_r8168(void)
{
    /* Verified against the Linux dump: 224.0.0.1 is MAR4 bit 7, ff02::1
     * MAR0 bit 6, mDNS v4/v6 MAR4 0x800000 / MAR0 0x400000. */
    uint32_t mar[2] = { 0, 0 };
    static const uint8_t g4[6] = { 0x01, 0x00, 0x5E, 0x00, 0x00, 0x01 };
    static const uint8_t g6[6] = { 0x33, 0x33, 0x00, 0x00, 0x00, 0x01 };
    static const uint8_t m4[6] = { 0x01, 0x00, 0x5E, 0x00, 0x00, 0xFB };
    static const uint8_t m6[6] = { 0x33, 0x33, 0x00, 0x00, 0x00, 0xFB };
    rtl_mcast_hash_add(mar, g4);
    TEST_ASSERT_EQUAL_HEX32(0, mar[0]);
    TEST_ASSERT_EQUAL_HEX32(0x80, mar[1]);
    rtl_mcast_hash_add(mar, g6);
    rtl_mcast_hash_add(mar, m4);
    rtl_mcast_hash_add(mar, m6);
    TEST_ASSERT_EQUAL_HEX32(0x00400040u, mar[0]);
    TEST_ASSERT_EQUAL_HEX32(0x00800080u, mar[1]);
}

static char dump_lines[64][96];
static int dump_n;

static void collect(void *ctx, const char *line)
{
    (void)ctx;
    if (dump_n < 64) {
        strncpy(dump_lines[dump_n], line, sizeof(dump_lines[0]) - 1);
    }
    dump_n++;
}

static void test_rtl_dump_formats_match_linux_capture(void)
{
    dev_setup();
    dump_n = 0;
    memset(dump_lines, 0, sizeof(dump_lines));
    rtl_dump_mmio(&dev.hw, collect, NULL);
    TEST_ASSERT_EQUAL_INT(64, dump_n);
    TEST_ASSERT_EQUAL_STRING("RTL_MAC0                             0x00000000 0xB5666D3C",
                             dump_lines[0]);
    TEST_ASSERT_EQUAL_STRING("RTL_10                               0x00000010 0x00000000",
                             dump_lines[4]);
    TEST_ASSERT_EQUAL_STRING("RTL_CPlusCmd_IntrMitigate            0x000000e0 0x00002000",
                             dump_lines[56]);
    dump_n = 0;
    rtl_dump_phy(&dev.hw, collect, NULL);
    TEST_ASSERT_EQUAL_INT(32, dump_n);
    TEST_ASSERT_EQUAL_STRING("PHY_REG00 0 0x1140", dump_lines[0]);
    TEST_ASSERT_EQUAL_STRING("PHY_REG09 9 0x0200", dump_lines[9]);
    TEST_ASSERT_EQUAL_STRING("PHY_REG31 31 0x0000", dump_lines[31]);
}


static void test_rtl_rx_csum_decode_matches_r8168(void)
{
    /* ICMP over IPv4: IP good, no L4 type -> not checked. Stray L4 fail
     * bits without a type bit (seen on hardware) are not failures. */
    TEST_ASSERT_EQUAL_INT(RTL_RX_CSUM_NONE, rtl_rx_csum_status(RTL_RX_TCPF | RTL_RX_UDPF, RTL_RX_V4F));
    TEST_ASSERT_EQUAL_INT(RTL_RX_CSUM_OK, rtl_rx_csum_status(RTL_RX_TCPT, RTL_RX_V4F));
    TEST_ASSERT_EQUAL_INT(RTL_RX_CSUM_BAD, rtl_rx_csum_status(RTL_RX_TCPT | RTL_RX_TCPF, RTL_RX_V4F));
    TEST_ASSERT_EQUAL_INT(RTL_RX_CSUM_OK, rtl_rx_csum_status(RTL_RX_UDPT, RTL_RX_V6F));
    TEST_ASSERT_EQUAL_INT(RTL_RX_CSUM_BAD, rtl_rx_csum_status(RTL_RX_UDPT | RTL_RX_UDPF, RTL_RX_V4F));
    TEST_ASSERT_EQUAL_INT(RTL_RX_CSUM_BAD, rtl_rx_csum_status(RTL_RX_TCPT | RTL_RX_IPF, RTL_RX_V4F));
    TEST_ASSERT_EQUAL_INT(RTL_RX_CSUM_NONE, rtl_rx_csum_status(RTL_RX_TCPT, 0));   /* ARP etc. */
}


/* ---- iteration 2 ---- */
static void test_rtl_reset_cmdreset_precedes_ring_writes(void)
{
    dev_up();
    nic.first_reset_seq = 0;
    nic.mark = true;
    first_arm_seq = 0;
    watch_arm = true;
    TEST_ASSERT_EQUAL_INT(RTL_OK, rtl_dev_reset(&dev, RTL_RESET_MANUAL));
    watch_arm = false;
    nic.mark = false;
    TEST_ASSERT_TRUE(nic.first_reset_seq != 0);
    TEST_ASSERT_TRUE(first_arm_seq != 0);
    TEST_ASSERT_TRUE(nic.first_reset_seq < first_arm_seq);   /* chip stopped first */
    /* A stuck CmdReset: failure, no ring touched, not counted as a reset. */
    dev_up();
    nic.reset_stuck = true;
    first_arm_seq = 0;
    watch_arm = true;
    uint64_t resets = dev.st.resets;
    TEST_ASSERT_EQUAL_INT(RTL_E_TIMEOUT, rtl_dev_reset(&dev, RTL_RESET_MANUAL));
    watch_arm = false;
    TEST_ASSERT_EQUAL_UINT32(0, first_arm_seq);          /* rings untouched */
    TEST_ASSERT_EQUAL_UINT64(resets, dev.st.resets);     /* not a success */
    TEST_ASSERT_EQUAL_UINT64(1, dev.st.reset_failures);
    TEST_ASSERT_TRUE(dev.state != RTL_ST_RUNNING);
    nic.reset_stuck = false;
}

static uint32_t nobuf_reported;
static void count_nobuf(uint32_t n)
{
    nobuf_reported += n;
}

static void test_rtl_rx_no_buffer_events_reported_from_poll(void)
{
    dev_up();
    dev.rx_no_buffers = count_nobuf;
    nobuf_reported = 0;
    w16(RTL_INTR_STATUS, RTL_INT_RX_DESC_UNAV);
    rtl_dev_irq(&dev);
    TEST_ASSERT_EQUAL_UINT32(0, nobuf_reported);          /* not from the IRQ */
    (void)rtl_dev_tx_reap(&dev);
    TEST_ASSERT_EQUAL_UINT32(1, nobuf_reported);
    /* RxFIFOOver is outside IntrMask: the watch step samples and acks it. */
    w16(RTL_INTR_STATUS, RTL_INT_RX_FIFO_OVER);
    (void)rtl_dev_watch(&dev, 0);
    TEST_ASSERT_EQUAL_HEX16(0, r16(RTL_INTR_STATUS));
    (void)rtl_dev_tx_reap(&dev);
    TEST_ASSERT_EQUAL_UINT32(2, nobuf_reported);
}

static void test_rtl_recv_drops_frame_longer_than_buffer(void)
{
    dev_up();
    uint8_t p[64] = { 0 }, out[2048];
    nic_rx(0, p, sizeof(p), 0, 0);
    t_rxd[0].opts1 = (t_rxd[0].opts1 & ~RTL_RX_LEN_MASK) | 1700u;   /* > 1522 */
    nic_rx(1, p, 60, 0, 0);
    TEST_ASSERT_EQUAL_INT(60, rtl_dev_recv(&dev, out, sizeof(out)));
    TEST_ASSERT_EQUAL_UINT64(1, dev.st.rx_length_errors);
}

static void test_rtl_send_on_dead_chip_reports_no_device(void)
{
    dev_up();
    uint8_t f[64] = { 0 };
    rtl_dev_mark_down(&dev);
    TEST_ASSERT_EQUAL_UINT32(RTL_ST_DOWN, dev.state);
    TEST_ASSERT_EQUAL_INT(RTL_E_DEAD, rtl_dev_send(&dev, f, sizeof(f)));
    dev_up();
    nic.dead = true;
    w16(RTL_INTR_STATUS, 0);
    rtl_dev_irq(&dev);
    TEST_ASSERT_EQUAL_INT(RTL_E_DEAD, rtl_dev_send(&dev, f, sizeof(f)));
}

static void test_rtl_mark_down_reports_carrier_once(void)
{
    dev_up();
    nic.regs[RTL_PHYSTATUS] = 0xF3;
    (void)rtl_dev_link_check(&dev);
    uint32_t n = nic.mmio_accesses;
    rtl_dev_mark_down(&dev);
    rtl_dev_mark_down(&dev);
    TEST_ASSERT_EQUAL_INT(1, link_events_down);
    TEST_ASSERT_EQUAL_UINT32(n, nic.mmio_accesses);       /* no register access */
    TEST_ASSERT_EQUAL_INT(RTL_RESET_NONE, rtl_dev_watch(&dev, 0));
    /* Re-open brings it back. */
    TEST_ASSERT_EQUAL_INT(RTL_OK, rtl_dev_open(&dev));
    TEST_ASSERT_EQUAL_UINT32(RTL_ST_RUNNING, dev.state);
}

static void test_rtl_eri_timeout_writes_nothing(void)
{
    dev_setup();
    nic.eri[0x1B0] = 0x00;
    nic.eri_stuck = true;
    uint32_t w = nic.eri_writes;
    rtl_hw_eee_enable(&dev.hw);
    TEST_ASSERT_EQUAL_UINT32(w, nic.eri_writes);          /* RMW skipped */
    TEST_ASSERT_EQUAL_HEX8(0x00, nic.eri[0x1B0]);
    TEST_ASSERT_TRUE(dev.hw.flag_timeouts > 0);
    nic.eri_stuck = false;
}

static void test_rtl_mmd_dump_and_window_restore(void)
{
    dev_setup();
    nic.mmd[3][1] = 0x0040;                     /* through the window */
    nic.phy_ocp[0xA5C4 / 2] = 0x0006;           /* EEE regs: vendor OCP */
    nic.phy_ocp[0xA5D0 / 2] = 0x0006;
    nic.phy_ocp[0xA5D2 / 2] = 0x0006;
    memcpy(&nic.eri[0x1E0], "\x78\x56\x34\x12", 4);
    nic.phy_ocp[0xA41A / 2] = 0x0007;
    nic.mmd_ctl = 0x0007;
    dump_n = 0;
    memset(dump_lines, 0, sizeof(dump_lines));
    rtl_dump_mmd(&dev.hw, collect, NULL);
    TEST_ASSERT_EQUAL_INT(5, dump_n);
    TEST_ASSERT_EQUAL_STRING("MMD3.1 3.1 0x0040", dump_lines[0]);
    TEST_ASSERT_EQUAL_STRING("MMD3.20 3.20 0x0006", dump_lines[1]);
    TEST_ASSERT_EQUAL_STRING("MMD7.60 7.60 0x0006", dump_lines[2]);
    TEST_ASSERT_EQUAL_STRING("MMD7.61 7.61 0x0006", dump_lines[3]);
    TEST_ASSERT_EQUAL_STRING("ERI 0x1E0 0x12345678", dump_lines[4]);
    TEST_ASSERT_EQUAL_HEX16(0x0007, nic.mmd_ctl);         /* window restored */
}

/* Frame builders for the checksum tests. */
static size_t build_ipv4(uint8_t *f, uint8_t proto, size_t l4len)
{
    memset(f, 0, 14 + 20 + l4len);
    f[12] = 0x08;
    f[13] = 0x00;
    uint8_t *ip = f + 14;
    ip[0] = 0x45;
    uint16_t tot = (uint16_t)(20 + l4len);
    ip[2] = (uint8_t)(tot >> 8);
    ip[3] = (uint8_t)tot;
    ip[8] = 64;
    ip[9] = proto;
    ip[12] = 192; ip[13] = 168; ip[14] = 4; ip[15] = 93;
    ip[16] = 192; ip[17] = 168; ip[18] = 4; ip[19] = 136;
    return 14 + 20 + l4len;
}

static void test_rtl_tx_csum_ipv4_tcp_udp_and_ipv6(void)
{
    uint8_t f[200];
    /* IPv4 TCP, 20-byte header + 10 payload: IPCS|TCPCS, no offset bits. */
    size_t n = build_ipv4(f, 6, 30);
    uint32_t o = rtl_tx_csum_prepare(f, n);
    TEST_ASSERT_EQUAL_HEX32(RTL_TD1_IPV4_CS | RTL_TD1_TCP_CS, o);
    /* Seed: 0xC0A8+0x045D+0xC0A8+0x0488+6+30 folded. */
    uint32_t sum = 0xC0A8u + 0x045Du + 0xC0A8u + 0x0488u + 6u + 30u;
    while (sum >> 16) {
        sum = (sum & 0xFFFFu) + (sum >> 16);
    }
    TEST_ASSERT_EQUAL_HEX16(sum, (uint16_t)((f[14 + 20 + 16] << 8) | f[14 + 20 + 17]));
    /* IPv4 UDP: seed at offset 6 of the UDP header. */
    n = build_ipv4(f, 17, 16);
    o = rtl_tx_csum_prepare(f, n);
    TEST_ASSERT_EQUAL_HEX32(RTL_TD1_IPV4_CS | RTL_TD1_UDP_CS, o);
    TEST_ASSERT_TRUE(f[14 + 20 + 6] != 0 || f[14 + 20 + 7] != 0);
    /* IPv4 ICMP: no offload bits, IP header checksum computed in place. */
    n = build_ipv4(f, 1, 8);
    o = rtl_tx_csum_prepare(f, n);
    TEST_ASSERT_EQUAL_HEX32(0, o);
    uint32_t hs = 0;
    for (int i = 0; i < 20; i += 2) {
        hs += (uint32_t)((f[14 + i] << 8) | f[15 + i]);
    }
    while (hs >> 16) {
        hs = (hs & 0xFFFFu) + (hs >> 16);
    }
    TEST_ASSERT_EQUAL_HEX16(0xFFFF, hs);                    /* header verifies */
    /* IPv4 fragment of TCP: IP checksum only. */
    n = build_ipv4(f, 6, 30);
    f[14 + 6] = 0x20;                                        /* MF */
    TEST_ASSERT_EQUAL_HEX32(0, rtl_tx_csum_prepare(f, n));
    /* IPv6 TCP: IPV6F|TCPCS + transport offset 54 << 18. */
    memset(f, 0, sizeof(f));
    f[12] = 0x86;
    f[13] = 0xDD;
    f[14] = 0x60;
    f[14 + 5] = 20;                                          /* payload length */
    f[14 + 6] = 6;
    o = rtl_tx_csum_prepare(f, 14 + 40 + 20);
    TEST_ASSERT_EQUAL_HEX32(RTL_TD1_IPV6_CS | RTL_TD1_TCP_CS | (54u << RTL_TD1_TCPHO_SHIFT), o);
    /* ARP: nothing. */
    memset(f, 0, sizeof(f));
    f[12] = 0x08;
    f[13] = 0x06;
    TEST_ASSERT_EQUAL_HEX32(0, rtl_tx_csum_prepare(f, 60));
}

static void test_rtl_send_sets_csum_bits_in_descriptor(void)
{
    dev_up();
    dev.cfg.tx_csum = true;
    uint8_t f[200];
    size_t n = build_ipv4(f, 6, 20);                         /* 54 bytes: not padded */
    TEST_ASSERT_EQUAL_INT(RTL_OK, rtl_dev_send(&dev, f, n));
    TEST_ASSERT_EQUAL_HEX32(RTL_TD1_IPV4_CS | RTL_TD1_TCP_CS, t_txd[0].opts2);
    TEST_ASSERT_EQUAL_UINT32(n, t_txd[0].opts1 & RTL_TX_LEN_MASK);
    TEST_ASSERT_EQUAL_UINT64(1, dev.st.tx_csum_offloaded);
}

static void test_rtl_rx_csum_offload_drops_bad_frames(void)
{
    dev_up();
    dev.cfg.rx_csum = true;
    uint8_t p[80] = { 0 }, out[2048];
    nic_rx(0, p, sizeof(p), RTL_RX_TCPT | RTL_RX_TCPF, RTL_RX_V4F);
    nic_rx(1, p, sizeof(p), RTL_RX_TCPT, RTL_RX_V4F);
    TEST_ASSERT_EQUAL_INT(80, rtl_dev_recv(&dev, out, sizeof(out)));
    TEST_ASSERT_EQUAL_UINT64(1, dev.st.rx_csum_hw_bad);
    TEST_ASSERT_EQUAL_UINT64(1, dev.st.rx_errors);
    TEST_ASSERT_EQUAL_UINT32(2, dev.rx.cur);
}

static void test_rtl_irq_counts_rx_tx_errors(void)
{
    dev_up();
    w16(RTL_INTR_STATUS, RTL_INT_RX_ERR | RTL_INT_TX_ERR);
    rtl_dev_irq(&dev);
    TEST_ASSERT_EQUAL_UINT64(1, dev.st.irq_rx_err);
    TEST_ASSERT_EQUAL_UINT64(1, dev.st.irq_tx_err);
    TEST_ASSERT_EQUAL_HEX16(0, r16(RTL_INTR_STATUS));
}

static void test_rtl_eee_report_in_ethtool_layout(void)
{
    dev_up();                                   /* EEE enabled by the bring-up */
    nic.phy_ocp[0xA5C4 / 2] = 0x0006;           /* MMD 3.20 */
    nic.phy_ocp[0xA5D2 / 2] = 0x0006;           /* link partner */
    nic.regs[RTL_PHYSTATUS] = 0xF3;
    dump_n = 0;
    memset(dump_lines, 0, sizeof(dump_lines));
    rtl_dump_eee(&dev.hw, "eth0", collect, NULL);
    TEST_ASSERT_EQUAL_INT(9, dump_n);
    TEST_ASSERT_EQUAL_STRING("EEE settings for eth0:", dump_lines[0]);
    TEST_ASSERT_EQUAL_STRING("\tEEE status: enabled - active", dump_lines[1]);
    TEST_ASSERT_EQUAL_STRING("\tTx LPI: 12 (us)", dump_lines[2]);   /* 1546 * 8 ns */
    TEST_ASSERT_EQUAL_STRING("\tSupported EEE link modes:  100baseT/Full", dump_lines[3]);
    TEST_ASSERT_EQUAL_STRING("\t                           1000baseT/Full", dump_lines[4]);
    TEST_ASSERT_EQUAL_STRING("\tAdvertised EEE link modes:  100baseT/Full", dump_lines[5]);
    TEST_ASSERT_EQUAL_STRING("\t                            1000baseT/Full", dump_lines[6]);
    TEST_ASSERT_EQUAL_STRING("\tLink partner advertised EEE link modes:  100baseT/Full",
                             dump_lines[7]);
    TEST_ASSERT_EQUAL_STRING("\t                                         1000baseT/Full",
                             dump_lines[8]);
    /* No partner support: enabled but inactive. */
    nic.phy_ocp[0xA5D2 / 2] = 0;
    struct rtl_eee e;
    rtl_eee_read(&dev.hw, &e);
    TEST_ASSERT_TRUE(e.enabled);
    TEST_ASSERT_FALSE(e.active);
    dump_n = 0;
    rtl_dump_eri_1e0(&dev.hw, collect, NULL);
    TEST_ASSERT_EQUAL_INT(1, dump_n);
    TEST_ASSERT_EQUAL_STRING("ERI 0x1E0 0x00000000", dump_lines[0]);
}

/* BMSR / ANER: the first read returns the latched value (link-down
 * latch, page received); the dump reports the second, current read. */
static void test_rtl_dump_phy_reports_second_read_of_latched_regs(void)
{
    dev_setup();
    nic.phy_ocp[0xA402 / 2] = 0x79AD;            /* BMSR now: link up */
    nic.phy_ocp[0xA40C / 2] = 0x006D;            /* ANER now */
    nic.latch_reads[1] = 1;
    nic.latched_val[1] = 0x79A9;                 /* latched link-down */
    nic.latch_reads[6] = 1;
    nic.latched_val[6] = 0x006F;                 /* latched page received */
    dump_n = 0;
    memset(dump_lines, 0, sizeof(dump_lines));
    rtl_dump_phy(&dev.hw, collect, NULL);
    TEST_ASSERT_EQUAL_STRING("PHY_REG01 1 0x79AD", dump_lines[1]);
    TEST_ASSERT_EQUAL_STRING("PHY_REG06 6 0x006D", dump_lines[6]);
    TEST_ASSERT_EQUAL_INT(0, nic.latch_reads[1]);
    TEST_ASSERT_EQUAL_INT(0, nic.latch_reads[6]);
}

/* Firmware left magic-packet and LinkUp wake armed: the open disarms
 * them (and relocks Cfg9346), so Wake-on reads "d". */
static void test_rtl_open_disarms_firmware_wol(void)
{
    dev_setup();
    nic.regs[0x52] = 0xCF;                       /* PMEnable */
    nic.regs[RTL_CONFIG3] = 0x70;                /* LinkUp, Magic */
    nic.regs[RTL_CONFIG5] = 0x72;                /* UWF, MWF, BWF, LanWake */
    nic.eri[0xDE] = 0x01;
    TEST_ASSERT_EQUAL_INT(RTL_OK, rtl_dev_open(&dev));
    TEST_ASSERT_EQUAL_HEX8(0, nic.regs[RTL_CONFIG3] & 0x30u);
    TEST_ASSERT_EQUAL_HEX8(0, nic.regs[RTL_CONFIG5] & 0x70u);
    TEST_ASSERT_EQUAL_HEX8(0, nic.eri[0xDE] & 0x01u);
    TEST_ASSERT_EQUAL_HEX8(0, nic.regs[RTL_CFG9346] & RTL_CFG9346_UNLOCK);
    char b[8];
    rtl_wol_string(&dev.hw, b, sizeof(b));
    TEST_ASSERT_EQUAL_STRING("d", b);
}

/* `rtl speed`: one full-duplex mode advertised, autoneg restarted;
 * auto restores every mode; anything else refused. */
static void test_rtl_phy_advertise_modes(void)
{
    dev_setup();
    TEST_ASSERT_EQUAL_INT(RTL_OK, rtl_hw_phy_advertise(&dev.hw, 100));
    TEST_ASSERT_EQUAL_HEX16(0x0100, nic.phy_ocp[0xA408 / 2] & 0x01E0u);
    TEST_ASSERT_EQUAL_HEX16(0, nic.phy_ocp[0xA412 / 2] & 0x0300u);
    TEST_ASSERT_EQUAL_HEX16(0x0C00, nic.phy_ocp[0xA408 / 2] & 0x0C00u);   /* pause kept */
    TEST_ASSERT_EQUAL_HEX16(0x1200, nic.phy_ocp[0xA400 / 2] & 0x1200u);   /* ANEN|ANRESTART */
    TEST_ASSERT_EQUAL_INT(RTL_OK, rtl_hw_phy_advertise(&dev.hw, 10));
    TEST_ASSERT_EQUAL_HEX16(0x0040, nic.phy_ocp[0xA408 / 2] & 0x01E0u);
    TEST_ASSERT_EQUAL_INT(RTL_OK, rtl_hw_phy_advertise(&dev.hw, 1000));
    TEST_ASSERT_EQUAL_HEX16(0, nic.phy_ocp[0xA408 / 2] & 0x01E0u);
    TEST_ASSERT_EQUAL_HEX16(0x0200, nic.phy_ocp[0xA412 / 2] & 0x0300u);
    TEST_ASSERT_EQUAL_INT(RTL_OK, rtl_hw_phy_advertise(&dev.hw, 0));
    TEST_ASSERT_EQUAL_HEX16(0x01E0, nic.phy_ocp[0xA408 / 2] & 0x01E0u);
    TEST_ASSERT_EQUAL_HEX16(0x0200, nic.phy_ocp[0xA412 / 2] & 0x0300u);
    TEST_ASSERT_EQUAL_INT(RTL_E_INVAL, rtl_hw_phy_advertise(&dev.hw, 2500));
}

static void test_rtl_wol_string_matches_hardware_bits(void)
{
    dev_setup();
    char b[8];
    nic.regs[0x52] = 0xCF;              /* Config1 PMEnable (Linux dump) */
    nic.regs[RTL_CONFIG3] = 0x60;       /* MagicPacket */
    nic.regs[RTL_CONFIG5] = 0x02;       /* LanWake only */
    rtl_wol_string(&dev.hw, b, sizeof(b));
    TEST_ASSERT_EQUAL_STRING("g", b);
    nic.regs[RTL_CONFIG3] = 0x70;
    nic.regs[RTL_CONFIG5] = 0x72;
    rtl_wol_string(&dev.hw, b, sizeof(b));
    TEST_ASSERT_EQUAL_STRING("pumbg", b);
    nic.regs[0x52] = 0xCE;
    rtl_wol_string(&dev.hw, b, sizeof(b));
    TEST_ASSERT_EQUAL_STRING("d", b);
}

/* ---- iteration 3 ---- */
static void test_rtl_ring_post_multi_owns_first_last(void)
{
    struct rtl_ring r;
    TEST_ASSERT_EQUAL_INT(0, rtl_ring_init(&r, t_txd, T_TX));
    r.cur = r.dirty = T_TX - 2u;                     /* frame wraps the ring */
    uint64_t a[3] = { 0x1000, 0x2000, 0x3000 };
    uint32_t l[3] = { 54, 1000, 460 };
    TEST_ASSERT_EQUAL_INT((int)(T_TX - 2u), rtl_tx_post_multi(&r, a, l, 3, 0xA0000000u));
    TEST_ASSERT_EQUAL_HEX32(RTL_DESC_OWN | RTL_DESC_FIRST_FRAG | 54u, t_txd[T_TX - 2u].opts1);
    TEST_ASSERT_EQUAL_HEX32(RTL_DESC_OWN | RTL_DESC_RING_END | 1000u, t_txd[T_TX - 1u].opts1);
    TEST_ASSERT_EQUAL_HEX32(RTL_DESC_OWN | RTL_DESC_LAST_FRAG | 460u, t_txd[0].opts1);
    TEST_ASSERT_EQUAL_HEX64(0x2000, t_txd[T_TX - 1u].addr);
    TEST_ASSERT_EQUAL_HEX32(0xA0000000u, t_txd[0].opts2);
    TEST_ASSERT_EQUAL_UINT32(T_TX + 1u, r.cur);
    /* Not enough slots: nothing written. */
    r.dirty = r.cur - (T_TX - 2u);                   /* 2 free */
    t_txd[1].opts1 = 0;
    TEST_ASSERT_EQUAL_INT(-1, rtl_tx_post_multi(&r, a, l, 3, 0));
    TEST_ASSERT_EQUAL_HEX32(0, t_txd[1].opts1);
    uint32_t bad[2] = { 10, 0 };
    TEST_ASSERT_EQUAL_INT(-1, rtl_tx_post_multi(&r, a, bad, 2, 0));
}

static uint32_t clean_calls;
static const void *clean_ptrs[8];
static void d_clean_rec(const void *p, size_t n)
{
    (void)n;
    if (clean_calls < 8) {
        clean_ptrs[clean_calls] = p;
    }
    clean_calls++;
}
static const struct rtl_dma_ops t_dma_rec = { d_clean_rec, d_inval, d_to_dma };

static void test_rtl_send_sg_zero_copy_with_header_copy(void)
{
    dev_up();
    dev.dma = &t_dma_rec;
    dev.cfg.tx_csum = true;
    uint8_t full[400], hdr[54];
    (void)build_ipv4(full, 6, 20 + 300);             /* IPv4 TCP, 300 B payload */
    memcpy(hdr, full, sizeof(hdr));
    uint8_t hdr_orig[54];
    memcpy(hdr_orig, hdr, sizeof(hdr));
    static uint8_t p1[200], p2[100];
    memset(p1, 0x5A, sizeof(p1));
    memset(p2, 0xA5, sizeof(p2));
    struct rtl_tx_seg segs[3] = { { hdr, 54 }, { p1, 200 }, { p2, 100 } };
    int token;
    clean_calls = 0;
    TEST_ASSERT_EQUAL_INT(RTL_TX_HELD, rtl_dev_send_sg(&dev, segs, 3, 354, &token));
    /* Header copied into the driver buffer (seed written there only). */
    TEST_ASSERT_EQUAL_MEMORY(hdr_orig, hdr, sizeof(hdr));
    TEST_ASSERT_EQUAL_HEX64(d_to_dma(t_txb[0]), t_txd[0].addr);
    TEST_ASSERT_EQUAL_HEX64(d_to_dma(p1), t_txd[1].addr);
    TEST_ASSERT_EQUAL_HEX64(d_to_dma(p2), t_txd[2].addr);
    TEST_ASSERT_EQUAL_HEX32(RTL_DESC_OWN | RTL_DESC_FIRST_FRAG | 54u, t_txd[0].opts1);
    TEST_ASSERT_EQUAL_HEX32(RTL_DESC_OWN | RTL_DESC_LAST_FRAG | 100u, t_txd[2].opts1);
    for (int i = 0; i < 3; i++) {
        TEST_ASSERT_EQUAL_HEX32(RTL_TD1_IPV4_CS | RTL_TD1_TCP_CS, t_txd[i].opts2);
    }
    /* Every segment cleaned to the PoC: the copy and both payloads. */
    TEST_ASSERT_EQUAL_UINT32(3, clean_calls);
    TEST_ASSERT_EQUAL_PTR(p1, clean_ptrs[1]);
    TEST_ASSERT_EQUAL_PTR(p2, clean_ptrs[2]);
    TEST_ASSERT_TRUE(t_txb[0][14 + 20 + 16] != 0 || t_txb[0][14 + 20 + 17] != 0);
    /* Completion of the first descriptors alone releases nothing. */
    nic_tx_done(0);
    nic_tx_done(1);
    (void)rtl_dev_tx_reap(&dev);
    TEST_ASSERT_EQUAL_INT(0, released);
    nic_tx_done(2);
    (void)rtl_dev_tx_reap(&dev);
    TEST_ASSERT_EQUAL_INT(1, released);
    TEST_ASSERT_EQUAL_PTR(&token, last_released);
    TEST_ASSERT_EQUAL_UINT64(1, dev.st.tx_packets);
    TEST_ASSERT_EQUAL_UINT64(354, dev.st.tx_bytes);
    TEST_ASSERT_EQUAL_UINT64(1, dev.st.tx_sg_frames);
}

static void test_rtl_send_sg_flattens_split_headers(void)
{
    dev_up();
    dev.cfg.tx_csum = true;
    uint8_t frame[120];
    (void)build_ipv4(frame, 17, 8 + 78);             /* UDP, 120 B frame */
    struct rtl_tx_seg segs[2] = { { frame, 20 }, { frame + 20, 100 } };
    int token;
    TEST_ASSERT_EQUAL_INT(RTL_OK, rtl_dev_send_sg(&dev, segs, 2, 120, &token));
    TEST_ASSERT_EQUAL_HEX32(RTL_DESC_OWN | RTL_DESC_FIRST_FRAG | RTL_DESC_LAST_FRAG | 120u,
                            t_txd[0].opts1);
    TEST_ASSERT_EQUAL_HEX32(RTL_TD1_IPV4_CS | RTL_TD1_UDP_CS, t_txd[0].opts2);
    TEST_ASSERT_EQUAL_UINT64(1, dev.st.tx_sg_flattened);
    TEST_ASSERT_NULL(t_txtok[0]);
    TEST_ASSERT_EQUAL_INT(RTL_E_INVAL, rtl_dev_send_sg(&dev, segs, 2, 121, &token));
}

static void test_rtl_held_frames_released_after_reset_and_when_down(void)
{
    dev_up();
    uint8_t full[200], hdr[54];
    (void)build_ipv4(full, 6, 20 + 100);
    memcpy(hdr, full, sizeof(hdr));
    static uint8_t p1[100];
    struct rtl_tx_seg segs[2] = { { hdr, 54 }, { p1, 100 } };
    int t1, t2;
    TEST_ASSERT_EQUAL_INT(RTL_TX_HELD, rtl_dev_send_sg(&dev, segs, 2, 154, &t1));
    TEST_ASSERT_EQUAL_INT(RTL_OK, rtl_dev_reset(&dev, RTL_RESET_MANUAL));
    TEST_ASSERT_EQUAL_INT(0, released);              /* not from the reset */
    (void)rtl_dev_tx_reap(&dev);
    TEST_ASSERT_EQUAL_INT(1, released);              /* from net_poll's reap */
    TEST_ASSERT_EQUAL_PTR(&t1, last_released);
    /* Down (C8 power-off draining, or refused): the NIC may still own the
     * segments, so tx_reap keeps them; only an explicit drop (glue: once
     * the endpoint is quiesced) gives them back, with no register access. */
    TEST_ASSERT_EQUAL_INT(RTL_TX_HELD, rtl_dev_send_sg(&dev, segs, 2, 154, &t2));
    rtl_dev_mark_down(&dev);
    uint32_t n = nic.mmio_accesses;
    (void)rtl_dev_tx_reap(&dev);
    TEST_ASSERT_EQUAL_INT(1, released);
    rtl_dev_tx_drop_held(&dev);
    TEST_ASSERT_EQUAL_INT(2, released);
    TEST_ASSERT_EQUAL_PTR(&t2, last_released);
    TEST_ASSERT_EQUAL_UINT32(n, nic.mmio_accesses);
    TEST_ASSERT_EQUAL_UINT32(dev.tx.cur, dev.tx.dirty);
}

static void test_rtl_diag_token_excludes_reset(void)
{
    dev_up();
    TEST_ASSERT_TRUE(rtl_dev_diag_begin(&dev));
    TEST_ASSERT_EQUAL_INT(RTL_E_BUSY, rtl_dev_reset(&dev, RTL_RESET_MANUAL));
    uint8_t f[64] = { 0 };
    TEST_ASSERT_EQUAL_INT(RTL_E_BUSY, rtl_dev_send(&dev, f, sizeof(f)));
    rtl_dev_diag_end(&dev);
    TEST_ASSERT_EQUAL_INT(RTL_OK, rtl_dev_reset(&dev, RTL_RESET_MANUAL));
}

static void test_rtl_reopen_policy(void)
{
    struct rtl_reopen r;
    memset(&r, 0, sizeof(r));
    /* First open at generation 1. */
    TEST_ASSERT_EQUAL_INT(RTL_REOPEN_TRY, rtl_reopen_decide(&r, true, 1, true, 0));
    TEST_ASSERT_FALSE(rtl_reopen_done(&r, 1, true, 0));
    TEST_ASSERT_EQUAL_INT(RTL_REOPEN_WATCH, rtl_reopen_decide(&r, true, 1, true, 100));
    /* C8 off: mark down, every period, nothing else. */
    TEST_ASSERT_EQUAL_INT(RTL_REOPEN_MARK_DOWN, rtl_reopen_decide(&r, false, 1, true, 200));
    /* pcietrain-style retrain: link up but not usable -> still down. */
    TEST_ASSERT_EQUAL_INT(RTL_REOPEN_MARK_DOWN, rtl_reopen_decide(&r, false, 1, true, 300));
    /* New generation: immediate attempt; failure is logged once, then
     * retried with backoff 200, 400, 800 ... ms. */
    TEST_ASSERT_EQUAL_INT(RTL_REOPEN_TRY, rtl_reopen_decide(&r, true, 2, true, 1000));
    TEST_ASSERT_TRUE(rtl_reopen_done(&r, 2, false, 1000));
    TEST_ASSERT_FALSE(r.open);
    TEST_ASSERT_EQUAL_INT(RTL_REOPEN_NONE, rtl_reopen_decide(&r, true, 2, true, 1100));
    TEST_ASSERT_EQUAL_INT(RTL_REOPEN_TRY, rtl_reopen_decide(&r, true, 2, true, 1200));
    TEST_ASSERT_FALSE(rtl_reopen_done(&r, 2, false, 1200));   /* not logged again */
    TEST_ASSERT_EQUAL_INT(RTL_REOPEN_NONE, rtl_reopen_decide(&r, true, 2, true, 1500));
    TEST_ASSERT_EQUAL_INT(RTL_REOPEN_TRY, rtl_reopen_decide(&r, true, 2, true, 1600));
    for (uint32_t i = 3; i < RTL_REOPEN_MAX; i++) {
        (void)rtl_reopen_done(&r, 2, false, 2000 + i);
    }
    TEST_ASSERT_TRUE(rtl_reopen_done(&r, 2, false, 3000));     /* give-up line */
    TEST_ASSERT_EQUAL_INT(RTL_REOPEN_NONE, rtl_reopen_decide(&r, true, 2, true, 999999));
    /* `rtl reset` forces a try; success is logged as a recovery. */
    rtl_reopen_force(&r, 4000);
    TEST_ASSERT_EQUAL_INT(RTL_REOPEN_TRY, rtl_reopen_decide(&r, true, 2, true, 4000));
    TEST_ASSERT_TRUE(rtl_reopen_done(&r, 2, true, 4000));      /* forced recovery is logged */
    TEST_ASSERT_EQUAL_INT(RTL_REOPEN_WATCH, rtl_reopen_decide(&r, true, 2, true, 4100));
    /* Down or dead at the current generation (refused power-off, failed
     * reset): re-open, not WATCH forever. */
    TEST_ASSERT_EQUAL_INT(RTL_REOPEN_TRY, rtl_reopen_decide(&r, true, 2, false, 4200));
    TEST_ASSERT_FALSE(r.open);
    TEST_ASSERT_TRUE(rtl_reopen_done(&r, 2, false, 4200));
    TEST_ASSERT_EQUAL_INT(RTL_REOPEN_NONE, rtl_reopen_decide(&r, true, 2, false, 4300));
    TEST_ASSERT_EQUAL_INT(RTL_REOPEN_TRY, rtl_reopen_decide(&r, true, 2, false, 4400));
}

static void test_rtl_mmd_window_restore_in_data_mode(void)
{
    dev_setup();
    nic.mmd[3][1] = 0x0044;
    nic.mmd_ctl = 0x4007;                            /* data mode, device 7 */
    nic.phy_ocp[0xA41A / 2] = 0x4007;
    TEST_ASSERT_EQUAL_HEX16(0x0044, rtl_phy_mmd_read(&dev.hw, 3, 1));
    TEST_ASSERT_EQUAL_HEX16(0x4007, nic.mmd_ctl);     /* mode and device back */
}


/* ---- iteration 4: re-open sequence ---- */
static bool f_lost, f_begin_ok = true, f_probe_saw_token, f_probe_saw_lost;
static int f_opens, f_ends;
static struct rtl_reopen f_r;

static bool f_begin(void)
{
    return f_begin_ok;
}

static void f_end(void)
{
    f_ends++;
}

static void f_clear_lost(void)
{
    f_lost = false;
}

static bool f_probe(void)
{
    f_probe_saw_token = dev.dp_owner != 0;
    f_probe_saw_lost = f_lost;
    return !f_lost;            /* a lost bracket reads TxConfig as all-ones */
}

static int f_open(uint32_t gen)
{
    f_opens++;
    int rc = rtl_dev_open(&dev);
    (void)rtl_reopen_done(&f_r, gen, rc == RTL_OK, 0);
    return rc;
}

static const struct rtl_reopen_ops f_ops = { f_begin, f_end, f_clear_lost, f_probe, f_open, NULL };

static void test_rtl_reopen_after_lost_bracket_succeeds(void)
{
    dev_up();
    memset(&f_r, 0, sizeof(f_r));
    f_r.open = true;
    f_r.opened_gen = 1;
    f_lost = true;             /* a reset lost its bracket in generation 1 */
    f_begin_ok = true;
    f_opens = f_ends = 0;
    TEST_ASSERT_EQUAL_INT(RTL_REOPEN_TRY, rtl_reopen_decide(&f_r, true, 2, true, 0));
    TEST_ASSERT_EQUAL_INT(RTL_OK, rtl_reopen_run(&dev, &f_r, &f_ops, 2, 0));
    TEST_ASSERT_FALSE(f_probe_saw_lost);       /* cleared before the probe */
    TEST_ASSERT_TRUE(f_probe_saw_token);       /* rebind under the token */
    TEST_ASSERT_EQUAL_INT(1, f_opens);
    TEST_ASSERT_EQUAL_INT(1, f_ends);
    TEST_ASSERT_TRUE(f_r.open);
    TEST_ASSERT_EQUAL_UINT32(2, f_r.opened_gen);
    TEST_ASSERT_EQUAL_UINT32(RTL_ST_RUNNING, dev.state);
    TEST_ASSERT_EQUAL_UINT32(0, dev.dp_owner);
}

static void test_rtl_reopen_run_busy_and_refused(void)
{
    dev_up();
    memset(&f_r, 0, sizeof(f_r));
    f_lost = false;
    f_opens = f_ends = 0;
    /* A diagnostic holds the token: not an attempt, bracket released. */
    dev.dp_owner = 3;
    f_begin_ok = true;
    TEST_ASSERT_EQUAL_INT(RTL_E_BUSY, rtl_reopen_run(&dev, &f_r, &f_ops, 5, 0));
    TEST_ASSERT_EQUAL_UINT32(0, f_r.attempts);
    TEST_ASSERT_EQUAL_INT(1, f_ends);
    TEST_ASSERT_EQUAL_INT(0, f_opens);
    dev.dp_owner = 0;
    /* C8 not usable: a failed attempt, nothing touched. */
    f_begin_ok = false;
    uint32_t n = nic.mmio_accesses;
    TEST_ASSERT_EQUAL_INT(RTL_E_DEAD, rtl_reopen_run(&dev, &f_r, &f_ops, 5, 0));
    TEST_ASSERT_EQUAL_UINT32(1, f_r.attempts);
    TEST_ASSERT_EQUAL_UINT32(n, nic.mmio_accesses);
    TEST_ASSERT_EQUAL_INT(1, f_ends);
    f_begin_ok = true;
}

static void test_rtl_send_sg_runt_takes_padding_copy_path(void)
{
    dev_up();
    dev.cfg.tx_csum = true;
    static uint8_t a[30], b[12];                 /* 42 B, not IP */
    memset(a, 0x11, sizeof(a));
    memset(b, 0x22, sizeof(b));
    a[12] = 0x88;
    a[13] = 0xB5;                                /* local experimental ethertype */
    struct rtl_tx_seg segs[2] = { { a, 30 }, { b, 12 } };
    int token;
    TEST_ASSERT_EQUAL_INT(RTL_OK, rtl_dev_send_sg(&dev, segs, 2, 42, &token));
    TEST_ASSERT_EQUAL_UINT32(60u, t_txd[0].opts1 & RTL_TX_LEN_MASK);
    TEST_ASSERT_TRUE((t_txd[0].opts1 & RTL_DESC_LAST_FRAG) != 0);
    TEST_ASSERT_NULL(t_txtok[0]);
    TEST_ASSERT_EQUAL_HEX8(0x22, t_txb[0][41]);
    TEST_ASSERT_EQUAL_HEX8(0x00, t_txb[0][59]);  /* zero padding */
    TEST_ASSERT_EQUAL_UINT64(0, dev.st.tx_sg_frames);
}

static void test_rtl_same_generation_reopens_are_capped(void)
{
    struct rtl_reopen r;
    memset(&r, 0, sizeof(r));
    TEST_ASSERT_EQUAL_INT(RTL_REOPEN_TRY, rtl_reopen_decide(&r, true, 1, true, 0));
    (void)rtl_reopen_done(&r, 1, true, 0);
    /* Opens fine, dies again, every time. */
    for (uint32_t i = 0; i < RTL_REOPEN_MAX; i++) {
        TEST_ASSERT_EQUAL_INT(RTL_REOPEN_TRY, rtl_reopen_decide(&r, true, 1, false, 100 * i));
        (void)rtl_reopen_done(&r, 1, true, 100 * i);
    }
    TEST_ASSERT_EQUAL_INT(RTL_REOPEN_NONE, rtl_reopen_decide(&r, true, 1, false, 5000));
    /* `rtl reset` forces another round; a new generation starts afresh. */
    rtl_reopen_force(&r, 6000);
    TEST_ASSERT_EQUAL_INT(RTL_REOPEN_TRY, rtl_reopen_decide(&r, true, 1, false, 6000));
    (void)rtl_reopen_done(&r, 1, true, 6000);
    TEST_ASSERT_EQUAL_INT(RTL_REOPEN_TRY, rtl_reopen_decide(&r, true, 2, true, 7000));
    (void)rtl_reopen_done(&r, 2, true, 7000);
    TEST_ASSERT_EQUAL_UINT32(0, r.same_gen_reopens);
}

static void test_rtl_rebind_keeps_io_pointer(void)
{
    dev_up();
    const struct rtl_io *before = dev.hw.io;
    dev.hw.chip.supported = true;
    rtl_hw_rebind(&dev.hw, &fake_io);
    TEST_ASSERT_EQUAL_PTR(before, dev.hw.io);
    TEST_ASSERT_TRUE(dev.hw.chip.supported);     /* not zeroed */
    TEST_ASSERT_EQUAL_HEX16(0xA400, dev.hw.ocp_base);
}

/* #25 cable re-plug: frames posted while the carrier was down sat
 * NIC-owned and the 8168 never sent them after link-up (TX timeout
 * reset 5 s later). The driver now stops TX on link down, clears the
 * rings in the watch step (r8168 link_down_patch) and opens the carrier
 * only after the link-up patch, so recovery needs no reset. */
static void test_rtl_link_down_stops_tx_and_clears_ring_without_tx_timeout(void)
{
    dev_up();
    uint8_t f[64] = { 0 };
    TEST_ASSERT_EQUAL_INT(RTL_OK, rtl_dev_send(&dev, f, sizeof(f)));   /* never completes */
    TEST_ASSERT_TRUE((t_txd[0].opts1 & RTL_DESC_OWN) != 0);
    nic.regs[RTL_PHYSTATUS] = 0;                                        /* cable out */
    w16(RTL_INTR_STATUS, RTL_INT_LINKCHG);
    rtl_dev_irq(&dev);
    TEST_ASSERT_FALSE(rtl_dev_carrier(&dev));
    TEST_ASSERT_EQUAL_INT(1, link_events_down);
    TEST_ASSERT_EQUAL_INT(RTL_E_NO_CARRIER, rtl_dev_send(&dev, f, sizeof(f)));
    TEST_ASSERT_EQUAL_UINT64(1, dev.st.tx_no_carrier);
    TEST_ASSERT_EQUAL_UINT32(1, dev.tx.cur);                           /* nothing posted */
    TEST_ASSERT_EQUAL_INT(RTL_RESET_NONE, rtl_dev_watch(&dev, 100));
    TEST_ASSERT_EQUAL_UINT64(1, dev.st.link_resets);
    TEST_ASSERT_EQUAL_UINT64(0, dev.st.resets);
    TEST_ASSERT_EQUAL_UINT32(dev.tx.cur, dev.tx.dirty);                /* ring cleared */
    TEST_ASSERT_EQUAL_HEX32(0, t_txd[0].opts1 & RTL_DESC_OWN);
    TEST_ASSERT_EQUAL_UINT32(RTL_ST_RUNNING, dev.state);
    /* Link down for a while: still no reset, nothing posted. */
    TEST_ASSERT_EQUAL_INT(RTL_RESET_NONE, rtl_dev_watch(&dev, 100 + 2 * RTL_TX_TIMEOUT_MS));
    TEST_ASSERT_EQUAL_UINT64(1, dev.st.link_resets);
    /* Cable back: the IRQ sees the link, the next watch step runs the
     * link-up patch and opens the carrier; the first frame goes out. */
    nic.regs[RTL_PHYSTATUS] = 0xF3;
    w16(RTL_INTR_STATUS, RTL_INT_LINKCHG);
    rtl_dev_irq(&dev);
    TEST_ASSERT_FALSE(rtl_dev_carrier(&dev));
    TEST_ASSERT_EQUAL_INT(RTL_E_NO_CARRIER, rtl_dev_send(&dev, f, sizeof(f)));
    uint32_t t0 = 200 + 2 * RTL_TX_TIMEOUT_MS;
    nic.regs[RTL_CHIPCMD] = 0;                    /* the restart starts it again */
    TEST_ASSERT_EQUAL_INT(RTL_RESET_NONE, rtl_dev_watch(&dev, t0));
    TEST_ASSERT_TRUE(rtl_dev_carrier(&dev));
    TEST_ASSERT_EQUAL_INT(1, link_events_up);
    /* Two link-edge resets (down: rings cleared; up: MAC restarted), no
     * TX-timeout reset. */
    TEST_ASSERT_EQUAL_UINT64(2, dev.st.link_resets);
    TEST_ASSERT_EQUAL_HEX8(RTL_CMD_TX_ENB | RTL_CMD_RX_ENB, nic.regs[RTL_CHIPCMD]);
    TEST_ASSERT_EQUAL_UINT32(RTL_RESET_LINK_UP, dev.last_reset_reason);
    uint32_t polls = nic.txpoll_writes;
    TEST_ASSERT_EQUAL_INT(RTL_OK, rtl_dev_send(&dev, f, sizeof(f)));
    TEST_ASSERT_EQUAL_UINT32(polls + 1u, nic.txpoll_writes);
    uint32_t slot = rtl_ring_slot(&dev.tx, dev.tx.dirty);
    nic_tx_done(slot);
    TEST_ASSERT_EQUAL_UINT32(1, rtl_dev_tx_reap(&dev));
    TEST_ASSERT_EQUAL_INT(RTL_RESET_NONE, rtl_dev_watch(&dev, t0 + RTL_TX_TIMEOUT_MS));
    TEST_ASSERT_EQUAL_UINT64(0, dev.st.resets);
    TEST_ASSERT_EQUAL_UINT64(0, dev.st.tx_timeouts);
}

/* Cable-absent boot, then hot-plug: nothing may be posted before the
 * first link-up. */
static void test_rtl_no_tx_posted_before_first_link_up(void)
{
    dev_up_nolink();
    uint8_t f[64] = { 0 };
    TEST_ASSERT_EQUAL_INT(RTL_E_NO_CARRIER, rtl_dev_send(&dev, f, sizeof(f)));
    TEST_ASSERT_EQUAL_UINT32(0, dev.tx.cur);
    TEST_ASSERT_EQUAL_INT(RTL_RESET_NONE, rtl_dev_watch(&dev, 0));
    TEST_ASSERT_EQUAL_INT(RTL_RESET_NONE, rtl_dev_watch(&dev, 80000));
    TEST_ASSERT_EQUAL_UINT64(0, dev.st.link_resets);
    nic.regs[RTL_PHYSTATUS] = 0xF3;
    TEST_ASSERT_EQUAL_INT(RTL_RESET_NONE, rtl_dev_watch(&dev, 80100));
    TEST_ASSERT_TRUE(rtl_dev_carrier(&dev));
    TEST_ASSERT_EQUAL_INT(1, link_events_up);
    TEST_ASSERT_EQUAL_UINT64(1, dev.st.link_resets);   /* the link-up restart */
    TEST_ASSERT_EQUAL_INT(RTL_OK, rtl_dev_send(&dev, f, sizeof(f)));
    TEST_ASSERT_EQUAL_UINT32(1, dev.tx.cur);
    TEST_ASSERT_EQUAL_UINT64(0, dev.st.resets);
}

/* Down and up again between two watch steps: the rings are still
 * cleared before the carrier opens. */
static void test_rtl_fast_flap_clears_rings_before_carrier(void)
{
    dev_up();
    uint8_t f[64] = { 0 };
    TEST_ASSERT_EQUAL_INT(RTL_OK, rtl_dev_send(&dev, f, sizeof(f)));
    nic.regs[RTL_PHYSTATUS] = 0;
    w16(RTL_INTR_STATUS, RTL_INT_LINKCHG);
    rtl_dev_irq(&dev);
    nic.regs[RTL_PHYSTATUS] = 0xF3;
    w16(RTL_INTR_STATUS, RTL_INT_LINKCHG);
    rtl_dev_irq(&dev);
    TEST_ASSERT_FALSE(rtl_dev_carrier(&dev));
    TEST_ASSERT_EQUAL_INT(RTL_RESET_NONE, rtl_dev_watch(&dev, 100));
    TEST_ASSERT_EQUAL_UINT64(2, dev.st.link_resets);
    TEST_ASSERT_EQUAL_UINT32(dev.tx.cur, dev.tx.dirty);
    TEST_ASSERT_TRUE(rtl_dev_carrier(&dev));
    TEST_ASSERT_EQUAL_INT(1, link_events_down);
    TEST_ASSERT_EQUAL_INT(1, link_events_up);
}

/* A busy data path defers the link-down ring reset; the carrier stays
 * off until it has run. */
static void test_rtl_link_down_reset_retries_when_busy(void)
{
    dev_up();
    nic.regs[RTL_PHYSTATUS] = 0;
    (void)rtl_dev_link_check(&dev);
    nic.regs[RTL_PHYSTATUS] = 0xF3;
    dev.dp_owner = 1;
    TEST_ASSERT_EQUAL_INT(RTL_RESET_NONE, rtl_dev_watch(&dev, 100));
    TEST_ASSERT_FALSE(rtl_dev_carrier(&dev));
    TEST_ASSERT_EQUAL_UINT64(0, dev.st.link_resets);
    dev.dp_owner = 0;
    TEST_ASSERT_EQUAL_INT(RTL_RESET_NONE, rtl_dev_watch(&dev, 200));
    TEST_ASSERT_EQUAL_UINT64(2, dev.st.link_resets);
    TEST_ASSERT_TRUE(rtl_dev_carrier(&dev));
}

/* A busy data path defers the link-up restart too: no carrier before it. */
static void test_rtl_link_up_restart_retries_when_busy(void)
{
    dev_up_nolink();
    nic.regs[RTL_PHYSTATUS] = 0xF3;
    dev.dp_owner = 1;
    TEST_ASSERT_EQUAL_INT(RTL_RESET_NONE, rtl_dev_watch(&dev, 100));
    TEST_ASSERT_FALSE(rtl_dev_carrier(&dev));
    TEST_ASSERT_EQUAL_INT(0, link_events_up);
    dev.dp_owner = 0;
    TEST_ASSERT_EQUAL_INT(RTL_RESET_NONE, rtl_dev_watch(&dev, 200));
    TEST_ASSERT_TRUE(rtl_dev_carrier(&dev));
    TEST_ASSERT_EQUAL_INT(1, link_events_up);
    TEST_ASSERT_EQUAL_UINT64(1, dev.st.link_resets);
    TEST_ASSERT_EQUAL_UINT64(0, dev.st.resets);
}

/* The SG path is gated too: no descriptor, no held token. */
static void test_rtl_send_sg_refused_without_carrier(void)
{
    dev_up_nolink();
    static uint8_t a[60], b[60];
    struct rtl_tx_seg segs[2] = { { a, 60 }, { b, 60 } };
    int token;
    TEST_ASSERT_EQUAL_INT(RTL_E_NO_CARRIER, rtl_dev_send_sg(&dev, segs, 2, 120, &token));
    TEST_ASSERT_EQUAL_UINT32(0, dev.tx.cur);
    TEST_ASSERT_NULL(t_txtok[0]);
}

static void test_rtl_link_on_takes_carrier_back_if_link_dropped(void)
{
    dev_up_nolink();
    nic.regs[RTL_PHYSTATUS] = 0xF3;
    drop_link_during_up_event = true;
    TEST_ASSERT_EQUAL_INT(RTL_RESET_NONE, rtl_dev_watch(&dev, 100));
    TEST_ASSERT_FALSE(drop_link_during_up_event);
    TEST_ASSERT_FALSE(rtl_dev_carrier(&dev));
    TEST_ASSERT_EQUAL_INT(1, link_events_up);
    TEST_ASSERT_EQUAL_INT(1, link_events_down);       /* the take-back was reported */
    uint8_t f[64] = { 0 };
    TEST_ASSERT_EQUAL_INT(RTL_E_NO_CARRIER, rtl_dev_send(&dev, f, sizeof(f)));
}

static void test_rtl_same_generation_reopens_decay_after_clean_running(void)
{
    struct rtl_reopen r;
    memset(&r, 0, sizeof(r));
    TEST_ASSERT_EQUAL_INT(RTL_REOPEN_TRY, rtl_reopen_decide(&r, true, 1, true, 0));
    (void)rtl_reopen_done(&r, 1, true, 0);
    uint32_t t = 100;
    for (uint32_t i = 0; i < RTL_REOPEN_MAX - 1u; i++) {     /* five transient deaths */
        TEST_ASSERT_EQUAL_INT(RTL_REOPEN_TRY, rtl_reopen_decide(&r, true, 1, false, t));
        (void)rtl_reopen_done(&r, 1, true, t);
        t += 100;
    }
    TEST_ASSERT_EQUAL_UINT32(RTL_REOPEN_MAX - 1u, r.same_gen_reopens);
    /* Clean running, but not long enough: nothing forgiven. */
    TEST_ASSERT_EQUAL_INT(RTL_REOPEN_WATCH, rtl_reopen_decide(&r, true, 1, true, t));
    TEST_ASSERT_EQUAL_INT(RTL_REOPEN_WATCH,
                          rtl_reopen_decide(&r, true, 1, true, t + RTL_REOPEN_DECAY_MS - 1u));
    TEST_ASSERT_EQUAL_UINT32(RTL_REOPEN_MAX - 1u, r.same_gen_reopens);
    TEST_ASSERT_EQUAL_INT(RTL_REOPEN_WATCH,
                          rtl_reopen_decide(&r, true, 1, true, t + RTL_REOPEN_DECAY_MS));
    TEST_ASSERT_EQUAL_UINT32(0, r.same_gen_reopens);
    /* Six more deaths are re-opened again before the cap. */
    t += RTL_REOPEN_DECAY_MS + 100u;
    for (uint32_t i = 0; i < RTL_REOPEN_MAX; i++) {
        TEST_ASSERT_EQUAL_INT(RTL_REOPEN_TRY, rtl_reopen_decide(&r, true, 1, false, t));
        (void)rtl_reopen_done(&r, 1, true, t);
        t += 100;
    }
    TEST_ASSERT_EQUAL_INT(RTL_REOPEN_NONE, rtl_reopen_decide(&r, true, 1, false, t));
}

static void test_rtl_tx_pend_overflow_is_counted(void)
{
    dev_up();
    dev.tx_pend_cap = 1;
    uint8_t full[200], hdr[54];
    (void)build_ipv4(full, 6, 20 + 100);
    memcpy(hdr, full, sizeof(hdr));
    static uint8_t p1[100];
    struct rtl_tx_seg segs[2] = { { hdr, 54 }, { p1, 100 } };
    int t1, t2;
    TEST_ASSERT_EQUAL_INT(RTL_TX_HELD, rtl_dev_send_sg(&dev, segs, 2, 154, &t1));
    TEST_ASSERT_EQUAL_INT(RTL_TX_HELD, rtl_dev_send_sg(&dev, segs, 2, 154, &t2));
    TEST_ASSERT_EQUAL_INT(RTL_OK, rtl_dev_reset(&dev, RTL_RESET_MANUAL));
    TEST_ASSERT_EQUAL_UINT64(1, dev.st.tx_pend_overflow);
    (void)rtl_dev_tx_reap(&dev);
    TEST_ASSERT_EQUAL_INT(1, released);
}

static void test_rtl_tx_reap_unmasks_irq_when_rx_empty(void)
{
    dev_up();
    w16(RTL_INTR_STATUS, RTL_INT_TX_OK);
    rtl_dev_irq(&dev);
    TEST_ASSERT_EQUAL_HEX16(0, r16(RTL_INTR_MASK));
    uint8_t p[60] = { 0 };
    nic_rx(0, p, sizeof(p), 0, 0);              /* a frame still waiting */
    (void)rtl_dev_tx_reap(&dev);
    TEST_ASSERT_EQUAL_HEX16(0, r16(RTL_INTR_MASK));
    uint8_t out[64];
    TEST_ASSERT_EQUAL_INT(60, rtl_dev_recv(&dev, out, sizeof(out)));
    w16(RTL_INTR_STATUS, RTL_INT_TX_OK);
    rtl_dev_irq(&dev);
    (void)rtl_dev_tx_reap(&dev);                /* RX empty now */
    TEST_ASSERT_EQUAL_HEX16(RTL_IRQ_MASK, r16(RTL_INTR_MASK));
    TEST_ASSERT_EQUAL_UINT32(0, dev.irq_masked);
}

int test_suite_rtl8168_hw(void)
{
    UnityBegin("test_rtl8168_hw.c");
    RUN_TEST(test_rtl_chip_identify_8168h);
    RUN_TEST(test_rtl_identify_refines_method_from_d006);
    RUN_TEST(test_rtl_eri_byte_lanes);
    RUN_TEST(test_rtl_mdio_paging_maps_to_phy_ocp);
    RUN_TEST(test_rtl_open_programs_linux_reference_values);
    RUN_TEST(test_rtl_open_reads_mac_with_eri_fallback);
    RUN_TEST(test_rtl_open_refuses_dead_and_unsupported);
    RUN_TEST(test_rtl_send_posts_owned_descriptor_and_rings_doorbell);
    RUN_TEST(test_rtl_tx_full_ring_busy_then_reap_frees);
    RUN_TEST(test_rtl_recv_copies_frame_and_rearms);
    RUN_TEST(test_rtl_recv_drops_errors_vlan_fragments_and_oversize);
    RUN_TEST(test_rtl_rx_vlan_id_decode);
    RUN_TEST(test_rtl_recv_vlan_filter_drops_vid_keeps_priority_tag);
    RUN_TEST(test_rtl_rdu_with_stalled_consumer_raises_no_irq_storm);
    RUN_TEST(test_rtl_recv_budget_and_napi_irq_reenable);
    RUN_TEST(test_rtl_irq_acks_and_reports_link_once);
    RUN_TEST(test_rtl_link_status_reads_no_registers);
    RUN_TEST(test_rtl_irq_spurious_and_dead);
    RUN_TEST(test_rtl_watch_link_on_patch_and_single_event);
    RUN_TEST(test_rtl_recovery_tx_timeout_resets);
    RUN_TEST(test_rtl_recovery_ignores_completed_but_unreaped_tx);
    RUN_TEST(test_rtl_recovery_rx_stall_only_when_nic_owns_head);
    RUN_TEST(test_rtl_syserr_requests_reset_in_watch);
    RUN_TEST(test_rtl_reset_waits_for_data_path_and_requeues);
    RUN_TEST(test_rtl_reset_of_dead_chip_reports_down);
    RUN_TEST(test_rtl_link_decode_table);
    RUN_TEST(test_rtl_mcast_hash_matches_r8168);
    RUN_TEST(test_rtl_dump_formats_match_linux_capture);
    RUN_TEST(test_rtl_tx_reap_unmasks_irq_when_rx_empty);
    RUN_TEST(test_rtl_rx_csum_decode_matches_r8168);
    RUN_TEST(test_rtl_reset_cmdreset_precedes_ring_writes);
    RUN_TEST(test_rtl_rx_no_buffer_events_reported_from_poll);
    RUN_TEST(test_rtl_recv_drops_frame_longer_than_buffer);
    RUN_TEST(test_rtl_send_on_dead_chip_reports_no_device);
    RUN_TEST(test_rtl_mark_down_reports_carrier_once);
    RUN_TEST(test_rtl_eri_timeout_writes_nothing);
    RUN_TEST(test_rtl_mmd_dump_and_window_restore);
    RUN_TEST(test_rtl_tx_csum_ipv4_tcp_udp_and_ipv6);
    RUN_TEST(test_rtl_send_sets_csum_bits_in_descriptor);
    RUN_TEST(test_rtl_rx_csum_offload_drops_bad_frames);
    RUN_TEST(test_rtl_irq_counts_rx_tx_errors);
    RUN_TEST(test_rtl_wol_string_matches_hardware_bits);
    RUN_TEST(test_rtl_dump_phy_reports_second_read_of_latched_regs);
    RUN_TEST(test_rtl_open_disarms_firmware_wol);
    RUN_TEST(test_rtl_phy_advertise_modes);
    RUN_TEST(test_rtl_eee_report_in_ethtool_layout);
    RUN_TEST(test_rtl_ring_post_multi_owns_first_last);
    RUN_TEST(test_rtl_send_sg_zero_copy_with_header_copy);
    RUN_TEST(test_rtl_send_sg_flattens_split_headers);
    RUN_TEST(test_rtl_held_frames_released_after_reset_and_when_down);
    RUN_TEST(test_rtl_diag_token_excludes_reset);
    RUN_TEST(test_rtl_reopen_policy);
    RUN_TEST(test_rtl_mmd_window_restore_in_data_mode);
    RUN_TEST(test_rtl_reopen_after_lost_bracket_succeeds);
    RUN_TEST(test_rtl_reopen_run_busy_and_refused);
    RUN_TEST(test_rtl_tx_pend_overflow_is_counted);
    RUN_TEST(test_rtl_send_sg_runt_takes_padding_copy_path);
    RUN_TEST(test_rtl_same_generation_reopens_are_capped);
    RUN_TEST(test_rtl_rebind_keeps_io_pointer);
    RUN_TEST(test_rtl_link_down_stops_tx_and_clears_ring_without_tx_timeout);
    RUN_TEST(test_rtl_link_on_takes_carrier_back_if_link_dropped);
    RUN_TEST(test_rtl_same_generation_reopens_decay_after_clean_running);
    RUN_TEST(test_rtl_no_tx_posted_before_first_link_up);
    RUN_TEST(test_rtl_fast_flap_clears_rings_before_carrier);
    RUN_TEST(test_rtl_link_down_reset_retries_when_busy);
    RUN_TEST(test_rtl_link_up_restart_retries_when_busy);
    RUN_TEST(test_rtl_send_sg_refused_without_carrier);
    return UnityEnd();
}
