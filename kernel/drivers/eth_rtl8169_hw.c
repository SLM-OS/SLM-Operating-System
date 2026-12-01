/*
 * eth_rtl8169_hw.c - Realtek RTL8168H hardware core (#25), portable.
 *
 * See eth_rtl8169_hw.h for the design and the references. Built on
 * every platform so the QEMU suite drives it through a fake register
 * file; only the Jetson glue (eth_rtl8169.c) binds it to real MMIO.
 */

#include "eth_rtl8169_hw.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "kprintf.h"

/* ------------------------------------------------------------------ */
/* Small helpers                                                        */
/* ------------------------------------------------------------------ */
#define BIT(n) (1u << (n))

#define RD8(hw, o)      ((hw)->io->rd8((hw)->io->ctx, (o)))
#define RD16(hw, o)     ((hw)->io->rd16((hw)->io->ctx, (o)))
#define RD32(hw, o)     ((hw)->io->rd32((hw)->io->ctx, (o)))
#define WR8(hw, o, v)   ((hw)->io->wr8((hw)->io->ctx, (o), (uint8_t)(v)))
#define WR16(hw, o, v)  ((hw)->io->wr16((hw)->io->ctx, (o), (uint16_t)(v)))
#define WR32(hw, o, v)  ((hw)->io->wr32((hw)->io->ctx, (o), (uint32_t)(v)))

static void hw_udelay(struct rtl_hw *hw, uint32_t us)
{
    hw->io->udelay(hw->io->ctx, us);
}

static void hw_mdelay(struct rtl_hw *hw, uint32_t ms)
{
    while (ms-- > 0) {
        hw_udelay(hw, 1000);
    }
}

/* Order descriptor reads after the DescOwn check (Linux dma_rmb). */
static inline void rtl_dma_rmb(void)
{
#if defined(__aarch64__)
    __asm__ volatile("dmb oshld" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
#endif
}

/* Normal-memory stores (descriptors, payload cleaned to PoC) complete
 * before the doorbell MMIO write. */
static inline void rtl_dma_wmb_mmio(void)
{
#if defined(__aarch64__)
    __asm__ volatile("dsb st" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
}

#define STAT_INC(dev, f)     __atomic_add_fetch(&(dev)->st.f, 1, __ATOMIC_RELAXED)
#define STAT_ADD(dev, f, n)  __atomic_add_fetch(&(dev)->st.f, (n), __ATOMIC_RELAXED)

/* Poll `off` (32-bit) until (value & mask) != 0 equals want_set. */
static bool poll32(struct rtl_hw *hw, uint32_t off, uint32_t mask, bool want_set,
                   uint32_t delay_us, uint32_t tries)
{
    for (uint32_t i = 0; i < tries; i++) {
        bool set = (RD32(hw, off) & mask) != 0;
        if (set == want_set) {
            return true;
        }
        hw_udelay(hw, delay_us);
    }
    hw->flag_timeouts++;
    return false;
}

/* ------------------------------------------------------------------ */
/* Chip identification                                                  */
/* ------------------------------------------------------------------ */
int rtl_chip_identify(uint32_t txconfig, struct rtl_chip *out)
{
    struct rtl_chip c = { 0 };
    c.txconfig = txconfig;
    c.name = "unknown";
    if (txconfig == 0xFFFFFFFFu) {
        if (out != NULL) {
            *out = c;
        }
        return RTL_E_DEAD;
    }
    c.xid = (uint16_t)((txconfig >> 20) & 0xFCFu);
    /* r8168 rtl8168_get_mac_version: reg = TxConfig & 0x7c800000. */
    uint32_t reg = txconfig & 0x7C800000u;
    uint32_t icver = txconfig & 0x00700000u;
    if (reg == 0x54000000u) {
        c.r8168_cfg = icver == 0 ? 29 : 30;
        c.r8169_mac_ver = 46;      /* mainline: XID 0x541 -> VER_46 */
        c.supported = true;
        c.name = "RTL8168H/8111H";
    }
    if (out != NULL) {
        *out = c;
    }
    return c.supported ? RTL_OK : RTL_E_UNSUPPORTED;
}

void rtl_hw_bind(struct rtl_hw *hw, const struct rtl_io *io)
{
    memset(hw, 0, sizeof(*hw));
    hw->io = io;
    hw->ocp_base = 0xA400;
}

void rtl_hw_rebind(struct rtl_hw *hw, const struct rtl_io *io)
{
    /* No memset: an IRQ handler that sampled the device as running just
     * before it was marked down may still use hw->io; it must never see
     * NULL. The chip fields are refreshed by rtl_hw_identify. */
    __atomic_store_n(&hw->io, io, __ATOMIC_RELEASE);
    hw->ocp_base = 0xA400;
}

int rtl_hw_identify(struct rtl_hw *hw)
{
    int rc = rtl_chip_identify(RD32(hw, RTL_TXCONFIG), &hw->chip);
    if (rc == RTL_OK && hw->chip.r8168_cfg == 30) {
        uint16_t d006 = rtl_mac_ocp_read(hw, 0xD006) & 0xFF00u;
        if (d006 == 0x0100u) {
            hw->chip.r8168_cfg = 35;
        } else if (d006 == 0x0300u) {
            hw->chip.r8168_cfg = 36;
        }
    }
    return rc;
}

/* ------------------------------------------------------------------ */
/* Indirect accessors                                                   */
/* ------------------------------------------------------------------ */
/* ERI (extended GMAC) registers, r8168 rtl8168_eri_read/_write with
 * byte length: `len` bytes at `addr`, within one dword. */
static bool eri_read_ok(struct rtl_hw *hw, uint32_t addr, uint32_t len, uint32_t *out)
{
    uint32_t shift = (addr & 3u) * 8u;
    uint32_t aligned = addr & ~3u;
    if (len == 0 || len > 4 || (addr & 3u) + len > 4) {
        return false;
    }
    WR32(hw, RTL_ERIAR, RTL_ERIAR_EXGMAC | (0xFu << 12) | (aligned & 0xFFFu));
    if (!poll32(hw, RTL_ERIAR, RTL_ERIAR_FLAG, true, 100, 100)) {
        return false;
    }
    uint32_t v = RD32(hw, RTL_ERIDR) >> shift;
    *out = len == 4 ? v : (v & ((1u << (len * 8u)) - 1u));
    return true;
}

uint32_t rtl_eri_read(struct rtl_hw *hw, uint32_t addr, uint32_t len)
{
    uint32_t v = 0xFFFFFFFFu;
    return eri_read_ok(hw, addr, len, &v) ? v : 0xFFFFFFFFu;
}

void rtl_eri_write(struct rtl_hw *hw, uint32_t addr, uint32_t len, uint32_t val)
{
    uint32_t off = addr & 3u;
    if (len == 0 || len > 4 || off + len > 4) {
        return;
    }
    uint32_t mask = ((1u << len) - 1u) << off;
    WR32(hw, RTL_ERIDR, val << (off * 8u));
    WR32(hw, RTL_ERIAR, RTL_ERIAR_FLAG | RTL_ERIAR_EXGMAC | (mask << 12) |
                        ((addr & ~3u) & 0xFFFu));
    (void)poll32(hw, RTL_ERIAR, RTL_ERIAR_FLAG, false, 100, 100);
}

/* Read-modify-write of an ERI field; a read that timed out writes
 * nothing (never feed the all-ones timeout value back to the chip). */
static void eri_modify(struct rtl_hw *hw, uint32_t addr, uint32_t len, uint32_t clear,
                       uint32_t set)
{
    uint32_t v;
    if (eri_read_ok(hw, addr, len, &v)) {
        rtl_eri_write(hw, addr, len, (v & ~clear) | set);
    }
}

uint16_t rtl_mac_ocp_read(struct rtl_hw *hw, uint32_t reg)
{
    WR32(hw, RTL_MACOCP, (reg & 0xFFFEu) << 15);
    return (uint16_t)RD32(hw, RTL_MACOCP);
}

void rtl_mac_ocp_write(struct rtl_hw *hw, uint32_t reg, uint16_t val)
{
    WR32(hw, RTL_MACOCP, RTL_OCP_FLAG | ((reg & 0xFFFEu) << 15) | val);
}

void rtl_mac_ocp_modify(struct rtl_hw *hw, uint32_t reg, uint16_t clear, uint16_t set)
{
    uint16_t v = rtl_mac_ocp_read(hw, reg);
    rtl_mac_ocp_write(hw, reg, (uint16_t)((v & ~clear) | set));
}

uint16_t rtl_phy_ocp_read(struct rtl_hw *hw, uint32_t reg)
{
    WR32(hw, RTL_PHYOCP, (reg & 0xFFFEu) << 15);
    if (!poll32(hw, RTL_PHYOCP, RTL_OCP_FLAG, true, 25, 10)) {
        return 0xFFFFu;
    }
    return (uint16_t)RD32(hw, RTL_PHYOCP);
}

void rtl_phy_ocp_write(struct rtl_hw *hw, uint32_t reg, uint16_t val)
{
    WR32(hw, RTL_PHYOCP, RTL_OCP_FLAG | ((reg & 0xFFFEu) << 15) | val);
    (void)poll32(hw, RTL_PHYOCP, RTL_OCP_FLAG, false, 25, 10);
}

/* r8168g_mdio_write / _read: page select through register 0x1F. */
void rtl_mdio_write(struct rtl_hw *hw, uint32_t reg, uint16_t val)
{
    if (reg == 0x1F) {
        hw->ocp_base = val != 0 ? (uint16_t)(val << 4) : 0xA400;
        return;
    }
    if (hw->ocp_base != 0xA400) {
        reg -= 0x10;
    }
    rtl_phy_ocp_write(hw, hw->ocp_base + reg * 2u, val);
}

uint16_t rtl_mdio_read(struct rtl_hw *hw, uint32_t reg)
{
    if (reg == 0x1F) {
        return hw->ocp_base == 0xA400 ? 0 : (uint16_t)(hw->ocp_base >> 4);
    }
    if (hw->ocp_base != 0xA400) {
        reg -= 0x10;
    }
    return rtl_phy_ocp_read(hw, hw->ocp_base + reg * 2u);
}

void rtl_phy_modify_paged(struct rtl_hw *hw, uint16_t page, uint32_t reg,
                          uint16_t clear, uint16_t set)
{
    rtl_mdio_write(hw, 0x1F, page);
    uint16_t v = rtl_mdio_read(hw, reg);
    rtl_mdio_write(hw, reg, (uint16_t)((v & ~clear) | set));
    rtl_mdio_write(hw, 0x1F, 0);
}

static uint16_t phy_read_paged(struct rtl_hw *hw, uint16_t page, uint32_t reg)
{
    rtl_mdio_write(hw, 0x1F, page);
    uint16_t v = rtl_mdio_read(hw, reg);
    rtl_mdio_write(hw, 0x1F, 0);
    return v;
}

static void phy_write_paged(struct rtl_hw *hw, uint16_t page, uint32_t reg, uint16_t val)
{
    rtl_mdio_write(hw, 0x1F, page);
    rtl_mdio_write(hw, reg, val);
    rtl_mdio_write(hw, 0x1F, 0);
}

/* Page 0x0A43 regs 0x13/0x14: PHY parameter indirect access
 * (r8168g_phy_param / r8168's 0x13+ClearAndSetEthPhyBit(0x14)). */
static void phy_param(struct rtl_hw *hw, uint16_t parm, uint16_t clear, uint16_t set)
{
    rtl_mdio_write(hw, 0x1F, 0x0A43);
    rtl_mdio_write(hw, 0x13, parm);
    uint16_t v = rtl_mdio_read(hw, 0x14);
    rtl_mdio_write(hw, 0x14, (uint16_t)((v & ~clear) | set));
    rtl_mdio_write(hw, 0x1F, 0);
}

uint16_t rtl_phy_std_read(struct rtl_hw *hw, uint32_t reg)
{
    rtl_mdio_write(hw, 0x1F, 0);
    return rtl_mdio_read(hw, reg & 0x1Fu);
}

uint16_t rtl_hw_phy_mcu_code_ver(struct rtl_hw *hw)
{
    rtl_mdio_write(hw, 0x1F, 0x0A43);
    rtl_mdio_write(hw, 0x13, 0x801E);
    uint16_t v = rtl_mdio_read(hw, 0x14);
    rtl_mdio_write(hw, 0x1F, 0);
    return v;
}

uint16_t rtl_ephy_read(struct rtl_hw *hw, uint32_t reg)
{
    WR32(hw, RTL_EPHYAR, (reg & 0x1Fu) << 16);
    if (!poll32(hw, RTL_EPHYAR, RTL_EPHYAR_FLAG, true, 10, 100)) {
        return 0xFFFFu;
    }
    return (uint16_t)RD32(hw, RTL_EPHYAR);
}

void rtl_ephy_write(struct rtl_hw *hw, uint32_t reg, uint16_t val)
{
    WR32(hw, RTL_EPHYAR, RTL_EPHYAR_FLAG | ((reg & 0x1Fu) << 16) | val);
    (void)poll32(hw, RTL_EPHYAR, RTL_EPHYAR_FLAG, false, 10, 100);
    hw_udelay(hw, 10);
}

static void ephy_modify(struct rtl_hw *hw, uint32_t reg, uint16_t clear, uint16_t set)
{
    uint16_t v = rtl_ephy_read(hw, reg);
    rtl_ephy_write(hw, reg, (uint16_t)((v & ~clear) | set));
}

/* The NIC's own view of its PCI config space (function 0). */
static bool csi_read_ok(struct rtl_hw *hw, uint32_t addr, uint32_t *out)
{
    WR32(hw, RTL_CSIAR, (addr & 0xFFFu) | RTL_CSIAR_BYTE_EN);
    bool ok = poll32(hw, RTL_CSIAR, RTL_CSIAR_FLAG, true, 10, 100);
    if (ok) {
        *out = RD32(hw, RTL_CSIDR);
    }
    hw_udelay(hw, 20);                 /* R8168_CHANNEL_EXIT_DELAY_TIME */
    return ok;
}

uint32_t rtl_csi_read(struct rtl_hw *hw, uint32_t addr)
{
    uint32_t v = 0xFFFFFFFFu;
    return csi_read_ok(hw, addr, &v) ? v : 0xFFFFFFFFu;
}

void rtl_csi_write(struct rtl_hw *hw, uint32_t addr, uint32_t val)
{
    WR32(hw, RTL_CSIDR, val);
    WR32(hw, RTL_CSIAR, RTL_CSIAR_FLAG | (addr & 0xFFFu) | RTL_CSIAR_BYTE_EN);
    (void)poll32(hw, RTL_CSIAR, RTL_CSIAR_FLAG, false, 10, 100);
    hw_udelay(hw, 20);
}

static void csi_modify(struct rtl_hw *hw, uint32_t addr, uint32_t clear, uint32_t set)
{
    uint32_t v;
    if (csi_read_ok(hw, addr, &v)) {
        rtl_csi_write(hw, addr, (v & ~clear) | set);
    }
}

uint16_t rtl_phy_mmd_read(struct rtl_hw *hw, uint32_t devad, uint32_t reg)
{
    /* The RTL8168H's internal PHY keeps its EEE MMD registers in vendor
     * OCP space and reads zero through the regs 13/14 window (measured on
     * jetson-nano-2; Linux's MII-ioctl MMD read under r8168 is zero too).
     * Linux's Realtek PHY driver maps them the same way
     * (realtek_main.c rtlgen_read_mmd: RTL_MDIO_PCS_EEE_ABLE 0xa5c4,
     * RTL_MDIO_AN_EEE_ADV 0xa5d0, RTL_MDIO_AN_EEE_LPABLE 0xa5d2). */
    if (devad == 3 && reg == 20) {
        return rtl_phy_ocp_read(hw, 0xA5C4);
    }
    if (devad == 7 && reg == 60) {
        return rtl_phy_ocp_read(hw, 0xA5D0);
    }
    if (devad == 7 && reg == 61) {
        return rtl_phy_ocp_read(hw, 0xA5D2);
    }
    /* Anything else: the clause 22 MMD window: reg 13 = function|devad, reg 14 = address /
     * data (IEEE 802.3 22.2.4.3.11). The window is restored afterwards. */
    rtl_mdio_write(hw, 0x1F, 0);
    uint16_t saved13 = rtl_mdio_read(hw, 13);
    /* In a data mode, reg 14 reads the selected register (and may
     * post-increment the address): it is not read then, and only the
     * mode and device are restored (the selected address becomes ours). */
    bool addr_mode = (saved13 & 0xC000u) == 0;
    uint16_t saved14 = addr_mode ? rtl_mdio_read(hw, 14) : 0;
    rtl_mdio_write(hw, 13, (uint16_t)(devad & 0x1Fu));
    rtl_mdio_write(hw, 14, (uint16_t)reg);
    rtl_mdio_write(hw, 13, (uint16_t)(0x4000u | (devad & 0x1Fu)));
    uint16_t v = rtl_mdio_read(hw, 14);
    rtl_mdio_write(hw, 13, (uint16_t)(saved13 & 0x1Fu));
    if (addr_mode) {
        rtl_mdio_write(hw, 14, saved14);
    }
    rtl_mdio_write(hw, 13, saved13);
    return v;
}

/* ------------------------------------------------------------------ */
/* Bring-up steps                                                       */
/* ------------------------------------------------------------------ */
static void cfg_unlock(struct rtl_hw *hw)
{
    WR8(hw, RTL_CFG9346, RD8(hw, RTL_CFG9346) | RTL_CFG9346_UNLOCK);
}

static void cfg_lock(struct rtl_hw *hw)
{
    WR8(hw, RTL_CFG9346, RD8(hw, RTL_CFG9346) & (uint8_t)~RTL_CFG9346_UNLOCK);
}

static void rx_filter_off(struct rtl_hw *hw)
{
    WR32(hw, RTL_RXCONFIG, RD32(hw, RTL_RXCONFIG) & ~RTL_RX_ACCEPT_MASK);
}

static void rxdv_gate(struct rtl_hw *hw, bool on)
{
    uint8_t v = RD8(hw, RTL_MISC_1);
    WR8(hw, RTL_MISC_1, on ? (v | RTL_MISC1_RXDV_GATE) : (v & (uint8_t)~RTL_MISC1_RXDV_GATE));
    hw_mdelay(hw, 2);
}

static void wait_ll_share_fifo_ready(struct rtl_hw *hw)
{
    for (int i = 0; i < 10; i++) {
        hw_udelay(hw, 100);
        if (RD8(hw, RTL_MCU) & RTL_MCU_LL_RDY) {
            return;
        }
    }
    hw->flag_timeouts++;
}

/* rtl8168_hw_aspm_clkreq_enable(false): ASPM and CLKREQ stay off in
 * the chip (Linux's dump: Config2 bit 7 and Config5 bit 0 clear). */
static void aspm_clkreq_off(struct rtl_hw *hw)
{
    WR8(hw, RTL_CONFIG2, RD8(hw, RTL_CONFIG2) & (uint8_t)~0x80u);
    WR8(hw, RTL_CONFIG5, RD8(hw, RTL_CONFIG5) & (uint8_t)~0x01u);
    hw_udelay(hw, 10);
}

void rtl_hw_irq_off(struct rtl_hw *hw)
{
    WR16(hw, RTL_INTR_MASK, 0);
    WR16(hw, RTL_INTR_STATUS, 0xFFFF);
    WR32(hw, RTL_TIMEINT0, 0);
    WR32(hw, RTL_TIMEINT1, 0);
    WR32(hw, RTL_TIMEINT2, 0);
    WR32(hw, RTL_TIMEINT3, 0);
}

int rtl_hw_nic_reset(struct rtl_hw *hw)
{
    rx_filter_off(hw);
    rxdv_gate(hw, true);
    /* rtl8168_wait_txrx_fifo_empty */
    for (int i = 0; i < 10; i++) {
        hw_udelay(hw, 100);
        if (RD32(hw, RTL_TXCONFIG) & RTL_TXCFG_EMPTY) {
            break;
        }
    }
    for (int i = 0; i < 10; i++) {
        hw_udelay(hw, 100);
        if ((RD8(hw, RTL_MCU) & (RTL_MCU_TX_EMPTY | RTL_MCU_RX_EMPTY)) ==
            (RTL_MCU_TX_EMPTY | RTL_MCU_RX_EMPTY)) {
            break;
        }
    }
    WR8(hw, RTL_CHIPCMD, RTL_CMD_RESET);
    bool done = false;
    for (int i = 0; i < 100; i++) {
        hw_udelay(hw, 100);
        if ((RD8(hw, RTL_CHIPCMD) & RTL_CMD_RESET) == 0) {
            done = true;
            break;
        }
    }
    WR32(hw, RTL_RXCONFIG, RTL_RX_DMA_BURST);
    if (!done) {
        hw->flag_timeouts++;
        return RTL_E_TIMEOUT;
    }
    return RTL_OK;
}

static uint16_t phy_state(struct rtl_hw *hw)
{
    return phy_read_paged(hw, 0x0A42, 0x10) & 0x7u;
}

static void wait_phy_state(struct rtl_hw *hw, uint16_t want)
{
    for (int i = 0; i < 100; i++) {
        if (phy_state(hw) == want) {
            return;
        }
        hw_mdelay(hw, 1);
    }
    hw->flag_timeouts++;
}

int rtl_hw_exit_oob(struct rtl_hw *hw)
{
    rx_filter_off(hw);
    /* RealWoW off (r8168 METHOD_29/30 without ENABLE_REALWOW_SUPPORT). */
    eri_modify(hw, 0x174, 2, BIT(8), BIT(15));
    rtl_mac_ocp_write(hw, 0xE428, 0x0010);

    int rc = rtl_hw_nic_reset(hw);

    WR8(hw, RTL_MCU, RD8(hw, RTL_MCU) & (uint8_t)~RTL_MCU_NOW_IS_OOB);
    rtl_mac_ocp_modify(hw, 0xE8DE, BIT(14), 0);
    wait_ll_share_fifo_ready(hw);
    rtl_mac_ocp_modify(hw, 0xE8DE, 0, BIT(15));
    wait_ll_share_fifo_ready(hw);

    /* UPS resume: wait for PHY state EXT_INI (2), then clear it. */
    if (rtl_mac_ocp_read(hw, 0xD408) & BIT(0)) {
        wait_phy_state(hw, 2);
        rtl_mac_ocp_modify(hw, 0xD408, BIT(0), 0);
    }
    return rc;
}

static bool phy_mcu_patch_request(struct rtl_hw *hw, bool set)
{
    rtl_phy_modify_paged(hw, 0x0B82, 0x10, set ? 0 : BIT(4), set ? BIT(4) : 0);
    rtl_mdio_write(hw, 0x1F, 0x0B80);
    bool ok = false;
    for (int i = 0; i < 1000; i++) {
        bool ready = (rtl_mdio_read(hw, 0x10) & BIT(6)) != 0;
        if (ready == set) {
            ok = true;
            break;
        }
        hw_udelay(hw, 100);
    }
    rtl_mdio_write(hw, 0x1F, 0);
    if (!ok) {
        hw->flag_timeouts++;
    }
    return ok;
}

void rtl_hw_init(struct rtl_hw *hw)
{
    /* HwSuppAspmClkIntrLock */
    WR8(hw, 0xF1, RD8(hw, 0xF1) & (uint8_t)~0x80u);
    cfg_unlock(hw);
    aspm_clkreq_off(hw);
    cfg_lock(hw);

    /* UPS off */
    rtl_mac_ocp_modify(hw, 0xD400, BIT(0), 0);
    /* DMA aggregation off */
    rtl_mac_ocp_modify(hw, 0xE63E, BIT(3) | BIT(2) | BIT(1), 0);
    rtl_mac_ocp_modify(hw, 0xE63E, 0, BIT(0));
    rtl_mac_ocp_modify(hw, 0xE63E, BIT(0), 0);
    rtl_mac_ocp_write(hw, 0xC094, 0);
    rtl_mac_ocp_write(hw, 0xC09E, 0);

    /* OCP PHY power saving off (rtl8168_disable_ocp_phy_power_saving). */
    if (phy_read_paged(hw, 0x0C41, 0x13) != 0x0500) {
        (void)phy_mcu_patch_request(hw, true);
        phy_write_paged(hw, 0x0C41, 0x13, 0x0000);
        phy_write_paged(hw, 0x0C41, 0x13, 0x0500);
        (void)phy_mcu_patch_request(hw, false);
    }

    /* AER uncorrectable error mask: UR (config 0x108 bit 20). */
    csi_modify(hw, 0x108, 0, BIT(20));
}

static bool mac_valid(const uint8_t m[6])
{
    bool zero = true, ones = true;
    for (int i = 0; i < 6; i++) {
        zero = zero && m[i] == 0;
        ones = ones && m[i] == 0xFF;
    }
    return !zero && !ones && (m[0] & 1u) == 0;
}

int rtl_hw_read_mac(struct rtl_hw *hw, uint8_t mac[6])
{
    for (int i = 0; i < 6; i++) {
        mac[i] = RD8(hw, RTL_MAC0 + (uint32_t)i);
    }
    if (mac_valid(mac)) {
        return RTL_OK;
    }
    /* r8169 rtl_read_mac_address for 8168evl and later: ERI 0xE0/0xE4. */
    uint32_t lo = 0, hi = 0;
    if (!eri_read_ok(hw, 0xE0, 4, &lo) || !eri_read_ok(hw, 0xE4, 4, &hi)) {
        return RTL_E_TIMEOUT;
    }
    for (int i = 0; i < 4; i++) {
        mac[i] = (uint8_t)(lo >> (8 * i));
    }
    mac[4] = (uint8_t)hi;
    mac[5] = (uint8_t)(hi >> 8);
    return mac_valid(mac) ? RTL_OK : RTL_E_INVAL;
}

void rtl_hw_write_mac(struct rtl_hw *hw, const uint8_t mac[6])
{
    cfg_unlock(hw);
    WR32(hw, RTL_MAC4, (uint32_t)mac[4] | ((uint32_t)mac[5] << 8));
    (void)RD8(hw, RTL_CHIPCMD);
    WR32(hw, RTL_MAC0, (uint32_t)mac[0] | ((uint32_t)mac[1] << 8) |
                       ((uint32_t)mac[2] << 16) | ((uint32_t)mac[3] << 24));
    (void)RD8(hw, RTL_CHIPCMD);
    cfg_lock(hw);
}

void rtl_hw_ephy_config(struct rtl_hw *hw)
{
    /* r8168 rtl8168_hw_ephy_config, METHOD_29/30 (= r8169 e_info_8168h_1). */
    ephy_modify(hw, 0x1E, BIT(11), 0);
    ephy_modify(hw, 0x1E, 0, BIT(0));
    ephy_modify(hw, 0x1D, 0, BIT(11));
    rtl_ephy_write(hw, 0x05, 0x2089);
    rtl_ephy_write(hw, 0x06, 0x5881);
    rtl_ephy_write(hw, 0x04, 0x854A);
    rtl_ephy_write(hw, 0x01, 0x068B);
}

/* MII register numbers and bits used below. */
#define MII_BMCR        0x00
#define MII_ADVERTISE   0x04
#define MII_CTRL1000    0x09
#define BMCR_RESET      0x8000u
#define BMCR_ANENABLE   0x1000u
#define BMCR_ANRESTART  0x0200u
#define BMCR_PDOWN      0x0800u
#define ADV_10_100_MASK 0x01E0u
#define ADV_PAUSE_MASK  0x0C00u
#define ADV_1000_MASK   0x0300u
#define ADV_1000FULL    0x0200u

int rtl_hw_phy_advertise(struct rtl_hw *hw, uint32_t mbps)
{
    uint16_t adv_mode, gig_mode;
    switch (mbps) {
    case 0:    adv_mode = ADV_10_100_MASK; gig_mode = ADV_1000FULL; break;
    case 1000: adv_mode = 0;               gig_mode = ADV_1000FULL; break;
    case 100:  adv_mode = 0x0100u;         gig_mode = 0;            break;   /* 100FULL */
    case 10:   adv_mode = 0x0040u;         gig_mode = 0;            break;   /* 10FULL */
    default:   return RTL_E_INVAL;
    }
    rtl_mdio_write(hw, 0x1F, 0);
    uint16_t adv = rtl_mdio_read(hw, MII_ADVERTISE);
    adv = (uint16_t)((adv & ~(ADV_10_100_MASK | ADV_PAUSE_MASK)) | adv_mode | ADV_PAUSE_MASK);
    uint16_t gig = rtl_mdio_read(hw, MII_CTRL1000);
    gig = (uint16_t)((gig & ~ADV_1000_MASK) | gig_mode);
    rtl_mdio_write(hw, MII_ADVERTISE, adv);
    rtl_mdio_write(hw, MII_CTRL1000, gig);
    rtl_mdio_write(hw, MII_BMCR, BMCR_ANENABLE | BMCR_ANRESTART);
    return RTL_OK;
}

void rtl_hw_wol_disable(struct rtl_hw *hw)
{
    WR8(hw, RTL_CFG9346, RD8(hw, RTL_CFG9346) | RTL_CFG9346_UNLOCK);
    WR8(hw, RTL_CONFIG3, RD8(hw, RTL_CONFIG3) & (uint8_t)~0x30u);    /* LinkUp, Magic */
    WR8(hw, RTL_CONFIG5, RD8(hw, RTL_CONFIG5) & (uint8_t)~0x70u);    /* UWF, MWF, BWF */
    eri_modify(hw, 0xDE, 1, BIT(0), 0);                              /* magic (8168E+) */
    WR8(hw, RTL_CFG9346, RD8(hw, RTL_CFG9346) & (uint8_t)~RTL_CFG9346_UNLOCK);
}

void rtl_hw_phy_power(struct rtl_hw *hw, bool on)
{
    rtl_mdio_write(hw, 0x1F, 0);
    uint16_t bmcr = rtl_mdio_read(hw, MII_BMCR);
    if (on) {
        bmcr = (uint16_t)((bmcr & ~BMCR_PDOWN) | BMCR_ANENABLE | BMCR_ANRESTART);
    } else {
        bmcr = (uint16_t)(bmcr | BMCR_PDOWN);
    }
    rtl_mdio_write(hw, MII_BMCR, bmcr);
}

/* Linux r8168 METHOD_29/30: AdcBiasPatch from MAC OCP 0xDD02/0xDD00
 * (r8169 rtl8168h_2_get_adc_bias_ioffset). */
static uint16_t adc_bias_ioffset(struct rtl_hw *hw)
{
    rtl_mac_ocp_write(hw, 0xDD02, 0x807D);
    uint16_t d1 = rtl_mac_ocp_read(hw, 0xDD02);
    uint16_t d2 = rtl_mac_ocp_read(hw, 0xDD00);
    uint16_t io = (uint16_t)(((d2 >> 1) & 0x7FF8u) | (d2 & 0x0007u));
    if (d1 & BIT(7)) {
        io |= (uint16_t)BIT(15);
    }
    return io;
}

int rtl_hw_phy_config(struct rtl_hw *hw)
{
    /* rtl8168_xmii_reset_enable: drop the advertisement, reset. */
    rtl_mdio_write(hw, 0x1F, 0);
    rtl_mdio_write(hw, MII_ADVERTISE,
                   rtl_mdio_read(hw, MII_ADVERTISE) & (uint16_t)~ADV_10_100_MASK);
    rtl_mdio_write(hw, MII_CTRL1000,
                   rtl_mdio_read(hw, MII_CTRL1000) & (uint16_t)~ADV_1000_MASK);
    rtl_mdio_write(hw, MII_BMCR, BMCR_RESET | BMCR_ANENABLE);
    bool reset_done = false;
    for (int i = 0; i < 2500; i++) {
        if ((rtl_mdio_read(hw, MII_BMCR) & BMCR_RESET) == 0) {
            reset_done = true;
            break;
        }
        hw_mdelay(hw, 1);
    }
    if (!reset_done) {
        hw->flag_timeouts++;
    }

    /* METHOD_30 PHY parameters (r8168 rtl8168_hw_phy_config). */
    phy_param(hw, 0x808A, 0x003F, 0x000A);
    phy_param(hw, 0x8011, 0, BIT(11));
    rtl_phy_modify_paged(hw, 0x0A42, 0x16, 0, BIT(1));
    rtl_phy_modify_paged(hw, 0x0A44, 0x11, 0, BIT(11));

    uint16_t ioffset = adc_bias_ioffset(hw);
    if (ioffset != 0xFFFFu) {
        phy_write_paged(hw, 0x0BCF, 0x16, ioffset);
    }

    uint16_t rl = phy_read_paged(hw, 0x0BCD, 0x16) & 0x000Fu;
    uint16_t rlen = rl > 3 ? (uint16_t)(rl - 3u) : 0u;
    phy_write_paged(hw, 0x0BCD, 0x17,
                    (uint16_t)(rlen | (rlen << 4) | (rlen << 8) | (rlen << 12)));

    phy_param(hw, 0x85FE, 0xFD00u, BIT(9));
    phy_param(hw, 0x85FF, 0xF000u, 0x0F00u);
    phy_param(hw, 0x814B, 0xEF00u, BIT(12));

    rtl_phy_modify_paged(hw, 0x0C41, 0x15, BIT(1), 0);
    rtl_phy_modify_paged(hw, 0x0A43, 0x10, 0, BIT(0));
    /* EthPhyPPSW on (r8168 METHOD_29/30). */
    rtl_phy_modify_paged(hw, 0x0A44, 0x11, 0, BIT(7));
    rtl_mdio_write(hw, 0x1F, 0);
    rtl_hw_eee_enable(hw);
    return reset_done ? RTL_OK : RTL_E_TIMEOUT;
}

void rtl_hw_eee_enable(struct rtl_hw *hw)
{
    /* r8168 rtl8168_enable_eee, METHOD_29/30, with its defaults
     * (eee_enable = 1, advertised 100TX | 1000T). */
    eri_modify(hw, 0x1B0, 4, 0, BIT(1) | BIT(0));          /* MAC EEE */
    rtl_phy_modify_paged(hw, 0x0A43, 0x11, 0, BIT(4));     /* PHY EEE */
    phy_write_paged(hw, 0x0A5D, 0x10, RTL_EEE_ADV);        /* MMD 7.60 */
    rtl_phy_modify_paged(hw, 0x0A4A, 0x11, 0, BIT(9));
    rtl_phy_modify_paged(hw, 0x0A42, 0x14, 0, BIT(7));
    /* rtl8168_disable_adv_eee */
    bool adv = (phy_read_paged(hw, 0x0A43, 0x10) & BIT(15)) != 0;
    if (adv) {
        (void)phy_mcu_patch_request(hw, true);
    }
    rtl_mac_ocp_modify(hw, 0xE052, BIT(0), 0);
    rtl_phy_modify_paged(hw, 0x0A43, 0x10, (uint16_t)BIT(15), 0);
    rtl_phy_modify_paged(hw, 0x0A44, 0x11, (uint16_t)(BIT(12) | BIT(13) | BIT(14)), 0);
    if (adv) {
        (void)phy_mcu_patch_request(hw, false);
    }
    rtl_mdio_write(hw, 0x1F, 0);
}

void rtl_mcast_hash_add(uint32_t mar[2], const uint8_t addr[6])
{
    /* ether_crc (big-endian CRC-32), top 6 bits select the filter bit. */
    uint32_t crc = 0xFFFFFFFFu;
    for (int i = 0; i < 6; i++) {
        uint8_t b = addr[i];
        for (int k = 0; k < 8; k++, b >>= 1) {
            uint32_t carry = ((crc >> 31) ^ (b & 1u)) & 1u;
            crc <<= 1;
            if (carry) {
                crc = (crc ^ 0x04C11DB6u) | carry;
            }
        }
    }
    uint32_t bit = crc >> 26;
    /* r8168 builds mc_filter[bit >> 5] |= 1 << (bit & 31), then writes
     * MAR0 = swab32(mc_filter[1]) and MAR4 = swab32(mc_filter[0]). */
    uint32_t f[2] = { 0, 0 };
    f[bit >> 5] |= 1u << (bit & 31u);
    mar[0] |= __builtin_bswap32(f[1]);
    mar[1] |= __builtin_bswap32(f[0]);
}

int rtl_hw_config(struct rtl_hw *hw, const struct rtl_hw_cfg *cfg)
{
    rx_filter_off(hw);
    rtl_hw_irq_off(hw);
    int rc = rtl_hw_nic_reset(hw);
    if (rc != RTL_OK) {
        return rc;                     /* CmdReset stuck: do not program a running MAC */
    }
    cfg_unlock(hw);

    WR8(hw, 0xF1, RD8(hw, 0xF1) & (uint8_t)~0x80u);
    aspm_clkreq_off(hw);

    /* EEE TX idle timer: MTU + ETH_HLEN + 0x20. */
    rtl_mac_ocp_write(hw, 0xE048, 1500 + 14 + 0x20);
    /* clear io_rdy_l23 */
    WR8(hw, RTL_CONFIG3, RD8(hw, RTL_CONFIG3) & (uint8_t)~BIT(1));
    /* keep magic packet only */
    eri_modify(hw, 0xDE, 1, 0xFEu, 0);

    WR8(hw, RTL_MTPS, 0x3F);                         /* Reserved1_data */
    WR16(hw, RTL_INTR_MITIGATE, 0x5F51);

    if (cfg->tally_dma != 0) {
        WR32(hw, RTL_CNT_ADDR_HI, (uint32_t)(cfg->tally_dma >> 32));
        WR32(hw, RTL_CNT_ADDR_LO, (uint32_t)cfg->tally_dma);
    }
    WR32(hw, RTL_TXDESC_HI, (uint32_t)(cfg->tx_ring_dma >> 32));
    WR32(hw, RTL_TXDESC_LO, (uint32_t)cfg->tx_ring_dma);
    WR32(hw, RTL_RXDESC_HI, (uint32_t)(cfg->rx_ring_dma >> 32));
    WR32(hw, RTL_RXDESC_LO, (uint32_t)cfg->rx_ring_dma);

    WR32(hw, RTL_TXCONFIG, RTL_TXCFG_DMA_UNLIMITED | RTL_TXCFG_IFG);

    /* set_offset70F(0x27): L0s/L1 entrance latency, through CSI. */
    csi_modify(hw, 0x70C, 0xFF000000u, 0x27u << 24);
    /* set_offset79(0x50) is Max Read Request Size 4096: C1 sets the
     * Device Control register during enumeration (#25). */

    rtl_eri_write(hw, 0xC8, 4, 0x00080002);
    rtl_eri_write(hw, 0xCC, 1, 0x60);
    rtl_eri_write(hw, 0xD0, 1, 0x70);
    rtl_eri_write(hw, 0xCC, 1, 0x38);
    rtl_eri_write(hw, 0xD0, 1, 0x48);
    rtl_eri_write(hw, 0xE8, 4, 0x00100006);
    WR32(hw, RTL_TXCONFIG, RD32(hw, RTL_TXCONFIG) | RTL_TXCFG_AUTO_FIFO);

    uint32_t dc;
    if (eri_read_ok(hw, 0xDC, 1, &dc)) {
        rtl_eri_write(hw, 0xDC, 1, dc & ~BIT(0));
        rtl_eri_write(hw, 0xDC, 1, dc | BIT(0));
    }

    rtl_mac_ocp_modify(hw, 0xE056, 0x00F0u, 0);
    rtl_mac_ocp_modify(hw, 0xE052, (uint16_t)(BIT(15) | BIT(14) | BIT(13) | BIT(3)),
                       (uint16_t)BIT(15));
    rtl_mac_ocp_modify(hw, 0xD420, 0x0FFFu, 0x045Fu);
    rtl_mac_ocp_modify(hw, 0xE0D6, 0x01FFu, 0x017Fu);

    WR8(hw, RTL_CONFIG3, RD8(hw, RTL_CONFIG3) & (uint8_t)~BIT(0));   /* Beacon_en */
    WR8(hw, RTL_LED_FEATURE, RD8(hw, RTL_LED_FEATURE) & (uint8_t)~0x07u);
    WR8(hw, RTL_TDFNR, 0x4);
    WR8(hw, RTL_CONFIG2, RD8(hw, RTL_CONFIG2) & (uint8_t)~BIT(5));   /* PMSTS_En */
    WR8(hw, RTL_DLLPR, RD8(hw, RTL_DLLPR) | BIT(6));
    WR8(hw, RTL_MISC_1, RD8(hw, RTL_MISC_1) | BIT(6));
    WR8(hw, RTL_DLLPR, RD8(hw, RTL_DLLPR) | BIT(7));
    rtl_eri_write(hw, 0xB8, 4, 0);                   /* RSS_CTRL_8168 */
    rtl_mac_ocp_write(hw, 0xE054, 0x0000);
    rtl_eri_write(hw, 0x5F0, 2, 0x4000);
    eri_modify(hw, 0xDC, 4, 0, BIT(2) | BIT(3) | BIT(4));
    rtl_mac_ocp_write(hw, 0xC140, 0xFFFF);
    rtl_mac_ocp_write(hw, 0xC142, 0xFFFF);
    eri_modify(hw, 0x1B0, 4, BIT(12), 0);
    eri_modify(hw, 0x2FC, 1, BIT(2), 0);
    eri_modify(hw, 0x1D0, 1, 0, BIT(1));

    /* rtl8168_hw_clear_timer_int */
    WR32(hw, RTL_TIMEINT0, 0);
    WR32(hw, RTL_TIMEINT1, 0);
    WR32(hw, RTL_TIMEINT2, 0);
    WR32(hw, RTL_TIMEINT3, 0);
    /* rtl8168_enable_exit_l1_mask */
    eri_modify(hw, 0xD4, 4, 0, 0x1F80u);
    rtl_mac_ocp_write(hw, 0xE098, 0x0AA2);
    /* rtl8168_disable_pci_offset_99 / _180 (L1 substates off, aspm=0) */
    eri_modify(hw, 0x3F2, 2, BIT(0) | BIT(1), 0);
    csi_modify(hw, 0x98, 0x0000FF00u, 0);
    eri_modify(hw, 0x1E2, 1, BIT(2), 0);
    /* LTR latency values (the LTR part of r8168's
     * rtl8168_init_pci_offset_99: snoop / no-snoop 0x9003 = 3 ms, as
     * the Linux config dump shows at 0xB30). ASPM L1 substates stay off. */
    rtl_mac_ocp_write(hw, 0xE02C, 0x1880);
    rtl_mac_ocp_write(hw, 0xE02E, 0x4880);
    rtl_eri_write(hw, 0x2E8, 2, 0x9003);
    rtl_eri_write(hw, 0x2EA, 2, 0x9003);
    rtl_eri_write(hw, 0x2EC, 2, 0x9003);
    rtl_eri_write(hw, 0x2E2, 2, 0x883C);
    rtl_eri_write(hw, 0x2E4, 2, 0x8C12);
    rtl_eri_write(hw, 0x2E6, 2, 0x9003);

    /* C+ command: RX checksum + RX VLAN strip (ethtool -k: on), INTT_1,
     * no packet-counter disable (hardware interrupts, no timer mode). */
    uint16_t cp = RD16(hw, RTL_CPLUSCMD);
    cp = (uint16_t)((cp | RTL_CPCMD_INTT_1 | RTL_CPCMD_RXCHKSUM | RTL_CPCMD_RXVLAN) &
                    ~RTL_CPCMD_CLEAR);
    WR16(hw, RTL_CPLUSCMD, cp);
    WR16(hw, RTL_RXMAXSIZE, RTL_RX_BUF_SZ);
    rxdv_gate(hw, false);

    /* RX filter (rtl8168_hw_set_rx_packet_filter). */
    uint32_t mode = RTL_RX_ACCEPT_BCAST | RTL_RX_ACCEPT_MYPHYS |
                    (cfg->accept_mcast ? RTL_RX_ACCEPT_MCAST : 0u);
    uint32_t rcr = RTL_RXCFG_8168H | mode | (RD32(hw, RTL_RXCONFIG) & RTL_RXCFG_KEEP_MASK);
    WR32(hw, RTL_RXCONFIG, rcr);
    WR32(hw, RTL_MAR0, cfg->mar[0]);
    WR32(hw, RTL_MAR4, cfg->mar[1]);

    cfg_lock(hw);
    hw_udelay(hw, 10);
    return RTL_OK;
}

void rtl_hw_start(struct rtl_hw *hw, uint16_t intr_mask)
{
    WR8(hw, RTL_CHIPCMD, RTL_CMD_TX_ENB | RTL_CMD_RX_ENB);
    WR16(hw, RTL_INTR_MASK, intr_mask);
}

void rtl_hw_phy_start_aneg(struct rtl_hw *hw)
{
    /* rtl8168_powerup_pll + rtl8168_phy_power_up */
    WR8(hw, 0x6F, RD8(hw, 0x6F) | BIT(7) | BIT(6));        /* PMCH */
    rtl_mdio_write(hw, 0x1F, 0);
    rtl_mdio_write(hw, MII_BMCR, BMCR_ANENABLE);
    wait_phy_state(hw, 3);                                    /* LAN_ON */

    /* rtl8168_set_speed_xmii: Giga Lite off, 10/100/1000-full + pause. */
    rtl_phy_modify_paged(hw, 0x0A42, 0x14, BIT(9), 0);
    rtl_mdio_write(hw, 0x1F, 0);
    uint16_t adv = rtl_mdio_read(hw, MII_ADVERTISE);
    adv = (uint16_t)((adv & ~(ADV_10_100_MASK | ADV_PAUSE_MASK)) | ADV_10_100_MASK |
                     ADV_PAUSE_MASK);
    uint16_t gig = rtl_mdio_read(hw, MII_CTRL1000);
    gig = (uint16_t)((gig & ~ADV_1000_MASK) | ADV_1000FULL);
    rtl_mdio_write(hw, MII_ADVERTISE, adv);
    rtl_mdio_write(hw, MII_CTRL1000, gig);
    /* rtl8168_phy_restart_nway: reset + autoneg restart (BMCR reads
     * back 0x1040, as in the Linux dump). */
    rtl_mdio_write(hw, MII_BMCR, BMCR_RESET | BMCR_ANENABLE | BMCR_ANRESTART);
}

void rtl_hw_link_on(struct rtl_hw *hw, uint8_t phystatus)
{
    uint32_t tc = RD32(hw, RTL_TXCONFIG);
    if (phystatus & RTL_PHY_FULLDUP) {
        tc = (tc | BIT(24) | BIT(25)) & ~BIT(19);
    } else {
        tc = (tc | BIT(25)) & ~(BIT(19) | BIT(24));
    }
    WR32(hw, RTL_TXCONFIG, tc);
}

enum rtl_rx_csum rtl_rx_csum_status(uint32_t opts1, uint32_t opts2)
{
    bool v4 = (opts2 & RTL_RX_V4F) != 0, v6 = (opts2 & RTL_RX_V6F) != 0;
    if (!v4 && !v6) {
        return RTL_RX_CSUM_NONE;
    }
    if (v4 && (opts1 & RTL_RX_IPF)) {
        return RTL_RX_CSUM_BAD;
    }
    if (opts1 & RTL_RX_TCPT) {
        return (opts1 & RTL_RX_TCPF) ? RTL_RX_CSUM_BAD : RTL_RX_CSUM_OK;
    }
    if (opts1 & RTL_RX_UDPT) {
        return (opts1 & RTL_RX_UDPF) ? RTL_RX_CSUM_BAD : RTL_RX_CSUM_OK;
    }
    return RTL_RX_CSUM_NONE;
}

static uint32_t csum_add(uint32_t sum, const uint8_t *p, size_t n)
{
    for (size_t i = 0; i + 1 < n; i += 2) {
        sum += ((uint32_t)p[i] << 8) | p[i + 1];
    }
    if (n & 1u) {
        sum += (uint32_t)p[n - 1] << 8;
    }
    return sum;
}

static uint16_t csum_fold(uint32_t sum)
{
    while (sum >> 16) {
        sum = (sum & 0xFFFFu) + (sum >> 16);
    }
    return (uint16_t)sum;
}

uint32_t rtl_tx_csum_prepare(uint8_t *f, size_t len)
{
    bool more = false;
    return rtl_tx_csum_prepare_ex(f, len, len, &more);
}

uint32_t rtl_tx_csum_prepare_ex(uint8_t *f, size_t avail, size_t len, bool *need_more)
{
    *need_more = false;
    if (len < 14 + 20) {
        return 0;
    }
    if (avail < 14 + 20) {
        *need_more = true;
        return 0;
    }
    uint16_t type = (uint16_t)((f[12] << 8) | f[13]);
    uint8_t proto;
    size_t l3 = 14, l4;
    uint32_t opts2;
    uint32_t pseudo;
    if (type == 0x0800 && (f[l3] >> 4) == 4) {
        size_t ihl = (size_t)(f[l3] & 0x0Fu) * 4u;
        if (ihl < 20 || l3 + ihl > len) {
            return 0;
        }
        if (l3 + ihl > avail) {
            *need_more = true;
            return 0;
        }
        uint16_t tot = (uint16_t)((f[l3 + 2] << 8) | f[l3 + 3]);
        uint16_t frag = (uint16_t)((f[l3 + 6] << 8) | f[l3 + 7]);
        proto = f[l3 + 9];
        l4 = l3 + ihl;
        if ((frag & 0x3FFFu) != 0 || (proto != 6 && proto != 17) || tot < ihl ||
            l3 + tot > len) {
            /* Fragment or not TCP/UDP: the IP header checksum is filled in
             * here (lwIP leaves it zero with IP offload on this netif). */
            f[l3 + 10] = 0;
            f[l3 + 11] = 0;
            uint16_t c = (uint16_t)~csum_fold(csum_add(0, &f[l3], ihl));
            f[l3 + 10] = (uint8_t)(c >> 8);
            f[l3 + 11] = (uint8_t)c;
            return 0;
        }
        /* r8168 rtl8168_tx_csum: IPv4 = TxIPCS_C + TxTCPCS_C/TxUDPCS_C. */
        opts2 = RTL_TD1_IPV4_CS | (proto == 6 ? RTL_TD1_TCP_CS : RTL_TD1_UDP_CS);
        pseudo = csum_add(0, &f[l3 + 12], 8) + proto + (uint32_t)(tot - ihl);
    } else if (type == 0x86DD && len >= 14 + 40 && (f[l3] >> 4) == 6) {
        if (avail < 14 + 40) {
            *need_more = true;
            return 0;
        }
        proto = f[l3 + 6];
        l4 = l3 + 40;
        if (proto != 6 && proto != 17) {
            return 0;                  /* extension headers: lwIP's checksum stands */
        }
        uint16_t plen = (uint16_t)((f[l3 + 4] << 8) | f[l3 + 5]);
        if (l4 + plen > len) {
            return 0;
        }
        /* IPv6 = TxIPV6F_C + L4 bit + transport offset << TCPHO_SHIFT. */
        opts2 = RTL_TD1_IPV6_CS | (proto == 6 ? RTL_TD1_TCP_CS : RTL_TD1_UDP_CS) |
                ((uint32_t)l4 << RTL_TD1_TCPHO_SHIFT);
        pseudo = csum_add(0, &f[l3 + 8], 32) + proto + plen;
    } else {
        return 0;
    }
    size_t ck = l4 + (proto == 6 ? 16u : 6u);
    if (ck + 2 > len) {
        return 0;
    }
    if (ck + 2 > avail) {
        *need_more = true;
        return 0;
    }
    /* Seed the L4 checksum with the pseudo-header sum, as the Linux stack
     * does for CHECKSUM_PARTIAL frames these drivers hand to the NIC. */
    uint16_t seed = csum_fold(pseudo);
    f[ck] = (uint8_t)(seed >> 8);
    f[ck + 1] = (uint8_t)seed;
    return opts2;
}

struct rtl_link rtl_link_decode(uint8_t ps)
{
    struct rtl_link l = { 0 };
    if (ps == 0xFF || !(ps & RTL_PHY_LINK)) {
        return l;
    }
    l.up = true;
    l.full_duplex = (ps & RTL_PHY_FULLDUP) != 0;
    l.speed_mbps = (ps & RTL_PHY_1000F) ? 1000 : (ps & RTL_PHY_100) ? 100 :
                   (ps & RTL_PHY_10) ? 10 : 0;
    l.tx_pause = (ps & RTL_PHY_TXFLOW) != 0;
    l.rx_pause = (ps & RTL_PHY_RXFLOW) != 0;
    return l;
}

/* ------------------------------------------------------------------ */
/* Device: rings, data path                                             */
/* ------------------------------------------------------------------ */
static bool dp_acquire(struct rtl_dev *dev, uint32_t who)
{
    uint32_t expect = 0;
    return __atomic_compare_exchange_n(&dev->dp_owner, &expect, who, false,
                                       __ATOMIC_ACQUIRE, __ATOMIC_RELAXED);
}

static void dp_release(struct rtl_dev *dev)
{
    __atomic_store_n(&dev->dp_owner, 0, __ATOMIC_RELEASE);
}

static bool dp_acquire_wait(struct rtl_dev *dev, uint32_t who);
static void tx_hold_inflight(struct rtl_dev *dev);

static uint32_t dev_state(const struct rtl_dev *dev)
{
    return __atomic_load_n(&dev->state, __ATOMIC_ACQUIRE);
}

int rtl_dev_set_rings(struct rtl_dev *dev, struct rtl_desc *tx_desc, uint32_t tx_n,
                      struct rtl_desc *rx_desc, uint32_t rx_n)
{
    if (rtl_ring_init(&dev->tx, tx_desc, tx_n) != 0 ||
        rtl_ring_init(&dev->rx, rx_desc, rx_n) != 0) {
        return RTL_E_INVAL;
    }
    return RTL_OK;
}

/* The device stopped (dead, down, re-opened, reset failed): carrier and
 * PHY link gone, pending link work dropped, the stack told once. */
static void link_gone(struct rtl_dev *dev)
{
    __atomic_store_n(&dev->carrier, 0, __ATOMIC_SEQ_CST);
    __atomic_store_n(&dev->link_on_pending, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&dev->link_off_pending, 0, __ATOMIC_RELEASE);
    if (__atomic_exchange_n(&dev->link_up, 0, __ATOMIC_ACQ_REL) != 0 && dev->link_event != NULL) {
        dev->link_event(false);
    }
}

/* End of r8168 rtl8168_link_on_patch, task context, after the MAC was
 * reset and started with the link up (the watch step's link-up restart,
 * or the open): duplex into TxConfig, then open the TX path and tell the
 * stack. Nothing was posted while the carrier was down; kick TxPoll
 * anyway if the ring is not empty. If the link dropped meanwhile, take
 * the carrier back (the IRQ's link-down may have run between the two). */
static void link_on(struct rtl_dev *dev)
{
    rtl_hw_link_on(&dev->hw, __atomic_load_n(&dev->phystatus, __ATOMIC_RELAXED));
    if (__atomic_load_n(&dev->tx.cur, __ATOMIC_ACQUIRE) !=
        __atomic_load_n(&dev->tx.dirty, __ATOMIC_ACQUIRE)) {
        rtl_dma_wmb_mmio();
        WR8(&dev->hw, RTL_TXPOLL, RTL_TXPOLL_NPQ);
        STAT_INC(dev, tx_doorbell_kicks);
    }
    __atomic_store_n(&dev->carrier, 1, __ATOMIC_SEQ_CST);
    if (dev->link_event != NULL) {
        dev->link_event(true);
    }
    if (__atomic_load_n(&dev->link_up, __ATOMIC_SEQ_CST) == 0 &&
        __atomic_exchange_n(&dev->carrier, 0, __ATOMIC_SEQ_CST) != 0 && dev->link_event != NULL) {
        dev->link_event(false);
    }
}

/* Re-initialise both rings: TX empty (in-flight frames dropped), every
 * RX slot armed with its buffer. */
static void rings_reset(struct rtl_dev *dev)
{
    tx_hold_inflight(dev);
    (void)rtl_ring_init(&dev->tx, dev->tx.desc, dev->tx.count);
    (void)rtl_ring_init(&dev->rx, dev->rx.desc, dev->rx.count);
    for (uint32_t i = 0; i < dev->rx.count; i++) {
        rtl_rx_arm(&dev->rx.desc[i], dev->dma->to_dma(dev->rx_buf[i]), RTL_RX_BUF_SZ);
    }
    dev->rx_budget_left = RTL_RX_BUDGET;
}

static int rtl_dev_open_locked(struct rtl_dev *dev);

int rtl_dev_open(struct rtl_dev *dev)
{
    if (dev->dma == NULL || dev->tx_buf == NULL || dev->rx_buf == NULL ||
        dev->tx_len == NULL || dev->tx.desc == NULL || dev->rx.desc == NULL) {
        return RTL_E_INVAL;
    }
    /* A re-open (C8 powered off and on again) may race the data path:
     * take the rings first, and report the old carrier as gone. */
    if (!dp_acquire_wait(dev, 2)) {
        return RTL_E_BUSY;
    }
    __atomic_store_n(&dev->state, RTL_ST_DOWN, __ATOMIC_RELEASE);
    link_gone(dev);
    int rc = rtl_dev_open_locked(dev);
    dp_release(dev);
    return rc;
}

static int rtl_dev_open_locked(struct rtl_dev *dev)
{
    struct rtl_hw *hw = &dev->hw;
    int rc = rtl_hw_identify(hw);
    if (rc == RTL_E_DEAD) {
        __atomic_store_n(&dev->state, RTL_ST_DEAD, __ATOMIC_RELEASE);
        return rc;
    }
    if (rc != RTL_OK) {
        return rc;
    }
    rtl_hw_irq_off(hw);
    (void)rtl_hw_exit_oob(hw);
    rtl_hw_init(hw);
    rtl_hw_wol_disable(hw);
    rtl_hw_irq_off(hw);
    rc = rtl_hw_nic_reset(hw);
    if (rc != RTL_OK) {
        return rc;
    }
    rc = rtl_hw_read_mac(hw, dev->mac);
    if (rc != RTL_OK) {
        return rc;
    }
    rtl_hw_write_mac(hw, dev->mac);
    rtl_hw_ephy_config(hw);
    (void)rtl_hw_phy_config(hw);

    /* Every RX buffer starts clean in DRAM, so no dirty line can later
     * be written back over a frame the NIC wrote. */
    for (uint32_t i = 0; i < dev->rx.count; i++) {
        dev->dma->invalidate(dev->rx_buf[i], RTL_BUF_STRIDE);
    }
    rings_reset(dev);
    dev->cfg.tx_ring_dma = dev->dma->to_dma(dev->tx.desc);
    dev->cfg.rx_ring_dma = dev->dma->to_dma(dev->rx.desc);
    dev->cfg.intr_mask = RTL_IRQ_MASK;
    rc = rtl_hw_config(hw, &dev->cfg);
    if (rc != RTL_OK) {
        return rc;
    }

    __atomic_store_n(&dev->irq_masked, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&dev->state, RTL_ST_RUNNING, __ATOMIC_RELEASE);
    rtl_hw_start(hw, dev->cfg.intr_mask);
    rtl_hw_phy_start_aneg(hw);
    (void)rtl_dev_link_check(dev);
    if (__atomic_exchange_n(&dev->link_on_pending, 0, __ATOMIC_ACQ_REL) != 0 &&
        rtl_dev_link_up(dev)) {
        link_on(dev);
    }
    return RTL_OK;
}

/* Reclaim completed TX descriptors and count them. Data-path token held. */
static void tx_release_pending(struct rtl_dev *dev)
{
    for (uint32_t i = 0; i < dev->tx_pend_n; i++) {
        if (dev->tx_release != NULL) {
            dev->tx_release(dev->tx_pend[i]);
        }
        dev->tx_pend[i] = NULL;
    }
    dev->tx_pend_n = 0;
}

/* Reclaim completed TX descriptors, count frames (a frame's length sits
 * at its last slot), release held segments. Data-path token held. */
static uint32_t tx_reap_locked(struct rtl_dev *dev)
{
    if (dev->tx_pend != NULL) {
        tx_release_pending(dev);
    }
    uint32_t start = dev->tx.dirty;
    uint32_t n = rtl_tx_reap(&dev->tx);
    uint64_t bytes = 0, frames = 0;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t slot = rtl_ring_slot(&dev->tx, start + i);
        if (dev->tx_len[slot] != 0) {
            bytes += dev->tx_len[slot];
            frames++;
            dev->tx_len[slot] = 0;
        }
        if (dev->tx_token != NULL && dev->tx_token[slot] != NULL) {
            if (dev->tx_release != NULL) {
                dev->tx_release(dev->tx_token[slot]);
            }
            dev->tx_token[slot] = NULL;
        }
    }
    if (frames != 0) {
        STAT_ADD(dev, tx_packets, frames);
        STAT_ADD(dev, tx_bytes, bytes);
    }
    return n;
}

/* Frames still in the TX ring are about to be dropped (ring re-init):
 * their tokens move to the pending list, released by the next tx_reap
 * (net_poll context, as net_driver_tx_release requires). */
static void tx_hold_inflight(struct rtl_dev *dev)
{
    if (dev->tx_token == NULL || dev->tx_pend == NULL) {
        return;
    }
    for (uint32_t i = dev->tx.dirty; i != dev->tx.cur; i++) {
        uint32_t slot = rtl_ring_slot(&dev->tx, i);
        if (dev->tx_token[slot] != NULL) {
            if (dev->tx_pend_n < dev->tx_pend_cap) {
                dev->tx_pend[dev->tx_pend_n++] = dev->tx_token[slot];
            } else {
                STAT_INC(dev, tx_pend_overflow);   /* a leaked pbuf, counted */
            }
        }
        dev->tx_token[slot] = NULL;
        dev->tx_len[slot] = 0;
    }
}

int rtl_dev_send(struct rtl_dev *dev, const void *frame, size_t len)
{
    if (frame == NULL || len == 0 || len > RTL_TX_MAX_FRAME) {
        return RTL_E_INVAL;
    }
    if (!dp_acquire(dev, 1)) {
        STAT_INC(dev, tx_busy);
        return RTL_E_BUSY;
    }
    uint32_t st = dev_state(dev);
    if (st != RTL_ST_RUNNING) {
        dp_release(dev);
        return (st == RTL_ST_DEAD || st == RTL_ST_DOWN) ? RTL_E_DEAD : RTL_E_BUSY;
    }
    if (!rtl_dev_carrier(dev)) {
        STAT_INC(dev, tx_no_carrier);
        dp_release(dev);
        return RTL_E_NO_CARRIER;
    }
    if (rtl_tx_slots_avail(&dev->tx) == 0) {
        (void)tx_reap_locked(dev);
        if (rtl_tx_slots_avail(&dev->tx) == 0) {
            STAT_INC(dev, tx_busy);
            dp_release(dev);
            return RTL_E_BUSY;
        }
    }
    uint32_t slot = rtl_ring_slot(&dev->tx, dev->tx.cur);
    uint8_t *buf = dev->tx_buf[slot];
    memcpy(buf, frame, len);
    size_t wire = len;
    uint32_t opts2 = dev->cfg.tx_csum ? rtl_tx_csum_prepare(buf, len) : 0u;
    if (opts2 != 0) {
        STAT_INC(dev, tx_csum_offloaded);
    } else if (wire < 60) {          /* ETH_ZLEN: pad runts ourselves */
        /* The 8168H pads runts itself; frames with checksum offload are
         * left unpadded as r8169/r8168 do, the rest are padded here. */
        memset(buf + len, 0, 60 - len);
        wire = 60;
    }
    dev->dma->clean(buf, wire);
    (void)rtl_tx_post(&dev->tx, dev->dma->to_dma(buf), (uint32_t)wire, opts2);
    dev->tx_len[slot] = (uint16_t)wire;
    rtl_dma_wmb_mmio();
    WR8(&dev->hw, RTL_TXPOLL, RTL_TXPOLL_NPQ);
    dp_release(dev);
    return RTL_OK;
}

int rtl_dev_send_sg(struct rtl_dev *dev, const struct rtl_tx_seg *segs, uint32_t nseg,
                    size_t total, void *token)
{
    if (segs == NULL || nseg == 0 || nseg > RTL_TX_MAX_SEGS || total == 0 ||
        total > RTL_TX_MAX_FRAME || segs[0].len == 0) {
        return RTL_E_INVAL;
    }
    size_t sum = 0;
    for (uint32_t i = 0; i < nseg; i++) {
        sum += segs[i].len;
    }
    if (sum != total) {
        return RTL_E_INVAL;
    }
    if (dev->tx_token == NULL || nseg == 1 || total < 60) {
        /* No SG support wired, nothing to gather, or a runt that is
         * padded on the copy path: copy. */
        uint8_t flat[RTL_TX_MAX_FRAME];
        size_t off = 0;
        for (uint32_t i = 0; i < nseg; i++) {
            memcpy(flat + off, segs[i].data, segs[i].len);
            off += segs[i].len;
        }
        return rtl_dev_send(dev, flat, total);
    }
    if (!dp_acquire(dev, 1)) {
        STAT_INC(dev, tx_busy);
        return RTL_E_BUSY;
    }
    uint32_t st = dev_state(dev);
    if (st != RTL_ST_RUNNING) {
        dp_release(dev);
        return (st == RTL_ST_DEAD || st == RTL_ST_DOWN) ? RTL_E_DEAD : RTL_E_BUSY;
    }
    if (!rtl_dev_carrier(dev)) {
        STAT_INC(dev, tx_no_carrier);
        dp_release(dev);
        return RTL_E_NO_CARRIER;
    }
    if (rtl_tx_slots_avail(&dev->tx) < nseg) {
        (void)tx_reap_locked(dev);
        if (rtl_tx_slots_avail(&dev->tx) < nseg) {
            STAT_INC(dev, tx_busy);
            dp_release(dev);
            return RTL_E_BUSY;
        }
    }
    uint32_t slot0 = rtl_ring_slot(&dev->tx, dev->tx.cur);
    uint8_t *hdr = dev->tx_buf[slot0];
    memcpy(hdr, segs[0].data, segs[0].len);
    bool need_more = false;
    uint32_t opts2 = dev->cfg.tx_csum ?
                     rtl_tx_csum_prepare_ex(hdr, segs[0].len, total, &need_more) : 0u;
    if (need_more) {
        /* Headers spill past segment 0: flatten into the slot buffer. */
        size_t off = segs[0].len;
        for (uint32_t i = 1; i < nseg; i++) {
            memcpy(hdr + off, segs[i].data, segs[i].len);
            off += segs[i].len;
        }
        opts2 = rtl_tx_csum_prepare(hdr, total);
        dev->dma->clean(hdr, total);
        (void)rtl_tx_post(&dev->tx, dev->dma->to_dma(hdr), (uint32_t)total, opts2);
        dev->tx_len[slot0] = (uint16_t)total;
        if (opts2 != 0) {
            STAT_INC(dev, tx_csum_offloaded);
        }
        STAT_INC(dev, tx_sg_flattened);
        rtl_dma_wmb_mmio();
        WR8(&dev->hw, RTL_TXPOLL, RTL_TXPOLL_NPQ);
        dp_release(dev);
        return RTL_OK;
    }
    uint64_t addr[RTL_TX_MAX_SEGS];
    uint32_t len[RTL_TX_MAX_SEGS];
    addr[0] = dev->dma->to_dma(hdr);
    len[0] = segs[0].len;
    dev->dma->clean(hdr, segs[0].len);
    for (uint32_t i = 1; i < nseg; i++) {
        /* lwIP's own buffer: cleaned by VA, never written by the driver. */
        dev->dma->clean(segs[i].data, segs[i].len);
        addr[i] = dev->dma->to_dma(segs[i].data);
        len[i] = segs[i].len;
    }
    int first = rtl_tx_post_multi(&dev->tx, addr, len, nseg, opts2);
    if (first < 0) {
        dp_release(dev);
        return RTL_E_INVAL;
    }
    uint32_t last = rtl_ring_slot(&dev->tx, (uint32_t)first + nseg - 1u);
    for (uint32_t i = 0; i < nseg; i++) {
        dev->tx_len[rtl_ring_slot(&dev->tx, (uint32_t)first + i)] = 0;
    }
    dev->tx_len[last] = (uint16_t)total;
    dev->tx_token[last] = token;
    if (opts2 != 0) {
        STAT_INC(dev, tx_csum_offloaded);
    }
    STAT_INC(dev, tx_sg_frames);
    rtl_dma_wmb_mmio();
    WR8(&dev->hw, RTL_TXPOLL, RTL_TXPOLL_NPQ);
    dp_release(dev);
    return RTL_TX_HELD;
}

void rtl_dev_tx_drop_held(struct rtl_dev *dev)
{
    if (dev->tx_token == NULL || !dp_acquire(dev, 1)) {
        return;
    }
    if (dev_state(dev) == RTL_ST_RUNNING) {
        dp_release(dev);
        return;                        /* the chip still owns its ring */
    }
    tx_hold_inflight(dev);
    dev->tx.dirty = dev->tx.cur;
    tx_release_pending(dev);
    dp_release(dev);
}

bool rtl_dev_diag_begin(struct rtl_dev *dev)
{
    return dp_acquire_wait(dev, 3);
}

void rtl_dev_diag_end(struct rtl_dev *dev)
{
    dp_release(dev);
}

uint32_t rtl_dev_tx_reap(struct rtl_dev *dev)
{
    dev->rx_budget_left = RTL_RX_BUDGET;
    /* RX drops for lack of buffers (RxDescUnavail / RxFIFOOver seen by
     * the IRQ handler or the watch step): handed to the net layer here,
     * in net_poll context, never from the IRQ. */
    uint32_t nobuf = __atomic_exchange_n(&dev->rx_nobuf_pending, 0, __ATOMIC_ACQ_REL);
    if (nobuf != 0 && dev->rx_no_buffers != NULL) {
        dev->rx_no_buffers(nobuf);
    }
    if (!dp_acquire(dev, 1)) {
        return 0;
    }
    if (dev_state(dev) != RTL_ST_RUNNING) {
        /* Held segments stay held: the NIC may still own them. They are
         * given back by the next open (after its chip reset) or by
         * rtl_dev_tx_drop_held once the endpoint is quiesced. */
        dp_release(dev);
        return 0;
    }
    uint32_t n = tx_reap_locked(dev);
    /* TX-only traffic: interrupts back on once the RX ring is empty
     * too (the head slot is the NIC's), as rtl_dev_recv does. */
    if (__atomic_load_n(&dev->irq_masked, __ATOMIC_ACQUIRE) != 0 &&
        (dev->rx.desc[rtl_ring_slot(&dev->rx, dev->rx.cur)].opts1 & RTL_DESC_OWN) != 0 &&
        __atomic_exchange_n(&dev->irq_masked, 0, __ATOMIC_ACQ_REL) != 0) {
        WR16(&dev->hw, RTL_INTR_MASK, dev->cfg.intr_mask);
    }
    if (n != 0) {
        /* 8168: a TxPoll request can be lost when frames are posted
         * close together (r8169 rtl_tx, "8168 hack"); kick again while
         * frames are still queued. */
        if (dev->tx.cur != dev->tx.dirty) {
            rtl_dma_wmb_mmio();
            WR8(&dev->hw, RTL_TXPOLL, RTL_TXPOLL_NPQ);
            STAT_INC(dev, tx_doorbell_kicks);
        }
    }
    dp_release(dev);
    return n;
}

int rtl_dev_recv(struct rtl_dev *dev, void *out, size_t max)
{
    if (!dp_acquire(dev, 1)) {
        return 0;
    }
    if (dev_state(dev) != RTL_ST_RUNNING) {
        dp_release(dev);
        return 0;
    }
    for (;;) {
        if (dev->rx_budget_left == 0) {
            STAT_INC(dev, rx_budget_stops);
            dp_release(dev);
            return 0;
        }
        uint32_t len = 0, status = 0;
        enum rtl_rx_result r = rtl_rx_poll(&dev->rx, &len, &status);
        if (r == RTL_RX_NONE) {
            /* Ring drained: interrupts back on (NAPI complete). */
            if (__atomic_exchange_n(&dev->irq_masked, 0, __ATOMIC_ACQ_REL) != 0) {
                WR16(&dev->hw, RTL_INTR_MASK, dev->cfg.intr_mask);
            }
            dp_release(dev);
            return 0;
        }
        rtl_dma_rmb();
        dev->rx_budget_left--;
        uint32_t slot = rtl_ring_slot(&dev->rx, dev->rx.cur);
        uint8_t *buf = dev->rx_buf[slot];
        uint64_t addr = dev->dma->to_dma(buf);
        if (r == RTL_RX_ERR) {
            STAT_INC(dev, rx_errors);
            if (status & (RTL_RX_RWT | RTL_RX_RUNT)) {
                STAT_INC(dev, rx_length_errors);
            }
            if (status & RTL_RX_CRC) {
                STAT_INC(dev, rx_crc_errors);
            }
            (void)rtl_rx_release(&dev->rx, addr, RTL_RX_BUF_SZ);
            continue;
        }
        if (r == RTL_RX_FRAG) {
            STAT_INC(dev, rx_dropped);
            STAT_INC(dev, rx_length_errors);
            (void)rtl_rx_release(&dev->rx, addr, RTL_RX_BUF_SZ);
            continue;
        }
        uint32_t opts2 = dev->rx.desc[slot].opts2;
        if ((opts2 & RTL_RX_VLAN_TAG) != 0 && rtl_rx_vlan_id(opts2) != 0) {
            /* The NIC stripped an 802.1Q tag for a VLAN; SLM-OS has no
             * VLAN interfaces, so the frame is not for it (Linux drops it
             * too without a VLAN device). A priority-tagged frame (VID 0)
             * belongs to the untagged network and is delivered, as
             * Linux's vlan_do_receive treats VID 0. */
            STAT_INC(dev, rx_vlan_dropped);
            (void)rtl_rx_release(&dev->rx, addr, RTL_RX_BUF_SZ);
            continue;
        }
        if (rtl_rx_csum_status(status, opts2) == RTL_RX_CSUM_BAD) {
            STAT_INC(dev, rx_csum_hw_bad);
            if (dev->cfg.rx_csum) {
                /* RX offload: lwIP does not verify on this netif, so a
                 * frame the NIC flagged is dropped here. */
                STAT_INC(dev, rx_errors);
                (void)rtl_rx_release(&dev->rx, addr, RTL_RX_BUF_SZ);
                continue;
            }
        }
        if (len > RTL_RX_BUF_SZ - RTL_ETH_FCS_LEN) {
            /* Longer than the buffer the slot was armed with. */
            STAT_INC(dev, rx_dropped);
            STAT_INC(dev, rx_length_errors);
            (void)rtl_rx_release(&dev->rx, addr, RTL_RX_BUF_SZ);
            continue;
        }
        if (len > max) {
            STAT_INC(dev, rx_dropped);
            (void)rtl_rx_release(&dev->rx, addr, RTL_RX_BUF_SZ);
            continue;
        }
        dev->dma->invalidate(buf, len);
        memcpy(out, buf, len);
        (void)rtl_rx_release(&dev->rx, addr, RTL_RX_BUF_SZ);
        STAT_INC(dev, rx_packets);
        STAT_ADD(dev, rx_bytes, len);
        dp_release(dev);
        return (int)len;
    }
}

/* ------------------------------------------------------------------ */
/* IRQ and link                                                         */
/* ------------------------------------------------------------------ */
bool rtl_dev_link_check(struct rtl_dev *dev)
{
    uint8_t ps = RD8(&dev->hw, RTL_PHYSTATUS);
    __atomic_store_n(&dev->phystatus, ps, __ATOMIC_RELAXED);
    uint32_t up = rtl_link_decode(ps).up ? 1u : 0u;
    uint32_t old = __atomic_load_n(&dev->link_up, __ATOMIC_ACQUIRE);
    if (old != up &&
        __atomic_compare_exchange_n(&dev->link_up, &old, up, false,
                                    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        if (up) {
            /* The carrier opens in the watch step, after the link-up
             * patch (r8168 link_on_patch before netif_carrier_on). */
            STAT_INC(dev, link_up_events);
            __atomic_store_n(&dev->link_on_pending, 1, __ATOMIC_RELEASE);
        } else {
            /* Stop TX at once; the watch step clears the rings (r8168
             * link_down_patch: netif_tx_disable, hw_reset, tx_clear). */
            STAT_INC(dev, link_down_events);
            __atomic_store_n(&dev->carrier, 0, __ATOMIC_SEQ_CST);
            __atomic_store_n(&dev->link_on_pending, 0, __ATOMIC_RELEASE);
            __atomic_store_n(&dev->link_off_pending, 1, __ATOMIC_RELEASE);
            if (dev->link_event != NULL) {
                dev->link_event(false);
            }
        }
    }
    return up != 0;
}

void rtl_dev_irq(struct rtl_dev *dev)
{
    uint32_t st = dev_state(dev);
    if (st != RTL_ST_RUNNING && st != RTL_ST_RESETTING) {
        return;
    }
    uint16_t status = RD16(&dev->hw, RTL_INTR_STATUS);
    if (status == 0xFFFFu) {
        /* Reads all-ones: the device or the link went away. Stop. */
        uint32_t expect = st;
        if (__atomic_compare_exchange_n(&dev->state, &expect, RTL_ST_DEAD, false,
                                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            link_gone(dev);
        }
        return;
    }
    if (status == 0) {
        STAT_INC(dev, irqs_spurious);
        return;
    }
    STAT_INC(dev, irqs);
    if (st == RTL_ST_RUNNING) {
        WR16(&dev->hw, RTL_INTR_MASK, 0);
        __atomic_store_n(&dev->irq_masked, 1, __ATOMIC_RELEASE);
    }
    WR16(&dev->hw, RTL_INTR_STATUS, status);
    __atomic_or_fetch(&dev->pending, status, __ATOMIC_RELAXED);
    if (status & RTL_INT_RX_FIFO_OVER) {
        STAT_INC(dev, irq_rx_fifo_over);
    }
    if (status & RTL_INT_RX_DESC_UNAV) {
        STAT_INC(dev, irq_rx_desc_unavail);
    }
    if (status & (RTL_INT_RX_FIFO_OVER | RTL_INT_RX_DESC_UNAV)) {
        __atomic_add_fetch(&dev->rx_nobuf_pending, 1, __ATOMIC_RELAXED);
    }
    if (status & RTL_INT_RX_ERR) {
        STAT_INC(dev, irq_rx_err);     /* frames are counted and dropped in recv */
    }
    if (status & RTL_INT_TX_ERR) {
        STAT_INC(dev, irq_tx_err);     /* the descriptor is reclaimed by tx_reap */
    }
    if (status & RTL_INT_LINKCHG) {
        STAT_INC(dev, irq_linkchg);
        (void)rtl_dev_link_check(dev);
    }
    if (status & RTL_INT_SYSERR) {
        STAT_INC(dev, irq_syserr);
        uint32_t none = RTL_RESET_NONE;
        (void)__atomic_compare_exchange_n(&dev->reset_request, &none, RTL_RESET_SYSERR,
                                          false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
    }
}

/* ------------------------------------------------------------------ */
/* Watch step and recovery                                              */
/* ------------------------------------------------------------------ */
enum rtl_reset_reason rtl_dev_recovery_check(struct rtl_dev *dev, uint32_t now_ms)
{
    /* TX: the oldest unreclaimed descriptor still belongs to the NIC
     * and has for RTL_TX_TIMEOUT_MS with the link up. A descriptor the
     * NIC already handed back is not a hardware stall (net_poll may just
     * not have reaped it yet). */
    struct rtl_ring *tx = &dev->tx;
    bool tx_stuck = tx->cur != tx->dirty && rtl_dev_carrier(dev) &&
                    (tx->desc[rtl_ring_slot(tx, tx->dirty)].opts1 & RTL_DESC_OWN) != 0;
    if (!tx_stuck || !dev->tx_stuck_armed || tx->dirty != dev->tx_watch_dirty) {
        dev->tx_watch_dirty = tx->dirty;
        dev->tx_watch_since_ms = now_ms;
        dev->tx_stuck_armed = tx_stuck;
    } else if (now_ms - dev->tx_watch_since_ms >= RTL_TX_TIMEOUT_MS) {
        return RTL_RESET_TX_TIMEOUT;
    }

    /* RX: the chip reports FIFO overflow / no descriptors while the
     * ring head is still owned by the NIC (it has buffers) and nothing
     * arrives. A full ring the host has not drained is not a stall. */
    uint32_t seen = __atomic_exchange_n(&dev->pending, 0, __ATOMIC_ACQ_REL);
    uint16_t now_status = RD16(&dev->hw, RTL_INTR_STATUS);
    /* Bits outside IntrMask never raise an interrupt, so nothing else
     * acks them: ack here, after sampling, or they read as a fresh
     * symptom every period. */
    uint16_t unmasked = (uint16_t)(now_status & ~dev->cfg.intr_mask);
    if (unmasked != 0) {
        WR16(&dev->hw, RTL_INTR_STATUS, unmasked);
        if (unmasked & RTL_INT_RX_FIFO_OVER) {
            __atomic_add_fetch(&dev->rx_nobuf_pending, 1, __ATOMIC_RELAXED);
        }
    }
    seen |= now_status;
    struct rtl_ring *rx = &dev->rx;
    bool head_nic = (rx->desc[rtl_ring_slot(rx, rx->cur)].opts1 & RTL_DESC_OWN) != 0;
    uint64_t rxp = __atomic_load_n(&dev->st.rx_packets, __ATOMIC_RELAXED);
    bool symptom = (seen & (RTL_INT_RX_FIFO_OVER | RTL_INT_RX_DESC_UNAV)) != 0;
    if (symptom && head_nic && rxp == dev->rx_watch_packets) {
        if (!dev->rx_stall_armed) {
            dev->rx_stall_armed = true;
            dev->rx_stall_since_ms = now_ms;
        } else if (now_ms - dev->rx_stall_since_ms >= RTL_RX_STALL_MS) {
            return RTL_RESET_RX_STALL;
        }
    } else if (rxp != dev->rx_watch_packets || !symptom) {
        dev->rx_stall_armed = false;
    }
    dev->rx_watch_packets = rxp;
    return RTL_RESET_NONE;
}

/* Wait out a data-path call in progress (each is short): 10 ms. */
static bool dp_acquire_wait(struct rtl_dev *dev, uint32_t who)
{
    for (int i = 0; i < 1000; i++) {
        if (dp_acquire(dev, who)) {
            return true;
        }
        hw_udelay(&dev->hw, 10);
    }
    return false;
}

int rtl_dev_reset(struct rtl_dev *dev, enum rtl_reset_reason why)
{
    uint32_t st = dev_state(dev);
    if (st == RTL_ST_DEAD || st == RTL_ST_DOWN) {
        return RTL_E_DEAD;
    }
    if (!dp_acquire_wait(dev, 2)) {
        return RTL_E_BUSY;
    }
    __atomic_store_n(&dev->state, RTL_ST_RESETTING, __ATOMIC_RELEASE);
    struct rtl_hw *hw = &dev->hw;
    rtl_hw_irq_off(hw);
    int rc = RTL_OK;
    if (RD32(hw, RTL_TXCONFIG) == 0xFFFFFFFFu) {
        rc = RTL_E_DEAD;
    } else {
        /* r8168 rtl8168_reset_task order: stop the MAC (RX filter off,
         * RXDV gate, FIFO drain, CmdReset) BEFORE the rings are re-armed,
         * so the NIC never walks a ring that is being rewritten. */
        rc = rtl_hw_nic_reset(hw);
        if (rc == RTL_OK) {
            rings_reset(dev);
            rc = rtl_hw_config(hw, &dev->cfg);
        }
        if (rc == RTL_OK) {
            if (rtl_dev_link_up(dev)) {
                rtl_hw_link_on(hw, RD8(hw, RTL_PHYSTATUS));
            }
            __atomic_store_n(&dev->irq_masked, 0, __ATOMIC_RELEASE);
            rtl_hw_start(hw, dev->cfg.intr_mask);
        }
    }
    dev->last_reset_reason = why;
    dev->last_reset_rc = rc;
    dev->tx_watch_dirty = dev->tx.dirty;
    dev->tx_stuck_armed = false;
    dev->rx_stall_armed = false;
    if (rc == RTL_OK) {
        if (why == RTL_RESET_LINK_DOWN || why == RTL_RESET_LINK_UP) {
            STAT_INC(dev, link_resets);
        } else {
            STAT_INC(dev, resets);
        }
        if (why == RTL_RESET_TX_TIMEOUT) {
            STAT_INC(dev, tx_timeouts);
        } else if (why == RTL_RESET_RX_STALL) {
            STAT_INC(dev, rx_stalls);
        }
        __atomic_store_n(&dev->state, RTL_ST_RUNNING, __ATOMIC_RELEASE);
    } else {
        STAT_INC(dev, reset_failures);
        __atomic_store_n(&dev->state, RTL_ST_DEAD, __ATOMIC_RELEASE);
        link_gone(dev);
    }
    dp_release(dev);
    return rc;
}

enum rtl_reset_reason rtl_dev_watch(struct rtl_dev *dev, uint32_t now_ms)
{
    if (dev_state(dev) != RTL_ST_RUNNING) {
        return RTL_RESET_NONE;
    }
    if (RD32(&dev->hw, RTL_TXCONFIG) == 0xFFFFFFFFu) {
        uint32_t expect = RTL_ST_RUNNING;
        if (__atomic_compare_exchange_n(&dev->state, &expect, RTL_ST_DEAD, false,
                                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            link_gone(dev);
        }
        return RTL_RESET_NONE;
    }
    (void)rtl_dev_link_check(dev);
    if (__atomic_exchange_n(&dev->link_off_pending, 0, __ATOMIC_ACQ_REL) != 0) {
        /* Carrier lost: clear the rings as r8168 link_down_patch does
         * (frames posted before the stop are dropped, held segments go
         * back at the next reap). */
        int rc = rtl_dev_reset(dev, RTL_RESET_LINK_DOWN);
        if (rc == RTL_E_BUSY) {
            __atomic_store_n(&dev->link_off_pending, 1, __ATOMIC_RELEASE);
        }
        if (rc != RTL_OK) {
            return RTL_RESET_NONE;
        }
    }
    if (rtl_dev_link_up(dev) &&
        __atomic_exchange_n(&dev->link_on_pending, 0, __ATOMIC_ACQ_REL) != 0) {
        /* Link back: the 8168 sends nothing after a link loss until the
         * MAC is reset and started again with the link up (measured,
         * #25: an empty ring cleared during the outage still stalled
         * until the 5 s TX timeout reset). r8168 link_on_patch does the
         * same: rtl8168_hw_config (which resets the MAC), hw_start. */
        int rc = rtl_dev_reset(dev, RTL_RESET_LINK_UP);
        if (rc == RTL_E_BUSY) {
            __atomic_store_n(&dev->link_on_pending, 1, __ATOMIC_RELEASE);
            return RTL_RESET_NONE;
        }
        if (rc != RTL_OK) {
            return RTL_RESET_NONE;
        }
        link_on(dev);
    }
    enum rtl_reset_reason why =
        (enum rtl_reset_reason)__atomic_exchange_n(&dev->reset_request, RTL_RESET_NONE,
                                                   __ATOMIC_ACQ_REL);
    if (why == RTL_RESET_NONE) {
        why = rtl_dev_recovery_check(dev, now_ms);
    }
    if (why != RTL_RESET_NONE) {
        if (rtl_dev_reset(dev, why) == RTL_E_BUSY) {
            /* Data path held the rings for 10 ms; try next period. */
            __atomic_store_n(&dev->reset_request, why, __ATOMIC_RELEASE);
        }
    }
    return why;
}

enum rtl_reopen_act rtl_reopen_decide(struct rtl_reopen *r, bool c8_usable, uint32_t gen,
                                      bool dev_running, uint32_t now_ms)
{
    if (!c8_usable) {
        return RTL_REOPEN_MARK_DOWN;
    }
    if (r->open && gen == r->opened_gen) {
        if (dev_running) {
            if (!r->running_seen) {
                r->running_seen = true;
                r->running_since_ms = now_ms;
            } else if (r->same_gen_reopens != 0 &&
                       now_ms - r->running_since_ms >= RTL_REOPEN_DECAY_MS) {
                r->same_gen_reopens = 0;
            }
            return RTL_REOPEN_WATCH;
        }
        r->running_seen = false;
        /* Down or dead at the current generation (a refused power-off's
         * drain window, a failed reset): re-open, with the usual backoff
         * if that fails, at most RTL_REOPEN_MAX times per generation (a
         * chip that opens and dies again is not re-opened forever;
         * `rtl reset` forces another round). */
        if (r->same_gen_reopens >= RTL_REOPEN_MAX) {
            return RTL_REOPEN_NONE;
        }
        r->same_gen_reopens++;
        r->open = false;
        r->tried_gen = gen;
        r->attempts = 0;
        r->next_ms = now_ms;
        return RTL_REOPEN_TRY;
    }
    if (gen != r->tried_gen) {
        r->tried_gen = gen;
        r->attempts = 0;
        r->next_ms = now_ms;
        return RTL_REOPEN_TRY;
    }
    if (r->attempts >= RTL_REOPEN_MAX) {
        return RTL_REOPEN_NONE;
    }
    return (int32_t)(now_ms - r->next_ms) >= 0 ? RTL_REOPEN_TRY : RTL_REOPEN_NONE;
}

bool rtl_reopen_done(struct rtl_reopen *r, uint32_t gen, bool ok, uint32_t now_ms)
{
    r->tried_gen = gen;
    if (ok) {
        bool log = r->attempts != 0 || r->forced;   /* a recovery is worth a line */
        if (gen != r->opened_gen) {
            r->same_gen_reopens = 0;
        }
        r->open = true;
        r->opened_gen = gen;
        r->attempts = 0;
        r->forced = false;
        return log;
    }
    r->forced = false;
    r->open = false;
    r->attempts++;
    uint32_t backoff = 200u << (r->attempts - 1u);
    r->next_ms = now_ms + (backoff > 5000u ? 5000u : backoff);
    return r->attempts == 1u || r->attempts == RTL_REOPEN_MAX;
}

void rtl_reopen_force(struct rtl_reopen *r, uint32_t now_ms)
{
    r->open = false;
    r->attempts = 0;
    r->same_gen_reopens = 0;
    r->next_ms = now_ms;
    r->forced = true;
}

int rtl_reopen_run(struct rtl_dev *dev, struct rtl_reopen *r, const struct rtl_reopen_ops *ops,
                   uint32_t gen, uint32_t now_ms)
{
    if (!ops->begin()) {
        (void)rtl_reopen_done(r, gen, false, now_ms);
        return RTL_E_DEAD;
    }
    /* The rebind (probe: BAR2, rtl_hw_bind, identify) happens with the
     * data-path token held, so no `rtl` diagnostic or data-path call
     * sees dev->hw half rebound; the token is given back before the open,
     * which takes it itself. */
    if (!rtl_dev_diag_begin(dev)) {
        ops->end();
        return RTL_E_BUSY;              /* not an attempt: try next period */
    }
    rtl_dev_mark_down(dev);
    /* A bracket lost during an earlier sequence disabled register access;
     * this generation's bracket is held now, so access is safe again,
     * and it must be re-enabled before the probe reads TxConfig. */
    ops->clear_lost();
    bool probed = ops->probe();
    rtl_dev_diag_end(dev);
    int rc;
    if (probed) {
        rc = ops->open(gen);            /* records the result itself */
    } else {
        rc = RTL_E_DEAD;
        if (rtl_reopen_done(r, gen, false, now_ms) && ops->log_probe_failure != NULL) {
            ops->log_probe_failure(gen, r->attempts);
        }
    }
    ops->end();
    return rc;
}

void rtl_dev_mark_down(struct rtl_dev *dev)
{
    uint32_t st = dev_state(dev);
    if (st == RTL_ST_RUNNING || st == RTL_ST_RESETTING) {
        __atomic_store_n(&dev->state, RTL_ST_DOWN, __ATOMIC_RELEASE);
    }
    link_gone(dev);
}

void rtl_wol_string(struct rtl_hw *hw, char *buf, size_t len)
{
    size_t n = 0;
    uint8_t c1 = RD8(hw, 0x52), c3 = RD8(hw, RTL_CONFIG3), c5 = RD8(hw, RTL_CONFIG5);
    uint32_t de = 0;
    bool magic = (c3 & 0x20u) != 0 || (eri_read_ok(hw, 0xDE, 1, &de) && (de & 1u));
    if (len == 0) {
        return;
    }
    if (c1 & 0x01u) {                         /* PMEnable */
        if ((c3 & 0x10u) && n + 1 < len) {    /* LinkUp */
            buf[n++] = 'p';
        }
        if ((c5 & 0x10u) && n + 1 < len) {    /* UWF */
            buf[n++] = 'u';
        }
        if ((c5 & 0x20u) && n + 1 < len) {    /* MWF */
            buf[n++] = 'm';
        }
        if ((c5 & 0x40u) && n + 1 < len) {    /* BWF */
            buf[n++] = 'b';
        }
        if (magic && n + 1 < len) {
            buf[n++] = 'g';
        }
    }
    if (n == 0 && len > 1) {
        buf[n++] = 'd';
    }
    buf[n] = '\0';
}

const char *rtl_reset_reason_name(uint32_t why)
{
    switch (why) {
    case RTL_RESET_NONE:       return "none";
    case RTL_RESET_TX_TIMEOUT: return "tx-timeout";
    case RTL_RESET_RX_STALL:   return "rx-stall";
    case RTL_RESET_SYSERR:     return "syserr";
    case RTL_RESET_MANUAL:     return "manual";
    case RTL_RESET_LINK_DOWN:  return "link-down";
    case RTL_RESET_LINK_UP:    return "link-up";
    default:                   return "?";
    }
}

const char *rtl_state_name(uint32_t st)
{
    switch (st) {
    case RTL_ST_DOWN:      return "down";
    case RTL_ST_RUNNING:   return "running";
    case RTL_ST_RESETTING: return "resetting";
    case RTL_ST_DEAD:      return "dead";
    default:               return "?";
    }
}

/* ------------------------------------------------------------------ */
/* Evidence dumps                                                       */
/* ------------------------------------------------------------------ */
const char *rtl_mmio_name(uint32_t off, char *buf, size_t len)
{
    static const struct { uint8_t off; const char *n; } names[] = {
        { 0x00, "MAC0" }, { 0x04, "MAC4" }, { 0x08, "MAR0" }, { 0x0C, "MAR4" },
        { 0x20, "TxDescStartAddrLow" }, { 0x24, "TxDescStartAddrHigh" },
        { 0x34, "ChipCmd_area" }, { 0x38, "TxPoll_area" },
        { 0x3C, "IntrMask_IntrStatus" }, { 0x40, "TxConfig" }, { 0x44, "RxConfig" },
        { 0x50, "Cfg9346_Config0_1_2" }, { 0x54, "Config3_4_5" }, { 0x58, "TimeInt0" },
        { 0x60, "PHYAR" }, { 0x6C, "PHYstatus" }, { 0xD8, "RxMaxSize_area" },
        { 0xE0, "CPlusCmd_IntrMitigate" }, { 0xE4, "RxDescAddrLow" },
        { 0xE8, "RxDescAddrHigh" }, { 0xEC, "MaxTxPacketSize" },
    };
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if (names[i].off == off) {
            return names[i].n;
        }
    }
    uart_snprintf(buf, len, "%02X", (unsigned)off);
    return buf;
}

void rtl_dump_mmio(struct rtl_hw *hw, rtl_emit_fn emit, void *ctx)
{
    char name[48], tmp[8], line[96];
    for (uint32_t off = 0; off < 0x100; off += 4) {
        uint32_t v = RD32(hw, off);
        uart_snprintf(name, sizeof(name), "RTL_%s", rtl_mmio_name(off, tmp, sizeof(tmp)));
        uart_snprintf(line, sizeof(line), "%-36s 0x%08x 0x%08X", name, (unsigned)off,
                      (unsigned)v);
        emit(ctx, line);
    }
}

void rtl_dump_mmd(struct rtl_hw *hw, rtl_emit_fn emit, void *ctx)
{
    static const struct { uint8_t dev; uint8_t reg; } regs[] = {
        { 3, 1 }, { 3, 20 }, { 7, 60 }, { 7, 61 },
    };
    char line[64];
    for (size_t i = 0; i < sizeof(regs) / sizeof(regs[0]); i++) {
        uint16_t v = rtl_phy_mmd_read(hw, regs[i].dev, regs[i].reg);
        uart_snprintf(line, sizeof(line), "MMD%u.%u %u.%u 0x%04X", (unsigned)regs[i].dev,
                      (unsigned)regs[i].reg, (unsigned)regs[i].dev, (unsigned)regs[i].reg,
                      (unsigned)v);
        emit(ctx, line);
    }
    uart_snprintf(line, sizeof(line), "ERI 0x1E0 0x%08X", (unsigned)rtl_eri_read(hw, 0x1E0, 4));
    emit(ctx, line);
}

void rtl_dump_eri_1e0(struct rtl_hw *hw, rtl_emit_fn emit, void *ctx)
{
    char line[40];
    uart_snprintf(line, sizeof(line), "ERI 0x1E0 0x%08X", (unsigned)rtl_eri_read(hw, 0x1E0, 4));
    emit(ctx, line);
}

void rtl_eee_read(struct rtl_hw *hw, struct rtl_eee *out)
{
    memset(out, 0, sizeof(*out));
    out->supported = rtl_phy_mmd_read(hw, 3, 20) & 0x0006u;
    out->advertised = phy_read_paged(hw, 0x0A5D, 0x10) & 0x0006u;
    out->lp_advertised = phy_read_paged(hw, 0x0A5D, 0x11) & 0x0006u;
    uint32_t mac = 0;
    out->enabled = eri_read_ok(hw, 0x1B0, 2, &mac) && (mac & 0x3u) != 0;
    out->active = out->enabled &&
                  (out->supported & out->advertised & out->lp_advertised) != 0;
    uint8_t ps = RD8(hw, RTL_PHYSTATUS);
    uint32_t t = rtl_mac_ocp_read(hw, 0xE048);
    if (ps & RTL_PHY_LINK) {
        out->tx_lpi_us = (ps & RTL_PHY_1000F) ? t * 8u / 1000u :
                         (ps & RTL_PHY_100) ? t * 80u / 1000u : 0u;
    }
}

static void eee_modes(rtl_emit_fn emit, void *ctx, const char *label, uint16_t m)
{
    char line[96];
    char pad[64];
    size_t np = strlen(label);
    if (np >= sizeof(pad)) {
        np = sizeof(pad) - 1;
    }
    memset(pad, ' ', np);
    pad[np] = '\0';
    if ((m & 0x0006u) == 0) {
        uart_snprintf(line, sizeof(line), "\t%sNot reported", label);
        emit(ctx, line);
        return;
    }
    bool first = true;
    if (m & 0x0002u) {
        uart_snprintf(line, sizeof(line), "\t%s100baseT/Full", label);
        emit(ctx, line);
        first = false;
    }
    if (m & 0x0004u) {
        if (first) {
            uart_snprintf(line, sizeof(line), "\t%s1000baseT/Full", label);
        } else {
            uart_snprintf(line, sizeof(line), "\t%s1000baseT/Full", pad);
        }
        emit(ctx, line);
    }
}

void rtl_dump_eee(struct rtl_hw *hw, const char *ifname, rtl_emit_fn emit, void *ctx)
{
    struct rtl_eee e;
    char line[96];
    rtl_eee_read(hw, &e);
    uart_snprintf(line, sizeof(line), "EEE settings for %s:", ifname);
    emit(ctx, line);
    uart_snprintf(line, sizeof(line), "\tEEE status: %s",
                  !e.enabled ? "disabled" : e.active ? "enabled - active" : "enabled - inactive");
    emit(ctx, line);
    if (e.enabled) {
        uart_snprintf(line, sizeof(line), "\tTx LPI: %u (us)", (unsigned)e.tx_lpi_us);
    } else {
        uart_snprintf(line, sizeof(line), "\tTx LPI: disabled");
    }
    emit(ctx, line);
    eee_modes(emit, ctx, "Supported EEE link modes:  ", e.supported);
    eee_modes(emit, ctx, "Advertised EEE link modes:  ", e.advertised);
    eee_modes(emit, ctx, "Link partner advertised EEE link modes:  ", e.lp_advertised);
}

void rtl_dump_phy(struct rtl_hw *hw, rtl_emit_fn emit, void *ctx)
{
    char line[48];
    for (uint32_t reg = 0; reg < 32; reg++) {
        uint16_t v = rtl_phy_std_read(hw, reg);
        if (reg == 1u || reg == 6u) {
            /* BMSR and ANER hold latched bits (link-down latch, page
             * received) cleared by the read: report the second read, the
             * current state. linux_regs.sh reads once: its BMSR is
             * current because phylib polls BMSR; nothing in Linux's PHY
             * path reads ANER, so why its single ANER read shows
             * page-received clear is not established. */
            v = rtl_phy_std_read(hw, reg);
        }
        uart_snprintf(line, sizeof(line), "PHY_REG%02u %u 0x%04X", (unsigned)reg,
                      (unsigned)reg, (unsigned)v);
        emit(ctx, line);
    }
}
