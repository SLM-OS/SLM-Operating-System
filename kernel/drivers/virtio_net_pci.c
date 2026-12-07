/**
 * VirtIO Network Device Driver — PCI Transport (x86-64)
 *
 * Implements VirtIO-Net using PCI transport for x86-64 QEMU.
 * The virtqueue ring format (descriptor table, available ring, used ring)
 * is identical to the MMIO driver; the transport layer (device discovery,
 * configuration, notification) differs.
 *
 * VirtIO PCI uses capability structures in PCI config space to locate
 * device registers at BAR offsets. Each capability (vendor-specific,
 * cap_vndr=0x09) has a cfg_type field identifying what it provides:
 *   1 = Common configuration
 *   2 = Notifications
 *   3 = ISR status
 *   4 = Device-specific configuration
 *   5 = PCI configuration access
 *
 * Reference: VirtIO 1.1 Spec, Section 4.1 (PCI Transport)
 */

#include "platform.h"

#if defined(PLATFORM_X86_64) && defined(ENABLE_NETWORKING)

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "pci.h"
#include "net.h"            /* net_stats_rx_no_buffers_inc */
#include "net_driver.h"
#include "pmm.h"
#include "spinlock.h"
#include "debug.h"
#include "virtio.h"         /* VIRTIO_NET_TX_TIMEOUT_MS + STALL_THRESHOLD */
#include "virtio_net_pci.h" /* public accessors + handler decl */
#include "arch/sys_arch.h"  /* sys_now() for wall-clock TX timeout */
#include <string.h>

/* Arch glue — declared here at file scope rather than inside init so
 * other driver functions can reach them if needed (currently only
 * init uses them). The matching definitions live in
 * kernel/arch/x86_64/{idt.c,lapic.c}. */
extern void     irq_register(uint8_t irq, void (*handler)(uint8_t));
extern uint32_t lapic_get_id(void);

/* -------------------------------------------------------------------------- */
/* VirtIO PCI Constants                                                        */
/* -------------------------------------------------------------------------- */

/* VirtIO vendor/device IDs */
#define VIRTIO_PCI_VENDOR       0x1AF4
#define VIRTIO_PCI_NET_LEGACY   0x1000  /* Transitional device */
#define VIRTIO_PCI_NET_MODERN   0x1041  /* Modern virtio-net */

/* VirtIO PCI capability types (cfg_type field) */
#define VIRTIO_PCI_CAP_COMMON   1
#define VIRTIO_PCI_CAP_NOTIFY   2
#define VIRTIO_PCI_CAP_ISR      3
#define VIRTIO_PCI_CAP_DEVICE   4
#define VIRTIO_PCI_CAP_PCI_CFG  5

/* PCI MSI-X capability (#204 item 3). cap_id 0x11 per PCI spec. */
#define PCI_CAP_ID_MSIX              0x11
#define MSIX_MSG_CTRL_OFFSET         0x02  /* In MSI-X capability */
#define MSIX_TABLE_OFFSET_BIR        0x04
#define MSIX_PBA_OFFSET_BIR          0x08
#define MSIX_MSG_CTRL_ENABLE         (1u << 15)
#define MSIX_MSG_CTRL_FUNC_MASK      (1u << 14)
#define MSIX_MSG_CTRL_TABLE_SIZE     0x7FF

/* x86 MSI message address/data format (Intel SDM Vol 3 §11.11.1).
 *
 * Address layout (xAPIC): bits[31:20]=0xFEE, bits[19:12]=destination
 * APIC ID, bits[11:0]=flags. We only use the 8-bit APIC ID field;
 * x2APIC support would require a separate addressing scheme (32-bit
 * ID in bits[63:12] of the 64-bit message) and is out of scope until
 * any platform here enables x2APIC.
 *
 * Message data: bits[7:0] vector, bits[10:8] delivery mode (0=fixed),
 * bit 14 trigger level, bit 15 trigger mode (0=edge). Edge-triggered
 * fixed delivery is the standard MSI-X choice on x86. */
#define MSIX_ADDR_BASE               0xFEE00000u

/* IDT vector we allocate for virtio-net TX/RX completion. Falls in
 * the 50–63 "user MSI-X" range left open by lapic/timer/RESCHED_VECTOR.
 * Revisit the allocation strategy when a second MSI-X-capable driver
 * lands (item 3 follow-up); a tiny bitmap in lapic.c would do. */
#define VIRTIO_NET_MSIX_VECTOR       50
#define VIRTIO_NET_MSIX_IRQ          (VIRTIO_NET_MSIX_VECTOR - 32)

/* Device status bits (same as MMIO) */
#define VIRTIO_STATUS_ACKNOWLEDGE   (1 << 0)
#define VIRTIO_STATUS_DRIVER        (1 << 1)
#define VIRTIO_STATUS_DRIVER_OK     (1 << 2)
#define VIRTIO_STATUS_FEATURES_OK   (1 << 3)
#define VIRTIO_STATUS_FAILED        (1 << 7)

/* VirtIO-Net feature bits */
#define VIRTIO_NET_F_MAC            (1UL << 5)
#define VIRTIO_NET_F_STATUS         (1UL << 16)
#define VIRTIO_F_VERSION_1          (1UL << 32)

#define VIRTIO_NET_FEATURES_WANT (VIRTIO_NET_F_MAC | VIRTIO_NET_F_STATUS | VIRTIO_F_VERSION_1)

/* Virtqueue descriptor flags */
#define VIRTQ_DESC_F_WRITE      (1 << 1)

/* Link status */
#define VIRTIO_NET_S_LINK_UP    (1 << 0)

/* -------------------------------------------------------------------------- */
/* VirtIO PCI Common Configuration Structure (at BAR + offset)                 */
/* -------------------------------------------------------------------------- */

struct virtio_pci_common_cfg {
    /* About the whole device */
    uint32_t device_feature_select;     /* 0x00: RW */
    uint32_t device_feature;            /* 0x04: RO */
    uint32_t driver_feature_select;     /* 0x08: RW */
    uint32_t driver_feature;            /* 0x0C: RW */
    uint16_t msix_config;               /* 0x10: RW */
    uint16_t num_queues;                /* 0x12: RO */
    uint8_t  device_status;             /* 0x14: RW */
    uint8_t  config_generation;         /* 0x15: RO */
    /* About a specific virtqueue */
    uint16_t queue_select;              /* 0x16: RW */
    uint16_t queue_size;                /* 0x18: RW */
    uint16_t queue_msix_vector;         /* 0x1A: RW */
    uint16_t queue_enable;              /* 0x1C: RW */
    uint16_t queue_notify_off;          /* 0x1E: RO */
    uint64_t queue_desc;                /* 0x20: RW */
    uint64_t queue_avail;               /* 0x28: RW (driver) */
    uint64_t queue_used;                /* 0x30: RW (device) */
} __attribute__((packed));

/* -------------------------------------------------------------------------- */
/* VirtIO-Net Device Configuration                                             */
/* -------------------------------------------------------------------------- */

struct virtio_net_config_pci {
    uint8_t  mac[6];
    uint16_t status;
    uint16_t max_virtq_pairs;
    uint16_t mtu;
} __attribute__((packed));

/* -------------------------------------------------------------------------- */
/* Virtqueue Ring Structures                                                   */
/* -------------------------------------------------------------------------- */

struct virtq_desc_pci {
    uint64_t addr;
    uint32_t len;
    uint16_t flags;
    uint16_t next;
} __attribute__((packed));

struct virtq_avail_pci {
    uint16_t flags;
    uint16_t idx;
    uint16_t ring[];
} __attribute__((packed));

struct virtq_used_elem_pci {
    uint32_t id;
    uint32_t len;
} __attribute__((packed));

struct virtq_used_pci {
    uint16_t flags;
    uint16_t idx;
    struct virtq_used_elem_pci ring[];
} __attribute__((packed));

/* VirtIO-Net header prepended to every packet.
 * 12 bytes because we negotiate VIRTIO_F_VERSION_1 (virtio 1.1 §5.1.6.1).
 * Omitting num_buffers causes QEMU to offset packet data by 2 bytes
 * and drop every frame. */
struct virtio_net_hdr_pci {
    uint8_t  flags;
    uint8_t  gso_type;
    uint16_t hdr_len;
    uint16_t gso_size;
    uint16_t csum_start;
    uint16_t csum_offset;
    uint16_t num_buffers;
} __attribute__((packed));

static_assert(sizeof(struct virtio_net_hdr_pci) == 12,
              "virtio_net_hdr_pci must be 12 bytes for VIRTIO_F_VERSION_1");

/* -------------------------------------------------------------------------- */
/* Driver State                                                                */
/* -------------------------------------------------------------------------- */

#define VIRTQ_SIZE          128
#define RX_BUFFER_COUNT     16
#define MAX_PACKET_SIZE     (1514 + sizeof(struct virtio_net_hdr_pci))

struct pci_virtqueue {
    uint16_t size;
    uint16_t free_head;
    uint16_t num_free;
    uint16_t last_used_idx;
    uint16_t notify_off;

    struct virtq_desc_pci  *desc;
    struct virtq_avail_pci *avail;
    struct virtq_used_pci  *used;
};

static struct {
    bool initialized;
    uint8_t bus, dev, func;

    /* Mapped BAR regions */
    volatile struct virtio_pci_common_cfg *common;
    volatile uint16_t *notify_base;
    uint32_t notify_off_multiplier;
    volatile uint32_t *isr;
    volatile struct virtio_net_config_pci *dev_cfg;

    /* Virtqueues */
    struct pci_virtqueue rx_vq;
    struct pci_virtqueue tx_vq;

    /* MAC address */
    uint8_t mac[6];
    bool link_up;
    uint64_t features;

    /* Packet/byte/error stats live in lwIP's net_statistics
     * (kernel/net/lwip_slm.c); the driver does not maintain its own
     * parallel counters. See the matching comment on
     * struct virtio_net_device in kernel/include/virtio_net.h. */

    /* Separate TX and RX locks (#204): the TX path spins on the
     * used ring for completion; splitting from RX means net_poll's
     * recv isn't blocked while a TX is in flight. Kept as IRQ-safe
     * spinlocks (accessed via spin_lock_irqsave) in anticipation of
     * IRQ-driven TX completion — once the #204 full-async refactor
     * wires virtio-net interrupts into the IDT, both locks will need
     * to be reachable from hard-IRQ context without re-entering. */
    spinlock_t tx_lock;
    spinlock_t rx_lock;
} pci_net;

static uint8_t rx_buffers[RX_BUFFER_COUNT][MAX_PACKET_SIZE]
    __attribute__((aligned(4096)));

/* TX buffer pool (#204): same async-completion model as the MMIO
 * driver. send() picks a free slot, submits the descriptor, returns
 * immediately; tx_reap() drains completions from net_poll().
 *
 * MAX_PACKET_SIZE is the PCI driver's local constant for the per-slot
 * buffer size; the MMIO driver spells the same value TX_BUFFER_SIZE
 * (= VIRTIO_NET_MAX_PACKET = 1514 + sizeof(virtio_net_hdr)). Kept
 * separate because the two drivers have independent local naming
 * conventions, not because the values differ. */
#define TX_BUFFER_COUNT  16
static uint8_t tx_buffers[TX_BUFFER_COUNT][MAX_PACKET_SIZE]
    __attribute__((aligned(16)));
static bool    tx_inflight[TX_BUFFER_COUNT];

/* Stuck-descriptor watchdog (#204 item 4). Same pattern as the MMIO
 * driver — see virtio_net.c for the full rationale and
 * VIRTIO_NET_TX_STALL_THRESHOLD_MS (shared in virtio.h) for the
 * threshold. Under MSI-X the threshold should rarely be reached
 * (completions drain from the IRQ handler within microseconds), so
 * hitting this is a real signal that either the device dropped a
 * notification or the host side stopped accepting packets. */
static uint32_t tx_last_progress_ms;
static bool     tx_stall_warned;
/* Bumped every time the watchdog WARN fires. See the matching
 * comment in virtio_net.c. */
static volatile uint32_t tx_stall_warn_count;

static_assert(sizeof(tx_buffers) == TX_BUFFER_COUNT * MAX_PACKET_SIZE,
              "tx_buffers layout assumption broken");

/* -------------------------------------------------------------------------- */
/* Memory barrier                                                              */
/* -------------------------------------------------------------------------- */

static inline void vio_mb(void) {
    __asm__ volatile("mfence" ::: "memory");
}

/* -------------------------------------------------------------------------- */
/* MSI-X state (#204 item 3)                                                    */
/* -------------------------------------------------------------------------- */

struct msix_entry {
    uint32_t addr_low;
    uint32_t addr_high;
    uint32_t data;
    uint32_t vector_control;
} __attribute__((packed));

static struct {
    bool     enabled;
    uint8_t  cap_ptr;    /* PCI config offset of the MSI-X capability */
    uint16_t table_size; /* number of MSI-X vectors the device exposes */
    volatile struct msix_entry *table;
    volatile uint32_t irq_count;  /* bumped by virtio_net_pci_irq_handler */
} pci_msix;

/* virtio_net_pci_irq_handler is declared in virtio_net_pci.h so init
 * can register it before the definition below. */

/* -------------------------------------------------------------------------- */
/* PCI Capability Parsing                                                      */
/* -------------------------------------------------------------------------- */

struct virtio_pci_cap_info {
    uint8_t bar;
    uint32_t offset;
    uint32_t length;
    /* For notify cap only */
    uint32_t notify_off_multiplier;
};

static bool find_virtio_cap(uint8_t bus, uint8_t dev, uint8_t func,
                            uint8_t cfg_type, struct virtio_pci_cap_info *out)
{
    /* Read PCI status register to check capabilities list */
    uint16_t status = pci_config_read16(bus, dev, func, 0x06);
    if (!(status & (1 << 4))) {  /* Capabilities List bit */
        return false;
    }

    /* Read capabilities pointer */
    uint8_t cap_ptr = pci_config_read8(bus, dev, func, 0x34) & 0xFC;

    while (cap_ptr != 0) {
        uint8_t cap_id = pci_config_read8(bus, dev, func, cap_ptr);
        uint8_t cap_next = pci_config_read8(bus, dev, func, cap_ptr + 1);

        /* VirtIO vendor-specific capability (cap_vndr = 0x09) */
        if (cap_id == 0x09) {
            uint8_t this_type = pci_config_read8(bus, dev, func, cap_ptr + 3);
            if (this_type == cfg_type) {
                out->bar = pci_config_read8(bus, dev, func, cap_ptr + 4);
                out->offset = pci_config_read32(bus, dev, func, cap_ptr + 8);
                out->length = pci_config_read32(bus, dev, func, cap_ptr + 12);
                if (cfg_type == VIRTIO_PCI_CAP_NOTIFY) {
                    out->notify_off_multiplier =
                        pci_config_read32(bus, dev, func, cap_ptr + 16);
                }
                return true;
            }
        }

        cap_ptr = cap_next & 0xFC;
    }

    return false;
}

/*
 * Locate the PCI MSI-X capability. Walks the standard capabilities
 * list (not the virtio vendor-specific list). On success, populates
 * pci_msix.{cap_ptr, table_size, table} and returns true.
 *
 * Table address comes from the BAR+offset fields in the capability.
 * On x86-64 with identity-mapped BARs, the BAR value is the virtual
 * address; matches how find_virtio_cap's callers map common/notify/isr.
 */
static bool find_msix_cap(const struct pci_device *pdev)
{
    uint16_t status = pci_config_read16(pdev->bus, pdev->dev, pdev->func, 0x06);
    if (!(status & PCI_STATUS_CAP_LIST)) {
        return false;
    }

    uint8_t cap_ptr = pci_config_read8(pdev->bus, pdev->dev, pdev->func, 0x34) & 0xFC;

    /* Bounded iteration: a malformed device whose capability list
     * loops back on itself would otherwise hang the kernel here.
     * 48 is a generous upper bound — PCIe typically has <10 caps. */
    for (int iter = 0; iter < 48 && cap_ptr != 0; iter++) {
        uint8_t cap_id   = pci_config_read8(pdev->bus, pdev->dev, pdev->func, cap_ptr);
        uint8_t cap_next = pci_config_read8(pdev->bus, pdev->dev, pdev->func, cap_ptr + 1);

        if (cap_id == PCI_CAP_ID_MSIX) {
            uint16_t msg_ctrl = pci_config_read16(pdev->bus, pdev->dev, pdev->func,
                                                  cap_ptr + MSIX_MSG_CTRL_OFFSET);
            uint32_t table_off_bir = pci_config_read32(pdev->bus, pdev->dev, pdev->func,
                                                       cap_ptr + MSIX_TABLE_OFFSET_BIR);
            uint8_t  table_bar   = table_off_bir & 0x7;
            uint32_t table_off   = table_off_bir & ~0x7u;

            /* BAR index is a 3-bit field so 0-7 is possible, but
             * pci_device.bar[] is a 6-element array (BAR0-BAR5 per
             * PCI spec). A corrupt / non-compliant device reporting
             * BAR 6 or 7 would read out-of-bounds below; refuse the
             * capability rather than walk off the array. */
            if (table_bar >= 6) {
                return false;
            }

            uint64_t bar_addr = pdev->bar[table_bar] & ~0xFUL;
            /* 64-bit BAR: high half in bar[n+1]. 0x6 mask = type bits. */
            if ((pdev->bar[table_bar] & 0x6) == 0x4 && table_bar < 5) {
                bar_addr |= (uint64_t)pdev->bar[table_bar + 1] << 32;
            }

            pci_msix.cap_ptr    = cap_ptr;
            pci_msix.table_size = (uint16_t)((msg_ctrl & MSIX_MSG_CTRL_TABLE_SIZE) + 1);
            pci_msix.table      = (volatile struct msix_entry *)(uintptr_t)(bar_addr + table_off);
            return true;
        }

        cap_ptr = cap_next & 0xFC;
    }

    return false;
}

/*
 * Program MSI-X table entry 0 and enable the capability.
 *
 * The table is written first (entry 0 = addr+data for our vector,
 * vector_control cleared), then MSI-X is enabled via the capability's
 * message_control register. Ordering matters: the device will not
 * generate MSI-X messages until the Enable bit is set, so writing
 * the table first and enabling last means no interrupt can fire
 * against a half-programmed entry. No function_mask dance needed.
 *
 * @vector: IDT vector (32-255). Currently the fixed value
 *          VIRTIO_NET_MSIX_VECTOR (50); dynamic allocation can wait
 *          until a second MSI-X-capable driver needs a vector.
 * @apic_id: LAPIC id of the CPU that should receive the IRQ. Pass
 *           the boot CPU's id for now — SMP redirection is a
 *           separate change tracked alongside gic_set_affinity.
 */
static void msix_program_entry0(uint8_t vector, uint32_t apic_id)
{
    /* Fill the table entry. Bits of data: [7:0] vector, [10:8]=0
     * fixed delivery, [14]=0 edge, [15]=0 edge. Physical destination
     * (bit 2 of addr) is implied by leaving bits [11:2] of address
     * at 0. */
    pci_msix.table[0].addr_low       = MSIX_ADDR_BASE | (apic_id << 12);
    pci_msix.table[0].addr_high      = 0;
    pci_msix.table[0].data           = vector;
    pci_msix.table[0].vector_control = 0;  /* unmask this vector */

    /* Enable MSI-X. Cap layout at [cap_ptr..cap_ptr+3]:
     *   [0] cap_id, [1] cap_next, [2-3] message_control (16b).
     * Write the full dword via RMW to preserve the stable cap_id /
     * cap_next bytes in the low half. */
    uint32_t ctrl_dword = pci_config_read32(pci_net.bus, pci_net.dev, pci_net.func,
                                            pci_msix.cap_ptr);
    ctrl_dword &= 0x0000FFFFu;  /* keep cap_id, cap_next */
    ctrl_dword |= ((uint32_t)MSIX_MSG_CTRL_ENABLE) << 16;
    pci_config_write32(pci_net.bus, pci_net.dev, pci_net.func,
                       pci_msix.cap_ptr, ctrl_dword);
}

/* -------------------------------------------------------------------------- */
/* Virtqueue Management                                                        */
/* -------------------------------------------------------------------------- */

static size_t vq_ring_size(uint16_t qsize) {
    size_t desc_size = qsize * sizeof(struct virtq_desc_pci);
    size_t avail_size = 4 + qsize * 2 + 2;
    size_t used_offset = (desc_size + avail_size + 3) & ~3u;
    size_t used_size = 4 + qsize * sizeof(struct virtq_used_elem_pci) + 2;
    return (used_offset + used_size + 4095) & ~4095u;
}

static int vq_init(struct pci_virtqueue *vq, uint16_t index) {
    volatile struct virtio_pci_common_cfg *common = pci_net.common;

    /* Select queue */
    common->queue_select = index;
    vio_mb();

    uint16_t max_size = common->queue_size;
    if (max_size == 0) {
        ERROR("VirtIO PCI queue %u not available", index);
        return -1;
    }

    uint16_t qsize = (max_size < VIRTQ_SIZE) ? max_size : VIRTQ_SIZE;
    common->queue_size = qsize;

    /* Allocate ring memory */
    size_t mem_size = vq_ring_size(qsize);
    size_t pages = (mem_size + 4095) / 4096;
    void *mem = pmm_alloc_pages(pages);
    if (!mem) {
        ERROR("Failed to allocate virtqueue memory");
        return -1;
    }
    memset(mem, 0, mem_size);

    vq->size = qsize;
    vq->desc = (struct virtq_desc_pci *)mem;

    size_t desc_size = qsize * sizeof(struct virtq_desc_pci);
    vq->avail = (struct virtq_avail_pci *)((uint8_t *)mem + desc_size);

    size_t avail_size = 4 + qsize * 2 + 2;
    size_t used_offset = (desc_size + avail_size + 3) & ~3u;
    vq->used = (struct virtq_used_pci *)((uint8_t *)mem + used_offset);

    /* Initialize free list */
    vq->free_head = 0;
    vq->num_free = qsize;
    vq->last_used_idx = 0;
    for (uint16_t i = 0; i < qsize - 1; i++) {
        vq->desc[i].next = i + 1;
    }

    /* Tell device about queue addresses */
    common->queue_desc  = (uint64_t)(uintptr_t)vq->desc;
    common->queue_avail = (uint64_t)(uintptr_t)vq->avail;
    common->queue_used  = (uint64_t)(uintptr_t)vq->used;

    /* Read notify offset for this queue */
    vq->notify_off = common->queue_notify_off;

    /* Bind the queue to MSI-X vector 0 (our only entry) when MSI-X
     * is available; fall back to 0xFFFF (no MSI-X) otherwise. The
     * device echoes the write, and a read-back of 0xFFFF after a
     * binding attempt means the device rejected the association —
     * if that happens we leave the queue polled (net_poll still
     * works as a fallback). */
    if (pci_msix.enabled) {
        common->queue_msix_vector = 0;
        vio_mb();
        if (common->queue_msix_vector == 0xFFFF) {
            WARN("Queue %u rejected MSI-X binding — staying polled", index);
        }
    } else {
        common->queue_msix_vector = 0xFFFF;
    }

    /* Enable the queue */
    common->queue_enable = 1;
    vio_mb();

    INFO("VirtIO PCI queue %u: size=%u notify_off=%u", index, qsize, vq->notify_off);
    return 0;
}

static int vq_alloc_desc(struct pci_virtqueue *vq) {
    if (vq->num_free == 0) {
        return -1;
    }
    int idx = vq->free_head;
    vq->free_head = vq->desc[idx].next;
    vq->num_free--;
    return idx;
}

static void vq_free_desc(struct pci_virtqueue *vq, int idx) {
    vq->desc[idx].next = vq->free_head;
    vq->free_head = idx;
    vq->num_free++;
}

static int vq_add_buf(struct pci_virtqueue *vq, void *addr, uint32_t len,
                      bool write) {
    int idx = vq_alloc_desc(vq);
    if (idx < 0) {
        return -1;
    }

    vq->desc[idx].addr = (uint64_t)(uintptr_t)addr;
    vq->desc[idx].len = len;
    vq->desc[idx].flags = write ? VIRTQ_DESC_F_WRITE : 0;
    vq->desc[idx].next = 0;

    uint16_t avail_idx = vq->avail->idx % vq->size;
    vq->avail->ring[avail_idx] = idx;
    vio_mb();
    vq->avail->idx++;
    vio_mb();

    return idx;
}

static int vq_get_buf(struct pci_virtqueue *vq, uint32_t *len) {
    vio_mb();
    if (vq->last_used_idx == vq->used->idx) {
        return -1;
    }

    uint16_t used_idx = vq->last_used_idx % vq->size;
    uint32_t desc_idx = vq->used->ring[used_idx].id;
    if (len) {
        *len = vq->used->ring[used_idx].len;
    }

    vq_free_desc(vq, desc_idx);
    vq->last_used_idx++;
    return desc_idx;
}

static void vq_kick(struct pci_virtqueue *vq) {
    vio_mb();
    /* Write to the notify register for this queue */
    volatile uint16_t *notify_addr = (volatile uint16_t *)(
        (uint8_t *)pci_net.notify_base +
        vq->notify_off * pci_net.notify_off_multiplier);
    /* For the notification, we write the queue index (0 for RX, 1 for TX).
     * But the spec says we write the virtqueue index, which can be derived
     * from the queue. For simplicity, use avail->idx. Actually, for legacy
     * and modern VirtIO, we just need to write to the notify address. The
     * value written is the queue index. */
    *notify_addr = vq == &pci_net.rx_vq ? 0 : 1;
}

/* -------------------------------------------------------------------------- */
/* RX Buffer Management                                                        */
/* -------------------------------------------------------------------------- */

static void post_rx_buffers(void) {
    for (int i = 0; i < RX_BUFFER_COUNT; i++) {
        int ret = vq_add_buf(&pci_net.rx_vq, rx_buffers[i],
                             MAX_PACKET_SIZE, true);
        if (ret < 0) {
            WARN("Failed to post RX buffer %d", i);
            net_stats_rx_no_buffers_inc();
            break;
        }
    }
    vq_kick(&pci_net.rx_vq);
}

/* -------------------------------------------------------------------------- */
/* Driver API                                                                  */
/* -------------------------------------------------------------------------- */

static int virtio_net_pci_init(void) {
    if (pci_net.initialized) {
        return 0;
    }

    INFO("Initializing VirtIO-Net PCI driver...");

    /* Find VirtIO network device */
    const struct pci_device *pdev = pci_find_device(VIRTIO_PCI_VENDOR,
                                                     VIRTIO_PCI_NET_MODERN);
    if (!pdev) {
        pdev = pci_find_device(VIRTIO_PCI_VENDOR, VIRTIO_PCI_NET_LEGACY);
    }
    if (!pdev) {
        /* Also try class-based search: Ethernet controller (02:00) with VirtIO vendor */
        for (uint32_t i = 0; i < pci_get_device_count(); i++) {
            const struct pci_device *d = pci_get_device(i);
            if (d && d->vendor_id == VIRTIO_PCI_VENDOR &&
                d->class_code == 0x02 && d->subclass == 0x00) {
                pdev = d;
                break;
            }
        }
    }
    if (!pdev) {
        ERROR("VirtIO-Net PCI device not found");
        return -1;
    }

    pci_net.bus = pdev->bus;
    pci_net.dev = pdev->dev;
    pci_net.func = pdev->func;
    INFO("VirtIO-Net PCI at %02x:%02x.%x (device 0x%04x)",
         pdev->bus, pdev->dev, pdev->func, pdev->device_id);

    /* Enable bus mastering and memory space */
    uint16_t cmd = pci_config_read16(pdev->bus, pdev->dev, pdev->func, 0x04);
    if (!(cmd & 0x06)) {
        cmd |= 0x06;
        pci_config_write32(pdev->bus, pdev->dev, pdev->func, 0x04, cmd);
    }

    /* Find VirtIO capability structures */
    struct virtio_pci_cap_info cap_common, cap_notify, cap_isr, cap_device;

    if (!find_virtio_cap(pdev->bus, pdev->dev, pdev->func,
                         VIRTIO_PCI_CAP_COMMON, &cap_common)) {
        ERROR("Missing VirtIO common config capability");
        return -1;
    }
    if (!find_virtio_cap(pdev->bus, pdev->dev, pdev->func,
                         VIRTIO_PCI_CAP_NOTIFY, &cap_notify)) {
        ERROR("Missing VirtIO notify capability");
        return -1;
    }
    if (!find_virtio_cap(pdev->bus, pdev->dev, pdev->func,
                         VIRTIO_PCI_CAP_ISR, &cap_isr)) {
        ERROR("Missing VirtIO ISR capability");
        return -1;
    }
    bool has_dev_cfg = find_virtio_cap(pdev->bus, pdev->dev, pdev->func,
                                        VIRTIO_PCI_CAP_DEVICE, &cap_device);

    /* Map BAR regions — on x86-64 with identity mapping, BAR addr = virtual addr */
    uint64_t bar_addr = pdev->bar[cap_common.bar] & ~0xFUL;
    if ((pdev->bar[cap_common.bar] & 0x6) == 0x4 && cap_common.bar < 5) {
        bar_addr |= (uint64_t)pdev->bar[cap_common.bar + 1] << 32;
    }

    pci_net.common = (volatile struct virtio_pci_common_cfg *)
        (uintptr_t)(bar_addr + cap_common.offset);

    uint64_t notify_bar = pdev->bar[cap_notify.bar] & ~0xFUL;
    if ((pdev->bar[cap_notify.bar] & 0x6) == 0x4 && cap_notify.bar < 5) {
        notify_bar |= (uint64_t)pdev->bar[cap_notify.bar + 1] << 32;
    }
    pci_net.notify_base = (volatile uint16_t *)
        (uintptr_t)(notify_bar + cap_notify.offset);
    pci_net.notify_off_multiplier = cap_notify.notify_off_multiplier;

    uint64_t isr_bar = pdev->bar[cap_isr.bar] & ~0xFUL;
    if ((pdev->bar[cap_isr.bar] & 0x6) == 0x4 && cap_isr.bar < 5) {
        isr_bar |= (uint64_t)pdev->bar[cap_isr.bar + 1] << 32;
    }
    pci_net.isr = (volatile uint32_t *)
        (uintptr_t)(isr_bar + cap_isr.offset);

    if (has_dev_cfg) {
        uint64_t dev_bar = pdev->bar[cap_device.bar] & ~0xFUL;
        if ((pdev->bar[cap_device.bar] & 0x6) == 0x4 && cap_device.bar < 5) {
            dev_bar |= (uint64_t)pdev->bar[cap_device.bar + 1] << 32;
        }
        pci_net.dev_cfg = (volatile struct virtio_net_config_pci *)
            (uintptr_t)(dev_bar + cap_device.offset);
    }

    INFO("Common cfg BAR%u+0x%x, Notify BAR%u+0x%x (mult=%u)",
         cap_common.bar, cap_common.offset,
         cap_notify.bar, cap_notify.offset,
         pci_net.notify_off_multiplier);

    /* Reset device */
    pci_net.common->device_status = 0;
    vio_mb();

    /* Acknowledge */
    pci_net.common->device_status = VIRTIO_STATUS_ACKNOWLEDGE;
    vio_mb();

    /* Driver */
    pci_net.common->device_status |= VIRTIO_STATUS_DRIVER;
    vio_mb();

    /* Feature negotiation */
    pci_net.common->device_feature_select = 0;
    vio_mb();
    uint32_t feat_lo = pci_net.common->device_feature;
    pci_net.common->device_feature_select = 1;
    vio_mb();
    uint32_t feat_hi = pci_net.common->device_feature;

    uint64_t device_features = ((uint64_t)feat_hi << 32) | feat_lo;
    uint64_t driver_features = device_features & VIRTIO_NET_FEATURES_WANT;
    pci_net.features = driver_features;

    INFO("Device features: 0x%llx, negotiated: 0x%llx",
         (unsigned long long)device_features,
         (unsigned long long)driver_features);

    pci_net.common->driver_feature_select = 0;
    vio_mb();
    pci_net.common->driver_feature = (uint32_t)driver_features;
    pci_net.common->driver_feature_select = 1;
    vio_mb();
    pci_net.common->driver_feature = (uint32_t)(driver_features >> 32);
    vio_mb();

    /* Features OK */
    pci_net.common->device_status |= VIRTIO_STATUS_FEATURES_OK;
    vio_mb();

    if (!(pci_net.common->device_status & VIRTIO_STATUS_FEATURES_OK)) {
        ERROR("Device did not accept features");
        pci_net.common->device_status = VIRTIO_STATUS_FAILED;
        return -1;
    }

    /* MSI-X bring-up (#204 item 3). Previously this driver disabled
     * MSI-X entirely and relied on net_poll for TX completion
     * drain. Now we probe the MSI-X capability, install a single
     * entry (vector 50 on this CPU's LAPIC), and bind both queues
     * plus the config-change slot to that vector. Graceful fallback:
     * if MSI-X is absent (qemu `-device ...,msix=off`) or the
     * capability walk fails, we leave `pci_msix.enabled` false and
     * everything keeps working through polling. */
    if (find_msix_cap(pdev)) {
        /* Register the handler BEFORE enabling so the first
         * delivered IRQ lands on a real handler rather than a
         * NULL slot in irq_handlers[]. irq_register takes the
         * (vector - 32) index matching idt.c's dispatch path. */
        irq_register(VIRTIO_NET_MSIX_IRQ, virtio_net_pci_irq_handler);

        msix_program_entry0(VIRTIO_NET_MSIX_VECTOR, lapic_get_id());
        pci_msix.enabled = true;

        /* Route config-change events to MSI-X vector 0 as well. If
         * this fails, leave at 0xFFFF and config changes stay
         * silent (polling would notice link status on next recv). */
        pci_net.common->msix_config = 0;
        vio_mb();
        if (pci_net.common->msix_config == 0xFFFF) {
            WARN("Config MSI-X binding rejected — link changes polled");
        }
        INFO("MSI-X enabled: vector %u, table_size=%u",
             VIRTIO_NET_MSIX_VECTOR, pci_msix.table_size);
    } else {
        pci_net.common->msix_config = 0xFFFF;
        INFO("MSI-X not available — TX completion stays polled");
    }

    /* Initialize virtqueues (0=RX, 1=TX) */
    if (vq_init(&pci_net.rx_vq, 0) < 0) {
        ERROR("Failed to init RX queue");
        pci_net.common->device_status = VIRTIO_STATUS_FAILED;
        return -1;
    }
    if (vq_init(&pci_net.tx_vq, 1) < 0) {
        ERROR("Failed to init TX queue");
        pci_net.common->device_status = VIRTIO_STATUS_FAILED;
        return -1;
    }

    /* Read MAC address */
    if ((pci_net.features & VIRTIO_NET_F_MAC) && pci_net.dev_cfg) {
        for (int i = 0; i < 6; i++) {
            pci_net.mac[i] = pci_net.dev_cfg->mac[i];
        }
    } else {
        pci_net.mac[0] = 0x52; pci_net.mac[1] = 0x54;
        pci_net.mac[2] = 0x00; pci_net.mac[3] = 0x12;
        pci_net.mac[4] = 0x34; pci_net.mac[5] = 0x56;
    }
    INFO("MAC: %02x:%02x:%02x:%02x:%02x:%02x",
         pci_net.mac[0], pci_net.mac[1], pci_net.mac[2],
         pci_net.mac[3], pci_net.mac[4], pci_net.mac[5]);

    /* Driver OK */
    pci_net.common->device_status |= VIRTIO_STATUS_DRIVER_OK;
    vio_mb();

    /* Check link status */
    if ((pci_net.features & VIRTIO_NET_F_STATUS) && pci_net.dev_cfg) {
        pci_net.link_up = (pci_net.dev_cfg->status & VIRTIO_NET_S_LINK_UP) != 0;
    } else {
        pci_net.link_up = true;
    }
    INFO("Link status: %s", pci_net.link_up ? "UP" : "DOWN");

    /* Post RX buffers */
    post_rx_buffers();

    spin_init(&pci_net.tx_lock);
    spin_init(&pci_net.rx_lock);
    /* Seed the TX watchdog so the first reap doesn't immediately
     * log "stuck for N ms" based on the initial zero value. */
    tx_last_progress_ms = sys_now();
    pci_net.initialized = true;
    INFO("VirtIO-Net PCI driver initialized");
    return 0;
}

/* Linear scan of tx_inflight[] — cheap (16 entries). Caller holds
 * pci_net.tx_lock, so no extra synchronization. */
static bool tx_has_inflight(void) {
    for (unsigned i = 0; i < TX_BUFFER_COUNT; i++) {
        if (tx_inflight[i]) return true;
    }
    return false;
}

/* Watchdog check extracted so tests can drive it with synthetic
 * inputs. Caller holds pci_net.tx_lock. */
static void tx_watchdog_warn_if_stuck(bool any_inflight) {
    if (tx_stall_warned || !any_inflight) {
        return;
    }
    uint32_t elapsed = sys_now() - tx_last_progress_ms;
    if (elapsed >= VIRTIO_NET_TX_STALL_THRESHOLD_MS) {
        WARN("TX descriptors stuck: no completion for %u ms (virtio-pci)",
             elapsed);
        tx_stall_warned = true;
        tx_stall_warn_count++;
    }
}

/*
 * Drain the TX used ring and free pool slots whose descriptors the
 * device finished with. Caller must hold pci_net.tx_lock. Mirror of
 * virtio_net_tx_reap_locked() in the MMIO driver, including the
 * stuck-descriptor watchdog (#204 item 4).
 */
static void virtio_net_pci_tx_reap_locked(void) {
    bool progressed = false;
    while (true) {
        uint32_t used_len;
        int desc_idx = vq_get_buf(&pci_net.tx_vq, &used_len);
        if (desc_idx < 0) {
            break;
        }

        uintptr_t addr = (uintptr_t)pci_net.tx_vq.desc[desc_idx].addr;
        uintptr_t pool_base = (uintptr_t)&tx_buffers[0][0];
        if (addr < pool_base ||
            addr >= pool_base + sizeof(tx_buffers)) {
            WARN("PCI TX reap: descriptor addr 0x%lx outside pool",
                 (unsigned long)addr);
            continue;
        }
        /* slot < TX_BUFFER_COUNT by the static_assert above. */
        unsigned slot = (unsigned)((addr - pool_base) / MAX_PACKET_SIZE);
        tx_inflight[slot] = false;
        progressed = true;
    }

    if (progressed) {
        tx_last_progress_ms = sys_now();
        tx_stall_warned = false;
    } else {
        tx_watchdog_warn_if_stuck(tx_has_inflight());
    }
}

/* Entry point called from net_poll() via the net_driver op — wraps
 * the locked helper with tx_lock acquisition. */
static void virtio_net_pci_tx_reap(void) {
    if (!pci_net.initialized) {
        return;
    }
    irq_flags_t flags = spin_lock_irqsave(&pci_net.tx_lock);
    virtio_net_pci_tx_reap_locked();
    spin_unlock_irqrestore(&pci_net.tx_lock, flags);
}

static int virtio_net_pci_send(const void *data, size_t len) {
    if (!pci_net.initialized) {
        return -1;
    }
    if (len > 1514) {
        return NET_E_TOO_LARGE;
    }

    irq_flags_t flags = spin_lock_irqsave(&pci_net.tx_lock);

    /* Reap completions opportunistically before searching for a free
     * slot — see commentary in virtio_net.c::virtio_net_send. */
    virtio_net_pci_tx_reap_locked();

    /* Find a free pool slot */
    int slot = -1;
    for (unsigned i = 0; i < TX_BUFFER_COUNT; i++) {
        if (!tx_inflight[i]) {
            slot = (int)i;
            break;
        }
    }
    if (slot < 0) {
        spin_unlock_irqrestore(&pci_net.tx_lock, flags);
        return NET_E_BUSY;
    }

    /* Claim the slot before the device can see the descriptor —
     * same ordering as the MMIO driver's virtio_net_send. Protects
     * against a future IRQ-driven reap observing an intermediate
     * "queued but not tracked" state. */
    tx_inflight[slot] = true;

    /* Build packet in selected slot */
    uint8_t *buf = tx_buffers[slot];
    struct virtio_net_hdr_pci *hdr = (struct virtio_net_hdr_pci *)buf;
    memset(hdr, 0, sizeof(*hdr));
    memcpy(buf + sizeof(*hdr), data, len);

    uint32_t total = sizeof(*hdr) + (uint32_t)len;
    int desc_idx = vq_add_buf(&pci_net.tx_vq, buf, total, false);
    if (desc_idx < 0) {
        tx_inflight[slot] = false;  /* release claim on submit failure */
        spin_unlock_irqrestore(&pci_net.tx_lock, flags);
        return NET_E_BUSY;
    }

    vq_kick(&pci_net.tx_vq);
    spin_unlock_irqrestore(&pci_net.tx_lock, flags);
    return 0;
}

static int virtio_net_pci_recv(void *buffer, size_t max_len) {
    if (!pci_net.initialized) {
        return -1;
    }

    irq_flags_t flags = spin_lock_irqsave(&pci_net.rx_lock);

    uint32_t used_len;
    int desc_idx = vq_get_buf(&pci_net.rx_vq, &used_len);
    if (desc_idx < 0) {
        spin_unlock_irqrestore(&pci_net.rx_lock, flags);
        return 0;
    }

    uint8_t *rx_buf = (uint8_t *)(uintptr_t)pci_net.rx_vq.desc[desc_idx].addr;
    uint32_t pkt_len = used_len - sizeof(struct virtio_net_hdr_pci);
    uint8_t *pkt_data = rx_buf + sizeof(struct virtio_net_hdr_pci);

    if (pkt_len > (uint32_t)max_len) {
        pkt_len = (uint32_t)max_len;
    }

    memcpy(buffer, pkt_data, pkt_len);

    /* Repost buffer */
    if (vq_add_buf(&pci_net.rx_vq, rx_buf, MAX_PACKET_SIZE, true) < 0) {
        net_stats_rx_no_buffers_inc();
    }
    vq_kick(&pci_net.rx_vq);

    spin_unlock_irqrestore(&pci_net.rx_lock, flags);
    return pkt_len;
}

static void virtio_net_pci_get_mac(uint8_t mac[6]) {
    if (pci_net.initialized) {
        memcpy(mac, pci_net.mac, 6);
    } else {
        memset(mac, 0, 6);
    }
}

static bool virtio_net_pci_link_status(void) {
    return pci_net.initialized && pci_net.link_up;
}

/*
 * MSI-X interrupt handler (#204 item 3).
 *
 * Delivered via the IDT dispatch in kernel/arch/x86_64/idt.c on the
 * vector bound to queue_msix_vector (= VIRTIO_NET_MSIX_VECTOR).
 * With MSI-X enabled the ISR register is NOT used (per virtio 1.1
 * §4.1.5.4) — the device signals completion by raising the MSI
 * message directly. We just drain the TX used ring so pool slots
 * free promptly, and re-check link status on config change. RX
 * stays polled for the same reason as the MMIO driver: lwIP input
 * from hard-IRQ context would require pbuf_alloc in the handler,
 * which is a bigger change than warranted today.
 *
 * Runs with IRQs disabled (CPU masks IF on exception entry). The
 * spin_lock_irqsave in tx_reap_locked sees IRQs already masked,
 * so its irq_save is a no-op — but the primitive is still correct
 * for task-context acquirers that share the lock.
 */
void virtio_net_pci_irq_handler(uint8_t irq)
{
    (void)irq;  /* single-vector handler; irq index unused */
    if (!pci_net.initialized) {
        return;
    }

    pci_msix.irq_count++;

    /* Pick up link-status changes opportunistically; cheap and
     * covers the rare "link went down during traffic" case. */
    if ((pci_net.features & VIRTIO_NET_F_STATUS) && pci_net.dev_cfg) {
        bool was_up = pci_net.link_up;
        pci_net.link_up = (pci_net.dev_cfg->status & VIRTIO_NET_S_LINK_UP) != 0;
        if (was_up != pci_net.link_up) {
            INFO("PCI link status: %s", pci_net.link_up ? "UP" : "DOWN");
        }
    }

    irq_flags_t flags = spin_lock_irqsave(&pci_net.tx_lock);
    virtio_net_pci_tx_reap_locked();
    spin_unlock_irqrestore(&pci_net.tx_lock, flags);
}

/* Observability accessors — symmetric with the MMIO driver's
 * virtio_net_get_irq / _get_irq_count. */
uint32_t virtio_net_pci_get_irq_count(void) {
    return pci_msix.irq_count;
}

uint32_t virtio_net_pci_get_msix_vector(void) {
    return pci_msix.enabled ? VIRTIO_NET_MSIX_VECTOR : 0;
}

bool virtio_net_pci_msix_enabled(void) {
    return pci_msix.enabled;
}

uint32_t virtio_net_pci_get_tx_stall_count(void) {
    return tx_stall_warn_count;
}

/*
 * TEST-ONLY: run the watchdog check with synthetic inputs. See the
 * matching comment on virtio_net_test_trigger_watchdog in
 * virtio_net.c — same semantics.
 */
void virtio_net_pci_test_trigger_watchdog(void) {
    tx_last_progress_ms = sys_now() - (VIRTIO_NET_TX_STALL_THRESHOLD_MS + 100);
    tx_stall_warned = false;
    tx_watchdog_warn_if_stuck(true);
}

/* -------------------------------------------------------------------------- */
/* net_driver Registration                                                     */
/* -------------------------------------------------------------------------- */

static const struct net_driver virtio_net_pci_driver = {
    .tx_depth    = TX_BUFFER_COUNT,
    .name        = "virtio-net-pci",
    .init        = virtio_net_pci_init,
    .send        = virtio_net_pci_send,
    .recv        = virtio_net_pci_recv,
    .get_mac     = virtio_net_pci_get_mac,
    .link_status = virtio_net_pci_link_status,
    .tx_reap     = virtio_net_pci_tx_reap,
};

void virtio_net_pci_register(void) {
    net_register_driver(&virtio_net_pci_driver);
}

#endif /* PLATFORM_X86_64 && ENABLE_NETWORKING */
