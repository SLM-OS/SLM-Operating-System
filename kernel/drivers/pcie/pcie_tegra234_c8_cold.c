/*
 * pcie_tegra234_c8_cold.c — Tegra234 PCIe C8 cold bring-up (#25).
 *
 * Takes C8 from the state edk2 leaves it in at ExitBootServices (power
 * domain gated, controller disabled in BPMP, core clock off, core and
 * APB resets asserted, REFCLK to the slot cut) to a trained link with
 * the RTL8168 enumerated, its BARs inside the C8 MEM window and MSI-X
 * delivered through the DesignWare iMSI-RX. The order and the register
 * values follow Linux's pcie-tegra194 + DesignWare host driver (the
 * header comment of pcie_tegra194.h lists the steps); the values Linux
 * leaves behind are in docs/evidence/nic-25/linux-reference/raw/.
 *
 * Everything goes through a struct tegra_pcie_c8_ops so the QEMU suite
 * runs this exact sequence against a mock (kernel/tests/
 * test_pcie_tegra_cold.c). Built on every platform; off Jetson the real
 * ops refuse at the first BPMP check, before any MMIO.
 *
 * Power gating rule (#1235, CLAUDE.md): no C8 MMIO before BPMP has
 * enabled the core clock and released the APB reset (APPL), and none
 * on DBI/iATU before the core reset is released. g_powered is set only
 * after that, and every other entry point refuses without it.
 */

#include "pcie_tegra194.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "boot_source.h"
#include "debug.h"
#include "fdt.h"
#include "kprintf.h"

/* ------------------------------------------------------------------ */
/* Addresses (tegra234.dtsi pcie@140a0000, p3768 carrier overrides)     */
/* ------------------------------------------------------------------ */
#define C8_APPL        0x140a0000UL
#define C8_CFG         0x2a000000UL     /* 256 KB config window */
#define C8_CFG_SIZE    0x00040000UL
#define C8_ATU         0x2a040000UL
#define C8_DBI         0x2a080000UL
#define C8_P2U0        0x03f40000UL     /* p2u_gbe_2 */
#define C8_P2U1        0x03f50000UL     /* p2u_gbe_3 */
/* ranges: prefetchable 0x32_4000_0000 (+0x2_e800_0000) -> same bus addr;
 * non-prefetchable CPU 0x35_2800_0000 (+128 MB) -> bus 0x4000_0000;
 * I/O CPU 0x2a10_0000 (+1 MB) -> I/O 0x2a10_0000. */
#define C8_PMEM_CPU    0x3240000000ULL
#define C8_PMEM_SIZE   0x2e8000000ULL
#define C8_MEM_CPU     0x3528000000ULL
#define C8_MEM_BUS     0x40000000ULL
#define C8_MEM_SIZE    0x08000000ULL
#define C8_IO_CPU      0x2a100000ULL
#define C8_IO_BUS      0x2a100000ULL
#define C8_IO_SIZE     0x00100000ULL
#define C8_IO_MIN      0x1000u          /* PCIBIOS_MIN_IO */
#define C8_AON_GPIO    0x0c2f1000UL     /* gpio_aon "gpio" window */

/* ------------------------------------------------------------------ */
/* APPL (linux-pcie-tegra194.c)                                         */
/* ------------------------------------------------------------------ */
#define APPL_PINMUX                         0x000
#define   APPL_PINMUX_PEX_RST                    (1u << 0)
#define   APPL_PINMUX_CLKREQ_OVERRIDE_EN         (1u << 2)
#define   APPL_PINMUX_CLKREQ_OVERRIDE            (1u << 3)
#define   APPL_PINMUX_CLK_OUTPUT_IN_OVERRIDE_EN  (1u << 4)
#define   APPL_PINMUX_CLK_OUTPUT_IN_OVERRIDE     (1u << 5)
#define   APPL_PINMUX_CLKREQ_DEFAULT_VALUE       (1u << 13)
#define APPL_CTRL                           0x004
#define   CTRL_SYS_PRE_DET_STATE            (1u << 6)
#define   CTRL_LTSSM_EN                     (1u << 7)
#define   CTRL_HW_HOT_RST_EN                (1u << 20)
#define   CTRL_HW_HOT_RST_MODE_MASK         (0x3u << 22)
#define   CTRL_HW_HOT_RST_MODE_IMDT         (0x2u << 22)
#define APPL_INTR_EN_L0_0                   0x008
#define   L0_LINK_STATE_INT_EN              (1u << 0)
#define   L0_MSI_RCV_INT_EN                 (1u << 4)
#define   L0_INT_INT_EN                     (1u << 8)
#define   L0_SYS_INTR_EN                    (1u << 30)
#define   L0_SYS_MSI_INTR_EN                (1u << 31)
#define APPL_INTR_STATUS_L0                 0x00C
#define APPL_INTR_EN_L1_8_0                 0x044
#define   L1_8_BW_MGT_INT_EN                (1u << 2)
#define   L1_8_AUTO_BW_INT_EN               (1u << 3)
#define   L1_8_EDMA_INT_EN                  (1u << 6)
#define   L1_8_INTX_EN                      (1u << 11)
#define   L1_8_AER_INT_EN                   (1u << 15)
#define APPL_LINK_STATUS                    0x0CC
#define   LINK_STATUS_RDLH_LINK_UP          (1u << 0)
#define APPL_DEBUG                          0x0D0
#define   DEBUG_LTSSM_SHIFT                 3
#define   DEBUG_LTSSM_MASK                  (0x3Fu << 3)
#define   LTSSM_L0                          0x11
#define APPL_DM_TYPE                        0x100
#define   DM_TYPE_RP                        0x4
#define APPL_CFG_BASE_ADDR                  0x104
#define APPL_CFG_IATU_DMA_BASE_ADDR         0x108
#define APPL_CFG_MISC                       0x110
#define   CFG_MISC_ARCACHE_MASK             (0xFu << 10)
#define   CFG_MISC_ARCACHE_VAL              (3u << 10)
#define APPL_CFG_SLCG_OVERRIDE              0x114

static const uint16_t k_appl_status_regs[] = {
    0x00C, 0x020, 0x02C, 0x030, 0x034, 0x03C, 0x040, 0x04C, 0x054,
    0x058, 0x064, 0x074, 0x078, 0x07C, 0x088,
};

/* P2U (linux-phy-tegra194-p2u.c) */
#define P2U_CONTROL_CMN                     0x74
#define   P2U_CMN_ENABLE_L2_EXIT_RATE_CHANGE (1u << 13)
#define P2U_PERIODIC_EQ_CTRL_GEN3           0xC0
#define P2U_PERIODIC_EQ_CTRL_GEN4           0xC4
#define P2U_RX_DEBOUNCE_TIME                0xA4
#define P2U_DIR_SEARCH_CTRL                 0xD4
#define   P2U_GEN4_FINE_GRAIN_SEARCH_TWICE  (1u << 18)

/* ------------------------------------------------------------------ */
/* DBI (PCI config + DesignWare port logic)                             */
/* ------------------------------------------------------------------ */
#define PCI_ID              0x00
#define PCI_COMMAND         0x04
#define   CMD_IO            0x0001u
#define   CMD_MEM           0x0002u
#define   CMD_MASTER        0x0004u
#define   CMD_SERR          0x0100u
#define   CMD_INTX_DISABLE  0x0400u
#define PCI_CLASS_DEVICE    0x0A
#define PCI_CACHE_LINE      0x0C
#define PCI_BAR0            0x10
#define PCI_PRIMARY_BUS     0x18
#define PCI_IO_BASE         0x1C
#define PCI_MEM_BASE        0x20
#define PCI_PREF_BASE       0x24
#define PCI_PREF_BASE_UP    0x28
#define PCI_PREF_LIMIT_UP   0x2C
#define PCI_IO_BASE_UP      0x30
#define PCI_CAP_PTR         0x34
#define PCI_INT_LINE        0x3C
#define PCI_BRIDGE_CONTROL  0x3E
#define   BRCTL_SERR        0x0002u

#define CAP_ID_EXP          0x10
#define CAP_ID_MSIX         0x11
#define EXT_ID_SECPCI       0x19
#define EXT_ID_PL_16GT      0x26
#define EXT_ID_VNDR         0x0B
#define EXT_ID_L1SS         0x1E
#define EXT_ID_DLF          0x25
#define EXT_ID_AER          0x01

/* AER extended capability registers */
#define AER_UE_MASK         0x08
#define   AER_UE_UR         (1u << 20)
#define AER_ROOT_CMD        0x2C
#define   AER_ROOT_CMD_ALL  0x7u       /* COR | NONFATAL | FATAL reporting */
#define AER_ROOT_STATUS     0x30
#define AER_UE_STATUS       0x04
#define AER_CE_STATUS       0x10

/* L1 PM Substates extended capability */
#define L1SS_CAP            0x04
#define   L1SS_CAP_ASPM_L12 (1u << 2)
#define   L1SS_CAP_ASPM_L11 (1u << 3)
#define L1SS_CTL1           0x08
#define L1SS_CTL2           0x0C

/* Offset 0xB30 (Linux reads 0x90039003 on both RC and EP) is left alone:
 * it is in the DesignWare port-logic space of both cores, outside every
 * capability list, and holds an LTR latency in message format (bit 15
 * Requirement, scale 4, value 3). A config write to the EP's copy has
 * no effect (measured 2026-11-30), so it is device-driven: it reflects
 * the LTR message the RTL8168 sends once its driver (r8168 on Linux, C2
 * here) programs and triggers it, and the RC's copy latches what it
 * received. Writing the RC copy would fake a message that was not
 * sent. */

/* L1SS timing Linux's ASPM code programs for this pair (enables 0). */
#define C8_RC_L1SS_CTL1     0x00009600u
#define C8_RC_L1SS_CTL2     0x00000079u
#define C8_EP_L1SS_CTL1     0x60090010u
#define C8_EP_L1SS_CTL2     0x00000079u

/* PCIe capability register offsets */
#define EXP_DEVCAP          0x04
#define EXP_DEVCTL          0x08
#define   DEVCTL_MRRS_MASK  0x7000u
#define   DEVCTL_MRRS_4096  0x5000u
#define EXP_LNKCAP          0x0C
#define   LNKCAP_SLS        0x0000000Fu
#define   LNKCAP_MLW        0x000003F0u
#define EXP_LNKCTL          0x10
#define   LNKCTL_CCC        0x0040u
#define   LNKCTL_RL         0x0020u
#define   LNKCTL_LBMIE      0x0400u
#define EXP_LNKSTA          0x12
#define   LNKSTA_CLS        0x000Fu
#define   LNKSTA_NLW        0x03F0u
#define   LNKSTA_LT         0x0800u
#define   LNKSTA_DLLLA      0x2000u
#define   LNKSTA_LBMS       0x4000u
#define   LNKSTA_LABS       0x8000u
#define EXP_RTCTL           0x1C
#define   RTCTL_PMEIE       0x0008u
#define   RTCTL_CRSSVE      0x0010u
#define EXP_DEVCAP2         0x24
#define   DEVCAP2_LTR       0x00000800u
#define EXP_DEVCTL2         0x28
#define   DEVCTL2_LTR_EN    0x0400u
#define EXP_LNKCTL2         0x30
#define   LNKCTL2_TLS       0x000Fu

#define PORT_AFR                0x70C
#define   AFR_N_FTS_MASK        (0xFFu << 8)
#define   AFR_CC_N_FTS_MASK     (0xFFu << 16)
#define   AFR_L0S_LAT_MASK      (0x7u << 24)
#define   AFR_L0S_LAT_SHIFT     24
#define   AFR_ENTER_ASPM        (1u << 30)
#define PORT_LINK_CONTROL       0x710
#define   PLC_DLL_LINK_EN       (1u << 5)
#define   PLC_FAST_LINK_MODE    (1u << 7)
#define   PLC_LINK_CAP_MASK     (0x3Fu << 16)
#define GEN2_CTRL               0x80C
#define   GEN2_N_FTS_MASK       0xFFu
#define   GEN2_WIDTH_MASK       (0x1Fu << 8)
#define   GEN2_SPEED_CHANGE     (1u << 17)
#define MSI_ADDR_LO             0x820
#define MSI_ADDR_HI             0x824
#define MSI_INTR0_ENABLE        0x828
#define MSI_INTR0_MASK          0x82C
#define MSI_INTR0_STATUS        0x830
#define MSI_CTRL_BLOCK          0xC        /* per-group register stride */
#define MSI_GROUPS              8
#define GEN3_RELATED            0x890
#define   GEN3_SHADOW_SEL_MASK  (0x3u << 24)
#define   GEN3_SHADOW_SEL_SHIFT 24
#define GEN3_EQ_CONTROL         0x8A8
#define   EQ_PSET_REQ_VEC_MASK  (0xFFFFu << 8)
#define   EQ_FB_MODE_MASK       0xFu
#define MISC_CONTROL_1          0x8BC
#define   DBI_RO_WR_EN          (1u << 0)
#define AMBA_ERROR_RESPONSE     0x8D0
#define   AMBA_RRS_MASK         (0x3u << 3)
#define   AMBA_RRS_FFFF0001     (0x2u << 3)
#define CAP_SPCIE_CAP_OFF       0x154
#define PL_16GT_LE_CTRL         0x20
#define DLF_CAP                 0x04
#define   DLF_EXCHANGE_ENABLE   (1u << 31)

/* iATU, unrolled: region i outbound at ATU + i*0x200, inbound +0x100 */
#define ATU_STRIDE              0x200
#define ATU_IB                  0x100
#define ATU_CTRL1               0x00
#define ATU_CTRL2               0x04
#define ATU_LBAR                0x08
#define ATU_UBAR                0x0C
#define ATU_LIMIT               0x10
#define ATU_LTAR                0x14
#define ATU_UTAR                0x18
#define ATU_ULIMIT              0x20
#define ATU_TYPE_MEM            0x0u
#define ATU_TYPE_IO             0x2u
#define ATU_TYPE_CFG0           0x4u
#define ATU_INCREASE_REGION     (1u << 13)
#define ATU_ENABLE              (1u << 31)

/* RTL8168 registers used by the MSI-X self-test (r8169.h) */
#define RTL_TXPOLL              0x38
#define   RTL_FSWINT            0x01u
#define RTL_INTR_MASK           0x3C
#define RTL_INTR_STATUS         0x3E
#define   RTL_SWINT             0x0100u
#define   RTL_PCS_TIMEOUT       0x4000u     /* TCTR reached TimeInt0 */
#define RTL_TCTR                0x48        /* timer count, write restarts */
#define RTL_TIMEINT0            0x58

/* Linux values (tegra234 DT + of_data) */
#define C8_CORE_CLK_HZ          500000000ULL  /* GEN4_CORE_CLK_FREQ */
#define C8_N_FTS_GEN1           52u
#define C8_N_FTS_GEN2           80u
#define C8_GEN4_PRESET_VEC      0x340u
#define C8_EQ_PRESET_INIT       5u
#define C8_ASPM_CMRT_US         60u
#define C8_ASPM_PWR_ON_T_US     20u
#define C8_ASPM_L0S_LAT_US      3u
#define C8_T_PVPERL_US          100000u       /* power stable -> PERST# */

/* ------------------------------------------------------------------ */
/* State                                                               */
/* ------------------------------------------------------------------ */
static int g_powered;           /* __atomic; see tegra_pcie_c8_is_powered */
static int g_link_up;
static int g_busy;
static uint32_t g_pcie_cap;     /* RC PCIe cap offset in DBI */
static uint32_t g_ep_pcie_cap;  /* EP PCIe cap offset */
static uint32_t g_cfg_bdf;      /* bus/dev/fn OB0 currently targets, ~0 = none */
static struct tegra_pcie_c8_result g_last;
static volatile uint32_t g_msi_count;
static volatile uint32_t g_msi_last_status;
static uint32_t g_msi_addr;

/*
 * The DesignWare iMSI-RX target. The controller claims an inbound write
 * to MSI_ADDR before it reaches memory, so no MSI ever lands here; the
 * page exists so the address is real DRAM that nothing else can own.
 * It is a whole, page-aligned 4 KiB object in the kernel image's BSS:
 * the PMM's heap starts at PAGE_ALIGN_UP(__kernel_end), so this page is
 * never handed out (by pmm_alloc_*, hence never a NIC descriptor or
 * buffer, and it is not in the NC DMA pool), and no other kernel
 * object shares it. test_pcie_tegra_cold.c checks both.
 */
static uint8_t g_c8_msi_page[4096] __attribute__((aligned(4096)));

const void *tegra_pcie_c8_msi_page(void)
{
    return g_c8_msi_page;
}
static volatile uint64_t g_msi_last_counter;  /* counter at the last vector-0 dispatch */
static volatile uint32_t g_intr_count;         /* "intr" SPI deliveries */
static volatile uint32_t g_root_err_count;     /* AER root errors seen */
static volatile uint32_t g_intr_storm;         /* SPI disabled by the storm guard */
static uint64_t g_intr_window_start;
static uint32_t g_intr_window_n;
static uint32_t g_rc_aer;                      /* RC AER cap offset, 0 = none */

#define MSI_VECTORS 32
static void (*g_msi_handler[MSI_VECTORS])(void *arg);
static void *g_msi_arg[MSI_VECTORS];

bool tegra_pcie_c8_is_powered(void)
{
    return __atomic_load_n(&g_powered, __ATOMIC_ACQUIRE) != 0;
}

bool tegra_pcie_c8_link_is_up(void)
{
    return tegra_pcie_c8_is_powered() &&
           __atomic_load_n(&g_link_up, __ATOMIC_ACQUIRE) != 0;
}

/* ---- #25 C2: endpoint access users (begin), see pcie_tegra194.h ----
 * Dekker-style handshake: a user increments, then reads the flags;
 * power-off clears the flags, then reads the count. Both sides use
 * sequentially consistent operations, so at least one sees the other. */
#define C8_ACCESS_DRAIN_US 200000u
static volatile uint32_t g_access_users;
static volatile uint32_t g_generation;
static volatile uint32_t g_access_drain_timeouts;
/* Endpoint usable: set only by a cold run that enumerated the endpoint
 * and passed the MSI-X self-test (not `noenum` / `noirq`), cleared by power-down,
 * host init and retrain. L0 alone is not enough: before enumeration the
 * endpoint's BARs are unassigned and a BAR access is an AXI error. */
static volatile uint32_t g_ready;

bool tegra_pcie_c8_access_begin(void)
{
    __atomic_add_fetch(&g_access_users, 1, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&g_powered, __ATOMIC_SEQ_CST) == 0 ||
        __atomic_load_n(&g_link_up, __ATOMIC_SEQ_CST) == 0 ||
        __atomic_load_n(&g_ready, __ATOMIC_SEQ_CST) == 0) {
        __atomic_sub_fetch(&g_access_users, 1, __ATOMIC_SEQ_CST);
        return false;
    }
    return true;
}

bool tegra_pcie_c8_powered_begin(void)
{
    /* Same handshake as access_begin, powered flag only: power-off's
     * c8_access_revoke clears g_powered and then drains this count. */
    __atomic_add_fetch(&g_access_users, 1, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&g_powered, __ATOMIC_SEQ_CST) == 0) {
        __atomic_sub_fetch(&g_access_users, 1, __ATOMIC_SEQ_CST);
        return false;
    }
    return true;
}

void tegra_pcie_c8_access_hold(void)
{
    __atomic_add_fetch(&g_access_users, 1, __ATOMIC_SEQ_CST);
}

void tegra_pcie_c8_access_end(void)
{
    __atomic_sub_fetch(&g_access_users, 1, __ATOMIC_SEQ_CST);
}

uint32_t tegra_pcie_c8_generation(void)
{
    return __atomic_load_n(&g_generation, __ATOMIC_ACQUIRE);
}

uint32_t tegra_pcie_c8_access_users(void)
{
    return __atomic_load_n(&g_access_users, __ATOMIC_ACQUIRE);
}

uint32_t tegra_pcie_c8_access_drain_timeouts(void)
{
    return __atomic_load_n(&g_access_drain_timeouts, __ATOMIC_ACQUIRE);
}

/* The endpoint is held in reset with its clocks gated (PERST# asserted
 * by a completed power-down, or never powered in this boot): it cannot
 * be bus-mastering, so buffers it was given may be reused. Cleared when
 * a bring-up starts powering C8 again. */
static volatile uint32_t g_quiesced = 1;

bool tegra_pcie_c8_endpoint_quiesced(void)
{
    return __atomic_load_n(&g_quiesced, __ATOMIC_ACQUIRE) != 0;
}

/* After the flags are cleared: wait until no user is inside a BAR
 * access. False after C8_ACCESS_DRAIN_US with a user still inside: the
 * caller must then refuse (restore the flags, leave C8 up). */
static bool c8_access_drain(const struct tegra_pcie_c8_ops *o)
{
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    for (uint32_t us = 0; us < C8_ACCESS_DRAIN_US; us++) {
        if (__atomic_load_n(&g_access_users, __ATOMIC_SEQ_CST) == 0) {
            return true;
        }
        o->udelay(1);
    }
    __atomic_add_fetch(&g_access_drain_timeouts, 1, __ATOMIC_RELAXED);
    WARN("pcie-c8: %u endpoint access user(s) still inside after %u ms; C8 left up",
         (unsigned)__atomic_load_n(&g_access_users, __ATOMIC_SEQ_CST),
         (unsigned)(C8_ACCESS_DRAIN_US / 1000u));
    return false;
}

/* Take the endpoint away from its users: clear the flags (link/powered
 * as asked, ready always), then drain. On a drain timeout the flags are
 * put back and TEGRA_PCIE_ERR_BUSY returned: nothing was torn down. */
static int c8_access_revoke(const struct tegra_pcie_c8_ops *o, bool clear_powered)
{
    int was_link = __atomic_exchange_n(&g_link_up, 0, __ATOMIC_SEQ_CST);
    int was_ready = __atomic_exchange_n(&g_ready, 0, __ATOMIC_SEQ_CST);
    int was_powered = clear_powered ? __atomic_exchange_n(&g_powered, 0, __ATOMIC_SEQ_CST)
                                    : __atomic_load_n(&g_powered, __ATOMIC_SEQ_CST);
    if (c8_access_drain(o)) {
        return TEGRA_PCIE_OK;
    }
    __atomic_store_n(&g_powered, was_powered, __ATOMIC_SEQ_CST);
    __atomic_store_n(&g_link_up, was_link, __ATOMIC_SEQ_CST);
    __atomic_store_n(&g_ready, was_ready, __ATOMIC_SEQ_CST);
    return TEGRA_PCIE_ERR_BUSY;
}
/* ---- #25 C2: endpoint access users (end) ---- */

const char *tegra_pcie_strerror(int rc)
{
    switch (rc) {
    case TEGRA_PCIE_OK:              return "ok";
    case TEGRA_PCIE_ERR_NOT_POWERED: return "refused: C8 not powered";
    case TEGRA_PCIE_ERR_BPMP:        return "BPMP step failed";
    case TEGRA_PCIE_ERR_LINK:        return "link did not reach L0";
    case TEGRA_PCIE_ERR_NO_DEVICE:   return "no device on bus 1";
    case TEGRA_PCIE_ERR_BAR:         return "BAR assignment failed";
    case TEGRA_PCIE_ERR_IRQ:         return "no interrupt delivered";
    case TEGRA_PCIE_ERR_BUSY:        return "refused: bring-up in progress";
    case TEGRA_PCIE_ERR_ARG:         return "refused: bad argument";
    case TEGRA_PCIE_ERR_SUPPLY:      return "vpcie3v3 supply failed";
    case TEGRA_PCIE_ERR_NO_LINK:     return "refused: link down";
    case TEGRA_PCIE_ERR_ALREADY:     return "refused: already powered";
    default:                         return "unknown";
    }
}

static const char *const k_step_names[C8_STEP_COUNT] = {
    [C8_STEP_NONE]     = "none",
    [C8_STEP_BPMP]     = "bpmp",
    [C8_STEP_PG]       = "power-domain",
    [C8_STEP_UPHY]     = "uphy",
    [C8_STEP_SUPPLY]   = "vpcie3v3",
    [C8_STEP_CLK]      = "core-clock",
    [C8_STEP_APB_RST]  = "apb-reset",
    [C8_STEP_APPL]     = "appl",
    [C8_STEP_CORE_RST] = "core-reset",
    [C8_STEP_DBI]      = "dbi",
    [C8_STEP_LINK]     = "link",
    [C8_STEP_ENUM]     = "enumerate",
    [C8_STEP_IRQ]      = "msi",
    [C8_STEP_DONE]     = "done",
};

const char *tegra_pcie_c8_step_name(enum tegra_pcie_c8_step s)
{
    if ((unsigned)s >= C8_STEP_COUNT) {
        return "?";
    }
    return k_step_names[s];
}

struct tegra_pcie_c8_cfg tegra_pcie_c8_default_cfg(void)
{
    return (struct tegra_pcie_c8_cfg){
        .enable_vpcie3v3       = true,
        .clear_refclk_override = true,
        .enumerate             = true,
        .irq_test              = true,
        .link_timeout_ms       = 1000,
    };
}

void tegra_pcie_c8_last_result(struct tegra_pcie_c8_result *out)
{
    if (out != NULL) {
        *out = g_last;
    }
}

/* ------------------------------------------------------------------ */
/* Accessors over ops                                                   */
/* ------------------------------------------------------------------ */
static const struct tegra_pcie_c8_ops *g_ops;   /* ops of the powered C8 */

static uint32_t appl_read(const struct tegra_pcie_c8_ops *o, uint32_t off)
{ return o->rd32(C8_APPL + off); }
static void appl_write(const struct tegra_pcie_c8_ops *o, uint32_t off, uint32_t v)
{ o->wr32(C8_APPL + off, v); }
static uint32_t dbi_read(const struct tegra_pcie_c8_ops *o, uint32_t off)
{ return o->rd32(C8_DBI + off); }
static void dbi_write(const struct tegra_pcie_c8_ops *o, uint32_t off, uint32_t v)
{ o->wr32(C8_DBI + off, v); }
static uint16_t dbi_read16(const struct tegra_pcie_c8_ops *o, uint32_t off)
{ return o->rd16(C8_DBI + off); }
static void dbi_write16(const struct tegra_pcie_c8_ops *o, uint32_t off, uint16_t v)
{ o->wr16(C8_DBI + off, v); }
static void atu_ob_write(const struct tegra_pcie_c8_ops *o, uint32_t region,
                   uint32_t reg, uint32_t v)
{ o->wr32(C8_ATU + region * ATU_STRIDE + reg, v); }
static uint32_t atu_ob_read(const struct tegra_pcie_c8_ops *o, uint32_t region,
                       uint32_t reg)
{ return o->rd32(C8_ATU + region * ATU_STRIDE + reg); }

static void appl_write_rmw(const struct tegra_pcie_c8_ops *o, uint32_t off,
                     uint32_t clr, uint32_t set)
{
    appl_write(o, off, (appl_read(o, off) & ~clr) | set);
}

static void dbi_write_rmw(const struct tegra_pcie_c8_ops *o, uint32_t off,
                    uint32_t clr, uint32_t set)
{
    dbi_write(o, off, (dbi_read(o, off) & ~clr) | set);
}

static void dbi_write_rmw16(const struct tegra_pcie_c8_ops *o, uint32_t off,
                      uint16_t clr, uint16_t set)
{
    dbi_write16(o, off, (uint16_t)((dbi_read16(o, off) & (uint16_t)~clr) | set));
}

/* Standard capability walk over DBI (bus 0). 0 = not found. */
static uint32_t dbi_find_cap(const struct tegra_pcie_c8_ops *o, uint8_t id)
{
    uint32_t pos = dbi_read(o, PCI_CAP_PTR) & 0xFCu;
    for (int guard = 0; pos >= 0x40 && pos < 0x100 && guard < 48; guard++) {
        uint32_t hdr = dbi_read(o, pos);
        if ((hdr & 0xFFu) == id) {
            return pos;
        }
        pos = (hdr >> 8) & 0xFCu;
    }
    return 0;
}

/* Extended capability walk over DBI. 0 = not found. */
static uint32_t dbi_find_ext_cap(const struct tegra_pcie_c8_ops *o, uint16_t id)
{
    uint32_t pos = 0x100;
    for (int guard = 0; pos >= 0x100 && pos < 0x1000 && guard < 128; guard++) {
        uint32_t hdr = dbi_read(o, pos);
        if (hdr == 0 || hdr == 0xFFFFFFFFu) {
            return 0;
        }
        if ((hdr & 0xFFFFu) == id) {
            return pos;
        }
        pos = (hdr >> 20) & 0xFFCu;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Config window (bus 1) through outbound region 0                      */
/* ------------------------------------------------------------------ */
static void atu_program_ob(const struct tegra_pcie_c8_ops *o, uint32_t region,
                           uint32_t type, uint64_t cpu, uint64_t bus,
                           uint64_t size)
{
    uint64_t limit = cpu + size - 1;
    atu_ob_write(o, region, ATU_LBAR, (uint32_t)cpu);
    atu_ob_write(o, region, ATU_UBAR, (uint32_t)(cpu >> 32));
    atu_ob_write(o, region, ATU_LIMIT, (uint32_t)limit);
    atu_ob_write(o, region, ATU_ULIMIT, (uint32_t)(limit >> 32));
    atu_ob_write(o, region, ATU_LTAR, (uint32_t)bus);
    atu_ob_write(o, region, ATU_UTAR, (uint32_t)(bus >> 32));
    /* INCREASE_REGION_SIZE when the region crosses a 4 GB boundary. */
    uint32_t ctrl1 = type;
    if ((limit >> 32) != (cpu >> 32)) {
        ctrl1 |= ATU_INCREASE_REGION;
    }
    atu_ob_write(o, region, ATU_CTRL1, ctrl1);
    atu_ob_write(o, region, ATU_CTRL2, ATU_ENABLE);
    /* dw_pcie_prog_outbound_atu: wait for the enable to read back. */
    for (int i = 0; i < 5; i++) {
        if (atu_ob_read(o, region, ATU_CTRL2) & ATU_ENABLE) {
            return;
        }
        o->udelay(9000);
    }
}

static void cfg_target(const struct tegra_pcie_c8_ops *o, uint32_t bus,
                       uint32_t dev, uint32_t fn)
{
    uint32_t bdf = (bus << 24) | (dev << 19) | (fn << 16);
    if (bdf == g_cfg_bdf) {
        return;
    }
    atu_program_ob(o, 0, ATU_TYPE_CFG0, C8_CFG, bdf, C8_CFG_SIZE);
    g_cfg_bdf = bdf;
}

static uint32_t ep_rd(const struct tegra_pcie_c8_ops *o, uint32_t off)
{
    cfg_target(o, 1, 0, 0);
    return o->rd32(C8_CFG + (off & 0xFFCu));
}
static void ep_wr(const struct tegra_pcie_c8_ops *o, uint32_t off, uint32_t v)
{
    cfg_target(o, 1, 0, 0);
    o->wr32(C8_CFG + (off & 0xFFCu), v);
}
static uint16_t ep_rd16(const struct tegra_pcie_c8_ops *o, uint32_t off)
{
    cfg_target(o, 1, 0, 0);
    return o->rd16(C8_CFG + (off & 0xFFEu));
}
static void ep_wr16(const struct tegra_pcie_c8_ops *o, uint32_t off, uint16_t v)
{
    cfg_target(o, 1, 0, 0);
    o->wr16(C8_CFG + (off & 0xFFEu), v);
}

static uint32_t ep_find_cap(const struct tegra_pcie_c8_ops *o, uint8_t id)
{
    uint32_t pos = ep_rd(o, PCI_CAP_PTR) & 0xFCu;
    for (int guard = 0; pos >= 0x40 && pos < 0x100 && guard < 48; guard++) {
        uint32_t hdr = ep_rd(o, pos);
        if ((hdr & 0xFFu) == id) {
            return pos;
        }
        pos = (hdr >> 8) & 0xFCu;
    }
    return 0;
}

static uint32_t ep_find_ext_cap(const struct tegra_pcie_c8_ops *o, uint16_t id)
{
    uint32_t pos = 0x100;
    for (int guard = 0; pos >= 0x100 && pos < 0x1000 && guard < 128; guard++) {
        uint32_t hdr = ep_rd(o, pos);
        if (hdr == 0 || hdr == 0xFFFFFFFFu) {
            return 0;
        }
        if ((hdr & 0xFFFFu) == id) {
            return pos;
        }
        pos = (hdr >> 20) & 0xFFCu;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Power down (also the first step of a re-run)                          */
/* ------------------------------------------------------------------ */
static int c8_power_down(const struct tegra_pcie_c8_ops *o, bool was_powered,
                         bool supply_off, uintptr_t supply_gpio)
{
    /* Flags first: from here on no other path may touch C8. #25 C2:
     * endpoint drivers still inside a BAR access finish first; if one
     * does not within the drain bound, nothing is torn down. */
    if (c8_access_revoke(o, true) != TEGRA_PCIE_OK) {
        return TEGRA_PCIE_ERR_BUSY;
    }
    g_cfg_bdf = 0xFFFFFFFFu;
    if (was_powered) {
        /* tegra_pcie_dw_pme_turnoff without L2: PERST#, LTSSM off. */
        appl_write_rmw(o, APPL_PINMUX, APPL_PINMUX_PEX_RST, 0);
        o->udelay(200);
        appl_write_rmw(o, APPL_CTRL, CTRL_LTSSM_EN, 0);
        (void)o->rst_core(true);
        (void)o->rst_apb(true);
    }
    (void)o->clk_set(false);
    (void)o->uphy_set(false);
    (void)o->pg_set(false);
    if (supply_off && supply_gpio != 0) {
        (void)o->gpio_drive(supply_gpio, false);
    }
    __atomic_store_n(&g_quiesced, 1, __ATOMIC_RELEASE);   /* #25 C2 */
    return TEGRA_PCIE_OK;
}

int tegra_pcie_c8_power_off_ops(const struct tegra_pcie_c8_ops *ops, bool supply_off)
{
    if (ops == NULL) {
        return TEGRA_PCIE_ERR_ARG;
    }
    if (__atomic_exchange_n(&g_busy, 1, __ATOMIC_ACQ_REL) != 0) {
        return TEGRA_PCIE_ERR_BUSY;
    }
    if (!ops->bpmp_ready()) {
        __atomic_store_n(&g_busy, 0, __ATOMIC_RELEASE);
        return TEGRA_PCIE_ERR_BPMP;
    }
    struct tegra_pcie_c8_dt dt = { 0 };
    uintptr_t gpio = 0;
    if (supply_off && ops->dt_read(&dt) == 0 && dt.vreg_gpio_base != 0) {
        gpio = dt.vreg_gpio_base;
    }
    int rc = c8_power_down(ops, tegra_pcie_c8_is_powered(), supply_off, gpio);
    __atomic_store_n(&g_busy, 0, __ATOMIC_RELEASE);
    return rc;
}

/* ------------------------------------------------------------------ */
/* DBI host setup: tegra_pcie_dw_host_init + dw_pcie_setup_rc          */
/* ------------------------------------------------------------------ */
static void c8_eq_presets(const struct tegra_pcie_c8_ops *o, uint32_t lanes)
{
    /* config_gen3_gen4_eq_presets */
    for (uint32_t i = 0; i < lanes; i++) {
        uint32_t off = CAP_SPCIE_CAP_OFF + i * 2;
        uint16_t v = dbi_read16(o, off);
        v = (uint16_t)((v & ~0x0F0Fu) | C8_EQ_PRESET_INIT | (C8_EQ_PRESET_INIT << 8));
        dbi_write16(o, off, v);
    }
    uint32_t pl16 = dbi_find_ext_cap(o, EXT_ID_PL_16GT);
    if (pl16 != 0) {
        for (uint32_t i = 0; i < lanes; i++) {
            uint32_t off = pl16 + PL_16GT_LE_CTRL + i;
            uint8_t v = o->rd8(C8_DBI + off);
            v = (uint8_t)((v & 0x00u) | C8_EQ_PRESET_INIT | (C8_EQ_PRESET_INIT << 4));
            o->wr8(C8_DBI + off, v);
        }
    }
    dbi_write_rmw(o, GEN3_RELATED, GEN3_SHADOW_SEL_MASK, 0);
    dbi_write_rmw(o, GEN3_EQ_CONTROL, EQ_PSET_REQ_VEC_MASK | EQ_FB_MODE_MASK, 0x3FFu << 8);
    dbi_write_rmw(o, GEN3_RELATED, GEN3_SHADOW_SEL_MASK, 1u << GEN3_SHADOW_SEL_SHIFT);
    dbi_write_rmw(o, GEN3_EQ_CONTROL, EQ_PSET_REQ_VEC_MASK | EQ_FB_MODE_MASK,
            C8_GEN4_PRESET_VEC << 8);
    dbi_write_rmw(o, GEN3_RELATED, GEN3_SHADOW_SEL_MASK, 0);
}

static void c8_host_aspm(const struct tegra_pcie_c8_ops *o)
{
    /* init_host_aspm */
    uint32_t l1ss = dbi_find_ext_cap(o, EXT_ID_L1SS);
    uint32_t vndr = dbi_find_ext_cap(o, EXT_ID_VNDR);
    if (vndr != 0) {
        /* RAS DES event counters: ENABLE_ALL, group 5 */
        dbi_write(o, vndr + 0x8, (0x7u << 2) | (0x5u << 24));
    }
    if (l1ss != 0) {
        dbi_write_rmw(o, l1ss + L1SS_CAP, 0x0000FF00u | 0x00F80000u,
                (C8_ASPM_CMRT_US << 8) | (C8_ASPM_PWR_ON_T_US << 19));
        /* edk2 PrepareHost / Linux leave ASPM L1.1 and L1.2 unadvertised:
         * the board has no CLKREQ#, which L1.2 needs. RO from config
         * space, so through DBI_RO_WR_EN. */
        dbi_write_rmw(o, MISC_CONTROL_1, 0, DBI_RO_WR_EN);
        dbi_write_rmw(o, l1ss + L1SS_CAP, L1SS_CAP_ASPM_L11 | L1SS_CAP_ASPM_L12, 0);
        dbi_write_rmw(o, MISC_CONTROL_1, DBI_RO_WR_EN, 0);
    }
    dbi_write_rmw(o, PORT_AFR, AFR_L0S_LAT_MASK,
            (C8_ASPM_L0S_LAT_US << AFR_L0S_LAT_SHIFT) | AFR_ENTER_ASPM);
}

static void c8_dbi_setup(const struct tegra_pcie_c8_ops *o, uint32_t lanes,
                         uint32_t max_speed, uint32_t msi_target)
{
    /* tegra_pcie_dw_host_init */
    dbi_write_rmw(o, PCI_IO_BASE, 0x0101u, 0);                 /* IO_BASE_IO_DECODE{,_BIT8} */
    dbi_write_rmw(o, PCI_PREF_BASE, 0, 0x00010001u);           /* PREF MEM{,_LIMIT}_DECODE */
    dbi_write(o, PCI_BAR0, 0);
    dbi_write_rmw(o, AMBA_ERROR_RESPONSE, AMBA_RRS_MASK, AMBA_RRS_FFFF0001);
    c8_eq_presets(o, lanes);
    c8_host_aspm(o);

    /* dw_pcie_setup_rc */
    dbi_write_rmw(o, MISC_CONTROL_1, 0, DBI_RO_WR_EN);
    /* dw_pcie_setup: max speed, N_FTS, DLL, width */
    uint32_t pc = g_pcie_cap;
    dbi_write_rmw(o, pc + EXP_LNKCAP, LNKCAP_SLS, max_speed);
    dbi_write_rmw16(o, pc + EXP_LNKCTL2, LNKCTL2_TLS, (uint16_t)max_speed);
    dbi_write_rmw(o, PORT_AFR, AFR_N_FTS_MASK | AFR_CC_N_FTS_MASK,
            (C8_N_FTS_GEN1 << 8) | (C8_N_FTS_GEN1 << 16));
    dbi_write_rmw(o, GEN2_CTRL, GEN2_N_FTS_MASK, C8_N_FTS_GEN2);
    uint32_t cap_mode = lanes >= 8 ? 0xF : lanes >= 4 ? 0x7 : lanes >= 2 ? 0x3 : 0x1;
    dbi_write_rmw(o, PORT_LINK_CONTROL, PLC_FAST_LINK_MODE | PLC_LINK_CAP_MASK,
            PLC_DLL_LINK_EN | (cap_mode << 16));
    dbi_write_rmw(o, GEN2_CTRL, GEN2_WIDTH_MASK, (lanes & 0x1Fu) << 8);
    dbi_write_rmw(o, pc + EXP_LNKCAP, LNKCAP_MLW, (lanes & 0x3Fu) << 4);

    /* dw_pcie_msi_init: all vectors enabled, all masked until a handler
     * is attached; target = iMSI-RX address. */
    for (uint32_t g = 0; g < MSI_GROUPS; g++) {
        dbi_write(o, MSI_INTR0_MASK + g * MSI_CTRL_BLOCK, 0xFFFFFFFFu);
        dbi_write(o, MSI_INTR0_ENABLE + g * MSI_CTRL_BLOCK, 0xFFFFFFFFu);
    }
    dbi_write(o, MSI_ADDR_LO, msi_target);
    dbi_write(o, MSI_ADDR_HI, 0);

    dbi_write(o, PCI_BAR0, 0x00000004u);
    dbi_write(o, PCI_BAR0 + 4, 0);
    dbi_write_rmw(o, PCI_INT_LINE, 0x0000FF00u, 0x00000100u);  /* INTA */
    dbi_write_rmw(o, PCI_PRIMARY_BUS, 0x00FFFFFFu, 0x00FF0100u);
    /* No CMD_IO: SLM-OS does not use PCI I/O space (see c8_enumerate). */
    dbi_write_rmw(o, PCI_COMMAND, 0x0000FFFFu, CMD_MEM | CMD_MASTER | CMD_SERR);

    /* dw_pcie_iatu_setup: same regions Linux leaves (iatu.txt):
     * OB0 config (programmed per access), OB1 prefetchable MEM,
     * OB2 non-prefetchable MEM, OB3 I/O. */
    atu_program_ob(o, 1, ATU_TYPE_MEM, C8_PMEM_CPU, C8_PMEM_CPU, C8_PMEM_SIZE);
    atu_program_ob(o, 2, ATU_TYPE_MEM, C8_MEM_CPU, C8_MEM_BUS, C8_MEM_SIZE);
    /* OB3 stays although I/O decode is off on both ends: it is the DT's
     * I/O range, as Linux programs it, and it keeps a stray CPU access to
     * 0x2a10_0000 well defined (an I/O TLP the EP answers UR, read back
     * as all-ones through the AMBA error response) instead of sending an
     * untranslated address onto the link. Nothing in SLM-OS maps it. */
    atu_program_ob(o, 3, ATU_TYPE_IO, C8_IO_CPU, C8_IO_BUS, C8_IO_SIZE);

    dbi_write(o, PCI_BAR0, 0);
    dbi_write16(o, PCI_CLASS_DEVICE, 0x0604);
    dbi_write_rmw(o, GEN2_CTRL, 0, GEN2_SPEED_CHANGE);
    dbi_write_rmw(o, MISC_CONTROL_1, DBI_RO_WR_EN, 0);
}

static void c8_enable_interrupts(const struct tegra_pcie_c8_ops *o)
{
    /* tegra_pcie_enable_interrupts: clear statuses, then enable system
     * (link state), INTx and MSI generation. */
    for (size_t i = 0; i < sizeof(k_appl_status_regs) / sizeof(k_appl_status_regs[0]); i++) {
        appl_write(o, k_appl_status_regs[i], 0xFFFFFFFFu);
    }
    appl_write_rmw(o, APPL_INTR_EN_L0_0, 0, L0_LINK_STATE_INT_EN);
    dbi_write_rmw16(o, g_pcie_cap + EXP_LNKCTL, 0, LNKCTL_LBMIE);
    appl_write_rmw(o, APPL_INTR_EN_L0_0, 0, L0_SYS_INTR_EN | L0_INT_INT_EN);
    appl_write_rmw(o, APPL_INTR_EN_L1_8_0, 0,
             L1_8_INTX_EN | L1_8_AUTO_BW_INT_EN | L1_8_BW_MGT_INT_EN |
             L1_8_EDMA_INT_EN | L1_8_AER_INT_EN);
    appl_write_rmw(o, APPL_INTR_EN_L0_0, 0, L0_SYS_MSI_INTR_EN | L0_MSI_RCV_INT_EN);
}

/* ------------------------------------------------------------------ */
/* Link                                                                 */
/* ------------------------------------------------------------------ */
static uint32_t c8_ltssm(const struct tegra_pcie_c8_ops *o)
{
    return (appl_read(o, APPL_DEBUG) & DEBUG_LTSSM_MASK) >> DEBUG_LTSSM_SHIFT;
}

/* PERST# pulse, LTSSM_EN, PERST# release, wait for DLL active
 * (tegra_pcie_dw_start_link + dw_pcie_wait_for_link). */
static int c8_train(const struct tegra_pcie_c8_ops *o, uint32_t timeout_ms,
                    struct tegra_pcie_c8_result *r)
{
    appl_write_rmw(o, APPL_PINMUX, APPL_PINMUX_PEX_RST, 0);
    o->udelay(150);
    appl_write_rmw(o, APPL_CTRL, 0, CTRL_LTSSM_EN);
    uint32_t pinmux = appl_read(o, APPL_PINMUX);
    pinmux |= APPL_PINMUX_PEX_RST;              /* PERST# deasserted */
    appl_write(o, APPL_PINMUX, pinmux);
    r->t_perst_release_us = o->now_us();
    r->ts_perst = o->counter();
    o->udelay(100000);

    uint32_t waited_ms = 100;
    for (;;) {
        uint16_t sta = dbi_read16(o, g_pcie_cap + EXP_LNKSTA);
        if (sta & LNKSTA_DLLLA) {
            r->t_l0_us = o->now_us();
            r->t_l0_counter = o->counter();
            r->ts_l0 = r->t_l0_counter;
            r->lnksta = sta;
            r->ltssm = c8_ltssm(o);
            return TEGRA_PCIE_OK;
        }
        if (waited_ms >= timeout_ms) {
            break;
        }
        o->udelay(5000);
        waited_ms += 5;
    }
    r->ltssm = c8_ltssm(o);
    return TEGRA_PCIE_ERR_LINK;
}

/* ------------------------------------------------------------------ */
/* Enumeration: bus 1 dev 0, BARs, bridge windows                       */
/* ------------------------------------------------------------------ */
static int c8_enumerate(const struct tegra_pcie_c8_ops *o, struct tegra_pcie_c8_result *r)
{
    uint32_t id = 0xFFFFFFFFu;
    /* RRS (0xFFFF0001 with the AMBA response set above) means "retry";
     * PCIe allows the device 1 s after link-up to stop returning it. */
    for (int i = 0; i < 100; i++) {
        id = ep_rd(o, PCI_ID);
        if (id != 0xFFFF0001u) {
            break;
        }
        o->udelay(10000);
    }
    if (id == 0xFFFFFFFFu || id == 0 || id == 0xFFFF0001u) {
        r->ep_id = id;
        return TEGRA_PCIE_ERR_NO_DEVICE;
    }
    r->ep_id = id;

    /* Disable decoding while sizing. */
    uint16_t cmd = ep_rd16(o, PCI_COMMAND);
    ep_wr16(o, PCI_COMMAND, (uint16_t)(cmd & ~(CMD_IO | CMD_MEM | CMD_MASTER)));

    uint64_t sz[6] = { 0 };
    bool is_io[6] = { false }, is64[6] = { false };
    for (int b = 0; b < 6; b++) {
        uint32_t off = PCI_BAR0 + 4u * (uint32_t)b;
        uint32_t orig = ep_rd(o, off);
        ep_wr(o, off, 0xFFFFFFFFu);
        uint32_t lo = ep_rd(o, off);
        ep_wr(o, off, orig);
        if (lo == 0 || lo == 0xFFFFFFFFu) {
            continue;
        }
        if (lo & 1u) {
            is_io[b] = true;
            uint32_t mask = lo & 0xFFFFFFFCu;
            mask |= 0xFFFF0000u;           /* 16-bit I/O decoders */
            sz[b] = (uint64_t)(~mask + 1u);
            continue;
        }
        uint64_t mask = lo & 0xFFFFFFF0u;
        if (((lo >> 1) & 3u) == 2u && b < 5) {
            is64[b] = true;
            uint32_t horig = ep_rd(o, off + 4);
            ep_wr(o, off + 4, 0xFFFFFFFFu);
            uint32_t hi = ep_rd(o, off + 4);
            ep_wr(o, off + 4, horig);
            mask |= (uint64_t)hi << 32;
        } else {
            mask |= 0xFFFFFFFF00000000ULL;
        }
        sz[b] = ~mask + 1u;
        if (is64[b]) {
            b++;
        }
    }

    /* Memory BARs largest first from the window base, each aligned to its
     * size (Linux: BAR4 16 KB at 0x4000_0000, BAR2 4 KB at 0x4000_4000). */
    uint64_t mem_next = C8_MEM_BUS;
    uint32_t io_next = (uint32_t)C8_IO_BUS + C8_IO_MIN;
    bool done[6] = { false };
    for (int pass = 0; pass < 6; pass++) {
        int best = -1;
        for (int b = 0; b < 6; b++) {
            if (!done[b] && sz[b] != 0 && !is_io[b] &&
                (best < 0 || sz[b] > sz[best])) {
                best = b;
            }
        }
        if (best < 0) {
            break;
        }
        uint64_t s = sz[best];
        uint64_t a = (mem_next + s - 1) & ~(s - 1);
        if (s > C8_MEM_SIZE || a + s > C8_MEM_BUS + C8_MEM_SIZE) {
            return TEGRA_PCIE_ERR_BAR;
        }
        uint32_t off = PCI_BAR0 + 4u * (uint32_t)best;
        uint32_t lo_flags = ep_rd(o, off) & 0xFu;
        ep_wr(o, off, (uint32_t)a | lo_flags);
        if (is64[best]) {
            ep_wr(o, off + 4, (uint32_t)(a >> 32));
        }
        r->bar_cpu[best] = C8_MEM_CPU + (a - C8_MEM_BUS);
        r->bar_size[best] = s;
        mem_next = a + s;
        done[best] = true;
    }
    /* I/O BARs are left unassigned (0) and I/O decode stays off on both
     * ends. The RTL8168 is fully usable through its memory BARs, and an
     * I/O assignment cannot be made consistent here: the C8 I/O range
     * maps to bus I/O 0x2a10_0000, which a 16-bit bridge I/O window
     * (0x1000-0x1fff, what Linux programs) does not cover, so Linux's
     * BAR0 0x2a10_1000 sits outside its own forwarded window. */
    for (int b = 0; b < 6; b++) {
        if (sz[b] != 0 && is_io[b]) {
            ep_wr(o, PCI_BAR0 + 4u * (uint32_t)b, 0);
            r->bar_size[b] = sz[b];
            r->bar_is_io[b] = true;
        }
    }
    (void)io_next;

    /* Bridge windows: MEM 1 MB granular, I/O 4 KB, prefetchable off. */
    uint32_t mem_lim = (uint32_t)(((mem_next + 0xFFFFFu) & ~0xFFFFFull) - 1u);
    if (mem_next == C8_MEM_BUS) {
        mem_lim = (uint32_t)C8_MEM_BUS - 1u;
    }
    dbi_write(o, PCI_MEM_BASE, (mem_lim & 0xFFF00000u) | ((uint32_t)C8_MEM_BUS >> 16));
    /* I/O window closed: base 0xf000 > limit 0x0fff. */
    uint32_t iob = dbi_read(o, PCI_IO_BASE) & 0xFFFF0000u;
    dbi_write(o, PCI_IO_BASE, iob | 0x00F0u);
    dbi_write(o, PCI_PREF_BASE, 0x0001FFF1u);   /* base 0xFFF0 > limit 0x0000: off */
    dbi_write(o, PCI_PREF_BASE_UP, 0);
    dbi_write(o, PCI_PREF_LIMIT_UP, 0);
    dbi_write(o, PCI_IO_BASE_UP, 0);
    dbi_write_rmw16(o, PCI_BRIDGE_CONTROL, 0, BRCTL_SERR);

    /* Root port: CRS visibility + PME interrupt (pcie portdrv), LTR. */
    uint32_t pc = g_pcie_cap;
    dbi_write_rmw16(o, pc + EXP_RTCTL, 0, RTCTL_CRSSVE | RTCTL_PMEIE);
    /* Error reporting enables (CERE/NFERE/FERE/URRE), as the AER port
     * service leaves them. */
    dbi_write_rmw16(o, pc + EXP_DEVCTL, 0, 0x000Fu);

    /* Endpoint: cache line 64 B, PCIe cap, LTR, common clock. */
    uint32_t cl = ep_rd(o, PCI_CACHE_LINE);
    ep_wr(o, PCI_CACHE_LINE, (cl & 0xFFFFFF00u) | 0x10u);
    g_ep_pcie_cap = ep_find_cap(o, CAP_ID_EXP);
    if (g_ep_pcie_cap != 0) {
        uint32_t epc = g_ep_pcie_cap;
        if ((dbi_read(o, pc + EXP_DEVCAP2) & DEVCAP2_LTR) &&
            (ep_rd(o, epc + EXP_DEVCAP2) & DEVCAP2_LTR)) {
            dbi_write_rmw16(o, pc + EXP_DEVCTL2, 0, DEVCTL2_LTR_EN);
            ep_wr16(o, epc + EXP_DEVCTL2,
                    (uint16_t)(ep_rd16(o, epc + EXP_DEVCTL2) | DEVCTL2_LTR_EN));
        }
    }

    if (g_ep_pcie_cap != 0) {
        /* Max read request 4096 B (r8168 sets it; Linux reads 0x5010). */
        uint32_t epc = g_ep_pcie_cap;
        uint16_t dc = ep_rd16(o, epc + EXP_DEVCTL);
        ep_wr16(o, epc + EXP_DEVCTL, (uint16_t)((dc & ~DEVCTL_MRRS_MASK) | DEVCTL_MRRS_4096));
    }
    /* EP AER: mask Unsupported Request, as Linux leaves it (0x00500000). */
    uint32_t ep_aer = ep_find_ext_cap(o, EXT_ID_AER);
    if (ep_aer != 0) {
        ep_wr(o, ep_aer + AER_UE_MASK, ep_rd(o, ep_aer + AER_UE_MASK) | AER_UE_UR);
    }
    /* L1SS timing (pcie_aspm_cap_init / aspm_calc_l12_info), enables 0:
     * ASPM stays off. Ctl2 (T_POWER_ON) before Ctl1, as Linux. */
    uint32_t rc_l1ss = dbi_find_ext_cap(o, EXT_ID_L1SS);
    uint32_t ep_l1ss = ep_find_ext_cap(o, EXT_ID_L1SS);
    if (rc_l1ss != 0 && ep_l1ss != 0) {
        dbi_write(o, rc_l1ss + L1SS_CTL2, C8_RC_L1SS_CTL2);
        ep_wr(o, ep_l1ss + L1SS_CTL2, C8_EP_L1SS_CTL2);
        dbi_write(o, rc_l1ss + L1SS_CTL1, C8_RC_L1SS_CTL1);
        ep_wr(o, ep_l1ss + L1SS_CTL1, C8_EP_L1SS_CTL1);
    }

    /* Memory + bus master only (no I/O, see above). */
    ep_wr16(o, PCI_COMMAND, (uint16_t)((cmd & ~(CMD_INTX_DISABLE | CMD_IO)) | CMD_MEM | CMD_MASTER));
    return TEGRA_PCIE_OK;
}

/* After link-up and enumeration: W1C the APPL interrupt statuses the
 * link coming up left (L1_0_0 reads 0x0D otherwise; Linux's handler
 * clears them), the root port's bandwidth-notification bits, and arm AER
 * root error reporting. */
static void c8_post_link_clear(const struct tegra_pcie_c8_ops *o)
{
    for (size_t i = 0; i < sizeof(k_appl_status_regs) / sizeof(k_appl_status_regs[0]); i++) {
        uint32_t v = appl_read(o, k_appl_status_regs[i]);
        if (v != 0) {
            appl_write(o, k_appl_status_regs[i], v);
        }
    }
    dbi_write16(o, g_pcie_cap + EXP_LNKSTA, LNKSTA_LBMS | LNKSTA_LABS);
    g_rc_aer = dbi_find_ext_cap(o, EXT_ID_AER);
    if (g_rc_aer != 0) {
        dbi_write(o, g_rc_aer + AER_ROOT_STATUS, dbi_read(o, g_rc_aer + AER_ROOT_STATUS));
        dbi_write(o, g_rc_aer + AER_UE_STATUS, dbi_read(o, g_rc_aer + AER_UE_STATUS));
        dbi_write(o, g_rc_aer + AER_CE_STATUS, dbi_read(o, g_rc_aer + AER_CE_STATUS));
        dbi_write(o, g_rc_aer + AER_ROOT_CMD, AER_ROOT_CMD_ALL);
    }
}

/* Handler for C8's "intr" SPI (356): link state, bandwidth notification,
 * AER and the rest of the APPL system interrupts. W1C every source so the
 * level interrupt drops; count AER root errors and log them on the 1st,
 * 2nd, 4th, 8th ... occurrence (never per packet). A storm guard disables
 * the SPI if it fires 1000 times within a second. */
static void c8_intr_dispatch_locked(const struct tegra_pcie_c8_ops *o);

/* Powered bracket around the APPL/DBI reads (slmos-review W1, #25):
 * the C8 power paths run on CPU 0 like this SPI today, but the bracket
 * does not depend on that. */
void tegra_pcie_c8_intr_dispatch(void)
{
    const struct tegra_pcie_c8_ops *o = g_ops;
    if (o == NULL || !tegra_pcie_c8_powered_begin()) {
        return;
    }
    c8_intr_dispatch_locked(o);
    tegra_pcie_c8_access_end();
}

static void c8_intr_dispatch_locked(const struct tegra_pcie_c8_ops *o)
{
    uint32_t n = __atomic_add_fetch(&g_intr_count, 1, __ATOMIC_RELAXED);
    for (size_t i = 0; i < sizeof(k_appl_status_regs) / sizeof(k_appl_status_regs[0]); i++) {
        uint32_t v = appl_read(o, k_appl_status_regs[i]);
        if (v != 0) {
            appl_write(o, k_appl_status_regs[i], v);
        }
    }
    uint16_t ls = dbi_read16(o, g_pcie_cap + EXP_LNKSTA);
    if (ls & (LNKSTA_LBMS | LNKSTA_LABS)) {
        dbi_write16(o, g_pcie_cap + EXP_LNKSTA, ls & (LNKSTA_LBMS | LNKSTA_LABS));
    }
    if (g_rc_aer != 0) {
        uint32_t rs = dbi_read(o, g_rc_aer + AER_ROOT_STATUS);
        if (rs & 0x7Fu) {
            uint32_t ue = dbi_read(o, g_rc_aer + AER_UE_STATUS);
            uint32_t ce = dbi_read(o, g_rc_aer + AER_CE_STATUS);
            dbi_write(o, g_rc_aer + AER_UE_STATUS, ue);
            dbi_write(o, g_rc_aer + AER_CE_STATUS, ce);
            dbi_write(o, g_rc_aer + AER_ROOT_STATUS, rs);
            uint32_t e = __atomic_add_fetch(&g_root_err_count, 1, __ATOMIC_RELAXED);
            if ((e & (e - 1u)) == 0) {
                WARN("pcie-c8: AER root error #%u: root status 0x%08x ue 0x%08x ce 0x%08x",
                     (unsigned)e, (unsigned)rs, (unsigned)ue, (unsigned)ce);
            }
        }
    }
    uint64_t now = o->counter();
    uint64_t hz = o->counter_hz();
    if (hz != 0 && now - g_intr_window_start > hz) {
        g_intr_window_start = now;
        g_intr_window_n = 0;
    }
    if (++g_intr_window_n > 1000u && !g_intr_storm) {
        g_intr_storm = 1;
        o->intr_disable();
        WARN("pcie-c8: intr SPI fired %u times in 1 s; disabled (APPL L0 0x%08x)",
             (unsigned)g_intr_window_n, (unsigned)appl_read(o, APPL_INTR_STATUS_L0));
    }
    (void)n;
}

uint32_t tegra_pcie_c8_intr_count(void)
{
    return __atomic_load_n(&g_intr_count, __ATOMIC_RELAXED);
}

uint32_t tegra_pcie_c8_root_err_count(void)
{
    return __atomic_load_n(&g_root_err_count, __ATOMIC_RELAXED);
}

/* Common clock configuration (pcie_aspm_configure_common_clock): both
 * ends share REFCLK when the EP reports SlotClk; set CCC on both and
 * retrain. Returns TEGRA_PCIE_OK or TEGRA_PCIE_ERR_LINK if the retrain
 * does not come back. */
static int c8_common_clock(const struct tegra_pcie_c8_ops *o)
{
    uint32_t pc = g_pcie_cap, epc = g_ep_pcie_cap;
    if (epc == 0) {
        return TEGRA_PCIE_OK;
    }
    uint16_t ep_sta = ep_rd16(o, epc + EXP_LNKSTA);
    uint16_t rc_sta = dbi_read16(o, pc + EXP_LNKSTA);
    if (!(ep_sta & 0x1000u) || !(rc_sta & 0x1000u)) {
        return TEGRA_PCIE_OK;          /* no common slot clock */
    }
    ep_wr16(o, epc + EXP_LNKCTL, (uint16_t)(ep_rd16(o, epc + EXP_LNKCTL) | LNKCTL_CCC));
    dbi_write_rmw16(o, pc + EXP_LNKCTL, 0, LNKCTL_CCC);
    dbi_write_rmw16(o, pc + EXP_LNKCTL, 0, LNKCTL_RL);
    for (int i = 0; i < 200; i++) {      /* pcie_retrain_link: 1 s budget */
        o->udelay(5000);
        uint16_t sta = dbi_read16(o, pc + EXP_LNKSTA);
        if (!(sta & LNKSTA_LT) && (sta & LNKSTA_DLLLA)) {
            /* The retrain sets LBMS (RW1C); clear it as the bandwidth
             * notification handler does. */
            dbi_write16(o, pc + EXP_LNKSTA, LNKSTA_LBMS);
            return TEGRA_PCIE_OK;
        }
    }
    return TEGRA_PCIE_ERR_LINK;
}

/* ------------------------------------------------------------------ */
/* MSI (DesignWare iMSI-RX) + MSI-X self-test on the RTL8168            */
/* ------------------------------------------------------------------ */
void tegra_pcie_c8_msi_dispatch(uint32_t status)
{
    g_msi_last_status = status;
    for (uint32_t v = 0; v < MSI_VECTORS; v++) {
        if (!(status & (1u << v))) {
            continue;
        }
        if (v == 0) {
            if (g_ops != NULL) {
                g_msi_last_counter = g_ops->counter();
            }
            __atomic_add_fetch(&g_msi_count, 1, __ATOMIC_RELAXED);
        }
        void (*fn)(void *) = g_msi_handler[v];
        if (fn != NULL) {
            fn(g_msi_arg[v]);
        }
    }
}

int tegra_pcie_c8_msi_set_handler(uint32_t vec, void (*fn)(void *arg), void *arg)
{
    if (vec >= MSI_VECTORS) {
        return TEGRA_PCIE_ERR_ARG;
    }
    if (g_ops == NULL || !tegra_pcie_c8_powered_begin()) {
        return TEGRA_PCIE_ERR_NOT_POWERED;
    }
    g_msi_arg[vec] = arg;
    __atomic_store_n(&g_msi_handler[vec], fn, __ATOMIC_RELEASE);
    uint32_t mask = dbi_read(g_ops, MSI_INTR0_MASK);
    mask = fn != NULL ? (mask & ~(1u << vec)) : (mask | (1u << vec));
    dbi_write(g_ops, MSI_INTR0_MASK, mask);
    tegra_pcie_c8_access_end();
    return TEGRA_PCIE_OK;
}

/*
 * Burst: C8_IRQ_BURST device interrupts on vector 0, one at a time. Each
 * round re-arms the RTL8168 timer (TimeInt0, TCTR restart), polls the
 * NIC's IntrStatus until the handler has run, then W1Cs PCSTimeout; the
 * SPI handler W1Cs DBI MSI_INTR0_STATUS. Latency per round = handler
 * entry minus the last poll that still read the timer bit clear: an
 * upper bound on device-event-to-handler time (one PCIe read, ~1-2 us,
 * of slack), independent of the timer period.
 */
#define C8_IRQ_BURST     500u
#define C8_IRQ_TIMEINT   0x10u
static uint32_t g_lat_ns[C8_IRQ_BURST];

static void c8_irq_burst(const struct tegra_pcie_c8_ops *o, struct tegra_pcie_c8_result *r,
                         uintptr_t regs)
{
    uint64_t hz = o->counter_hz();
    uint32_t ok = 0;
    o->wr16(regs + RTL_INTR_MASK, RTL_PCS_TIMEOUT);
    for (uint32_t i = 0; i < C8_IRQ_BURST; i++) {
        uint32_t before = __atomic_load_n(&g_msi_count, __ATOMIC_RELAXED);
        o->wr16(regs + RTL_INTR_STATUS, RTL_PCS_TIMEOUT);
        o->wr32(regs + RTL_TIMEINT0, C8_IRQ_TIMEINT);
        uint64_t t_clear = o->counter();
        o->wr32(regs + RTL_TCTR, 0);
        uint64_t t_start = t_clear;
        while (__atomic_load_n(&g_msi_count, __ATOMIC_RELAXED) == before) {
            uint16_t st = o->rd16(regs + RTL_INTR_STATUS);
            uint64_t t = o->counter();
            if (!(st & RTL_PCS_TIMEOUT)) {
                t_clear = t;
            }
            if (hz != 0 && t - t_start > hz / 20u) {      /* 50 ms */
                break;
            }
            if (hz == 0 && t - t_start > 100000u) {
                break;
            }
        }
        if (__atomic_load_n(&g_msi_count, __ATOMIC_RELAXED) != before) {
            uint64_t t_irq = g_msi_last_counter;
            uint64_t d = t_irq > t_clear ? t_irq - t_clear : 0;
            g_lat_ns[ok++] = hz != 0 ? (uint32_t)((d * 1000000000ull) / hz) : 0;
        }
    }
    o->wr16(regs + RTL_INTR_MASK, 0);
    o->wr32(regs + RTL_TIMEINT0, 0);
    o->wr16(regs + RTL_INTR_STATUS, RTL_PCS_TIMEOUT);
    r->irq_burst_n = C8_IRQ_BURST;
    r->irq_burst_ok = ok;
    if (ok != 0) {
        for (uint32_t i = 1; i < ok; i++) {               /* insertion sort */
            uint32_t v = g_lat_ns[i];
            uint32_t j = i;
            while (j > 0 && g_lat_ns[j - 1] > v) {
                g_lat_ns[j] = g_lat_ns[j - 1];
                j--;
            }
            g_lat_ns[j] = v;
        }
        r->irq_lat_min_ns = g_lat_ns[0];
        r->irq_lat_med_ns = g_lat_ns[ok / 2];
        r->irq_lat_p99_ns = g_lat_ns[(ok * 99u) / 100u];
        r->irq_lat_max_ns = g_lat_ns[ok - 1];
    }
}

/* Program MSI-X entry 0 -> iMSI-RX vector 0, enable MSI-X (INTx off),
 * then make the RTL8168 raise its software interrupt (TxPoll.FSWInt with
 * IntrMask.SWInt) and wait for the iMSI-RX SPI handler to count it. */
static int c8_irq_selftest(const struct tegra_pcie_c8_ops *o, struct tegra_pcie_c8_result *r)
{
    if (o->irq_attach() != 0) {
        return TEGRA_PCIE_ERR_IRQ;
    }
    dbi_write_rmw(o, MSI_INTR0_MASK, 1u, 0);          /* unmask vector 0 */

    uint32_t msix = ep_find_cap(o, CAP_ID_MSIX);
    if (msix == 0) {
        return TEGRA_PCIE_ERR_IRQ;
    }
    uint32_t tbl = ep_rd(o, msix + 4);
    uint32_t bir = tbl & 7u;
    if (bir > 5 || r->bar_cpu[bir] == 0 || r->bar_is_io[bir]) {
        return TEGRA_PCIE_ERR_IRQ;
    }
    uintptr_t entry0 = (uintptr_t)(r->bar_cpu[bir] + (tbl & ~7u));
    uint16_t ctl = ep_rd16(o, msix + 2);
    /* Function mask while the table is written. */
    ep_wr16(o, msix + 2, (uint16_t)(ctl | 0xC000u));
    o->wr32(entry0 + 0, r->msi_addr);
    o->wr32(entry0 + 4, 0);
    o->wr32(entry0 + 8, 0);                     /* data = iMSI-RX vector 0 */
    o->wr32(entry0 + 12, 0);                    /* unmasked */
    ep_wr16(o, msix + 2, (uint16_t)((ctl & ~0x4000u) | 0x8000u));
    ep_wr16(o, PCI_COMMAND, (uint16_t)(ep_rd16(o, PCI_COMMAND) | CMD_INTX_DISABLE));

    /* The register BAR is the 4 KB memory BAR (BAR2 on the RTL8168). */
    uintptr_t regs = 0;
    for (int b = 0; b < 6; b++) {
        if (r->bar_cpu[b] != 0 && !r->bar_is_io[b] && r->bar_size[b] == 0x1000) {
            regs = (uintptr_t)r->bar_cpu[b];
        }
    }
    if (regs == 0 || (r->ep_id & 0xFFFFu) != 0x10ECu) {
        return TEGRA_PCIE_ERR_IRQ;
    }

    /* TxPoll.FSWInt does not latch SWInt on this RTL8168 (rev 0x15) while
     * the MAC is idle (measured 2026-11-30); the chip timer does: arm
     * TimeInt0, restart TCTR, and PCSTimeout fires. Both are enabled. */
    uint32_t before = __atomic_load_n(&g_msi_count, __ATOMIC_RELAXED);
    o->wr16(regs + RTL_INTR_STATUS, 0xFFFFu);
    o->wr16(regs + RTL_INTR_MASK, RTL_SWINT | RTL_PCS_TIMEOUT);
    uint64_t t0 = o->now_us();
    o->wr32(regs + RTL_TIMEINT0, 0x100u);
    o->wr32(regs + RTL_TCTR, 0);
    o->wr8(regs + RTL_TXPOLL, RTL_FSWINT);
    uint32_t waited = 0;
    while (__atomic_load_n(&g_msi_count, __ATOMIC_RELAXED) == before && waited < 100000u) {
        o->udelay(10);
        waited += 10;
    }
    uint64_t t1 = o->now_us();
    o->wr16(regs + RTL_INTR_MASK, 0);
    o->wr32(regs + RTL_TIMEINT0, 0);
    o->wr16(regs + RTL_INTR_STATUS, RTL_SWINT | RTL_PCS_TIMEOUT);
    r->irq_count = __atomic_load_n(&g_msi_count, __ATOMIC_RELAXED) - before;
    r->irq_wait_us = (uint32_t)(t1 - t0);
    if (r->irq_count == 0) {
        return TEGRA_PCIE_ERR_IRQ;
    }
    c8_irq_burst(o, r, regs);
    return r->irq_burst_ok == r->irq_burst_n ? TEGRA_PCIE_OK : TEGRA_PCIE_ERR_IRQ;
}

/* ------------------------------------------------------------------ */
/* Cold run                                                              */
/* ------------------------------------------------------------------ */
static int c8_fail(struct tegra_pcie_c8_result *r, int rc, int bpmp_rc)
{
    r->rc = rc;
    r->bpmp_rc = bpmp_rc;
    WARN("pcie-c8: cold bring-up stopped at %s: %s (rc=%d, bpmp=%d)",
         tegra_pcie_c8_step_name(r->step), tegra_pcie_strerror(rc), rc, bpmp_rc);
    return rc;
}

/* Drive the DT vpcie3v3 supply on (Linux: regulator_enable on the
 * fixed regulator, then T_PVPERL = 100 ms before PERST# may be
 * released). Records whether the GPIO already drove it on. */
int tegra_pcie_c8_vpcie3v3_enable(const struct tegra_pcie_c8_ops *o,
                                  const struct tegra_pcie_c8_dt *dt,
                                  struct tegra_pcie_c8_result *r)
{
    if (o == NULL || dt == NULL || r == NULL || dt->vreg_gpio_base == 0) {
        return TEGRA_PCIE_ERR_SUPPLY;
    }
    struct tegra_pcie_c8_gpio_state st = { 0 };
    if (o->gpio_read(dt->vreg_gpio_base, &st) == 0 && st.valid) {
        bool high = (st.output_value & 1u) != 0;
        bool out = (st.enable_config & 3u) == 3u && !(st.output_control & 1u);
        r->supply_was_on = out && (dt->vreg_active_high ? high : !high);
    }
    if (o->gpio_drive(dt->vreg_gpio_base, dt->vreg_active_high) != 0) {
        return TEGRA_PCIE_ERR_SUPPLY;
    }
    r->supply_driven = true;
    uint32_t settle = C8_T_PVPERL_US;
    if (dt->vreg_startup_delay_us > settle) {
        settle = dt->vreg_startup_delay_us;
    }
    o->udelay(settle);
    return TEGRA_PCIE_OK;
}

static void p2u_power_on(const struct tegra_pcie_c8_ops *o, uintptr_t b)
{
    /* tegra_p2u_power_on + tegra_p2u_calibrate (T234: one_dir_search) */
    o->wr32(b + P2U_PERIODIC_EQ_CTRL_GEN3,
            (o->rd32(b + P2U_PERIODIC_EQ_CTRL_GEN3) & ~1u) | 2u);
    o->wr32(b + P2U_PERIODIC_EQ_CTRL_GEN4, o->rd32(b + P2U_PERIODIC_EQ_CTRL_GEN4) | 2u);
    o->wr32(b + P2U_RX_DEBOUNCE_TIME,
            (o->rd32(b + P2U_RX_DEBOUNCE_TIME) & ~0xFFFFu) | 160u);
    o->wr32(b + P2U_DIR_SEARCH_CTRL,
            o->rd32(b + P2U_DIR_SEARCH_CTRL) & ~P2U_GEN4_FINE_GRAIN_SEARCH_TWICE);
    o->wr32(b + P2U_CONTROL_CMN,
            o->rd32(b + P2U_CONTROL_CMN) | P2U_CMN_ENABLE_L2_EXIT_RATE_CHANGE);
}

/* Steps up to the core-reset release + DBI setup: everything before
 * PERST#. */
static int c8_power_and_configure(const struct tegra_pcie_c8_ops *o,
                                  const struct tegra_pcie_c8_cfg *c,
                                  struct tegra_pcie_c8_result *r,
                                  struct tegra_pcie_c8_dt *dt)
{
    int brc;

    __atomic_store_n(&g_quiesced, 0, __ATOMIC_RELEASE);   /* #25 C2: powering again */
    r->ts_hook = o->counter();
    r->counter_hz = o->counter_hz();
    r->step = C8_STEP_BPMP;
    if (!o->bpmp_ready()) {
        return c8_fail(r, TEGRA_PCIE_ERR_BPMP, -1);
    }
    int dtrc = o->dt_read(dt);
    if (c->enable_vpcie3v3 && (dtrc != 0 || dt->vreg_gpio_base == 0)) {
        r->step = C8_STEP_SUPPLY;
        return c8_fail(r, TEGRA_PCIE_ERR_SUPPLY, dtrc);
    }
    uint32_t lanes = (dt->num_lanes >= 1 && dt->num_lanes <= 16) ? dt->num_lanes : 2;
    uint32_t speed = (dt->max_link_speed >= 1 && dt->max_link_speed <= 4) ? dt->max_link_speed : 3;

    /* As found (BPMP queries only, no C8 MMIO). */
    r->asfound_pg = -1;
    r->asfound_clk = -1;
    (void)o->pg_get(&r->asfound_pg);
    (void)o->clk_is_enabled(&r->asfound_clk);
    if (dt->vreg_gpio_base != 0) {
        struct tegra_pcie_c8_gpio_state st = { 0 };
        if (o->gpio_read(dt->vreg_gpio_base, &st) == 0 && st.valid) {
            r->asfound_gpio = st;
        }
    }
    INFO("pcie-c8: as found: PCIEX4CA pg=%d core clk=%d vpcie3v3 gpio "
         "cfg=0x%x ctl=0x%x out=0x%x in=0x%x",
         r->asfound_pg, r->asfound_clk, (unsigned)r->asfound_gpio.enable_config,
         (unsigned)r->asfound_gpio.output_control, (unsigned)r->asfound_gpio.output_value,
         (unsigned)r->asfound_gpio.input);

    r->step = C8_STEP_PG;
    brc = o->pg_set(true);
    if (brc != 0) {
        return c8_fail(r, TEGRA_PCIE_ERR_BPMP, brc);
    }
    r->step = C8_STEP_UPHY;
    brc = o->uphy_set(true);
    if (brc != 0) {
        return c8_fail(r, TEGRA_PCIE_ERR_BPMP, brc);
    }

    r->step = C8_STEP_SUPPLY;
    if (c->enable_vpcie3v3) {
        brc = tegra_pcie_c8_vpcie3v3_enable(o, dt, r);
        if (brc != TEGRA_PCIE_OK) {
            return c8_fail(r, brc, 0);
        }
    }

    r->step = C8_STEP_CLK;
    brc = o->clk_set(true);
    if (brc != 0) {
        return c8_fail(r, TEGRA_PCIE_ERR_BPMP, brc);
    }
    r->step = C8_STEP_APB_RST;
    brc = o->rst_apb(false);
    if (brc != 0) {
        return c8_fail(r, TEGRA_PCIE_ERR_BPMP, brc);
    }

    /* APPL is reachable from here. tegra_pcie_config_controller order. */
    r->step = C8_STEP_APPL;
    appl_write_rmw(o, APPL_CTRL, CTRL_HW_HOT_RST_MODE_MASK,
             CTRL_HW_HOT_RST_MODE_IMDT | CTRL_HW_HOT_RST_EN);
    p2u_power_on(o, C8_P2U0);
    p2u_power_on(o, C8_P2U1);
    appl_write(o, APPL_CFG_BASE_ADDR, (uint32_t)C8_DBI & 0xFFFFF000u);
    appl_write(o, APPL_DM_TYPE, DM_TYPE_RP);
    appl_write(o, APPL_CFG_SLCG_OVERRIDE, 0);
    appl_write_rmw(o, APPL_CTRL, 0, CTRL_SYS_PRE_DET_STATE);
    appl_write_rmw(o, APPL_CFG_MISC, 0, CFG_MISC_ARCACHE_VAL);
    r->pinmux_before = appl_read(o, APPL_PINMUX);
    if (c->clear_refclk_override) {
        /* edk2 (and Linux on the way down) set CLK_OUTPUT_IN_OVERRIDE_EN
         * with the override value 0: REFCLK to the slot stays cut until
         * the enable is cleared. Linux's running value has both clear. */
        uint32_t pinmux = appl_read(o, APPL_PINMUX);
        pinmux &= ~APPL_PINMUX_CLK_OUTPUT_IN_OVERRIDE_EN;
        pinmux &= ~APPL_PINMUX_CLK_OUTPUT_IN_OVERRIDE;
        appl_write(o, APPL_PINMUX, pinmux);
    }
    /* !supports_clkreq: hold CLKREQ# asserted from the RP side. */
    appl_write_rmw(o, APPL_PINMUX, APPL_PINMUX_CLKREQ_OVERRIDE | APPL_PINMUX_CLKREQ_DEFAULT_VALUE,
             APPL_PINMUX_CLKREQ_OVERRIDE_EN);
    appl_write(o, APPL_CFG_IATU_DMA_BASE_ADDR, (uint32_t)C8_ATU & 0xFFFC0000u);
    r->pinmux_after = appl_read(o, APPL_PINMUX);

    r->step = C8_STEP_CORE_RST;
    brc = o->rst_core(false);
    if (brc != 0) {
        return c8_fail(r, TEGRA_PCIE_ERR_BPMP, brc);
    }
    r->ts_powered = o->counter();
    g_ops = o;
    g_cfg_bdf = 0xFFFFFFFFu;
    __atomic_store_n(&g_powered, 1, __ATOMIC_RELEASE);

    r->step = C8_STEP_DBI;
    r->rc_id = dbi_read(o, PCI_ID);
    g_pcie_cap = dbi_find_cap(o, CAP_ID_EXP);
    if (g_pcie_cap == 0) {
        g_pcie_cap = 0x70;
    }
    r->msi_addr = o->msi_target();
    g_msi_addr = r->msi_addr;
    c8_dbi_setup(o, lanes, speed, r->msi_addr);
    uint64_t got = 0;
    brc = o->clk_set_rate(C8_CORE_CLK_HZ, &got);
    r->core_clk_hz = got;
    if (brc != 0) {
        return c8_fail(r, TEGRA_PCIE_ERR_BPMP, brc);
    }
    c8_enable_interrupts(o);
    return TEGRA_PCIE_OK;
}

/* "<stage>=<s>" for each boot stage, seconds on the generic counter
 * (from SoC reset); "-" when a stamp was not recorded on this boot. */
static void ts_fmt(char *buf, size_t len, uint64_t c, uint64_t hz)
{
    if (hz == 0 || c <= 1) {
        uart_snprintf(buf, len, "-");
        return;
    }
    uint64_t ms = c / (hz / 1000u);
    uart_snprintf(buf, len, "%llu.%03llu", (unsigned long long)(ms / 1000u),
                  (unsigned long long)(ms % 1000u));
}

bool tegra_pcie_c8_format_timeline(char *buf, size_t len,
                                   const struct tegra_pcie_c8_result *r)
{
    char a[16], b[16], k[16], h[16], p[16], q[16], l[16];
    uint64_t hz = r->counter_hz;
    if (hz < 1000u || buf == NULL || len == 0) {
        return false;
    }
    ts_fmt(a, sizeof(a), slmos_ts_efi_entry, hz);
    ts_fmt(b, sizeof(b), slmos_ts_efi_exit, hz);
    ts_fmt(k, sizeof(k), slmos_ts_kernel_entry, hz);
    ts_fmt(h, sizeof(h), r->ts_hook, hz);
    ts_fmt(p, sizeof(p), r->ts_powered, hz);
    ts_fmt(q, sizeof(q), r->ts_perst, hz);
    ts_fmt(l, sizeof(l), r->ts_l0, hz);
    uart_snprintf(buf, len, "timeline s: efi_entry=%s efi_exit=%s kernel_entry=%s c8_start=%s "
                  "c8_powered=%s perst_deassert=%s l0=%s", a, b, k, h, p, q, l);
    return true;
}

void tegra_pcie_c8_print_timeline(const struct tegra_pcie_c8_result *r)
{
    char line[224];
    if (tegra_pcie_c8_format_timeline(line, sizeof(line), r)) {
        INFO("pcie-c8: %s", line);
    }
}

static int c8_link_up(const struct tegra_pcie_c8_ops *o, const struct tegra_pcie_c8_cfg *c,
                      struct tegra_pcie_c8_result *r)
{
    r->step = C8_STEP_LINK;
    int rc = c8_train(o, c->link_timeout_ms, r);
    if (rc != TEGRA_PCIE_OK) {
        /* Linux's retry: LTSSM in L0 but the DLL never came up -> DLF. */
        uint32_t ls = appl_read(o, APPL_LINK_STATUS);
        if (r->ltssm == LTSSM_L0 && !(ls & LINK_STATUS_RDLH_LINK_UP)) {
            INFO("pcie-c8: link in L0 but DLL down; retrying with DLF exchange off");
            appl_write_rmw(o, APPL_CTRL, CTRL_LTSSM_EN, 0);
            (void)o->rst_core(true);
            (void)o->rst_core(false);
            uint32_t dlf = dbi_find_ext_cap(o, EXT_ID_DLF);
            if (dlf != 0) {
                dbi_write_rmw(o, dlf + DLF_CAP, DLF_EXCHANGE_ENABLE, 0);
            }
            c8_dbi_setup(o, 2, 3, r->msi_addr);
            rc = c8_train(o, c->link_timeout_ms, r);
        }
    }
    r->appl_debug = appl_read(o, APPL_DEBUG);
    r->appl_link_status = appl_read(o, APPL_LINK_STATUS);
    if (rc != TEGRA_PCIE_OK) {
        return c8_fail(r, rc, 0);
    }
    __atomic_store_n(&g_link_up, 1, __ATOMIC_RELEASE);
    tegra_pcie_c8_print_timeline(r);
    uint64_t ms = (r->t_l0_us - r->t_perst_release_us) / 1000u;
    uint64_t t = r->t_l0_us;
    INFO("pcie-c8: link up: LTSSM 0x%02x Gen%u x%u, %llu ms after PERST# release, "
         "t=%llu.%06llu s",
         (unsigned)r->ltssm, (unsigned)(r->lnksta & LNKSTA_CLS),
         (unsigned)((r->lnksta & LNKSTA_NLW) >> 4), (unsigned long long)ms,
         (unsigned long long)(t / 1000000u), (unsigned long long)(t % 1000000u));
    return TEGRA_PCIE_OK;
}

int tegra_pcie_c8_cold_run_ops(const struct tegra_pcie_c8_ops *ops,
                               const struct tegra_pcie_c8_cfg *cfg,
                               struct tegra_pcie_c8_result *result)
{
    struct tegra_pcie_c8_cfg c = cfg != NULL ? *cfg : tegra_pcie_c8_default_cfg();
    struct tegra_pcie_c8_result r = { .ran = true };
    if (ops == NULL) {
        r.rc = TEGRA_PCIE_ERR_ARG;
        if (result != NULL) {
            *result = r;
        }
        return TEGRA_PCIE_ERR_ARG;
    }
    if (__atomic_exchange_n(&g_busy, 1, __ATOMIC_ACQ_REL) != 0) {
        r.rc = TEGRA_PCIE_ERR_BUSY;
        if (result != NULL) {
            *result = r;
        }
        return TEGRA_PCIE_ERR_BUSY;
    }

    /* One run per power-on: a re-run starts from tegra_pcie_c8_power_off()
     * so this sequence never touches a block it did not just power. */
    if (tegra_pcie_c8_is_powered()) {
        r.rc = TEGRA_PCIE_ERR_ALREADY;
        if (result != NULL) {
            *result = r;
        }
        __atomic_store_n(&g_busy, 0, __ATOMIC_RELEASE);
        return TEGRA_PCIE_ERR_ALREADY;
    }

    struct tegra_pcie_c8_dt dt = { 0 };
    int rc = c8_power_and_configure(ops, &c, &r, &dt);
    if (rc == TEGRA_PCIE_OK) {
        rc = c8_link_up(ops, &c, &r);
    }
    if (rc == TEGRA_PCIE_OK && c.enumerate) {
        r.step = C8_STEP_ENUM;
        rc = c8_enumerate(ops, &r);
        if (rc == TEGRA_PCIE_OK) {
            rc = c8_common_clock(ops);
            if (rc != TEGRA_PCIE_OK) {
                __atomic_store_n(&g_link_up, 0, __ATOMIC_RELEASE);
            }
        }
        if (rc == TEGRA_PCIE_OK) {
            c8_post_link_clear(ops);
            if (ops->intr_attach() != 0) {
                WARN("pcie-c8: intr SPI handler not attached; AER root errors not reported");
            }
        }
        if (rc != TEGRA_PCIE_OK) {
            c8_fail(&r, rc, 0);
        } else {
            INFO("pcie-c8: bus 1 dev 0: %04x:%04x, BAR2 0x%llx, BAR4 0x%llx, I/O 0x%llx",
                 (unsigned)(r.ep_id & 0xFFFFu), (unsigned)(r.ep_id >> 16),
                 (unsigned long long)r.bar_cpu[2], (unsigned long long)r.bar_cpu[4],
                 (unsigned long long)r.bar_cpu[0]);
        }
    }
    if (rc == TEGRA_PCIE_OK && c.enumerate && c.irq_test) {
        r.step = C8_STEP_IRQ;
        r.irq_rc = c8_irq_selftest(ops, &r);
        if (r.irq_rc != TEGRA_PCIE_OK) {
            rc = c8_fail(&r, r.irq_rc, 0);
        } else {
            INFO("pcie-c8: MSI-X vector 0 -> iMSI-RX -> SPI: %u/%u delivered; "
                 "event-to-handler ns min %u median %u p99 %u max %u",
                 (unsigned)r.irq_burst_ok, (unsigned)r.irq_burst_n,
                 (unsigned)r.irq_lat_min_ns, (unsigned)r.irq_lat_med_ns,
                 (unsigned)r.irq_lat_p99_ns, (unsigned)r.irq_lat_max_ns);
        }
    }
    if (rc == TEGRA_PCIE_OK) {
        r.step = C8_STEP_DONE;
        /* #25 C2: the endpoint becomes usable, and a new generation
         * starts, only once enumeration and the MSI-X self-test actually
         * ran and passed (an endpoint driver re-opens after them, never in
         * between). `c8 up noenum` / `noirq` leave it unusable. */
        if (c.enumerate && c.irq_test) {
            __atomic_store_n(&g_ready, 1, __ATOMIC_SEQ_CST);
            __atomic_add_fetch(&g_generation, 1, __ATOMIC_ACQ_REL);
        }
    }
    r.rc = rc;
    g_last = r;
    if (result != NULL) {
        *result = r;
    }
    __atomic_store_n(&g_busy, 0, __ATOMIC_RELEASE);
    return rc;
}

int tegra_pcie_c8_cold_run(const struct tegra_pcie_c8_cfg *cfg)
{
    return tegra_pcie_c8_cold_run_ops(&tegra_pcie_c8_real_ops, cfg, NULL);
}

int tegra_pcie_c8_power_off(bool supply_off)
{
    return tegra_pcie_c8_power_off_ops(&tegra_pcie_c8_real_ops, supply_off);
}

int tegra_pcie_c8_boot_hook_ops(const struct tegra_pcie_c8_ops *ops, int bpmp_rc,
                                bool uefi_boot)
{
    if (bpmp_rc != 0 || !uefi_boot) {
        return TEGRA_PCIE_C8_HOOK_SKIPPED;
    }
    return tegra_pcie_c8_cold_run_ops(ops, NULL, NULL);
}

int tegra_pcie_c8_boot_hook(int bpmp_rc)
{
    return tegra_pcie_c8_boot_hook_ops(&tegra_pcie_c8_real_ops, bpmp_rc,
                                       boot_source_is_uefi());
}

/* ------------------------------------------------------------------ */
/* Legacy wrappers (pcietrain)                                           */
/* ------------------------------------------------------------------ */
static struct tegra_pcie_c8_result g_legacy;

int pcie_tegra_host_init(void)
{
    struct tegra_pcie_c8_cfg c = tegra_pcie_c8_default_cfg();
    struct tegra_pcie_c8_dt dt = { 0 };
    if (__atomic_exchange_n(&g_busy, 1, __ATOMIC_ACQ_REL) != 0) {
        return TEGRA_PCIE_ERR_BUSY;
    }
    g_legacy = (struct tegra_pcie_c8_result){ .ran = true };
    if (tegra_pcie_c8_is_powered() &&
        c8_power_down(&tegra_pcie_c8_real_ops, true, false, 0) != TEGRA_PCIE_OK) {
        __atomic_store_n(&g_busy, 0, __ATOMIC_RELEASE);
        return TEGRA_PCIE_ERR_BUSY;   /* an endpoint driver is inside a BAR access */
    }
    int rc = c8_power_and_configure(&tegra_pcie_c8_real_ops, &c, &g_legacy, &dt);
    __atomic_store_n(&g_busy, 0, __ATOMIC_RELEASE);
    return rc;
}

/* Set only by test_pcie_tegra_cold.c: pcie_tegra_start_link finds C8 as
 * another CPU's `c8 off` leaves it when that ends just before start_link
 * gets g_busy (#1875). */
static bool g_test_off_before_start_link;

void tegra_pcie_c8_test_off_before_start_link(bool on)
{
    g_test_off_before_start_link = on;
}

int pcie_tegra_start_link(uint32_t timeout_ms, uint32_t *ltssm_out)
{
    if (__atomic_exchange_n(&g_busy, 1, __ATOMIC_ACQ_REL) != 0) {
        return TEGRA_PCIE_ERR_BUSY;
    }
    if (g_test_off_before_start_link) {
        __atomic_store_n(&g_ready, 0, __ATOMIC_SEQ_CST);
        __atomic_store_n(&g_link_up, 0, __ATOMIC_SEQ_CST);
        __atomic_store_n(&g_powered, 0, __ATOMIC_SEQ_CST);
    }
    /* Only under g_busy, which every power transition holds: a check made
     * before it can be stale, and MMIO on an unpowered C8 stops the board
     * in EL3 (#1875). */
    if (!tegra_pcie_c8_is_powered()) {
        __atomic_store_n(&g_busy, 0, __ATOMIC_RELEASE);
        return TEGRA_PCIE_ERR_NOT_POWERED;
    }
    struct tegra_pcie_c8_cfg c = tegra_pcie_c8_default_cfg();
    c.link_timeout_ms = timeout_ms;
    /* #25 C2: retrain only with no BAR user inside. The endpoint stays
     * unusable afterwards (no enumeration here): a cold run makes it
     * ready again. */
    if (c8_access_revoke(g_ops, false) != TEGRA_PCIE_OK) {
        __atomic_store_n(&g_busy, 0, __ATOMIC_RELEASE);
        return TEGRA_PCIE_ERR_BUSY;
    }
    int rc = c8_link_up(g_ops, &c, &g_legacy);
    if (ltssm_out != NULL) {
        *ltssm_out = g_legacy.ltssm;
    }
    __atomic_store_n(&g_busy, 0, __ATOMIC_RELEASE);
    return rc;
}

int pcie_tegra_probe_endpoint(uint32_t *vid_did_out)
{
    if (g_ops == NULL || !tegra_pcie_c8_powered_begin()) {
        return TEGRA_PCIE_ERR_NOT_POWERED;
    }
    if (!tegra_pcie_c8_link_is_up()) {
        tegra_pcie_c8_access_end();
        return TEGRA_PCIE_ERR_NO_LINK;
    }
    uint32_t id = ep_rd(g_ops, PCI_ID);
    tegra_pcie_c8_access_end();
    if (vid_did_out != NULL) {
        *vid_did_out = id;
    }
    return (id == 0xFFFFFFFFu || id == 0) ? TEGRA_PCIE_ERR_NO_DEVICE : TEGRA_PCIE_OK;
}

int pcie_tegra_read_snapshot(struct pcie_tegra_snapshot *out)
{
    if (out == NULL) {
        return TEGRA_PCIE_ERR_ARG;
    }
    *out = (struct pcie_tegra_snapshot){ 0 };
    if (g_ops == NULL || !tegra_pcie_c8_powered_begin()) {
        return TEGRA_PCIE_ERR_NOT_POWERED;
    }
    out->powered = true;
    out->appl_ctrl = appl_read(g_ops, APPL_CTRL);
    out->appl_debug = appl_read(g_ops, APPL_DEBUG);
    out->appl_pinmux = appl_read(g_ops, APPL_PINMUX);
    out->appl_link_status = appl_read(g_ops, APPL_LINK_STATUS);
    out->ltssm_state = (out->appl_debug & DEBUG_LTSSM_MASK) >> DEBUG_LTSSM_SHIFT;
    out->ltssm_en = (out->appl_ctrl & CTRL_LTSSM_EN) != 0;
    out->dbi_bus0_vid_did = dbi_read(g_ops, PCI_ID);
    tegra_pcie_c8_access_end();
    uint32_t v = out->dbi_bus0_vid_did & 0xFFFFu;
    out->rc_alive = v != 0xFFFFu && v != 0;
    return TEGRA_PCIE_OK;
}

/* Caller holds a powered bracket (tegra_pcie_c8_powered_begin). */
static int c8_read32_locked(enum tegra_pcie_c8_region region, uint32_t off, uint32_t *val_out)
{
    off &= ~3u;
    switch (region) {
    case C8_REGION_APPL:
        if (off >= 0x20000u) {
            return TEGRA_PCIE_ERR_ARG;
        }
        *val_out = appl_read(g_ops, off);
        return TEGRA_PCIE_OK;
    case C8_REGION_DBI:
        if (off >= 0x1000u) {
            return TEGRA_PCIE_ERR_ARG;
        }
        *val_out = dbi_read(g_ops, off);
        return TEGRA_PCIE_OK;
    case C8_REGION_ATU:
        if (off >= 0x2000u) {
            return TEGRA_PCIE_ERR_ARG;
        }
        *val_out = g_ops->rd32(C8_ATU + off);
        return TEGRA_PCIE_OK;
    case C8_REGION_EP_CFG:
        if (off >= 0x1000u) {
            return TEGRA_PCIE_ERR_ARG;
        }
        if (!tegra_pcie_c8_link_is_up()) {
            return TEGRA_PCIE_ERR_NO_LINK;
        }
        *val_out = ep_rd(g_ops, off);
        return TEGRA_PCIE_OK;
    default:
        return TEGRA_PCIE_ERR_ARG;
    }
}

int tegra_pcie_c8_read32(enum tegra_pcie_c8_region region, uint32_t off, uint32_t *val_out)
{
    if (val_out == NULL) {
        return TEGRA_PCIE_ERR_ARG;
    }
    if (g_ops == NULL || !tegra_pcie_c8_powered_begin()) {
        return TEGRA_PCIE_ERR_NOT_POWERED;
    }
    int rc = c8_read32_locked(region, off, val_out);
    tegra_pcie_c8_access_end();
    return rc;
}

/* ------------------------------------------------------------------ */
/* DT parsing (firmware DTB)                                            */
/* ------------------------------------------------------------------ */
static uint32_t be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static size_t c8_strlen(const char *s, size_t max)
{
    size_t n = 0;
    while (n < max && s[n] != '\0') {
        n++;
    }
    return n;
}

static bool c8_prefix(const char *s, const char *pfx)
{
    while (*pfx != '\0') {
        if (*s++ != *pfx++) {
            return false;
        }
    }
    return true;
}

static void c8_copy(char *dst, size_t len, const char *src, size_t src_max)
{
    size_t n = c8_strlen(src, src_max);
    if (n >= len) {
        n = len - 1;
    }
    for (size_t i = 0; i < n; i++) {
        dst[i] = src[i];
    }
    dst[n] = '\0';
}

/* Walk the struct block; find a node by phandle (want_phandle != 0) or
 * by name prefix. *off_out = node offset for fdt_get_property. */
static bool c8_fdt_find(const struct fdt_handle *h, uint32_t want_phandle,
                        const char *name_prefix, uint32_t *off_out,
                        const char **name_out)
{
    const uint8_t *s = h->blob + h->off_struct;
    const char *strs = (const char *)(h->blob + h->off_strings);
    uint32_t off = 0, end = h->size_struct;
    uint32_t stack_off[16];
    const char *stack_name[16];
    int depth = -1;

    while (off + 4 <= end) {
        uint32_t tok = be32(s + off);
        uint32_t tok_off = off;
        off += 4;
        if (tok == 1) {                                      /* BEGIN_NODE */
            const char *nm = (const char *)(s + off);
            size_t n = c8_strlen(nm, end - off);
            off += (uint32_t)((n + 1 + 3) & ~(size_t)3);
            depth++;
            if (depth < 16) {
                stack_off[depth] = tok_off;
                stack_name[depth] = nm;
            }
            if (name_prefix != NULL && depth < 16 && c8_prefix(nm, name_prefix)) {
                *off_out = tok_off;
                *name_out = nm;
                return true;
            }
        } else if (tok == 2) {                               /* END_NODE */
            depth--;
        } else if (tok == 3) {                               /* PROP */
            if (off + 8 > end) {
                return false;
            }
            uint32_t len = be32(s + off);
            uint32_t nameoff = be32(s + off + 4);
            const uint8_t *data = s + off + 8;
            off += 8 + ((len + 3) & ~3u);
            if (want_phandle != 0 && len == 4 && depth >= 0 && depth < 16 &&
                nameoff < h->size_strings) {
                const char *pn = strs + nameoff;
                if ((c8_prefix(pn, "phandle") && pn[7] == '\0') ||
                    (c8_prefix(pn, "linux,phandle") && pn[13] == '\0')) {
                    if (be32(data) == want_phandle) {
                        *off_out = stack_off[depth];
                        *name_out = stack_name[depth];
                        return true;
                    }
                }
            }
        } else if (tok == 4) {                               /* NOP */
            continue;
        } else {
            break;                                           /* END / bad */
        }
    }
    return false;
}

static bool c8_prop_u32(const struct fdt_handle *h, uint32_t node, const char *name,
                        uint32_t idx, uint32_t *out)
{
    const void *d;
    uint32_t len;
    if (fdt_get_property(h, node, name, &d, &len) != FDT_LIB_OK || len < 4 * (idx + 1)) {
        return false;
    }
    *out = be32((const uint8_t *)d + 4 * idx);
    return true;
}

static bool c8_prop_present(const struct fdt_handle *h, uint32_t node, const char *name)
{
    const void *d;
    uint32_t len;
    return fdt_get_property(h, node, name, &d, &len) == FDT_LIB_OK;
}

static bool c8_prop_str(const struct fdt_handle *h, uint32_t node, const char *name,
                        char *out, size_t outlen)
{
    const void *d;
    uint32_t len;
    if (fdt_get_property(h, node, name, &d, &len) != FDT_LIB_OK || len == 0) {
        return false;
    }
    c8_copy(out, outlen, (const char *)d, len);
    return true;
}

/* AON GPIO ports (gpio-tegra186.c tegra234_aon_ports): name, port, pins. */
static const struct { char name[3]; uint8_t port; uint8_t pins; } k_aon_ports[] = {
    { "AA", 4, 8 }, { "BB", 5, 4 }, { "CC", 2, 8 },
    { "DD", 3, 3 }, { "EE", 0, 8 }, { "GG", 1, 1 },
};

int tegra_pcie_c8_dt_parse(const void *blob, struct tegra_pcie_c8_dt *dt)
{
    struct fdt_handle h;
    uint32_t node = 0, n2 = 0;
    const char *nm = NULL;

    if (dt == NULL) {
        return TEGRA_PCIE_ERR_ARG;
    }
    *dt = (struct tegra_pcie_c8_dt){ .pci_domain = 0xFFFFFFFFu };
    if (blob == NULL || fdt_init(&h, blob) != FDT_LIB_OK) {
        return TEGRA_PCIE_ERR_SUPPLY;
    }
    if (!c8_fdt_find(&h, 0, "pcie@140a0000", &node, &nm)) {
        return TEGRA_PCIE_ERR_SUPPLY;
    }
    dt->found = true;
    (void)c8_prop_u32(&h, node, "vddio-pex-ctl-supply", 0, &dt->vddio_pex_ctl_phandle);
    (void)c8_prop_u32(&h, node, "vpcie3v3-supply", 0, &dt->vpcie3v3_phandle);
    (void)c8_prop_u32(&h, node, "vpcie12v-supply", 0, &dt->vpcie12v_phandle);
    (void)c8_prop_u32(&h, node, "num-lanes", 0, &dt->num_lanes);
    (void)c8_prop_u32(&h, node, "max-link-speed", 0, &dt->max_link_speed);
    (void)c8_prop_u32(&h, node, "linux,pci-domain", 0, &dt->pci_domain);

    if (dt->vddio_pex_ctl_phandle != 0 &&
        c8_fdt_find(&h, dt->vddio_pex_ctl_phandle, NULL, &n2, &nm)) {
        dt->vddio_found = true;
        c8_copy(dt->vddio_node, sizeof(dt->vddio_node), nm, 64);
        (void)c8_prop_str(&h, n2, "compatible", dt->vddio_compat, sizeof(dt->vddio_compat));
        (void)c8_prop_str(&h, n2, "regulator-name", dt->vddio_name, sizeof(dt->vddio_name));
        (void)c8_prop_u32(&h, n2, "regulator-min-microvolt", 0, &dt->vddio_min_uv);
        (void)c8_prop_u32(&h, n2, "regulator-max-microvolt", 0, &dt->vddio_max_uv);
        dt->vddio_always_on = c8_prop_present(&h, n2, "regulator-always-on");
    }

    if (dt->vpcie3v3_phandle == 0 ||
        !c8_fdt_find(&h, dt->vpcie3v3_phandle, NULL, &n2, &nm)) {
        return TEGRA_PCIE_OK;    /* no supply described: nothing to drive */
    }
    dt->vreg_found = true;
    c8_copy(dt->vreg_node, sizeof(dt->vreg_node), nm, 64);
    (void)c8_prop_str(&h, n2, "compatible", dt->vreg_compat, sizeof(dt->vreg_compat));
    (void)c8_prop_str(&h, n2, "regulator-name", dt->vreg_name, sizeof(dt->vreg_name));
    (void)c8_prop_u32(&h, n2, "regulator-min-microvolt", 0, &dt->vreg_min_uv);
    (void)c8_prop_u32(&h, n2, "regulator-max-microvolt", 0, &dt->vreg_max_uv);
    (void)c8_prop_u32(&h, n2, "startup-delay-us", 0, &dt->vreg_startup_delay_us);
    dt->vreg_active_high = c8_prop_present(&h, n2, "enable-active-high");
    dt->vreg_always_on = c8_prop_present(&h, n2, "regulator-always-on");
    dt->vreg_boot_on = c8_prop_present(&h, n2, "regulator-boot-on");
    if (!c8_prop_u32(&h, n2, "gpio", 0, &dt->vreg_gpio_phandle) ||
        !c8_prop_u32(&h, n2, "gpio", 1, &dt->vreg_gpio_pin) ||
        !c8_prop_u32(&h, n2, "gpio", 2, &dt->vreg_gpio_flags)) {
        return TEGRA_PCIE_OK;
    }
    if (dt->vreg_gpio_flags & 1u) {             /* GPIO_ACTIVE_LOW */
        dt->vreg_active_high = !dt->vreg_active_high;
    }

    uint32_t gn = 0;
    char compat[40] = { 0 };
    if (!c8_fdt_find(&h, dt->vreg_gpio_phandle, NULL, &gn, &nm) ||
        !c8_prop_str(&h, gn, "compatible", compat, sizeof(compat))) {
        return TEGRA_PCIE_OK;
    }
    if (!c8_prefix(compat, "nvidia,tegra234-gpio-aon")) {
        return TEGRA_PCIE_OK;                   /* only the AON controller is mapped */
    }
    dt->vreg_gpio_is_aon = true;
    uint32_t pidx = dt->vreg_gpio_pin / 8u, pin = dt->vreg_gpio_pin % 8u;
    if (pidx >= sizeof(k_aon_ports) / sizeof(k_aon_ports[0]) ||
        pin >= k_aon_ports[pidx].pins) {
        return TEGRA_PCIE_OK;
    }
    dt->vreg_gpio_base = C8_AON_GPIO + k_aon_ports[pidx].port * 0x200u + pin * 0x20u;
    /* Linux numbers AON lines across ports in table order. */
    uint32_t line = 0;
    for (uint32_t i = 0; i < pidx; i++) {
        line += k_aon_ports[i].pins;
    }
    dt->vreg_gpio_line = line + pin;
    uart_snprintf(dt->vreg_gpio_label, sizeof(dt->vreg_gpio_label), "P%s.%02u",
                  k_aon_ports[pidx].name, (unsigned)pin);
    return TEGRA_PCIE_OK;
}

int tegra_pcie_c8_supply_state(struct tegra_pcie_c8_dt *dt,
                               struct tegra_pcie_c8_gpio_state *gpio)
{
    const struct tegra_pcie_c8_ops *o = &tegra_pcie_c8_real_ops;
    struct tegra_pcie_c8_dt local;
    struct tegra_pcie_c8_dt *d = dt != NULL ? dt : &local;
    if (o->dt_read(d) != 0) {
        return TEGRA_PCIE_ERR_SUPPLY;
    }
    if (gpio != NULL) {
        *gpio = (struct tegra_pcie_c8_gpio_state){ 0 };
        if (d->vreg_gpio_base == 0 || o->gpio_read(d->vreg_gpio_base, gpio) != 0) {
            return TEGRA_PCIE_ERR_SUPPLY;
        }
    }
    return TEGRA_PCIE_OK;
}

/* ------------------------------------------------------------------ */
/* Evidence dumps                                                        */
/* ------------------------------------------------------------------ */
void tegra_pcie_c8_format_reg(char *buf, size_t len, const char *name,
                              uint64_t addr, uint32_t val)
{
    uart_snprintf(buf, len, "%-36s 0x%08llx 0x%08X", name,
                  (unsigned long long)addr, (unsigned)val);
}

/* One register per powered bracket, emitted outside it: emit may block
 * (a TCP shell's output), and a bracket held across that would make a
 * concurrent power-off time out its drain. False: C8 went unpowered. */
static bool emit_reg(const struct tegra_pcie_c8_ops *o, tegra_pcie_c8_emit_fn emit,
                     void *ctx, const char *name, uintptr_t addr)
{
    if (!tegra_pcie_c8_powered_begin()) {
        return false;
    }
    uint32_t v = o->rd32(addr);
    tegra_pcie_c8_access_end();
    char line[96];
    tegra_pcie_c8_format_reg(line, sizeof(line), name, addr, v);
    emit(ctx, line);
    return true;
}

static const struct { const char *n; uint16_t off; } k_appl_list[] = {
    { "PINMUX", 0x000 }, { "CTRL", 0x004 }, { "INTR_EN_L0_0", 0x008 },
    { "INTR_STATUS_L0", 0x00C }, { "INTR_EN_L1_0_0", 0x01C },
    { "INTR_STATUS_L1_0_0", 0x020 }, { "INTR_STATUS_L1_1", 0x02C },
    { "INTR_STATUS_L1_2", 0x030 }, { "INTR_STATUS_L1_3", 0x034 },
    { "INTR_STATUS_L1_6", 0x03C }, { "INTR_STATUS_L1_7", 0x040 },
    { "INTR_EN_L1_8_0", 0x044 }, { "INTR_STATUS_L1_8_0", 0x04C },
    { "INTR_STATUS_L1_9", 0x054 }, { "INTR_STATUS_L1_10", 0x058 },
    { "INTR_STATUS_L1_11", 0x064 }, { "INTR_STATUS_L1_13", 0x074 },
    { "INTR_STATUS_L1_14", 0x078 }, { "INTR_STATUS_L1_15", 0x07C },
    { "INTR_STATUS_L1_17", 0x088 }, { "INTR_EN_L1_18", 0x090 },
    { "INTR_STATUS_L1_18", 0x094 }, { "MSI_CTRL_1", 0x0AC },
    { "MSI_CTRL_2", 0x0B0 }, { "LEGACY_INTX", 0x0B8 }, { "LTR_MSG_1", 0x0C4 },
    { "LTR_MSG_2", 0x0C8 }, { "LINK_STATUS", 0x0CC }, { "DEBUG", 0x0D0 },
    { "RADM_STATUS", 0x0E4 }, { "DM_TYPE", 0x100 }, { "CFG_BASE_ADDR", 0x104 },
    { "CFG_IATU_DMA_BASE_ADDR", 0x108 }, { "CFG_MISC", 0x110 },
    { "CFG_SLCG_OVERRIDE", 0x114 }, { "CAR_RESET_OVRD", 0x12C },
};

static const struct { const char *n; uint16_t off; } k_dbi_list[] = {
    { "PORT_AFR", 0x70C }, { "PORT_LINK_CONTROL", 0x710 },
    { "PORT_DEBUG0", 0x728 }, { "PORT_DEBUG1", 0x72C }, { "GEN2_CTRL", 0x80C },
    { "MSI_ADDR_LO", 0x820 }, { "MSI_ADDR_HI", 0x824 },
    { "MSI_INTR0_ENABLE", 0x828 }, { "MSI_INTR0_MASK", 0x82C },
    { "MSI_INTR0_STATUS", 0x830 }, { "GEN3_RELATED", 0x890 },
    { "GEN3_EQ_CONTROL", 0x8A8 }, { "MISC_CONTROL_1", 0x8BC },
    { "IATU_VIEWPORT", 0x900 }, { "AMBA_ERROR_RESPONSE", 0x8D0 },
    { "DLF_CAP", 0x2F8 },
};

int tegra_pcie_c8_dump_appl_ops(const struct tegra_pcie_c8_ops *o,
                                tegra_pcie_c8_emit_fn emit, void *ctx)
{
    if (o == NULL || emit == NULL) {
        return TEGRA_PCIE_ERR_ARG;
    }
    if (!tegra_pcie_c8_is_powered()) {
        return TEGRA_PCIE_ERR_NOT_POWERED;
    }
    char name[48];
    for (size_t i = 0; i < sizeof(k_appl_list) / sizeof(k_appl_list[0]); i++) {
        uart_snprintf(name, sizeof(name), "APPL_%s", k_appl_list[i].n);
        if (!emit_reg(o, emit, ctx, name, C8_APPL + k_appl_list[i].off)) {
            return TEGRA_PCIE_ERR_NOT_POWERED;
        }
    }
    return TEGRA_PCIE_OK;
}

int tegra_pcie_c8_dump_dbi_ops(const struct tegra_pcie_c8_ops *o,
                               tegra_pcie_c8_emit_fn emit, void *ctx)
{
    if (o == NULL || emit == NULL) {
        return TEGRA_PCIE_ERR_ARG;
    }
    if (!tegra_pcie_c8_is_powered()) {
        return TEGRA_PCIE_ERR_NOT_POWERED;
    }
    char name[48];
    for (uint32_t off = 0; off < 0x100; off += 4) {
        uart_snprintf(name, sizeof(name), "DBI_HDR_%03X", (unsigned)off);
        if (!emit_reg(o, emit, ctx, name, C8_DBI + off)) {
            return TEGRA_PCIE_ERR_NOT_POWERED;
        }
    }
    for (uint32_t off = 0x70; off < 0x70 + 0x3C; off += 4) {
        uart_snprintf(name, sizeof(name), "DBI_PCIECAP_%03X", (unsigned)off);
        if (!emit_reg(o, emit, ctx, name, C8_DBI + off)) {
            return TEGRA_PCIE_ERR_NOT_POWERED;
        }
    }
    for (size_t i = 0; i < sizeof(k_dbi_list) / sizeof(k_dbi_list[0]); i++) {
        uart_snprintf(name, sizeof(name), "DBI_%s", k_dbi_list[i].n);
        if (!emit_reg(o, emit, ctx, name, C8_DBI + k_dbi_list[i].off)) {
            return TEGRA_PCIE_ERR_NOT_POWERED;
        }
    }
    return TEGRA_PCIE_OK;
}

int tegra_pcie_c8_dump_iatu_ops(const struct tegra_pcie_c8_ops *o,
                                tegra_pcie_c8_emit_fn emit, void *ctx)
{
    static const struct { const char *n; uint8_t off; } regs[] = {
        { "CTRL1", 0x00 }, { "CTRL2", 0x04 }, { "LBAR", 0x08 }, { "UBAR", 0x0C },
        { "LIMIT", 0x10 }, { "LTAR", 0x14 }, { "UTAR", 0x18 }, { "ULIMIT", 0x20 },
    };
    if (o == NULL || emit == NULL) {
        return TEGRA_PCIE_ERR_ARG;
    }
    if (!tegra_pcie_c8_is_powered()) {
        return TEGRA_PCIE_ERR_NOT_POWERED;
    }
    char name[48];
    for (int dir = 0; dir < 2; dir++) {
        int n = dir == 0 ? 8 : 2;
        for (int i = 0; i < n; i++) {
            uintptr_t base = C8_ATU + (uintptr_t)i * ATU_STRIDE + (dir == 0 ? 0 : ATU_IB);
            for (size_t k = 0; k < sizeof(regs) / sizeof(regs[0]); k++) {
                uart_snprintf(name, sizeof(name), "IATU_%s%d_%s", dir == 0 ? "OB" : "IB",
                              i, regs[k].n);
                if (!emit_reg(o, emit, ctx, name, base + regs[k].off)) {
                    return TEGRA_PCIE_ERR_NOT_POWERED;
                }
            }
        }
    }
    return TEGRA_PCIE_OK;
}

int tegra_pcie_c8_dump_cfg_ops(const struct tegra_pcie_c8_ops *o, bool ep,
                               tegra_pcie_c8_emit_fn emit, void *ctx)
{
    if (o == NULL || emit == NULL) {
        return TEGRA_PCIE_ERR_ARG;
    }
    if (!tegra_pcie_c8_is_powered()) {
        return TEGRA_PCIE_ERR_NOT_POWERED;
    }
    if (ep && !tegra_pcie_c8_link_is_up()) {
        return TEGRA_PCIE_ERR_NO_LINK;
    }
    char line[80];
    for (uint32_t row = 0; row < 0x1000; row += 16) {
        uint32_t w[4];
        /* One row per bracket; emit outside it (see emit_reg). */
        if (!tegra_pcie_c8_powered_begin()) {
            return TEGRA_PCIE_ERR_NOT_POWERED;
        }
        if (ep && !tegra_pcie_c8_link_is_up()) {
            tegra_pcie_c8_access_end();
            return TEGRA_PCIE_ERR_NO_LINK;
        }
        for (uint32_t k = 0; k < 4; k++) {
            w[k] = ep ? ep_rd(o, row + 4 * k) : o->rd32(C8_DBI + row + 4 * k);
        }
        tegra_pcie_c8_access_end();
        size_t p = (size_t)uart_snprintf(line, sizeof(line), "%02x:", (unsigned)row);
        for (uint32_t b = 0; b < 16 && p + 4 < sizeof(line); b++) {
            uint32_t byte = (w[b / 4] >> (8 * (b % 4))) & 0xFFu;
            p += (size_t)uart_snprintf(line + p, sizeof(line) - p, " %02x", (unsigned)byte);
        }
        emit(ctx, line);
    }
    return TEGRA_PCIE_OK;
}

uint32_t tegra_pcie_c8_msi_addr(void)
{
    return tegra_pcie_c8_is_powered() ? g_msi_addr : 0;
}

/* dt_supplies.txt in the layout of linux_regs.sh's DT section: the DT
 * properties SLM-OS parsed from the firmware DTB, then the supply state
 * SLM-OS reads back (the vpcie3v3 GPIO). */
static void emit_u32_prop(tegra_pcie_c8_emit_fn emit, void *ctx, const char *name,
                          bool present, uint32_t v)
{
    char line[96];
    if (present) {
        uart_snprintf(line, sizeof(line), "%s:  %08x", name, (unsigned)v);
    } else {
        uart_snprintf(line, sizeof(line), "%s: absent", name);
    }
    emit(ctx, line);
}

int tegra_pcie_c8_dump_dt_supplies(const struct tegra_pcie_c8_dt *dt,
                                   const struct tegra_pcie_c8_gpio_state *g,
                                   tegra_pcie_c8_emit_fn emit, void *ctx)
{
    char line[128];
    if (dt == NULL || emit == NULL) {
        return TEGRA_PCIE_ERR_ARG;
    }
    emit_u32_prop(emit, ctx, "vddio-pex-ctl-supply", dt->vddio_pex_ctl_phandle != 0,
                  dt->vddio_pex_ctl_phandle);
    emit_u32_prop(emit, ctx, "vpcie3v3-supply", dt->vpcie3v3_phandle != 0, dt->vpcie3v3_phandle);
    emit_u32_prop(emit, ctx, "vpcie12v-supply", dt->vpcie12v_phandle != 0, dt->vpcie12v_phandle);
    emit_u32_prop(emit, ctx, "num-lanes", dt->num_lanes != 0, dt->num_lanes);
    emit_u32_prop(emit, ctx, "max-link-speed", dt->max_link_speed != 0, dt->max_link_speed);
    emit_u32_prop(emit, ctx, "linux,pci-domain", dt->pci_domain != 0xFFFFFFFFu, dt->pci_domain);

    if (dt->vddio_found) {
        uart_snprintf(line, sizeof(line), "== %s", dt->vddio_node);
        emit(ctx, line);
        uart_snprintf(line, sizeof(line), "compatible: %s ", dt->vddio_compat);
        emit(ctx, line);
        uart_snprintf(line, sizeof(line), "regulator-name: %s ", dt->vddio_name);
        emit(ctx, line);
        emit_u32_prop(emit, ctx, "regulator-min-microvolt", true, dt->vddio_min_uv);
        emit_u32_prop(emit, ctx, "regulator-max-microvolt", true, dt->vddio_max_uv);
        if (dt->vddio_always_on) {
            emit(ctx, "regulator-always-on: ");
        }
    }
    if (dt->vreg_found) {
        uart_snprintf(line, sizeof(line), "== %s", dt->vreg_node);
        emit(ctx, line);
        uart_snprintf(line, sizeof(line), "compatible: %s ", dt->vreg_compat);
        emit(ctx, line);
        uart_snprintf(line, sizeof(line), "regulator-name: %s ", dt->vreg_name);
        emit(ctx, line);
        emit_u32_prop(emit, ctx, "regulator-min-microvolt", true, dt->vreg_min_uv);
        emit_u32_prop(emit, ctx, "regulator-max-microvolt", true, dt->vreg_max_uv);
        if (dt->vreg_gpio_phandle != 0) {
            uart_snprintf(line, sizeof(line), "gpio:  %08x %08x %08x",
                          (unsigned)dt->vreg_gpio_phandle, (unsigned)dt->vreg_gpio_pin,
                          (unsigned)dt->vreg_gpio_flags);
            emit(ctx, line);
        }
        if (dt->vreg_always_on) {
            emit(ctx, "regulator-always-on: ");
        }
        if (dt->vreg_boot_on) {
            emit(ctx, "regulator-boot-on: ");
        }
        bool flag_low = (dt->vreg_gpio_flags & 1u) != 0;
        if (dt->vreg_active_high != flag_low) {     /* the property itself */
            emit(ctx, "enable-active-high: ");
        }
        if (dt->vreg_startup_delay_us != 0) {
            emit_u32_prop(emit, ctx, "startup-delay-us", true, dt->vreg_startup_delay_us);
        }
    }

    /* Supply state, same line formats as the Linux side. */
    emit(ctx, "== /sys/class/regulator");
    bool on = false, out = false;
    if (g != NULL && g->valid) {
        bool high = (g->output_value & 1u) != 0;
        out = (g->enable_config & 3u) == 3u && !(g->output_control & 1u);
        on = out && (dt->vreg_active_high ? high : !high);
    }
    if (dt->vddio_found) {
        uart_snprintf(line, sizeof(line), "%s state= uV=%u users=1", dt->vddio_name,
                      (unsigned)dt->vddio_min_uv);
        emit(ctx, line);
    }
    if (dt->vreg_found) {
        uart_snprintf(line, sizeof(line), "%s state=%s uV=%u users=%u", dt->vreg_name,
                      on ? "enabled" : "disabled", (unsigned)dt->vreg_min_uv, on ? 1u : 0u);
        emit(ctx, line);
        uart_snprintf(line, sizeof(line), "       140a0000.pcie-vddio-pex-ctl   %u"
                      "                                 0mA     0mV     0mV",
                      tegra_pcie_c8_is_powered() ? 1u : 0u);
        emit(ctx, line);
        unsigned mv = dt->vreg_min_uv / 1000u;
        uart_snprintf(line, sizeof(line), " %-32s %u    %u      0 unknown  %umV     0mA  %umV  %umV ",
                      dt->vreg_name, on ? 1u : 0u, on ? 1u : 0u, on ? mv : 0u, mv,
                      (unsigned)(dt->vreg_max_uv / 1000u));
        emit(ctx, line);
        uart_snprintf(line, sizeof(line), "    140a0000.pcie-vpcie3v3        %u"
                      "                                 0mA     0mV     0mV", on ? 1u : 0u);
        emit(ctx, line);
    }
    if (dt->vreg_gpio_base != 0 && g != NULL && g->valid) {
        uart_snprintf(line, sizeof(line), " gpio-%-3u (%-20.20s|%-20.20s) %s %s ",
                      (unsigned)dt->vreg_gpio_line, dt->vreg_gpio_label, dt->vreg_node,
                      out ? "out" : "in ", ((out ? g->output_value : g->input) & 1u) ? "hi" : "lo");
        emit(ctx, line);
    }
    return TEGRA_PCIE_OK;
}

uint32_t tegra_pcie_c8_msi_count(void)
{
    return __atomic_load_n(&g_msi_count, __ATOMIC_RELAXED);
}

/* ------------------------------------------------------------------ */
/* Test hooks (#1347)                                                   */
/* ------------------------------------------------------------------ */
/* test_pcie_tegra_cold.c drives this file's state machine through mock
 * ops: every case starts with a mock power-off and the suite ends with
 * one. On a Jetson boot the real C8 is up and the RTL8168 is probed on
 * it, so those calls cleared the real driver's powered / link / ready
 * flags (and replaced g_ops and the MSI handlers) while the hardware
 * stayed up; every later tegra_pcie_c8_access_begin() then refused and
 * rtl8169_drv_init() returned NET_E_NO_DEVICE ("Failed to initialize
 * network driver: rtl8168", #1347). The suite saves the whole software
 * state first and restores it last. Mock ops touch no hardware, so the
 * saved state still describes the real C8 afterwards. */
static struct {
    int powered, link_up, busy;
    uint32_t pcie_cap, ep_pcie_cap, cfg_bdf;
    struct tegra_pcie_c8_result last;
    uint32_t msi_count, msi_last_status, msi_addr;
    uint64_t msi_last_counter;
    uint32_t intr_count, root_err_count, intr_storm;
    uint64_t intr_window_start;
    uint32_t intr_window_n, rc_aer;
    void (*msi_handler[MSI_VECTORS])(void *arg);
    void *msi_arg[MSI_VECTORS];
    uint32_t generation, access_drain_timeouts, ready, quiesced;
    const struct tegra_pcie_c8_ops *ops;
    uint32_t lat_ns[C8_IRQ_BURST];
    struct tegra_pcie_c8_result legacy;
    bool saved;
} g_test_saved_slots[TEGRA_PCIE_C8_TEST_SLOTS];

void tegra_pcie_c8_test_save(int slot)
{
    if (slot < 0 || slot >= TEGRA_PCIE_C8_TEST_SLOTS) {
        return;
    }
    typeof(g_test_saved_slots[0]) *sv = &g_test_saved_slots[slot];
    sv->powered = g_powered;
    sv->link_up = g_link_up;
    sv->busy = g_busy;
    sv->pcie_cap = g_pcie_cap;
    sv->ep_pcie_cap = g_ep_pcie_cap;
    sv->cfg_bdf = g_cfg_bdf;
    sv->last = g_last;
    sv->msi_count = g_msi_count;
    sv->msi_last_status = g_msi_last_status;
    sv->msi_addr = g_msi_addr;
    sv->msi_last_counter = g_msi_last_counter;
    sv->intr_count = g_intr_count;
    sv->root_err_count = g_root_err_count;
    sv->intr_storm = g_intr_storm;
    sv->intr_window_start = g_intr_window_start;
    sv->intr_window_n = g_intr_window_n;
    sv->rc_aer = g_rc_aer;
    for (int i = 0; i < MSI_VECTORS; i++) {
        sv->msi_handler[i] = g_msi_handler[i];
        sv->msi_arg[i] = g_msi_arg[i];
    }
    sv->generation = g_generation;
    sv->access_drain_timeouts = g_access_drain_timeouts;
    sv->ready = g_ready;
    sv->quiesced = g_quiesced;
    sv->ops = g_ops;
    for (uint32_t i = 0; i < C8_IRQ_BURST; i++) {
        sv->lat_ns[i] = g_lat_ns[i];
    }
    sv->legacy = g_legacy;
    sv->saved = true;
}

bool tegra_pcie_c8_test_restore(int slot)
{
    if (slot < 0 || slot >= TEGRA_PCIE_C8_TEST_SLOTS) {
        return false;
    }
    typeof(g_test_saved_slots[0]) *sv = &g_test_saved_slots[slot];
    if (!sv->saved) {
        return false;
    }
    g_pcie_cap = sv->pcie_cap;
    g_ep_pcie_cap = sv->ep_pcie_cap;
    g_cfg_bdf = sv->cfg_bdf;
    g_last = sv->last;
    g_msi_count = sv->msi_count;
    g_msi_last_status = sv->msi_last_status;
    g_msi_addr = sv->msi_addr;
    g_msi_last_counter = sv->msi_last_counter;
    g_intr_count = sv->intr_count;
    g_root_err_count = sv->root_err_count;
    g_intr_storm = sv->intr_storm;
    g_intr_window_start = sv->intr_window_start;
    g_intr_window_n = sv->intr_window_n;
    g_rc_aer = sv->rc_aer;
    for (int i = 0; i < MSI_VECTORS; i++) {
        __atomic_store_n(&g_msi_arg[i], sv->msi_arg[i], __ATOMIC_RELAXED);
        __atomic_store_n(&g_msi_handler[i], sv->msi_handler[i], __ATOMIC_RELEASE);
    }
    __atomic_store_n(&g_access_drain_timeouts, sv->access_drain_timeouts,
                     __ATOMIC_RELAXED);
    for (uint32_t i = 0; i < C8_IRQ_BURST; i++) {
        g_lat_ns[i] = sv->lat_ns[i];
    }
    g_legacy = sv->legacy;
    g_ops = sv->ops;
    /* The generation goes back to the saved value: the mock bring-ups
     * bumped it, but the real C8 never went through another power
     * cycle, so an endpoint driver that recorded the saved value is
     * still talking to the same link. */
    __atomic_store_n(&g_generation, sv->generation, __ATOMIC_SEQ_CST);
    __atomic_store_n(&g_quiesced, sv->quiesced, __ATOMIC_RELEASE);
    /* Flags last, in the order a bring-up publishes them. */
    __atomic_store_n(&g_powered, sv->powered, __ATOMIC_SEQ_CST);
    __atomic_store_n(&g_link_up, sv->link_up, __ATOMIC_SEQ_CST);
    __atomic_store_n(&g_ready, sv->ready, __ATOMIC_SEQ_CST);
    __atomic_store_n(&g_busy, sv->busy, __ATOMIC_RELEASE);
    sv->saved = false;
    return true;
}
