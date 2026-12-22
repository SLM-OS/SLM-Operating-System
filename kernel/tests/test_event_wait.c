/*
 * test_event_wait.c - event_wait() on the real registers (#1543).
 *
 * QEMU's WFE does not sleep, so this checks the CNTKCTL_EL1 side only; the
 * order of the instructions is tested by host-tools/event-wait.
 */

#include "unity.h"
#include "../include/event_wait.h"
#include "../include/spinlock.h"
#include "../include/timer.h"

/* From a CPU whose event stream is off: the wait returns, the stream is on
 * at the bit for this counter's rate, and the EL0 access bits are kept. */
static void test_event_wait_turns_the_stream_on(void)
{
    irq_flags_t flags = irq_save();     /* stay on this CPU */
    uint64_t before = ew_ctl_read();
    uint64_t off = before & ~CNTKCTL_EVENT_FIELDS;
    ew_ctl_write(off);
    uint64_t off_seen = ew_ctl_read();
    event_wait(20u);
    uint64_t on = ew_ctl_read();
    event_wait(20u);
    uint64_t again = ew_ctl_read();
    ew_ctl_write(before);
    irq_restore(flags);

    TEST_ASSERT_TRUE(off_seen == off);
    TEST_ASSERT_TRUE(on == event_wait_ctl(off, event_wait_evnti(timer_get_frequency(), 20u)));
    TEST_ASSERT_TRUE((on & CNTKCTL_EVNTEN) != 0u);
    TEST_ASSERT_TRUE((on & ~CNTKCTL_EVENT_FIELDS) == off);
    TEST_ASSERT_TRUE(again == on);
}

int test_suite_event_wait(void)
{
    UnityBegin("test_event_wait.c");
    RUN_TEST(test_event_wait_turns_the_stream_on);
    return UnityEnd();
}
