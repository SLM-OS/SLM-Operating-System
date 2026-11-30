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
    uint8_t  eri[0x400];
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
    if (nic.dead) {
        return 0xFFFFu;
    }
    return r16(off);
}

static uint8_t f_rd8(void *ctx, uint32_t off)
{
    (void)ctx;
    nic.mmio_accesses++;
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
    switch (off) {
    case RTL_ERIAR: {
        uint32_t addr = v & 0xFFCu;
        if (v & RTL_ERIAR_FLAG) {
            uint32_t mask = (v >> 12) & 0xFu, d = r32(RTL_ERIDR);
            for (int b = 0; b < 4; b++) {
                if (mask & (1u << b)) {
                    nic.eri[addr + (uint32_t)b] = (uint8_t)(d >> (8 * b));
                }
            }
            w32(RTL_ERIAR, v & ~RTL_ERIAR_FLAG);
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
            if (reg == 0xA420) {
                d = (uint16_t)((d & ~7u) | 3u);     /* PHY state LAN_ON */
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
    if (off == RTL_CHIPCMD) {
        v &= (uint8_t)~RTL_CMD_RESET;              /* reset self-clears */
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
static struct rtl_dev dev;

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

static uint64_t d_to_dma(const void *p)
{
    return (uint64_t)(uintptr_t)p + 0x100000000ull;   /* distinct bus space */
}

static const struct rtl_dma_ops t_dma = { d_clean, d_inval, d_to_dma };

static void on_link(bool up)
{
    if (up) {
        link_events_up++;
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
    dev.link_event = on_link;
    dev.cfg.accept_mcast = true;                 /* as the glue: 224.0.0.1 */
    dev.cfg.mar[1] = 0x80;
    TEST_ASSERT_EQUAL_INT(RTL_OK, rtl_dev_set_rings(&dev, t_txd, T_TX, t_rxd, T_RX));
    cleans = invals = 0;
    link_events_up = link_events_down = 0;
}

static void dev_up(void)
{
    dev_setup();
    TEST_ASSERT_EQUAL_INT(RTL_OK, rtl_dev_open(&dev));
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
    TEST_ASSERT_EQUAL_HEX16(0x0135, RTL_IRQ_MASK);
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

static void test_rtl_recv_drops_errors_vlan_fragments_and_oversize(void)
{
    dev_up();
    uint8_t pkt[100] = { 1 }, out[64];
    nic_rx(0, pkt, 100, RTL_RX_RES | RTL_RX_CRC, 0);
    nic_rx(1, pkt, 100, 0, RTL_RX_VLAN_TAG | 5u);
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
    dev_up();
    TEST_ASSERT_FALSE(rtl_dev_link_up(&dev));
    nic.regs[RTL_PHYSTATUS] = 0xF3;
    w16(RTL_INTR_STATUS, RTL_INT_LINKCHG | RTL_INT_RX_OK);
    rtl_dev_irq(&dev);
    TEST_ASSERT_EQUAL_HEX16(0, r16(RTL_INTR_STATUS));
    TEST_ASSERT_TRUE(rtl_dev_link_up(&dev));
    TEST_ASSERT_EQUAL_INT(1, link_events_up);
    TEST_ASSERT_EQUAL_UINT64(1, dev.st.irq_linkchg);
    TEST_ASSERT_TRUE((dev.pending & RTL_INT_RX_OK) != 0);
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
    TEST_ASSERT_EQUAL_INT(RTL_E_BUSY, rtl_dev_send(&dev, f, sizeof(f)));
    TEST_ASSERT_EQUAL_INT(0, rtl_dev_recv(&dev, out, sizeof(out)));
    uint32_t n = nic.mmio_accesses;
    rtl_dev_irq(&dev);
    (void)rtl_dev_watch(&dev, 100);
    TEST_ASSERT_EQUAL_UINT32(n, nic.mmio_accesses);   /* nothing touched again */
}

static void test_rtl_watch_link_on_patch_and_single_event(void)
{
    dev_up();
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
    w16(RTL_INTR_STATUS, RTL_INT_RX_FIFO_OVER);
    TEST_ASSERT_EQUAL_INT(RTL_RESET_NONE, rtl_dev_watch(&dev, 6000));   /* RX count synced */
    TEST_ASSERT_EQUAL_INT(RTL_RESET_NONE, rtl_dev_watch(&dev, 6100));   /* stall armed */
    TEST_ASSERT_EQUAL_INT(RTL_RESET_NONE, rtl_dev_watch(&dev, 6100 + RTL_RX_STALL_MS - 1u));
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
    return UnityEnd();
}
