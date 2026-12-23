/*
 * Raw-TCP bulk transfer, DUT side (#25). See bulk_xfer.h.
 *
 * Threads:
 *   CPU 0, lwIP core lock held: the listener and connection callbacks
 *     (net_poll RX path), bulk_xfer_poll() (end of net_poll), and the
 *     shell entry points, which take the lock themselves.
 *   "bulk_sha" task, pinned to the last CPU: hashes stored bytes behind
 *     the receive cursor. It touches no lwIP state; it reads the store
 *     and the cursor and publishes the hashed count and the digest.
 *
 * Hand-off between them uses acquire/release atomics on rx_stored,
 * rx_eof, job_gen, hashed and done_gen (#1193: caches are coherent).
 * The hasher_busy / job_active pair is a Dekker handshake (each side
 * stores its flag, then loads the other's), so those four accesses are
 * __ATOMIC_SEQ_CST: release/acquire lets the load pass the store (RCpc
 * LDAPR after STLR on Cortex-A78AE; on x86 the later load completes
 * while the earlier store still sits in the store buffer).
 */

#include "bulk_xfer.h"
#include "net.h"
#include "pmm.h"
#include "sha256.h"
#include "task.h"
#include "sched.h"
#include "smp.h"
#include "timer.h"
#include "debug.h"
#include "arch/sys_arch.h"

#include "lwip/tcp.h"
#include "lwip/pbuf.h"

#include <string.h>

#define BULK_CHUNK_PAGES     (BULK_CHUNK_BYTES / 4096u)
/* Bytes hashed per step; between steps the task yields so it never
 * holds its CPU for long. */
#define BULK_HASH_STEP       (256u * 1024u)
/* Inline fallback (no helper task): bytes hashed per bulk_xfer_poll(). */
#define BULK_HASH_INLINE_BUDGET (512u * 1024u)

static uint8_t *chunks[BULK_MAX_CHUNKS];
static size_t   nchunks;

/* Shared with the hash task. */
static uint64_t rx_stored;          /* atomic: bytes stored this job */
static bool     rx_eof;             /* atomic: peer shut down its write side */
static uint32_t job_gen;            /* atomic: bumped for every new job */
static bool     job_active;         /* atomic */
static uint64_t hashed;             /* atomic, written by the hasher */
static uint32_t done_gen;           /* atomic: job_gen whose digest is ready */
static bool     hasher_busy;        /* atomic: inside sha256_update on the store */
static uint8_t  digest[SHA256_DIGEST_LEN];
static struct task *hasher_task;

/* Inline-hash fallback state (CPU 0, core lock). */
static struct sha256_ctx inline_ctx;
static uint32_t inline_gen;

static struct {
    bool     listening;
    uint16_t port;
    struct tcp_pcb *listen;
    struct tcp_pcb *rx_pcb;
    struct tcp_pcb *tx_pcb;
    enum bulk_state state;
    uint64_t rx_t0_us;
    uint64_t rx_us;
    uint64_t tx_t0_us;
    uint64_t tx_us;
    uint64_t tx_total;
    uint64_t tx_queued;
    uint64_t tx_acked;
    char     sha_hex[SHA256_HEX_LEN + 1];
    const char *error;
    /* #1346: the last to-DUT receive failed, so the store holds a
     * partial job and a send returns nothing. Kept apart from `state`,
     * which a failed *send* also sets to BULK_FAILED: deciding from
     * `state` made the send after a failed send transmit 0 bytes of a
     * complete store and report "sent". Set by rx_fail / rx_err_cb,
     * cleared by accept_cb (a new job) and bulk_free. */
    bool     rx_failed;
} b;

/* CPU use during the last to-DUT run (CONFIG_AI_SCHEDULER tick
 * accounting): CPU 0 (net_pump) and all CPUs, percent of one CPU x10. */
static uint64_t cpu_run0_a, cpu_runall_a, cpu_wall_a;
static uint32_t cpu0_permille, cpuall_permille;
static bool cpu_valid;   /* false until a run completes; always false
                          * without CONFIG_AI_SCHEDULER (no counters) */

static void cpu_sample(uint64_t *run0, uint64_t *runall, uint64_t *wall)
{
    *run0 = *runall = *wall = 0;
#ifdef CONFIG_AI_SCHEDULER
    for (uint32_t c = 0; c < cpu_count && c < MAX_CPUS; c++) {
        struct cpu_runqueue *rq = sched_cpu_rq(c);
        if (rq == NULL) {
            continue;
        }
        *runall += rq->running_ticks;
        if (c == 0) {
            *run0 = rq->running_ticks;
            *wall = rq->total_ticks;
        }
    }
#endif
}

static uint64_t now_us(void)
{
    uint64_t c = timer_get_count();
    uint64_t f = timer_get_frequency();
    return (c / f) * 1000000u + ((c % f) * 1000000u) / f;
}

/* -------------------------------------------------------------------------- */
/* Pure helpers                                                                */
/* -------------------------------------------------------------------------- */

size_t bulk_format_reply(const uint8_t dg[32], uint64_t count, char out[BULK_REPLY_MAX])
{
    char hex[SHA256_HEX_LEN + 1];
    sha256_bytes_to_hex(dg, hex);
    size_t n = 0;
    memcpy(out, hex, SHA256_HEX_LEN);
    n = SHA256_HEX_LEN;
    out[n++] = ' ';
    char tmp[24];
    int i = 0;
    do {
        tmp[i++] = (char)('0' + count % 10);
        count /= 10;
    } while (count != 0);
    while (i > 0) {
        out[n++] = tmp[--i];
    }
    out[n++] = '\n';
    out[n] = '\0';
    return n;
}

size_t bulk_store_write(uint8_t *const *ch, size_t nch, size_t chunk_bytes,
                        uint64_t offset, const uint8_t *src, size_t len)
{
    size_t done = 0;
    while (done < len) {
        uint64_t pos = offset + done;
        size_t ci = (size_t)(pos / chunk_bytes);
        if (ci >= nch || ch[ci] == NULL) {
            break;
        }
        size_t off = (size_t)(pos % chunk_bytes);
        size_t n = chunk_bytes - off;
        if (n > len - done) {
            n = len - done;
        }
        slm_memcpy(ch[ci] + off, src + done, n);   /* RAM to RAM, word copy */
        done += n;
    }
    return done;
}

const char *bulk_state_name(enum bulk_state s)
{
    switch (s) {
    case BULK_IDLE:      return "idle";
    case BULK_LISTENING: return "listening";
    case BULK_RECEIVING: return "receiving";
    case BULK_HASHING:   return "hashing";
    case BULK_REPLIED:   return "replied";
    case BULK_SENDING:   return "sending";
    case BULK_SENT:      return "sent";
    case BULK_FAILED:    return "failed";
    default:             return "?";
    }
}

/* -------------------------------------------------------------------------- */
/* Hash task                                                                   */
/* -------------------------------------------------------------------------- */

/* Hash store bytes [from, from + n) that lie inside one chunk. */
static void hash_span(struct sha256_ctx *ctx, uint64_t from, uint64_t n)
{
    size_t ci = (size_t)(from / BULK_CHUNK_BYTES);
    size_t off = (size_t)(from % BULK_CHUNK_BYTES);
    sha256_update(ctx, chunks[ci] + off, (size_t)n);
}

/* Next span to hash: up to `step` bytes, never across a chunk. */
static uint64_t next_span(uint64_t h, uint64_t stored, uint64_t step)
{
    uint64_t n = stored - h;
    if (n > step) {
        n = step;
    }
    uint64_t to_boundary = BULK_CHUNK_BYTES - (h % BULK_CHUNK_BYTES);
    return n < to_boundary ? n : to_boundary;
}

static void hasher_entry(void *arg)
{
    (void)arg;
    struct sha256_ctx ctx;
    uint32_t my_gen = 0;
    uint64_t h = 0;
    unsigned steps = 0;
    sha256_init(&ctx);
    for (;;) {
        uint32_t gen = __atomic_load_n(&job_gen, __ATOMIC_ACQUIRE);
        if (gen != my_gen) {
            my_gen = gen;
            sha256_init(&ctx);
            h = 0;
            __atomic_store_n(&hashed, 0, __ATOMIC_RELEASE);
        }
        if (!__atomic_load_n(&job_active, __ATOMIC_ACQUIRE) ||
            __atomic_load_n(&done_gen, __ATOMIC_ACQUIRE) == my_gen) {
            sleep_ms(5);
            continue;
        }
        __atomic_store_n(&hasher_busy, true, __ATOMIC_SEQ_CST);
        /* Re-check the job after announcing busy: hasher_quiesce waits for
         * !hasher_busy after clearing job_active (SEQ_CST on both sides). */
        if (!__atomic_load_n(&job_active, __ATOMIC_SEQ_CST) ||
            __atomic_load_n(&job_gen, __ATOMIC_SEQ_CST) != my_gen) {
            __atomic_store_n(&hasher_busy, false, __ATOMIC_RELEASE);
            continue;
        }
        uint64_t stored = __atomic_load_n(&rx_stored, __ATOMIC_ACQUIRE);
        if (h < stored) {
            uint64_t n = next_span(h, stored, BULK_HASH_STEP);
            hash_span(&ctx, h, n);
            h += n;
            __atomic_store_n(&hashed, h, __ATOMIC_RELEASE);
            __atomic_store_n(&hasher_busy, false, __ATOMIC_RELEASE);
            if ((++steps & 3u) == 0) {
                yield();
            }
            continue;
        }
        bool eof = __atomic_load_n(&rx_eof, __ATOMIC_ACQUIRE);
        stored = __atomic_load_n(&rx_stored, __ATOMIC_ACQUIRE);
        if (eof && h == stored) {
            sha256_final(&ctx, digest);
            __atomic_store_n(&done_gen, my_gen, __ATOMIC_RELEASE);
            __atomic_store_n(&hasher_busy, false, __ATOMIC_RELEASE);
            continue;
        }
        __atomic_store_n(&hasher_busy, false, __ATOMIC_RELEASE);
        sleep_ms(1);
    }
}

/* Test kernels must not add tasks (scheduler suites count them). */
static bool hash_task_disabled;

void bulk_test_disable_hash_task(void)
{
    hash_task_disabled = true;
}

static void hasher_ensure(void)
{
    if (hasher_task != NULL || hash_task_disabled) {
        return;
    }
    struct task *t = task_create_with_priority("bulk_sha", hasher_entry, NULL,
                                               TASK_PRIORITY_NORMAL);
    if (t == NULL) {
        WARN("bulk: hash task not created; hashing inline on CPU 0");
        return;
    }
    t->cpu_affinity = cpu_last_online();
    if (scheduler_add_task(t) != 0) {       /* that CPU stopped just now */
        scheduler_terminate_task(t);
        task_destroy(t);
        return;                             /* hash inline, as above */
    }
    hasher_task = t;
}

/* Polls of hasher_quiesce(), one sleep_ms(1) each. A sleep lasts up to a
 * 10 ms tick: waiting them all out took 6.5 s in QEMU, so the test of the
 * refusal lowers the count. */
#define HASHER_QUIESCE_POLLS  1000
static int hasher_quiesce_polls = HASHER_QUIESCE_POLLS;

/* Wait (shell context, no locks) until the hasher is off the store.
 * False if it is still inside the store after the bound: the caller
 * must then not free or replace any chunk. */
static bool hasher_quiesce(void)
{
    __atomic_store_n(&job_active, false, __ATOMIC_SEQ_CST);
    for (int i = 0; i < hasher_quiesce_polls; i++) {
        if (!__atomic_load_n(&hasher_busy, __ATOMIC_SEQ_CST)) {
            return true;
        }
        sleep_ms(1);
    }
    return !__atomic_load_n(&hasher_busy, __ATOMIC_SEQ_CST);
}

/* -------------------------------------------------------------------------- */
/* to-DUT: receive, store, hash, reply                                         */
/* -------------------------------------------------------------------------- */

static struct tcp_pcb *cb_pcb;
static bool cb_aborted;

static void pcb_abort(struct tcp_pcb *pcb)
{
    tcp_abort(pcb);
    if (pcb == cb_pcb) {
        cb_aborted = true;
    }
}

static void pcb_detach(struct tcp_pcb *pcb)
{
    tcp_arg(pcb, NULL);
    tcp_recv(pcb, NULL);
    tcp_sent(pcb, NULL);
    tcp_err(pcb, NULL);
}

static void rx_fail(const char *why)
{
    if (b.rx_pcb != NULL) {
        struct tcp_pcb *pcb = b.rx_pcb;
        b.rx_pcb = NULL;
        pcb_detach(pcb);
        pcb_abort(pcb);
    }
    __atomic_store_n(&job_active, false, __ATOMIC_RELEASE);
    b.state = BULK_FAILED;
    b.rx_failed = true;
    b.error = why;
}

static err_t rx_recv_cb(void *arg, struct tcp_pcb *pcb, struct pbuf *p, err_t err)
{
    (void)arg;
    (void)err;
    cb_pcb = pcb;
    cb_aborted = false;
    if (pcb != b.rx_pcb) {
        if (p != NULL) {
            tcp_recved(pcb, p->tot_len);
            pbuf_free(p);
        }
        cb_pcb = NULL;
        return ERR_OK;
    }
    if (p == NULL) {
        /* Peer shut down its write side: all bytes are in. The reply
         * goes out from bulk_xfer_poll() once the hash catches up. */
        __atomic_store_n(&rx_eof, true, __ATOMIC_RELEASE);
        b.state = BULK_HASHING;
        cb_pcb = NULL;
        return ERR_OK;
    }
    uint64_t stored = __atomic_load_n(&rx_stored, __ATOMIC_RELAXED);
    u16_t total = p->tot_len;
    uint64_t cap = (uint64_t)nchunks * BULK_CHUNK_BYTES;
    if (stored + total > cap) {
        pbuf_free(p);
        rx_fail("store full (raise `bulk listen <MiB>`)");
        cb_pcb = NULL;
        return cb_aborted ? ERR_ABRT : ERR_OK;
    }
    for (struct pbuf *q = p; q != NULL; q = q->next) {
        stored += bulk_store_write(chunks, nchunks, BULK_CHUNK_BYTES, stored,
                                   q->payload, q->len);
    }
    __atomic_store_n(&rx_stored, stored, __ATOMIC_RELEASE);
    tcp_recved(pcb, total);
    pbuf_free(p);
    cb_pcb = NULL;
    return ERR_OK;
}

static void rx_err_cb(void *arg, err_t err)
{
    (void)arg;
    (void)err;
    b.rx_pcb = NULL;   /* freed by lwIP */
    __atomic_store_n(&job_active, false, __ATOMIC_RELEASE);
    b.state = BULK_FAILED;
    b.rx_failed = true;
    b.error = "connection reset during receive";
}

/*
 * Set (core lock) while bulk_listen or bulk_free grows or frees chunks[]
 * outside the core lock; whoever sets it owns chunks[] and nchunks until
 * it clears it. During that window accept_cb refuses connections (a
 * listener from an earlier `bulk listen` stays open, and rx_recv_cb
 * would write into chunks the resize may free), bulk_send_start refuses
 * (tx_fill hands chunks[] to tcp_write without copying), and a second
 * bulk_listen or bulk_free returns busy (slmos-review W2, #25).
 */
static bool store_resizing;

static err_t accept_cb(void *arg, struct tcp_pcb *newpcb, err_t err)
{
    (void)arg;
    if (err != ERR_OK || newpcb == NULL) {
        return ERR_VAL;
    }
    if (b.rx_pcb != NULL || b.tx_pcb != NULL || nchunks == 0 || store_resizing) {
        /* One transfer at a time, and none while the store is resized. */
        tcp_abort(newpcb);
        return ERR_ABRT;
    }
    b.rx_pcb = newpcb;
    tcp_arg(newpcb, NULL);
    tcp_recv(newpcb, rx_recv_cb);
    tcp_err(newpcb, rx_err_cb);
    b.state = BULK_RECEIVING;
    b.rx_failed = false;
    b.error = NULL;
    b.sha_hex[0] = '\0';
    b.rx_t0_us = now_us();
    b.rx_us = 0;
    cpu_sample(&cpu_run0_a, &cpu_runall_a, &cpu_wall_a);
    cpu0_permille = 0;
    cpuall_permille = 0;
    cpu_valid = false;
    /* New job: reset the cursor before publishing the generation. */
    __atomic_store_n(&rx_stored, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&rx_eof, false, __ATOMIC_RELEASE);
    uint32_t gen = __atomic_add_fetch(&job_gen, 1u, __ATOMIC_ACQ_REL);
    if (hasher_task == NULL) {
        sha256_init(&inline_ctx);
        inline_gen = gen;
        __atomic_store_n(&hashed, 0, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&job_active, true, __ATOMIC_RELEASE);
    return ERR_OK;
}

/* Inline hashing when there is no helper task. */
static void hash_inline_step(void)
{
    uint32_t gen = __atomic_load_n(&job_gen, __ATOMIC_ACQUIRE);
    if (gen != inline_gen || __atomic_load_n(&done_gen, __ATOMIC_ACQUIRE) == gen) {
        return;
    }
    uint64_t h = __atomic_load_n(&hashed, __ATOMIC_RELAXED);
    uint64_t stored = __atomic_load_n(&rx_stored, __ATOMIC_ACQUIRE);
    uint64_t budget = BULK_HASH_INLINE_BUDGET;
    while (h < stored && budget > 0) {
        uint64_t n = next_span(h, stored, budget);
        hash_span(&inline_ctx, h, n);
        h += n;
        budget -= n;
    }
    __atomic_store_n(&hashed, h, __ATOMIC_RELEASE);
    if (__atomic_load_n(&rx_eof, __ATOMIC_ACQUIRE) && h == stored) {
        sha256_final(&inline_ctx, digest);
        __atomic_store_n(&done_gen, gen, __ATOMIC_RELEASE);
    }
}

static void rx_try_reply(void)
{
    uint32_t gen = __atomic_load_n(&job_gen, __ATOMIC_ACQUIRE);
    if (__atomic_load_n(&done_gen, __ATOMIC_ACQUIRE) != gen || b.rx_pcb == NULL) {
        return;
    }
    uint64_t stored = __atomic_load_n(&rx_stored, __ATOMIC_ACQUIRE);
    char line[BULK_REPLY_MAX];
    size_t n = bulk_format_reply(digest, stored, line);
    struct tcp_pcb *pcb = b.rx_pcb;
    if (tcp_write(pcb, line, (u16_t)n, TCP_WRITE_FLAG_COPY) != ERR_OK) {
        return;   /* send buffer full; retried next poll */
    }
    tcp_output(pcb);
    b.rx_pcb = NULL;
    pcb_detach(pcb);
    if (tcp_close(pcb) != ERR_OK) {
        tcp_abort(pcb);
    }
    memcpy(b.sha_hex, line, SHA256_HEX_LEN);
    b.sha_hex[SHA256_HEX_LEN] = '\0';
    b.rx_us = now_us() - b.rx_t0_us;
    {
        uint64_t r0, ra, w;
        cpu_sample(&r0, &ra, &w);
        uint64_t dw = w - cpu_wall_a;
        cpu0_permille = dw ? (uint32_t)((r0 - cpu_run0_a) * 1000u / dw) : 0;
        cpuall_permille = dw ? (uint32_t)((ra - cpu_runall_a) * 1000u / dw) : 0;
#ifdef CONFIG_AI_SCHEDULER
        cpu_valid = dw != 0;
#endif
    }
    b.state = BULK_REPLIED;
    __atomic_store_n(&job_active, false, __ATOMIC_RELEASE);
}

/* -------------------------------------------------------------------------- */
/* from-DUT: send the stored bytes                                             */
/* -------------------------------------------------------------------------- */

static void tx_finish(const char *error)
{
    if (b.tx_pcb != NULL) {
        struct tcp_pcb *pcb = b.tx_pcb;
        b.tx_pcb = NULL;
        pcb_detach(pcb);
        if (error != NULL || tcp_close(pcb) != ERR_OK) {
            pcb_abort(pcb);
        }
    }
    b.tx_us = now_us() - b.tx_t0_us;
    b.state = error ? BULK_FAILED : BULK_SENT;
    b.error = error;
}

static void tx_fill(void)
{
    struct tcp_pcb *pcb = b.tx_pcb;
    if (pcb == NULL) {
        return;
    }
    bool queued = false;
    while (b.tx_queued < b.tx_total) {
        uint32_t room = tcp_sndbuf(pcb);
        if (room < TCP_MSS && room < b.tx_total - b.tx_queued) {
            break;
        }
        if (tcp_sndqueuelen(pcb) + 4 >= TCP_SND_QUEUELEN) {
            break;
        }
        uint64_t n = next_span(b.tx_queued, b.tx_total, room);
        if (n > 0xFFFFu) {
            n = 0xFFFFu;
        }
        size_t ci = (size_t)(b.tx_queued / BULK_CHUNK_BYTES);
        size_t off = (size_t)(b.tx_queued % BULK_CHUNK_BYTES);
        /* Zero copy: the store is not touched while a send is active.
         * Safe only because the RTL8168 copies each frame into its own
         * TX buffer (RTL_TX_SG 0, eth_rtl8169.c): with scatter-gather on
         * (#1302) the NIC would DMA from these pages after tx_finish,
         * and a `bulk free` then could free them under the DMA. */
        if (tcp_write(pcb, chunks[ci] + off, (u16_t)n, TCP_WRITE_FLAG_MORE) != ERR_OK) {
            break;
        }
        b.tx_queued += n;
        queued = true;
    }
    if (queued || pcb->unsent != NULL) {
        /* Also retry segments a full driver TX ring refused (ERR_MEM
         * from the netif): lwIP would otherwise wait for the next ACK or
         * its 250 ms fast timer. */
        tcp_output(pcb);
    }
}

static err_t tx_sent_cb(void *arg, struct tcp_pcb *pcb, u16_t len)
{
    (void)arg;
    cb_pcb = pcb;
    cb_aborted = false;
    b.tx_acked += len;
    if (b.tx_acked >= b.tx_total) {
        tx_finish(NULL);
    } else {
        tx_fill();
    }
    err_t rc = cb_aborted ? ERR_ABRT : ERR_OK;
    cb_pcb = NULL;
    return rc;
}

static err_t tx_recv_cb(void *arg, struct tcp_pcb *pcb, struct pbuf *p, err_t err)
{
    (void)arg;
    (void)err;
    if (p != NULL) {
        tcp_recved(pcb, p->tot_len);
        pbuf_free(p);
    }
    return ERR_OK;
}

static void tx_err_cb(void *arg, err_t err)
{
    (void)arg;
    (void)err;
    b.tx_pcb = NULL;   /* freed by lwIP */
    b.tx_us = now_us() - b.tx_t0_us;
    b.state = BULK_FAILED;
    b.error = "connection failed or reset during send";
}

static err_t tx_connected_cb(void *arg, struct tcp_pcb *pcb, err_t err)
{
    (void)arg;
    (void)pcb;
    if (err != ERR_OK) {
        return err;
    }
    b.tx_t0_us = now_us();
    if (b.tx_total == 0) {
        cb_pcb = pcb;
        cb_aborted = false;
        tx_finish(NULL);
        err_t rc = cb_aborted ? ERR_ABRT : ERR_OK;
        cb_pcb = NULL;
        return rc;
    }
    tx_fill();
    return ERR_OK;
}

/* -------------------------------------------------------------------------- */
/* net_poll hook                                                               */
/* -------------------------------------------------------------------------- */

void bulk_xfer_poll(void)
{
    if (b.rx_pcb != NULL && __atomic_load_n(&job_active, __ATOMIC_RELAXED)) {
        if (hasher_task == NULL) {
            hash_inline_step();
        }
        if (__atomic_load_n(&rx_eof, __ATOMIC_ACQUIRE)) {
            rx_try_reply();
        }
    }
    if (b.tx_pcb != NULL) {
        tx_fill();
    }
}

/* Test hooks for the resize window (test_bulk_xfer.c). */
void bulk_test_set_hasher_busy(bool on)
{
    __atomic_store_n(&hasher_busy, on, __ATOMIC_SEQ_CST);
}

/* Polls before a busy hasher refuses the caller (0: the normal bound). */
void bulk_test_set_quiesce_polls(int polls)
{
    hasher_quiesce_polls = polls > 0 ? polls : HASHER_QUIESCE_POLLS;
}

/* Fail the next allocation after `n` more succeed (-1: never). */
static int alloc_fail_after = -1;

void bulk_test_fail_alloc_after(int n)
{
    alloc_fail_after = n;
}

static void *store_alloc_chunk(void)
{
    if (alloc_fail_after == 0) {
        alloc_fail_after = -1;
        return NULL;
    }
    if (alloc_fail_after > 0) {
        alloc_fail_after--;
    }
    return pmm_alloc_pages(BULK_CHUNK_PAGES);
}

void bulk_test_set_resizing(bool on)
{
    sys_prot_t lev = lwip_core_lock();
    store_resizing = on;
    lwip_core_unlock(lev);
}

int bulk_test_accept(struct tcp_pcb *pcb)
{
    sys_prot_t lev = lwip_core_lock();
    err_t e = accept_cb(NULL, pcb, ERR_OK);
    lwip_core_unlock(lev);
    return (int)e;
}

/* -------------------------------------------------------------------------- */
/* Public API                                                                  */
/* -------------------------------------------------------------------------- */

/* Free chunks[from..nchunks) and shrink the store to `from` chunks. */
static void store_release_from(size_t from)
{
    for (size_t i = from; i < nchunks; i++) {
        if (chunks[i] != NULL) {
            pmm_free_pages(chunks[i], BULK_CHUNK_PAGES);
            chunks[i] = NULL;
        }
    }
    nchunks = from;
}

static void store_release(void)
{
    store_release_from(0);
}

int bulk_listen(uint64_t capacity, uint16_t port)
{
    if (port == 0) {
        port = BULK_RX_PORT;
    }
    if (capacity == 0) {
        capacity = BULK_CHUNK_BYTES;
    }
    uint64_t want = (capacity + BULK_CHUNK_BYTES - 1) / BULK_CHUNK_BYTES;
    if (want > BULK_MAX_CHUNKS) {
        return NET_E_TOO_LARGE;
    }

    /* Busy transfers keep their store; a concurrent resize is busy too. */
    sys_prot_t lev = lwip_core_lock();
    bool busy = b.rx_pcb != NULL || b.tx_pcb != NULL || store_resizing;
    if (!busy) {
        store_resizing = true;   /* accept_cb refuses until cleared */
    }
    lwip_core_unlock(lev);
    if (busy) {
        return NET_E_BUSY;
    }

    /* Allocate outside any lock: the PMM may take a while for 1 GiB. */
    if (nchunks < want) {
        if (!hasher_quiesce()) {
            lev = lwip_core_lock();
            store_resizing = false;
            lwip_core_unlock(lev);
            return NET_E_BUSY;
        }
        size_t had = nchunks;
        while (nchunks < want) {
            void *c = store_alloc_chunk();
            if (c == NULL) {
                /* Keep the earlier store (it may hold a completed
                 * receive that `bulk send` will read): free only what
                 * this call added. */
                store_release_from(had);
                lev = lwip_core_lock();
                store_resizing = false;
                lwip_core_unlock(lev);
                return NET_E_NO_MEM;
            }
            chunks[nchunks++] = c;
        }
    }
    hasher_ensure();

    lev = lwip_core_lock();
    store_resizing = false;
    if (b.listening && b.port != port) {
        tcp_accept(b.listen, NULL);
        tcp_close(b.listen);
        b.listen = NULL;
        b.listening = false;
    }
    if (!b.listening) {
        struct tcp_pcb *pcb = tcp_new_ip_type(IPADDR_TYPE_V4);
        if (pcb == NULL) {
            lwip_core_unlock(lev);
            return NET_E_NO_MEM;
        }
        ip_addr_t any = IPADDR4_INIT(IPADDR_ANY);
        if (tcp_bind(pcb, &any, port) != ERR_OK) {
            tcp_close(pcb);
            lwip_core_unlock(lev);
            return NET_E_BUSY;
        }
        struct tcp_pcb *l = tcp_listen_with_backlog(pcb, 2);
        if (l == NULL) {
            tcp_close(pcb);
            lwip_core_unlock(lev);
            return NET_E_NO_MEM;
        }
        tcp_accept(l, accept_cb);
        b.listen = l;
        b.port = port;
        b.listening = true;
    }
    if (b.state != BULK_REPLIED && b.state != BULK_SENT) {
        b.state = BULK_LISTENING;
    }
    lwip_core_unlock(lev);
    return NET_OK;
}

int bulk_send_start(uint32_t ip, uint16_t port)
{
    if (port == 0) {
        port = BULK_TX_PORT;
    }
    sys_prot_t lev = lwip_core_lock();
    if (b.rx_pcb != NULL || b.tx_pcb != NULL || store_resizing) {
        /* No send while chunks[] may be freed under tx_fill. */
        lwip_core_unlock(lev);
        return NET_E_BUSY;
    }
    struct tcp_pcb *pcb = tcp_new_ip_type(IPADDR_TYPE_V4);
    if (pcb == NULL) {
        lwip_core_unlock(lev);
        return NET_E_NO_MEM;
    }
    /* What the store holds, unless the last receive failed (#1346:
     * judged from rx_failed, not from `state`, which a failed send also
     * sets to BULK_FAILED). */
    b.tx_total = b.rx_failed ? 0 : __atomic_load_n(&rx_stored, __ATOMIC_ACQUIRE);
    b.tx_queued = 0;
    b.tx_acked = 0;
    b.tx_us = 0;
    b.error = NULL;
    b.tx_pcb = pcb;
    b.tx_t0_us = now_us();
    b.state = BULK_SENDING;
    tcp_arg(pcb, NULL);
    tcp_sent(pcb, tx_sent_cb);
    tcp_recv(pcb, tx_recv_cb);
    tcp_err(pcb, tx_err_cb);
    ip_addr_t dst;
    ip_addr_set_ip4_u32(&dst, ip);
    err_t err = tcp_connect(pcb, &dst, port, tx_connected_cb);
    if (err != ERR_OK) {
        b.tx_pcb = NULL;
        pcb_detach(pcb);
        tcp_abort(pcb);
        b.state = BULK_FAILED;
        b.error = "connect failed";
        lwip_core_unlock(lev);
        return NET_E_GENERIC;
    }
    lwip_core_unlock(lev);
    return NET_OK;
}

void bulk_xfer_stop(void)
{
    sys_prot_t lev = lwip_core_lock();
    if (b.rx_pcb != NULL) {
        rx_fail("stopped");
    }
    if (b.tx_pcb != NULL) {
        tx_finish("stopped");
    }
    if (b.listen != NULL) {
        tcp_accept(b.listen, NULL);
        tcp_close(b.listen);
        b.listen = NULL;
    }
    b.listening = false;
    if (b.state == BULK_LISTENING) {
        b.state = BULK_IDLE;
    }
    lwip_core_unlock(lev);
}

int bulk_free(void)
{
    bulk_xfer_stop();
    /* A transfer started after the stop, or a resize in progress, keeps
     * the store; otherwise own chunks[] until the release is done. */
    sys_prot_t lev = lwip_core_lock();
    bool busy = b.rx_pcb != NULL || b.tx_pcb != NULL || store_resizing;
    if (!busy) {
        store_resizing = true;
    }
    lwip_core_unlock(lev);
    if (busy) {
        return NET_E_BUSY;
    }
    if (!hasher_quiesce()) {
        /* The hasher is still reading the store: keep it. */
        lev = lwip_core_lock();
        store_resizing = false;
        lwip_core_unlock(lev);
        return NET_E_BUSY;
    }
    store_release();
    lev = lwip_core_lock();
    __atomic_store_n(&rx_stored, 0, __ATOMIC_RELEASE);
    b.state = BULK_IDLE;
    b.rx_failed = false;
    b.sha_hex[0] = '\0';
    store_resizing = false;
    lwip_core_unlock(lev);
    return NET_OK;
}

void bulk_get_status(struct bulk_status *out)
{
    if (out == NULL) {
        return;
    }
    sys_prot_t lev = lwip_core_lock();
    out->state = b.state;
    out->listening = b.listening;
    out->port = b.port;
    out->capacity = (uint64_t)nchunks * BULK_CHUNK_BYTES;
    out->stored = __atomic_load_n(&rx_stored, __ATOMIC_ACQUIRE);
    out->hashed = __atomic_load_n(&hashed, __ATOMIC_ACQUIRE);
    out->rx_us = b.rx_us;
    out->sent = b.tx_acked;
    out->tx_us = b.tx_us;
    memcpy(out->sha256_hex, b.sha_hex, sizeof(out->sha256_hex));
    out->error = b.error;
    out->rx_cpu0_permille = cpu0_permille;
    out->rx_cpuall_permille = cpuall_permille;
    out->rx_cpu_valid = cpu_valid;
    lwip_core_unlock(lev);
}
