/**
 * Cadence MACB/GEM Ethernet Driver for Raspberry Pi 5 (#202)
 *
 * Drives the Gigabit Ethernet controller in the RP1 southbridge.
 * Despite the Broadcom SoC (BCM2712), the MAC is actually Cadence
 * MACB/GEM IP, not Broadcom GENET — Linux device tree identifies
 * it as `compatible = "raspberrypi,rp1-gem", "cdns,macb"`. GENET
 * is the Pi 4 / earlier Pi Ethernet; Pi 5 chose a different IP.
 *
 * Hardware:
 *   - Cadence MACB/GEM with Gigabit support (GEM mode)
 *   - BCM54213PE PHY on MDIO address 1
 *   - RP1 offset 0x100000 (MMIO)   = CPU phys 0x1F00100000
 *   - RP1 offset 0x018000 (clocks) = CPU phys 0x1F00018000
 *   - PHY reset via RP1 GPIO 32 (active low, 5 ms pulse)
 *   - IRQ: GIC 166 (MIP0 vec 6, SPI 134)
 *
 * Staged development per #202 plan:
 *   Stage 0 (landed): build scaffolding
 *   Stage 1 (this file): probe MID register, confirm IP revision
 *   Stage 2: RP1 clock enable + MDIO + PHY bring-up
 *   Stage 3: TX ring + polled send
 *   Stage 4: RX ring + polled receive
 *   Stage 5: lwIP + DHCP + ping
 *   Stage 6: regression tests + optional IRQ upgrade
 *
 * Polled-only by design today — Pi 5 NS-EL1 IRQ delivery is
 * unreliable (#134), so net_poll() drives tx_reap and recv.
 */

#include "platform.h"

#if defined(PLATFORM_RASPI5) && defined(ENABLE_NETWORKING)

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include "net.h"            /* net_stats_rx_no_buffers_inc */
#include "net_driver.h"
#include "debug.h"
#include "timer.h"          /* sleep_ms / sleep_us / timer_busy_wait_us */
#include "cache.h"          /* cache_clean_range for buffer DMA coherency */
#include "ncmem.h"          /* ncmem_alloc — rings live in NC memory */
#include "gic.h"            /* gic_register_handler / gic_enable_irq */
#include "spinlock.h"       /* tx_lock — IRQ-safe serialization */
#include "bcm_mailbox.h"    /* board MAC via VC firmware (#250) */
#include "dtb.h"            /* dtb_get_blob — raw DTB pointer (#255) */
#include "fdt.h"            /* fdt_get_property_by_path — DT lookup (#255) */
#include "macb.h"

/* -------------------------------------------------------------------------- */
/* Cadence MACB/GEM register map                                               */
/*                                                                             */
/* Offsets taken from Linux drivers/net/ethernet/cadence/macb.h (cached at    */
/* ~/slmos-ref/linux/linux-cadence-macb.h). Only the subset the driver actually   */
/* touches is defined here; the Linux header has the full set.                 */
/* -------------------------------------------------------------------------- */

#define MACB_NCR            0x0000  /* Network Control */
#define MACB_NCFGR          0x0004  /* Network Config */
#define MACB_NSR            0x0008  /* Network Status */
#define MACB_TSR            0x0014  /* Transmit Status */
#define MACB_RBQP           0x0018  /* RX Queue Base Pointer (low 32) */
#define MACB_TBQP           0x001C  /* TX Queue Base Pointer (low 32) */
#define MACB_RSR            0x0020  /* Receive Status */
#define MACB_ISR            0x0024  /* Interrupt Status */
#define MACB_IER            0x0028  /* Interrupt Enable */
#define MACB_IDR            0x002C  /* Interrupt Disable */
#define MACB_IMR            0x0030  /* Interrupt Mask */
#define MACB_MAN            0x0034  /* PHY Maintenance (MDIO) */
#define MACB_HRB            0x0090  /* Hash Address Bottom */
#define MACB_HRT            0x0094  /* Hash Address Top */
#define MACB_SA1B           0x0098  /* Specific Address 1 Bottom */
#define MACB_SA1T           0x009C  /* Specific Address 1 Top */
#define MACB_MID            0x00FC  /* Module ID — version probe */
#define MACB_TBQPH          0x04C8  /* TX Queue Base Pointer (upper 32) */
#define MACB_RBQPH          0x04D4  /* RX Queue Base Pointer (upper 32) */

/* GEM-mode registers at different offsets than MACB-base layout */
#define GEM_USRIO           0x000C
#define GEM_DMACFG          0x0010
#define GEM_JML             0x0048

/* MACB_MID layout:
 *   [31:16] identification number
 *   [15:12] revision
 *   [11:0]  fabrication identifier
 */
#define MACB_MID_IDNUM_SHIFT    16
#define MACB_MID_IDNUM_MASK     0xFFFF
#define MACB_MID_REV_SHIFT      12
#define MACB_MID_REV_MASK       0xF
#define MACB_MID_FAB_SHIFT      0
#define MACB_MID_FAB_MASK       0xFFF

/* MACB_NCR (Network Control Register) bit fields */
#define MACB_NCR_RE             (1u << 2)   /* Receive enable */
#define MACB_NCR_TE             (1u << 3)   /* Transmit enable */
#define MACB_NCR_MPE            (1u << 4)   /* Management port enable (MDIO) */
#define MACB_NCR_CLRSTAT        (1u << 5)   /* Clear statistics */
#define MACB_NCR_TSTART         (1u << 9)   /* Start transmission */

/* NCFGR layout differs between MACB-class (10/100) and GEM-class (1G).
 * Pi 5 is GEM (idnum 0x0007 Cadence GEM per MACB_MID probe):
 *   - bit 10:    GBE (Gigabit mode enable)
 *   - bits [20:18]: MDC clock divider
 * In MACB-class IPs these would be CLK at [12:10] and no GBE bit. */
#define GEM_NCFGR_GBE           (1u << 10)  /* Gigabit mode enable */
#define GEM_NCFGR_CLK_SHIFT     18          /* MDC divider, bits [20:18] */
#define GEM_NCFGR_CLK_MASK      0x7
/* MDC divider values: 0=÷8, 1=÷16, 2=÷32, 3=÷48, 4=÷64, 5=÷96, 6=÷128, 7=÷224 */
#define GEM_NCFGR_CLK_DIV96     0x5         /* Safe default for pclk around 100 MHz */

/* NCFGR bits the RX path needs — without DRFCS the 4-byte FCS hangs
 * off every received frame and confuses lwIP; without BIG the MAC
 * silently drops any frame > 1518 bytes. RBOF = 2 offsets the start
 * of data in each RX buffer so the IP header lands at a 4-byte
 * boundary (helps unaligned-access-sensitive code paths). NBC cleared
 * = accept broadcast. */
#define MACB_NCFGR_CAF          (1u << 4)   /* Copy all frames (promisc) */
#define MACB_NCFGR_NBC          (1u << 5)   /* No broadcast */
#define MACB_NCFGR_BIG          (1u << 8)   /* Receive 1536-byte frames */
#define MACB_NCFGR_PAE          (1u << 13)  /* Pause enable */
#define MACB_NCFGR_RBOF_SHIFT   14          /* RX buffer offset [15:14] */
#define MACB_NCFGR_RBOF_MASK    0x3
#define MACB_NCFGR_RBOF_2       0x2         /* 2-byte offset — IP align */
#define MACB_NCFGR_DRFCS        (1u << 17)  /* Discard RX FCS */

/* MACB_NSR (Network Status Register) bits */
#define MACB_NSR_IDLE           (1u << 2)   /* MDIO idle */
#define MACB_NSR_MDIO           (1u << 1)   /* MDIO input state (hardware only) */

/* MACB_MAN (PHY Maintenance Register — MDIO command) format */
#define MACB_MAN_SOF_C22        (1u << 30)  /* Start-of-frame for Clause 22 */
#define MACB_MAN_RW_READ        (2u << 28)
#define MACB_MAN_RW_WRITE       (1u << 28)
#define MACB_MAN_CODE           (2u << 16)  /* Turnaround code, must be 10b */
#define MACB_MAN_PHYA_SHIFT     23
#define MACB_MAN_REGA_SHIFT     18
#define MACB_MAN_DATA_MASK      0xFFFF

/* BCM54213PE PHY — sits at MDIO address 1 per Pi 5 DTS. Standard
 * MII register numbers: BMCR=0, BMSR=1, PHY_ID1=2, PHY_ID2=3. */
#define PHY_ADDR                1
#define MII_BMCR                0
#define MII_BMSR                1
#define MII_PHYID1              2
#define MII_PHYID2              3
#define MII_ADVERTISE           4
#define MII_LPA                 5
#define MII_CTRL1000            9       /* 1000BASE-T control */
#define MII_STAT1000            10      /* 1000BASE-T status */

/* BMCR (reg 0) bits */
#define BMCR_RESET              (1u << 15)
#define BMCR_LOOPBACK           (1u << 14)
#define BMCR_SPEED100           (1u << 13)
#define BMCR_ANENABLE           (1u << 12)
#define BMCR_PDOWN              (1u << 11)
#define BMCR_ISOLATE            (1u << 10)
#define BMCR_ANRESTART          (1u << 9)
#define BMCR_FULLDPLX           (1u << 8)
#define BMCR_SPEED1000          (1u << 6)

/* BMSR (reg 1) bits */
#define BMSR_LSTATUS            (1u << 2)   /* Link status (latched low) */
#define BMSR_ANEGCAPABLE        (1u << 3)
#define BMSR_ANEGCOMPLETE       (1u << 5)

/* MII_LPA (reg 5) — Link Partner Ability */
#define LPA_10HALF              (1u << 5)
#define LPA_10FULL              (1u << 6)
#define LPA_100HALF             (1u << 7)
#define LPA_100FULL             (1u << 8)

/* MII_STAT1000 (reg 10) — 1000BASE-T link partner status */
#define STAT1000_LPA_1000HALF   (1u << 10)
#define STAT1000_LPA_1000FULL   (1u << 11)

/* Broadcom OUI — top 22 bits of PHY_ID encode the OUI; Broadcom is 0x001F */
#define BCM_PHY_OUI_MSB         0x0040      /* PHYID1 for BCM phys */
#define BCM54213PE_PHYID_LOW    0x600D      /* PHYID2 for BCM54213PE */

/* MACB_NCFGR speed/duplex bits. GEM gigabit enable is GEM_NCFGR_GBE
 * (bit 10) defined above; there's no separate NCR bit — older revs of
 * this file had a confused `MACB_NCFGR_GIGE` alias that has been
 * removed to prevent accidental double-setting. */
#define MACB_NCFGR_SPD          (1u << 0)   /* 100 Mbps */
#define MACB_NCFGR_FD           (1u << 1)   /* Full duplex */

/* MACB_NSR / TSR — TSR bits used by the TX poll path */
#define MACB_TSR_UBR            (1u << 0)   /* Used bit read */
#define MACB_TSR_COL            (1u << 1)   /* Collision */
#define MACB_TSR_RLE            (1u << 2)   /* Retry limit exceeded */
#define MACB_TSR_TGO            (1u << 3)   /* TX go — set while transmitting */
#define MACB_TSR_COMP           (1u << 5)   /* TX complete (write-1-to-clear) */

/* MACB ISR / IER / IDR / IMR — interrupt status and masks. ISR bits
 * are write-1-to-clear. We only enable the handful we actually care
 * about; the stats-counter interrupts are left off to avoid noise. */
#define MACB_INT_RCOMP          (1u << 1)   /* Receive complete */
#define MACB_INT_RXUBR          (1u << 2)   /* RX used-bit read (no buffers) */
#define MACB_INT_TXUBR          (1u << 3)   /* TX used-bit read */
#define MACB_INT_TXERR          (1u << 6)   /* TX frame corrupt */
#define MACB_INT_TCOMP          (1u << 7)   /* Transmit complete */
#define MACB_INT_HRESP          (1u << 11)  /* AHB error */

/* MACB DMA descriptor */
struct macb_dma_desc {
    uint32_t addr;
    uint32_t ctrl;
};

/* TX descriptor ctrl-word bit fields */
#define MACB_TX_FRMLEN_MASK     0x3FFF      /* [13:0] — GEM uses 14 bits */
#define MACB_TX_LAST            (1u << 15)
#define MACB_TX_ERROR           (1u << 29)
#define MACB_TX_WRAP            (1u << 30)
#define MACB_TX_USED            (1u << 31)  /* Set by MAC when TX done */

/* RX descriptor addr-word bit fields (different from TX — on RX the
 * USED/WRAP bits live in the ADDR field, buffer address is bits [31:2]
 * which implies a 4-byte alignment requirement for RX buffers). */
#define MACB_RX_USED            (1u << 0)   /* Set by MAC when frame written */
#define MACB_RX_WRAP            (1u << 1)
#define MACB_RX_ADDR_MASK       0xFFFFFFFC  /* Buffer address (4-byte aligned) */

/* RX descriptor ctrl-word bit fields */
#define MACB_RX_FRMLEN_MASK     0x1FFF      /* [12:0] — jumbo support wider */
#define MACB_RX_SOF             (1u << 14)
#define MACB_RX_EOF             (1u << 15)

/* DMACFG (GEM DMA configuration) field definitions we use */
#define GEM_DMACFG_FBL_SHIFT    0           /* Fixed burst length [4:0] */
#define GEM_DMACFG_FBL_MASK     0x1F
#define GEM_DMACFG_FBL_16       16          /* Matches raspberrypi_rp1_config */
#define GEM_DMACFG_ENDIA_PKT    (1u << 7)
#define GEM_DMACFG_RXBMS_SHIFT  8           /* RX packet buffer size select [9:8] */
#define GEM_DMACFG_RXBMS_MASK   0x3
#define GEM_DMACFG_TXPBMS       (1u << 10)  /* TX packet buffer size = full */
#define GEM_DMACFG_RXBS_SHIFT   16          /* DMA receive buffer size units of 64B */
#define GEM_DMACFG_RXBS_MASK    0xFF
#define GEM_DMACFG_DDRP         (1u << 24)  /* Discard-when-no-AHB */

/* Ring sizes (powers of 2 for cheap masking) */
#define MACB_TX_RING_SIZE       16
#define MACB_TX_BUF_SIZE        2048        /* Headroom above Ethernet MTU */
#define MACB_RX_RING_SIZE       16
#define MACB_RX_BUF_SIZE        1536        /* Exactly one Ethernet frame */
#define MACB_RX_BUF_UNITS_64    (MACB_RX_BUF_SIZE / 64)  /* 1536/64 = 24 */

/* -------------------------------------------------------------------------- */
/* RP1 GPIO bank 1 — used only for driving PHY reset (GPIO 32)                 */
/*                                                                             */
/* GPIO 32 lives in RP1 IO_BANK1. We don't have a GPIO framework in           */
/* SLM-OS yet, so the driver pokes the RIO/PADS registers directly.           */
/* Kept file-scope and MACB-prefixed to avoid preprocessor leakage and        */
/* to stop anyone confusing these with UART's private FUNCSEL_SYS_RIO.         */
/* -------------------------------------------------------------------------- */
#define MACB_RP1_IO_BANK1_BASE   0x1F000D4000UL
#define MACB_RP1_RIO_BANK1_BASE  0x1F000E4000UL
#define MACB_RP1_PADS_BANK1_BASE 0x1F000F4000UL
#define MACB_BANK1_PIN(gpio)     ((gpio) - 28)   /* GPIO 28-33 → 0-5 */
#define MACB_RIO_FUNCSEL_SYS_RIO 5               /* Function select: SYS_RIO */
#define MACB_RIO_SET_OFFSET      0x2000          /* Atomic set alias */
#define MACB_RIO_CLR_OFFSET      0x3000          /* Atomic clear alias */
#define MACB_PADS_INPUT_EN       (1u << 6)
#define MACB_PADS_OUTPUT_DIS     (1u << 7)

/* -------------------------------------------------------------------------- */
/* MMIO helpers                                                                */
/* -------------------------------------------------------------------------- */

static inline uint32_t macb_readl(uint32_t reg)
{
    return *(volatile uint32_t *)(RP1_ETH_IP_BASE + reg);
}

static inline void macb_writel(uint32_t reg, uint32_t val)
{
    *(volatile uint32_t *)(RP1_ETH_IP_BASE + reg) = val;
}

static inline uint32_t rp1_clk_readl(uint32_t reg)
{
    return *(volatile uint32_t *)(RP1_CLOCKS_BASE + reg);
}

static inline void rp1_clk_writel(uint32_t reg, uint32_t val)
{
    *(volatile uint32_t *)(RP1_CLOCKS_BASE + reg) = val;
}

/* -------------------------------------------------------------------------- */
/* MDIO (PHY management) — Clause 22 via MACB_MAN                              */
/* -------------------------------------------------------------------------- */

/* Wait up to ~10 ms for MDIO to become idle. Returns 0 on success, -1 on
 * timeout — caller treats timeout as a probe failure and logs it. Uses
 * sleep_us + timer counter so the wait respects cooperative scheduling. */
static int macb_mdio_wait_idle(void)
{
    for (int i = 0; i < 1000; i++) {
        if (macb_readl(MACB_NSR) & MACB_NSR_IDLE) {
            return 0;
        }
        sleep_us(10);
    }
    return -1;
}

/* Read one 16-bit PHY register via MDIO. Returns value on success, or
 * 0xFFFF on timeout (every PHY MMD defaults to 0xFFFF for unimplemented
 * registers, so the caller can still distinguish via context). */
static uint16_t macb_mdio_read(uint8_t phy, uint8_t reg)
{
    if (macb_mdio_wait_idle() < 0) {
        return 0xFFFF;
    }

    macb_writel(MACB_MAN,
                MACB_MAN_SOF_C22 |
                MACB_MAN_RW_READ |
                ((uint32_t)phy << MACB_MAN_PHYA_SHIFT) |
                ((uint32_t)reg << MACB_MAN_REGA_SHIFT) |
                MACB_MAN_CODE);

    if (macb_mdio_wait_idle() < 0) {
        return 0xFFFF;
    }

    return (uint16_t)(macb_readl(MACB_MAN) & MACB_MAN_DATA_MASK);
}

static int macb_mdio_write(uint8_t phy, uint8_t reg, uint16_t val)
{
    if (macb_mdio_wait_idle() < 0) {
        return -1;
    }

    macb_writel(MACB_MAN,
                MACB_MAN_SOF_C22 |
                MACB_MAN_RW_WRITE |
                ((uint32_t)phy << MACB_MAN_PHYA_SHIFT) |
                ((uint32_t)reg << MACB_MAN_REGA_SHIFT) |
                MACB_MAN_CODE |
                ((uint32_t)val & MACB_MAN_DATA_MASK));

    if (macb_mdio_wait_idle() < 0) {
        return -1;
    }

    return 0;
}

/* -------------------------------------------------------------------------- */
/* Driver state                                                                */
/* -------------------------------------------------------------------------- */

static struct {
    bool     initialized;
    uint8_t  mac[6];
    bool     link_up;
    uint32_t macb_mid;          /* MID register contents (diagnostics) */
    uint16_t phy_id1;           /* MII_PHYID1 — Broadcom OUI high */
    uint16_t phy_id2;           /* MII_PHYID2 — OUI low + model + rev */
    uint32_t link_speed_mbps;   /* 10 / 100 / 1000 after auto-neg */
    bool     link_full_duplex;
    unsigned tx_head;           /* Next slot we'll fill — mutated under tx_lock */
    unsigned tx_tail;           /* Next slot to reap — mutated under tx_lock */
    unsigned rx_head;           /* Next slot to inspect for incoming frames */
    bool     irq_registered;    /* GIC handler installed; false = polled-only */
    /* Diagnostic counters written by macb_irq_handler, read by
     * accessors from task context. `volatile` prevents compiler
     * reordering for torn-read resistance; actual cross-CPU
     * atomicity relies on ARM64 32-bit aligned loads being atomic,
     * which is true in practice. If these ever become part of a
     * correctness contract (rather than diagnostics), switch to
     * __atomic_load_n / __atomic_store_n. */
    volatile uint32_t irq_count;
    volatile uint32_t isr_last;
} macb_state;

/* Serializes tx_head / tx_tail / tx_ring mutation across the
 * send path and (if MSIX_CFG ever starts firing — see #247) the
 * IRQ handler. IRQ-safe because macb_irq_handler is the other
 * acquirer once the IRQ path goes live; spin_lock_irqsave is the
 * only primitive that pairs with both task-context and hard-IRQ
 * context safely. Polled today, but the lock is real so the
 * _locked suffix on macb_tx_reap_locked stops being aspirational. */
static spinlock_t tx_lock = SPINLOCK_INIT;

/* Warn-once latch for RX partial-frame drops. Keeps the log quiet
 * when a degraded MAC streams partial frames. Reset on any
 * fully-formed frame to arm the next warning. */
static bool rx_partial_warned = false;

/* TX + RX descriptor rings live in **non-cacheable** memory (allocated
 * from the ncmem pool at init). Each descriptor is 8 bytes; a 64-byte
 * cacheline holds 8 descriptors, so storing them in cacheable memory
 * would create a false-sharing race — a CPU write to descriptor N
 * dirties the line, and a later cache_clean_range would write back
 * the CPU's stale view of descriptors N±1..N±7, overwriting any fresh
 * MAC DMA writes to those slots. NC memory bypasses L1/L2 entirely,
 * so CPU reads/writes go straight to DRAM and agree with MAC DMA
 * without explicit maintenance. `rings_nc` records whether the NC
 * allocation succeeded so we can fall back to the static cacheable
 * arrays if ncmem is exhausted (unlikely — the rings are 256 B total). */
static struct macb_dma_desc *tx_ring;
static struct macb_dma_desc *rx_ring;
static bool rings_nc;

/* Cacheable fallback rings (used only if ncmem_alloc fails). 64-byte
 * alignment so at least each ring spans whole cachelines even in the
 * degraded path; the false-sharing risk the NC path eliminates is
 * still present here, so macb_init WARNs on fallback. */
static struct macb_dma_desc
    tx_ring_fallback[MACB_TX_RING_SIZE] __attribute__((aligned(64)));
static struct macb_dma_desc
    rx_ring_fallback[MACB_RX_RING_SIZE] __attribute__((aligned(64)));

/* TX buffer pool: 16-byte aligned, 2 KB per slot. Each buffer is far
 * larger than a cacheline, so neighboring buffers don't share lines —
 * ordinary cacheable storage with explicit cache_clean before DMA is
 * correct. */
static uint8_t
    tx_buffers[MACB_TX_RING_SIZE][MACB_TX_BUF_SIZE] __attribute__((aligned(16)));

/* RX buffer pool: 64-byte aligned to match the RXBS granularity
 * (buffer size expressed in 64 B units). Same per-buffer cacheline
 * isolation as TX. */
static uint8_t
    rx_buffers[MACB_RX_RING_SIZE][MACB_RX_BUF_SIZE] __attribute__((aligned(64)));

/* MACB's TBQP / RBQP are 32-bit; TBQPH / RBQPH carry the upper 32
 * bits for >4 GB setups. This driver writes zero to the H halves and
 * assumes every ring / buffer address fits in 32 bits. Validated at
 * init — the NC pool (Pi 5: 0xFFE00000) and all of BSS sit below 4 GB
 * in every build we ship. */
static inline bool macb_dma_addr_fits_32(const void *p)
{
    return (uintptr_t)p < 0x100000000ULL;
}

/* -------------------------------------------------------------------------- */
/* Stage 2 helpers — clock enable, MACB bring-up, PHY bring-up                 */
/* -------------------------------------------------------------------------- */

/* Enable the two RP1 clocks the MACB needs. They may already be on
 * (Pi firmware often leaves them running), but the enable bit is
 * idempotent so writing unconditionally is safe. No parent/divider
 * change is attempted — whatever firmware set is honoured. */
static void macb_enable_clocks(void)
{
    uint32_t ctrl;

    ctrl = rp1_clk_readl(RP1_CLK_ETH_CTRL);
    rp1_clk_writel(RP1_CLK_ETH_CTRL, ctrl | RP1_CLK_CTRL_ENABLE);

    ctrl = rp1_clk_readl(RP1_CLK_ETH_TSU_CTRL);
    rp1_clk_writel(RP1_CLK_ETH_TSU_CTRL, ctrl | RP1_CLK_CTRL_ENABLE);

    /* Let clocks stabilize before touching MACB registers. */
    sleep_us(100);
}

/* Bring up just enough of the MACB to talk to the PHY over MDIO.
 * Sets a conservative MDC divider and enables the management port.
 * Data-path enables (RE/TE) stay off until the rings are built in
 * Stages 3/4. */
static void macb_mdio_bringup(void)
{
    uint32_t ncfgr = macb_readl(MACB_NCFGR);
    ncfgr &= ~(GEM_NCFGR_CLK_MASK << GEM_NCFGR_CLK_SHIFT);
    ncfgr |= (GEM_NCFGR_CLK_DIV96 << GEM_NCFGR_CLK_SHIFT);
    macb_writel(MACB_NCFGR, ncfgr);

    uint32_t ncr = macb_readl(MACB_NCR);
    ncr |= MACB_NCR_MPE;
    macb_writel(MACB_NCR, ncr);
}

/* Drive RP1 GPIO 32 high to release BCM54213PE's reset line.
 *
 * Per Pi 5 DTS the PHY reset-gpio is GPIO 32, active low, 5 ms.
 * GPIO 32 lives in RP1 IO_BANK1 (see MACB_RP1_* constants above).
 *
 * MVP: blindly configure the pin as SYS_RIO output-driving-high.
 * A real GPIO framework would be a separate refactor. If this
 * stage fails on later boards, look here first. */
static void macb_release_phy_reset(void)
{
    const uint32_t phy_reset_gpio = 32;
    const uint32_t bank_pin = MACB_BANK1_PIN(phy_reset_gpio);

    volatile uint32_t *ctrl =
        (volatile uint32_t *)(MACB_RP1_IO_BANK1_BASE + bank_pin * 8 + 4);
    volatile uint32_t *pads =
        (volatile uint32_t *)(MACB_RP1_PADS_BANK1_BASE + 4 + bank_pin * 4);
    volatile uint32_t *rio_oe_set =
        (volatile uint32_t *)(MACB_RP1_RIO_BANK1_BASE + 0x04 + MACB_RIO_SET_OFFSET);
    volatile uint32_t *rio_out_set =
        (volatile uint32_t *)(MACB_RP1_RIO_BANK1_BASE + 0x00 + MACB_RIO_SET_OFFSET);
    volatile uint32_t *rio_out_clr =
        (volatile uint32_t *)(MACB_RP1_RIO_BANK1_BASE + 0x00 + MACB_RIO_CLR_OFFSET);

    /* Pad: enable output (clear OUTPUT_DIS), disable input */
    uint32_t p = *pads;
    p &= ~MACB_PADS_OUTPUT_DIS;
    p &= ~MACB_PADS_INPUT_EN;
    *pads = p;

    /* Function select: SYS_RIO so we drive the pin directly */
    *ctrl = MACB_RIO_FUNCSEL_SYS_RIO;

    /* Drive pin low (assert reset), pulse, then high (release).
     *
     * Use counter-based busy waits here rather than sleep_ms(). The
     * network bring-up path can run before the platform's task-sleep
     * wakeups are trustworthy; blocking on scheduler-driven sleeps here
     * strands `net init` before the first PHY log line. */
    *rio_out_clr = (1u << bank_pin);
    *rio_oe_set  = (1u << bank_pin);
    timer_busy_wait_us(10 * 1000);
    *rio_out_set = (1u << bank_pin);
    timer_busy_wait_us(20 * 1000);   /* Spec: BCM54213PE needs up to 10 ms post-reset */

    INFO("  Released PHY reset via GPIO %u", phy_reset_gpio);
}

/* Scan MDIO addresses 0-31, log any responders. Used when the
 * expected PHY address doesn't answer. */
static void macb_mdio_scan(void)
{
    int found = 0;
    for (int addr = 0; addr < 32; addr++) {
        uint16_t id1 = macb_mdio_read(addr, MII_PHYID1);
        if (id1 != 0 && id1 != 0xFFFF) {
            uint16_t id2 = macb_mdio_read(addr, MII_PHYID2);
            INFO("  MDIO scan: PHY found at addr %d (ID1=0x%04x ID2=0x%04x)",
                 addr, id1, id2);
            found++;
        }
    }
    if (found == 0) {
        INFO("  MDIO scan: no PHY responded on any address 0-31");
    }
}

/* Probe + configure the PHY. Returns 0 once link is up (speed/duplex
 * known), -1 on any failure along the way. */
static int macb_phy_bringup(void)
{
    macb_release_phy_reset();

    macb_state.phy_id1 = macb_mdio_read(PHY_ADDR, MII_PHYID1);
    macb_state.phy_id2 = macb_mdio_read(PHY_ADDR, MII_PHYID2);

    INFO("  PHY @addr %u: ID1=0x%04x ID2=0x%04x",
         (unsigned)PHY_ADDR, macb_state.phy_id1, macb_state.phy_id2);

    if (macb_state.phy_id1 == 0xFFFF && macb_state.phy_id2 == 0xFFFF) {
        ERROR("PHY not responding on MDIO addr %u — running MDIO scan:",
              PHY_ADDR);
        macb_mdio_scan();
        return -1;
    }

    /* Kick auto-negotiation. BCM54213 advertises 1000BASE-T by default
     * from its bootstrap pins, so all we need is: power up, enable
     * auto-neg, request a fresh negotiation. */
    macb_mdio_write(PHY_ADDR, MII_BMCR, BMCR_ANENABLE | BMCR_ANRESTART);

    /* Poll BMSR for link up. Cable connected to a lab switch typically
     * negotiates in <1 s; give it 5 s before giving up.
     *
     * BMSR.LSTATUS (bit 2) is latched-low per IEEE 802.3-22.2.4.2 —
     * the first read after a transient link drop returns the sticky
     * "down" state and clears the latch; only the *second* read
     * reflects the current link state. Without the double-read a
     * momentary disconnect would strand us in the polling loop
     * after the cable comes back. Linux phylib does the same.
     *
     * Use timer_busy_wait_us rather than sleep_ms so `net init` does
     * not depend on scheduler wakeups during early Pi 5 bring-up. */
    INFO("  Waiting for PHY auto-negotiate / link up...");
    for (int i = 0; i < 50; i++) {
        (void)macb_mdio_read(PHY_ADDR, MII_BMSR);           /* Clear latch */
        uint16_t bmsr = macb_mdio_read(PHY_ADDR, MII_BMSR); /* Current state */
        if ((bmsr & BMSR_LSTATUS) && (bmsr & BMSR_ANEGCOMPLETE)) {
            INFO("  PHY link up (BMSR=0x%04x after %d×100 ms)", bmsr, i);
            macb_state.link_up = true;

            /* Decode negotiated speed + duplex from the standard MII
             * registers. Priority order (fastest full-duplex first):
             *   STAT1000 bit 11 (LPA_1000FULL)
             *   STAT1000 bit 10 (LPA_1000HALF)
             *   LPA bit 8 (100FULL) / bit 7 (100HALF)
             *   LPA bit 6 (10FULL)  / bit 5 (10HALF)
             * This covers 10/100/1000 Mbps on any IEEE-compliant PHY
             * without reaching for vendor AUX registers. */
            uint16_t stat1000 = macb_mdio_read(PHY_ADDR, MII_STAT1000);
            uint16_t lpa      = macb_mdio_read(PHY_ADDR, MII_LPA);

            if (stat1000 & STAT1000_LPA_1000FULL) {
                macb_state.link_speed_mbps  = 1000;
                macb_state.link_full_duplex = true;
            } else if (stat1000 & STAT1000_LPA_1000HALF) {
                macb_state.link_speed_mbps  = 1000;
                macb_state.link_full_duplex = false;
            } else if (lpa & LPA_100FULL) {
                macb_state.link_speed_mbps  = 100;
                macb_state.link_full_duplex = true;
            } else if (lpa & LPA_100HALF) {
                macb_state.link_speed_mbps  = 100;
                macb_state.link_full_duplex = false;
            } else if (lpa & LPA_10FULL) {
                macb_state.link_speed_mbps  = 10;
                macb_state.link_full_duplex = true;
            } else if (lpa & LPA_10HALF) {
                macb_state.link_speed_mbps  = 10;
                macb_state.link_full_duplex = false;
            } else {
                WARN("ANEG complete but LPA=0x%04x STAT1000=0x%04x advertises "
                     "no standard speed — defaulting to 100 half and risking "
                     "MAC misbehavior", lpa, stat1000);
                macb_state.link_speed_mbps  = 100;
                macb_state.link_full_duplex = false;
            }
            INFO("  Negotiated: %u Mbps %s-duplex (LPA=0x%04x STAT1000=0x%04x)",
                 macb_state.link_speed_mbps,
                 macb_state.link_full_duplex ? "full" : "half",
                 lpa, stat1000);
            return 0;
        }
        timer_busy_wait_us(100 * 1000);
    }

    ERROR("PHY auto-negotiate timed out — no link");
    /* Named for net_init (#1347): a NIC with no carrier at init (no
     * cable, switch port down) is told apart from a driver failure. */
    return NET_E_LINK_DOWN;
}

/* -------------------------------------------------------------------------- */
/* Stage 3 — TX descriptor ring + polled send                                  */
/* -------------------------------------------------------------------------- */

/* Initialize the TX ring. Every descriptor starts owned by the MAC
 * (USED=1) so it won't spontaneously try to transmit stale state.
 * Last entry carries the WRAP bit so the hardware re-loads from
 * descriptor 0 after it. */
static void macb_tx_ring_init(void)
{
    for (unsigned i = 0; i < MACB_TX_RING_SIZE; i++) {
        tx_ring[i].addr = 0;
        tx_ring[i].ctrl = MACB_TX_USED |
                          ((i == MACB_TX_RING_SIZE - 1) ? MACB_TX_WRAP : 0);
    }
    macb_state.tx_head = 0;
    macb_state.tx_tail = 0;

    /* NC rings: plain dsb orders the writes with the MMIO TBQP store
     * below. Fallback cacheable rings: clean to DRAM first. */
    if (rings_nc) {
        __asm__ volatile("dsb sy" ::: "memory");
    } else {
        cache_clean_range(tx_ring,
                          sizeof(struct macb_dma_desc) * MACB_TX_RING_SIZE);
    }

    /* Point the hardware at the ring. TBQPH is zeroed explicitly so
     * any stale upper-32-bit state left over from firmware
     * cannot push the DMA base above 4 GB. */
    macb_writel(MACB_TBQP, (uint32_t)(uintptr_t)tx_ring);
    macb_writel(MACB_TBQPH, 0);

    /* Clear any stale TSR bits */
    macb_writel(MACB_TSR, 0xFFFFFFFF);
}

/* Configure speed/duplex in MACB NCFGR + enable receive-path bits
 * the MAC needs to actually accept real-world frames. Must run after
 * macb_mdio_bringup (MDC divider) and before macb_enable_rx. */
static void macb_apply_link_config(void)
{
    uint32_t ncfgr = macb_readl(MACB_NCFGR);

    /* Clear bits we manage: speed, duplex, gigabit, BIG/DRFCS to
     * start from a known state. NBC stays cleared = accept broadcast. */
    ncfgr &= ~(MACB_NCFGR_SPD | MACB_NCFGR_FD | GEM_NCFGR_GBE |
               MACB_NCFGR_BIG | MACB_NCFGR_DRFCS | MACB_NCFGR_NBC |
               MACB_NCFGR_CAF);

    /* Speed / duplex from auto-neg */
    if (macb_state.link_speed_mbps == 100) {
        ncfgr |= MACB_NCFGR_SPD;
    } else if (macb_state.link_speed_mbps == 1000) {
        ncfgr |= GEM_NCFGR_GBE;
    }
    if (macb_state.link_full_duplex) {
        ncfgr |= MACB_NCFGR_FD;
    }

    /* RX behaviour */
    ncfgr |= MACB_NCFGR_BIG;     /* Accept 1500+ byte frames */
    ncfgr |= MACB_NCFGR_DRFCS;   /* Strip FCS before DMA */

    macb_writel(MACB_NCFGR, ncfgr);
}

/* Pi 5 MACB-node path in the bootloader-supplied DTB. The Pi 5
 * firmware patches `local-mac-address` here before handing the
 * kernel off, so reading this property yields the factory MAC
 * regardless of EEPROM revision — primary fallback when the VC
 * mailbox path is unavailable.
 *
 * Path is taken from the Pi 5 DTS (raspberrypi/linux
 * `arch/arm64/boot/dts/broadcom/rp1.dtsi` — `rp1_eth: ethernet@100000`
 * inside `rp1: rp1 { ... }` inside `pcie@1000120000` inside `axi`).
 * If a future firmware rev renames these nodes, this string needs
 * updating; a compat-string-based walker would be a more robust
 * upgrade (tracked informally — not in scope for #255). */
#define MACB_DT_PATH "/axi/pcie@1000120000/rp1/ethernet@100000"

/* Try to read the factory MAC from the bootloader-supplied DTB.
 * Returns 0 on success with `mac` populated; negative on any
 * failure (no DTB, bad FDT, missing node, wrong property size).
 * Separate from the mailbox helper because the DTB path answers a
 * different question (pre-May-2025 EEPROM case, #255). */
static int macb_mac_from_dtb(uint8_t mac[6])
{
    const void *blob = dtb_get_blob();
    if (!blob) {
        return -1;
    }

    struct fdt_handle h;
    if (fdt_init(&h, blob) != FDT_LIB_OK) {
        return -1;
    }

    const void *data;
    uint32_t len;
    int rc = fdt_get_property_by_path(&h, MACB_DT_PATH,
                                      "local-mac-address", &data, &len);
    if (rc != FDT_LIB_OK) {
        return -1;
    }
    if (len != 6) {
        return -1;
    }

    const uint8_t *src = data;
    bool all_zero = true, all_ff = true;
    for (int i = 0; i < 6; i++) {
        mac[i] = src[i];
        if (src[i] != 0x00) all_zero = false;
        if (src[i] != 0xFF) all_ff   = false;
    }
    /* A zero placeholder is what the DTS ships with — the bootloader
     * overwrites it pre-handoff. If we still see zeros here the
     * bootloader didn't patch, which is a diagnosable firmware bug
     * rather than a usable address. */
    if (all_zero || all_ff) {
        return -1;
    }
    return 0;
}

/* Program the MAC address into the specific-address 1 registers
 * (SA1B/SA1T). Without a valid source address, switches and end-hosts
 * drop our frames at the MAC layer.
 *
 * Source priority (#250, #255):
 *   1. VideoCore mailbox tag 0x00010003 (board OTP) — only Pi 5
 *      EEPROM >= 2025-05-08.
 *   2. DTB `/axi/pcie@1000120000/rp1/ethernet@100000/local-mac-address`
 *      — every Pi 5 EEPROM; bootloader patches the address pre-handoff.
 *   3. Fixed `02:00:00:5A:00:01` with WARN — absolute fallback, safe
 *      for a single-board lab, collision-prone on a shared subnet. */
static void macb_program_mac_address(void)
{
    int rc = bcm_mailbox_get_board_mac(macb_state.mac);
    if (rc == 0) {
        INFO("  MAC from VC mailbox: %02x:%02x:%02x:%02x:%02x:%02x (board OTP)",
             macb_state.mac[0], macb_state.mac[1], macb_state.mac[2],
             macb_state.mac[3], macb_state.mac[4], macb_state.mac[5]);
    } else if (macb_mac_from_dtb(macb_state.mac) == 0) {
        const char *reason = (rc == MBOX_E_TAG_UNSUPPORTED)
            ? "EEPROM predates 2025-05-08 mailbox-tag support"
            : "VC mailbox unavailable";
        INFO("  MAC from DTB: %02x:%02x:%02x:%02x:%02x:%02x "
             "(bootloader-patched local-mac-address; %s)",
             macb_state.mac[0], macb_state.mac[1], macb_state.mac[2],
             macb_state.mac[3], macb_state.mac[4], macb_state.mac[5],
             reason);
    } else {
        if (rc == MBOX_E_TAG_UNSUPPORTED) {
            WARN("VC mailbox doesn't implement GET_BOARD_MAC on this Pi 5 "
                 "EEPROM revision (tag added 2025-05-08, rpi-eeprom #698), "
                 "and DTB lookup at %s also failed.", MACB_DT_PATH);
        } else {
            WARN("VC mailbox GET_BOARD_MAC failed (rc=%d) and DTB lookup "
                 "at %s also failed.", rc, MACB_DT_PATH);
        }
        WARN("Falling back to fixed 02:00:00:5A:00:01 — single-board safe, "
             "collision-prone on a shared subnet (see #250/#255).");
        macb_state.mac[0] = 0x02;
        macb_state.mac[1] = 0x00;
        macb_state.mac[2] = 0x00;
        macb_state.mac[3] = 0x5A;   /* "Z" for SLM-OS */
        macb_state.mac[4] = 0x00;
        macb_state.mac[5] = 0x01;
    }

    /* SA1B is bytes [3..0] of the MAC, SA1T is bytes [5..4]. */
    uint32_t bottom = (uint32_t)macb_state.mac[0]
                    | ((uint32_t)macb_state.mac[1] << 8)
                    | ((uint32_t)macb_state.mac[2] << 16)
                    | ((uint32_t)macb_state.mac[3] << 24);
    uint32_t top    = (uint32_t)macb_state.mac[4]
                    | ((uint32_t)macb_state.mac[5] << 8);
    macb_writel(MACB_SA1B, bottom);
    macb_writel(MACB_SA1T, top);
}

/* Enable TX. Called after the TX ring is populated and after
 * macb_rx_ring_init has set RBQP. RX is enabled by macb_enable_rx. */
static void macb_enable_tx(void)
{
    uint32_t ncr = macb_readl(MACB_NCR);
    ncr |= MACB_NCR_TE;
    macb_writel(MACB_NCR, ncr);
}

/* Initialize the RX ring. Every descriptor gets a buffer address in
 * its addr field, USED bit CLEAR (so the MAC owns it), WRAP on last.
 * ctrl starts at 0 — the MAC will populate it when a frame arrives. */
static void macb_rx_ring_init(void)
{
    for (unsigned i = 0; i < MACB_RX_RING_SIZE; i++) {
        uint32_t buf_addr = (uint32_t)(uintptr_t)rx_buffers[i];
        /* Buffer must be 4-byte aligned (bits 0-1 are USED/WRAP). */
        rx_ring[i].addr = (buf_addr & MACB_RX_ADDR_MASK) |
                          ((i == MACB_RX_RING_SIZE - 1) ? MACB_RX_WRAP : 0);
        rx_ring[i].ctrl = 0;
    }
    macb_state.rx_head = 0;

    if (rings_nc) {
        __asm__ volatile("dsb sy" ::: "memory");
    } else {
        cache_clean_range(rx_ring,
                          sizeof(struct macb_dma_desc) * MACB_RX_RING_SIZE);
    }

    /* Program DMA configuration via RMW to preserve any firmware-set
     * bits we don't explicitly manage (endianness, AXI pipeline hints,
     * etc.). Fields we touch:
     *   FBL   = 16         (burst length, matches Linux rp1-gem config)
     *   RXBMS = 3          (maximum RX pbuf memory — 2 bits, -1 pattern)
     *   TXPBMS= 1          (full TX pbuf memory)
     *   RXBS  = 24         (1536-byte RX buffers, matches our buffer size)
     *   DDRP  = 1          (discard frames when no AHB bandwidth — safer
     *                       than hanging the MAC on backpressure)
     *   ENDIA_PKT = 0      (little-endian packet data, ARM native) */
    uint32_t dmacfg = macb_readl(GEM_DMACFG);
    dmacfg &= ~(GEM_DMACFG_FBL_MASK  << GEM_DMACFG_FBL_SHIFT);
    dmacfg &= ~(GEM_DMACFG_RXBS_MASK << GEM_DMACFG_RXBS_SHIFT);
    dmacfg &= ~(GEM_DMACFG_RXBMS_MASK << GEM_DMACFG_RXBMS_SHIFT);
    dmacfg &= ~GEM_DMACFG_ENDIA_PKT;
    dmacfg |= (GEM_DMACFG_FBL_16 << GEM_DMACFG_FBL_SHIFT);
    dmacfg |= ((uint32_t)MACB_RX_BUF_UNITS_64 << GEM_DMACFG_RXBS_SHIFT);
    dmacfg |= (0x3u << GEM_DMACFG_RXBMS_SHIFT);
    dmacfg |= GEM_DMACFG_TXPBMS;
    dmacfg |= GEM_DMACFG_DDRP;
    macb_writel(GEM_DMACFG, dmacfg);

    /* Point the hardware at the ring. RBQPH is zeroed explicitly so
     * any stale upper-32-bit state left over from firmware
     * cannot push the DMA base above 4 GB. */
    macb_writel(MACB_RBQP, (uint32_t)(uintptr_t)rx_ring);
    macb_writel(MACB_RBQPH, 0);

    /* Clear any stale RSR bits */
    macb_writel(MACB_RSR, 0xFFFFFFFF);
}

/* Flip NCR.RE to start accepting frames. */
static void macb_enable_rx(void)
{
    uint32_t ncr = macb_readl(MACB_NCR);
    ncr |= MACB_NCR_RE;
    macb_writel(MACB_NCR, ncr);
}

/* -------------------------------------------------------------------------- */
/* IRQ path — MACB SPI via RP1 MIP0 → GIC                                      */
/*                                                                             */
/* Pi 5 routes all RP1 peripheral IRQs through MIP0 (MSI-X Interrupt           */
/* Peripheral). The RP1 MSI-X table was already programmed by                  */
/* uart_irq_init for all 61 vectors; we just need to enable MIP0               */
/* vector 6 (ETH), register a GIC handler for SPI 134 (= GIC IRQ 166),         */
/* and unmask the MACB interrupts we care about.                               */
/*                                                                             */
/* Caveat per kernel/drivers/uart_rp1.c comments: the MSIX_CFG engine          */
/* has been observed NOT to fire TLPs on PL011 IRQ assertion despite           */
/* the path being correctly configured (the IRQ storm test proves TLP          */
/* delivery works). MACB's assertion behavior may or may not hit the           */
/* same issue. Either way, the polled TX completion path still works —         */
/* if IRQs fire, we get cheaper tx_reap; if not, macb_state.irq_count          */
/* stays 0 and the diagnostic is visible.                                      */
/* -------------------------------------------------------------------------- */

static void macb_irq_handler(void)
{
    /* Read + clear ISR. Bits are write-1-to-clear; a single read
     * without write doesn't clear them, so write back what we saw. */
    uint32_t isr = macb_readl(MACB_ISR);
    macb_writel(MACB_ISR, isr);
    macb_state.isr_last = isr;
    macb_state.irq_count++;

    if (isr & MACB_INT_HRESP) {
        WARN("MACB HRESP error (ISR=0x%08x)", isr);
    }
    if (isr & MACB_INT_TXERR) {
        WARN("MACB TX error (ISR=0x%08x, TSR=0x%08x)", isr,
             macb_readl(MACB_TSR));
    }

    /* TCOMP/TXUBR and RCOMP: the polled send + recv paths drain the
     * rings, so ACKing the ISR write-back above is enough. Once an
     * async tx_reap or RX-completion path exists, it would run here.
     *
     * RXUBR (ring ran dry) is worth a one-shot WARN because it
     * correlates with dropped frames at lwIP. Latched at file scope
     * so a stuck-underrun MAC can't flood the log; the latch stays
     * set — a bus-off MAC is a correctness problem someone needs to
     * see in the first line of output, not the hundredth. */
    if (isr & MACB_INT_RXUBR) {
        static bool rxubr_warned = false;
        if (!rxubr_warned) {
            WARN("MACB RX used-bit underrun (ISR=0x%08x) — frames dropped "
                 "because the RX ring has no available descriptors",
                 isr);
            rxubr_warned = true;
        }
    }

    /* IACK the MIP0 vector so the engine re-arms for the next
     * peripheral assertion. Level-triggered semantics. */
    volatile uint32_t *msix_set = (volatile uint32_t *)(RP1_INTC_BASE +
                                                        RP1_INTC_SET +
                                                        RP1_MSIX_CFG(RP1_INT_ETH));
    *msix_set = MSIX_CFG_IACK;
    __asm__ volatile("dsb sy" ::: "memory");
}

/* Enable IRQ delivery for the MACB: register handler, enable GIC
 * line, unmask interrupts in MACB_IER, enable MIP0 vector 6. If any
 * step fails we fall back to polling (macb_state.irq_registered
 * stays false) and the driver still works. */
static void macb_enable_irq(void)
{
    if (gic_register_handler(MACB_IRQ, macb_irq_handler) < 0) {
        WARN("gic_register_handler(%u) full — MACB stays polled-only",
             (unsigned)MACB_IRQ);
        return;
    }

    /* MACB IER: unmask the completion + error bits we care about */
    macb_writel(MACB_IER, MACB_INT_RCOMP | MACB_INT_RXUBR |
                          MACB_INT_TCOMP | MACB_INT_TXERR |
                          MACB_INT_HRESP);

    /* GIC: priority 0x40 matches UART's; enable SPI 134. */
    gic_set_priority(MACB_IRQ, 0x40);
    gic_enable_irq(MACB_IRQ);

    /* MIP0 vector 6: enable, then set IACK_EN for level-triggered
     * re-arm on every peripheral assertion. Two-write pattern
     * mirrors Linux rp1_irqchip + uart_rp1.c. */
    volatile uint32_t *msix_set = (volatile uint32_t *)(RP1_INTC_BASE +
                                                        RP1_INTC_SET +
                                                        RP1_MSIX_CFG(RP1_INT_ETH));
    *msix_set = MSIX_CFG_ENABLE;
    __asm__ volatile("dsb sy" ::: "memory");
    *msix_set = MSIX_CFG_IACK_EN;
    __asm__ volatile("dsb sy" ::: "memory");

    macb_state.irq_registered = true;
    INFO("  MACB IRQ %u armed via MIP0 vec %u (SPI %u)",
         (unsigned)MACB_IRQ, (unsigned)RP1_INT_ETH,
         (unsigned)(MIP0_BASE_SPI + RP1_INT_ETH));
}

/* Attempt to pull one frame out of the RX ring. Returns bytes copied,
 * 0 if no frame ready, or a negative NET_E_* on error. Scans from the
 * current head forward, skipping over partial frames — MACB will
 * split oversized packets but with our RXBS=1536 each frame fits in
 * one descriptor, so the common case is a single owner-returned entry. */
static int macb_rx_one(void *out_buf, size_t max_len)
{
    /* NC rings: dsb orders this read after any prior MAC-DMA writes
     * that were posted through the memory controller. Fallback
     * cacheable rings: explicit CIVAC to see fresh USED/ctrl bits. */
    if (rings_nc) {
        __asm__ volatile("dsb sy" ::: "memory");
    } else {
        cache_invalidate_range(rx_ring,
                               sizeof(struct macb_dma_desc) * MACB_RX_RING_SIZE);
    }

    unsigned slot = macb_state.rx_head;
    uint32_t addr_word = rx_ring[slot].addr;

    if (!(addr_word & MACB_RX_USED)) {
        return 0;   /* No frame in this slot */
    }

    /* USED=1 — MAC wrote a frame. ctrl has frmlen + SOF/EOF flags. */
    uint32_t ctrl = rx_ring[slot].ctrl;
    uint32_t frmlen = ctrl & MACB_RX_FRMLEN_MASK;

    /* SOF+EOF both set = single-descriptor frame (the common case
     * with RXBS=1536). Partial frames (SOF without EOF or vice versa)
     * are rare but can happen; for the MVP, drop them — re-assembly
     * adds complexity we don't need for DHCP/ping-class traffic.
     * WARN-once latch (rx_partial_warned at file scope, same pattern
     * as the stuck-descriptor watchdog's tx_stall_warned): a
     * genuinely broken MAC could stream partial frames and flood the
     * log. First occurrence per stall episode logs; the latch clears
     * on the next fully-formed frame. */
    if (!((ctrl & MACB_RX_SOF) && (ctrl & MACB_RX_EOF))) {
        if (!rx_partial_warned) {
            WARN("RX: slot %u has partial frame (ctrl=0x%08x) — dropping "
                 "(further warnings suppressed until a full frame arrives)",
                 slot, ctrl);
            rx_partial_warned = true;
        }
        frmlen = 0;
    } else {
        rx_partial_warned = false;
    }

    int ret;
    if (frmlen == 0 || frmlen > max_len) {
        ret = 0;
    } else {
        /* Invalidate the buffer cacheline before the copy so the CPU
         * sees what the MAC DMA'd in. */
        cache_invalidate_range(rx_buffers[slot], frmlen);
        memcpy(out_buf, rx_buffers[slot], frmlen);
        ret = (int)frmlen;
    }

    /* Return the descriptor to the MAC: clear USED, preserve WRAP,
     * restore buffer address. dsb orders the writes ahead of any
     * subsequent MAC fetch. NC rings don't need cache maintenance;
     * the cacheable fallback still does. */
    uint32_t new_addr = ((uint32_t)(uintptr_t)rx_buffers[slot] & MACB_RX_ADDR_MASK) |
                        ((slot == MACB_RX_RING_SIZE - 1) ? MACB_RX_WRAP : 0);
    rx_ring[slot].addr = new_addr;
    rx_ring[slot].ctrl = 0;
    if (!rings_nc) {
        cache_clean_range(&rx_ring[slot], sizeof(rx_ring[slot]));
    }
    __asm__ volatile("dsb sy" ::: "memory");

    macb_state.rx_head = (slot + 1) & (MACB_RX_RING_SIZE - 1);
    return ret;
}

/* Reap any completed TX descriptors by scanning from tail forward.
 * A descriptor is "reapable" when MACB has set USED=1, meaning the
 * frame is transmitted. We don't free buffers here because the TX
 * buffer pool is re-used in-place; the caller (send path) just picks
 * the next free slot. */
static void macb_tx_reap_locked(void)
{
    /* NC rings: dsb orders the read after prior MAC DMA. Fallback
     * cacheable rings: explicit invalidate to see DMA updates. */
    if (rings_nc) {
        __asm__ volatile("dsb sy" ::: "memory");
    } else {
        cache_invalidate_range(tx_ring,
                               sizeof(struct macb_dma_desc) * MACB_TX_RING_SIZE);
    }

    while (macb_state.tx_tail != macb_state.tx_head) {
        uint32_t ctrl = tx_ring[macb_state.tx_tail].ctrl;
        if (!(ctrl & MACB_TX_USED)) {
            /* Not yet transmitted — stop, preserve FIFO order */
            break;
        }
        if (ctrl & MACB_TX_ERROR) {
            WARN("TX descriptor %u reports error (ctrl=0x%08x)",
                 macb_state.tx_tail, ctrl);
        }
        macb_state.tx_tail = (macb_state.tx_tail + 1) & (MACB_TX_RING_SIZE - 1);
    }
}

/* Polled TX — two-phase locking:
 *
 *   Phase 1 (lock held): reap completions, claim a free slot, populate
 *                        its descriptor + buffer, kick TSTART, advance
 *                        tx_head. Unlock.
 *   Phase 2 (unlocked):  busy-wait on the USED bit of our *own* slot
 *                        using timer_busy_wait_us (a CNTPCT spin with
 *                        the ARM "yield" hint — NOT scheduler yield).
 *   Phase 3 (lock held): advance tx_tail past the just-completed slot
 *                        (best-effort — only if tx_tail still points
 *                        at us; otherwise an earlier concurrent send
 *                        already moved it forward for us).
 *
 * Why not hold the lock across the poll? `spin_lock_irqsave` disables
 * IRQs, and the previous implementation's `sleep_us(10)` inside the
 * poll loop calls `yield()` — i.e. the scheduler runs another task
 * with IRQs disabled, and any second caller entering macb_tx_one on
 * the same CPU would spin forever in `spin_lock_irqsave`. That is a
 * classic Critical-severity concurrency bug per the kernel review
 * criteria ("yield() or sleep() called with interrupts disabled").
 *
 * Each slot is uniquely owned by one caller from the moment we
 * advance tx_head until the MAC sets USED=1; the poll in phase 2
 * is reading *our* slot, so it's safe without the ring lock. TSTART
 * is self-clearing and the MAC walks descriptors in order, so a
 * second kick while the first transmit is in flight is a no-op. */
static int macb_tx_one(const void *buf, size_t len)
{
    if (len > MACB_TX_BUF_SIZE || len < 14) {
        return NET_E_TOO_LARGE;
    }

    /* ---- Phase 1 ---- */
    irq_flags_t flags = spin_lock_irqsave(&tx_lock);

    macb_tx_reap_locked();

    unsigned next_head = (macb_state.tx_head + 1) & (MACB_TX_RING_SIZE - 1);
    if (next_head == macb_state.tx_tail) {
        spin_unlock_irqrestore(&tx_lock, flags);
        return NET_E_BUSY;   /* Ring full — caller retries via tx_reap */
    }

    unsigned slot = macb_state.tx_head;

    /* Copy the frame into the pool buffer and push it to DRAM so the
     * MAC sees the fresh data (buffers stay cacheable because each
     * buffer is far larger than a cacheline — no false-sharing risk). */
    memcpy(tx_buffers[slot], buf, len);
    cache_clean_range(tx_buffers[slot], len);

    /* Populate the descriptor. Clearing USED hands the slot to the
     * MAC. NC rings need only a dsb to order with the TSTART store;
     * cacheable fallback additionally cleans to DRAM. */
    tx_ring[slot].addr = (uint32_t)(uintptr_t)tx_buffers[slot];
    tx_ring[slot].ctrl = ((uint32_t)len & MACB_TX_FRMLEN_MASK) |
                         MACB_TX_LAST |
                         ((slot == MACB_TX_RING_SIZE - 1) ? MACB_TX_WRAP : 0);
    if (!rings_nc) {
        cache_clean_range(&tx_ring[slot], sizeof(tx_ring[slot]));
    }
    __asm__ volatile("dsb sy" ::: "memory");

    /* Kick the MAC — NCR |= TSTART. */
    uint32_t ncr = macb_readl(MACB_NCR);
    macb_writel(MACB_NCR, ncr | MACB_NCR_TSTART);

    macb_state.tx_head = next_head;

    spin_unlock_irqrestore(&tx_lock, flags);

    /* ---- Phase 2: unlocked poll on our slot ----
     * timer_busy_wait_us uses CNTPCT + the ARM "yield" hint (a CPU
     * power-saving hint, NOT a scheduler yield). 100 ms budget is
     * the same impossible-stall cap as before — real gigabit frames
     * complete in tens of microseconds. */
    const uint64_t poll_budget_us = 100 * 1000;
    const uint64_t freq           = timer_get_frequency();
    const uint64_t deadline       = timer_get_count() +
                                    (poll_budget_us * freq + 999999ULL) / 1000000ULL;

    bool done = false;
    bool tx_err = false;
    while (timer_get_count() < deadline) {
        if (rings_nc) {
            __asm__ volatile("dsb sy" ::: "memory");
        } else {
            cache_invalidate_range(&tx_ring[slot], sizeof(tx_ring[slot]));
        }
        uint32_t ctrl = tx_ring[slot].ctrl;
        if (ctrl & MACB_TX_USED) {
            tx_err = (ctrl & MACB_TX_ERROR) != 0;
            done = true;
            break;
        }
        timer_busy_wait_us(10);
    }

    if (!done) {
        ERROR("TX timed out after 100 ms (slot %u, TSR=0x%08x)",
              slot, macb_readl(MACB_TSR));
        return NET_E_TIMEOUT;
    }
    if (tx_err) {
        WARN("TX error after completion (slot %u, ctrl=0x%08x)",
             slot, tx_ring[slot].ctrl);
    }

    /* ---- Phase 3: sweep the reap pointer forward ----
     * `macb_tx_reap_locked` walks from `tx_tail` and advances past
     * every slot whose USED bit is set. Using it here (rather than a
     * single-slot `if (tx_tail == slot) advance` check) means
     * out-of-order wake-ups from concurrent senders still leave
     * `tx_tail` fully up-to-date — the ring-full check in Phase 1 of
     * the next call stays precise. Slot `slot` is guaranteed USED=1
     * at this point (we just observed it in Phase 2), and the MAC
     * drains ring-order so every earlier slot is USED=1 too. */
    flags = spin_lock_irqsave(&tx_lock);
    macb_tx_reap_locked();
    spin_unlock_irqrestore(&tx_lock, flags);
    (void)slot;                  /* used only by diagnostic WARNs */

    return tx_err ? NET_E_GENERIC : 0;
}

/* -------------------------------------------------------------------------- */
/* net_driver ops                                                              */
/* -------------------------------------------------------------------------- */

int macb_init(void)
{
    INFO("Initializing Cadence MACB/GEM driver (Pi 5 RP1)...");
    INFO("  ETH IP base:  0x%lx", (unsigned long)RP1_ETH_IP_BASE);
    INFO("  MACB IRQ:     %u (MIP0 vec %u → SPI %u)",
         (unsigned)MACB_IRQ, (unsigned)RP1_INT_ETH,
         (unsigned)(MIP0_BASE_SPI + RP1_INT_ETH));

    /* Allocate descriptor rings from NC memory so CPU and MAC DMA
     * touch the same physical bytes without cache maintenance. Falls
     * back to the cacheable BSS rings on NC exhaustion with a WARN —
     * the driver still works in that mode but carries the latent
     * false-sharing risk documented in the ring declarations. */
    tx_ring = ncmem_alloc(sizeof(struct macb_dma_desc) * MACB_TX_RING_SIZE, 64);
    rx_ring = ncmem_alloc(sizeof(struct macb_dma_desc) * MACB_RX_RING_SIZE, 64);
    if (tx_ring && rx_ring) {
        rings_nc = true;
        INFO("  Descriptor rings:  NC memory (tx=%p rx=%p)",
             (void *)tx_ring, (void *)rx_ring);
    } else {
        WARN("ncmem_alloc failed; falling back to cacheable rings — "
             "descriptors share cachelines with their neighbours, "
             "false-sharing window is latent under sustained traffic");
        tx_ring = tx_ring_fallback;
        rx_ring = rx_ring_fallback;
        rings_nc = false;
    }

    /* Guard the 32-bit DMA addressing assumption. TBQP / RBQP are
     * programmed with the low 32 bits of the ring address and we
     * explicitly zero TBQPH / RBQPH; any ring (or buffer) above 4 GB
     * would silently truncate. All current Pi 5 builds place these
     * below 4 GB, but a future link-script change could break that
     * without noise — this runtime check turns silent corruption
     * into a loud init failure. */
    if (!macb_dma_addr_fits_32(tx_ring) ||
        !macb_dma_addr_fits_32(rx_ring) ||
        !macb_dma_addr_fits_32(tx_buffers) ||
        !macb_dma_addr_fits_32(rx_buffers) ||
        !macb_dma_addr_fits_32(&tx_buffers[MACB_TX_RING_SIZE - 1][MACB_TX_BUF_SIZE - 1]) ||
        !macb_dma_addr_fits_32(&rx_buffers[MACB_RX_RING_SIZE - 1][MACB_RX_BUF_SIZE - 1])) {
        ERROR("MACB ring or buffer above 4 GB — driver needs 64-bit DMA support");
        return -1;
    }

    /* Stage 2: enable RP1 Ethernet clocks. Idempotent — firmware
     * may have already turned them on. */
    macb_enable_clocks();

    /* Stage 1 carried forward: probe MID for a sanity check that the
     * MACB is responsive post-clock-enable. */
    uint32_t mid = macb_readl(MACB_MID);
    macb_state.macb_mid = mid;
    if (mid == 0xFFFFFFFF || mid == 0) {
        ERROR("MACB_MID=0x%x — IP not responding after clock enable", mid);
        return -1;
    }
    uint32_t idnum = (mid >> MACB_MID_IDNUM_SHIFT) & MACB_MID_IDNUM_MASK;
    uint32_t rev   = (mid >> MACB_MID_REV_SHIFT)   & MACB_MID_REV_MASK;
    uint32_t fab   = (mid >> MACB_MID_FAB_SHIFT)   & MACB_MID_FAB_MASK;
    INFO("  Cadence MACB/GEM: idnum=0x%04x rev=0x%x fab=0x%03x",
         idnum, rev, fab);

    /* Stage 2: MACB MDIO path + PHY bring-up. */
    macb_mdio_bringup();

    int phy_rc = macb_phy_bringup();
    if (phy_rc < 0) {
        return phy_rc;
    }

    /* Stage 3: bring up the TX ring. RX ring lands in Stage 4; until
     * then the net_driver.recv op returns 0 so lwIP sees "no packets".
     * lwIP-driven sends (ARP / DHCP solicit) will still work end-to-
     * end only when Stage 4 lands, but net_init() can succeed now. */
    macb_apply_link_config();
    macb_program_mac_address();
    macb_tx_ring_init();
    macb_rx_ring_init();

    INFO("  MAC address: %02x:%02x:%02x:%02x:%02x:%02x",
         macb_state.mac[0], macb_state.mac[1], macb_state.mac[2],
         macb_state.mac[3], macb_state.mac[4], macb_state.mac[5]);

    /* Enable both directions. Order matters: RX first so we don't
     * lose inbound frames while still enabling TX — trivial on a
     * fresh boot but matters after a re-init. */
    macb_enable_rx();
    macb_enable_tx();

    /* Optional IRQ path — GIC SPI 134 via RP1 MIP0 vec 6. Best-effort:
     * if the MSIX_CFG engine doesn't fire (same issue UART RX hit),
     * the driver continues polled. macb_state.irq_count surfaces
     * whether IRQs actually delivered during traffic. */
    macb_enable_irq();

    macb_state.initialized = true;
    INFO("MACB driver: network operational (%s)",
         macb_state.irq_registered ? "polled + IRQ" : "polled-only");
    return 0;
}

static int macb_send(const void *buf, size_t len)
{
    if (!macb_state.initialized) {
        return NET_E_NOT_INIT;
    }
    return macb_tx_one(buf, len);
}

static int macb_recv(void *buf, size_t max_len)
{
    if (!macb_state.initialized) {
        return 0;
    }
    return macb_rx_one(buf, max_len);
}

static void macb_get_mac(uint8_t mac[6])
{
    if (macb_state.initialized) {
        memcpy(mac, macb_state.mac, 6);
    } else {
        memset(mac, 0, 6);
    }
}

static bool macb_link_status(void)
{
    return macb_state.initialized && macb_state.link_up;
}

static const struct net_driver macb_driver = {
    .tx_depth    = MACB_TX_RING_SIZE,
    .name        = "cdns-macb",
    .init        = macb_init,
    .send        = macb_send,
    .recv        = macb_recv,
    .get_mac     = macb_get_mac,
    .link_status = macb_link_status,
    .tx_reap     = NULL,
};

void macb_register(void)
{
    net_register_driver(&macb_driver);
}

/* -------------------------------------------------------------------------- */
/* Observability accessors                                                     */
/*                                                                             */
/* Surfaces the MACB IRQ state to the shell / test harness. Primary use         */
/* is confirming whether the MIP0 MSI-X engine actually fires on MACB          */
/* peripheral assertion — the same question that's open for UART RX. */
/* -------------------------------------------------------------------------- */

uint32_t macb_get_irq_count(void)
{
    return macb_state.irq_count;
}

uint32_t macb_get_last_isr(void)
{
    return macb_state.isr_last;
}

bool macb_irq_is_registered(void)
{
    return macb_state.irq_registered;
}

#endif /* PLATFORM_RASPI5 && ENABLE_NETWORKING */
