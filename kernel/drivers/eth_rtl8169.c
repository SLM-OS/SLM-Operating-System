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
 *             and on LinkChg down closes TX and reports the carrier
 *             down (net_driver_link_event_from).
 *   watch     a task every 100 ms: PHYstatus poll (backstop for
 *             LinkChg), the link-down ring reset, the link-up MAC
 *             restart and carrier up, TX timeout / RX stall
 *             detection and the chip reset, all in task context with IRQs
 *             on.
 *
 * C8 guard: every BAR2 access sequence runs inside
 * tegra_pcie_c8_access_begin()/_end() (pcie_tegra194.h), which only
 * opens once C8 is powered, trained, enumerated and self-tested, and
 * which C8 power-off, host init and retrain wait for (or refuse on). A
 * bracket is kept short: shell output is formatted into a buffer under
 * it and printed after it closes, and millisecond waits inside a long
 * sequence (chip open, reset) drop and retake it (mmio_udelay). After
 * `c8 off` the driver goes quiet (carrier down, send NET_E_NO_DEVICE);
 * after `c8 up` the watch task re-opens it (rtl_reopen_decide).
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
#include <stdarg.h>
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
    bool     initialized;       /* DMA memory set up, watch task started */
    bool     watch_started;
    int      last_init_rc;
    struct rtl_reopen reopen;   /* open state per C8 generation, retry policy */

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
    uint32_t open_ms;            /* rtl_open_chip started (now_ms) */
    uint32_t carrier_ms;         /* first carrier up after that open, 0 = none yet */
};

static struct rtl8169_state g_rtl;
static struct rtl_dev g_dev;

static struct rtl_desc *g_tx_desc;
static struct rtl_desc *g_rx_desc;
static uint8_t *g_tally;
static uint8_t *g_tx_buf[RTL_TX_RING_SIZE];
static uint8_t *g_rx_buf[RTL_RX_RING_SIZE];
static uint16_t g_tx_len[RTL_TX_RING_SIZE];
/*
 * Scatter-gather TX (net_driver send_sg) is off: measured on
 * jetson-nano-2 (UEFI-direct, image dce94b2a, iperf3 TCP DUT-TX 20-60 s
 * from test-pc), SG gave 713 Mbit/s at 95 % of a CPU with the TX ring
 * full (tx_busy 4.7 M), the copy path 940.6 Mbit/s at 27 % of a CPU, on
 * both a cold boot and a warm one. Without TSO every frame is two
 * descriptors and two DMA reads over C8's Gen1 x1 link. The core keeps
 * the SG path and its host tests; set to 1 to measure it again.
 * Before turning it on: kernel/net/bulk_xfer.c hands its store pages
 * to tcp_write without copying and may free them once a send stops;
 * with SG the NIC could still be reading them by DMA (#1302).
 */
#ifndef RTL_TX_SG
#define RTL_TX_SG 0
#endif

static void *g_tx_token[RTL_TX_RING_SIZE];
static void *g_tx_pend[2u * RTL_TX_RING_SIZE];

/* -------------------------------------------------------------------------- */
/* Register access (BAR2, Device-nGnRE through vmm.c's RTL8169 window)         */
/* -------------------------------------------------------------------------- */
/*
 * Set when a long sequence dropped its C8 bracket for a millisecond wait
 * and could not take it back (C8 is being powered off): every register
 * access is then skipped (reads all-ones, writes dropped), so the rest of
 * the sequence runs harmlessly to its end and sees a dead chip. Cleared
 * by reopen_clear_lost() inside rtl_reopen_run (with the new bracket and
 * the data-path token held, before the re-probe) and when the chip is
 * opened.
 */
static volatile uint32_t g_c8_lost;
/* Latched when the endpoint has been seen quiesced (PERST# and clocks
 * off) since the last open: the NIC was reset since every held TX frame
 * was posted, so their segments may go back to lwIP even if C8 is
 * powered again without becoming usable (`c8 up noenum`). Cleared by a
 * successful open. */
static volatile uint32_t g_quiesced_since_open;

static bool mmio_ok(void)
{
    return __atomic_load_n(&g_c8_lost, __ATOMIC_ACQUIRE) == 0;
}

static uint8_t mmio_rd8(void *ctx, uint32_t off)
{
    return mmio_ok() ? *(volatile uint8_t *)((uintptr_t)ctx + off) : 0xFFu;
}

static uint16_t mmio_rd16(void *ctx, uint32_t off)
{
    return mmio_ok() ? *(volatile uint16_t *)((uintptr_t)ctx + off) : 0xFFFFu;
}

static uint32_t mmio_rd32(void *ctx, uint32_t off)
{
    return mmio_ok() ? *(volatile uint32_t *)((uintptr_t)ctx + off) : 0xFFFFFFFFu;
}

static void mmio_wr8(void *ctx, uint32_t off, uint8_t v)
{
    if (mmio_ok()) {
        *(volatile uint8_t *)((uintptr_t)ctx + off) = v;
    }
}

static void mmio_wr16(void *ctx, uint32_t off, uint16_t v)
{
    if (mmio_ok()) {
        *(volatile uint16_t *)((uintptr_t)ctx + off) = v;
    }
}

static void mmio_wr32(void *ctx, uint32_t off, uint32_t v)
{
    if (mmio_ok()) {
        *(volatile uint32_t *)((uintptr_t)ctx + off) = v;
    }
}

/*
 * Waits of 1 ms or more only happen in long task-context sequences (chip
 * open, reset, PHY polls), each of which runs inside exactly one C8
 * bracket taken by this file; the data path and the IRQ never wait. Such
 * a wait drops the bracket and takes it back, so C8 power-off is never
 * held for longer than one register burst. If it cannot be taken back
 * within 250 ms (longer than C8's 200 ms drain bound: a refused power-off
 * restores C8 within that time) C8 is going away: the sequence carries on
 * with register access disabled, and a bracket is still held on return so
 * the caller's access_end() balances.
 */
static void mmio_udelay(void *ctx, uint32_t us)
{
    (void)ctx;
    if (us < 1000u || !mmio_ok()) {
        timer_busy_wait_us(us);
        return;
    }
    tegra_pcie_c8_access_end();
    timer_busy_wait_us(us);
    for (int i = 0; i < 250; i++) {
        if (tegra_pcie_c8_access_begin()) {
            return;
        }
        timer_busy_wait_us(1000);
    }
    __atomic_store_n(&g_c8_lost, 1, __ATOMIC_RELEASE);
    /* Keep the caller's begin/end pairing (no access is made). */
    tegra_pcie_c8_access_hold();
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
_Static_assert((RTL_TX_RING_SIZE + RTL_RX_RING_SIZE) % RTL_BUF_PER_CHUNK == 0,
               "packet buffers fill whole 64 KB chunks");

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
static int rtl_reopen_locked(void);
static void init_lock(void);
static void init_unlock(void);

static uint32_t now_ms(void)
{
    uint64_t f = timer_get_frequency();
    return f != 0 ? (uint32_t)(timer_get_count() / (f / 1000u)) : 0u;
}

static bool dev_running(void)
{
    uint32_t st = __atomic_load_n(&g_dev.state, __ATOMIC_ACQUIRE);
    return st == RTL_ST_RUNNING || st == RTL_ST_RESETTING;
}

static void rtl_watch_step(void)
{
    if (!g_rtl.initialized) {
        return;
    }
    /* g_rtl.reopen is shared with init and `rtl reset`: all three change
     * it under init_lock. */
    init_lock();
    bool usable = tegra_pcie_c8_access_begin();
    uint32_t gen = tegra_pcie_c8_generation();
    uint32_t now = now_ms();
    enum rtl_reopen_act act = rtl_reopen_decide(&g_rtl.reopen, usable, gen, dev_running(), now);
    if (act == RTL_REOPEN_WATCH) {
        (void)rtl_dev_watch(&g_dev, now);
    }
    if (usable) {
        tegra_pcie_c8_access_end();
    }
    if (act == RTL_REOPEN_MARK_DOWN) {
        /* C8 powered off, being re-trained or not enumerated: no register
         * access; the carrier is reported gone once. Held TX segments stay
         * held until the endpoint is quiesced (tx_reap) or re-opened. */
        rtl_dev_mark_down(&g_dev);
        if (tegra_pcie_c8_endpoint_quiesced()) {
            __atomic_store_n(&g_quiesced_since_open, 1, __ATOMIC_RELEASE);
        }
    } else if (act == RTL_REOPEN_TRY) {
        (void)rtl_reopen_locked();
    }
    init_unlock();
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
    case RTL_E_NO_CARRIER:  return NET_E_LINK_DOWN;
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
static bool rtl8169_probe_locked(void);

/* Open (or re-open) the chip for C8 generation `gen`; access bracket
 * held by the caller. The result goes to the re-open policy, which says
 * whether it is worth a log line (first failure / give-up / recovery). */
static int rtl_open_chip(uint32_t gen)
{
    __atomic_store_n(&g_c8_lost, 0, __ATOMIC_RELEASE);
    uint32_t t_open = now_ms();
    __atomic_store_n(&g_rtl.carrier_ms, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_rtl.open_ms, t_open != 0 ? t_open : 1u, __ATOMIC_RELEASE);
    int mrc = tegra_pcie_c8_msi_set_handler(0, rtl_msi_handler, &g_dev);
    int rc = rtl_dev_open(&g_dev);
    if (rc == RTL_OK && !mmio_ok()) {
        rc = RTL_E_DEAD;               /* C8 went away during the open */
    }
    g_rtl.last_init_rc = rc;
    bool log = rtl_reopen_done(&g_rtl.reopen, gen, rc == RTL_OK, now_ms());
    if (rc != RTL_OK) {
        if (log) {
            ERROR("rtl8168: open for C8 generation %u failed (%d, state %s), attempt %u of %u",
                  (unsigned)gen, rc, rtl_state_name(g_dev.state),
                  (unsigned)g_rtl.reopen.attempts, (unsigned)RTL_REOPEN_MAX);
        }
        return rc;
    }
    __atomic_store_n(&g_quiesced_since_open, 0, __ATOMIC_RELEASE);
    if (log) {
        INFO("rtl8168: recovered for C8 generation %u", (unsigned)gen);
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
    /* #1347: each refusal names its reason. A test kernel's init failed
     * with no line beyond "Failed to initialize network driver". */
    if (!g_rtl.probed) {
        WARN("rtl8168: init refused: no RTL8168 was probed on C8");
        return NET_E_NO_DEVICE;
    }
    if (g_rtl.initialized) {
        /* Already set up (a second attach, or net restart): the watch
         * task owns (re-)opening the chip from here on. */
        return g_rtl.reopen.open ? NET_OK : NET_E_NO_DEVICE;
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
    g_dev.tx_token = g_tx_token;
    g_dev.tx_pend = g_tx_pend;
    g_dev.tx_pend_cap = 2u * RTL_TX_RING_SIZE;
    g_dev.tx_release = net_driver_tx_release;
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
        WARN("rtl8168: init refused: C8 not usable (powered=%d link_up=%d)",
             tegra_pcie_c8_is_powered() ? 1 : 0, tegra_pcie_c8_link_is_up() ? 1 : 0);
        return NET_E_NO_DEVICE;
    }
    rc = rtl_open_chip(tegra_pcie_c8_generation());
    tegra_pcie_c8_access_end();
    g_rtl.initialized = true;          /* DMA kept; the watch task retries */

    if (!g_rtl.watch_started) {
        struct task *t = task_create("rtl_watch", rtl_watch_task, NULL);
        if (t != NULL) {
            scheduler_add_task(t);
            g_rtl.watch_started = true;
        } else {
            WARN("rtl8168: no watch task: link polling and recovery are off");
        }
    }
    return map_rc(rc);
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

/* Re-open ops for rtl_reopen_run: a new C8 generation (BAR2 from the new
 * enumeration), or a chip left down or dead at the current one. */
static void reopen_clear_lost(void)
{
    __atomic_store_n(&g_c8_lost, 0, __ATOMIC_RELEASE);
}

static void reopen_log_probe_failure(uint32_t gen, uint32_t attempts)
{
    WARN("rtl8168: re-probe for C8 generation %u failed, attempt %u of %u", (unsigned)gen,
         (unsigned)attempts, (unsigned)RTL_REOPEN_MAX);
}

static const struct rtl_reopen_ops g_reopen_ops = {
    .begin = tegra_pcie_c8_access_begin,
    .end = tegra_pcie_c8_access_end,
    .clear_lost = reopen_clear_lost,
    .probe = rtl8169_probe_locked,
    .open = rtl_open_chip,
    .log_probe_failure = reopen_log_probe_failure,
};

/* One re-open attempt (rtl_reopen_run); init_lock held by the caller. */
static int rtl_reopen_locked(void)
{
    return rtl_reopen_run(&g_dev, &g_rtl.reopen, &g_reopen_ops, tegra_pcie_c8_generation(),
                          now_ms());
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
        /* No usable C8 (no register access). Segments of frames still in
         * the ring go back to lwIP only once the endpoint is held in
         * reset with its clocks gated: during a power-off's drain window,
         * or a refused power-off, the NIC may still DMA them. */
        rtl_dev_mark_down(&g_dev);
        if (tegra_pcie_c8_endpoint_quiesced()) {
            __atomic_store_n(&g_quiesced_since_open, 1, __ATOMIC_RELEASE);
        }
        if (__atomic_load_n(&g_quiesced_since_open, __ATOMIC_ACQUIRE) != 0) {
            rtl_dev_tx_drop_held(&g_dev);
        }
        return;
    }
    (void)rtl_dev_tx_reap(&g_dev);
    tegra_pcie_c8_access_end();
}

#if RTL_TX_SG
static int rtl8169_drv_send_sg(const struct net_tx_seg *segs, unsigned nseg, size_t total,
                               void *token)
{
    if (nseg == 0 || nseg > RTL_TX_MAX_SEGS) {
        return NET_E_INVAL;
    }
    if (total > RTL_TX_MAX_FRAME) {
        return NET_E_TOO_LARGE;
    }
    struct rtl_tx_seg s[RTL_TX_MAX_SEGS];
    for (unsigned i = 0; i < nseg; i++) {
        s[i].data = segs[i].data;
        s[i].len = segs[i].len;
    }
    if (!tegra_pcie_c8_access_begin()) {
        return NET_E_NO_DEVICE;
    }
    int rc = rtl_dev_send_sg(&g_dev, s, nseg, total, token);
    tegra_pcie_c8_access_end();
    return rc == RTL_TX_HELD ? NET_TX_HELD : map_rc(rc);
}
#endif

static void rtl8169_drv_get_mac(uint8_t mac[6])
{
    const uint8_t *src = g_rtl.reopen.open ? g_dev.mac :
                         (g_rtl.probe_mac_valid ? g_rtl.probe_mac : NULL);
    for (int i = 0; i < 6; i++) {
        mac[i] = src != NULL ? src[i] : 0;
    }
}

/* Carrier contract: cached value only (set by the IRQ handler and the
 * watch task), no MMIO. */
static bool rtl8169_drv_link_status(void)
{
    return tegra_pcie_c8_link_is_up() && rtl_dev_carrier(&g_dev);
}

static const struct net_driver rtl8169_driver = {
    .tx_depth    = RTL_TX_RING_SIZE,
    .name        = "rtl8168",
    .iface       = NET_IF_ETH,     /* "eth0" */
    /* TX: the NIC fills the IPv4 header and TCP/UDP checksums. RX: the
     * NIC checks the IPv4 header of every IPv4 frame, so lwIP may skip
     * that; it cannot check TCP/UDP inside IP fragments, and the
     * contract has no per-packet "verified" flag, so lwIP keeps checking
     * TCP/UDP (frames the NIC flags bad are still dropped in recv). */
    .features    = NET_DRV_F_TX_CSUM_IP | NET_DRV_F_TX_CSUM_TCP | NET_DRV_F_TX_CSUM_UDP |
                   NET_DRV_F_RX_CSUM_IP,
    .init        = rtl8169_drv_init,
    .send        = rtl8169_drv_send,
    .recv        = rtl8169_drv_recv,
    .get_mac     = rtl8169_drv_get_mac,
    .link_status = rtl8169_drv_link_status,
    .tx_reap     = rtl8169_drv_tx_reap,
#if RTL_TX_SG
    .send_sg     = rtl8169_drv_send_sg,
#endif
};

static void rtl_link_event(bool up)
{
    if (up && __atomic_load_n(&g_rtl.carrier_ms, __ATOMIC_ACQUIRE) == 0) {
        uint32_t t = now_ms();
        __atomic_store_n(&g_rtl.carrier_ms, t != 0 ? t : 1u, __ATOMIC_RELEASE);
    }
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
    if (pcie_c8_mmio_check() != PCIE_C8_OK || !tegra_pcie_c8_powered_begin()) {
        g_rtl.rc_alive = false;
        return;
    }
    /* Powered bracket (slmos-review W1): a concurrent `c8 off` drains
     * it instead of gating the clocks between the check and the reads. */
    g_rtl.appl_ctrl  = appl_read32(APPL_CTRL);
    g_rtl.appl_debug = appl_read32(APPL_DEBUG);

    uint32_t dev_vendor = dbi_read32(0x00);
    tegra_pcie_c8_access_end();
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
    /* Rebinding the register window (g_io.ctx, rtl_hw_rebind) is only
     * safe while nothing else uses it: the first probe, or a re-probe with
     * the chip DOWN and the data-path token held (rtl_reopen_run). */
    uint32_t st = __atomic_load_n(&g_dev.state, __ATOMIC_ACQUIRE);
    if (g_rtl.probed && st != RTL_ST_DOWN && st != RTL_ST_DEAD) {
        WARN("rtl8168: re-probe refused while the chip is %s", rtl_state_name(st));
        return false;
    }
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
    if (g_rtl.probed) {
        rtl_hw_rebind(&g_dev.hw, &g_io);
    } else {
        rtl_hw_bind(&g_dev.hw, &g_io);
    }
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
    if (g_rtl.reopen.open) {
        return g_dev.mac;
    }
    return g_rtl.probe_mac_valid ? g_rtl.probe_mac : NULL;
}

bool rtl8169_get_link_up(void) { return rtl8169_drv_link_status(); }

/* -------------------------------------------------------------------------- */
/* `rtl` shell command                                                         */
/* -------------------------------------------------------------------------- */
/*
 * Output of `rtl` is formatted into this buffer while the C8 bracket and
 * the diagnostic token are held (register snapshots take milliseconds),
 * then printed after both are released: printing ~170 lines at 115200
 * baud takes ~0.5 s, longer than C8 power-off's 200 ms drain bound.
 * `rtl` is a serialised (mutating) shell command, so one buffer serves.
 */
static char g_out[32768];
static size_t g_out_n;
static bool g_out_truncated;

static void rtl_out(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    size_t room = sizeof(g_out) - g_out_n;
    int n = room > 1 ? uart_vsnprintf(g_out + g_out_n, room, fmt, ap) : -1;
    va_end(ap);
    if (n < 0 || (size_t)n >= room) {
        g_out_truncated = true;
        g_out_n = sizeof(g_out) - 1;
    } else {
        g_out_n += (size_t)n;
    }
}

static void rtl_out_flush(void)
{
    g_out[g_out_n] = '\0';
    shell_puts(g_out);
    if (g_out_truncated) {
        shell_puts("rtl: output truncated\r\n");
    }
    g_out_n = 0;
    g_out_truncated = false;
}

static void emit_line(void *ctx, const char *line)
{
    (void)ctx;
    rtl_out("%s\r\n", line);
}

static void rtl_cmd_status(void)
{
    const struct rtl_chip *c = &g_dev.hw.chip;
    struct rtl_link l = rtl_link_decode(g_dev.phystatus);
    /* TxConfig read now while the chip runs (duplex bits follow the
     * link); otherwise the value read at probe. */
    bool live = dev_running();
    uint32_t txc = live ? g_io.rd32(g_io.ctx, RTL_TXCONFIG) : c->txconfig;
    rtl_out("chip:      %s, TxConfig 0x%08x (%s), XID 0x%03x, r8168 CFG_METHOD_%u, "
            "r8169 VER_%u\r\n",
                 c->name, (unsigned)txc, live ? "now" : "at probe", (unsigned)c->xid,
                 (unsigned)c->r8168_cfg, (unsigned)c->r8169_mac_ver);
    rtl_out("pci:       %04x:%04x rev %02x, BAR2 0x%llx, BAR4 0x%llx, DevCtl 0x%04x (MRRS %u)\r\n",
                 g_rtl.pci_vendor, g_rtl.pci_device, g_rtl.pci_revision,
                 (unsigned long long)g_rtl.bar2, (unsigned long long)g_rtl.bar4,
                 g_rtl.pcie_devctl, 128u << ((g_rtl.pcie_devctl >> 12) & 7u));
    const uint8_t *m = rtl8169_get_mac_address();
    if (m != NULL) {
        rtl_out("mac:       %02x:%02x:%02x:%02x:%02x:%02x\r\n",
                     m[0], m[1], m[2], m[3], m[4], m[5]);
    }
    rtl_out("state:     %s (init rc %d), registered %s (eth0)\r\n",
                 rtl_state_name(g_dev.state), g_rtl.last_init_rc,
                 g_rtl.registered ? "yes" : "no");
    rtl_out("link:      %s", l.up ? "up" : "down");
    if (l.up) {
        rtl_out(" %u Mb/s %s duplex, pause tx %s rx %s", l.speed_mbps,
                     l.full_duplex ? "full" : "half", l.tx_pause ? "on" : "off",
                     l.rx_pause ? "on" : "off");
    }
    rtl_out(" (PHYstatus 0x%02x), carrier %s\r\n", (unsigned)g_dev.phystatus,
                 rtl_dev_carrier(&g_dev) ? "on" : "off");
    uint32_t oms = __atomic_load_n(&g_rtl.open_ms, __ATOMIC_ACQUIRE);
    uint32_t cms = __atomic_load_n(&g_rtl.carrier_ms, __ATOMIC_ACQUIRE);
    if (oms != 0 && cms != 0) {
        rtl_out("link-up:   first carrier %u ms after the driver opened the chip\r\n",
                (unsigned)(cms - oms));
    } else if (oms != 0) {
        rtl_out("link-up:   no carrier since the driver opened the chip\r\n");
    }
    rtl_out("rings:     tx %u (cur %u dirty %u) rx %u (cur %u), irq masked %u\r\n",
                 g_dev.tx.count, g_dev.tx.cur, g_dev.tx.dirty, g_dev.rx.count,
                 g_dev.rx.cur, (unsigned)g_dev.irq_masked);
    rtl_out("msi:       vector 0 deliveries %u\r\n", (unsigned)tegra_pcie_c8_msi_count());
    if (dev_running()) {
        /* Read again now: tells a readback that depends on the PHY's
         * state (no cable at open) from code that is really absent. */
        rtl_out("phy mcu:   code version 0x%04x at open, 0x%04x now (r8168 expects 0x0083; "
                "SLM-OS loads no PHY code)\r\n",
                (unsigned)g_rtl.phy_mcu_ver, (unsigned)rtl_hw_phy_mcu_code_ver(&g_dev.hw));
    } else {
        rtl_out("phy mcu:   code version 0x%04x at open (r8168 expects 0x0083; SLM-OS loads "
                "no PHY code)\r\n", (unsigned)g_rtl.phy_mcu_ver);
    }
    rtl_out("reset:     last %s rc %d\r\n", rtl_reset_reason_name(g_dev.last_reset_reason),
                 g_dev.last_reset_rc);
}

static void rtl_cmd_stats(void)
{
    const struct rtl_stats *s = &g_dev.st;
    rtl_out("rx_packets %llu rx_bytes %llu tx_packets %llu tx_bytes %llu\r\n",
                 (unsigned long long)s->rx_packets, (unsigned long long)s->rx_bytes,
                 (unsigned long long)s->tx_packets, (unsigned long long)s->tx_bytes);
    rtl_out("rx_errors %llu rx_crc_errors %llu rx_length_errors %llu rx_dropped %llu "
                 "rx_vlan_dropped %llu rx_csum_hw_bad %llu rx_budget_stops %llu\r\n",
                 (unsigned long long)s->rx_errors, (unsigned long long)s->rx_crc_errors,
                 (unsigned long long)s->rx_length_errors, (unsigned long long)s->rx_dropped,
                 (unsigned long long)s->rx_vlan_dropped, (unsigned long long)s->rx_csum_hw_bad,
                 (unsigned long long)s->rx_budget_stops);
    rtl_out("tx_busy %llu tx_doorbell_kicks %llu tx_csum_offloaded %llu tx_sg_frames %llu "
                 "tx_sg_flattened %llu tx_pend_overflow %llu\r\n",
                 (unsigned long long)s->tx_busy, (unsigned long long)s->tx_doorbell_kicks,
                 (unsigned long long)s->tx_csum_offloaded, (unsigned long long)s->tx_sg_frames,
                 (unsigned long long)s->tx_sg_flattened, (unsigned long long)s->tx_pend_overflow);
    rtl_out("irqs %llu spurious %llu rx_fifo_over %llu rx_desc_unavail %llu "
                 "linkchg %llu syserr %llu rx_err %llu tx_err %llu\r\n",
                 (unsigned long long)s->irqs, (unsigned long long)s->irqs_spurious,
                 (unsigned long long)s->irq_rx_fifo_over,
                 (unsigned long long)s->irq_rx_desc_unavail,
                 (unsigned long long)s->irq_linkchg, (unsigned long long)s->irq_syserr,
                 (unsigned long long)s->irq_rx_err, (unsigned long long)s->irq_tx_err);
    rtl_out("link_up_events %llu link_down_events %llu link_resets %llu "
                 "tx_no_carrier %llu\r\n",
                 (unsigned long long)s->link_up_events, (unsigned long long)s->link_down_events,
                 (unsigned long long)s->link_resets, (unsigned long long)s->tx_no_carrier);
    rtl_out("resets %llu tx_timeouts %llu rx_stalls %llu reset_failures %llu "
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
    rtl_out("\t%s", label);
    if (n == 0) {
        rtl_out("Not reported\r\n");
        return;
    }
    for (int i = 0; i < n; i++) {
        if (i != 0 && (i % 2) == 0) {
            rtl_out("\r\n\t%s", pad);
        } else if (i != 0) {
            rtl_out(" ");
        }
        rtl_out("%s", m[i]);
    }
    rtl_out("\r\n");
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
    rtl_out("Settings for eth0:\r\n");
    rtl_out("\tSupported ports: [ TP ]\r\n");
    link_modes("Supported link modes:   ", "                        ", 0x01E0u, 0x0200u, false);
    rtl_out("\tSupported pause frame use: Symmetric Receive-only\r\n");
    rtl_out("\tSupports auto-negotiation: Yes\r\n");
    rtl_out("\tSupported FEC modes: Not reported\r\n");
    link_modes("Advertised link modes:  ", "                        ", adv, gctl, false);
    rtl_out("\tAdvertised pause frame use: %s\r\n", pause_str(adv));
    rtl_out("\tAdvertised auto-negotiation: %s\r\n", (bmcr & 0x1000u) ? "Yes" : "No");
    rtl_out("\tAdvertised FEC modes: Not reported\r\n");
    if (l.up) {
        link_modes("Link partner advertised link modes:  ",
                   "                                     ", lpa, gsts, true);
        rtl_out("\tLink partner advertised pause frame use: %s\r\n", pause_str(lpa));
        rtl_out("\tLink partner advertised auto-negotiation: %s\r\n",
                     (aner & 0x0001u) ? "Yes" : "No");
        rtl_out("\tLink partner advertised FEC modes: Not reported\r\n");
        rtl_out("\tSpeed: %uMb/s\r\n", l.speed_mbps);
        rtl_out("\tDuplex: %s\r\n", l.full_duplex ? "Full" : "Half");
    } else {
        rtl_out("\tSpeed: Unknown!\r\n");
        rtl_out("\tDuplex: Unknown! (255)\r\n");
    }
    rtl_out("\tAuto-negotiation: %s\r\n", (bmcr & 0x1000u) ? "on" : "off");
    rtl_out("\tPort: Twisted Pair\r\n");
    rtl_out("\tPHYAD: 0\r\n");
    rtl_out("\tTransceiver: internal\r\n");
    if (l.up) {
        rtl_out("\tMDI-X: %s\r\n", (physr & 0x0002u) ? "off" : "on");
    }
    /* Wake-on-LAN: SLM-OS configures none (no suspend/shutdown path
     * with PME) and disarms what firmware left at open
     * (rtl_hw_wol_disable); the Wake-on line is decoded from the
     * registers like r8168 rtl8168_get_hw_wol, so it reads "d". */
    char wol[8];
    rtl_wol_string(hw, wol, sizeof(wol));
    rtl_out("\tSupports Wake-on: d\r\n");
    rtl_out("\tWake-on: %s\r\n", wol);
    rtl_out("\tLink detected: %s\r\n", l.up ? "yes" : "no");
    rtl_out("\r\n");
    rtl_out("driver: eth_rtl8169\r\n");
    rtl_out("version: 25.2\r\n");
    rtl_out("firmware-version: \r\n");
    rtl_out("expansion-rom-version: \r\n");
    rtl_out("bus-info: 0008:01:00.0\r\n");
    rtl_out("supports-statistics: yes\r\n");
    rtl_out("supports-test: no\r\n");
    rtl_out("supports-eeprom-access: no\r\n");
    rtl_out("supports-register-dump: yes\r\n");
    rtl_out("supports-priv-flags: no\r\n");
    rtl_out("\r\n");
    rtl_out("netlink error: Operation not supported\r\n");
    rtl_out("\r\n");
    rtl_out("Ring parameters for eth0:\r\n");
    rtl_out("Pre-set maximums:\r\n");
    rtl_out("RX:\t\t%u\r\n", (unsigned)RTL_RING_MAX);
    rtl_out("RX Mini:\tn/a\r\n");
    rtl_out("RX Jumbo:\tn/a\r\n");
    rtl_out("TX:\t\t%u\r\n", (unsigned)RTL_RING_MAX);
    rtl_out("Current hardware settings:\r\n");
    rtl_out("RX:\t\t%u\r\n", g_dev.rx.count);
    rtl_out("RX Mini:\tn/a\r\n");
    rtl_out("RX Jumbo:\tn/a\r\n");
    rtl_out("TX:\t\t%u\r\n", g_dev.tx.count);
    rtl_out("\r\n");
    uint16_t cp = (uint16_t)g_io.rd16(g_io.ctx, RTL_CPLUSCMD);
    /* rx-checksumming: the NIC checks every frame (CPlusCmd RxChkSum);
     * the stack uses the IPv4-header result, and frames the NIC flags bad
     * are dropped. TCP/UDP are verified again in software (fragments). */
    bool rx_cs = g_dev.cfg.rx_csum && (cp & RTL_CPCMD_RXCHKSUM) != 0;
    rtl_out("rx-checksumming: %s\r\n", rx_cs ? "on" : "off");
    rtl_out("tx-checksumming: %s\r\n", g_dev.cfg.tx_csum ? "on" : "off");
    rtl_out("\ttx-checksum-ipv4: %s\r\n", g_dev.cfg.tx_csum ? "on" : "off");
    /* lwIP is built IPv4-only (LWIP_IPV6 0): the descriptor IPv6 path is
     * compiled and host-tested but no IPv6 frame ever reaches it. */
    rtl_out("\ttx-checksum-ipv6: off [fixed]\r\n");
    /* Scatter-gather through net_driver send_sg only with RTL_TX_SG (off:
     * slower without TSO, see RTL_TX_SG); lwIP builds no segment larger
     * than the MSS (no TSO) and has no GRO. */
    rtl_out("scatter-gather: %s\r\n", RTL_TX_SG ? "on" : "off [fixed]");
    rtl_out("\ttx-scatter-gather: %s\r\n", RTL_TX_SG ? "on" : "off [fixed]");
    rtl_out("tcp-segmentation-offload: off [fixed]\r\n");
    rtl_out("generic-segmentation-offload: off [fixed]\r\n");
    rtl_out("generic-receive-offload: off [fixed]\r\n");
    /* Not switchable (no VLAN stack); tagged frames are filtered by
     * VID in recv. */
    rtl_out("rx-vlan-offload: %s [fixed]\r\n", (cp & RTL_CPCMD_RXVLAN) ? "on" : "off");
    /* lwIP is built without VLAN tagging (ETHARP_SUPPORT_VLAN 0), so no
     * frame ever asks for a tag: insertion cannot be used. */
    rtl_out("tx-vlan-offload: off [fixed]\r\n");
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
    if (!g_rtl.reopen.open || g_tally == NULL) {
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
/* Runs inside cmd_rtl's short C8 bracket and diagnostic token; output
 * goes to the format buffer and is printed after both are released. */
static void rtl_cmd_counters(void)
{
    struct rtl_stats snap = g_dev.st;   /* driver view, then the tally */
    uint64_t t0 = timer_get_count();
    struct rtl_tally t;
    int rc = rtl_tally_dump(&t);
    uint64_t gap_us = (timer_get_count() - t0) * 1000000u / timer_get_frequency();
    if (rc != 0) {
        rtl_out("rtl: tally dump failed (%d)\r\n", rc);
        return;
    }
    const struct rtl_stats *s = &snap;
    bool up = rtl_dev_link_up(&g_dev);
    /* Carrier transitions as Linux's `transns` (carrier_changes): the
     * eth0 netif's link up + down transitions; frames dropped for no
     * carrier as TX "dropped". n/a = not tracked by this driver. */
    struct net_link_stats ls;
    struct net_stats ns;
    uint64_t transns = 0;
    if (net_get_link_stats_if(NET_IF_ETH, &ls) == 0) {
        transns = (uint64_t)ls.up_transitions + ls.down_transitions;
    }
    net_get_stats_if(NET_IF_ETH, &ns);
    rtl_out("# synthesised: driver counters in the ip -s -s link layout, then the NIC "
                 "tally in the ethtool -S layout, read %llu us apart; the tally also counts "
                 "frames still in the RX ring or not yet reaped; n/a = not tracked\r\n",
                 (unsigned long long)gap_us);
    rtl_out("3: eth0: <BROADCAST,MULTICAST,UP%s> mtu 1500 qdisc none state %s mode DEFAULT "
                 "group default qlen %u\r\n",
                 up ? ",LOWER_UP" : "", up ? "UP" : "DOWN", (unsigned)g_dev.tx.count);
    rtl_out("    link/ether %02x:%02x:%02x:%02x:%02x:%02x brd ff:ff:ff:ff:ff:ff\r\n",
                 g_dev.mac[0], g_dev.mac[1], g_dev.mac[2], g_dev.mac[3], g_dev.mac[4],
                 g_dev.mac[5]);
    rtl_out("    RX:   bytes  packets errors dropped  missed   mcast\r\n");
    rtl_out("    %llu %llu %llu %llu %u %u\r\n",
                 (unsigned long long)s->rx_bytes, (unsigned long long)s->rx_packets,
                 (unsigned long long)s->rx_errors, (unsigned long long)s->rx_dropped,
                 (unsigned)t.rx_missed, (unsigned)t.rx_multicast);
    rtl_out("    RX errors:    length    crc   frame    fifo overrun\r\n");
    rtl_out("                  %llu %llu %u %llu n/a\r\n",
                 (unsigned long long)s->rx_length_errors,
                 (unsigned long long)s->rx_crc_errors, (unsigned)t.align_errors,
                 (unsigned long long)s->irq_rx_fifo_over);
    rtl_out("    TX:   bytes  packets errors dropped carrier collsns\r\n");
    rtl_out("    %llu %llu %llu %llu n/a %u\r\n",
                 (unsigned long long)s->tx_bytes, (unsigned long long)s->tx_packets,
                 (unsigned long long)t.tx_errors, (unsigned long long)ns.tx_no_carrier,
                 (unsigned)(t.tx_one_collision + t.tx_multi_collision));
    rtl_out("    TX errors:   aborted   fifo  window heartbt transns\r\n");
    rtl_out("                 %u %u n/a n/a %llu\r\n", (unsigned)t.tx_aborted,
                 (unsigned)t.tx_underrun, (unsigned long long)transns);
    rtl_out("NIC statistics:\r\n");
    rtl_out("     tx_packets: %llu\r\n", (unsigned long long)t.tx_packets);
    rtl_out("     rx_packets: %llu\r\n", (unsigned long long)t.rx_packets);
    rtl_out("     tx_errors: %llu\r\n", (unsigned long long)t.tx_errors);
    rtl_out("     rx_errors: %u\r\n", (unsigned)t.rx_errors);
    rtl_out("     rx_missed: %u\r\n", (unsigned)t.rx_missed);
    rtl_out("     align_errors: %u\r\n", (unsigned)t.align_errors);
    rtl_out("     tx_single_collisions: %u\r\n", (unsigned)t.tx_one_collision);
    rtl_out("     tx_multi_collisions: %u\r\n", (unsigned)t.tx_multi_collision);
    rtl_out("     unicast: %llu\r\n", (unsigned long long)t.rx_unicast);
    rtl_out("     broadcast: %llu\r\n", (unsigned long long)t.rx_broadcast);
    rtl_out("     multicast: %u\r\n", (unsigned)t.rx_multicast);
    rtl_out("     tx_aborted: %u\r\n", (unsigned)t.tx_aborted);
    rtl_out("     tx_underrun: %u\r\n", (unsigned)t.tx_underrun);
}
/* ---- end `rtl counters` ---- */

static int rtl_cmd_run(const char *sub);

/* One short bracket + diagnostic token around a PHY power write. */
static bool linkflap_phy_power(bool on)
{
    if (!tegra_pcie_c8_access_begin()) {
        return false;
    }
    bool ok = rtl_dev_diag_begin(&g_dev);
    if (ok) {
        rtl_hw_phy_power(&g_dev.hw, on);
        rtl_dev_diag_end(&g_dev);
    }
    tegra_pcie_c8_access_end();
    return ok;
}

/* A 60-byte frame to the broadcast address with the IEEE local
 * experimental ethertype 0x88B5 (nothing on the LAN acts on it). */
static int linkflap_send_test_frame(void)
{
    uint8_t f[60];
    memset(f, 0, sizeof(f));
    memset(f, 0xFF, 6);
    memcpy(f + 6, g_dev.mac, 6);
    f[12] = 0x88;
    f[13] = 0xB5;
    memcpy(f + 14, "slmos-linkflap", 14);
    for (int i = 0; i < 100; i++) {
        if (!tegra_pcie_c8_access_begin()) {
            return RTL_E_DEAD;
        }
        int rc = rtl_dev_send(&g_dev, f, sizeof(f));
        tegra_pcie_c8_access_end();
        if (rc != RTL_E_BUSY) {
            return rc;
        }
        task_sleep_ms(1);
    }
    return RTL_E_BUSY;
}

/*
 * `rtl linkflap <down_ms> [tx <n>]`: drop the carrier by powering the
 * PHY down (BMCR PDOWN) for down_ms, optionally post n test frames while
 * it is down, power it up again and time the recovery: PHY link up,
 * carrier reported to the stack, and the first test frame sent after
 * that completing. Runs in the shell task; holds no bracket or token
 * while it waits.
 */
static int rtl_cmd_linkflap(uint32_t down_ms, uint32_t ntx)
{
    const struct rtl_stats *s = &g_dev.st;
    uint64_t resets0 = s->resets, tmo0 = s->tx_timeouts;
    if (!linkflap_phy_power(false)) {
        shell_printf("rtl: linkflap: busy or C8 not usable\r\n");
        return NET_E_BUSY;
    }
    uint32_t t0 = now_ms();
    while (rtl8169_drv_link_status() && now_ms() - t0 < 2000u) {
        task_sleep_ms(5);
    }
    uint32_t t_down = now_ms() - t0;
    int posted = 0, last_rc = RTL_OK;
    for (uint32_t i = 0; i < ntx; i++) {
        last_rc = linkflap_send_test_frame();
        if (last_rc == RTL_OK) {
            posted++;
        }
    }
    while (now_ms() - t0 < down_ms) {
        task_sleep_ms(10);
    }
    /* The power-up must not be lost: a busy token or a C8 power-off
     * would leave the PHY powered down. Retry for up to 1 s. */
    bool powered = false;
    for (int i = 0; i < 100 && !powered; i++) {
        powered = linkflap_phy_power(true);
        if (!powered) {
            task_sleep_ms(10);
        }
    }
    if (!powered) {
        /* `rtl reset` keeps the PHY as it is; a full re-open resets it
         * (BMCR reset clears PDOWN). */
        shell_printf("rtl: linkflap: could not power the PHY up again; `c8 up` re-opens the "
                     "chip and resets the PHY\r\n");
        return NET_E_BUSY;
    }
    uint32_t t1 = now_ms();
    uint32_t t_phy = 0, t_carrier = 0, t_tx = 0;
    uint64_t txp = 0;
    bool sent = false;
    while (now_ms() - t1 < 10000u) {
        uint32_t t = now_ms() - t1;
        if (t_phy == 0 && rtl_link_decode(g_dev.phystatus).up &&
            __atomic_load_n(&g_dev.link_up, __ATOMIC_ACQUIRE) != 0) {
            t_phy = t ? t : 1;
        }
        if (t_carrier == 0 && rtl8169_drv_link_status()) {
            t_carrier = t ? t : 1;
        }
        if (t_carrier != 0 && !sent) {
            txp = __atomic_load_n(&s->tx_packets, __ATOMIC_ACQUIRE);
            sent = linkflap_send_test_frame() == RTL_OK;
        }
        if (sent && __atomic_load_n(&s->tx_packets, __ATOMIC_ACQUIRE) > txp) {
            t_tx = t ? t : 1;
            break;
        }
        task_sleep_ms(2);
    }
    shell_printf("rtl: linkflap down %u ms (carrier lost after %u ms), posted %d of %u while "
                 "down (last rc %d)\r\n",
                 (unsigned)down_ms, (unsigned)t_down, posted, (unsigned)ntx, last_rc);
    shell_printf("rtl: linkflap after power-up: phy up %u ms, carrier %u ms, first tx done "
                 "%u ms (0 = not within 10 s); resets +%llu, tx_timeouts +%llu\r\n",
                 (unsigned)t_phy, (unsigned)t_carrier, (unsigned)t_tx,
                 (unsigned long long)(s->resets - resets0),
                 (unsigned long long)(s->tx_timeouts - tmo0));
    return t_tx != 0 ? 0 : NET_E_TIMEOUT;
}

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
    bool reset = strcmp(sub, "reset") == 0;
    if (reset && (!__atomic_load_n(&g_rtl.reopen.open, __ATOMIC_ACQUIRE) || !dev_running())) {
        /* A chip the watch task gave up on, or one left down or dead at
         * the current C8 generation: try a full re-open now. */
        if (!g_rtl.initialized) {
            shell_printf("rtl: not initialised (net start first)\r\n");
            return NET_E_NOT_INIT;
        }
        init_lock();
        rtl_reopen_force(&g_rtl.reopen, now_ms());
        int rc = rtl_reopen_locked();
        init_unlock();
        shell_printf("rtl: re-open rc %d, state %s\r\n", rc, rtl_state_name(g_dev.state));
        return rc;
    }
    bool no_regs = strcmp(sub, "status") == 0 || strcmp(sub, "stats") == 0;
    if (strcmp(sub, "speed") == 0) {
        uint32_t mbps = 0;
        bool ok = argc == 3 && (strcmp(argv[2], "auto") == 0 ||
                                (shell_parse_uint(argv[2], &mbps) == 0 &&
                                 (mbps == 1000 || mbps == 100 || mbps == 10)));
        if (!ok) {
            shell_printf("usage: rtl speed 1000|100|10|auto (test only: autonegotiation "
                         "advertising that mode, full duplex)\r\n");
            return NET_E_INVAL;
        }
        if (!dev_running()) {
            shell_printf("rtl: chip is %s\r\n", rtl_state_name(g_dev.state));
            return NET_E_NO_DEVICE;
        }
        if (!tegra_pcie_c8_access_begin()) {
            shell_printf("rtl: C8 endpoint not usable (%d)\r\n", TEGRA_PCIE_ERR_NO_LINK);
            return TEGRA_PCIE_ERR_NO_LINK;
        }
        int rc = NET_E_BUSY;
        if (rtl_dev_diag_begin(&g_dev)) {
            rc = rtl_hw_phy_advertise(&g_dev.hw, mbps) == RTL_OK ? 0 : NET_E_INVAL;
            rtl_dev_diag_end(&g_dev);
        }
        tegra_pcie_c8_access_end();
        shell_printf("rtl: speed %s: %s\r\n", argv[2],
                     rc == 0 ? "autonegotiation restarted (link drops and returns)" : "busy");
        return rc;
    }
    if (strcmp(sub, "linkflap") == 0) {
        uint32_t down_ms = 2000, ntx = 0;
        if (argc == 4 || argc > 5 ||
            (argc > 2 && shell_parse_uint(argv[2], &down_ms) != 0) ||
            (argc == 5 && (strcmp(argv[3], "tx") != 0 || shell_parse_uint(argv[4], &ntx) != 0)) ||
            down_ms > 60000u || ntx > 64u) {
            shell_printf("usage: rtl linkflap [<down_ms> [tx <n>]] (down_ms <= 60000, n <= 64)\r\n");
            return NET_E_INVAL;
        }
        if (!dev_running()) {
            shell_printf("rtl: chip is %s\r\n", rtl_state_name(g_dev.state));
            return NET_E_NO_DEVICE;
        }
        return rtl_cmd_linkflap(down_ms, ntx);
    }
    if (!reset && !no_regs && !dev_running()) {
        /* Registers are read only from a chip that is open and running
         * (BAR2 bound for this C8 generation). */
        shell_printf("rtl: chip is %s, registers not readable; `rtl reset` re-opens it "
                     "(`rtl status` and `rtl stats` still work)\r\n",
                     rtl_state_name(g_dev.state));
        return NET_E_NO_DEVICE;
    }
    if (!tegra_pcie_c8_access_begin()) {
        shell_printf("rtl: C8 endpoint not usable (%d)\r\n", TEGRA_PCIE_ERR_NO_LINK);
        return TEGRA_PCIE_ERR_NO_LINK;
    }
    /* reset takes the rings itself; the rest snapshot under the
     * diagnostic token so no reset/open shares the indirect windows. */
    int rc;
    if (reset) {
        rc = rtl_cmd_run(sub);
    } else if (rtl_dev_diag_begin(&g_dev)) {
        rc = rtl_cmd_run(sub);
        rtl_dev_diag_end(&g_dev);
    } else {
        rtl_out("rtl: busy (reset or open in progress)\r\n");
        rc = NET_E_BUSY;
    }
    tegra_pcie_c8_access_end();
    rtl_out_flush();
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
        rtl_out("=== rtl:mmio ===\r\n");
        rtl_dump_mmio(&g_dev.hw, emit_line, NULL);
        rtl_out("=== rtl:phy ===\r\n");
        rtl_dump_phy(&g_dev.hw, emit_line, NULL);
        rtl_out("=== rtl:mmd ===\r\n");
        rtl_dump_mmd(&g_dev.hw, emit_line, NULL);
        rtl_out("=== rtl:eee ===\r\n");
        rtl_dump_eee(&g_dev.hw, "eth0", emit_line, NULL);
        rtl_out("=== rtl:eri ===\r\n");
        rtl_dump_eri_1e0(&g_dev.hw, emit_line, NULL);
        rtl_out("=== rtl:ethtool ===\r\n");
        rtl_cmd_ethtool();
        rtl_out("=== rtl:status ===\r\n");
        rtl_cmd_status();
        rtl_out("=== rtl:stats ===\r\n");
        rtl_cmd_stats();
        rtl_out("=== rtl:end ===\r\n");
    } else if (strcmp(sub, "mmd") == 0) {
        rtl_dump_mmd(&g_dev.hw, emit_line, NULL);
    } else if (strcmp(sub, "eee") == 0) {
        rtl_dump_eee(&g_dev.hw, "eth0", emit_line, NULL);
    } else if (strcmp(sub, "reset") == 0) {
        int rc = rtl_dev_reset(&g_dev, RTL_RESET_MANUAL);
        rtl_out("rtl: reset rc %d, state %s\r\n", rc, rtl_state_name(g_dev.state));
        return rc;
    } else {
        rtl_out("usage: rtl [status|stats|counters|regs|phy|mmd|eee|ethtool|dump|reset|"
                "linkflap|speed]\r\n");
        return NET_E_INVAL;
    }
    return 0;
}

#endif /* PLATFORM_JETSON_ORIN_NANO && ENABLE_NETWORKING */
