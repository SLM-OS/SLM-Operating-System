/*
 * camrtc_capture.c — Capture-control message wrappers (IMX219
 * bring-up path).
 *
 * Sits above camrtc.c (HSP-VM transport) and camrtc_ivc.c (ring
 * transport). Owns the static channel state for the
 * capture-control IVC channel, the typed message structs, and the
 * request/response correlation logic.
 */

#include "camrtc_capture.h"

#if defined(ENABLE_BOOT_TESTS)
uint32_t camrtc_test_capture_init_calls;
uint32_t camrtc_test_session_reset_calls;
#endif

#if defined(PLATFORM_JETSON_ORIN_NANO)

#include "camrtc.h"
#include "camrtc_channels.h"
#include "camrtc_ivc.h"
#include "camrtc_layout.h"
#include "debug.h"
#include "platform.h"
#include "timer.h"

/* CH_SETUP geometry comes from `camrtc_layout.h`, shared with
 * `camrtc.c`. The control-channel rx/tx IOVAs are computed locally
 * (`region_phys + CAMRTC_IVC_CONFIG_SIZE` and one queue further);
 * the capture-channel IOVAs come from
 * `camrtc_ch_setup_capture_{rx,tx}_iova` accessors so this file
 * doesn't have to track the queue-size arithmetic. */
#define CAPTURE_CTRL_QUEUE_BYTES \
    (TEGRA_IVC_HEADER_SIZE + CAMRTC_CTRL_NFRAMES * CAMRTC_CTRL_FRAME_SIZE)

/* ---- Module state ---- */

/* What makes a reply the answer to one request. */
struct rce_reply_key {
    uint32_t header_id;     /* header word 1: transaction, or VI channel id */
    bool     capture;       /* only a STATUS_IND for buffer_index counts */
    uint32_t buffer_index;
};

/* A ring pair on which RCE answers each request with one frame. */
struct rce_ring {
    struct camrtc_ivc_channel chan;
    /* A request's caller gave up on its reply. Nothing is sent until that
     * reply has come or the session is reset (#1874). */
    bool                      reply_owed;
    /* A later caller has waited for the owed reply, too: the others don't. */
    bool                      owed_wait_done;
    struct rce_reply_key      owed;
};

static struct rce_ring g_ctrl;
static struct rce_ring g_cap;
static bool            g_ctrl_ready;
/* CHANNEL_RESET's reply carries a VI channel id (below 64) where the others
 * carry their transaction, so the transactions stay above those. */
#define RCE_FIRST_TRANSACTION 0x1000u
static uint32_t        g_next_transaction = RCE_FIRST_TRANSACTION;
/* The VI channel of the last successful CHANNEL_SETUP. Captures name it in
 * their header, as L4T's vi_capture_request does. */
static uint32_t        g_vi_channel_id;
/* That channel has been set up and not halted since. */
static bool            g_vi_channel_running;
/* Rotates through the request ring, so that a late STATUS_IND differs from
 * the next capture's, and no slot is rewritten while RCE may still own it. */
static uint32_t        g_next_buffer_index;

/* ---- byte memcpy / cmp (no <string.h>) ---- */

static void mem_copy(void *dst, const void *src, uint32_t n)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    for (uint32_t i = 0; i < n; i++) d[i] = s[i];
}

/* ---- Request / reply ---- */

/* How long a control request may take. The same upper bound as CH_SETUP
 * (camrtc.c). */
#define RCE_CTRL_TIMEOUT_US 1000000u

#define RCE_REPLY_BODY(type) (sizeof(struct capture_msg_header) + sizeof(type))
_Static_assert(RCE_REPLY_BODY(struct camrtc_capture_channel_setup_resp)
                   <= CAMRTC_CTRL_FRAME_SIZE
               && RCE_REPLY_BODY(struct capture_phy_stream_open_resp)
                   <= CAMRTC_CTRL_FRAME_SIZE
               && RCE_REPLY_BODY(struct capture_csi_stream_set_config_resp)
                   <= CAMRTC_CTRL_FRAME_SIZE,
               "control replies must fit a capture-control frame");
_Static_assert(RCE_REPLY_BODY(struct camrtc_capture_status_ind)
                   <= CAMRTC_CAP_FRAME_SIZE,
               "STATUS_IND must fit a capture frame");

static bool reply_matches(const uint8_t *frame, struct rce_reply_key key)
{
    struct capture_msg_header hdr;
    mem_copy(&hdr, frame, sizeof(hdr));
    if (hdr.transaction != key.header_id) {
        return false;
    }
    if (!key.capture) {
        return true;    /* an error reply has another opcode: ring_call's -4 */
    }
    /* Nothing but its STATUS_IND says that a capture has ended. */
    if (hdr.msg_id != CAPTURE_STATUS_IND) {
        return false;
    }
    struct camrtc_capture_status_ind ind;
    mem_copy(&ind, frame + sizeof(hdr), sizeof(ind));
    return ind.buffer_index == key.buffer_index;
}

/* Wait up to timeout_us for the reply to `key`; 0 only looks. Any other
 * frame answers a request that was given up on earlier: drop it. `frame`
 * holds one frame of the ring. 0, or -2 when it has not come. */
static int ring_wait_reply(struct rce_ring *r, struct rce_reply_key key,
                           uint8_t *frame, uint32_t timeout_us)
{
    uint64_t start = timer_get_count();
    uint64_t ticks_per_us = timer_get_frequency() / 1000000u;
    if (ticks_per_us == 0u) {
        ticks_per_us = 1u;
    }
    /* More frames than the ring holds are not late replies. */
    for (uint32_t dropped = 0; dropped <= r->chan.nframes; dropped++) {
        uint64_t waited_us = (timer_get_count() - start) / ticks_per_us;
        uint32_t left_us = waited_us < timeout_us
                         ? timeout_us - (uint32_t)waited_us : 0u;
        int rc = camrtc_ivc_recv_wait(&r->chan, frame, r->chan.frame_size,
                                      (uint32_t *)0, left_us);
        if (rc != 0) {
            return rc;
        }
        if (reply_matches(frame, key)) {
            return 0;
        }
        struct capture_msg_header hdr;
        mem_copy(&hdr, frame, sizeof(hdr));
        WARN("camrtc: dropped a late reply (msg_id=0x%x id=0x%x)",
             (unsigned)hdr.msg_id, (unsigned)hdr.transaction);
    }
    return -2;
}

/* Take the reply that is owed off the ring. False if it has not come. With
 * an RCE that never answers only one caller waits; the others fail at once,
 * as in the BPMP driver (#1691). */
static bool ring_take_owed(struct rce_ring *r, uint8_t *frame,
                           uint32_t timeout_us)
{
    if (!r->reply_owed) {
        return true;
    }
    if (ring_wait_reply(r, r->owed, frame,
                        r->owed_wait_done ? 0u : timeout_us) != 0) {
        r->owed_wait_done = true;
        return false;
    }
    r->reply_owed = false;
    r->owed_wait_done = false;
    WARN("camrtc: dropped the late reply to a request that had timed out");
    return true;
}

static void ring_forget_owed(struct rce_ring *r)
{
    r->reply_owed = false;
    r->owed_wait_done = false;
}

/* Send one request and wait for its reply, which must be `reply_id`.
 * Returns 0 with the reply in `frame`, or the public functions' -2 / -3 /
 * -4 / -6. */
static int ring_call(struct rce_ring *r, const char *what,
                     const void *req, uint32_t req_len,
                     struct rce_reply_key key, uint32_t reply_id,
                     uint8_t *frame, uint32_t timeout_us)
{
    if (!ring_take_owed(r, frame, timeout_us)) {
        WARN("%s: not sent, RCE still owes the reply to an earlier request",
             what);
        return -6;
    }
    int rc = camrtc_ivc_send(&r->chan, req, req_len);
    if (rc != 0) {
        WARN("%s: ivc_send failed rc=%d", what, rc);
        return -2;
    }
    rc = ring_wait_reply(r, key, frame, timeout_us);
    if (rc != 0) {
        r->reply_owed = true;
        r->owed = key;
        WARN("%s: no reply rc=%d (timeout_us=%u)", what, rc,
             (unsigned)timeout_us);
        return -3;
    }
    struct capture_msg_header hdr;
    mem_copy(&hdr, frame, sizeof(hdr));
    if (hdr.msg_id != reply_id) {
        WARN("%s: wrong msg_id 0x%x (expected 0x%x)", what,
             (unsigned)hdr.msg_id, (unsigned)reply_id);
        return -4;
    }
    return 0;
}

/* A transaction id RCE will echo back. */
static uint32_t next_transaction(void)
{
    uint32_t tx = g_next_transaction++;
    if (g_next_transaction == 0u) {
        g_next_transaction = RCE_FIRST_TRANSACTION;
    }
    return tx;
}

/* Halt the VI channel and drop its queued captures, as L4T's
 * vi_capture_reset does: a barrier behind the requests on the capture ring,
 * then CHANNEL_RESET, which RCE answers once its cleanup is complete. True if
 * it has: VI writes no frame of that channel any more. */
static bool vi_channel_halt(void)
{
    /* The barrier is a bare header; it gets no reply of its own. */
    struct capture_msg_header barrier = {
        .msg_id = CAPTURE_RESET_BARRIER_IND,
        .transaction = g_vi_channel_id,     /* the header's channel_id */
    };
    int rc = camrtc_ivc_send(&g_cap.chan, &barrier, sizeof(barrier));
    if (rc != 0) {
        WARN("channel_reset: barrier not sent, rc=%d", rc);
        return false;
    }

    struct {
        struct capture_msg_header               hdr;
        struct camrtc_capture_channel_reset_req body;
    } req = {
        .hdr  = { .msg_id = CAPTURE_CHANNEL_RESET_REQ,
                  .transaction = g_vi_channel_id },
        .body = { .reset_flags = CAPTURE_CHANNEL_RESET_FLAG_IMMEDIATE },
    };
    uint8_t resp_buf[CAMRTC_CTRL_FRAME_SIZE];
    rc = ring_call(&g_ctrl, "channel_reset", &req, sizeof(req),
                   (struct rce_reply_key){ .header_id = g_vi_channel_id },
                   CAPTURE_CHANNEL_RESET_RESP, resp_buf, RCE_CTRL_TIMEOUT_US);
    if (rc != 0) {
        return false;
    }
    struct camrtc_capture_channel_reset_resp resp;
    mem_copy(&resp, resp_buf + sizeof(struct capture_msg_header), sizeof(resp));
    INFO("channel_reset: RESP channel_id=%u result=0x%x",
         (unsigned)g_vi_channel_id, (unsigned)resp.result);
    return resp.result == 0u;
}

/* ---- Public API ---- */

void camrtc_capture_session_reset(void)
{
#if defined(ENABLE_BOOT_TESTS)
    __atomic_fetch_add(&camrtc_test_session_reset_calls, 1u, __ATOMIC_RELAXED);
#endif
    /* Safe with a reply still on its way: a control reply carries its own
     * transaction, a capture reply its VI channel and buffer index, and
     * ring_wait_reply drops what doesn't match. */
    ring_forget_owed(&g_ctrl);
    camrtc_forget_owed_reply();

    /* A capture is more than its reply: until RCE has reported it or halted
     * its channel, VI may write the frame buffer all captures share. The
     * descriptor's timeouts don't settle that, they start only when RCE
     * activates the capture. So an owed one is forgotten only here: */
    if (g_vi_channel_running && vi_channel_halt()) {
        g_vi_channel_running = false;
        ring_forget_owed(&g_cap);
    }
    /* A late reply to the CHANNEL_RESET itself can only be taken for that of
     * a repeated one for the same channel, and is as good. */
    ring_forget_owed(&g_ctrl);
    if (g_cap.reply_owed) {
        WARN("camrtc: VI channel %u not halted, captures stay refused",
             (unsigned)g_vi_channel_id);
    }
}

int camrtc_capture_init(void)
{
#if defined(ENABLE_BOOT_TESTS)
    __atomic_fetch_add(&camrtc_test_capture_init_calls, 1u, __ATOMIC_RELAXED);
#endif
    if (g_ctrl_ready) return 0;

    int rc = camrtc_init();
    if (rc != 0) {
        WARN("capture_init: camrtc_init failed rc=%d", rc);
        return rc;
    }

    rc = camrtc_ch_setup_capture_control();
    if (rc != 0) {
        WARN("capture_init: ch_setup failed rc=%d", rc);
        return rc;
    }

    uintptr_t region = camrtc_ch_setup_region_phys();
    uintptr_t ctrl_rx_iova = region + CAMRTC_IVC_CONFIG_SIZE;
    uintptr_t ctrl_tx_iova = ctrl_rx_iova + CAPTURE_CTRL_QUEUE_BYTES;
    uintptr_t cap_rx_iova  = camrtc_ch_setup_capture_rx_iova();
    uintptr_t cap_tx_iova  = camrtc_ch_setup_capture_tx_iova();

    rc = camrtc_ivc_init(&g_ctrl.chan,ctrl_rx_iova, ctrl_tx_iova,
                         CAMRTC_CTRL_NFRAMES,
                         CAMRTC_CTRL_FRAME_SIZE,
                         CAMRTC_CTRL_GROUP);
    if (rc != 0) {
        WARN("capture_init: ivc_init(capture-control) failed rc=%d",
             rc);
        return rc;
    }

    rc = camrtc_ivc_init(&g_cap.chan,cap_rx_iova, cap_tx_iova,
                         CAMRTC_CAP_NFRAMES,
                         CAMRTC_CAP_FRAME_SIZE,
                         CAMRTC_CAP_GROUP);
    if (rc != 0) {
        WARN("capture_init: ivc_init(capture) failed rc=%d", rc);
        return rc;
    }

    g_ctrl_ready = true;
    INFO("capture_init: ready — capture-control rx=0x%lx tx=0x%lx, "
         "capture rx=0x%lx tx=0x%lx",
         (unsigned long)ctrl_rx_iova, (unsigned long)ctrl_tx_iova,
         (unsigned long)cap_rx_iova,  (unsigned long)cap_tx_iova);
    return 0;
}

int camrtc_capture_phy_stream_open(uint32_t stream_id,
                                   uint32_t csi_port,
                                   uint32_t phy_type,
                                   uint32_t *out_result)
{
    if (!g_ctrl_ready) {
        WARN("phy_stream_open: capture_init not run");
        return -1;
    }

    /* Build the request frame: header + body, zero-padded by the
     * IVC send path to fill the 320-byte slot. */
    struct {
        struct capture_msg_header        hdr;
        struct capture_phy_stream_open_req body;
    } req;

    uint32_t tx = next_transaction();

    req.hdr.msg_id      = CAPTURE_PHY_STREAM_OPEN_REQ;
    req.hdr.transaction = tx;
    req.body.stream_id  = stream_id;
    req.body.csi_port   = csi_port;
    req.body.phy_type   = phy_type;
    req.body.pad32__    = 0u;

    INFO("phy_stream_open: send REQ tx=0x%x stream=%u port=%u phy=%u",
         (unsigned)tx, (unsigned)stream_id, (unsigned)csi_port,
         (unsigned)phy_type);

    uint8_t resp_buf[CAMRTC_CTRL_FRAME_SIZE];
    int rc = ring_call(&g_ctrl, "phy_stream_open", &req, sizeof(req),
                       (struct rce_reply_key){ .header_id = tx },
                       CAPTURE_PHY_STREAM_OPEN_RESP, resp_buf,
                       RCE_CTRL_TIMEOUT_US);
    if (rc != 0) {
        return rc;
    }

    struct capture_phy_stream_open_resp resp_body;
    mem_copy(&resp_body, resp_buf + sizeof(struct capture_msg_header),
             sizeof(resp_body));

    if (out_result != (uint32_t *)0) {
        *out_result = resp_body.result;
    }
    INFO("phy_stream_open: RESP tx=0x%x result=0x%x",
         (unsigned)tx, (unsigned)resp_body.result);
    return 0;
}

int camrtc_capture_csi_stream_set_config(uint32_t stream_id,
                                         uint32_t csi_port,
                                         uint8_t  num_lanes,
                                         uint32_t mipi_clock_rate,
                                         uint32_t *out_result)
{
    if (!g_ctrl_ready) {
        WARN("csi_stream_set_config: capture_init not run");
        return -1;
    }
    if (num_lanes == 0u || num_lanes > NVCSI_BRICK_NUM_LANES) {
        WARN("csi_stream_set_config: invalid num_lanes=%u",
             (unsigned)num_lanes);
        return -1;
    }

    /* Build the request frame: header + body. The body is 104 B
     * — see camrtc_capture.h for the layout. The IVC send path
     * zero-pads the rest of the 320-byte slot. */
    struct {
        struct capture_msg_header                   hdr;
        struct capture_csi_stream_set_config_req    body;
    } req;

    /* Zero everything first so any reserved/error-mask field we
     * don't explicitly set lands as 0 (= no error reporting,
     * SoC-default timing). */
    uint8_t *req_bytes = (uint8_t *)&req;
    for (uint32_t i = 0; i < sizeof(req); i++) req_bytes[i] = 0;

    uint32_t tx = next_transaction();

    req.hdr.msg_id      = CAPTURE_CSI_STREAM_SET_CONFIG_REQ;
    req.hdr.transaction = tx;
    req.body.stream_id  = stream_id;
    req.body.csi_port   = csi_port;
    /* config_flags=0, brick.phy_mode=0 (DPHY), lane_swizzle=0,
     * error_config zeroed — all correct from the bulk-zero above. */
    req.body.cil_config.num_lanes       = num_lanes;
    req.body.cil_config.mipi_clock_rate = mipi_clock_rate;
    /* lp_bypass_mode = 1 for D-PHY, per L4T csi5_stream_set_config
     * (`~/slmos-ref/tegra-l4t/l4t-csi5_fops.c:286`):
     *     cil_config.lp_bypass_mode = is_cphy ? 0 : 1;
     * Tells the CIL receiver to expect D-PHY's LP-11 → HS line-state
     * transitions. With 0 the receiver behaves as if C-PHY and never
     * locks on a D-PHY signal — the symptom is no SOF. Hardcoded
     * here because csidiag is D-PHY-only; productize as a parameter
     * if a C-PHY path ever lands. */
    req.body.cil_config.lp_bypass_mode  = 1u;
    /* Lane polarity per IMX219-A binning-mode DT
     * (`tegra234-p3767-camera-p3768-imx219-A.dtbo:mode3:lane_polarity = "6"`).
     * The DT value packs per-lane polarity bits LSB-first; L4T expands
     * `(lane_polarity >> i) & 1` into `brick_config.lane_polarity[i]`
     * (`~/slmos-ref/tegra-l4t/l4t-csi5_fops.c:279-281`).
     * 6 = 0b0110 → lane[0]=0, lane[1]=1, lane[2]=1, lane[3]=0.
     * Wrong polarity on a connected lane decodes the differential
     * signal inverted, no valid packets reach NVCSI. */
    req.body.brick_config.lane_polarity[0] = 0u;
    req.body.brick_config.lane_polarity[1] = 1u;
    req.body.brick_config.lane_polarity[2] = 1u;
    req.body.brick_config.lane_polarity[3] = 0u;
    /* t_hs_settle=0 / SoC default, t_clk_settle=0, cil_clock_rate=0
     * (deprecated upstream) — left at zero per bulk-zero above. The
     * L4T DT specifies cil_settletime=0 for ALL IMX219 modes
     * (`tegra234-p3767-camera-p3768-imx219-A.dtbo`), so the SoC
     * default is correct. */

    INFO("csi_stream_set_config: send REQ tx=0x%x stream=%u port=%u "
         "lanes=%u mipi_kHz=%u",
         (unsigned)tx, (unsigned)stream_id, (unsigned)csi_port,
         (unsigned)num_lanes, (unsigned)mipi_clock_rate);

    uint8_t resp_buf[CAMRTC_CTRL_FRAME_SIZE];
    int rc = ring_call(&g_ctrl, "csi_stream_set_config", &req, sizeof(req),
                       (struct rce_reply_key){ .header_id = tx },
                       CAPTURE_CSI_STREAM_SET_CONFIG_RESP, resp_buf,
                       RCE_CTRL_TIMEOUT_US);
    if (rc != 0) {
        return rc;
    }

    struct capture_csi_stream_set_config_resp resp_body;
    mem_copy(&resp_body, resp_buf + sizeof(struct capture_msg_header),
             sizeof(resp_body));

    if (out_result != (uint32_t *)0) *out_result = resp_body.result;
    INFO("csi_stream_set_config: RESP tx=0x%x result=0x%x",
         (unsigned)tx, (unsigned)resp_body.result);
    return 0;
}

int camrtc_capture_channel_setup(uint32_t stream_id,
                                 uint32_t csi_port,
                                 uint64_t requests_iova,
                                 uint64_t requests_memoryinfo_iova,
                                 uint32_t queue_depth,
                                 uint32_t request_size,
                                 uint32_t memoryinfo_size,
                                 uint32_t *out_result,
                                 uint32_t *out_channel_id,
                                 uint64_t *out_vi_channel_mask)
{
    if (!g_ctrl_ready) {
        WARN("channel_setup: capture_init not run");
        return -1;
    }
    /* The old channel must stay the one that a session reset halts for as
     * long as a capture on it may be running. */
    uint8_t cap_frame[CAMRTC_CAP_FRAME_SIZE];
    if (!ring_take_owed(&g_cap, cap_frame, 0u)) {
        WARN("channel_setup: RCE still owes the reply to an earlier capture");
        return -6;
    }

    /* Build the request frame: 8-byte header + 272-byte body =
     * 280 B, fits in the 320 B capture-control frame slot. */
    struct {
        struct capture_msg_header                  hdr;
        struct camrtc_capture_channel_setup_req    body;
    } req;

    /* Bulk-zero so all unused fields (vi2_channel_mask, GOS table
     * entries, syncpoint_info structs, error masks) land at zero
     * — RCE treats those as "unused / default policy". */
    uint8_t *req_bytes = (uint8_t *)&req;
    for (uint32_t i = 0; i < sizeof(req); i++) req_bytes[i] = 0;

    uint32_t tx = next_transaction();

    req.hdr.msg_id      = CAPTURE_CHANNEL_SETUP_REQ;
    req.hdr.transaction = tx;

    struct camrtc_capture_channel_config *cfg = &req.body.channel_config;
    /* EMBDATA matches L4T's vi5 default_setup
     * (`~/slmos-ref/tegra-l4t/l4t-vi5_fops.c:46-52`); without it, RCE
     * configures the VI channel to reject embedded-data lines and
     * raises CHANSEL_EMBED_INFRINGE on every frame for sensors (like
     * IMX219) that emit metadata lines by default. */
    cfg->channel_flags  = CAPTURE_CHANNEL_FLAG_VIDEO
                        | CAPTURE_CHANNEL_FLAG_RAW
                        | CAPTURE_CHANNEL_FLAG_EMBDATA
                        | CAPTURE_CHANNEL_FLAG_CSI;
    /* channel_id stays 0 — RCE assigns it in the response. */
    cfg->vi_unit_id     = VI_UNIT_VI;
    cfg->vi_channel_mask  = ~(uint64_t)0;   /* let RCE pick any */
    /* vi2_channel_mask = 0 from bulk-zero (T234 has no VI2). */
    cfg->csi_stream.stream_id       = stream_id;
    cfg->csi_stream.csi_port        = csi_port;
    /* csi_stream.virtual_channel = 0 from bulk-zero. */
    cfg->requests              = requests_iova;
    cfg->requests_memoryinfo   = requests_memoryinfo_iova;
    cfg->queue_depth           = queue_depth;
    cfg->request_size          = request_size;
    cfg->request_memoryinfo_size = memoryinfo_size;
    cfg->slvsec_stream_main = SLVSEC_STREAM_DISABLED;
    cfg->slvsec_stream_sub  = SLVSEC_STREAM_DISABLED;
    /* num_vi_gos_tables = 0, vi_gos_tables[] = 0,
     * progress_sp / embdata_sp / linetimer_sp = 0,
     * error_mask_* = 0, stop_on_error_notify_bits = 0
     * — all from bulk-zero. */

    INFO("channel_setup: send REQ tx=0x%x stream=%u port=%u "
         "queue=%u req_size=%u meminfo_size=%u "
         "requests_iova=0x%lx meminfo_iova=0x%lx",
         (unsigned)tx, (unsigned)stream_id, (unsigned)csi_port,
         (unsigned)queue_depth, (unsigned)request_size,
         (unsigned)memoryinfo_size,
         (unsigned long)requests_iova,
         (unsigned long)requests_memoryinfo_iova);

    uint8_t resp_buf[CAMRTC_CTRL_FRAME_SIZE];
    int rc = ring_call(&g_ctrl, "channel_setup", &req, sizeof(req),
                       (struct rce_reply_key){ .header_id = tx },
                       CAPTURE_CHANNEL_SETUP_RESP, resp_buf,
                       RCE_CTRL_TIMEOUT_US);
    if (rc != 0) {
        return rc;
    }

    struct camrtc_capture_channel_setup_resp   resp_body;
    mem_copy(&resp_body, resp_buf + sizeof(struct capture_msg_header),
             sizeof(resp_body));

    if (resp_body.result == 0u) {
        g_vi_channel_id = resp_body.channel_id;
        g_vi_channel_running = true;
    }

    if (out_result          != (uint32_t *)0) *out_result          = resp_body.result;
    if (out_channel_id      != (uint32_t *)0) *out_channel_id      = resp_body.channel_id;
    if (out_vi_channel_mask != (uint64_t *)0) *out_vi_channel_mask = resp_body.vi_channel_mask;
    INFO("channel_setup: RESP tx=0x%x result=0x%x channel_id=%u "
         "vi_channel_mask=0x%lx",
         (unsigned)tx, (unsigned)resp_body.result,
         (unsigned)resp_body.channel_id,
         (unsigned long)resp_body.vi_channel_mask);
    return 0;
}

int camrtc_capture_next_slot(struct camrtc_capture_slot *out,
                             uint32_t timeout_us)
{
    if (!g_ctrl_ready || out == (struct camrtc_capture_slot *)0) {
        WARN("capture_next_slot: capture_init not run, or no slot given");
        return -1;
    }
    uint8_t frame[CAMRTC_CAP_FRAME_SIZE];
    if (!ring_take_owed(&g_cap, frame, timeout_us)) {
        WARN("capture_next_slot: RCE still owes the reply to an earlier "
             "capture");
        return -6;
    }
    uint32_t index = g_next_buffer_index;
    g_next_buffer_index = (index + 1u) % camrtc_vi_req_queue_depth();
    out->buffer_index = index;
    out->desc = camrtc_vi_req_ring_iova()
              + index * camrtc_vi_req_request_size();
    out->meminfo = camrtc_vi_req_meminfo_iova()
                 + index * camrtc_vi_req_meminfo_size();
    return 0;
}

int camrtc_capture_request(uint32_t buffer_index,
                           uint32_t *out_status_index,
                           uint32_t timeout_us)
{
    if (!g_ctrl_ready) {
        WARN("capture_request: capture_init not run");
        return -1;
    }

    /* CAPTURE_REQUEST_REQ uses the *capture* IVC channel (g_cap),
     * not the *capture-control* channel that PHY_STREAM_OPEN /
     * CSI_SET_CONFIG / CHANNEL_SETUP ride on. The request frame is
     * just an 8-byte header + 8-byte body — well within the capture
     * channel's 64-byte slot. */
    struct {
        struct capture_msg_header        hdr;
        struct camrtc_capture_request_req body;
    } req;

    req.hdr.msg_id      = CAPTURE_REQUEST_REQ;
    req.hdr.transaction = g_vi_channel_id;  /* the header's channel_id */
    req.body.buffer_index = buffer_index;
    req.body.pad32__      = 0u;

    INFO("capture_request: send REQ channel=%u buffer_index=%u",
         (unsigned)g_vi_channel_id, (unsigned)buffer_index);

    /* The capture channel's frames are 64 B vs the 320 B on
     * capture-control, so the stack buffer is much smaller. */
    uint8_t resp_buf[CAMRTC_CAP_FRAME_SIZE];
    int rc = ring_call(&g_cap, "capture_request", &req, sizeof(req),
                       (struct rce_reply_key){ .header_id = g_vi_channel_id,
                                               .capture = true,
                                               .buffer_index = buffer_index },
                       CAPTURE_STATUS_IND, resp_buf, timeout_us);
    if (rc != 0) {
        return rc;
    }

    if (out_status_index != (uint32_t *)0) {
        *out_status_index = buffer_index;   /* checked by reply_matches */
    }
    INFO("capture_request: STATUS_IND buffer_index=%u "
         "(inspect descriptor.capture_status for the per-frame result)",
         (unsigned)buffer_index);
    return 0;
}

#else /* !PLATFORM_JETSON_ORIN_NANO — stubs for cross-platform builds */

int camrtc_capture_init(void)
{
#if defined(ENABLE_BOOT_TESTS)
    __atomic_fetch_add(&camrtc_test_capture_init_calls, 1u, __ATOMIC_RELAXED);
#endif
    return -1;
}
void camrtc_capture_session_reset(void)
{
#if defined(ENABLE_BOOT_TESTS)
    __atomic_fetch_add(&camrtc_test_session_reset_calls, 1u, __ATOMIC_RELAXED);
#endif
}
int camrtc_capture_next_slot(struct camrtc_capture_slot *out,
                             uint32_t timeout_us)
{
    (void)out; (void)timeout_us;
    return -1;
}
int camrtc_capture_phy_stream_open(uint32_t stream_id,
                                   uint32_t csi_port,
                                   uint32_t phy_type,
                                   uint32_t *out_result)
{
    (void)stream_id; (void)csi_port; (void)phy_type;
    if (out_result) *out_result = 0xFFFFFFFFu;
    return -1;
}
int camrtc_capture_csi_stream_set_config(uint32_t stream_id,
                                         uint32_t csi_port,
                                         uint8_t  num_lanes,
                                         uint32_t mipi_clock_rate,
                                         uint32_t *out_result)
{
    (void)stream_id; (void)csi_port; (void)num_lanes; (void)mipi_clock_rate;
    if (out_result) *out_result = 0xFFFFFFFFu;
    return -1;
}
int camrtc_capture_channel_setup(uint32_t stream_id,
                                 uint32_t csi_port,
                                 uint64_t requests_iova,
                                 uint64_t requests_memoryinfo_iova,
                                 uint32_t queue_depth,
                                 uint32_t request_size,
                                 uint32_t memoryinfo_size,
                                 uint32_t *out_result,
                                 uint32_t *out_channel_id,
                                 uint64_t *out_vi_channel_mask)
{
    (void)stream_id; (void)csi_port;
    (void)requests_iova; (void)requests_memoryinfo_iova;
    (void)queue_depth; (void)request_size; (void)memoryinfo_size;
    if (out_result)          *out_result          = 0xFFFFFFFFu;
    if (out_channel_id)      *out_channel_id      = 0xFFFFFFFFu;
    if (out_vi_channel_mask) *out_vi_channel_mask = 0u;
    return -1;
}
int camrtc_capture_request(uint32_t buffer_index,
                           uint32_t *out_status_index,
                           uint32_t timeout_us)
{
    (void)buffer_index; (void)timeout_us;
    if (out_status_index) *out_status_index = 0xFFFFFFFFu;
    return -1;
}

#endif /* PLATFORM_JETSON_ORIN_NANO */
