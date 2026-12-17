/*
 * test_sdhci_busy.c - the SDHCI driver with a card that is busy for long
 *
 * A real card stores data for tens of milliseconds now and then. The driver
 * must wait for it with interrupts on, keep every other user away from the
 * controller meanwhile, and report an error at the end of that time to the
 * caller that issued the write (#1594).
 *
 * In most tests the busy time also lasts until another task has run. A driver
 * that waits with interrupts off never lets it run, and its write times out.
 *
 * The controller and the card are software here (sdhci_test_regs): one
 * command at a time, 2048 blocks, a busy time after each block and after the
 * last one, and errors at the end of the transfer. `violations` counts
 * commands issued over a running one.
 */

#include "unity.h"
#include "test_harness.h"
#include "../include/arch.h"
#include "../include/blkdev.h"
#include "../include/sched.h"
#include "../include/sdhci.h"
#include "../include/smp.h"
#include "../include/spinlock.h"
#include "../include/string.h"
#include "../include/task.h"
#include "../include/timer.h"
#include "../include/uart.h"
#include <stdbool.h>
#include <stdint.h>

#if defined(ENABLE_BOOT_TESTS)

#define STEP(call) do { call; if (Unity.current_test_failed) { return; } } while (0)

#define BLOCKS     2048u
#define USED       64u              /* blocks with storage behind them */
#define WORDS      128u
#define BUSY_US    70000u
#define RCA        0x12340000u

#define ST_CMD_COMPLETE  (1u << 0)
#define ST_COMPLETE      (1u << 1)
#define ST_WRITE_RDY     (1u << 4)
#define ST_READ_RDY      (1u << 5)
#define ST_ERROR         (1u << 15)
#define ST_DATA_CRC      (1u << 21)

static struct {
    uint32_t mem[USED][WORDS];
    uint32_t status, arg, resp[4];
    uint32_t blocks, left, word, lba;
    bool     active, reading, ended;
    uint64_t busy_until;
    uint8_t  last_cmd;
    uint32_t log_stop;              /* CMD12 sent by the driver */
    uint32_t violations;
    /* behaviour */
    uint32_t gap_us, end_us;        /* busy after a block, after the last */
    uint32_t fail_writes;           /* transfers that end with a CRC error */
    bool     stuck;                 /* busy without end */
    volatile bool *on_end;          /* set when the last block is in */
    volatile bool *until;           /* busy at least until this is set, so that
                                     * a test does not depend on the host */
    bool     holding;
} fc;

static bool fc_busy(void)
{
    if (fc.holding && (!fc.until || *fc.until)) {
        fc.holding = false;
    }
    return fc.stuck || fc.holding || timer_get_count() < fc.busy_until;
}

static void fc_set_busy(uint32_t us)
{
    fc.holding = us != 0 && fc.until != NULL;
    fc.busy_until = us ? timer_get_count() + (uint64_t)us * timer_get_frequency() / 1000000u : 0;
}

static void fc_command(uint32_t reg)
{
    const uint8_t index = (uint8_t)(reg >> 8);
    const bool app = fc.last_cmd == 55;

    if (fc.active || (index != 13 && fc_busy())) {
        fc.violations++;
    }
    fc.last_cmd = index;
    fc.status |= ST_CMD_COMPLETE;
    memset(fc.resp, 0, sizeof(fc.resp));
    switch (index) {
    case 8:
        fc.resp[0] = 0x1AA;
        break;
    case 41:
        fc.resp[0] = app ? (1u << 31) | (1u << 30) : 0;
        break;
    case 3:
        fc.resp[0] = RCA;
        break;
    case 9:                         /* CSD v2, C_SIZE = 1, without the CRC byte */
        fc.resp[3] = 0x00400000u;
        fc.resp[1] = 0x00000100u;
        break;
    case 12:
        fc.log_stop++;
        break;
    case 13:                        /* ready in "tran", or not ready in "prg" */
        fc.resp[0] = fc_busy() ? 7u << 9 : (4u << 9) | (1u << 8);
        break;
    case 17: case 18: case 24: case 25:
        fc.active = true;
        fc.ended = false;
        fc.reading = index < 20;
        fc.lba = fc.arg;
        fc.left = fc.blocks;
        fc.word = 0;
        fc_set_busy(0);
        break;
    default:
        break;
    }
}

/* One word through the data port; the last one of a block moves it on. */
static uint32_t *fc_data(void)
{
    static uint32_t spare;
    if (!fc.active || fc.left == 0 || fc_busy() || fc.lba >= USED) {
        fc.violations++;
        return &spare;
    }
    uint32_t *w = &fc.mem[fc.lba][fc.word];
    if (++fc.word == WORDS) {
        fc.word = 0;
        fc.lba++;
        fc.left--;
        if (!fc.reading) {
            fc_set_busy(fc.left ? fc.gap_us : fc.end_us);
            if (fc.left == 0 && fc.on_end) {
                *fc.on_end = true;
            }
        }
    }
    return w;
}

static uint32_t fc_status(void)
{
    if (fc.active && !fc.ended && !fc_busy()) {
        if (fc.left) {
            fc.status |= fc.reading ? ST_READ_RDY : ST_WRITE_RDY;
        } else {
            fc.ended = true;
            if (!fc.reading && fc.fail_writes) {
                fc.fail_writes--;
                fc.status |= ST_ERROR | ST_DATA_CRC;
            } else {
                fc.active = false;
                fc.status |= ST_COMPLETE;
            }
        }
    }
    return fc.status;
}

static uint32_t fc_read(uint32_t off, uint32_t width)
{
    (void)width;
    switch (off) {
    case 0x10: case 0x14: case 0x18: case 0x1C:
        return fc.resp[(off - 0x10u) / 4u];
    case 0x20:
        return *fc_data();
    case 0x24:
        return fc_busy() || fc.active ? 1u << 1 : 0;        /* DAT inhibit */
    case 0x2C:
        return 3;                                           /* clock stable */
    case 0x30:
        return fc_status();
    case 0x40:
        return (50u << 8) | (1u << 24);                     /* 50 MHz, 3.3 V */
    default:
        return 0;
    }
}

static void fc_write(uint32_t off, uint32_t width, uint32_t v)
{
    (void)width;
    switch (off) {
    case 0x06:
        fc.blocks = v;
        break;
    case 0x08:
        fc.arg = v;
        break;
    case 0x0E:
        fc_command(v);
        break;
    case 0x20:
        *fc_data() = v;
        break;
    case 0x2F:
        if (v & 5u) {               /* reset of all, or of the data line */
            fc.active = false;
        }
        break;
    case 0x30:
        fc.status &= ~v;
        break;
    default:
        break;
    }
}

static const struct sdhci_test_regs fc_regs = { fc_read, fc_write };
static struct blkdev *dev;
static uint8_t out_buf[8 * 512], in_buf[8 * 512];

static void fc_start(void)
{
    memset(&fc, 0, sizeof(fc));
    for (uint32_t i = 0; i < sizeof(out_buf); i++) {
        out_buf[i] = (uint8_t)(i * 7u + i / 512u);
    }
    memset(in_buf, 0, sizeof(in_buf));
    sdhci_test_regs = &fc_regs;
    dev = sdhci_create("busy_test", SDHCI_TEST_MMIO);
    TEST_ASSERT_NOT_NULL(dev);
    TEST_ASSERT_EQUAL_UINT32(BLOCKS, dev->block_count);
    memset(fc.mem[40], 0x40, 512);  /* what the second user reads */
    fc.violations = 0;
}

static void fc_stop(void)
{
    sdhci_destroy(dev);
    dev = NULL;
}

static int put(uint32_t lba, uint32_t blocks)
{
    return dev->ops->prog(dev, lba, 0, out_buf, blocks * 512u);
}

/* False where the platform runs tasks with interrupts off: no tick to lose. */
static bool ticks_come(void)
{
    const uint32_t t = timer_handler_count;
    timer_busy_wait_us(50000);
    return arch_irqs_enabled() && timer_handler_count - t >= 2u;
}

static void check_prog(uint32_t blocks, uint32_t gap_us, uint32_t end_us)
{
    struct sdhci_stats st;

    fc.gap_us = gap_us;
    fc.end_us = end_us;
    sdhci_reset_stats();
    const uint64_t t0 = timer_get_count();
    const int rc = put(0, blocks);
    const uint32_t us = (uint32_t)((timer_get_count() - t0) * 1000000u / timer_get_frequency());
    fc.gap_us = fc.end_us = 0;
    sdhci_get_stats(&st);
    uart_printf("  %u blocks in %u us: longest wait %u us, interrupts off %u us\n",
                (unsigned)blocks, (unsigned)us, (unsigned)st.max_wait_us,
                (unsigned)st.max_irqs_off_us);
    TEST_ASSERT_EQUAL_INT(BLKDEV_OK, rc);
    TEST_ASSERT_EQUAL_UINT32(0, fc.violations);
    TEST_ASSERT_EQUAL_MEMORY(out_buf, fc.mem, blocks * 512u);
    TEST_ASSERT_TRUE(us >= (blocks - 1u) * gap_us + end_us);
    /* The driver's figure starts a moment after the card's busy time. */
    TEST_ASSERT_TRUE(st.max_wait_us >= (gap_us > end_us ? gap_us : end_us) / 10u * 9u);
}

/* ---- Another task. On the writer's CPU it runs only if a tick preempts
 * the writer. ---- */

static struct {
    volatile bool go, ran, done, stop, stopped;
    volatile uint32_t rounds;
    bool     irqs_off;
    uint32_t lba;
    int      rc;
    uint32_t generation;
} other;

static void count_task(void *arg)
{
    (void)arg;
    while (!other.stop) {
        if (other.go) {
            other.rounds++;
            other.ran = true;
        }
        yield();
    }
    other.stopped = true;
    task_exit();
}

/* Reads once the card has the last block and is busy with it. */
static void read_task(void *arg)
{
    (void)arg;
    while (!other.go) {
        yield();
    }
    const irq_flags_t flags = other.irqs_off ? irq_save() : 0;
    other.ran = true;
    other.rc = dev->ops->read(dev, other.lba, 0, in_buf, 512);
    if (other.irqs_off) {
        irq_restore(flags);
    }
    other.done = true;
    task_exit();
}

static struct task *start_on(void (*fn)(void *), uint32_t cpu)
{
    struct task *t = task_create_with_priority("sd_other", fn, NULL, task_current()->priority);
    if (t) {
        t->cpu_affinity = cpu;
        t->assigned_cpu = cpu;
        other.generation = t->generation;
        scheduler_add_task(t);
    }
    return t;
}

static bool wait_for(volatile bool *flag)
{
    for (int i = 0; i < 3000 && !*flag; i++) {
        sleep_ms(1);
    }
    return *flag;
}

/* The busy time after the last block and between blocks: interrupts stay on, so
 * the tick preempts the writer and another task on its CPU runs. */
static void test_busy_card_keeps_interrupts_on(void)
{
    if (!ticks_come()) {
        TEST_IGNORE_MESSAGE("tasks run with interrupts off here");
    }
    fc_start();
    static const struct { uint32_t blocks, gap, end; } cases[] = {
        { 1, 0, BUSY_US }, { 8, 0, BUSY_US }, { 2, BUSY_US, 0 },
    };
    for (uint32_t i = 0; i < 3; i++) {
        memset(&other, 0, sizeof(other));
        fc.on_end = cases[i].gap ? NULL : &other.go;
        fc.until = &other.ran;
        struct task *t = start_on(count_task, cpu_id());
        TEST_ASSERT_NOT_NULL(t);
        other.go = cases[i].gap != 0;
        check_prog(cases[i].blocks, cases[i].gap, cases[i].end);
        const uint32_t rounds = other.rounds;
        fc.on_end = NULL;
        fc.until = NULL;
        other.stop = true;
        TEST_ASSERT_TRUE(wait_for(&other.stopped));
        uart_printf("  another task on this CPU ran %u rounds\n", (unsigned)rounds);
        TEST_ASSERT_TRUE(rounds > 0);
    }
    fc_stop();
}

static void second_user(uint32_t cpu, bool irqs_off, uint32_t fail, uint32_t blocks)
{
    struct sdhci_stats st;

    memset(&other, 0, sizeof(other));
    memset(in_buf, 0, sizeof(in_buf));
    other.lba = 40;
    other.irqs_off = irqs_off;
    fc.end_us = BUSY_US;
    fc.fail_writes = fail;
    fc.log_stop = 0;
    fc.on_end = &other.go;
    fc.until = &other.ran;
    sdhci_reset_stats();
    TEST_ASSERT_NOT_NULL(start_on(read_task, cpu));
    const int rc = put(0, blocks);
    fc.on_end = NULL;
    fc.until = NULL;
    fc.end_us = 0;
    const bool done = wait_for(&other.done);
    sdhci_get_stats(&st);
    TEST_ASSERT_TRUE(done);
    TEST_ASSERT_EQUAL_INT(fail ? BLKDEV_ERR_IO : BLKDEV_OK, rc);
    TEST_ASSERT_EQUAL_INT(BLKDEV_OK, other.rc);
    TEST_ASSERT_EQUAL_MEMORY(fc.mem[40], in_buf, 512);
    TEST_ASSERT_EQUAL_UINT32(0, fc.violations);
    TEST_ASSERT_EQUAL_UINT32(irqs_off ? 1u : 0u, st.no_sleep_cmds);
    TEST_ASSERT_EQUAL_UINT32(fail && blocks > 1 ? 1u : 0u, fc.log_stop);
}

/* Another user that comes while the card is busy waits for the end of it, on
 * the writer's CPU and on another one. With interrupts off on the writer's
 * CPU, the writer cannot run until that user is through. */
static void test_second_user_during_busy(void)
{
    if (!ticks_come()) {
        TEST_IGNORE_MESSAGE("tasks run with interrupts off here");
    }
    fc_start();
    const uint32_t cpus = cpus_online > 1 ? 2 : 1;
    for (uint32_t c = 0; c < cpus; c++) {
        for (int irqs_off = 0; irqs_off < 2; irqs_off++) {
            STEP(second_user((cpu_id() + c) % cpus_online, irqs_off, 0, 8));
        }
    }
    fc_stop();
}

/* The card reports at the end of the busy time that it did not store the
 * data: the writer gets the error, also when the other user saw it first, and
 * the other user gets its own result. */
static void test_error_after_busy_goes_to_the_writer(void)
{
    if (!ticks_come()) {
        TEST_IGNORE_MESSAGE("tasks run with interrupts off here");
    }
    fc_start();
    const uint32_t cpus = cpus_online > 1 ? 2 : 1;
    for (uint32_t c = 0; c < cpus; c++) {
        for (int irqs_off = 0; irqs_off < 2; irqs_off++) {
            STEP(second_user((cpu_id() + c) % cpus_online, irqs_off, 1, 8));
        }
    }
    STEP(second_user(cpu_id(), false, 1, 1));
    TEST_ASSERT_EQUAL_INT(BLKDEV_OK, put(0, 8));            /* usable again */
    TEST_ASSERT_EQUAL_INT(BLKDEV_OK, dev->ops->sync(dev));
    fc_stop();
}

/* A caller with interrupts off and nobody else, as early in the boot. */
static void test_caller_with_interrupts_off(void)
{
    fc_start();
    fc.end_us = 5000;
    const irq_flags_t flags = irq_save();
    const int w = put(8, 8);
    const int s = dev->ops->sync(dev);
    const int r = dev->ops->read(dev, 8, 0, in_buf, sizeof(in_buf));
    irq_restore(flags);
    TEST_ASSERT_EQUAL_INT(BLKDEV_OK, w);
    TEST_ASSERT_EQUAL_INT(BLKDEV_OK, s);
    TEST_ASSERT_EQUAL_INT(BLKDEV_OK, r);
    TEST_ASSERT_EQUAL_MEMORY(out_buf, in_buf, sizeof(in_buf));
    TEST_ASSERT_EQUAL_UINT32(0, fc.violations);
    fc_stop();
}

/* A card that never gets ready: every call ends, with an error, and the
 * driver works again when the card does. */
static void test_card_stuck_busy(void)
{
    fc_start();
    /* Busy without end after the last block, then CMD12 finds the lines busy. */
    static volatile bool never;
    fc.until = &never;
    fc.end_us = 1;
    uint64_t t0 = timer_get_count();
    const int e = put(0, 8);
    const uint32_t end_ms = (uint32_t)((timer_get_count() - t0) * 1000u / timer_get_frequency());
    fc.until = NULL;
    fc.end_us = 0;

    fc.stuck = true;                /* busy before the command */
    t0 = timer_get_count();
    const int w = put(0, 1);
    const int s = dev->ops->sync(dev);
    const uint32_t ms = (uint32_t)((timer_get_count() - t0) * 1000u / timer_get_frequency());
    fc.stuck = false;
    TEST_ASSERT_EQUAL_INT(BLKDEV_ERR_IO, e);
    TEST_ASSERT_TRUE(end_ms >= 900 && end_ms < 10000);
    TEST_ASSERT_EQUAL_INT(BLKDEV_ERR_IO, w);
    TEST_ASSERT_EQUAL_INT(BLKDEV_ERR_IO, s);
    TEST_ASSERT_TRUE(ms >= 900 && ms < 10000);
    TEST_ASSERT_EQUAL_INT(BLKDEV_OK, put(0, 8));
    TEST_ASSERT_EQUAL_INT(BLKDEV_OK, dev->ops->sync(dev));
    TEST_ASSERT_EQUAL_MEMORY(out_buf, fc.mem, sizeof(out_buf));
    fc_stop();
}

/* sync asks the card until it is ready. Interrupts are on meanwhile. */
static void test_sync_waits_for_the_card(void)
{
    if (!ticks_come()) {
        TEST_IGNORE_MESSAGE("tasks run with interrupts off here");
    }
    fc_start();
    memset(&other, 0, sizeof(other));
    TEST_ASSERT_NOT_NULL(start_on(count_task, cpu_id()));
    fc.until = &other.ran;
    fc_set_busy(BUSY_US);
    const uint64_t until = fc.busy_until;
    other.go = true;
    const int rc = dev->ops->sync(dev);
    fc.until = NULL;
    const bool waited = timer_get_count() >= until;
    const uint32_t rounds = other.rounds;
    other.stop = true;
    TEST_ASSERT_TRUE(wait_for(&other.stopped));
    TEST_ASSERT_EQUAL_INT(BLKDEV_OK, rc);
    TEST_ASSERT_TRUE(waited);
    TEST_ASSERT_TRUE(rounds > 0);
    TEST_ASSERT_EQUAL_UINT32(0, fc.violations);
    fc_stop();
}

static volatile int writer_rc;
static volatile bool writer_done;

static void write_task(void *arg)
{
    (void)arg;
    writer_rc = put(0, 8);
    writer_done = true;
    task_exit();
}

/* The command lives on the writer's stack: it cannot be killed under it. */
static void test_kill_of_a_writer_during_busy(void)
{
    if (!ticks_come() || cpus_online < 2) {
        TEST_IGNORE_MESSAGE("needs two CPUs with ticks");
    }
    fc_start();
    memset(&other, 0, sizeof(other));
    writer_done = false;
    fc.end_us = 200000;
    fc.on_end = &other.go;
    struct task *t = start_on(write_task, (cpu_id() + 1u) % cpus_online);
    TEST_ASSERT_NOT_NULL(t);
    const uint32_t generation = other.generation;
    const bool busy = wait_for(&other.go);
    const int rc = task_kill(t, generation);
    fc.on_end = NULL;
    const bool done = wait_for(&writer_done);
    TEST_ASSERT_TRUE(busy);
    TEST_ASSERT_EQUAL_INT(TASK_KILL_HOLDS_LOCK, rc);
    TEST_ASSERT_TRUE(done);
    TEST_ASSERT_EQUAL_INT(BLKDEV_OK, writer_rc);
    fc_stop();
}

int test_suite_sdhci_busy(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_busy_card_keeps_interrupts_on);
    RUN_TEST(test_second_user_during_busy);
    RUN_TEST(test_error_after_busy_goes_to_the_writer);
    RUN_TEST(test_caller_with_interrupts_off);
    RUN_TEST(test_card_stuck_busy);
    RUN_TEST(test_sync_waits_for_the_card);
    RUN_TEST(test_kill_of_a_writer_during_busy);
    return UNITY_END();
}

#else

int test_suite_sdhci_busy(void)
{
    return 0;
}

#endif
