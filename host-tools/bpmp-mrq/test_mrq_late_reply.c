/*
 * test_mrq_late_reply.c - the BPMP request driver against a fake BPMP that
 * answers late or never (#1541).
 *
 * The real kernel/drivers/bpmp/mrq.c is compiled into this file. Faked: the
 * IVC channel (one request and one reply at a time, as on the Tegra234), the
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
static uint64_t delay_us;       /* how long the next request takes */
static uint64_t answer_at = NEVER;
static uint32_t pending, reply; /* request being served; frame in the RX channel */
static bool tx_full, rx_full;
static unsigned sent;

static void bpmp_run(void)
{
    if (tx_full && now_us >= answer_at) {
        CHECK(!rx_full);
        tx_full = false;
        rx_full = true;
        reply = pending;
    }
}

static void timer_busy_wait_us(uint64_t us)
{
    now_us += us;
    bpmp_run();
}

#include "../../kernel/drivers/bpmp/ivc.h"
#include "../../kernel/drivers/bpmp/hsp.h"

int hsp_ring_bpmp(void) { bpmp_run(); return 0; }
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
    pending = mrq;
    tx_full = true;
    sent++;
    answer_at = delay_us == NEVER ? NEVER : now_us + delay_us;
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

/* No answer ever: later requests fail and are not sent, each in bounded time. */
static void test_no_reply(void)
{
    uint32_t a;
    delay_us = NEVER;
    CHECK(ask(1, &a) == -4);
    uint64_t t = now_us;
    CHECK(ask(2, &a) == -4);
    CHECK(sent == 1);
    CHECK(now_us - t <= 100001);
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
        { "no reply at all", test_no_reply },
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
