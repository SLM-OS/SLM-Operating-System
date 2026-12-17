/*
 * test_bulk_xfer.c - DUT side of the 1 GiB bulk-transfer protocol (#25,
 * docs/evidence/nic-25/tools/bulk_xfer.py).
 *
 * The server compares the reply line with its own sha256 and byte
 * count: `parts[0] == sha` and `parts[1] == str(n)` after split(), so
 * the line must be exactly 64 lowercase hex digits, one space, the
 * decimal count, newline. The chunked store must put bytes that cross
 * a 2 MiB block boundary in order. The listener test allocates a small
 * store, listens and releases it (the transfer itself is exercised
 * against bulk_xfer.py over QEMU user networking; see docs/networking.md).
 */
#include "unity.h"
#include "test_net_skip.h"
#include "test_harness.h"
#include "../include/bulk_xfer.h"
#include "../include/sha256.h"
#include "../include/net.h"
#include "../include/arch/sys_arch.h"
#include "lwip/tcp.h"
#include <stdbool.h>

#include <stdint.h>
#include <string.h>

extern void bulk_test_disable_hash_task(void);
extern void bulk_test_set_resizing(bool on);
extern int bulk_test_accept(struct tcp_pcb *pcb);
extern void bulk_test_set_hasher_busy(bool on);
extern void bulk_test_set_quiesce_polls(int polls);
extern void bulk_test_fail_alloc_after(int n);

static void test_reply_line_format(void)
{
    /* sha256("abc"), FIPS 180-4 */
    struct sha256_ctx c;
    uint8_t d[32];
    sha256_init(&c);
    sha256_update(&c, "abc", 3);
    sha256_final(&c, d);
    char line[BULK_REPLY_MAX];
    size_t n = bulk_format_reply(d, 3, line);
    const char *want =
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad 3\n";
    TEST_ASSERT_EQUAL_UINT(strlen(want), n);
    TEST_ASSERT_EQUAL_STRING(want, line);
}

static void test_reply_line_large_and_zero_counts(void)
{
    uint8_t d[32];
    memset(d, 0, sizeof(d));
    char line[BULK_REPLY_MAX];
    size_t n = bulk_format_reply(d, 1073741824ull, line);
    TEST_ASSERT_EQUAL_UINT(64 + 1 + 10 + 1, n);
    TEST_ASSERT_EQUAL_STRING(" 1073741824\n", line + 64);
    n = bulk_format_reply(d, 0, line);
    TEST_ASSERT_EQUAL_STRING(" 0\n", line + 64);
    /* Largest count fits the buffer. */
    n = bulk_format_reply(d, UINT64_MAX, line);
    TEST_ASSERT_EQUAL_UINT(64 + 1 + 20 + 1, n);
    TEST_ASSERT_TRUE(n < BULK_REPLY_MAX);
}

static void test_store_write_crosses_blocks(void)
{
    static uint8_t b0[16], b1[16], b2[16];
    uint8_t *ch[3] = { b0, b1, b2 };
    uint8_t src[40];
    for (int i = 0; i < 40; i++) {
        src[i] = (uint8_t)(i + 1);
    }
    memset(b0, 0, 16);
    memset(b1, 0, 16);
    memset(b2, 0, 16);
    TEST_ASSERT_EQUAL_UINT(30, bulk_store_write(ch, 3, 16, 10, src, 30));
    TEST_ASSERT_EQUAL_UINT8(0, b0[9]);
    TEST_ASSERT_EQUAL_UINT8(1, b0[10]);
    TEST_ASSERT_EQUAL_UINT8(6, b0[15]);
    TEST_ASSERT_EQUAL_UINT8(7, b1[0]);
    TEST_ASSERT_EQUAL_UINT8(22, b1[15]);
    TEST_ASSERT_EQUAL_UINT8(23, b2[0]);
    TEST_ASSERT_EQUAL_UINT8(30, b2[7]);
    /* Past the last block: short write, nothing beyond. */
    TEST_ASSERT_EQUAL_UINT(8, bulk_store_write(ch, 3, 16, 40, src, 20));
    TEST_ASSERT_EQUAL_UINT(0, bulk_store_write(ch, 3, 16, 48, src, 1));
}

static void test_chunked_hash_equals_oneshot(void)
{
    /* The hash task hashes span by span, never across a block; the
     * digest must equal the one-shot digest of the same bytes. */
    static uint8_t data[5000];
    for (size_t i = 0; i < sizeof(data); i++) {
        data[i] = (uint8_t)(i * 7 + 3);
    }
    uint8_t a[32], b[32];
    struct sha256_ctx c;
    sha256_init(&c);
    sha256_update(&c, data, sizeof(data));
    sha256_final(&c, a);
    sha256_init(&c);
    size_t spans[] = { 1, 63, 64, 65, 1000, 2048, 1759 };
    size_t off = 0;
    for (size_t i = 0; i < sizeof(spans) / sizeof(spans[0]); i++) {
        sha256_update(&c, data + off, spans[i]);
        off += spans[i];
    }
    TEST_ASSERT_EQUAL_UINT(sizeof(data), off);
    sha256_final(&c, b);
    TEST_ASSERT_EQUAL_MEMORY(a, b, 32);
}

static void test_listen_alloc_and_free(void)
{
    if (!net_is_up()) {
        TEST_IGNORE_MESSAGE(NET_NOT_UP_SKIP);
    }
    TEST_ASSERT_EQUAL_INT(0, bulk_listen(3u * 1024u * 1024u, 0));
    struct bulk_status st;
    bulk_get_status(&st);
    TEST_ASSERT_TRUE(st.listening);
    TEST_ASSERT_EQUAL_UINT16(BULK_RX_PORT, st.port);
    TEST_ASSERT_EQUAL_UINT64(2u * BULK_CHUNK_BYTES, st.capacity);
    TEST_ASSERT_EQUAL_STRING("listening", bulk_state_name(st.state));
    /* Re-listen is idempotent and keeps the store. */
    TEST_ASSERT_EQUAL_INT(0, bulk_listen(1u, 0));
    bulk_get_status(&st);
    TEST_ASSERT_EQUAL_UINT64(2u * BULK_CHUNK_BYTES, st.capacity);
    /* Too large is refused without allocating. */
    TEST_ASSERT_EQUAL_INT(NET_E_TOO_LARGE,
                          bulk_listen((uint64_t)(BULK_MAX_CHUNKS + 1) * BULK_CHUNK_BYTES, 0));
    TEST_ASSERT_EQUAL_INT(0, bulk_free());
    bulk_get_status(&st);
    TEST_ASSERT_FALSE(st.listening);
    TEST_ASSERT_EQUAL_UINT64(0, st.capacity);
    TEST_ASSERT_EQUAL_STRING("idle", bulk_state_name(st.state));
}

/* slmos-review W2: while bulk_listen resizes the store outside the core
 * lock, the open listener must refuse connections and a second
 * bulk_listen must report busy. */
static void test_accept_refused_while_resizing(void)
{
    if (!net_is_up()) {
        TEST_IGNORE_MESSAGE(NET_NOT_UP_SKIP);
    }
    TEST_ASSERT_EQUAL_INT(0, bulk_listen(1u, 0));
    bulk_test_set_resizing(true);
    TEST_ASSERT_EQUAL_INT(NET_E_BUSY, bulk_listen(1u, 0));
    sys_prot_t lev = lwip_core_lock();
    struct tcp_pcb *pcb = tcp_new_ip_type(IPADDR_TYPE_V4);
    lwip_core_unlock(lev);
    TEST_ASSERT_NOT_NULL(pcb);
    TEST_ASSERT_EQUAL_INT(ERR_ABRT, bulk_test_accept(pcb));   /* pcb aborted */
    struct bulk_status st;
    bulk_get_status(&st);
    TEST_ASSERT_EQUAL_STRING("listening", bulk_state_name(st.state));
    bulk_test_set_resizing(false);
    TEST_ASSERT_EQUAL_INT(0, bulk_listen(1u, 0));
    TEST_ASSERT_EQUAL_INT(0, bulk_free());
}

/* bulk_send_start and bulk_free must not touch chunks[] while another
 * path owns it (slmos-review re-review of W2, #25). */
static void test_send_and_free_refused_while_resizing(void)
{
    if (!net_is_up()) {
        TEST_IGNORE_MESSAGE(NET_NOT_UP_SKIP);
    }
    TEST_ASSERT_EQUAL_INT(0, bulk_listen(1u, 0));
    struct bulk_status st;
    bulk_get_status(&st);
    TEST_ASSERT_EQUAL_UINT64(BULK_CHUNK_BYTES, st.capacity);
    bulk_test_set_resizing(true);
    /* 127.0.0.1: refused before any connect is attempted. */
    TEST_ASSERT_EQUAL_INT(NET_E_BUSY, bulk_send_start(0x0100007Fu, 0));
    bulk_get_status(&st);
    TEST_ASSERT_NOT_EQUAL(BULK_SENDING, st.state);
    TEST_ASSERT_EQUAL_INT(NET_E_BUSY, bulk_free());
    bulk_get_status(&st);
    TEST_ASSERT_EQUAL_UINT64(BULK_CHUNK_BYTES, st.capacity);   /* store kept */
    bulk_test_set_resizing(false);
    TEST_ASSERT_EQUAL_INT(0, bulk_free());
    bulk_get_status(&st);
    TEST_ASSERT_EQUAL_UINT64(0, st.capacity);
    TEST_ASSERT_EQUAL_STRING("idle", bulk_state_name(st.state));
}

/* A hash task still inside the store after the quiesce bound keeps the
 * store: neither bulk_free nor a growing bulk_listen frees or replaces
 * chunks (slmos-review re-review W1, #25). The bound is lowered from 1000
 * polls to 3: each refusal waits it out, and nothing here depends on its
 * length. */
static void test_store_kept_while_hasher_busy(void)
{
    if (!net_is_up()) {
        TEST_IGNORE_MESSAGE(NET_NOT_UP_SKIP);
    }
    TEST_ASSERT_EQUAL_INT(0, bulk_listen(1u, 0));
    struct bulk_status st;
    bulk_test_set_quiesce_polls(3);
    bulk_test_set_hasher_busy(true);
    TEST_ASSERT_EQUAL_INT(NET_E_BUSY, bulk_free());
    bulk_get_status(&st);
    TEST_ASSERT_EQUAL_UINT64(BULK_CHUNK_BYTES, st.capacity);
    TEST_ASSERT_FALSE(st.listening);                 /* stop already ran */
    TEST_ASSERT_EQUAL_INT(NET_E_BUSY, bulk_listen(2u * BULK_CHUNK_BYTES, 0));
    bulk_get_status(&st);
    TEST_ASSERT_EQUAL_UINT64(BULK_CHUNK_BYTES, st.capacity);
    bulk_test_set_hasher_busy(false);
    bulk_test_set_quiesce_polls(0);
    /* The resize flag was cleared on both refusals. */
    TEST_ASSERT_EQUAL_INT(0, bulk_free());
    bulk_get_status(&st);
    TEST_ASSERT_EQUAL_UINT64(0, st.capacity);
}

/* A grow that runs out of memory frees only the chunks it added: the
 * earlier store (which may hold a completed receive) stays whole
 * (slmos-review re-review W2, #25). */
static void test_failed_grow_keeps_store(void)
{
    if (!net_is_up()) {
        TEST_IGNORE_MESSAGE(NET_NOT_UP_SKIP);
    }
    TEST_ASSERT_EQUAL_INT(0, bulk_listen(1u, 0));
    struct bulk_status st;
    bulk_get_status(&st);
    TEST_ASSERT_EQUAL_UINT64(BULK_CHUNK_BYTES, st.capacity);
    bulk_test_fail_alloc_after(1);                   /* 2nd new chunk fails */
    TEST_ASSERT_EQUAL_INT(NET_E_NO_MEM, bulk_listen(3u * BULK_CHUNK_BYTES, 0));
    bulk_get_status(&st);
    TEST_ASSERT_EQUAL_UINT64(BULK_CHUNK_BYTES, st.capacity);
    TEST_ASSERT_TRUE(st.stored <= st.capacity);
    /* The store still works: a re-listen reuses it, a grow succeeds. */
    TEST_ASSERT_EQUAL_INT(0, bulk_listen(1u, 0));
    TEST_ASSERT_EQUAL_INT(0, bulk_listen(2u * BULK_CHUNK_BYTES, 0));
    bulk_get_status(&st);
    TEST_ASSERT_EQUAL_UINT64(2u * BULK_CHUNK_BYTES, st.capacity);
    TEST_ASSERT_EQUAL_INT(0, bulk_free());
}

/* ---- #1346: a send after a failed send must carry the store ----
 *
 * Over the loopback interface (127.0.0.1, #1347): a raw lwIP client
 * uploads BULK1346_BYTES to the bulk listener (state "replied"), a
 * send to a port with no listener fails (RST, state "failed"), and the
 * next send to a raw lwIP receiver must deliver every stored byte. The
 * send-side bug sent 0 bytes there and reported "sent": the failed
 * send's BULK_FAILED read as a failed receive. */
#define BULK1346_BYTES   20000u
#define BULK1346_DEAD    5097u   /* nothing listens here */
#define BULK1346_SINK    5098u

static uint8_t b1346_pattern(uint32_t i)
{
    return (uint8_t)(i * 31u + 7u);
}

static struct {
    struct tcp_pcb *up;        /* uploader (client to the bulk listener) */
    uint32_t up_sent;
    char reply[BULK_REPLY_MAX];
    uint32_t reply_len;
    struct tcp_pcb *sink_l;    /* receiver for bulk send */
    struct tcp_pcb *sink;
    uint32_t sink_got;
    bool sink_match;
    bool sink_closed;
} t46;

static void b1346_up_fill(struct tcp_pcb *pcb)
{
    static uint8_t buf[1024];
    while (t46.up_sent < BULK1346_BYTES) {
        uint32_t n = BULK1346_BYTES - t46.up_sent;
        if (n > sizeof(buf)) {
            n = sizeof(buf);
        }
        if (n > tcp_sndbuf(pcb)) {
            n = tcp_sndbuf(pcb);
        }
        if (n == 0) {
            break;
        }
        for (uint32_t k = 0; k < n; k++) {
            buf[k] = b1346_pattern(t46.up_sent + k);
        }
        if (tcp_write(pcb, buf, (u16_t)n, TCP_WRITE_FLAG_COPY) != ERR_OK) {
            break;
        }
        t46.up_sent += n;
    }
    if (t46.up_sent == BULK1346_BYTES) {
        (void)tcp_shutdown(pcb, 0, 1);   /* peer finished: bulk replies */
    }
    (void)tcp_output(pcb);
}

static err_t b1346_up_sent_cb(void *arg, struct tcp_pcb *pcb, u16_t len)
{
    (void)arg;
    (void)len;
    if (t46.up_sent < BULK1346_BYTES) {
        b1346_up_fill(pcb);
    }
    return ERR_OK;
}

static err_t b1346_up_recv(void *arg, struct tcp_pcb *pcb, struct pbuf *p, err_t err)
{
    (void)arg;
    (void)err;
    if (p == NULL) {
        return ERR_OK;
    }
    for (struct pbuf *q = p; q != NULL; q = q->next) {
        for (u16_t k = 0; k < q->len && t46.reply_len + 1 < sizeof(t46.reply); k++) {
            t46.reply[t46.reply_len++] = ((const char *)q->payload)[k];
        }
    }
    t46.reply[t46.reply_len] = '\0';
    tcp_recved(pcb, p->tot_len);
    pbuf_free(p);
    return ERR_OK;
}

static err_t b1346_up_connected(void *arg, struct tcp_pcb *pcb, err_t err)
{
    (void)arg;
    if (err == ERR_OK) {
        b1346_up_fill(pcb);
    }
    return ERR_OK;
}

static void b1346_up_err(void *arg, err_t err)
{
    (void)arg;
    (void)err;
    t46.up = NULL;
}

static err_t b1346_sink_recv(void *arg, struct tcp_pcb *pcb, struct pbuf *p, err_t err)
{
    (void)arg;
    (void)err;
    if (p == NULL) {
        t46.sink_closed = true;
        return ERR_OK;
    }
    for (struct pbuf *q = p; q != NULL; q = q->next) {
        const uint8_t *d = q->payload;
        for (u16_t k = 0; k < q->len; k++) {
            if (d[k] != b1346_pattern(t46.sink_got)) {
                t46.sink_match = false;
            }
            t46.sink_got++;
        }
    }
    tcp_recved(pcb, p->tot_len);
    pbuf_free(p);
    return ERR_OK;
}

static void b1346_sink_err(void *arg, err_t err)
{
    (void)arg;
    (void)err;
    t46.sink = NULL;
    t46.sink_closed = true;
}

static err_t b1346_sink_accept(void *arg, struct tcp_pcb *pcb, err_t err)
{
    (void)arg;
    if (err != ERR_OK || pcb == NULL) {
        return ERR_VAL;
    }
    t46.sink = pcb;
    tcp_recv(pcb, b1346_sink_recv);
    tcp_err(pcb, b1346_sink_err);
    return ERR_OK;
}

static void b1346_close(struct tcp_pcb **pp, bool listener)
{
    if (*pp == NULL) {
        return;
    }
    if (!listener) {
        tcp_recv(*pp, NULL);
        tcp_sent(*pp, NULL);
        tcp_err(*pp, NULL);
    }
    if (tcp_close(*pp) != ERR_OK) {
        tcp_abort(*pp);
    }
    *pp = NULL;
}

/* Pumps the stack until the bulk state leaves `from` (or 5 s). */
static enum bulk_state b1346_wait_state_not(enum bulk_state from)
{
    struct bulk_status st;
    uint32_t start = sys_now();
    do {
        net_poll();
        bulk_get_status(&st);
    } while ((st.state == from || st.state == BULK_RECEIVING || st.state == BULK_HASHING) &&
             (sys_now() - start) < 5000u);
    return st.state;
}

static void test_send_after_failed_send_sends_store(void)
{
    if (!net_is_up()) {
        TEST_IGNORE_MESSAGE("network not up: test_net_require reports why");
    }
    memset(&t46, 0, sizeof(t46));
    t46.sink_match = true;
    const uint32_t lo = 0x0100007Fu;   /* 127.0.0.1, network order */
    ip_addr_t lo_addr;
    IP_ADDR4(&lo_addr, 127, 0, 0, 1);
    TEST_ASSERT_EQUAL_INT(0, bulk_listen(BULK1346_BYTES, 0));

    /* 1. Upload: state "replied", store = BULK1346_BYTES. */
    sys_prot_t lev = lwip_core_lock();
    t46.up = tcp_new_ip_type(IPADDR_TYPE_V4);
    err_t cerr = ERR_MEM;
    if (t46.up != NULL) {
        tcp_recv(t46.up, b1346_up_recv);
        tcp_sent(t46.up, b1346_up_sent_cb);
        tcp_err(t46.up, b1346_up_err);
        cerr = tcp_connect(t46.up, &lo_addr, BULK_RX_PORT, b1346_up_connected);
    }
    lwip_core_unlock(lev);
    TEST_ASSERT_EQUAL_INT(ERR_OK, cerr);
    struct bulk_status st;
    uint32_t start = sys_now();
    do {
        net_poll();
        bulk_get_status(&st);
    } while (st.state != BULK_FAILED &&
             (st.state != BULK_REPLIED || strchr(t46.reply, '\n') == NULL) &&
             (sys_now() - start) < 5000u);
    lev = lwip_core_lock();
    b1346_close(&t46.up, false);
    lwip_core_unlock(lev);
    TEST_ASSERT_EQUAL_STRING("replied", bulk_state_name(st.state));
    TEST_ASSERT_EQUAL_UINT64(BULK1346_BYTES, st.stored);
    TEST_ASSERT_TRUE(t46.reply_len > 64);   /* "<sha256> <count>\n" came back */

    /* 2. A send that fails: nothing listens on 127.0.0.1:BULK1346_DEAD. */
    TEST_ASSERT_EQUAL_INT(0, bulk_send_start(lo, BULK1346_DEAD));
    TEST_ASSERT_EQUAL_STRING("failed", bulk_state_name(b1346_wait_state_not(BULK_SENDING)));

    /* 3. The next send must carry the whole store. */
    lev = lwip_core_lock();
    struct tcp_pcb *l = tcp_new_ip_type(IPADDR_TYPE_V4);
    if (l != NULL && tcp_bind(l, &lo_addr, BULK1346_SINK) == ERR_OK) {
        t46.sink_l = tcp_listen(l);
        if (t46.sink_l != NULL) {
            tcp_accept(t46.sink_l, b1346_sink_accept);
        }
    }
    if (t46.sink_l == NULL && l != NULL) {
        tcp_close(l);
    }
    lwip_core_unlock(lev);
    TEST_ASSERT_NOT_NULL(t46.sink_l);
    TEST_ASSERT_EQUAL_INT(0, bulk_send_start(lo, BULK1346_SINK));
    start = sys_now();
    while (!t46.sink_closed && (sys_now() - start) < 5000u) {
        net_poll();
    }
    enum bulk_state end = b1346_wait_state_not(BULK_SENDING);
    lev = lwip_core_lock();
    b1346_close(&t46.sink, false);
    b1346_close(&t46.sink_l, true);
    lwip_core_unlock(lev);
    bulk_get_status(&st);
    TEST_ASSERT_EQUAL_INT(0, bulk_free());
    TEST_ASSERT_EQUAL_STRING("sent", bulk_state_name(end));
    TEST_ASSERT_EQUAL_UINT32(BULK1346_BYTES, t46.sink_got);    /* was 0 (#1346) */
    TEST_ASSERT_TRUE(t46.sink_match);
    TEST_ASSERT_EQUAL_UINT64(BULK1346_BYTES, st.sent);
}

int test_suite_bulk_xfer(void)
{
    bulk_test_disable_hash_task();   /* no extra task in the test kernel */
    UnityBegin("test_bulk_xfer.c");
    RUN_TEST(test_reply_line_format);
    RUN_TEST(test_reply_line_large_and_zero_counts);
    RUN_TEST(test_store_write_crosses_blocks);
    RUN_TEST(test_chunked_hash_equals_oneshot);
    RUN_TEST(test_listen_alloc_and_free);
    RUN_TEST(test_accept_refused_while_resizing);
    RUN_TEST(test_send_and_free_refused_while_resizing);
    RUN_TEST(test_store_kept_while_hasher_busy);
    RUN_TEST(test_failed_grow_keeps_store);
    RUN_TEST(test_send_after_failed_send_sends_store);
    return UnityEnd();
}
