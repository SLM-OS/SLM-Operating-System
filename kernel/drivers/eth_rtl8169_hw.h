/*
 * eth_rtl8169_hw.h - Realtek RTL8168 hardware core (#25), portable.
 *
 * Everything the RTL8168H driver does to the chip, written against a
 * register-access table (struct rtl_io) instead of raw MMIO, so the
 * QEMU suite runs the real init sequence, IRQ handling, link tracking,
 * data path and recovery against a fake register file
 * (kernel/tests/test_rtl8168_hw.c). The Jetson glue
 * (eth_rtl8169.c) supplies the real table (BAR2 at 0x35_2800_4000
 * behind PCIe C8), the DMA memory and the MSI-X hook. Nothing in this
 * file touches C8, allocates, prints, sleeps on a scheduler or takes a
 * lock; the waits are bounded busy-waits through io->udelay.
 *
 * Chip: 10EC:8168 rev 0x15, TxConfig 0x57100F80 on jetson-nano-2.
 * TxConfig & 0x7c800000 = 0x54000000 with ICVer 0x00100000 is
 * Realtek r8168's CFG_METHOD_30 (RTL8168H/8111H; METHOD_35/36 when
 * MAC OCP 0xD006 says so); mainline r8169's XID (TxConfig >> 20 &
 * 0xfcf = 0x541) maps it to RTL_GIGA_MAC_VER_46. Stock L4T drives it
 * with Realtek's out-of-tree r8168 8.053.00, so the init sequence
 * below follows r8168's METHOD_30 path (rtl8168_exit_oob,
 * rtl8168_hw_init, rtl8168_hw_ephy_config, rtl8168_hw_phy_config,
 * rtl8168_hw_config, rtl8168_hw_start, rtl8168_set_speed_xmii),
 * cross-checked with mainline r8169 (rtl_hw_init_8168g,
 * rtl_hw_start_8168h_1, rtl8168h_2_hw_phy_config). References:
 * ~/slmos-ref/linux/r8168-8.053.00/r8168_n.c, r8168.h,
 * ~/slmos-ref/linux/linux-r8169-main.c, linux-r8169-phy-config.c.
 *
 * Not done, on purpose: r8168 also writes Realtek's MAC MCU patch
 * (rtl8168_set_mac_mcu_8168h_2) and PHY MCU RAM code
 * (rtl8168_set_phy_mcu_8168h_2); mainline r8169 loads the same from
 * the linux-firmware file rtl_nic/rtl8168h-2.fw. SLM-OS ships neither
 * vendor blob. The PHY MCU code version the chip reports is read and
 * shown (rtl_hw_phy_mcu_code_ver; r8168 expects 0x0083).
 */

#ifndef ETH_RTL8169_HW_H
#define ETH_RTL8169_HW_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "eth_rtl8169_ring.h"

/* ------------------------------------------------------------------ */
/* Registers (BAR2 offsets) and bits                                    */
/* ------------------------------------------------------------------ */
#define RTL_MAC0            0x00
#define RTL_MAC4            0x04
#define RTL_MAR0            0x08
#define RTL_MAR4            0x0C
#define RTL_CNT_ADDR_LO     0x10    /* tally counter dump address */
#define RTL_CNT_ADDR_HI     0x14
#define RTL_LED_FEATURE     0x1B
#define RTL_TXDESC_LO       0x20
#define RTL_TXDESC_HI       0x24
#define RTL_CHIPCMD         0x37
#define RTL_TXPOLL          0x38
#define RTL_INTR_MASK       0x3C
#define RTL_INTR_STATUS     0x3E
#define RTL_TXCONFIG        0x40
#define RTL_RXCONFIG        0x44
#define RTL_TCTR            0x48
#define RTL_CFG9346         0x50
#define RTL_CONFIG2         0x53
#define RTL_CONFIG3         0x54
#define RTL_CONFIG5         0x56
#define RTL_TDFNR           0x57
#define RTL_TIMEINT0        0x58
#define RTL_TIMEINT1        0x5C
#define RTL_CSIDR           0x64
#define RTL_CSIAR           0x68
#define RTL_PHYSTATUS       0x6C
#define RTL_ERIDR           0x70
#define RTL_ERIAR           0x74
#define RTL_EPHYAR          0x80
#define RTL_TIMEINT2        0x8C
#define RTL_MACOCP          0xB0
#define RTL_PHYOCP          0xB8
#define RTL_DLLPR           0xD0
#define RTL_MCU             0xD3
#define RTL_RXMAXSIZE       0xDA
#define RTL_CPLUSCMD        0xE0
#define RTL_INTR_MITIGATE   0xE2
#define RTL_RXDESC_LO       0xE4
#define RTL_RXDESC_HI       0xE8
#define RTL_MTPS            0xEC
#define RTL_MISC            0xF0
#define RTL_MISC_1          0xF2
#define RTL_TIMEINT3        0xF4

/* Interrupt status / mask bits */
#define RTL_INT_SYSERR       0x8000u
#define RTL_INT_PCS_TIMEOUT  0x4000u
#define RTL_INT_SWINT        0x0100u
#define RTL_INT_TX_DESC_UNAV 0x0080u
#define RTL_INT_RX_FIFO_OVER 0x0040u
#define RTL_INT_LINKCHG      0x0020u
#define RTL_INT_RX_DESC_UNAV 0x0010u
#define RTL_INT_TX_ERR       0x0008u
#define RTL_INT_TX_OK        0x0004u
#define RTL_INT_RX_ERR       0x0002u
#define RTL_INT_RX_OK        0x0001u

/*
 * Interrupt mask. r8168 METHOD_30 uses RxDescUnavail | TxOK | RxOK |
 * SWInt (0x0115, the value in the Linux register dump) and finds
 * carrier changes by polling PHYstatus from a work item. SLM-OS adds
 * LinkChg, so a cable pull stops TX and reaches net_driver_link_event()
 * at IRQ time instead of at the next poll (the 100 ms PHYstatus poll stays as the
 * backstop), and RxErr | TxErr (mainline r8169's NAPI event set), so
 * error completions are processed and counted at once: 0x013F.
 */
#define RTL_IRQ_MASK  (RTL_INT_RX_DESC_UNAV | RTL_INT_TX_OK | RTL_INT_RX_OK | \
                       RTL_INT_SWINT | RTL_INT_LINKCHG | RTL_INT_RX_ERR | \
                       RTL_INT_TX_ERR)

/* TX descriptor opts2 checksum offload (8168C and later; r8168
 * TxIPCS_C / TxTCPCS_C / TxUDPCS_C / TxIPV6F_C, TCPHO_SHIFT 18). */
#define RTL_TD1_IPV6_CS      (1u << 28)
#define RTL_TD1_IPV4_CS      (1u << 29)
#define RTL_TD1_TCP_CS       (1u << 30)
#define RTL_TD1_UDP_CS       (1u << 31)
#define RTL_TD1_TCPHO_SHIFT  18

/* EEE advertisement r8168 programs by default (MMD 7.60: 100TX | 1000T). */
#define RTL_EEE_ADV          0x0006u

/* ChipCmd */
#define RTL_CMD_STOP_REQ   0x80u
#define RTL_CMD_RESET      0x10u
#define RTL_CMD_RX_ENB     0x08u
#define RTL_CMD_TX_ENB     0x04u
/* TxPoll */
#define RTL_TXPOLL_NPQ     0x40u
/* Cfg9346 */
#define RTL_CFG9346_UNLOCK 0xC0u
/* RxConfig */
#define RTL_RX_ACCEPT_ERR     0x20u
#define RTL_RX_ACCEPT_RUNT    0x10u
#define RTL_RX_ACCEPT_BCAST   0x08u
#define RTL_RX_ACCEPT_MCAST   0x04u
#define RTL_RX_ACCEPT_MYPHYS  0x02u
#define RTL_RX_ACCEPT_ALLPHYS 0x01u
#define RTL_RX_ACCEPT_MASK    0x3Fu
#define RTL_RX_DMA_BURST      (7u << 8)
#define RTL_RX_EARLY_OFF_V2   (1u << 11)
#define RTL_RX_SINGLE_FETCH   (1u << 14)
#define RTL_RX_128_INT_EN     (1u << 15)
/* r8168 RCR_Cfg for METHOD_29/30 plus Rx_Single_fetch_V2 (no RSS),
 * and the RxConfig bits r8168 keeps from the chip (RxConfigMask). */
#define RTL_RXCFG_8168H       (RTL_RX_128_INT_EN | RTL_RX_SINGLE_FETCH | \
                               RTL_RX_EARLY_OFF_V2 | RTL_RX_DMA_BURST)
#define RTL_RXCFG_KEEP_MASK   0xFF7E5880u
/* TxConfig */
#define RTL_TXCFG_DMA_UNLIMITED (7u << 8)
#define RTL_TXCFG_IFG           (3u << 24)
#define RTL_TXCFG_AUTO_FIFO     (1u << 7)
#define RTL_TXCFG_EMPTY         (1u << 11)
/* CPlusCmd */
#define RTL_CPCMD_INTT_1       0x0001u
#define RTL_CPCMD_RXCHKSUM     0x0020u
#define RTL_CPCMD_RXVLAN       0x0040u
#define RTL_CPCMD_NORMAL_MODE  0x2000u
/* Bits r8168's hw_config clears in cp_cmd (EnableBist, Macdbgo_oe,
 * Force_halfdup, Force_rxflow_en, Force_txflow_en, Cxpl_dbg_sel, ASF,
 * Macdbgo_sel) plus PktCntrDisable (cleared without timer interrupts). */
#define RTL_CPCMD_CLEAR        0xDF9Cu
/* PHYstatus */
#define RTL_PHY_TXFLOW   0x40u
#define RTL_PHY_RXFLOW   0x20u
#define RTL_PHY_1000F    0x10u
#define RTL_PHY_100      0x08u
#define RTL_PHY_10       0x04u
#define RTL_PHY_LINK     0x02u
#define RTL_PHY_FULLDUP  0x01u
/* MCU (0xD3) */
#define RTL_MCU_NOW_IS_OOB   0x80u
#define RTL_MCU_TX_EMPTY     0x20u
#define RTL_MCU_RX_EMPTY     0x10u
#define RTL_MCU_LL_RDY       0x02u
/* MISC_1 (0xF2) */
#define RTL_MISC1_RXDV_GATE  0x08u
/* ERIAR / OCP / EPHY / CSI */
#define RTL_ERIAR_FLAG       0x80000000u
#define RTL_ERIAR_EXGMAC     0x00000000u
#define RTL_OCP_FLAG         0x80000000u
#define RTL_EPHYAR_FLAG      0x80000000u
#define RTL_CSIAR_FLAG       0x80000000u
#define RTL_CSIAR_BYTE_EN    0x0000F000u

/* RX descriptor opts2: VLAN tag present (the NIC stripped one, CPlusCmd
 * RxVlan); the TCI is in bits 15:0, byte-swapped (r8168 swab16). */
#define RTL_RX_VLAN_TAG      (1u << 16)
/* VLAN ID of a stripped tag (0 for a priority-tagged frame). */
static inline uint16_t rtl_rx_vlan_id(uint32_t opts2)
{
    uint16_t tci = (uint16_t)(((opts2 & 0xFFu) << 8) | ((opts2 >> 8) & 0xFFu));
    return (uint16_t)(tci & 0x0FFFu);
}
/* RX checksum results, 8168C and later descriptor format (r8168
 * rtl8168_rx_csum): opts1 protocol and fail bits, opts2 IP version. */
#define RTL_RX_UDPT          (1u << 18)
#define RTL_RX_TCPT          (1u << 17)
#define RTL_RX_IPF           (1u << 16)
#define RTL_RX_UDPF          (1u << 15)
#define RTL_RX_TCPF          (1u << 14)
#define RTL_RX_V6F           (1u << 31)   /* opts2 */
#define RTL_RX_V4F           (1u << 30)   /* opts2 */

enum rtl_rx_csum {
    RTL_RX_CSUM_NONE = 0,   /* not checked by the NIC (not TCP/UDP over IP) */
    RTL_RX_CSUM_OK,         /* IP header (v4) and TCP/UDP checksums good */
    RTL_RX_CSUM_BAD,        /* the NIC found a bad IPv4/TCP/UDP checksum */
};
/* Pure decode of a received descriptor's checksum status. */
enum rtl_rx_csum rtl_rx_csum_status(uint32_t opts1, uint32_t opts2);

/* Sizes */
#define RTL_TX_RING_SIZE     1024u   /* r8168 default (ethtool -g) */
#define RTL_RX_RING_SIZE     1024u
#define RTL_RX_BUF_SZ        0x05F2u /* r8168 RX_BUF_SIZE: 1522 B, also RxMaxSize */
#define RTL_BUF_STRIDE       2048u   /* one buffer per 2 KB, two per page */
#define RTL_TX_MAX_FRAME     1514u   /* MTU 1500 + Ethernet header, no FCS */
#define RTL_RX_BUDGET        64u     /* frames per net_poll (NAPI weight) */
#define RTL_TALLY_BYTES      64u     /* tally counter block, 64-byte aligned */

/* Return codes (net.h's NET_E_* are mapped by the glue). */
#define RTL_OK            0
#define RTL_E_TIMEOUT    (-1)   /* a flag poll did not complete */
#define RTL_E_BUSY       (-2)   /* TX ring full, or recovery holds the rings */
#define RTL_E_INVAL      (-3)
#define RTL_E_UNSUPPORTED (-4)  /* not an RTL8168H */
#define RTL_E_DEAD       (-5)   /* registers read all-ones: device gone */
#define RTL_E_NOMEM      (-6)
#define RTL_E_NO_CARRIER (-7)   /* send while the carrier is down: frame dropped */

/* ------------------------------------------------------------------ */
/* Register access                                                      */
/* ------------------------------------------------------------------ */
struct rtl_io {
    void     *ctx;
    uint8_t  (*rd8)(void *ctx, uint32_t off);
    uint16_t (*rd16)(void *ctx, uint32_t off);
    uint32_t (*rd32)(void *ctx, uint32_t off);
    void     (*wr8)(void *ctx, uint32_t off, uint8_t v);
    void     (*wr16)(void *ctx, uint32_t off, uint16_t v);
    void     (*wr32)(void *ctx, uint32_t off, uint32_t v);
    void     (*udelay)(void *ctx, uint32_t us);
};

/* ------------------------------------------------------------------ */
/* Chip identification (pure)                                           */
/* ------------------------------------------------------------------ */
struct rtl_chip {
    uint32_t    txconfig;      /* raw TxConfig at probe */
    uint16_t    xid;           /* r8169: (TxConfig >> 20) & 0xfcf */
    uint8_t     r8169_mac_ver; /* RTL_GIGA_MAC_VER_xx, 0 = unknown */
    uint8_t     r8168_cfg;     /* r8168 CFG_METHOD_xx, 0 = unknown */
    bool        supported;     /* the 8168H family this driver programs */
    const char *name;
};

/* Decode TxConfig. Returns RTL_OK for an RTL8168H (CFG_METHOD_29/30;
 * 30 may later be refined to 35/36 from MAC OCP 0xD006 by
 * rtl_hw_identify), RTL_E_DEAD for all-ones, RTL_E_UNSUPPORTED else. */
int rtl_chip_identify(uint32_t txconfig, struct rtl_chip *out);

/* ------------------------------------------------------------------ */
/* Hardware handle and indirect accessors                               */
/* ------------------------------------------------------------------ */
struct rtl_hw {
    const struct rtl_io *io;
    struct rtl_chip chip;
    uint16_t ocp_base;         /* paged PHY access: current page base */
    uint32_t flag_timeouts;    /* ERI/OCP/EPHY/CSI/reset polls that timed out */
};

void     rtl_hw_bind(struct rtl_hw *hw, const struct rtl_io *io);
/* Re-point a bound handle at a (new) register window without zeroing it
 * first (an IRQ handler may still read hw->io). */
void     rtl_hw_rebind(struct rtl_hw *hw, const struct rtl_io *io);
/* Read TxConfig, identify, refine METHOD_30 -> 35/36 from MAC OCP. */
int      rtl_hw_identify(struct rtl_hw *hw);

uint32_t rtl_eri_read(struct rtl_hw *hw, uint32_t addr, uint32_t len);
void     rtl_eri_write(struct rtl_hw *hw, uint32_t addr, uint32_t len, uint32_t val);
uint16_t rtl_mac_ocp_read(struct rtl_hw *hw, uint32_t reg);
void     rtl_mac_ocp_write(struct rtl_hw *hw, uint32_t reg, uint16_t val);
void     rtl_mac_ocp_modify(struct rtl_hw *hw, uint32_t reg, uint16_t clear, uint16_t set);
uint16_t rtl_phy_ocp_read(struct rtl_hw *hw, uint32_t reg);
void     rtl_phy_ocp_write(struct rtl_hw *hw, uint32_t reg, uint16_t val);
/* MII-style access: reg 0x1F selects the page (0 = standard page). */
uint16_t rtl_mdio_read(struct rtl_hw *hw, uint32_t reg);
void     rtl_mdio_write(struct rtl_hw *hw, uint32_t reg, uint16_t val);
void     rtl_phy_modify_paged(struct rtl_hw *hw, uint16_t page, uint32_t reg,
                              uint16_t clear, uint16_t set);
uint16_t rtl_ephy_read(struct rtl_hw *hw, uint32_t reg);
void     rtl_ephy_write(struct rtl_hw *hw, uint32_t reg, uint16_t val);
uint32_t rtl_csi_read(struct rtl_hw *hw, uint32_t addr);
void     rtl_csi_write(struct rtl_hw *hw, uint32_t addr, uint32_t val);

/* Standard PHY register `reg` (0..31) of page 0, as the MII ioctl
 * reads it (r8168 rtl8168_mdio_read with page 0). */
uint16_t rtl_phy_std_read(struct rtl_hw *hw, uint32_t reg);
/* PHY MCU RAM code version (r8168 rtl8168_get_hw_phy_mcu_code_ver). */
uint16_t rtl_hw_phy_mcu_code_ver(struct rtl_hw *hw);
/* Clause 45 register through the clause 22 MMD window (regs 13/14);
 * the window registers are restored afterwards. */
uint16_t rtl_phy_mmd_read(struct rtl_hw *hw, uint32_t devad, uint32_t reg);
/* r8168 rtl8168_enable_eee + rtl8168_disable_adv_eee for METHOD_30. */
void     rtl_hw_eee_enable(struct rtl_hw *hw);

/* TX checksum offload for one frame (written in place in its TX
 * buffer): IPv4 TCP/UDP -> IPCS + TCPCS/UDPCS; IPv6 TCP/UDP -> IPV6F +
 * TCPCS/UDPCS + transport offset; the L4 checksum field is seeded with
 * the pseudo-header sum (what Linux hands these NICs for
 * CHECKSUM_PARTIAL). Other IPv4 frames (fragments, ICMP, IGMP) get their
 * IP header checksum computed here. Returns the opts2 bits (0 = no
 * offload requested). */
uint32_t rtl_tx_csum_prepare(uint8_t *frame, size_t len);
/* Same, for a frame of frame_len bytes of which only the first `avail`
 * are in `frame` (scatter-gather: a driver-owned copy of the header
 * segment). *need_more is set (and 0 returned, nothing written) when
 * the headers the offload needs reach beyond `avail`. */
uint32_t rtl_tx_csum_prepare_ex(uint8_t *frame, size_t avail, size_t frame_len,
                                bool *need_more);

/* ------------------------------------------------------------------ */
/* Bring-up steps (r8168 METHOD_30 order)                               */
/* ------------------------------------------------------------------ */
/* Mask and ack every interrupt, stop the chip timers. */
void rtl_hw_irq_off(struct rtl_hw *hw);
/* rtl8168_nic_reset: RX filter off, RXDV gate, FIFO drain, CmdReset.
 * RTL_E_TIMEOUT when CmdReset never cleared. */
int  rtl_hw_nic_reset(struct rtl_hw *hw);
/* rtl8168_exit_oob: take the MAC from the firmware (OOB) to the driver. */
int  rtl_hw_exit_oob(struct rtl_hw *hw);
/* rtl8168_hw_init: UPS off, DMA aggregation off, OCP PHY power saving off. */
void rtl_hw_init(struct rtl_hw *hw);
/* Read the MAC address: MAC0..5, else the ERI 0xE0 backup. */
int  rtl_hw_read_mac(struct rtl_hw *hw, uint8_t mac[6]);
/* Write the station address (Cfg9346 unlocked around it). */
void rtl_hw_write_mac(struct rtl_hw *hw, const uint8_t mac[6]);
void rtl_hw_ephy_config(struct rtl_hw *hw);
/* PHY reset + METHOD_30 PHY parameters. */
int  rtl_hw_phy_config(struct rtl_hw *hw);

struct rtl_hw_cfg {
    uint64_t tx_ring_dma;      /* 256-byte aligned */
    uint64_t rx_ring_dma;
    uint64_t tally_dma;        /* 64-byte aligned, 0 = none */
    uint16_t intr_mask;        /* written by rtl_hw_start */
    uint32_t mar[2];           /* multicast filter MAR0..7 */
    bool     accept_mcast;
    bool     tx_csum;          /* request TX checksums per frame */
    bool     rx_csum;          /* drop frames the NIC flags with a bad checksum */
};
/* rtl8168_hw_config for METHOD_30 (also resets the chip first).
 * RTL_E_TIMEOUT when CmdReset never cleared (nothing else programmed). */
int  rtl_hw_config(struct rtl_hw *hw, const struct rtl_hw_cfg *cfg);
/* rtl8168_hw_start: Tx/Rx on, interrupts on. */
void rtl_hw_start(struct rtl_hw *hw, uint16_t intr_mask);
/* PHY power up, advertise 10/100/1000 + pause, restart autoneg. Does
 * not wait for the link (net_driver carrier contract). */
void rtl_hw_phy_start_aneg(struct rtl_hw *hw);
/* BMCR power-down on/off (power-up also restarts autonegotiation): a
 * carrier drop without touching the cable, for `rtl linkflap`. */
void rtl_hw_phy_power(struct rtl_hw *hw, bool on);
/* Test-only link-speed check (`rtl speed`): restart autonegotiation
 * advertising one mode, 1000/full, 100/full or 10/full (mbps), or every
 * mode the driver normally advertises (mbps 0). The link partner
 * negotiates that mode cleanly (forcing BMCR instead would leave an
 * autonegotiating partner at half duplex). RTL_OK or RTL_E_INVAL. */
int  rtl_hw_phy_advertise(struct rtl_hw *hw, uint32_t mbps);
/* Disarm Wake-on-LAN (LinkUp, Magic, unicast/multicast/broadcast wake
 * and ERI 0xDE magic) left armed by firmware: SLM-OS has no suspend or
 * shutdown path that keeps the NIC in D3 with PME, so it reports and
 * leaves Wake-on "d". Cfg9346 is unlocked around the writes. */
void rtl_hw_wol_disable(struct rtl_hw *hw);
/* r8168 rtl8168_link_on_patch: TxConfig duplex bits from PHYstatus. */
void rtl_hw_link_on(struct rtl_hw *hw, uint8_t phystatus);

/* Multicast hash for one group address (r8168 rtl8168_hw_set_rx_packet_filter,
 * including its word swap): ORs the group's bit into mar[2]. */
void rtl_mcast_hash_add(uint32_t mar[2], const uint8_t addr[6]);

/* ------------------------------------------------------------------ */
/* Link decode (pure)                                                   */
/* ------------------------------------------------------------------ */
struct rtl_link {
    bool     up;
    bool     full_duplex;
    uint16_t speed_mbps;       /* 10 / 100 / 1000, 0 when down */
    bool     tx_pause, rx_pause;
};
struct rtl_link rtl_link_decode(uint8_t phystatus);

/* ------------------------------------------------------------------ */
/* Device: data path, IRQ, link tracking, recovery                      */
/* ------------------------------------------------------------------ */
struct rtl_dma_ops {
    void     (*clean)(const void *p, size_t n);       /* CPU wrote, device reads */
    void     (*invalidate)(const void *p, size_t n);  /* device wrote, CPU reads */
    uint64_t (*to_dma)(const void *p);                /* CPU address -> bus address */
};

struct rtl_stats {
    uint64_t rx_packets, rx_bytes, tx_packets, tx_bytes;
    uint64_t rx_errors, rx_crc_errors, rx_length_errors, rx_dropped;
    uint64_t rx_vlan_dropped, rx_csum_hw_bad, rx_budget_stops;
    uint64_t tx_busy, tx_doorbell_kicks, tx_csum_offloaded, tx_sg_frames, tx_sg_flattened;
    uint64_t tx_pend_overflow, tx_no_carrier;
    uint64_t irqs, irqs_spurious, irq_rx_fifo_over, irq_rx_desc_unavail;
    uint64_t irq_syserr, irq_linkchg, irq_rx_err, irq_tx_err;
    uint64_t link_up_events, link_down_events;
    uint64_t tx_timeouts, rx_stalls, resets, reset_failures;
    uint64_t link_resets;        /* chip resets on carrier edges, not in resets */
};

enum rtl_state {
    RTL_ST_DOWN = 0,      /* not initialised */
    RTL_ST_RUNNING,
    RTL_ST_RESETTING,     /* recovery owns the rings */
    RTL_ST_DEAD,          /* registers read all-ones; nothing touched again */
};

enum rtl_reset_reason {
    RTL_RESET_NONE = 0,
    RTL_RESET_TX_TIMEOUT,  /* TX descriptors outstanding, no completion */
    RTL_RESET_RX_STALL,    /* RX FIFO overflow / no descriptors, no RX progress */
    RTL_RESET_SYSERR,      /* PCIe system error reported by the chip */
    RTL_RESET_MANUAL,      /* shell request */
    RTL_RESET_LINK_DOWN,   /* carrier lost: rings cleared (r8168 link_down_patch) */
    RTL_RESET_LINK_UP,     /* link back: MAC reset, configured and started again
                            * before the carrier opens (r8168 link_on_patch:
                            * rtl8168_hw_config, which resets, then hw_start).
                            * Both counted in link_resets, not resets. */
};

/* Recovery thresholds. */
#define RTL_TX_TIMEOUT_MS   5000u   /* Linux dev_watchdog default */
#define RTL_RX_STALL_MS     1000u
#define RTL_WATCH_PERIOD_MS 100u

struct rtl_dev {
    struct rtl_hw hw;
    const struct rtl_dma_ops *dma;
    struct rtl_ring tx, rx;
    uint8_t **tx_buf;            /* tx.count buffers of RTL_BUF_STRIDE */
    uint8_t **rx_buf;            /* rx.count buffers of RTL_BUF_STRIDE */
    uint16_t *tx_len;            /* tx.count: frame length at a frame's last slot, else 0 */
    /* Scatter-gather (optional, NULL = copy only): the caller's token per
     * TX slot (set at a held frame's last descriptor), tokens of frames
     * dropped by a reset waiting for release, and the release callback
     * (net_driver_tx_release), called only from net_poll context with the
     * lwIP core lock held: rtl_dev_tx_reap, rtl_dev_tx_drop_held, and the
     * reclaim inside rtl_dev_send / rtl_dev_send_sg on a full ring. */
    void    **tx_token;          /* tx.count */
    void    **tx_pend;           /* tx_pend_cap entries */
    uint32_t  tx_pend_n;
    uint32_t  tx_pend_cap;       /* 2 x tx.count: a second reset before a reap still fits */
    void    (*tx_release)(void *token);
    struct rtl_hw_cfg cfg;
    uint8_t  mac[6];

    volatile uint32_t state;     /* enum rtl_state, atomics */
    volatile uint32_t dp_owner;  /* 0 free, 1 data path, 2 recovery */
    volatile uint32_t irq_masked;/* IRQ handler masked IntrMask (NAPI) */
    volatile uint32_t pending;   /* IntrStatus bits seen since the watch ran */
    volatile uint8_t  phystatus; /* last PHYstatus read */
    volatile uint32_t link_up;   /* PHY link, as last read from PHYstatus */
    /* Carrier: the TX path is open and the stack was told the link is up.
     * Set only after the link-up restart (watch step; the open itself
     * when the link is already up), cleared at
     * once when the link drops; rtl_dev_send refuses while it is 0, so
     * nothing is posted to a MAC without a link (r8168: netif_tx_disable
     * on link down, netif_tx_wake after link_on_patch). */
    volatile uint32_t carrier;
    volatile uint32_t link_on_pending;  /* link-up patch for the watch step */
    volatile uint32_t link_off_pending; /* link-down ring reset for the watch step */
    volatile uint32_t reset_request;   /* enum rtl_reset_reason */
    void (*link_event)(bool up); /* net_driver_link_event, or a test hook */
    /* RX drop events for lack of buffers, reported from rtl_dev_tx_reap
     * (task context): net_stats_rx_no_buffers_inc in the glue. */
    void (*rx_no_buffers)(uint32_t n);
    volatile uint32_t rx_nobuf_pending;

    uint32_t rx_budget_left;
    /* recovery bookkeeping (watch step only) */
    uint32_t tx_watch_dirty;
    uint32_t tx_watch_since_ms;
    bool     tx_stuck_armed;
    uint64_t rx_watch_packets;
    uint32_t rx_stall_since_ms;
    bool     rx_stall_armed;
    uint32_t last_reset_reason;
    int      last_reset_rc;

    struct rtl_stats st;
};

/*
 * Bring the chip from cold to running: identify, exit OOB, hw init,
 * MAC read + write-back, EPHY + PHY config, rings filled, hw config,
 * start, autoneg started. dev->dma, tx_buf, rx_buf, tx_len and the
 * rings (rtl_dev_set_rings; RTL_TX/RX_RING_SIZE in the driver, smaller
 * in tests) must be set first. Does not wait for the link. Returns
 * RTL_OK or RTL_E_*.
 */
int  rtl_dev_set_rings(struct rtl_dev *dev, struct rtl_desc *tx_desc, uint32_t tx_n,
                       struct rtl_desc *rx_desc, uint32_t rx_n);
int  rtl_dev_open(struct rtl_dev *dev);

/* Data path. Callers: net_poll (lwIP core lock, IRQs off). Each takes
 * the data-path token with a try-lock and returns RTL_E_BUSY / 0 while
 * recovery owns the rings. */
int      rtl_dev_send(struct rtl_dev *dev, const void *frame, size_t len);

/* Scatter-gather send of one frame (net_driver send_sg). The first
 * segment (headers) is copied into the slot's driver buffer, where the
 * checksum offload may write; the others are cleaned to the PoC and
 * DMAed in place until TX completion, when `token` is released.
 * Returns RTL_OK when everything was copied (single segment, or headers
 * spilling past segment 0), RTL_TX_HELD when segments are referenced,
 * RTL_E_BUSY / RTL_E_INVAL / RTL_E_DEAD otherwise (nothing kept). */
#define RTL_TX_HELD      1
#define RTL_TX_MAX_SEGS  8u
struct rtl_tx_seg {
    const void *data;
    uint16_t    len;
};
int      rtl_dev_send_sg(struct rtl_dev *dev, const struct rtl_tx_seg *segs, uint32_t nseg,
                         size_t total, void *token);
/* Release every held token without touching the chip: pending ones and
 * those of frames still in the ring, which is emptied. Only call it when
 * the NIC can no longer DMA (C8 endpoint quiesced, see
 * tegra_pcie_c8_endpoint_quiesced); refuses while the device is RUNNING.
 * Takes the data-path token; net_poll context. */
void     rtl_dev_tx_drop_held(struct rtl_dev *dev);

/* Diagnostic access (shell): holds the data-path token so the ERI / OCP
 * / EPHY / CSI windows and the PHY page are not shared with a reset or
 * open running in another task. Bounded wait (10 ms). */
bool     rtl_dev_diag_begin(struct rtl_dev *dev);
void     rtl_dev_diag_end(struct rtl_dev *dev);
int      rtl_dev_recv(struct rtl_dev *dev, void *out, size_t max);
uint32_t rtl_dev_tx_reap(struct rtl_dev *dev);   /* also refills the RX budget */

/* MSI-X vector 0 handler body (IRQ context, IRQs masked). Reads and
 * acks IntrStatus, masks further interrupts until rtl_dev_recv finds
 * the RX ring empty (NAPI), tracks link changes on LinkChg, and
 * requests a reset on SYSErr. No allocation, no print, no lock. */
void rtl_dev_irq(struct rtl_dev *dev);

/* Read PHYstatus and update the cached PHY link; each edge is taken
 * once (compare-and-swap, so the IRQ handler and the watch step never
 * both act on it). Down: carrier off and dev->link_event(false) at once,
 * ring reset queued for the watch step. Up: link-up patch queued; the
 * watch step (or the open) opens the carrier and calls
 * dev->link_event(true). Returns the PHY link. */
bool rtl_dev_link_check(struct rtl_dev *dev);
static inline bool rtl_dev_link_up(const struct rtl_dev *dev)
{
    return __atomic_load_n(&dev->link_up, __ATOMIC_ACQUIRE) != 0;
}
/* Carrier as reported to the stack (see rtl_dev.carrier); no register
 * access. */
static inline bool rtl_dev_carrier(const struct rtl_dev *dev)
{
    return __atomic_load_n(&dev->carrier, __ATOMIC_ACQUIRE) != 0;
}

/*
 * Periodic step (task context, every RTL_WATCH_PERIOD_MS): link poll,
 * link-down ring reset, link-up patch and carrier up, TX timeout / RX
 * stall detection, and the reset itself
 * when one is due. Busy-waits through io->udelay (bounded, ~20 ms worst
 * case for a reset). Returns the reset reason it acted on, or
 * RTL_RESET_NONE.
 */
enum rtl_reset_reason rtl_dev_watch(struct rtl_dev *dev, uint32_t now_ms);

/* Pure recovery decision used by rtl_dev_watch (exposed for tests). */
enum rtl_reset_reason rtl_dev_recovery_check(struct rtl_dev *dev, uint32_t now_ms);

/*
 * Re-open policy (pure, host-tested): what the watch step does with the
 * C8 state it sees. A new C8 generation gets an attempt at once; a
 * failed attempt is retried with backoff (200 ms doubling to 5 s, at
 * most RTL_REOPEN_MAX attempts per generation); a generation is logged
 * once on its first failure and once when the driver gives up.
 */
#define RTL_REOPEN_MAX 6u
struct rtl_reopen {
    bool     open;               /* the chip is open for opened_gen */
    uint32_t opened_gen;
    uint32_t tried_gen;          /* generation of the last attempt */
    uint32_t attempts;           /* failed attempts for tried_gen */
    uint32_t next_ms;            /* earliest retry */
    bool     forced;             /* `rtl reset` asked: log the outcome */
    uint32_t same_gen_reopens;   /* re-opens at opened_gen after it went down */
    uint32_t running_since_ms;   /* when the device was last seen running after
                                  * an open or a re-open at opened_gen */
    bool     running_seen;
};
/* Running this long since the last re-open forgives earlier same-generation
 * re-opens: transient deaths spread over a long uptime never exhaust
 * RTL_REOPEN_MAX. "Running" is what the glue passes as dev_running:
 * RUNNING or RESETTING (a reset in progress is not a death). */
#define RTL_REOPEN_DECAY_MS (10u * 60u * 1000u)
enum rtl_reopen_act {
    RTL_REOPEN_NONE = 0,         /* nothing to do this period */
    RTL_REOPEN_WATCH,            /* open and current: run rtl_dev_watch */
    RTL_REOPEN_MARK_DOWN,        /* C8 not usable: rtl_dev_mark_down */
    RTL_REOPEN_TRY,              /* probe + rtl_dev_open now */
};
/* dev_running: the device is RUNNING or RESETTING. Open at the current
 * generation but not running (down or dead) means TRY. */
enum rtl_reopen_act rtl_reopen_decide(struct rtl_reopen *r, bool c8_usable, uint32_t gen,
                                      bool dev_running, uint32_t now_ms);
/* Record an attempt's result. Returns true when it should be logged. */
bool rtl_reopen_done(struct rtl_reopen *r, uint32_t gen, bool ok, uint32_t now_ms);
/* `rtl reset` on a closed, down or dead chip: allow an immediate attempt
 * (its outcome is logged). */
void rtl_reopen_force(struct rtl_reopen *r, uint32_t now_ms);

/*
 * One re-open attempt for generation `gen`: take a C8 bracket, then the
 * data-path token; mark the device down, re-enable register access
 * (clear_lost), re-probe and rebind; release the token; open (which
 * records its result with rtl_reopen_done); release the bracket. A
 * failed bracket or probe counts as a failed attempt; a busy token does
 * not. The glue supplies the ops; QEMU tests supply fakes.
 */
struct rtl_reopen_ops {
    bool (*begin)(void);          /* tegra_pcie_c8_access_begin */
    void (*end)(void);
    void (*clear_lost)(void);
    bool (*probe)(void);          /* BAR2 + rtl_hw_bind + identify, token held */
    int  (*open)(uint32_t gen);   /* rtl_dev_open + rtl_reopen_done */
    void (*log_probe_failure)(uint32_t gen, uint32_t attempts);
};
int rtl_reopen_run(struct rtl_dev *dev, struct rtl_reopen *r, const struct rtl_reopen_ops *ops,
                   uint32_t gen, uint32_t now_ms);

/* C8 went away under the driver (powered off): no register access;
 * state DOWN, carrier reported down once. A later rtl_dev_open restarts. */
void rtl_dev_mark_down(struct rtl_dev *dev);

/* Wake-on-LAN letters as `ethtool` prints them ("g", "pumbg", "d"),
 * decoded from Config1/3/5 and ERI 0xDE like r8168 rtl8168_get_hw_wol. */
void rtl_wol_string(struct rtl_hw *hw, char *buf, size_t len);

/* The reset: quiesce, chip reset, rings re-armed (TX in flight dropped),
 * hw config, start. Caller must not hold the data-path token. */
int  rtl_dev_reset(struct rtl_dev *dev, enum rtl_reset_reason why);

const char *rtl_reset_reason_name(uint32_t why);
const char *rtl_state_name(uint32_t st);

/* ------------------------------------------------------------------ */
/* Evidence dumps (formats of docs/evidence/nic-25/tools/linux_regs.sh) */
/* ------------------------------------------------------------------ */
typedef void (*rtl_emit_fn)(void *ctx, const char *line);
/* 64 lines "%-36s 0x%08x 0x%08X" for BAR2 0x00..0xFC, linux_regs.sh names. */
void rtl_dump_mmio(struct rtl_hw *hw, rtl_emit_fn emit, void *ctx);
/* 32 lines "PHY_REG%02d %d 0x%04X". */
void rtl_dump_phy(struct rtl_hw *hw, rtl_emit_fn emit, void *ctx);
/* EEE evidence: "MMD<d>.<r> <d>.<r> 0xVVVV" for MMD 3.1, 3.20, 7.60,
 * 7.61, then "ERI 0x1E0 0xVVVVVVVV". */
void rtl_dump_mmd(struct rtl_hw *hw, rtl_emit_fn emit, void *ctx);
/* The single line "ERI 0x1E0 0xVVVVVVVV". */
void rtl_dump_eri_1e0(struct rtl_hw *hw, rtl_emit_fn emit, void *ctx);

/* EEE state as r8168's rtl_ethtool_get_eee reports it: supported from
 * MMD 3.20, advertised from PHY 0xA5D0 (MMD 7.60), link partner from
 * 0xA5D2 (MMD 7.61), enabled = ERI 0x1B0 bits 1:0, active = enabled and
 * supported & advertised & partner, Tx LPI = MAC OCP 0xE048 in byte
 * times (8 ns at 1000 Mb/s, 80 ns at 100 Mb/s). Mode bits: MDIO_EEE_*
 * (0x0002 100TX, 0x0004 1000T). */
struct rtl_eee {
    bool     enabled, active;
    uint16_t supported, advertised, lp_advertised;
    uint32_t tx_lpi_us;
};
void rtl_eee_read(struct rtl_hw *hw, struct rtl_eee *out);
/* `ethtool --show-eee <ifname>` layout of rtl_eee_read's result. */
void rtl_dump_eee(struct rtl_hw *hw, const char *ifname, rtl_emit_fn emit, void *ctx);
/* Name linux_regs.sh gives MMIO offset `off` (without the RTL_ prefix). */
const char *rtl_mmio_name(uint32_t off, char *buf, size_t len);

#endif /* ETH_RTL8169_HW_H */
