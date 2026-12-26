/*
 * test_camrtc_late_reply.c - the Jetson camera firmware (RCE) drivers against
 * a fake RCE that answers late or never (#1874).
 *
 * The real camrtc.c, camrtc_ivc.c and camrtc_capture.c of
 * kernel/drivers/camrtc are compiled into this file. The registers and the
 * shared memory they use are plain memory mapped at the Tegra234 addresses.
 * Faked: the RCE behind them (mailbox, ring handshake, control requests,
 * captures), BPMP, the clock (1 us per read of the counter) and the spinlock.
 *
 * As L4T's driver expects it, the fake RCE finds the VI channel of a capture
 * through the channel id in the message header, and answers with that id.
 *
 * Every test runs in its own process and so starts with a fresh driver.
 * Not covered: the real registers, the real firmware's timing, and imx219.c.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#define CHECK(cond) \
    do { \
        if (!(cond)) { \
            printf("    %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            exit(1); \
        } \
    } while (0)

/* ---- Kernel headers the drivers include, replaced ---- */
#define DEBUG_H
#define TIMER_H
#define SPINLOCK_H
static void no_log(const char *fmt, ...) { (void)fmt; }
#define WARN(...) no_log(__VA_ARGS__)
#define INFO(...) no_log(__VA_ARGS__)

typedef struct { int held; } spinlock_t;
typedef uint64_t irq_flags_t;
#define DEFINE_SPINLOCK(v) spinlock_t v
static inline irq_flags_t spin_lock_irqsave(spinlock_t *l)
{
    CHECK(!l->held);
    l->held = 1;
    return 0;
}
static inline void spin_unlock_irqrestore(spinlock_t *l, irq_flags_t flags)
{
    (void)flags;
    CHECK(l->held);
    l->held = 0;
}

static uint64_t now_us;
static void rce_run(void);
static uint64_t timer_get_frequency(void) { return 1000000u; }
static uint64_t timer_get_count(void)
{
    now_us++;
    rce_run();
    return now_us;
}
static void timer_busy_wait_us(uint64_t us)
{
    for (uint64_t end = now_us + us; now_us < end;) {
        now_us++;
        rce_run();
    }
}

#include "platform.h"
#include "bpmp.h"
int bpmp_clk_enable(uint32_t id) { (void)id; return 0; }
int bpmp_reset_deassert(uint32_t id) { (void)id; return 0; }

/* ---- The drivers; their only assembly is `__asm__ volatile("dsb sy" ...)` ---- */
#define __asm__
#define volatile(...) ((void)0)
#include "../../kernel/drivers/camrtc/camrtc.c"
#define mmio_read32  ivc_mmio_read32
#define mmio_write32 ivc_mmio_write32
#include "../../kernel/drivers/camrtc/camrtc_ivc.c"
#undef mmio_read32
#undef mmio_write32
#include "../../kernel/drivers/camrtc/camrtc_capture.c"
#undef volatile
#undef __asm__

/* ---- Fake RCE ---- */
#define NEVER UINT64_MAX
#define NO_CHANNEL UINT32_MAX

#define REG(addr)   (*(volatile uint32_t *)(uintptr_t)(addr))
#define HSP         ((uintptr_t)TEGRA234_RCE_HSP_BASE)
#define MBOX_TO_RCE   REG(HSP + 0x10000u)
#define MBOX_FROM_RCE REG(HSP + 0x18000u)
#define FULL        0x80000000u

/* Answer delays; NEVER loses the answer (the request is still carried out). */
static uint64_t mbox_delay = 5, ctrl_delay = 5, cap_delay = 5;

struct frame {
    uint64_t at;
    uint32_t mbox;                      /* mailbox answers */
    uint8_t data[CAMRTC_CTRL_FRAME_SIZE];
    uint32_t sequence;                  /* captures: of the descriptor, when taken */
    uint32_t index;
    bool stray;                         /* answers no capture */
};
struct fifo { struct frame f[16]; unsigned head, tail; };

struct ring {
    uintptr_t rx, tx;                   /* as the AP names them */
    uint32_t frame_size, nframes;
    struct fifo out;
};
static struct fifo mbox_out;
static struct ring ctrl_ring, cap_ring;
static bool bound;
static bool mbox_stuck;                 /* RCE doesn't read its mailbox */
static unsigned refuse_ch_setups;       /* how many CH_SETUPs to refuse */
static uint32_t channels;               /* VI channels set up so far */
/* A capture whose frame VI may still write: ended by its STATUS_IND or by the
 * reset of its channel. */
static bool dma_live;
static uint32_t dma_channel;
static uint32_t barrier = NO_CHANNEL;   /* the channel of the last barrier */
static uint32_t reset_result;           /* non-zero: CHANNEL_RESETs fail */
static unsigned resets_taken;
static unsigned captures_taken, ctrl_taken;

static struct frame *fifo_add(struct fifo *q, uint64_t delay)
{
    CHECK(q->tail - q->head < 16u);
    struct frame *f = &q->f[q->tail++ % 16u];
    memset(f, 0, sizeof(*f));
    f->at = delay == NEVER ? NEVER : now_us + delay;
    return f;
}

/* The next answer that is due, or NULL. Lost ones are skipped. */
static struct frame *fifo_due(struct fifo *q)
{
    while (q->head != q->tail && q->f[q->head % 16u].at == NEVER) {
        q->head++;
    }
    if (q->head == q->tail || now_us < q->f[q->head % 16u].at) {
        return NULL;
    }
    return &q->f[q->head % 16u];
}

#define RCE_MARK 0x5AFEC0DEu            /* RCE's own word in a ring header */

static void rce_bind(uintptr_t region)
{
    const struct camrtc_tlv_ivc_setup *tlv = (const void *)region;
    CHECK(tlv[0].tag == CAMRTC_TAG_IVC_SETUP && tlv[1].tag == CAMRTC_TAG_IVC_SETUP);
    ctrl_ring = (struct ring){ .rx = tlv[0].rx_iova, .tx = tlv[0].tx_iova,
        .frame_size = tlv[0].rx_frame_size, .nframes = tlv[0].rx_nframes };
    cap_ring = (struct ring){ .rx = tlv[1].rx_iova, .tx = tlv[1].tx_iova,
        .frame_size = tlv[1].rx_frame_size, .nframes = tlv[1].rx_nframes };
    REG(ctrl_ring.rx + 8u) = RCE_MARK;
    bound = true;
}

static void rce_mailbox(void)
{
    if ((MBOX_TO_RCE & FULL) && !mbox_stuck) {
        uint32_t id = (MBOX_TO_RCE >> 24) & 0x7Fu, param = MBOX_TO_RCE & 0xFFFFFFu;
        MBOX_TO_RCE = 0;
        if (id == CAMRTC_HSP_CH_SETUP) {
            uint32_t status = bound ? RTCPU_CH_ERR_ALREADY : RTCPU_CH_SUCCESS;
            if (refuse_ch_setups != 0) {
                refuse_ch_setups--;
                status = RTCPU_CH_ERR_NO_SERVICE;
            } else if (!bound) {
                rce_bind((uintptr_t)param << 8);
            }
            param = status;
        }
        if (id != CAMRTC_HSP_IRQ) {
            fifo_add(&mbox_out, mbox_delay)->mbox = (id << 24) | param;
        }
    }
    struct frame *f = fifo_due(&mbox_out);
    if (f != NULL && !(MBOX_FROM_RCE & FULL)) {
        MBOX_FROM_RCE = f->mbox | FULL;
        mbox_out.head++;
    }
}

static void rce_control(const uint32_t *req)
{
    struct frame *f = fifo_add(&ctrl_ring.out, ctrl_delay);
    uint32_t *resp = (uint32_t *)f->data;
    ctrl_taken++;
    resp[1] = req[1];
    if (req[0] == CAPTURE_PHY_STREAM_OPEN_REQ) {
        resp[0] = CAPTURE_PHY_STREAM_OPEN_RESP;
        resp[2] = req[2];               /* the stream id, to tell answers apart */
    } else if (req[0] == CAPTURE_CSI_STREAM_SET_CONFIG_REQ) {
        resp[0] = CAPTURE_CSI_STREAM_SET_CONFIG_RESP;
    } else if (req[0] == CAPTURE_CHANNEL_RESET_REQ) {
        CHECK(req[1] < channels && barrier == req[1]);
        CHECK(req[2] == CAPTURE_CHANNEL_RESET_FLAG_IMMEDIATE);
        barrier = NO_CHANNEL;
        resets_taken++;
        resp[0] = CAPTURE_CHANNEL_RESET_RESP;
        resp[2] = reset_result;
        if (reset_result == 0 && dma_channel == req[1]) {
            dma_live = false;
        }
    } else {
        CHECK(req[0] == CAPTURE_CHANNEL_SETUP_REQ);
        struct camrtc_capture_channel_setup_resp body = { .channel_id = channels++ };
        resp[0] = CAPTURE_CHANNEL_SETUP_RESP;
        memcpy(&resp[2], &body, sizeof(body));
    }
}

static uintptr_t desc_of(uint32_t index)
{
    return camrtc_vi_req_ring_iova() + index * camrtc_vi_req_request_size();
}

static uint32_t desc_sequence(uint32_t index)
{
    return ((volatile struct camrtc_capture_descriptor_header *)desc_of(index))->sequence;
}

static volatile struct camrtc_capture_status *desc_status(uint32_t index)
{
    return (volatile struct camrtc_capture_status *)
        (desc_of(index) + CAMRTC_DESC_STATUS_OFFSET);
}

static void rce_capture(const uint32_t *req)
{
    if (req[0] == CAPTURE_RESET_BARRIER_IND) {
        barrier = req[1];
        return;
    }
    CHECK(req[0] == CAPTURE_REQUEST_REQ);
    CHECK(req[1] < channels);           /* a channel that exists */
    CHECK(req[2] < camrtc_vi_req_queue_depth());
    CHECK(!dma_live);                   /* all captures share one buffer */
    dma_live = true;
    dma_channel = req[1];
    captures_taken++;
    struct frame *f = fifo_add(&cap_ring.out, cap_delay);
    uint32_t *ind = (uint32_t *)f->data;
    ind[0] = CAPTURE_STATUS_IND;
    ind[1] = req[1];
    ind[2] = req[2];
    f->index = req[2];
    f->sequence = desc_sequence(req[2]);
}

static void rce_ring(struct ring *r, void (*serve)(const uint32_t *req))
{
    /* The ring handshake, RCE's side (tegra_ivc_notified). */
    uint32_t local = REG(r->rx + 4u), remote = REG(r->tx + 4u);
    if (remote == IVC_STATE_SYNC) {
        REG(r->rx) = 0;
        REG(r->tx + 64u) = 0;
        REG(r->rx + 4u) = IVC_STATE_ACK;
        return;
    }
    if (local == IVC_STATE_ACK) {
        REG(r->rx + 4u) = IVC_STATE_ESTABLISHED;
        return;
    }
    if (local != IVC_STATE_ESTABLISHED || remote != IVC_STATE_ESTABLISHED) {
        return;
    }
    uint32_t taken = REG(r->tx + 64u);
    if (REG(r->tx) != taken) {
        uint32_t req[CAMRTC_CTRL_FRAME_SIZE / 4u] = { 0 };
        memcpy(req, (void *)(r->tx + 128u + (taken % r->nframes) * r->frame_size),
               r->frame_size);
        REG(r->tx + 64u) = taken + 1u;
        serve(req);
    }
    struct frame *f = fifo_due(&r->out);
    if (f != NULL) {
        if (r == &cap_ring && !f->stray) {
            if (dma_channel == ((const uint32_t *)f->data)[1]) {
                dma_live = false;
            }
            /* The descriptor is RCE's until it has answered, here even if the
             * channel was halted meanwhile: only the frame has ended then. */
            CHECK(desc_sequence(f->index) == f->sequence);
            desc_status(f->index)->status = CAPTURE_STATUS_SUCCESS;
            desc_status(f->index)->sof_timestamp = f->sequence;
        }
        uint32_t sent = REG(r->rx);
        memcpy((void *)(r->rx + 128u + (sent % r->nframes) * r->frame_size),
               f->data, r->frame_size);
        REG(r->rx) = sent + 1u;
        r->out.head++;
    }
}

static void rce_run(void)
{
    rce_mailbox();
    if (bound) {
        rce_ring(&cap_ring, rce_capture);   /* first: a barrier goes before its reset */
        rce_ring(&ctrl_ring, rce_control);
    }
}

/* ---- What imx219.c does with the drivers ---- */
#define FRAME_MS 1500u
#define WAIT_US  CAMRTC_CAPTURE_WAIT_US(FRAME_MS, FRAME_MS)

static int open_stream(uint32_t stream, uint32_t *result)
{
    *result = 0xFFFFFFFFu;
    return camrtc_capture_phy_stream_open(stream, 1u, 0u, result);
}

static int open_channel(void)
{
    uint32_t result = 0xFFFFFFFFu, id = 0xFFFFFFFFu;
    int rc = camrtc_capture_channel_setup(1u, 1u, camrtc_vi_req_ring_iova(),
        camrtc_vi_req_meminfo_iova(), camrtc_vi_req_queue_depth(),
        camrtc_vi_req_request_size(), camrtc_vi_req_meminfo_size(),
        &result, &id, NULL);
    CHECK(rc != 0 || (result == 0 && id == channels - 1u));
    return rc;
}

static void session_open(void)
{
    CHECK(camrtc_capture_init() == 0);
    CHECK(open_channel() == 0);
}

/* 0 only with a frame of this very capture. */
static int capture_within(uint32_t wait_us)
{
    static uint32_t sequence;
    struct camrtc_capture_slot slot;
    sequence++;
    int rc = camrtc_capture_next_slot(&slot, wait_us);
    if (rc != 0) {
        return rc;
    }
    CHECK(slot.desc == desc_of(slot.buffer_index));
    CHECK(slot.meminfo == camrtc_vi_req_meminfo_iova()
                          + slot.buffer_index * camrtc_vi_req_meminfo_size());
    memset((void *)slot.desc, 0, camrtc_vi_req_request_size());
    ((struct camrtc_capture_descriptor_header *)slot.desc)->sequence = sequence;
    uint32_t index = 0xFFFFFFFFu;
    rc = camrtc_capture_request(slot.buffer_index, &index, wait_us);
    if (rc != 0) {
        return rc;
    }
    CHECK(index == slot.buffer_index);
    CHECK(desc_status(index)->status == CAPTURE_STATUS_SUCCESS);
    CHECK(desc_status(index)->sof_timestamp == sequence);
    return 0;
}

static int capture(void) { return capture_within(WAIT_US); }

/* ---- Tests ---- */
static void test_prompt_replies(void)
{
    uint32_t r;
    session_open();
    for (uint32_t i = 1; i <= 100; i++) {
        CHECK(open_stream(i, &r) == 0 && r == i);
        CHECK(capture() == 0);
    }
}

/* The descriptor allows 1.5 s to the frame start and 1.5 s more to its end. */
static void test_wait_covers_the_descriptor(void)
{
    session_open();
    cap_delay = 2 * FRAME_MS * 1000u;
    CHECK(capture() == 0);
}

/* The indication of a capture that timed out comes while the next one waits. */
static void test_late_capture(void)
{
    session_open();
    cap_delay = WAIT_US + 500000u;
    CHECK(capture() == -3);
    cap_delay = 5;
    for (int i = 0; i < 40; i++) {
        CHECK(capture() == 0);
    }
}

/* It is in the ring already. */
static void test_late_capture_already_there(void)
{
    session_open();
    cap_delay = WAIT_US + 500000u;
    CHECK(capture() == -3);
    timer_busy_wait_us(1000000u);
    cap_delay = 5;
    CHECK(capture() == 0 && capture() == 0);
}

/* No answer: one more caller waits, the others fail at once and send nothing.
 * The session reset ends that. */
static void test_dead_capture_until_reset(void)
{
    session_open();
    cap_delay = NEVER;
    CHECK(capture() == -3);
    uint64_t t = now_us;
    CHECK(capture() == -6);
    CHECK(now_us - t >= WAIT_US);
    t = now_us;
    CHECK(capture() == -6 && capture() == -6);
    CHECK(now_us - t < 1000u);
    CHECK(captures_taken == 1);
    cap_delay = 5;
    camrtc_capture_session_reset();
    CHECK(open_channel() == 0);
    CHECK(capture() == 0 && capture() == 0);
}

/* The old channel answers only after the reset, during a new capture. */
static void test_late_capture_after_reset(void)
{
    session_open();
    cap_delay = WAIT_US + 100000u;
    CHECK(capture() == -3);
    camrtc_capture_session_reset();
    CHECK(open_channel() == 0);
    cap_delay = 200000u;
    CHECK(capture() == 0);
    cap_delay = 5;
    CHECK(capture() == 0 && capture() == 0);
}

/* A frame with the capture's channel and slot but another opcode, or with only
 * one of channel and slot, neither answers a capture nor ends one that is
 * owed. */
static void stray_frame(uint32_t msg_id, uint32_t channel, uint32_t index)
{
    struct frame *f = fifo_add(&cap_ring.out, 1000u);
    uint32_t *ind = (uint32_t *)f->data;
    f->stray = true;
    ind[0] = msg_id;
    ind[1] = channel;
    ind[2] = index;
}

static void test_stray_capture_frames(void)
{
    for (uint32_t i = 0; i < 3; i++) {
        session_open();
        const uint32_t id = i == 0 ? CAPTURE_REQUEST_REQ : CAPTURE_STATUS_IND;
        const uint32_t channel = channels - 1u + (i == 1);
        const uint32_t index = g_next_buffer_index + (i == 2);
        const unsigned captures_before = captures_taken;
        stray_frame(id, channel, index);
        cap_delay = NEVER;
        CHECK(capture() == -3);             /* the stray came during the wait */
        cap_delay = 5;
        stray_frame(id, channel, index);
        CHECK(capture() == -6);             /* and now while it is owed */
        CHECK(open_channel() == -6);
        CHECK(captures_taken == captures_before + 1u);
        camrtc_capture_session_reset();
    }
}

/* The reset frees the frame buffer only if RCE has halted the channel. Until
 * then nothing is captured and no other channel is set up. */
static void test_reset_without_halt(void)
{
    uint32_t r;
    for (int lost = 0; lost < 2; lost++) {
        session_open();
        const uint32_t channels_before = channels;
        const unsigned captures_before = captures_taken;
        cap_delay = NEVER;
        CHECK(capture() == -3);
        cap_delay = 5;
        reset_result = lost ? 0 : 8;        /* CAPTURE_ERROR_TIMEOUT */
        ctrl_delay = lost ? 1100000u : 5;
        camrtc_capture_session_reset();
        ctrl_delay = 5;
        CHECK(open_channel() == -6);
        CHECK(capture() == -6);
        CHECK(channels == channels_before && captures_taken == captures_before + 1u);
        CHECK(open_stream(3, &r) == 0 && r == 3);
        reset_result = 0;
        camrtc_capture_session_reset();     /* repeated, and confirmed */
        CHECK(open_channel() == 0);
        CHECK(capture() == 0 && capture() == 0);
        camrtc_capture_session_reset();
    }
}

/* Without a channel, or with a halted one, there is nothing to halt. */
static void test_reset_halts_once(void)
{
    CHECK(camrtc_capture_init() == 0);
    camrtc_capture_session_reset();
    CHECK(resets_taken == 0);
    CHECK(open_channel() == 0);
    CHECK(capture() == 0);
    camrtc_capture_session_reset();
    camrtc_capture_session_reset();
    CHECK(resets_taken == 1);
}

/* A lost reply to the reset refuses nothing when no capture is owed. */
static void test_lost_reset_reply(void)
{
    session_open();
    CHECK(capture() == 0);
    ctrl_delay = NEVER;
    camrtc_capture_session_reset();
    CHECK(resets_taken == 1);
    ctrl_delay = 5;
    CHECK(open_channel() == 0);
    CHECK(capture() == 0);
}

/* CHANNEL_RESET's reply carries a VI channel id, the others a transaction. */
static void test_late_reset_reply(void)
{
    uint32_t r;
    channels = 2;                           /* the second request's number, too */
    session_open();
    ctrl_delay = 1500000u;
    camrtc_capture_session_reset();
    ctrl_delay = 600000u;                   /* the reply to the reset comes first */
    for (uint32_t i = 1; i <= 8; i++) {
        CHECK(open_stream(i, &r) == 0 && r == i);
    }
}

static void test_late_control_reply(void)
{
    uint32_t r;
    session_open();
    for (int there = 0; there < 2; there++) {
        ctrl_delay = 1500000u;
        CHECK(open_stream(7, &r) == -3);
        if (there) {
            timer_busy_wait_us(1000000u);
        }
        ctrl_delay = 5;
        for (uint32_t i = 1; i <= 3; i++) {
            CHECK(open_stream(i, &r) == 0 && r == i);
        }
    }
}

static void test_dead_control_until_reset(void)
{
    uint32_t r;
    session_open();
    const unsigned before = ctrl_taken;
    ctrl_delay = NEVER;
    CHECK(open_stream(7, &r) == -3);
    CHECK(open_stream(8, &r) == -6);
    uint64_t t = now_us;
    CHECK(open_stream(8, &r) == -6);
    CHECK(now_us - t < 1000u);
    CHECK(ctrl_taken == before + 1u);
    ctrl_delay = 5;
    camrtc_capture_session_reset();
    CHECK(open_stream(9, &r) == 0 && r == 9);
}

static void test_late_control_reply_after_reset(void)
{
    uint32_t r;
    session_open();
    ctrl_delay = 1100000u;
    CHECK(open_stream(7, &r) == -3);
    camrtc_capture_session_reset();
    ctrl_delay = 200000u;
    CHECK(open_stream(8, &r) == 0 && r == 8);
    CHECK(open_stream(9, &r) == 0 && r == 9);
}

/* CH_SETUP times out, but RCE has bound the region. The retry leaves the
 * region alone and finds it bound. */
static void check_ch_setup_recovers(void)
{
    CHECK(REG(ctrl_ring.rx + 8u) == RCE_MARK);
    CHECK(camrtc_ch_setup_region_phys() != 0);
    CHECK(camrtc_ch_setup_capture_rx_iova() == cap_ring.rx);
    CHECK(camrtc_ch_setup_capture_tx_iova() == cap_ring.tx);
    session_open();
    CHECK(capture() == 0);
}

static void test_ch_setup_late(void)
{
    CHECK(camrtc_init() == 0);
    mbox_delay = 1500000u;
    CHECK(camrtc_ch_setup_capture_control() == -2);
    CHECK(camrtc_ch_setup_region_phys() == 0);
    mbox_delay = 5;
    CHECK(camrtc_ch_setup_capture_control() == 0);
    check_ch_setup_recovers();
}

static void test_ch_setup_reply_lost(void)
{
    CHECK(camrtc_init() == 0);
    mbox_delay = NEVER;
    CHECK(camrtc_ch_setup_capture_control() == -2);
    mbox_delay = 5;
    CHECK(camrtc_ch_setup_capture_control() == -2);
    uint64_t t = now_us;
    CHECK(camrtc_ch_setup_capture_control() == -2);
    CHECK(now_us - t < 1000u);
    camrtc_capture_session_reset();
    CHECK(camrtc_ch_setup_capture_control() == 0);
    check_ch_setup_recovers();
}

/* RCE refuses the first request, late, and binds the region at the retry. The
 * retry takes the refusal for its own answer (the reset made it forget the
 * first), but the region stays RCE's. */
static void test_ch_setup_late_refusal_after_reset(void)
{
    CHECK(camrtc_init() == 0);
    refuse_ch_setups = 1;
    mbox_delay = 1100000u;
    CHECK(camrtc_ch_setup_capture_control() == -2);
    CHECK(!bound);
    camrtc_capture_session_reset();
    mbox_delay = 200000u;
    CHECK(camrtc_ch_setup_capture_control() == -3);
    CHECK(bound);
    CHECK(camrtc_ch_setup_capture_control() == 0);
    mbox_delay = 5;
    check_ch_setup_recovers();
}

/* ALREADY for a region nobody asked for is still a refusal. */
static void test_ch_setup_already_at_first(void)
{
    CHECK(camrtc_init() == 0);
    bound = true;
    ctrl_ring.rx = ctrl_ring.tx = cap_ring.rx = cap_ring.tx =
        CAMRTC_CTRL_REGION_PHYS + CAMRTC_IVC_CONFIG_SIZE;
    CHECK(camrtc_ch_setup_capture_control() == -3);
    CHECK(camrtc_ch_setup_region_phys() == 0);
    CHECK(camrtc_ch_setup_capture_control() == -3);
}

/* A CH_SETUP that never left the AP is no reason to take ALREADY for success. */
static void test_ch_setup_not_sent(void)
{
    CHECK(camrtc_init() == 0);
    mbox_stuck = true;
    MBOX_TO_RCE = FULL;                     /* an IRQ message RCE hasn't read */
    CHECK(camrtc_ch_setup_capture_control() == -2);
    mbox_stuck = false;
    bound = true;
    ctrl_ring.rx = ctrl_ring.tx = cap_ring.rx = cap_ring.tx =
        CAMRTC_CTRL_REGION_PHYS + CAMRTC_IVC_CONFIG_SIZE;
    CHECK(camrtc_ch_setup_capture_control() == -3);
    CHECK(camrtc_ch_setup_region_phys() == 0);
}

/* A mailbox answer with the same opcode is not the next request's answer. */
static void test_late_mailbox_reply(void)
{
    uint32_t r = 0;
    CHECK(camrtc_init() == 0);
    for (int there = 0; there < 2; there++) {
        mbox_delay = 150000u;
        CHECK(camrtc_send_msg(CAMRTC_HSP_PING, 1u, &r, 100000u) == -2);
        if (there) {
            timer_busy_wait_us(100000u);
        }
        mbox_delay = 5;
        for (uint32_t i = 2; i <= 4; i++) {
            CHECK(camrtc_send_msg(CAMRTC_HSP_PING, i, &r, 100000u) == 0 && r == i);
        }
    }
}

static void map_at(uintptr_t base, size_t size)
{
    void *p = mmap((void *)base, size, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    CHECK(p == (void *)base);
}

int main(void)
{
    static const struct { const char *name; void (*fn)(void); } tests[] = {
        { "prompt replies", test_prompt_replies },
        { "the wait covers what the descriptor allows", test_wait_covers_the_descriptor },
        { "a late capture is not the next one's", test_late_capture },
        { "a late capture already in the ring", test_late_capture_already_there },
        { "no capture reply: refused until the reset", test_dead_capture_until_reset },
        { "a capture reply from before the reset", test_late_capture_after_reset },
        { "a stray frame ends no capture", test_stray_capture_frames },
        { "a reset frees the buffer only if the channel halted", test_reset_without_halt },
        { "a reset halts a channel once", test_reset_halts_once },
        { "no reply to the reset", test_lost_reset_reply },
        { "a late reply to the reset", test_late_reset_reply },
        { "a late control reply is not the next one's", test_late_control_reply },
        { "no control reply: refused until the reset", test_dead_control_until_reset },
        { "a control reply from before the reset", test_late_control_reply_after_reset },
        { "CH_SETUP answered late", test_ch_setup_late },
        { "CH_SETUP answer lost", test_ch_setup_reply_lost },
        { "CH_SETUP: a late refusal after the reset", test_ch_setup_late_refusal_after_reset },
        { "CH_SETUP: ALREADY at the first try", test_ch_setup_already_at_first },
        { "CH_SETUP never sent", test_ch_setup_not_sent },
        { "a late mailbox reply", test_late_mailbox_reply },
    };
    int failed = 0;
    map_at(TEGRA234_RCE_HSP_BASE, 0x100000u);   /* HSP and rce-pm */
    map_at(NC_MEM_BASE, NC_MEM_SIZE);
    REG(HSP + HSP_DIMENSIONING_REG) = 0x00080048u;
    REG(TEGRA234_RCE_PM_BASE + RCE_PM_R5_CTRL_0) = RCE_PM_FWLOADDONE;
    for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
        fflush(stdout);
        pid_t p = fork();
        if (p == 0) {
            tests[i].fn();
            exit(0);
        }
        int st = 0;
        CHECK(p > 0 && waitpid(p, &st, 0) == p);
        bool ok = WIFEXITED(st) && WEXITSTATUS(st) == 0;
        printf("  %s: %s\n", ok ? "PASS" : "FAIL", tests[i].name);
        failed += !ok;
    }
    printf("%s\n", failed ? "RCE reply tests FAILED" : "All RCE reply tests passed");
    return failed != 0;
}
