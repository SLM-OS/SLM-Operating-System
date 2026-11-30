/*
 * eth_rtl8169.c - RTL8168H Ethernet on the Jetson Orin Nano RJ45 (#25).
 *
 * Jetson glue around the portable hardware core (eth_rtl8169_hw.c):
 *
 *   probe     rtl8169_register(), called by main.c only after the RJ45
 *             boot decision (pcie_c8_nic_boot_hook) returned PCIE_C8_OK,
 *             i.e. a UEFI-direct boot where C1's cold bring-up
 *             (pcie_tegra234_c8_cold.c) powered C8, trained the link and
 *             enumerated the NIC. BAR2 (4 KB registers) comes from C1's
 *             enumeration result, not from a constant.
 *   init      net_driver.init(): DMA memory, MSI-X vector 0 handler, the
 *             chip bring-up (rtl_dev_open), and the `rtl_watch` task.
 *             Does not wait for carrier.
 *   data      send / recv / tx_reap from net_poll (lwIP core lock, IRQs
 *             off on CPU 0): bounded, no print, no sleeping lock.
 *   irq       MSI-X vector 0 through the DesignWare iMSI-RX (C1):
 *             rtl_dev_irq acks, masks until the RX ring drains (NAPI),
 *             and feeds LinkChg to net_driver_link_event().
 *   watch     a task every 100 ms: PHYstatus poll (backstop for
 *             LinkChg), link-up TxConfig patch, TX timeout / RX stall
 *             detection and the chip reset, all in task context with IRQs
 *             on.
 *
 * C8 guard: every entry point checks the software predicates first
 * (pcie_c8_mmio_check() and tegra_pcie_c8_link_is_up()); a C8 that is
 * not powered or whose link is down is never touched (an access raises
 * "Unhandled Exception in EL3", #1235). After `c8 off` the driver goes
 * quiet: link reads down, send returns NET_E_NO_DEVICE.
 *
 * DMA memory and coherency (docs/adr/0007-cross-cpu-coherency.md):
 * whether C8's inbound path snoops the CPU caches depends on the SMMU
 * stream attributes UEFI left, which SLM-OS does not program, so the
 * driver assumes it does not:
 *   - descriptor rings (2 x 16 KB) and the tally block live in the 2 MB
 *     Normal Non-cacheable region (ncmem_alloc). Descriptors are 16 B,
 *     four to a cache line; a cacheable ring would need line-granular
 *     maintenance that would write the CPU's stale copy of a neighbour
 *     descriptor over one the NIC just wrote.
 *   - packet buffers (2 x 1024 x 2 KB) are ordinary cacheable pages:
 *     TX payloads are cleaned to the PoC (DC CVAC) before the
 *     descriptor is handed over; RX buffers are cleaned+invalidated
 *     (DC CIVAC) once before the NIC first owns them and invalidated
 *     again before each read. The CPU never writes an RX buffer, so no
 *     dirty line can be written back over NIC data (kernel/CLAUDE.md
 *     DMA rule). If the path does snoop, this maintenance is redundant
 *     but harmless.
 *   SLM-OS maps RAM identity (VA == PA) and programs no SMMU, so the
 *   bus address of a buffer is its physical address.
 */

#include "platform.h"

#if defined(PLATFORM_JETSON_ORIN_NANO) && defined(ENABLE_NETWORKING)

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "cache.h"
#include "debug.h"
#include "eth_rtl8169.h"
#include "eth_rtl8169_hw.h"
#include "kprintf.h"
#include "ncmem.h"
#include "net.h"
#include "net_driver.h"
#include "pcie_c8_guard.h"
#include "pcie_tegra194.h"
#include "pmm.h"
#include "sched.h"
#include "shell.h"
#include "shell_internal.h"
#include "task.h"
#include "timer.h"

/* -------------------------------------------------------------------------- */
/* Tegra PCIe C8 RC accessors for rtldiag (bus 0 through DBI, APPL).          */
/* -------------------------------------------------------------------------- */
static uint32_t dbi_read32(uint16_t reg)
{
    return *(volatile uint32_t *)(TEGRA_PCIE_C8_DBI_BASE + (reg & 0xFFC));
}

static uint32_t appl_read32(uint32_t reg)
{
    return *(volatile uint32_t *)(TEGRA_PCIE_C8_APPL_BASE + reg);
}

#define APPL_CTRL   0x04
#define APPL_DEBUG  0xD0

/* -------------------------------------------------------------------------- */
/* State                                                                       */
/* -------------------------------------------------------------------------- */
struct rtl8169_state {
    bool     probed;
    bool     registered;
    bool     opened;
    bool     watch_started;
    int      last_init_rc;
    uint32_t c8_gen;            /* tegra_pcie_c8_generation() at the last open */

    /* Tegra RC state (rtldiag) */
    bool     rc_alive;
    uint16_t rc_bridge_vendor;
    uint16_t rc_bridge_device;
    uint32_t appl_ctrl;
    uint32_t appl_debug;

    /* PCI identity */
    uint16_t pci_vendor;
    uint16_t pci_device;
    uint8_t  pci_revision;
    uint16_t pcie_devctl;       /* EP Device Control at probe (MRRS: C1 sets it) */
    uintptr_t bar2;
    uint64_t bar4;

    uint8_t  probe_mac[6];
    bool     probe_mac_valid;
    uint16_t phy_mcu_ver;
};

static struct rtl8169_state g_rtl;
static struct rtl_dev g_dev;

static struct rtl_desc *g_tx_desc;
static struct rtl_desc *g_rx_desc;
static uint8_t *g_tally;
static uint8_t *g_tx_buf[RTL_TX_RING_SIZE];
static uint8_t *g_rx_buf[RTL_RX_RING_SIZE];
static uint16_t g_tx_len[RTL_TX_RING_SIZE];

/* -------------------------------------------------------------------------- */
/* Register access (BAR2, Device-nGnRE through vmm.c's RTL8169 window)         */
/* -------------------------------------------------------------------------- */
static uint8_t mmio_rd8(void *ctx, uint32_t off)
{
    return *(volatile uint8_t *)((uintptr_t)ctx + off);
}

static uint16_t mmio_rd16(void *ctx, uint32_t off)
{
    return *(volatile uint16_t *)((uintptr_t)ctx + off);
}

static uint32_t mmio_rd32(void *ctx, uint32_t off)
{
    return *(volatile uint32_t *)((uintptr_t)ctx + off);
}

static void mmio_wr8(void *ctx, uint32_t off, uint8_t v)
{
    *(volatile uint8_t *)((uintptr_t)ctx + off) = v;
}

static void mmio_wr16(void *ctx, uint32_t off, uint16_t v)
{
    *(volatile uint16_t *)((uintptr_t)ctx + off) = v;
}

static void mmio_wr32(void *ctx, uint32_t off, uint32_t v)
{
    *(volatile uint32_t *)((uintptr_t)ctx + off) = v;
}

static void mmio_udelay(void *ctx, uint32_t us)
{
    (void)ctx;
    timer_busy_wait_us(us);
}

static struct rtl_io g_io = {
    .ctx = NULL,
    .rd8 = mmio_rd8, .rd16 = mmio_rd16, .rd32 = mmio_rd32,
    .wr8 = mmio_wr8, .wr16 = mmio_wr16, .wr32 = mmio_wr32,
    .udelay = mmio_udelay,
};

/* -------------------------------------------------------------------------- */
/* DMA                                                                         */
/* -------------------------------------------------------------------------- */
static void dma_clean(const void *p, size_t n)
{
    cache_clean_range(p, n);
}

static void dma_invalidate(const void *p, size_t n)
{
    cache_invalidate_range(p, n);
}

static uint64_t dma_addr(const void *p)
{
    return (uint64_t)(uintptr_t)p;    /* identity map, no SMMU translation */
}

static const struct rtl_dma_ops g_dma = {
    .clean = dma_clean,
    .invalidate = dma_invalidate,
    .to_dma = dma_addr,
};

/* 2 x 16 KB rings + tally in one NC block, 2 x 2 MB of buffers from PMM
 * in 64 KB chunks. Allocated once and kept (kernel-lifetime device); a
 * partial failure gives back what it took. */
#define RTL_BUF_CHUNK_PAGES 16u
#define RTL_BUF_PER_CHUNK   ((RTL_BUF_CHUNK_PAGES * 4096u) / RTL_BUF_STRIDE)
#define RTL_BUF_CHUNKS      ((RTL_TX_RING_SIZE + RTL_RX_RING_SIZE) / RTL_BUF_PER_CHUNK)

static int alloc_dma(void)
{
    if (g_tx_desc != NULL) {
        return RTL_OK;
    }
    static uint8_t *chunks[RTL_BUF_CHUNKS];
    uint32_t got = 0;
    for (; got < RTL_BUF_CHUNKS; got++) {
        chunks[got] = pmm_alloc_pages_low(RTL_BUF_CHUNK_PAGES);
        if (chunks[got] == NULL) {
            break;
        }
    }
    const size_t ring_bytes = RTL_TX_RING_SIZE * sizeof(struct rtl_desc) +
                              RTL_RX_RING_SIZE * sizeof(struct rtl_desc);
    uint8_t *nc = got == RTL_BUF_CHUNKS ? ncmem_alloc(ring_bytes + RTL_TALLY_BYTES,
                                                      RTL_RING_ALIGN) : NULL;
    if (nc == NULL) {
        for (uint32_t i = 0; i < got; i++) {
            pmm_free_pages(chunks[i], RTL_BUF_CHUNK_PAGES);
        }
        ERROR("rtl8168: DMA memory: %u of %u buffer chunks, NC block %s (%lu B NC used)",
              (unsigned)got, (unsigned)RTL_BUF_CHUNKS, got == RTL_BUF_CHUNKS ? "failed" : "not tried",
              (unsigned long)ncmem_used());
        return RTL_E_NOMEM;
    }
    for (uint32_t c = 0; c < RTL_BUF_CHUNKS; c++) {
        for (uint32_t k = 0; k < RTL_BUF_PER_CHUNK; k++) {
            uint32_t idx = c * RTL_BUF_PER_CHUNK + k;
            uint8_t *buf = chunks[c] + k * RTL_BUF_STRIDE;
            if (idx < RTL_TX_RING_SIZE) {
                g_tx_buf[idx] = buf;
            } else {
                g_rx_buf[idx - RTL_TX_RING_SIZE] = buf;
            }
        }
    }
    g_tx_desc = (struct rtl_desc *)nc;
    g_rx_desc = (struct rtl_desc *)(nc + RTL_TX_RING_SIZE * sizeof(struct rtl_desc));
    g_tally = nc + ring_bytes;
    return RTL_OK;
}

/* -------------------------------------------------------------------------- */
/* IRQ and watch task                                                          */
/* -------------------------------------------------------------------------- */
/*
 * Every BAR2 access sequence is bracketed by tegra_pcie_c8_access_begin()
 * / _end() (pcie_tegra194.h): C8 power-off clears its flags and then
 * waits for the bracket to close before PERST# and clock gating, so a
 * check-then-access race cannot reach an unpowered block.
 */
static void rtl_msi_handler(void *arg)
{
    if (!tegra_pcie_c8_access_begin()) {
        return;
    }
    rtl_dev_irq((struct rtl_dev *)arg);
    tegra_pcie_c8_access_end();
    /* Wake net_pump so the frames are taken now, not at its next 10 ms
     * idle tick (IRQ-safe, atomics only). */
    net_driver_rx_wake();
}

static void rtl_link_event(bool up);
static int rtl_reopen(void);

static uint32_t now_ms(void)
{
    uint64_t f = timer_get_frequency();
    return f != 0 ? (uint32_t)(timer_get_count() / (f / 1000u)) : 0u;
}

static void rtl_watch_step(void)
{
    if (!g_rtl.opened) {
        return;
    }
    if (!tegra_pcie_c8_access_begin()) {
        /* C8 powered off (`c8 off`): no register access; report the
         * carrier gone once and wait for the link to come back. */
        rtl_dev_mark_down(&g_dev);
        return;
    }
    if (tegra_pcie_c8_generation() != g_rtl.c8_gen) {
        /* C8 was powered off and on again: the chip lost all state. */
        tegra_pcie_c8_access_end();
        int rc = rtl_reopen();
        if (rc != RTL_OK) {
            WARN("rtl8168: re-open after C8 power cycle failed (%d)", rc);
        }
        return;
    }
    (void)rtl_dev_watch(&g_dev, now_ms());
    tegra_pcie_c8_access_end();
}

static void rtl_watch_task(void *arg)
{
    (void)arg;
    for (;;) {
        rtl_watch_step();
        task_sleep_ms(RTL_WATCH_PERIOD_MS);
    }
}

/* -------------------------------------------------------------------------- */
/* net_driver ops                                                              */
/* -------------------------------------------------------------------------- */
static int map_rc(int rc)
{
    switch (rc) {
    case RTL_OK:            return NET_OK;
    case RTL_E_BUSY:        return NET_E_BUSY;
    case RTL_E_INVAL:       return NET_E_INVAL;
    case RTL_E_NOMEM:       return NET_E_NO_MEM;
    case RTL_E_TIMEOUT:     return NET_E_TIMEOUT;
    case RTL_E_DEAD:
    case RTL_E_UNSUPPORTED: return NET_E_NO_DEVICE;
    default:                return NET_E_GENERIC;
    }
}

static void rtl_rx_no_buffers(uint32_t n)
{
    while (n-- > 0) {
        net_stats_rx_no_buffers_inc();
    }
}

static bool rtl8169_probe(void);

/* Open (or re-open) the chip; access bracket held by the caller. */
static int rtl_open_chip(void)
{
    int mrc = tegra_pcie_c8_msi_set_handler(0, rtl_msi_handler, &g_dev);
    g_rtl.c8_gen = tegra_pcie_c8_generation();
    int rc = rtl_dev_open(&g_dev);
    g_rtl.last_init_rc = rc;
    if (rc != RTL_OK) {
        ERROR("rtl8168: bring-up failed (%d, state %s)", rc, rtl_state_name(g_dev.state));
        return rc;
    }
    g_rtl.phy_mcu_ver = rtl_hw_phy_mcu_code_ver(&g_dev.hw);
    INFO("rtl8168: up, MAC %02x:%02x:%02x:%02x:%02x:%02x, rings %u/%u, MSI-X %s, "
         "PHY MCU code 0x%04x",
         g_dev.mac[0], g_dev.mac[1], g_dev.mac[2], g_dev.mac[3], g_dev.mac[4],
         g_dev.mac[5], (unsigned)RTL_RX_RING_SIZE, (unsigned)RTL_TX_RING_SIZE,
         mrc == TEGRA_PCIE_OK ? "vector 0" : "unavailable (polled)",
         (unsigned)g_rtl.phy_mcu_ver);
    return RTL_OK;
}

static int rtl8169_drv_init_locked(void)
{
    if (!g_rtl.probed) {
        return NET_E_NO_DEVICE;
    }
    if (g_rtl.opened) {
        /* Already up (a second attach, or net restart): keep running. */
        return NET_OK;
    }
    int rc = alloc_dma();
    if (rc != RTL_OK) {
        g_rtl.last_init_rc = rc;
        return map_rc(rc);
    }
    g_dev.dma = &g_dma;
    g_dev.tx_buf = g_tx_buf;
    g_dev.rx_buf = g_rx_buf;
    g_dev.tx_len = g_tx_len;
    g_dev.link_event = rtl_link_event;
    g_dev.rx_no_buffers = rtl_rx_no_buffers;
    (void)rtl_dev_set_rings(&g_dev, g_tx_desc, RTL_TX_RING_SIZE, g_rx_desc, RTL_RX_RING_SIZE);
    memset(g_tally, 0, RTL_TALLY_BYTES);
    g_dev.cfg.tally_dma = dma_addr(g_tally);
    /* Multicast: IPv4 all-hosts (224.0.0.1) only. */
    static const uint8_t all_hosts[6] = { 0x01, 0x00, 0x5E, 0x00, 0x00, 0x01 };
    g_dev.cfg.mar[0] = 0;
    g_dev.cfg.mar[1] = 0;
    rtl_mcast_hash_add(g_dev.cfg.mar, all_hosts);
    g_dev.cfg.accept_mcast = true;
    /* Checksum offload both ways (net_driver.h contract; .features). */
    g_dev.cfg.tx_csum = true;
    g_dev.cfg.rx_csum = true;

    if (!tegra_pcie_c8_access_begin()) {
        return NET_E_NO_DEVICE;
    }
    rc = rtl_open_chip();
    tegra_pcie_c8_access_end();
    if (rc != RTL_OK) {
        return map_rc(rc);
    }
    g_rtl.opened = true;

    if (!g_rtl.watch_started) {
        struct task *t = task_create("rtl_watch", rtl_watch_task, NULL);
        if (t != NULL) {
            scheduler_add_task(t);
            g_rtl.watch_started = true;
        } else {
            WARN("rtl8168: no watch task: link polling and recovery are off");
        }
    }
    return NET_OK;
}

/*
 * init() can be entered twice at once: net_init() and net_poll() both
 * attach pending interface slots, and both saw the eth0 slot
 * unattached on the first hardware boot (two "rtl8168: up" lines).
 * The bring-up is not re-entrant, so callers take turns; the second
 * finds the chip open and returns at once. init() runs outside the
 * lwIP core lock with IRQs on, so waiting with yield() is allowed.
 * The watch task's re-open after a C8 power cycle takes the same turn.
 */
static volatile uint32_t g_init_busy;

static void init_lock(void)
{
    while (__atomic_exchange_n(&g_init_busy, 1, __ATOMIC_ACQUIRE) != 0) {
        yield();
    }
}

static void init_unlock(void)
{
    __atomic_store_n(&g_init_busy, 0, __ATOMIC_RELEASE);
}

static int rtl8169_drv_init(void)
{
    init_lock();
    int rc = rtl8169_drv_init_locked();
    init_unlock();
    return rc;
}

/* `c8 off; c8 up` (a new C8 generation): BAR2 from the new enumeration,
 * then the full bring-up again. */
static int rtl_reopen(void)
{
    init_lock();
    int rc = RTL_E_DEAD;
    if (rtl8169_probe() && tegra_pcie_c8_access_begin()) {
        rc = rtl_open_chip();
        tegra_pcie_c8_access_end();
    }
    init_unlock();
    return rc;
}

static int rtl8169_drv_send(const void *buf, size_t len)
{
    if (len > RTL_TX_MAX_FRAME) {
        return NET_E_TOO_LARGE;
    }
    if (!tegra_pcie_c8_access_begin()) {
        return NET_E_NO_DEVICE;
    }
    int rc = rtl_dev_send(&g_dev, buf, len);
    tegra_pcie_c8_access_end();
    return map_rc(rc);
}

static int rtl8169_drv_recv(void *buf, size_t max_len)
{
    if (!tegra_pcie_c8_access_begin()) {
        return 0;
    }
    int n = rtl_dev_recv(&g_dev, buf, max_len);
    tegra_pcie_c8_access_end();
    return n;
}

static void rtl8169_drv_tx_reap(void)
{
    if (!tegra_pcie_c8_access_begin()) {
        return;
    }
    (void)rtl_dev_tx_reap(&g_dev);
    tegra_pcie_c8_access_end();
}

static void rtl8169_drv_get_mac(uint8_t mac[6])
{
    const uint8_t *src = g_rtl.opened ? g_dev.mac :
                         (g_rtl.probe_mac_valid ? g_rtl.probe_mac : NULL);
    for (int i = 0; i < 6; i++) {
        mac[i] = src != NULL ? src[i] : 0;
    }
}

/* Carrier contract: cached value only (set by the IRQ handler and the
 * watch task), no MMIO. */
static bool rtl8169_drv_link_status(void)
{
    return tegra_pcie_c8_link_is_up() && rtl_dev_link_up(&g_dev);
}

static const struct net_driver rtl8169_driver = {
    .name        = "rtl8168",
    .iface       = NET_IF_ETH,     /* "eth0" */
    /* The NIC fills IPv4 header and TCP/UDP checksums on TX and checks
     * them on RX (bad frames dropped in rtl_dev_recv). */
    .features    = NET_DRV_F_TX_CSUM_IP | NET_DRV_F_TX_CSUM_TCP | NET_DRV_F_TX_CSUM_UDP |
                   NET_DRV_F_RX_CSUM_IP | NET_DRV_F_RX_CSUM_TCP | NET_DRV_F_RX_CSUM_UDP,
    .init        = rtl8169_drv_init,
    .send        = rtl8169_drv_send,
    .recv        = rtl8169_drv_recv,
    .get_mac     = rtl8169_drv_get_mac,
    .link_status = rtl8169_drv_link_status,
    .tx_reap     = rtl8169_drv_tx_reap,
};

static void rtl_link_event(bool up)
{
    net_driver_link_event_from(&rtl8169_driver, up);
}

/* -------------------------------------------------------------------------- */
/* Probe and registration                                                      */
/* -------------------------------------------------------------------------- */
void rtl8169_refresh_rc_state(void)
{
    /* C8 power guard (#25, pcie_c8_guard.h): an APPL or DBI read on an
     * unpowered C8 raises "Unhandled Exception in EL3" and stops the
     * board. Quiet here; the shell command prints the refusal. */
    if (pcie_c8_mmio_check() != PCIE_C8_OK) {
        g_rtl.rc_alive = false;
        return;
    }
    g_rtl.appl_ctrl  = appl_read32(APPL_CTRL);
    g_rtl.appl_debug = appl_read32(APPL_DEBUG);

    uint32_t dev_vendor = dbi_read32(0x00);
    g_rtl.rc_bridge_vendor = (uint16_t)(dev_vendor & 0xFFFF);
    g_rtl.rc_bridge_device = (uint16_t)(dev_vendor >> 16);
    g_rtl.rc_alive = (g_rtl.rc_bridge_vendor != 0xFFFF &&
                      g_rtl.rc_bridge_vendor != 0x0000);
}

/* Endpoint config dword through C1's guarded accessor; ~0 on refusal. */
static uint32_t ep_cfg(uint32_t off)
{
    uint32_t v = 0xFFFFFFFFu;
    if (tegra_pcie_c8_read32(C8_REGION_EP_CFG, off, &v) != TEGRA_PCIE_OK) {
        return 0xFFFFFFFFu;
    }
    return v;
}

static bool rtl8169_probe_locked(void);

static bool rtl8169_probe(void)
{
    if (!tegra_pcie_c8_access_begin()) {
        WARN("rtl8168: C8 link is not up; RJ45 driver not registered");
        return false;
    }
    bool ok = rtl8169_probe_locked();
    tegra_pcie_c8_access_end();
    return ok;
}

static bool rtl8169_probe_locked(void)
{
    struct tegra_pcie_c8_result r;
    tegra_pcie_c8_last_result(&r);
    uint32_t id = ep_cfg(0x00);
    g_rtl.pci_vendor = (uint16_t)id;
    g_rtl.pci_device = (uint16_t)(id >> 16);
    g_rtl.pci_revision = (uint8_t)ep_cfg(0x08);
    if (g_rtl.pci_vendor != RTL8169_PCI_VENDOR || g_rtl.pci_device != RTL8169_PCI_DEVICE) {
        WARN("rtl8168: endpoint is %04x:%04x, not 10ec:8168", g_rtl.pci_vendor,
             g_rtl.pci_device);
        return false;
    }
    /* The register BAR: 4 KB memory BAR2, inside vmm.c's mapped window. */
    uint64_t bar2 = r.bar_cpu[2];
    if (bar2 == 0 || r.bar_is_io[2] || r.bar_size[2] != RTL8169_BAR2_SIZE ||
        bar2 < RTL8169_BAR_WINDOW_BASE ||
        bar2 + RTL8169_BAR2_SIZE > RTL8169_BAR_WINDOW_BASE + 0x200000u) {
        WARN("rtl8168: BAR2 0x%llx (size 0x%llx) is not in the mapped window",
             (unsigned long long)bar2, (unsigned long long)r.bar_size[2]);
        return false;
    }
    g_rtl.bar2 = (uintptr_t)bar2;
    g_rtl.bar4 = r.bar_cpu[4];
    /* PCIe capability -> Device Control (MRRS is set by C1). */
    uint32_t cap = (ep_cfg(0x34) & 0xFFu);
    for (int guard = 0; cap >= 0x40 && cap < 0x100 && guard < 16; guard++) {
        uint32_t hdr = ep_cfg(cap);
        if ((hdr & 0xFFu) == 0x10u) {
            g_rtl.pcie_devctl = (uint16_t)ep_cfg(cap + 8);
            break;
        }
        cap = (hdr >> 8) & 0xFFu;
    }

    g_io.ctx = (void *)g_rtl.bar2;
    rtl_hw_bind(&g_dev.hw, &g_io);
    int rc = rtl_hw_identify(&g_dev.hw);
    if (rc != RTL_OK) {
        WARN("rtl8168: TxConfig 0x%08x is not an RTL8168H (%d)",
             (unsigned)g_dev.hw.chip.txconfig, rc);
        return false;
    }
    for (int i = 0; i < 6; i++) {
        g_rtl.probe_mac[i] = mmio_rd8(g_io.ctx, RTL_MAC0 + (uint32_t)i);
    }
    g_rtl.probe_mac_valid = true;
    g_rtl.probed = true;
    INFO("rtl8168: %04x:%04x rev %02x, %s (r8168 CFG_METHOD_%u, r8169 VER_%u, XID %03x), "
         "BAR2 0x%llx, MRRS %u",
         g_rtl.pci_vendor, g_rtl.pci_device, g_rtl.pci_revision, g_dev.hw.chip.name,
         (unsigned)g_dev.hw.chip.r8168_cfg, (unsigned)g_dev.hw.chip.r8169_mac_ver,
         (unsigned)g_dev.hw.chip.xid, (unsigned long long)bar2,
         128u << ((g_rtl.pcie_devctl >> 12) & 7u));
    return true;
}

void rtl8169_register(void)
{
    if (!rtl8169_probe()) {
        return;
    }
    /* The RJ45 is the NET_IF_ETH slot ("eth0"); USB CDC-ECM has its own
     * slot ("usb0"), so both can be up (#25 C3). */
    net_register_driver(&rtl8169_driver);
    g_rtl.registered = true;
}

/* -------------------------------------------------------------------------- */
/* Diagnostic accessors (rtldiag)                                              */
/* -------------------------------------------------------------------------- */
bool rtl8169_is_probed(void) { return g_rtl.probed; }
bool rtl8169_get_rc_alive(void) { return g_rtl.rc_alive; }
uint16_t rtl8169_get_rc_bridge_vendor(void) { return g_rtl.rc_bridge_vendor; }
uint16_t rtl8169_get_rc_bridge_device(void) { return g_rtl.rc_bridge_device; }
uint32_t rtl8169_get_appl_ctrl(void) { return g_rtl.appl_ctrl; }
uint32_t rtl8169_get_appl_debug(void) { return g_rtl.appl_debug; }
uint16_t rtl8169_get_pci_vendor(void) { return g_rtl.pci_vendor; }
uint16_t rtl8169_get_pci_device(void) { return g_rtl.pci_device; }
uint8_t  rtl8169_get_pci_revision(void) { return g_rtl.pci_revision; }
uint64_t rtl8169_get_bar2(void) { return g_rtl.bar2; }
uint32_t rtl8169_get_mac_ver_raw(void)
{
    return g_rtl.probed ? g_dev.hw.chip.xid : 0;
}

const uint8_t *rtl8169_get_mac_address(void)
{
    if (g_rtl.opened) {
        return g_dev.mac;
    }
    return g_rtl.probe_mac_valid ? g_rtl.probe_mac : NULL;
}

bool rtl8169_get_link_up(void) { return rtl8169_drv_link_status(); }

/* -------------------------------------------------------------------------- */
/* `rtl` shell command                                                         */
/* -------------------------------------------------------------------------- */
static void emit_line(void *ctx, const char *line)
{
    (void)ctx;
    shell_printf("%s\r\n", line);
}

static void rtl_cmd_status(void)
{
    const struct rtl_chip *c = &g_dev.hw.chip;
    struct rtl_link l = rtl_link_decode(g_dev.phystatus);
    shell_printf("chip:      %s, TxConfig 0x%08x, XID 0x%03x, r8168 CFG_METHOD_%u, r8169 VER_%u\r\n",
                 c->name, (unsigned)c->txconfig, (unsigned)c->xid,
                 (unsigned)c->r8168_cfg, (unsigned)c->r8169_mac_ver);
    shell_printf("pci:       %04x:%04x rev %02x, BAR2 0x%llx, BAR4 0x%llx, DevCtl 0x%04x (MRRS %u)\r\n",
                 g_rtl.pci_vendor, g_rtl.pci_device, g_rtl.pci_revision,
                 (unsigned long long)g_rtl.bar2, (unsigned long long)g_rtl.bar4,
                 g_rtl.pcie_devctl, 128u << ((g_rtl.pcie_devctl >> 12) & 7u));
    const uint8_t *m = rtl8169_get_mac_address();
    if (m != NULL) {
        shell_printf("mac:       %02x:%02x:%02x:%02x:%02x:%02x\r\n",
                     m[0], m[1], m[2], m[3], m[4], m[5]);
    }
    shell_printf("state:     %s (init rc %d), registered %s (eth0)\r\n",
                 rtl_state_name(g_dev.state), g_rtl.last_init_rc,
                 g_rtl.registered ? "yes" : "no");
    shell_printf("link:      %s", l.up ? "up" : "down");
    if (l.up) {
        shell_printf(" %u Mb/s %s duplex, pause tx %s rx %s", l.speed_mbps,
                     l.full_duplex ? "full" : "half", l.tx_pause ? "on" : "off",
                     l.rx_pause ? "on" : "off");
    }
    shell_printf(" (PHYstatus 0x%02x)\r\n", (unsigned)g_dev.phystatus);
    shell_printf("rings:     tx %u (cur %u dirty %u) rx %u (cur %u), irq masked %u\r\n",
                 g_dev.tx.count, g_dev.tx.cur, g_dev.tx.dirty, g_dev.rx.count,
                 g_dev.rx.cur, (unsigned)g_dev.irq_masked);
    shell_printf("msi:       vector 0 deliveries %u\r\n", (unsigned)tegra_pcie_c8_msi_count());
    shell_printf("phy mcu:   code version 0x%04x (r8168 expects 0x0083; SLM-OS loads no PHY code)\r\n",
                 (unsigned)g_rtl.phy_mcu_ver);
    shell_printf("reset:     last %s rc %d\r\n", rtl_reset_reason_name(g_dev.last_reset_reason),
                 g_dev.last_reset_rc);
}

static void rtl_cmd_stats(void)
{
    const struct rtl_stats *s = &g_dev.st;
    shell_printf("rx_packets %llu rx_bytes %llu tx_packets %llu tx_bytes %llu\r\n",
                 (unsigned long long)s->rx_packets, (unsigned long long)s->rx_bytes,
                 (unsigned long long)s->tx_packets, (unsigned long long)s->tx_bytes);
    shell_printf("rx_errors %llu rx_crc_errors %llu rx_length_errors %llu rx_dropped %llu "
                 "rx_vlan_dropped %llu rx_csum_hw_bad %llu rx_budget_stops %llu\r\n",
                 (unsigned long long)s->rx_errors, (unsigned long long)s->rx_crc_errors,
                 (unsigned long long)s->rx_length_errors, (unsigned long long)s->rx_dropped,
                 (unsigned long long)s->rx_vlan_dropped, (unsigned long long)s->rx_csum_hw_bad,
                 (unsigned long long)s->rx_budget_stops);
    shell_printf("tx_busy %llu tx_doorbell_kicks %llu tx_csum_offloaded %llu\r\n",
                 (unsigned long long)s->tx_busy, (unsigned long long)s->tx_doorbell_kicks,
                 (unsigned long long)s->tx_csum_offloaded);
    shell_printf("irqs %llu spurious %llu rx_fifo_over %llu rx_desc_unavail %llu "
                 "linkchg %llu syserr %llu rx_err %llu tx_err %llu\r\n",
                 (unsigned long long)s->irqs, (unsigned long long)s->irqs_spurious,
                 (unsigned long long)s->irq_rx_fifo_over,
                 (unsigned long long)s->irq_rx_desc_unavail,
                 (unsigned long long)s->irq_linkchg, (unsigned long long)s->irq_syserr,
                 (unsigned long long)s->irq_rx_err, (unsigned long long)s->irq_tx_err);
    shell_printf("link_up_events %llu link_down_events %llu\r\n",
                 (unsigned long long)s->link_up_events, (unsigned long long)s->link_down_events);
    shell_printf("resets %llu tx_timeouts %llu rx_stalls %llu reset_failures %llu "
                 "hw_flag_timeouts %u\r\n",
                 (unsigned long long)s->resets, (unsigned long long)s->tx_timeouts,
                 (unsigned long long)s->rx_stalls, (unsigned long long)s->reset_failures,
                 (unsigned)g_dev.hw.flag_timeouts);
}

/* ethtool-shaped report of what the driver configured (fields SLM-OS
 * has; the layout of `ethtool <if>`, -i, -c, -g, -k ': on' lines). */
static void link_modes(const char *label, const char *pad, uint16_t adv, uint16_t gig,
                       bool gig_full_bit11)
{
    const char *m[5];
    int n = 0;
    if (adv & 0x0020u) { m[n++] = "10baseT/Half"; }
    if (adv & 0x0040u) { m[n++] = "10baseT/Full"; }
    if (adv & 0x0080u) { m[n++] = "100baseT/Half"; }
    if (adv & 0x0100u) { m[n++] = "100baseT/Full"; }
    if (gig & (gig_full_bit11 ? 0x0800u : 0x0200u)) { m[n++] = "1000baseT/Full"; }
    shell_printf("\t%s", label);
    if (n == 0) {
        shell_printf("Not reported\r\n");
        return;
    }
    for (int i = 0; i < n; i++) {
        if (i != 0 && (i % 2) == 0) {
            shell_printf("\r\n\t%s", pad);
        } else if (i != 0) {
            shell_printf(" ");
        }
        shell_printf("%s", m[i]);
    }
    shell_printf("\r\n");
}

static const char *pause_str(uint16_t adv)
{
    bool sym = (adv & 0x0400u) != 0, asym = (adv & 0x0800u) != 0;
    if (sym && asym) { return "Symmetric Receive-only"; }
    if (sym) { return "Symmetric"; }
    if (asym) { return "Transmit-only"; }
    return "No";
}

static void rtl_cmd_ethtool(void)
{
    struct rtl_hw *hw = &g_dev.hw;
    uint16_t bmcr = rtl_phy_std_read(hw, 0);
    uint16_t adv = rtl_phy_std_read(hw, 4);
    uint16_t lpa = rtl_phy_std_read(hw, 5);
    uint16_t aner = rtl_phy_std_read(hw, 6);
    uint16_t gctl = rtl_phy_std_read(hw, 9);
    uint16_t gsts = rtl_phy_std_read(hw, 10);
    rtl_mdio_write(hw, 0x1F, 0x0A43);
    uint16_t physr = rtl_mdio_read(hw, 0x1A);
    rtl_mdio_write(hw, 0x1F, 0);
    struct rtl_link l = rtl_link_decode(g_io.rd8(g_io.ctx, RTL_PHYSTATUS));
    shell_printf("Settings for eth0:\r\n");
    shell_printf("\tSupported ports: [ TP ]\r\n");
    link_modes("Supported link modes:   ", "                        ", 0x01E0u, 0x0200u, false);
    shell_printf("\tSupported pause frame use: Symmetric Receive-only\r\n");
    shell_printf("\tSupports auto-negotiation: Yes\r\n");
    shell_printf("\tSupported FEC modes: Not reported\r\n");
    link_modes("Advertised link modes:  ", "                        ", adv, gctl, false);
    shell_printf("\tAdvertised pause frame use: %s\r\n", pause_str(adv));
    shell_printf("\tAdvertised auto-negotiation: %s\r\n", (bmcr & 0x1000u) ? "Yes" : "No");
    shell_printf("\tAdvertised FEC modes: Not reported\r\n");
    if (l.up) {
        link_modes("Link partner advertised link modes:  ",
                   "                                     ", lpa, gsts, true);
        shell_printf("\tLink partner advertised pause frame use: %s\r\n", pause_str(lpa));
        shell_printf("\tLink partner advertised auto-negotiation: %s\r\n",
                     (aner & 0x0001u) ? "Yes" : "No");
        shell_printf("\tLink partner advertised FEC modes: Not reported\r\n");
        shell_printf("\tSpeed: %uMb/s\r\n", l.speed_mbps);
        shell_printf("\tDuplex: %s\r\n", l.full_duplex ? "Full" : "Half");
    } else {
        shell_printf("\tSpeed: Unknown!\r\n");
        shell_printf("\tDuplex: Unknown! (255)\r\n");
    }
    shell_printf("\tAuto-negotiation: %s\r\n", (bmcr & 0x1000u) ? "on" : "off");
    shell_printf("\tPort: Twisted Pair\r\n");
    shell_printf("\tPHYAD: 0\r\n");
    shell_printf("\tTransceiver: internal\r\n");
    if (l.up) {
        shell_printf("\tMDI-X: %s\r\n", (physr & 0x0002u) ? "off" : "on");
    }
    /* Wake-on-LAN as the hardware is armed (firmware's setting, not
     * changed by SLM-OS); decoded like r8168 rtl8168_get_hw_wol. */
    char wol[8];
    rtl_wol_string(hw, wol, sizeof(wol));
    shell_printf("\tSupports Wake-on: pumbg\r\n");
    shell_printf("\tWake-on: %s\r\n", wol);
    shell_printf("\tLink detected: %s\r\n", l.up ? "yes" : "no");
    shell_printf("\r\n");
    shell_printf("driver: eth_rtl8169\r\n");
    shell_printf("version: 25.2\r\n");
    shell_printf("firmware-version: \r\n");
    shell_printf("expansion-rom-version: \r\n");
    shell_printf("bus-info: 0008:01:00.0\r\n");
    shell_printf("supports-statistics: yes\r\n");
    shell_printf("supports-test: no\r\n");
    shell_printf("supports-eeprom-access: no\r\n");
    shell_printf("supports-register-dump: yes\r\n");
    shell_printf("supports-priv-flags: no\r\n");
    shell_printf("\r\n");
    shell_printf("netlink error: Operation not supported\r\n");
    shell_printf("\r\n");
    shell_printf("Ring parameters for eth0:\r\n");
    shell_printf("Pre-set maximums:\r\n");
    shell_printf("RX:\t\t%u\r\n", (unsigned)RTL_RING_MAX);
    shell_printf("RX Mini:\tn/a\r\n");
    shell_printf("RX Jumbo:\tn/a\r\n");
    shell_printf("TX:\t\t%u\r\n", (unsigned)RTL_RING_MAX);
    shell_printf("Current hardware settings:\r\n");
    shell_printf("RX:\t\t%u\r\n", g_dev.rx.count);
    shell_printf("RX Mini:\tn/a\r\n");
    shell_printf("RX Jumbo:\tn/a\r\n");
    shell_printf("TX:\t\t%u\r\n", g_dev.tx.count);
    shell_printf("\r\n");
    uint16_t cp = (uint16_t)g_io.rd16(g_io.ctx, RTL_CPLUSCMD);
    bool rx_cs = g_dev.cfg.rx_csum && (cp & RTL_CPCMD_RXCHKSUM) != 0;
    shell_printf("rx-checksumming: %s\r\n", rx_cs ? "on" : "off");
    shell_printf("tx-checksumming: %s\r\n", g_dev.cfg.tx_csum ? "on" : "off");
    shell_printf("\ttx-checksum-ipv4: %s\r\n", g_dev.cfg.tx_csum ? "on" : "off");
    shell_printf("\ttx-checksum-ipv6: %s\r\n", g_dev.cfg.tx_csum ? "on" : "off");
    /* send() takes one contiguous frame (net_driver.h): no scatter-gather;
     * lwIP has no segmentation offload or GRO. */
    shell_printf("scatter-gather: off\r\n");
    shell_printf("tcp-segmentation-offload: off [fixed]\r\n");
    shell_printf("generic-segmentation-offload: off [fixed]\r\n");
    shell_printf("generic-receive-offload: off [fixed]\r\n");
    shell_printf("rx-vlan-offload: %s\r\n", (cp & RTL_CPCMD_RXVLAN) ? "on" : "off");
    shell_printf("tx-vlan-offload: off\r\n");
}

/* ---- `rtl counters` (written by C3, owned by C2). Runs inside cmd_rtl's
 * tegra_pcie_c8_access_begin()/_end() bracket like every subcommand. ----
 * The chip's tally block (layout of r8169's struct rtl8169_counters,
 * ~/slmos-ref/linux/linux-r8169-main.c) dumped with CounterDump, printed
 * as `ip -s -s link` plus `ethtool -S`, the shape of the Linux
 * reference's ip_link_after_bench.txt, so the bench's error-counter axis
 * is computed the same way on both sides. */
#define RTL_CNT_DUMP 0x08u   /* CounterAddrLow bit 3: dump, self-clearing */

struct rtl_tally {
    uint64_t tx_packets;
    uint64_t rx_packets;
    uint64_t tx_errors;
    uint32_t rx_errors;
    uint16_t rx_missed;
    uint16_t align_errors;
    uint32_t tx_one_collision;
    uint32_t tx_multi_collision;
    uint64_t rx_unicast;
    uint64_t rx_broadcast;
    uint32_t rx_multicast;
    uint16_t tx_aborted;
    uint16_t tx_underrun;
};
_Static_assert(sizeof(struct rtl_tally) == RTL_TALLY_BYTES, "tally layout");

static int rtl_tally_dump(struct rtl_tally *out)
{
    if (!g_rtl.opened || g_tally == NULL) {
        return NET_E_NOT_INIT;
    }
    uint64_t a = dma_addr(g_tally);
    /* Dumped twice: on jetson-nano-2 the first dump after a quiet spell
     * left the first 16 bytes (tx/rx packet totals) unwritten when
     * CounterDump had already cleared; the second dump reads them. */
    for (int pass = 0; pass < 2; pass++) {
        g_io.wr32(g_io.ctx, RTL_CNT_ADDR_HI, (uint32_t)(a >> 32));
        g_io.wr32(g_io.ctx, RTL_CNT_ADDR_LO, (uint32_t)a | RTL_CNT_DUMP);
        int i = 0;
        while (i < 1000 && (g_io.rd32(g_io.ctx, RTL_CNT_ADDR_LO) & RTL_CNT_DUMP) != 0) {
            g_io.udelay(g_io.ctx, 10);
            i++;
        }
        if (i == 1000) {
            return NET_E_TIMEOUT;
        }
    }
    g_io.udelay(g_io.ctx, 10);
    __asm__ volatile("dmb oshld" ::: "memory");
    /* NC memory: plain reads see the NIC's write. */
    memcpy(out, g_tally, sizeof(*out));
    return 0;
}

/*
 * One snapshot: the driver counters are copied right before the tally
 * dump, and the time between the two is printed. The two views count
 * at different points, so they agree only to within the frames that
 * cross the gap: the tally counts a frame when the MAC accepts it (RX)
 * or completes it (TX); the driver counts RX when net_poll pulls it off
 * the ring and TX when tx_reap reclaims the descriptor. Frames still
 * in the RX ring, or sent but not yet reaped, are in the tally only.
 */
static void rtl_cmd_counters(void)
{
    struct rtl_stats snap = g_dev.st;   /* driver view, then the tally */
    uint64_t t0 = timer_get_count();
    struct rtl_tally t;
    int rc = rtl_tally_dump(&t);
    uint64_t gap_us = (timer_get_count() - t0) * 1000000u / timer_get_frequency();
    if (rc != 0) {
        shell_printf("rtl: tally dump failed (%d)\r\n", rc);
        return;
    }
    const struct rtl_stats *s = &snap;
    bool up = rtl_dev_link_up(&g_dev);
    shell_printf("# synthesised: driver counters in the ip -s -s link layout, then the NIC "
                 "tally in the ethtool -S layout, read %llu us apart; the tally also counts "
                 "frames still in the RX ring or not yet reaped\r\n",
                 (unsigned long long)gap_us);
    shell_printf("3: eth0: <BROADCAST,MULTICAST,UP%s> mtu 1500 qdisc none state %s mode DEFAULT "
                 "group default qlen %u\r\n",
                 up ? ",LOWER_UP" : "", up ? "UP" : "DOWN", (unsigned)g_dev.tx.count);
    shell_printf("    link/ether %02x:%02x:%02x:%02x:%02x:%02x brd ff:ff:ff:ff:ff:ff\r\n",
                 g_dev.mac[0], g_dev.mac[1], g_dev.mac[2], g_dev.mac[3], g_dev.mac[4],
                 g_dev.mac[5]);
    shell_printf("    RX:   bytes  packets errors dropped  missed   mcast\r\n");
    shell_printf("    %llu %llu %llu %llu %u %u\r\n",
                 (unsigned long long)s->rx_bytes, (unsigned long long)s->rx_packets,
                 (unsigned long long)s->rx_errors, (unsigned long long)s->rx_dropped,
                 (unsigned)t.rx_missed, (unsigned)t.rx_multicast);
    shell_printf("    RX errors:    length    crc   frame    fifo overrun\r\n");
    shell_printf("                  %llu %llu %u %llu 0\r\n",
                 (unsigned long long)s->rx_length_errors,
                 (unsigned long long)s->rx_crc_errors, (unsigned)t.align_errors,
                 (unsigned long long)s->irq_rx_fifo_over);
    shell_printf("    TX:   bytes  packets errors dropped carrier collsns\r\n");
    shell_printf("    %llu %llu %llu 0 0 %u\r\n",
                 (unsigned long long)s->tx_bytes, (unsigned long long)s->tx_packets,
                 (unsigned long long)t.tx_errors,
                 (unsigned)(t.tx_one_collision + t.tx_multi_collision));
    shell_printf("    TX errors:   aborted   fifo  window heartbt transns\r\n");
    shell_printf("                 %u %u 0 0 %llu\r\n", (unsigned)t.tx_aborted,
                 (unsigned)t.tx_underrun, (unsigned long long)s->tx_timeouts);
    shell_printf("NIC statistics:\r\n");
    shell_printf("     tx_packets: %llu\r\n", (unsigned long long)t.tx_packets);
    shell_printf("     rx_packets: %llu\r\n", (unsigned long long)t.rx_packets);
    shell_printf("     tx_errors: %llu\r\n", (unsigned long long)t.tx_errors);
    shell_printf("     rx_errors: %u\r\n", (unsigned)t.rx_errors);
    shell_printf("     rx_missed: %u\r\n", (unsigned)t.rx_missed);
    shell_printf("     align_errors: %u\r\n", (unsigned)t.align_errors);
    shell_printf("     tx_single_collisions: %u\r\n", (unsigned)t.tx_one_collision);
    shell_printf("     tx_multi_collisions: %u\r\n", (unsigned)t.tx_multi_collision);
    shell_printf("     unicast: %llu\r\n", (unsigned long long)t.rx_unicast);
    shell_printf("     broadcast: %llu\r\n", (unsigned long long)t.rx_broadcast);
    shell_printf("     multicast: %u\r\n", (unsigned)t.rx_multicast);
    shell_printf("     tx_aborted: %u\r\n", (unsigned)t.tx_aborted);
    shell_printf("     tx_underrun: %u\r\n", (unsigned)t.tx_underrun);
}
/* ---- end `rtl counters` ---- */

static int rtl_cmd_run(const char *sub);

int cmd_rtl(int argc, char **argv)
{
    const char *sub = argc > 1 ? argv[1] : "status";
    int guard = pcie_c8_mmio_guard("rtl");
    if (guard != PCIE_C8_OK) {
        return guard;
    }
    if (!g_rtl.probed) {
        shell_printf("rtl: RTL8168 not probed (boot decision %d)\r\n",
                     pcie_c8_nic_boot_result());
        return NET_E_NO_DEVICE;
    }
    if (strcmp(sub, "reset") == 0) {
        /* rtl_dev_reset busy-waits ~10 ms; bracketed like the others. */
        if (!g_rtl.opened) {
            shell_printf("rtl: not initialised (net start first)\r\n");
            return NET_E_NOT_INIT;
        }
    }
    if (!tegra_pcie_c8_access_begin()) {
        shell_printf("rtl: C8 link is down (%d)\r\n", TEGRA_PCIE_ERR_NO_LINK);
        return TEGRA_PCIE_ERR_NO_LINK;
    }
    int rc = rtl_cmd_run(sub);
    tegra_pcie_c8_access_end();
    return rc;
}

static int rtl_cmd_run(const char *sub)
{
    if (strcmp(sub, "status") == 0) {
        rtl_cmd_status();
    } else if (strcmp(sub, "stats") == 0) {
        rtl_cmd_stats();
    } else if (strcmp(sub, "counters") == 0) {   /* #25 C3 */
        rtl_cmd_counters();
    } else if (strcmp(sub, "regs") == 0) {
        rtl_dump_mmio(&g_dev.hw, emit_line, NULL);
    } else if (strcmp(sub, "phy") == 0) {
        rtl_dump_phy(&g_dev.hw, emit_line, NULL);
    } else if (strcmp(sub, "ethtool") == 0) {
        rtl_cmd_ethtool();
    } else if (strcmp(sub, "dump") == 0) {
        /* Evidence capture: markers parsed by tools/c2_capture.py. */
        shell_printf("=== rtl:mmio ===\r\n");
        rtl_dump_mmio(&g_dev.hw, emit_line, NULL);
        shell_printf("=== rtl:phy ===\r\n");
        rtl_dump_phy(&g_dev.hw, emit_line, NULL);
        shell_printf("=== rtl:mmd ===\r\n");
        rtl_dump_mmd(&g_dev.hw, emit_line, NULL);
        shell_printf("=== rtl:eee ===\r\n");
        rtl_dump_eee(&g_dev.hw, "eth0", emit_line, NULL);
        shell_printf("=== rtl:eri ===\r\n");
        rtl_dump_eri_1e0(&g_dev.hw, emit_line, NULL);
        shell_printf("=== rtl:ethtool ===\r\n");
        rtl_cmd_ethtool();
        shell_printf("=== rtl:status ===\r\n");
        rtl_cmd_status();
        shell_printf("=== rtl:stats ===\r\n");
        rtl_cmd_stats();
        shell_printf("=== rtl:end ===\r\n");
    } else if (strcmp(sub, "mmd") == 0) {
        rtl_dump_mmd(&g_dev.hw, emit_line, NULL);
    } else if (strcmp(sub, "eee") == 0) {
        rtl_dump_eee(&g_dev.hw, "eth0", emit_line, NULL);
    } else if (strcmp(sub, "reset") == 0) {
        int rc = rtl_dev_reset(&g_dev, RTL_RESET_MANUAL);
        shell_printf("rtl: reset rc %d, state %s\r\n", rc, rtl_state_name(g_dev.state));
        return rc;
    } else {
        shell_printf("usage: rtl [status|stats|counters|regs|phy|mmd|eee|ethtool|dump|reset]\r\n");
        return NET_E_INVAL;
    }
    return 0;
}

#endif /* PLATFORM_JETSON_ORIN_NANO && ENABLE_NETWORKING */
