/*
 * eth_rtl8169_ring.h - RTL8168 descriptor ring logic (pure, header-only).
 *
 * Interface proposed by C5 (#25) and adopted unchanged by the driver
 * (eth_rtl8169_hw.c); kernel/tests/test_rtl8168_ring.c pins it.
 *
 * Everything here is logic over a caller-provided descriptor array:
 * no MMIO, no allocation, no cache maintenance. The one exception is
 * rtl_ring_wmb(), a store barrier between the descriptor's address /
 * opts2 stores and the opts1 store that hands it to the NIC (Linux's
 * dma_wmb() in rtl8169_mark_to_asic and rtl8169_start_xmit): the
 * rings live in Normal Non-cacheable memory, where stores may reach
 * the device out of order, and a NIC still walking the ring after an
 * earlier doorbell may fetch a slot the moment DescOwn is set. The
 * driver adds the rest around the calls:
 *   - TX: copy the payload, clean it to the PoC, rtl_tx_post, then a
 *     store barrier before the TxPoll (NPQ) doorbell write.
 *   - RX: rtl_rx_poll reads opts1 first; the driver issues a read
 *     barrier and invalidates the buffer before reading the payload.
 *
 * Descriptor layout (Realtek 8168, ~/slmos-ref/linux/linux-r8169-main.c
 * struct TxDesc / struct RxDesc and enum rtl_desc_bit): 16 bytes, all
 * fields little-endian (SLM-OS ARM64 runs little-endian, so no swaps);
 * the ring base must be 256-byte aligned (TxDescStartAddr /
 * RxDescAddr low bits are reserved).
 *
 *   opts1 bit 31  DescOwn    1 = owned by the NIC
 *         bit 30  RingEnd    last descriptor of the ring (EOR)
 *         bit 29  FirstFrag  first segment of a frame
 *         bit 28  LastFrag   last segment of a frame
 *   TX    15:0    frame/segment length in bytes
 *   RX    13:0    received length including the 4-byte FCS
 *         bit 21  RxRES      receive error summary
 *         bit 22  RxRWT      watchdog timer expired (frame > 8 KiB)
 *         bit 20  RxRUNT     runt (< 64 bytes)
 *         bit 19  RxCRC      CRC error
 *   RX (armed by the host) 13:0 = buffer size
 *   opts2         TX: VLAN tag / checksum offload bits (0 = none)
 *                 RX: VLAN tag on receive (written by the NIC)
 *   addr          64-bit DMA address of the buffer
 *
 * Ring indices are free-running uint32_t counters (Linux's cur_tx /
 * dirty_tx / cur_rx); the slot is idx & (count - 1), so count must be
 * a power of two. Unsigned wraparound of the counters is harmless.
 */

#ifndef ETH_RTL8169_RING_H
#define ETH_RTL8169_RING_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define RTL_DESC_OWN        (1u << 31)
#define RTL_DESC_RING_END   (1u << 30)
#define RTL_DESC_FIRST_FRAG (1u << 29)
#define RTL_DESC_LAST_FRAG  (1u << 28)

#define RTL_TX_LEN_MASK     0xFFFFu
#define RTL_RX_LEN_MASK     0x3FFFu   /* GENMASK(13, 0) */
#define RTL_RX_RES          (1u << 21)
#define RTL_RX_RWT          (1u << 22)
#define RTL_RX_RUNT         (1u << 20)
#define RTL_RX_CRC          (1u << 19)

#define RTL_ETH_FCS_LEN     4u
#define RTL_RING_ALIGN      256u
#define RTL_RING_MAX        1024u     /* 8168 limit; Linux uses 256 */

/* Store barrier for descriptor hand-over (see the header comment). */
static inline void rtl_ring_wmb(void)
{
#if defined(__aarch64__)
    __asm__ volatile("dmb oshst" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_RELEASE);
#endif
}

struct rtl_desc {
    volatile uint32_t opts1;
    volatile uint32_t opts2;
    volatile uint64_t addr;
};

_Static_assert(sizeof(struct rtl_desc) == 16, "RTL8168 descriptors are 16 bytes");

struct rtl_ring {
    struct rtl_desc *desc;   /* count descriptors, RTL_RING_ALIGN-aligned */
    uint32_t count;          /* power of two, 2..RTL_RING_MAX */
    uint32_t cur;            /* producer: next slot the host fills */
    uint32_t dirty;          /* consumer: next slot the host reclaims (TX) */
};

/* RX poll results. */
enum rtl_rx_result {
    RTL_RX_NONE = 0,   /* slot still owned by the NIC: nothing received */
    RTL_RX_OK   = 1,   /* one complete frame; *len excludes the FCS */
    RTL_RX_ERR  = 2,   /* RxRES set (CRC / runt / watchdog): drop it */
    RTL_RX_FRAG = 3,   /* not FirstFrag|LastFrag: over-MTU frame, drop it */
};

static inline uint32_t rtl_ring_slot(const struct rtl_ring *r, uint32_t idx)
{
    return idx & (r->count - 1u);
}

/* Zero every descriptor, set RingEnd on the last, reset the indices.
 * Returns 0, or -1 for a NULL ring/array, a count that is not a power
 * of two in 2..RTL_RING_MAX, or a base that is not 256-byte aligned. */
static inline int rtl_ring_init(struct rtl_ring *r, struct rtl_desc *desc, uint32_t count)
{
    if (r == NULL || desc == NULL || count < 2u || count > RTL_RING_MAX ||
        (count & (count - 1u)) != 0u || ((uintptr_t)desc & (RTL_RING_ALIGN - 1u)) != 0u) {
        return -1;
    }
    for (uint32_t i = 0; i < count; i++) {
        desc[i].opts1 = 0;
        desc[i].opts2 = 0;
        desc[i].addr = 0;
    }
    desc[count - 1u].opts1 = RTL_DESC_RING_END;
    r->desc = desc;
    r->count = count;
    r->cur = 0;
    r->dirty = 0;
    return 0;
}

/* ---- TX ---------------------------------------------------------------- */

/* Free TX slots (Linux rtl_tx_slots_avail). */
static inline uint32_t rtl_tx_slots_avail(const struct rtl_ring *r)
{
    return r->dirty + r->count - r->cur;
}

/* Post one single-descriptor frame at r->cur: addr, len, opts2, a store barrier, then
 * opts1 = DescOwn | FirstFrag | LastFrag | len, keeping RingEnd on the
 * last slot. Returns the slot, or -1 when the ring is full or len is 0
 * or above RTL_TX_LEN_MASK. */
static inline int rtl_tx_post(struct rtl_ring *r, uint64_t addr, uint32_t len, uint32_t opts2)
{
    if (len == 0u || len > RTL_TX_LEN_MASK || rtl_tx_slots_avail(r) == 0u) {
        return -1;
    }
    uint32_t slot = rtl_ring_slot(r, r->cur);
    struct rtl_desc *d = &r->desc[slot];
    uint32_t eor = (slot == r->count - 1u) ? RTL_DESC_RING_END : 0u;
    d->addr = addr;
    d->opts2 = opts2;
    rtl_ring_wmb();
    d->opts1 = RTL_DESC_OWN | eor | RTL_DESC_FIRST_FRAG | RTL_DESC_LAST_FRAG | len;
    r->cur++;
    return (int)slot;
}

/* Post one frame of n segments (2..count) at r->cur: descriptor i gets
 * addr[i], len[i] and opts2; the first has FirstFrag, the last LastFrag,
 * RingEnd stays on the ring's last slot. DescOwn is set on every
 * descriptor but the first, then (after a store barrier) on the first,
 * so the NIC never starts a frame whose tail it does not own yet
 * (Linux rtl8169_start_xmit). Returns the first slot, or -1 when fewer
 * than n slots are free, n is out of range or a length is 0 / too big. */
static inline int rtl_tx_post_multi(struct rtl_ring *r, const uint64_t *addr,
                                    const uint32_t *len, uint32_t n, uint32_t opts2)
{
    if (n < 1u || n > r->count || rtl_tx_slots_avail(r) < n) {
        return -1;
    }
    for (uint32_t i = 0; i < n; i++) {
        if (len[i] == 0u || len[i] > RTL_TX_LEN_MASK) {
            return -1;
        }
    }
    uint32_t first = rtl_ring_slot(r, r->cur);
    uint32_t first_opts1 = 0;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t slot = rtl_ring_slot(r, r->cur + i);
        struct rtl_desc *d = &r->desc[slot];
        uint32_t o = (slot == r->count - 1u) ? RTL_DESC_RING_END : 0u;
        o |= len[i];
        if (i == 0u) {
            o |= RTL_DESC_FIRST_FRAG;
        }
        if (i == n - 1u) {
            o |= RTL_DESC_LAST_FRAG;
        }
        d->addr = addr[i];
        d->opts2 = opts2;
        if (i == 0u) {
            first_opts1 = o;
        } else {
            rtl_ring_wmb();
            d->opts1 = RTL_DESC_OWN | o;
        }
    }
    rtl_ring_wmb();
    r->desc[first].opts1 = RTL_DESC_OWN | first_opts1;
    r->cur += n;
    return (int)first;
}

/* Reclaim descriptors the NIC has handed back (DescOwn clear), oldest
 * first, stopping at the first one still owned. Returns how many. */
static inline uint32_t rtl_tx_reap(struct rtl_ring *r)
{
    uint32_t n = 0;
    while (r->dirty != r->cur) {
        if ((r->desc[rtl_ring_slot(r, r->dirty)].opts1 & RTL_DESC_OWN) != 0u) {
            break;
        }
        r->dirty++;
        n++;
    }
    return n;
}

/* ---- RX ---------------------------------------------------------------- */

/* Give one RX slot (back) to the NIC with a buffer of buf_size bytes
 * (Linux rtl8169_mark_to_asic): opts2 = 0, addr, then
 * opts1 = DescOwn | (RingEnd kept) | buf_size. */
static inline void rtl_rx_arm(struct rtl_desc *d, uint64_t addr, uint32_t buf_size)
{
    uint32_t eor = d->opts1 & RTL_DESC_RING_END;
    d->opts2 = 0;
    d->addr = addr;
    rtl_ring_wmb();
    d->opts1 = RTL_DESC_OWN | eor | (buf_size & RTL_RX_LEN_MASK);
}

/* Arm every slot of a freshly initialised ring; buffer i is at
 * base + i * stride. */
static inline void rtl_rx_fill(struct rtl_ring *r, uint64_t base, uint32_t stride, uint32_t buf_size)
{
    for (uint32_t i = 0; i < r->count; i++) {
        rtl_rx_arm(&r->desc[i], base + (uint64_t)i * stride, buf_size);
    }
}

/* Look at the slot at r->cur without consuming it. *len gets the frame
 * length without the FCS for RTL_RX_OK (0 otherwise); *status gets the
 * raw opts1. The caller handles the frame, then calls rtl_rx_release. */
static inline enum rtl_rx_result rtl_rx_poll(const struct rtl_ring *r, uint32_t *len, uint32_t *status)
{
    uint32_t s = r->desc[rtl_ring_slot(r, r->cur)].opts1;
    *status = s;
    *len = 0;
    if ((s & RTL_DESC_OWN) != 0u) {
        return RTL_RX_NONE;
    }
    if ((s & RTL_RX_RES) != 0u) {
        return RTL_RX_ERR;
    }
    if ((s & (RTL_DESC_FIRST_FRAG | RTL_DESC_LAST_FRAG)) !=
        (RTL_DESC_FIRST_FRAG | RTL_DESC_LAST_FRAG)) {
        return RTL_RX_FRAG;
    }
    uint32_t raw = s & RTL_RX_LEN_MASK;
    if (raw < RTL_ETH_FCS_LEN) {
        return RTL_RX_ERR;
    }
    *len = raw - RTL_ETH_FCS_LEN;
    return RTL_RX_OK;
}

/* Re-arm the slot at r->cur with addr and advance. Must only follow a
 * poll that did not return RTL_RX_NONE. Returns the slot re-armed. */
static inline uint32_t rtl_rx_release(struct rtl_ring *r, uint64_t addr, uint32_t buf_size)
{
    uint32_t slot = rtl_ring_slot(r, r->cur);
    rtl_rx_arm(&r->desc[slot], addr, buf_size);
    r->cur++;
    return slot;
}

#endif /* ETH_RTL8169_RING_H */
