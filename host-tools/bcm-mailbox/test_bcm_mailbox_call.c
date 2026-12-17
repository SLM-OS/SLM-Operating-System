/*
 * test_bcm_mailbox_call.c - the Pi 5 firmware mailbox driver against a fake
 * firmware that answers late, never, or with a word that belongs to another
 * request (#1280).
 *
 * The real kernel/drivers/bcm_mailbox.c is compiled into this file. Faked:
 * the four mailbox registers, the clock (it moves only when the driver reads
 * it or polls a register), the spinlock, and the CPU cache, so that a missing
 * clean or invalidate shows up as wrong data. The tag layouts themselves are
 * tested in kernel/tests/test_bcm_mailbox.c.
 *
 * Every test runs in its own process and so starts with a fresh driver.
 *
 * Not covered: the real registers, and how long the real firmware takes.
 */

#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

/* What the driver printed; shown when a test fails. */
static char driver_log[16384];

#define CHECK(cond) \
    do { \
        if (!(cond)) { \
            printf("%s    %s:%d: %s\n", driver_log, __FILE__, __LINE__, #cond); \
            exit(1); \
        } \
    } while (0)

/* ---- Clock: 1 count = 1 us ---- */

static uint64_t now_us;
static void firmware_run(void);

uint64_t timer_get_frequency(void)
{
    return 1000000;
}

uint64_t timer_get_count(void)
{
    now_us++;
    firmware_run();
    return now_us;
}

/* ---- Spinlock: one CPU; a wait or a second caller must not find it held ---- */

#define SPINLOCK_H
typedef struct { int held; } spinlock_t;
typedef uint64_t irq_flags_t;
#define DEFINE_SPINLOCK(v) spinlock_t v
static uint64_t lock_taken_at, lock_held_max;

static inline irq_flags_t spin_lock_irqsave(spinlock_t *l)
{
    CHECK(!l->held);
    l->held = 1;
    lock_taken_at = now_us;
    return 0;
}

static inline void spin_unlock_irqrestore(spinlock_t *l, irq_flags_t flags)
{
    (void)flags;
    CHECK(l->held);
    l->held = 0;
    if (now_us - lock_taken_at > lock_held_max) {
        lock_held_max = now_us - lock_taken_at;
    }
}

/* ---- Cache: the firmware sees `dram`, the CPU sees its own memory ---- */

#define CACHE_H
#include "cacheline.h"
#define LINES 64
static struct line {
    uintptr_t addr;
    _Alignas(4) uint8_t dram[CACHE_LINE_SIZE];
    uint8_t cleaned[CACHE_LINE_SIZE];   /* what the CPU last wrote back */
} lines[LINES];

static struct line *line_of(uintptr_t addr)
{
    addr &= ~(uintptr_t)(CACHE_LINE_SIZE - 1);
    for (int i = 0; i < LINES; i++) {
        if (lines[i].addr == 0) {
            lines[i].addr = addr;
        }
        if (lines[i].addr == addr) {
            return &lines[i];
        }
    }
    CHECK(!"too many cache lines");
    return NULL;
}

static void write_back(struct line *l)
{
    memcpy(l->dram, (void *)l->addr, CACHE_LINE_SIZE);
    memcpy(l->cleaned, (void *)l->addr, CACHE_LINE_SIZE);
}

static void cache_clean_range(const volatile void *addr, size_t size)
{
    uintptr_t end = (uintptr_t)addr + size;
    for (uintptr_t p = (uintptr_t)line_of((uintptr_t)addr)->addr; p < end;
         p += CACHE_LINE_SIZE) {
        write_back(line_of(p));
    }
}

/* DC CIVAC: a changed line goes back to memory first, over the reply. */
static void cache_invalidate_range(const volatile void *addr, size_t size)
{
    uintptr_t end = (uintptr_t)addr + size;
    for (uintptr_t p = (uintptr_t)line_of((uintptr_t)addr)->addr; p < end;
         p += CACHE_LINE_SIZE) {
        struct line *l = line_of(p);
        if (memcmp((void *)p, l->cleaned, CACHE_LINE_SIZE) != 0) {
            write_back(l);
        }
        memcpy((void *)p, l->dram, CACHE_LINE_SIZE);
        memcpy(l->cleaned, l->dram, CACHE_LINE_SIZE);
    }
}

/* ---- The firmware: one request at a time, in order ---- */

#define NEVER   UINT64_MAX
#define QUEUE   64

static uint64_t latency_us[QUEUE];      /* plan: one entry per request */
static struct { uint32_t word; uint64_t due; bool done; } request[QUEUE];
static unsigned requests;
static uint64_t busy_until;
static uint32_t fifo[QUEUE];            /* MBOX0 */
static unsigned fifo_head, fifo_tail;
static bool send_full;                  /* MBOX1 stays full */

static uint32_t *dram_word(uintptr_t addr)
{
    struct line *l = line_of(addr);
    return (uint32_t *)(void *)&l->dram[addr - l->addr];
}

static void firmware_answer(uint32_t word)
{
    /* Undo the 0xC0000000 bus alias: the test binary sits below 1 GB. */
    uintptr_t addr = word & 0x3FFFFFF0u;
    uint32_t w[12];

    for (unsigned i = 0; i < 12; i++) {
        w[i] = *dram_word(addr + i * 4);
    }
    CHECK(w[0] == 32 || w[0] == 48);
    w[1] = 0x80000000u;
    w[4] = 0x80000000u | w[3];
    if (w[2] == 0x00030002u) {          /* GET_CLOCK_RATE */
        w[6] = w[5] * 1000000u;
    }
    if (w[2] == 0x00010003u) {          /* GET_BOARD_MAC */
        w[5] = 0x3bcf2cd8u;
        w[6] = 0x0000a3f2u;
    }
    for (unsigned i = 0; i < 12; i++) {
        *dram_word(addr + i * 4) = w[i];
    }
    fifo[fifo_tail++ % QUEUE] = word;
}

static void firmware_run(void)
{
    for (unsigned i = 0; i < requests; i++) {
        if (!request[i].done && request[i].due <= now_us) {
            request[i].done = true;
            firmware_answer(request[i].word);
        }
    }
}

static void (*second_cpu)(void);        /* runs once, while a caller polls */

static uint32_t mbox_readl(uint32_t reg)
{
    now_us++;
    firmware_run();
    switch (reg) {
    case 0x00:
        CHECK(fifo_head != fifo_tail);
        return fifo[fifo_head++ % QUEUE];
    case 0x18:
        return fifo_head == fifo_tail ? 1u << 30 : 0;
    case 0x38:
        return send_full ? 1u << 31 : 0;
    default:
        CHECK(!"unexpected register read");
        return 0;
    }
}

static void mbox_writel(uint32_t reg, uint32_t val)
{
    CHECK(reg == 0x20);
    CHECK(!send_full);
    CHECK((val & 0xF) == 8);
    CHECK(requests < QUEUE);
    const uint64_t t = latency_us[requests];
    request[requests].word = val;
    request[requests].due = NEVER;
    if (t != NEVER) {
        busy_until = (busy_until > now_us ? busy_until : now_us) + t;
        request[requests].due = busy_until;
    }
    requests++;
}

/* ---- The driver ---- */

static int errors_printed;

int uart_printf(const char *fmt, ...)
{
    char text[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);
    if (strncmp(text, "[ERROR]", 7) == 0) {
        errors_printed++;
    }
    const size_t used = strlen(driver_log);
    snprintf(driver_log + used, sizeof(driver_log) - used, "    %8.3f ms  %s",
             (double)now_us / 1000.0, text);
    return 0;
}

#if !defined(__aarch64__)
/* The driver's barrier instructions assemble to nothing here. */
__asm__(".macro dsb opt\n.endm\n");
#endif
#define timer_busy_wait_us  real_timer_busy_wait_us
#include "timer.h"
#undef timer_busy_wait_us

static void timer_busy_wait_us(uint64_t us)
{
    void (*other)(void) = second_cpu;
    if (other) {
        second_cpu = NULL;
        other();
    }
    real_timer_busy_wait_us(us);
}

#define BCM_MAILBOX_HOST_TEST
#include "../../kernel/drivers/bcm_mailbox.c"

/* ---- Helpers ---- */

#define MS 1000u

static void plan(unsigned n, const uint64_t *us)
{
    for (unsigned i = 0; i < QUEUE; i++) {
        latency_us[i] = i < n ? us[i] : 20;     /* then quick again */
    }
}
#define PLAN(...) \
    do { \
        const uint64_t p_[] = { __VA_ARGS__ }; \
        plan(sizeof(p_) / sizeof(p_[0]), p_); \
    } while (0)

/* The answer depends on the clock id, so another request's reply shows. */
static bool rate_ok(uint32_t id)
{
    uint32_t hz = 0;
    return bcm_mailbox_get_clock_rate(id, &hz) == 0 && hz == id * 1000000u;
}

static void pass_time(uint64_t us)
{
    now_us += us;
    firmware_run();
}

static void all_calls_work(void)
{
    uint8_t mac[6];
    CHECK(bcm_mailbox_set_clock_state(BCM_CLOCK_EMMC, true) == 0);
    CHECK(rate_ok(7));
    CHECK(bcm_mailbox_get_board_mac(mac) == 0);
    CHECK(mac[0] == 0xd8 && mac[5] == 0xa3);
    CHECK(rate_ok(8));
}

/* ---- Tests ---- */

static void test_quick_replies(void)
{
    PLAN(20);
    all_calls_work();
    CHECK(now_us < 5 * MS);
    CHECK(errors_printed == 0);
}

/* The boot of the report: the first call is answered after 120 ms, the next
 * one comes at least 50 ms (the SD settle delay) later. */
static void test_reported_boot(void)
{
    PLAN(120 * MS);
    int first = bcm_mailbox_set_clock_state(BCM_CLOCK_EMMC, true);
    pass_time(50 * MS);
    all_calls_work();           /* a late reply must not break these */
    CHECK(first == 0);          /* and the card comes up in this boot */
}

/* As above with a reply after the driver's limit, whatever that is. */
static void test_reply_after_the_limit(void)
{
    PLAN(3000 * MS);
    CHECK(bcm_mailbox_set_clock_state(BCM_CLOCK_EMMC, true) != 0);
    pass_time(5000 * MS);
    all_calls_work();
}

/* The late reply comes while the next call is waiting for its own. */
static void test_late_reply_during_next_call(void)
{
    PLAN(1100 * MS, 50 * MS);
    CHECK(!rate_ok(3));
    CHECK(rate_ok(4));
    CHECK(now_us >= 1150 * MS);
    all_calls_work();
}

static void test_lost_reply(void)
{
    PLAN(NEVER);
    CHECK(!rate_ok(3));
    all_calls_work();
    latency_us[requests] = NEVER;
    CHECK(!rate_ok(3));
    all_calls_work();
}

/* A firmware that answers nothing is not asked for ever, and a request it
 * still holds is never overwritten: its reply could be taken for another's. */
static void test_many_unanswered(void)
{
    for (unsigned i = 0; i < QUEUE; i++) {
        latency_us[i] = NEVER;
    }
    unsigned sent;
    do {
        sent = requests;
        CHECK(!rate_ok(3));
        CHECK(requests < 32);
    } while (requests != sent);
    CHECK(requests == 8);       /* docs/filesystem.md gives this number */
    for (unsigned i = 0; i < requests; i++) {
        for (unsigned j = 0; j < i; j++) {
            CHECK(request[i].word != request[j].word);
        }
    }
    const uint64_t before = now_us;
    CHECK(!rate_ok(3));
    CHECK(now_us - before < 1 * MS);

    /* The answers arrive after all: everything works again. */
    for (unsigned i = 0; i < requests; i++) {
        request[i].due = now_us;
    }
    PLAN(20);
    all_calls_work();
}

/* Words in the FIFO that answer nothing this driver asked. */
static void test_foreign_words(void)
{
    PLAN(1 * MS);
    fifo[fifo_tail++] = 0x12345678u;                    /* property channel */
    fifo[fifo_tail++] = 0xC0001230u | 3u;               /* another channel */
    CHECK(rate_ok(5));
    CHECK(rate_ok(6));
}

static bool second_cpu_ok;

static void second_cpu_call(void)
{
    second_cpu_ok = rate_ok(9);
}

/* Two CPUs at once, with the replies to both read by the second caller. */
static void test_two_callers(void)
{
    PLAN(1 * MS, 1 * MS);
    second_cpu = second_cpu_call;
    CHECK(rate_ok(5));
    CHECK(requests == 2);
    CHECK(second_cpu_ok);
    all_calls_work();
}

static void second_cpu_call_after_reply(void)
{
    pass_time(2 * MS);
    second_cpu_ok = rate_ok(9);
}

/* The first reply is in memory when the second caller writes its request:
 * cleaning that one must not put the first request back over the reply. */
static void test_neighbour_keeps_reply(void)
{
    PLAN(1 * MS, 1 * MS);
    second_cpu = second_cpu_call_after_reply;
    CHECK(rate_ok(5));
    CHECK(requests == 2);
    CHECK(second_cpu_ok);
}

static void preempted(void)
{
    pass_time(5000 * MS);
}

/* The caller loses the CPU until after its limit; the reply has come. */
static void test_preempted_caller(void)
{
    PLAN(1 * MS);
    second_cpu = preempted;
    CHECK(rate_ok(5));
}

/* More often than there are buffers: a request that was never sent must give
 * its buffer back. */
static void test_send_side_full(void)
{
    PLAN(20);
    send_full = true;
    for (unsigned i = 0; i < 20; i++) {
        CHECK(!rate_ok(5));
    }
    CHECK(requests == 0);
    send_full = false;
    all_calls_work();
}

/* A call ends within 1 s, and interrupts are off for a few polls only. */
static void test_bounds(void)
{
    PLAN(NEVER, NEVER);
    CHECK(!rate_ok(5));
    CHECK(now_us <= 1001 * MS);
    CHECK(!rate_ok(5));
    CHECK(now_us <= 2002 * MS);
    for (unsigned i = 0; i < 30; i++) {
        fifo[fifo_tail++] = 0x12345678u;
    }
    all_calls_work();
    CHECK(lock_held_max <= 50);
}

#define T(f) { #f, f }
static const struct { const char *name; void (*run)(void); } tests[] = {
    T(test_quick_replies),
    T(test_reported_boot),
    T(test_reply_after_the_limit),
    T(test_late_reply_during_next_call),
    T(test_lost_reply),
    T(test_many_unanswered),
    T(test_foreign_words),
    T(test_two_callers),
    T(test_neighbour_keeps_reply),
    T(test_preempted_caller),
    T(test_send_side_full),
    T(test_bounds),
};

int main(void)
{
    unsigned failed = 0;
    const unsigned n = sizeof(tests) / sizeof(tests[0]);

    for (unsigned i = 0; i < n; i++) {
        int status = 0;
        fflush(stdout);
        pid_t pid = fork();
        if (pid < 0) {
            perror("fork");
            return 1;
        }
        if (pid == 0) {
            alarm(20);
            tests[i].run();
            exit(0);
        }
        bool ok = waitpid(pid, &status, 0) == pid && status == 0;
        printf("[%s] %s\n", ok ? "PASS" : "FAIL", tests[i].name);
        failed += !ok;
    }
    printf("bcm_mailbox: %u/%u tests passed\n", n - failed, n);
    return failed != 0;
}
