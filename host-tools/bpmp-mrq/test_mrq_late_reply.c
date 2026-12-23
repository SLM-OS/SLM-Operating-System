/*
 * test_mrq_late_reply.c - the BPMP request driver against a fake BPMP that
 * answers late or never (#1691).
 *
 * The real mrq.c and bpmp.c of kernel/drivers/bpmp are compiled into this file.
 * Faked: the IVC channel (one request and one reply at a time, as on the Tegra234), the
 * doorbells, the clock (it moves only in timer_busy_wait_us) and the
 * spinlock. The fake BPMP answers request N with N's own number, so a reply
 * handed to the wrong request shows.
 *
 * Every test runs in its own process and so starts with a fresh driver.
 * Not covered: ivc.c, the real registers, and how long the real BPMP takes.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define CHECK(cond) \
    do { \
        if (!(cond)) { \
            printf("    %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            exit(1); \
        } \
    } while (0)

/* ---- Kernel headers the driver includes, replaced ---- */
#define PLATFORM_H
#define DEBUG_H
#define TIMER_H
#define SPINLOCK_H
#define WARN(...) ((void)0)
#define INFO(...) ((void)0)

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

/* ---- Fake BPMP ---- */
#define NEVER UINT64_MAX

static uint64_t now_us;
static uint64_t delay_us;           /* from taking a request to its answer */
static bool asleep;                 /* takes no request off the TX side */
static int ring_rc;                 /* the doorbell fails, BPMP is not told */
static uint64_t answer_at = NEVER;
static uint32_t tx_frame, serving, reply;
static bool tx_full, rx_full, rung;
static unsigned sent;

static void bpmp_run(void)
{
    if (tx_full && rung && !asleep && serving == 0) {
        serving = tx_frame;
        tx_full = false;
        rung = false;
        answer_at = delay_us == NEVER ? NEVER : now_us + delay_us;
    }
    if (serving != 0 && now_us >= answer_at) {
        CHECK(!rx_full);
        reply = serving;
        rx_full = true;
        serving = 0;
    }
}

static void timer_busy_wait_us(uint64_t us)
{
    now_us += us;
    bpmp_run();
}

#include "../../kernel/drivers/bpmp/ivc.h"
#include "../../kernel/drivers/bpmp/hsp.h"

int hsp_ring_bpmp(void)
{
    if (ring_rc == 0) {
        rung = true;
        bpmp_run();
    }
    return ring_rc;
}
bool hsp_bpmp_has_notified_ccplex(void) { return false; }
void hsp_ack_bpmp_notification(void) { }

int ivc_handshake(struct ivc_channel *tx, struct ivc_channel *rx, int (*ring)(void),
                  bool (*pend)(void), void (*ack)(void), uint32_t timeout_us)
{
    (void)tx; (void)rx; (void)ring; (void)pend; (void)ack; (void)timeout_us;
    return 0;
}
bool ivc_tx_is_empty(const struct ivc_channel *tx) { (void)tx; return !tx_full; }
bool ivc_rx_has_frame(const struct ivc_channel *rx) { (void)rx; return rx_full; }
int ivc_tx_commit(struct ivc_channel *tx, uint32_t mrq, uint32_t flags, const void *data, size_t len)
{
    (void)tx; (void)flags; (void)data; (void)len;
    CHECK(!tx_full);
    CHECK(serving == 0 && !rx_full);    /* at most one reply is owed */
    tx_frame = mrq;
    tx_full = true;
    sent++;
    return 0;
}
int ivc_rx_consume(struct ivc_channel *rx, uint32_t *out_mrq, void *out, size_t max, size_t *got)
{
    (void)rx;
    if (!rx_full) {
        return -2;
    }
    if (out_mrq) {
        *out_mrq = 0;
    }
    if (out) {
        memset(out, 0, max);
        memcpy(out, &reply, sizeof(reply));
    }
    if (got) {
        *got = max;
    }
    rx_full = false;
    return 0;
}
uint32_t ivc_peek_tx_count(const struct ivc_channel *c) { (void)c; return 0; }
uint32_t ivc_peek_tx_state(const struct ivc_channel *c) { (void)c; return 0; }
uint32_t ivc_peek_rx_count(const struct ivc_channel *c) { (void)c; return 0; }

#include "../../kernel/drivers/bpmp/mrq.c"

/* The API above it, already initialised. */
#define HSP_TOP_BASE    0
#define BPMP_TX_BASE    1
#define BPMP_RX_BASE    1
int hsp_init(uintptr_t hsp_base) { (void)hsp_base; return 0; }
#include "../../kernel/drivers/bpmp/bpmp.c"

static int ask(uint32_t mrq, uint32_t *answer)
{
    int32_t err = 0;
    *answer = 0;
    return mrq_send(mrq, NULL, 0, answer, sizeof(*answer), &err);
}

/* ---- Tests ---- */
static void test_prompt_replies(void)
{
    uint32_t a;
    delay_us = 5;
    for (uint32_t i = 1; i <= 3; i++) {
        CHECK(ask(i, &a) == 0 && a == i);
    }
}

/* The reply to the timed-out request 1 comes while request 2 waits. */
static void test_late_reply_is_not_the_next_answer(void)
{
    uint32_t a;
    delay_us = 150000;
    CHECK(ask(1, &a) == -4);
    delay_us = 5;
    CHECK(ask(2, &a) == 0 && a == 2);
    CHECK(ask(3, &a) == 0 && a == 3);
}

/* It is already in the channel when request 2 starts. */
static void test_late_reply_already_there(void)
{
    uint32_t a;
    delay_us = 150000;
    CHECK(ask(1, &a) == -4);
    timer_busy_wait_us(1000000);
    CHECK(rx_full);
    delay_us = 5;
    CHECK(ask(2, &a) == 0 && a == 2);
}

/* No answer for long: one more caller waits, the others fail at once and are
 * not sent. When the answer comes after all, requests work again, and the next
 * timeout is waited for as the first was. */
static void test_dead_bpmp_costs_one_more_wait(void)
{
    uint32_t a;
    for (uint32_t round = 0; round < 2; round++) {
        const unsigned sent0 = sent;
        delay_us = 5000000;
        CHECK(ask(1, &a) == -4);
        uint64_t t = now_us;
        CHECK(ask(2, &a) == -4);
        CHECK(now_us - t >= 99999 && now_us - t <= 100001);
        t = now_us;
        for (uint32_t i = 0; i < 1000; i++) {
            CHECK(ask(2, &a) == -4);
        }
        CHECK(now_us == t);
        CHECK(sent == sent0 + 1);
        timer_busy_wait_us(5000000);
        delay_us = 5;
        CHECK(ask(3, &a) == 0 && a == 3);
    }
}

/* The governor's request times out. The fan task and `thermal` read the
 * temperatures through the same channel: together they wait once more, then
 * they and the clock requests fail at once. */
static void test_dead_bpmp_and_the_temperatures(void)
{
    uint64_t hz;
    int32_t mc = 0;
    g_bpmp_initialised = true;
    delay_us = NEVER;
    CHECK(bpmp_clk_set_rate(1, 306000000, NULL) == -4);
    uint64_t t = now_us;
    CHECK(bpmp_thermal_get_temp(0, &mc) == -4);
    CHECK(now_us - t <= 100001);
    t = now_us;
    for (uint32_t zone = 0; zone < 9; zone++) {
        CHECK(bpmp_thermal_get_temp(zone, &mc) == -4);
    }
    CHECK(bpmp_emc_floor_khz(1, 204000, &hz) == -4);
    CHECK(bpmp_clk_get_rate(2, &hz) == -4);
    CHECK(now_us == t);
    CHECK(sent == 1);
}

/* BPMP takes request 1 off the TX side only after its caller gave up. */
static void test_request_taken_late(void)
{
    uint32_t a;
    delay_us = 5;
    asleep = true;
    CHECK(ask(1, &a) == -4);
    CHECK(ask(2, &a) == -4);
    CHECK(ask(2, &a) == -4);
    CHECK(sent == 1);
    asleep = false;
    timer_busy_wait_us(1);              /* taken */
    timer_busy_wait_us(10);             /* answered */
    CHECK(ask(3, &a) == 0 && a == 3);
    CHECK(ask(4, &a) == 0 && a == 4);
}

/* The doorbell fails once: the frame stays in the channel. The next caller
 * rings again, drops that reply and gets its own. */
static void test_doorbell_failure(void)
{
    uint32_t a;
    delay_us = 5;
    ring_rc = -2;
    CHECK(ask(1, &a) == -3);
    ring_rc = 0;
    CHECK(ask(2, &a) == 0 && a == 2);
}

static void test_own_time_limit(void)
{
    uint32_t a = 0;
    int32_t err = 0;
    delay_us = 1500000;
    CHECK(mrq_send_timeout(1, NULL, 0, &a, sizeof(a), &err, 2000000) == 0 && a == 1);
}

int main(void)
{
    static const struct { const char *name; void (*fn)(void); } tests[] = {
        { "prompt replies", test_prompt_replies },
        { "a late reply is not the next request's answer", test_late_reply_is_not_the_next_answer },
        { "a late reply already in the channel", test_late_reply_already_there },
        { "a dead BPMP costs one more wait", test_dead_bpmp_costs_one_more_wait },
        { "a dead BPMP and the temperatures", test_dead_bpmp_and_the_temperatures },
        { "a request taken late", test_request_taken_late },
        { "a doorbell that fails", test_doorbell_failure },
        { "a caller's own time limit", test_own_time_limit },
    };
    int failed = 0;
    for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
        fflush(stdout);
        pid_t p = fork();
        if (p == 0) {
            CHECK(mrq_init(1, 1) == 0);
            tests[i].fn();
            exit(0);
        }
        int st = 0;
        CHECK(p > 0 && waitpid(p, &st, 0) == p);
        bool ok = WIFEXITED(st) && WEXITSTATUS(st) == 0;
        printf("  %s: %s\n", ok ? "PASS" : "FAIL", tests[i].name);
        failed += !ok;
    }
    printf("%s\n", failed ? "BPMP request tests FAILED" : "All BPMP request tests passed");
    return failed != 0;
}
