/**
 * @file test_component.c
 * @brief Component System Tests
 *
 * Validates component registration, lifecycle management, and FFI boundary.
 */

#include "unity.h"
#include "component.h"
#include "uart.h"
#include "pmm.h"
#include "task.h"
#include "sched.h"
#include "test_wait.h"
#include "timer.h"
#include "../include/shell.h"
#include <stdint.h>
#include <stddef.h>

/* ============================================================================
 * Test Helpers
 * ============================================================================ */

/**
 * Clean up all registered components.
 * Call at start of tests that need a clean slate.
 */
static void cleanup_all_components(void)
{
    for (uint32_t i = 0; i < COMPONENT_MAX_COUNT; i++) {
        component_unregister(i);  /* Ignore errors - slot may be empty */
    }
}

/* ============================================================================
 * Registration Tests
 * ============================================================================ */

/**
 * Test basic component registration.
 */
static void test_component_register_basic(void)
{
    cleanup_all_components();
    int idx = component_register("test-svc", "1.0.0", COMPONENT_TYPE_SERVICE, COMPONENT_PRIORITY_NORMAL);
    TEST_ASSERT_GREATER_OR_EQUAL(0, idx);

    /* Verify it shows up in count */
    TEST_ASSERT_EQUAL_UINT32(1, component_count());

    /* Clean up */
    TEST_ASSERT_EQUAL(0, component_unregister((uint32_t)idx));
    TEST_ASSERT_EQUAL_UINT32(0, component_count());
}

/**
 * Test registration of different component types.
 */
static void test_component_register_types(void)
{
    cleanup_all_components();
    int idx_svc = component_register("svc", "1.0", COMPONENT_TYPE_SERVICE, COMPONENT_PRIORITY_NORMAL);
    int idx_drv = component_register("drv", "1.0", COMPONENT_TYPE_DRIVER, COMPONENT_PRIORITY_HIGH);
    int idx_app = component_register("app", "1.0", COMPONENT_TYPE_APPLICATION, COMPONENT_PRIORITY_LOW);

    TEST_ASSERT_GREATER_OR_EQUAL(0, idx_svc);
    TEST_ASSERT_GREATER_OR_EQUAL(0, idx_drv);
    TEST_ASSERT_GREATER_OR_EQUAL(0, idx_app);

    /* All should be different slots */
    TEST_ASSERT_NOT_EQUAL(idx_svc, idx_drv);
    TEST_ASSERT_NOT_EQUAL(idx_drv, idx_app);
    TEST_ASSERT_NOT_EQUAL(idx_svc, idx_app);

    TEST_ASSERT_EQUAL_UINT32(3, component_count());
}

/**
 * Test registration with NULL parameters fails gracefully.
 */
static void test_component_register_null_params(void)
{
    cleanup_all_components();
    int idx = component_register(NULL, "1.0", COMPONENT_TYPE_SERVICE, COMPONENT_PRIORITY_NORMAL);
    TEST_ASSERT_EQUAL(-1, idx);

    idx = component_register("test", NULL, COMPONENT_TYPE_SERVICE, COMPONENT_PRIORITY_NORMAL);
    TEST_ASSERT_EQUAL(-1, idx);

    /* Count should be unchanged */
    TEST_ASSERT_EQUAL_UINT32(0, component_count());
}

/**
 * Test registration with invalid type fails.
 */
static void test_component_register_invalid_type(void)
{
    cleanup_all_components();
    int idx = component_register("test", "1.0", 99, COMPONENT_PRIORITY_NORMAL);
    TEST_ASSERT_EQUAL(-1, idx);
    TEST_ASSERT_EQUAL_UINT32(0, component_count());
}

/**
 * Test slot exhaustion - registering more than MAX_COMPONENTS.
 */
static void test_component_register_exhaustion(void)
{
    cleanup_all_components();
    char name[32];
    int indices[COMPONENT_MAX_COUNT];

    /* Fill all slots */
    for (uint32_t i = 0; i < COMPONENT_MAX_COUNT; i++) {
        uart_snprintf(name, sizeof(name), "comp-%u", i);
        indices[i] = component_register(name, "1.0", COMPONENT_TYPE_SERVICE, COMPONENT_PRIORITY_NORMAL);
        TEST_ASSERT_GREATER_OR_EQUAL_MESSAGE(0, indices[i], "Failed to register component");
    }

    TEST_ASSERT_EQUAL_UINT32(COMPONENT_MAX_COUNT, component_count());

    /* Next registration should fail */
    int overflow = component_register("overflow", "1.0", COMPONENT_TYPE_SERVICE, COMPONENT_PRIORITY_NORMAL);
    TEST_ASSERT_EQUAL(-1, overflow);

    /* Count should still be MAX */
    TEST_ASSERT_EQUAL_UINT32(COMPONENT_MAX_COUNT, component_count());
}

/* ============================================================================
 * Unregistration Tests
 * ============================================================================ */

/**
 * Test basic unregistration.
 */
static void test_component_unregister_basic(void)
{
    cleanup_all_components();
    int idx = component_register("temp", "1.0", COMPONENT_TYPE_SERVICE, COMPONENT_PRIORITY_NORMAL);
    TEST_ASSERT_GREATER_OR_EQUAL(0, idx);
    TEST_ASSERT_EQUAL_UINT32(1, component_count());

    TEST_ASSERT_EQUAL(0, component_unregister((uint32_t)idx));
    TEST_ASSERT_EQUAL_UINT32(0, component_count());
}

/**
 * Test unregistering invalid index fails.
 */
static void test_component_unregister_invalid_index(void)
{
    TEST_ASSERT_EQUAL(-1, component_unregister(COMPONENT_MAX_COUNT + 10));
}

/**
 * Test unregistering empty slot fails.
 */
static void test_component_unregister_empty_slot(void)
{
    cleanup_all_components();
    /* Ensure slot 0 is empty */
    component_unregister(0);

    /* Try to unregister again - should fail */
    TEST_ASSERT_EQUAL(-1, component_unregister(0));
}

/**
 * Test double unregister fails.
 */
static void test_component_unregister_double(void)
{
    cleanup_all_components();
    int idx = component_register("temp", "1.0", COMPONENT_TYPE_SERVICE, COMPONENT_PRIORITY_NORMAL);
    TEST_ASSERT_GREATER_OR_EQUAL(0, idx);

    TEST_ASSERT_EQUAL(0, component_unregister((uint32_t)idx));
    TEST_ASSERT_EQUAL(-1, component_unregister((uint32_t)idx));  /* Second should fail */
}

/* ============================================================================
 * Query Tests
 * ============================================================================ */

/**
 * Test get_info retrieves correct data.
 */
static void test_component_get_info(void)
{
    cleanup_all_components();
    int idx = component_register("my-service", "2.5.1", COMPONENT_TYPE_DRIVER, COMPONENT_PRIORITY_HIGH);
    TEST_ASSERT_GREATER_OR_EQUAL(0, idx);

    component_info_t info;
    TEST_ASSERT_EQUAL(0, component_get_info((uint32_t)idx, &info));

    /* Verify fields */
    TEST_ASSERT_EQUAL_STRING("my-service", (const char *)info.name);
    TEST_ASSERT_EQUAL_STRING("2.5.1", (const char *)info.version);
    TEST_ASSERT_EQUAL_UINT8(COMPONENT_TYPE_DRIVER, info.component_type);
    TEST_ASSERT_EQUAL_UINT8(COMPONENT_PRIORITY_HIGH, info.priority);
    TEST_ASSERT_EQUAL_UINT8(COMPONENT_LOADED, info.state);
    TEST_ASSERT_EQUAL_UINT32(0, info.task_id);  /* No task yet */
}

/**
 * Test the task link: one registration's link ends with it (#1563).
 */
static void test_component_task_link(void)
{
    cleanup_all_components();
    const uint32_t id = 0xFFFF0001u;    /* no real task */
    TEST_ASSERT_EQUAL(-1, component_set_task(0, id));
    TEST_ASSERT_EQUAL(-1, component_set_task(COMPONENT_MAX_COUNT, id));
    int idx = component_register("linked", "1.0", COMPONENT_TYPE_SERVICE, COMPONENT_PRIORITY_NORMAL);
    TEST_ASSERT_GREATER_OR_EQUAL(0, idx);
    TEST_ASSERT_EQUAL(-1, component_find_by_task(0));    /* unlinked is not a match for 0 */

    component_info_t info;
    TEST_ASSERT_EQUAL(0, component_set_task((uint32_t)idx, id));
    TEST_ASSERT_EQUAL(0, component_get_info((uint32_t)idx, &info));
    TEST_ASSERT_EQUAL_UINT32(id, info.task_id);
    TEST_ASSERT_EQUAL(idx, component_find_by_task(id));

    /* The slot's next component does not inherit the link. */
    TEST_ASSERT_EQUAL(0, component_unregister((uint32_t)idx));
    TEST_ASSERT_EQUAL(-1, component_find_by_task(id));
    TEST_ASSERT_EQUAL(idx, component_register("next", "1.0", COMPONENT_TYPE_SERVICE, COMPONENT_PRIORITY_NORMAL));
    TEST_ASSERT_EQUAL(-1, component_find_by_task(id));

    /* The component's exit (UNLOADED) ends it too. */
    TEST_ASSERT_EQUAL(0, component_set_task((uint32_t)idx, id));
    TEST_ASSERT_EQUAL(0, component_transition((uint32_t)idx, id, COMPONENT_UNLOADED));
    TEST_ASSERT_EQUAL(-1, component_find_by_task(id));
    TEST_ASSERT_EQUAL_UINT32(0, component_count());
}

/* Register `name` and walk it to `state` as the task `id`. Returns the index,
 * or -1 if any step was refused. */
static int register_in_state(const char *name, uint32_t id, uint8_t state)
{
    int idx = component_register(name, "1.0", COMPONENT_TYPE_SERVICE, COMPONENT_PRIORITY_NORMAL);
    if (idx < 0 || component_transition((uint32_t)idx, 0, COMPONENT_INITIALIZING) != 0 ||
        component_set_task((uint32_t)idx, id) != 0) {
        return -1;
    }
    if (state != COMPONENT_INITIALIZING &&
        component_transition((uint32_t)idx, id, COMPONENT_RUNNING) != 0) {
        return -1;
    }
    if (state != COMPONENT_INITIALIZING && state != COMPONENT_RUNNING &&
        component_transition((uint32_t)idx, id, state) != 0) {
        return -1;
    }
    return idx;
}

/**
 * Test that a component task's cleanup frees the slot and ends its link
 * whatever state it died in (#1563, #1876), and leaves a replacement that
 * reused the index alone.
 */
static void test_component_task_cleanup_ends_link(void)
{
    static const uint8_t states[] = {
        COMPONENT_INITIALIZING, COMPONENT_RUNNING, COMPONENT_UPDATING,
        COMPONENT_TERMINATING,
    };
    const uint32_t dead = 0xFFFF0001u;    /* no real tasks */
    const uint32_t next = 0xFFFF0002u;
    cleanup_all_components();

    for (uint32_t i = 0; i < sizeof(states); i++) {
        int idx = register_in_state("killed", dead, states[i]);
        TEST_ASSERT_GREATER_OR_EQUAL(0, idx);
        component_test_run_cleanup(idx, dead);
        TEST_ASSERT_TRUE_MESSAGE(component_find_by_task(dead) == -1,
                                 "the registry still names a dead task (#1563)");
        TEST_ASSERT_TRUE_MESSAGE(component_find("killed") == -1,
                                 "a dead task's component is still registered (#1876)");

        TEST_ASSERT_EQUAL(idx, register_in_state("next", next, states[i]));
        component_test_run_cleanup(idx, dead);
        TEST_ASSERT_TRUE_MESSAGE(component_find_by_task(next) == idx,
                                 "an old task's cleanup ended its replacement's link (#1563)");
        TEST_ASSERT_EQUAL(0, component_unregister((uint32_t)idx));
    }
}

/**
 * Test get_info with NULL pointer fails.
 */
static void test_component_get_info_null(void)
{
    cleanup_all_components();
    int idx = component_register("temp", "1.0", COMPONENT_TYPE_SERVICE, COMPONENT_PRIORITY_NORMAL);
    TEST_ASSERT_GREATER_OR_EQUAL(0, idx);

    TEST_ASSERT_EQUAL(-1, component_get_info((uint32_t)idx, NULL));
}

/**
 * Test get_info with invalid index fails.
 */
static void test_component_get_info_invalid_index(void)
{
    component_info_t info;
    TEST_ASSERT_EQUAL(-1, component_get_info(COMPONENT_MAX_COUNT + 10, &info));
}

/**
 * Test get_info on empty slot fails.
 */
static void test_component_get_info_empty_slot(void)
{
    cleanup_all_components();
    component_info_t info;

    TEST_ASSERT_EQUAL(-1, component_get_info(0, &info));
}

/**
 * Test find by name.
 */
static void test_component_find_by_name(void)
{
    cleanup_all_components();
    int idx1 = component_register("alpha", "1.0", COMPONENT_TYPE_SERVICE, COMPONENT_PRIORITY_NORMAL);
    int idx2 = component_register("beta", "1.0", COMPONENT_TYPE_SERVICE, COMPONENT_PRIORITY_NORMAL);
    int idx3 = component_register("gamma", "1.0", COMPONENT_TYPE_SERVICE, COMPONENT_PRIORITY_NORMAL);

    TEST_ASSERT_EQUAL(idx1, component_find("alpha"));
    TEST_ASSERT_EQUAL(idx2, component_find("beta"));
    TEST_ASSERT_EQUAL(idx3, component_find("gamma"));
}

/**
 * Test find non-existent component.
 */
static void test_component_find_not_found(void)
{
    TEST_ASSERT_EQUAL(-1, component_find("nonexistent"));
}

/**
 * Test find with NULL name.
 */
static void test_component_find_null(void)
{
    TEST_ASSERT_EQUAL(-1, component_find(NULL));
}

/* ============================================================================
 * State Transition Tests
 * ============================================================================ */

/**
 * Test state transitions.
 */
static void test_component_state_transitions(void)
{
    cleanup_all_components();
    int idx = component_register("stateful", "1.0", COMPONENT_TYPE_SERVICE, COMPONENT_PRIORITY_NORMAL);
    TEST_ASSERT_GREATER_OR_EQUAL(0, idx);

    component_info_t info;

    /* Initial state should be LOADED */
    TEST_ASSERT_EQUAL(0, component_get_info((uint32_t)idx, &info));
    TEST_ASSERT_EQUAL_UINT8(COMPONENT_LOADED, info.state);

    /* Transition to INITIALIZING */
    TEST_ASSERT_EQUAL(0, component_transition((uint32_t)idx, 0, COMPONENT_INITIALIZING));
    TEST_ASSERT_EQUAL(0, component_get_info((uint32_t)idx, &info));
    TEST_ASSERT_EQUAL_UINT8(COMPONENT_INITIALIZING, info.state);

    /* Transition to RUNNING: not without a task */
    const uint32_t id = 0xFFFF0004u;    /* no real task */
    TEST_ASSERT_EQUAL(COMPONENT_ERR_TRANSITION,
                      component_transition((uint32_t)idx, 0, COMPONENT_RUNNING));
    TEST_ASSERT_EQUAL(0, component_set_task((uint32_t)idx, id));
    TEST_ASSERT_EQUAL(0, component_transition((uint32_t)idx, id, COMPONENT_RUNNING));
    TEST_ASSERT_EQUAL(0, component_get_info((uint32_t)idx, &info));
    TEST_ASSERT_EQUAL_UINT8(COMPONENT_RUNNING, info.state);

    /* Transition to UPDATING */
    TEST_ASSERT_EQUAL(0, component_transition((uint32_t)idx, id, COMPONENT_UPDATING));
    TEST_ASSERT_EQUAL(0, component_get_info((uint32_t)idx, &info));
    TEST_ASSERT_EQUAL_UINT8(COMPONENT_UPDATING, info.state);

    /* Transition to TERMINATING */
    TEST_ASSERT_EQUAL(0, component_transition((uint32_t)idx, id, COMPONENT_TERMINATING));
    TEST_ASSERT_EQUAL(0, component_get_info((uint32_t)idx, &info));
    TEST_ASSERT_EQUAL_UINT8(COMPONENT_TERMINATING, info.state);
}

/**
 * Test that a transition outside the table is refused and changes nothing
 * (#1876). The full table is checked in runtime/src/component/registry.rs.
 */
static void test_component_state_illegal_transition(void)
{
    static const struct {
        uint8_t from;
        uint8_t to;
    } illegal[] = {
        { COMPONENT_RUNNING, COMPONENT_SUSPENDED },     /* reserved state */
        { COMPONENT_RUNNING, COMPONENT_LOADED },
        { COMPONENT_UPDATING, COMPONENT_RUNNING },      /* asked to stop */
        { COMPONENT_TERMINATING, COMPONENT_RUNNING },
        { COMPONENT_TERMINATING, COMPONENT_UPDATING },
    };
    const uint32_t id = 0xFFFF0001u;    /* no real task */
    cleanup_all_components();

    for (uint32_t i = 0; i < sizeof(illegal) / sizeof(illegal[0]); i++) {
        int idx = register_in_state("strict", id, illegal[i].from);
        TEST_ASSERT_GREATER_OR_EQUAL(0, idx);
        TEST_ASSERT_EQUAL(COMPONENT_ERR_TRANSITION,
                          component_transition((uint32_t)idx, id, illegal[i].to));
        component_info_t info;
        TEST_ASSERT_EQUAL(0, component_get_info((uint32_t)idx, &info));
        TEST_ASSERT_EQUAL_UINT8(illegal[i].from, info.state);
        TEST_ASSERT_EQUAL(0, component_unregister((uint32_t)idx));
    }
}

/**
 * Test that a task can't change the state of a component that another task
 * runs: the old task of a swapped component keeps the index its replacement
 * now has (#1174, #1876).
 */
static void test_component_state_owner_only(void)
{
    const uint32_t next = 0xFFFF0002u;    /* no real task */
    cleanup_all_components();
    int idx = register_in_state("owned", next, COMPONENT_RUNNING);
    TEST_ASSERT_GREATER_OR_EQUAL(0, idx);

    /* The calling task, and one that names no task. */
    TEST_ASSERT_EQUAL(COMPONENT_ERR_OWNER,
                      component_set_own_state((uint32_t)idx, COMPONENT_TERMINATING));
    TEST_ASSERT_EQUAL(COMPONENT_ERR_OWNER,
                      component_transition((uint32_t)idx, 0, COMPONENT_UNLOADED));
    TEST_ASSERT_FALSE(component_keep_running((uint32_t)idx));

    component_info_t info;
    TEST_ASSERT_EQUAL(0, component_get_info((uint32_t)idx, &info));
    TEST_ASSERT_EQUAL_UINT8(COMPONENT_RUNNING, info.state);
    TEST_ASSERT_EQUAL_UINT32(next, info.task_id);
    TEST_ASSERT_EQUAL(1, component_is_running((uint32_t)idx, next));
    TEST_ASSERT_EQUAL(0, component_unregister((uint32_t)idx));
}

/**
 * Test invalid state value.
 */
static void test_component_state_invalid(void)
{
    cleanup_all_components();
    int idx = component_register("temp", "1.0", COMPONENT_TYPE_SERVICE, COMPONENT_PRIORITY_NORMAL);
    TEST_ASSERT_GREATER_OR_EQUAL(0, idx);

    TEST_ASSERT_EQUAL(COMPONENT_ERR_TRANSITION, component_transition((uint32_t)idx, 0, 99));
}

/**
 * Test state change on invalid index.
 */
static void test_component_state_invalid_index(void)
{
    TEST_ASSERT_EQUAL(COMPONENT_ERR_NONE,
                      component_transition(COMPONENT_MAX_COUNT + 10, 0, COMPONENT_RUNNING));
    cleanup_all_components();
    TEST_ASSERT_EQUAL(COMPONENT_ERR_NONE, component_transition(0, 0, COMPONENT_INITIALIZING));
}

/* ============================================================================
 * Stop and Hot-Swap Tests (#1174)
 * ============================================================================ */

#if defined(ENABLE_BOOT_TESTS)  /* the component_test_* hooks exist only there */

extern void msg_router_init(void);
extern void msg_router_unsubscribe_all(int component_idx);
extern int msg_router_subscribe(const char *topic_name, int component_idx);
extern int msg_router_subscribe_running(const char *topic_name, int component_idx,
                                        uint32_t task_id);
extern void msg_router_get_subscriptions(int component_idx, char topic_names[][16],
                                         int *count_out, int max_topics);
extern int sensor_monitor_get_alert_count(void);

static int subscription_count(int idx)
{
    char topics[16][16];
    int count = 0;
    msg_router_get_subscriptions(idx, topics, &count, 16);
    return count;
}

/* 0 if no task runs it. */
static uint32_t task_of(int idx)
{
    component_info_t info;
    return component_get_info((uint32_t)idx, &info) == 0 ? info.task_id : 0u;
}

/* Sleeps between looks: test_wait.h yields, and a yield never lets the
 * listener or the sensor monitor (IDLE, on this CPU) run. */
static bool ran(int idx)
{
    for (int ms = 0; idx >= 0 && ms < 3000; ms++) {
        component_info_t info;
        if (component_get_info((uint32_t)idx, &info) == 0 &&
            info.state == COMPONENT_RUNNING) {
            return true;
        }
        task_sleep_ms(1);
    }
    return false;
}

/* A macro, because a failed assert returns from the function it is in. */
#define wait_running(idx) TEST_ASSERT_MESSAGE(ran(idx), "component never ran")

static int export_37(uint8_t *buf, uint32_t max_size)
{
    (void)max_size;
    buf[0] = 37u;
    buf[1] = buf[2] = buf[3] = 0u;
    return 4;
}

static int export_fails(uint8_t *buf, uint32_t max_size)
{
    buf[0] = 41u;
    return (int)max_size + 1;
}

/* Tests: the old task is gone when a hot swap returns, so it can't take the
 * new one's messages on the index they share. */
static void test_hot_swap_ends_the_old_task(void)
{
    cleanup_all_components();
    int idx = component_run("counter");     /* subscribes to nothing itself */
    wait_running(idx);
    const uint32_t old_task = task_of(idx);
    TEST_ASSERT_EQUAL(0, msg_router_subscribe("swapX", idx));
    TEST_ASSERT_EQUAL(0, msg_router_subscribe("swapY", idx));

    int new_idx = component_hot_swap("counter", "listener");
    TEST_ASSERT_GREATER_OR_EQUAL(0, new_idx);
    TEST_ASSERT_MESSAGE(task_get(old_task) == NULL,
                        "the swapped-out component's task still runs (#1174)");
    TEST_ASSERT_EQUAL(-1, component_find("counter"));
    TEST_ASSERT_NOT_EQUAL(0, old_task);
    TEST_ASSERT_NOT_EQUAL(0, task_of(new_idx));
    TEST_ASSERT_NOT_EQUAL(old_task, task_of(new_idx));
    wait_running(new_idx);
    TEST_ASSERT_GREATER_OR_EQUAL(2, subscription_count(new_idx));

    TEST_ASSERT_EQUAL(0, component_stop("listener"));
    TEST_ASSERT_EQUAL(-1, component_find("listener"));
    TEST_ASSERT_EQUAL(0, subscription_count(new_idx));
    TEST_ASSERT_EQUAL(-1, component_stop("listener"));
}

/* Tests: a swap to a component that can't start leaves the old one alone. */
static void test_hot_swap_checks_the_new_one_first(void)
{
    cleanup_all_components();
    int idx = component_run("counter");
    int busy = component_run("listener");
    wait_running(idx);
    wait_running(busy);
    const uint32_t task = task_of(idx);
    TEST_ASSERT_EQUAL(0, msg_router_subscribe("swapX", idx));

    TEST_ASSERT_EQUAL(-1, component_hot_swap("counter", "no_such_component"));
    TEST_ASSERT_EQUAL(-1, component_hot_swap("counter", "listener"));
    TEST_ASSERT_EQUAL(idx, component_find("counter"));
    TEST_ASSERT_EQUAL(1, component_is_running((uint32_t)idx, task));
    TEST_ASSERT_EQUAL(1, subscription_count(idx));

    TEST_ASSERT_EQUAL(0, component_stop("counter"));
    TEST_ASSERT_EQUAL(0, component_stop("listener"));
}

/* Tests: the new one fails to start. Neither runs and nothing is left over. */
static void test_hot_swap_new_one_does_not_start(void)
{
    cleanup_all_components();
    int idx = component_run("counter");
    wait_running(idx);
    const uint32_t old_task = task_of(idx);
    TEST_ASSERT_EQUAL(0, msg_router_subscribe("swapX", idx));

    component_test_fail_next_spawn();
    TEST_ASSERT_EQUAL(-1, component_hot_swap_stateful("counter", "sensor_monitor", export_37));
    TEST_ASSERT_TRUE(task_get(old_task) == NULL);
    TEST_ASSERT_EQUAL(-1, component_find("counter"));
    TEST_ASSERT_EQUAL(-1, component_find("sensor_monitor"));
    TEST_ASSERT_EQUAL(0, subscription_count(idx));

    /* The state saved for the failed start does not reach a later one. */
    wait_running(component_run("sensor_monitor"));
    TEST_ASSERT_EQUAL(0, sensor_monitor_get_alert_count());
    TEST_ASSERT_EQUAL(0, component_stop("sensor_monitor"));
}

/* Tests: swapped state reaches the component it was saved for, whole, and no
 * later start of another that asks for some. */
static void test_hot_swap_state_is_for_its_target(void)
{
    cleanup_all_components();
    wait_running(component_run("sensor_monitor"));
    TEST_ASSERT_EQUAL(0, sensor_monitor_get_alert_count());

    int idx = component_hot_swap_stateful("sensor_monitor", "sensor_monitor", export_37);
    wait_running(idx);
    TEST_ASSERT_EQUAL(37, sensor_monitor_get_alert_count());

    /* The listener never reads it, and the caller is not the target. */
    idx = component_hot_swap_stateful("sensor_monitor", "listener", export_37);
    wait_running(idx);
    uint8_t buf[4];
    TEST_ASSERT_EQUAL_UINT32(0, component_get_swap_state(buf, sizeof(buf)));
    wait_running(component_run("sensor_monitor"));
    TEST_ASSERT_MESSAGE(sensor_monitor_get_alert_count() == 0,
                        "a start got the state of a swap to another component (#1174)");

    /* A failed export is no state, not a failed swap. */
    idx = component_hot_swap_stateful("sensor_monitor", "sensor_monitor", export_fails);
    wait_running(idx);
    TEST_ASSERT_EQUAL(0, sensor_monitor_get_alert_count());

    TEST_ASSERT_EQUAL(0, component_stop("sensor_monitor"));
    TEST_ASSERT_EQUAL(0, component_stop("listener"));
}

/* A component that does not look whether it was asked to stop. */
static volatile bool stuck_release;
static int stuck_idx;
static uint32_t stuck_task;

static void stuck_entry(void *arg)
{
    (void)arg;
    while (!__atomic_load_n(&stuck_release, __ATOMIC_ACQUIRE)) {
        task_sleep_ms(1);
    }
}

static void stuck_cleanup(void *arg)
{
    (void)arg;
    component_test_run_cleanup(stuck_idx, stuck_task);
}

/* Tests: the old one does not stop in time. The new one is not started and
 * the old one is still registered, with the request pending. */
static void test_hot_swap_old_one_does_not_stop(void)
{
    cleanup_all_components();
    stuck_release = false;
    struct task *t = task_create("stuck_comp", stuck_entry, NULL);
    TEST_ASSERT_NOT_NULL(t);
    stuck_task = t->id;
    stuck_idx = register_in_state("stuck", stuck_task, COMPONENT_RUNNING);
    task_set_cleanup(t, stuck_cleanup, NULL);
    scheduler_add_task(t);
    TEST_ASSERT_GREATER_OR_EQUAL(0, stuck_idx);
    TEST_ASSERT_EQUAL(0, msg_router_subscribe("swapX", stuck_idx));

    component_test_set_stop_timeout_ms(50u);
    int swapped = component_hot_swap("stuck", "listener");
    component_test_set_stop_timeout_ms(0u);
    component_info_t info;
    int found = component_get_info((uint32_t)stuck_idx, &info);
    int listener = component_find("listener");
    int subs = subscription_count(stuck_idx);
    __atomic_store_n(&stuck_release, true, __ATOMIC_RELEASE);

    TEST_ASSERT_EQUAL(-1, swapped);
    TEST_ASSERT_MESSAGE(listener == -1, "the new one was started beside the old one");
    TEST_ASSERT_EQUAL(0, found);
    TEST_ASSERT_EQUAL_UINT8(COMPONENT_UPDATING, info.state);
    TEST_ASSERT_EQUAL_UINT32(stuck_task, info.task_id);
    TEST_ASSERT_EQUAL(1, subs);

    /* The request stays, so asking again waits for the same end. */
    int again = component_stop("stuck");
    TEST_ASSERT_TRUE(again == 0 || again == -1);    /* -1: gone already */
    TEST_ASSERT_EQUAL(-1, component_find("stuck"));
    TEST_ASSERT_EQUAL(0, subscription_count(stuck_idx));
}

/* Tests: an entry without a task is stale, whether it was only registered or
 * its start was killed before it had one. A start replaces it, a stop removes
 * it. */
static void test_component_entry_without_task_is_stale(void)
{
    static const uint8_t states[] = { COMPONENT_LOADED, COMPONENT_INITIALIZING };
    for (uint32_t i = 0; i < sizeof(states); i++) {
        cleanup_all_components();
        for (uint32_t start = 0; start < 2u; start++) {
            int idx = component_register("counter", "1.0", COMPONENT_TYPE_SERVICE,
                                         COMPONENT_PRIORITY_NORMAL);
            TEST_ASSERT_GREATER_OR_EQUAL(0, idx);
            if (states[i] != COMPONENT_LOADED) {
                TEST_ASSERT_EQUAL(0, component_transition((uint32_t)idx, 0, states[i]));
            }
            if (start != 0u) {
                wait_running(component_spawn("counter"));
                TEST_ASSERT_EQUAL_UINT32(1, component_count());
            }
            TEST_ASSERT_EQUAL(0, component_stop("counter"));
            TEST_ASSERT_EQUAL_UINT32(0, component_count());
        }
    }
}

/* Tests: the new one's own start-up fails after its task was created. That is
 * a failed swap, not a success with subscriptions on a free index. */
static void test_hot_swap_new_one_fails_to_initialize(void)
{
    enum { FILLER = 90 };   /* a subscriber outside the registry */
    cleanup_all_components();
    msg_router_init();
    int idx = component_run("counter");
    wait_running(idx);

    /* Every topic is taken, so the listener can't subscribe to "events". */
    int filled = 0;
    for (char c = 'a'; c < 'a' + 16; c++) {
        char topic[] = { 'f', 'i', 'l', 'l', c, '\0' };
        filled += msg_router_subscribe(topic, FILLER) == 0;
    }
    bool saved = msg_router_subscribe("filla", idx) == 0;

    int swapped = component_hot_swap("counter", "listener");
    int counter = component_find("counter");
    int listener = component_find("listener");
    int subs = subscription_count(idx);
    msg_router_init();

    TEST_ASSERT_EQUAL(16, filled);
    TEST_ASSERT_TRUE(saved);
    TEST_ASSERT_MESSAGE(swapped == -1, "a swap to a component that failed to start succeeded");
    TEST_ASSERT_EQUAL(-1, counter);
    TEST_ASSERT_EQUAL(-1, listener);
    TEST_ASSERT_EQUAL(0, subs);
}

/* A start by another task in the middle of a swap: after the old component
 * has ended and its state is saved, before the new one is started. */
static volatile uint32_t rival_done;
static volatile int rival_idx;
static struct task *rival;

static void rival_entry(void *arg)
{
    (void)arg;
    rival_idx = component_run("sensor_monitor");
    __atomic_store_n(&rival_done, 1u, __ATOMIC_RELEASE);
}

static void start_rival(void)
{
    rival = task_create("comp_rival", rival_entry, NULL);
    if (rival) {
        scheduler_add_task(rival);
        task_sleep_ms(50);      /* long enough for it to start one */
    }
}

/* Tests: starts, stops and swaps take turns, so the rival neither gets the
 * entry nor the state of the swap (#1174). */
static void test_hot_swap_excludes_another_start(void)
{
    cleanup_all_components();
    wait_running(component_run("sensor_monitor"));
    rival_done = 0;
    rival_idx = 99;
    rival = NULL;
    component_test_swap_hook = start_rival;
    int idx = component_hot_swap_stateful("sensor_monitor", "sensor_monitor", export_37);
    component_test_swap_hook = NULL;

    TEST_ASSERT_NOT_NULL(rival);
    TEST_ASSERT_TRUE(test_wait_u32_nonzero("rival start", &rival_done, TEST_WAIT_S(5)) >= 0);
    TEST_ASSERT_MESSAGE(idx >= 0, "another start got in the middle of the swap");
    TEST_ASSERT_EQUAL(-1, rival_idx);
    TEST_ASSERT_EQUAL(37, sensor_monitor_get_alert_count());
    TEST_ASSERT_EQUAL_UINT32(1, component_count());
    TEST_ASSERT_EQUAL(0, component_stop("sensor_monitor"));
}

/* The first half of what the cleanup of a killed task does, when a swap has
 * just seen the new component run. */
static void replay_during_cleanup(int new_idx)
{
    (void)component_transition((uint32_t)new_idx, task_of(new_idx), COMPONENT_TERMINATING);
    msg_router_unsubscribe_all(new_idx);
}

/* Tests: the new one is killed while the swap subscribes it to the saved
 * topics. The swap fails and no subscription stays on the free index. */
static void test_hot_swap_new_one_ends_during_replay(void)
{
    cleanup_all_components();
    int idx = component_run("counter");
    wait_running(idx);
    TEST_ASSERT_EQUAL(0, msg_router_subscribe("swapX", idx));

    component_test_replay_hook = replay_during_cleanup;
    int swapped = component_hot_swap("counter", "listener");
    component_test_replay_hook = NULL;

    TEST_ASSERT_MESSAGE(swapped == -1, "a swap to a component that is ending succeeded");
    TEST_ASSERT_EQUAL(-1, component_find("listener"));
    TEST_ASSERT_EQUAL(0, subscription_count(idx));
}

/* Tests: `component unregister` can't get between a start's look at the
 * registry and its task: it waits for the claim that the start holds. */
static volatile int unregister_rc;
static volatile uint32_t unregister_done;

static void unregister_entry(void *arg)
{
    (void)arg;
    unregister_rc = shell_execute("component unregister 0");
    __atomic_store_n(&unregister_done, 1u, __ATOMIC_RELEASE);
}

static void test_component_unregister_waits_for_its_turn(void)
{
    cleanup_all_components();
    TEST_ASSERT_EQUAL(0, component_register("idle", "1.0", COMPONENT_TYPE_SERVICE,
                                            COMPONENT_PRIORITY_NORMAL));
    unregister_done = 0;
    unregister_rc = 99;
    struct task *t = task_create("comp_unreg", unregister_entry, NULL);
    TEST_ASSERT_NOT_NULL(t);
    bool claimed = component_op_claim();
    scheduler_add_task(t);
    task_sleep_ms(50);
    int found = component_find("idle");
    int linked = component_set_task(0, 0xFFFF0003u);    /* no real task */
    component_op_release();

    TEST_ASSERT_TRUE(claimed);
    TEST_ASSERT_TRUE(test_wait_u32_nonzero("unregister", &unregister_done, TEST_WAIT_S(5)) >= 0);
    TEST_ASSERT_MESSAGE(found == 0, "an entry was unregistered under a start");
    TEST_ASSERT_EQUAL(0, linked);
    TEST_ASSERT_EQUAL(-1, unregister_rc);
    TEST_ASSERT_EQUAL(0, component_find("idle"));
    cleanup_all_components();
}

/* Tests: a task killed in the middle of a swap does not keep the others out,
 * and the state it saved does not reach the next start. */
static volatile uint32_t swap_parked;

static void park_swap(void)
{
    __atomic_store_n(&swap_parked, 1u, __ATOMIC_RELEASE);
    for (;;) {
        task_sleep_ms(10);
    }
}

static void swapper_entry(void *arg)
{
    (void)arg;
    (void)component_hot_swap_stateful("counter", "sensor_monitor", export_37);
}

static void test_component_ops_survive_a_killed_swap(void)
{
    cleanup_all_components();
    wait_running(component_run("counter"));
    swap_parked = 0;
    component_test_swap_hook = park_swap;
    struct task *t = task_create("comp_swapper", swapper_entry, NULL);
    TEST_ASSERT_NOT_NULL(t);
    const uint32_t gen = t->generation;
    scheduler_add_task(t);
    bool parked = test_wait_u32_nonzero("swap parked", &swap_parked, TEST_WAIT_S(5)) >= 0;
    component_test_swap_hook = NULL;
    int killed = task_kill(t, gen);

    TEST_ASSERT_TRUE(parked);
    TEST_ASSERT_EQUAL(TASK_KILL_OK, killed);
    TEST_ASSERT_EQUAL(-1, component_find("counter"));
    wait_running(component_run("sensor_monitor"));
    TEST_ASSERT_MESSAGE(sensor_monitor_get_alert_count() == 0,
                        "a start got the state of a killed swap");
    TEST_ASSERT_EQUAL(0, component_stop("sensor_monitor"));
}

/* Tests: a task killed in the middle of a start, once the entry names the new
 * task, still queues that task. Else the entry could never be stopped. */
static volatile uint32_t link_reached;
static volatile uint32_t link_saw_kill;

static void link_until_killed(void)
{
    __atomic_store_n(&link_reached, 1u, __ATOMIC_RELEASE);
    for (int ms = 0; ms < 2000 && !link_saw_kill; ms++) {
        link_saw_kill = task_current()->state == TASK_TERMINATED;
        timer_busy_wait_us(1000);
    }
    timer_busy_wait_us(30000);      /* some ticks, which could switch it out */
}

static void starter_entry(void *arg)
{
    (void)arg;
    (void)component_run("counter");
}

static void test_component_start_killed_before_queueing(void)
{
    cleanup_all_components();
    link_reached = 0;
    link_saw_kill = 0;
    struct task *t = task_create("comp_starter", starter_entry, NULL);
    TEST_ASSERT_NOT_NULL(t);
    const uint32_t gen = t->generation;
    t->cpu_affinity = 1;
    component_test_link_hook = link_until_killed;
    scheduler_add_task(t);
    bool reached = test_wait_u32_nonzero("start linked", &link_reached, TEST_WAIT_S(5)) >= 0;
    component_test_link_hook = NULL;
    int killed = task_kill(t, gen);

    TEST_ASSERT_TRUE(reached);
    TEST_ASSERT_EQUAL(TASK_KILL_OK, killed);
    wait_running(component_find("counter"));
    TEST_ASSERT_TRUE(link_saw_kill != 0u);
    TEST_ASSERT_EQUAL(0, component_stop("counter"));
    TEST_ASSERT_EQUAL_UINT32(0, component_count());
}

/* Tests: a second entry of a live component's name, in a lower slot, would be
 * the one that stops and swaps find. */
static void test_component_name_in_use_is_refused(void)
{
    cleanup_all_components();
    int low = component_register("low", "1.0", COMPONENT_TYPE_SERVICE, COMPONENT_PRIORITY_NORMAL);
    int idx = component_run("counter");
    wait_running(idx);
    TEST_ASSERT_LESS_THAN(idx, low);
    TEST_ASSERT_EQUAL(0, component_unregister((uint32_t)low));

    TEST_ASSERT_EQUAL(-1, component_register("counter", "1.0", COMPONENT_TYPE_SERVICE,
                                             COMPONENT_PRIORITY_NORMAL));
    TEST_ASSERT_EQUAL(idx, component_find("counter"));
    TEST_ASSERT_EQUAL(0, component_stop("counter"));
    TEST_ASSERT_EQUAL_UINT32(0, component_count());
}

/* Tests: a hot swap can't subscribe a component that is on its way out, or an
 * index that another task's component has now (#1876). */
static void test_subscribe_running_needs_the_running_task(void)
{
    cleanup_all_components();
    msg_router_init();
    const uint32_t id = 0xFFFF0005u;    /* no real task */
    int idx = register_in_state("leaving", id, COMPONENT_RUNNING);
    TEST_ASSERT_GREATER_OR_EQUAL(0, idx);
    TEST_ASSERT_EQUAL(0, msg_router_subscribe_running("swapX", idx, id));
    TEST_ASSERT_EQUAL(0, msg_router_subscribe_running("swap/*", idx, id));
    TEST_ASSERT_EQUAL(-1, msg_router_subscribe_running("swapY", idx, id + 1u));
    msg_router_unsubscribe_all(idx);

    TEST_ASSERT_EQUAL(0, component_transition((uint32_t)idx, id, COMPONENT_TERMINATING));
    TEST_ASSERT_EQUAL(-1, msg_router_subscribe_running("swapX", idx, id));
    TEST_ASSERT_EQUAL(-1, msg_router_subscribe_running("swap/*", idx, id));
    TEST_ASSERT_EQUAL(-1, msg_router_subscribe_running("swapX", -1, id));
    TEST_ASSERT_EQUAL(0, subscription_count(idx));
    cleanup_all_components();
}

#endif /* ENABLE_BOOT_TESTS */

/* ============================================================================
 * Slot Reuse Tests
 * ============================================================================ */

/**
 * Test that unregistered slots can be reused.
 */
static void test_component_slot_reuse(void)
{
    cleanup_all_components();
    /* Register and unregister */
    int idx1 = component_register("first", "1.0", COMPONENT_TYPE_SERVICE, COMPONENT_PRIORITY_NORMAL);
    TEST_ASSERT_GREATER_OR_EQUAL(0, idx1);
    TEST_ASSERT_EQUAL(0, component_unregister((uint32_t)idx1));

    /* Register again - should reuse the same slot */
    int idx2 = component_register("second", "1.0", COMPONENT_TYPE_SERVICE, COMPONENT_PRIORITY_NORMAL);
    TEST_ASSERT_GREATER_OR_EQUAL(0, idx2);

    /* The slot should be reused (typically same index) */
    TEST_ASSERT_EQUAL_UINT32(1, component_count());

    /* Verify it's the new component */
    component_info_t info;
    TEST_ASSERT_EQUAL(0, component_get_info((uint32_t)idx2, &info));
    TEST_ASSERT_EQUAL_STRING("second", (const char *)info.name);
}

/* ============================================================================
 * Cleanup Context Lifecycle (IPC-C4 regression)
 *
 * component_start() allocates a per-task cleanup context via pmm_alloc_page()
 * and attaches it with task_set_cleanup(). component_task_cleanup() must free
 * the page when the task exits. These tests exercise the same pattern with
 * a spy callback to verify the contract holds, guarding against re-introduction
 * of the old shared static array.
 * ============================================================================ */

static volatile uint32_t c4_observed_value;
static volatile void *c4_observed_ctx_ptr;

static void c4_cleanup_spy(void *arg)
{
    uint32_t *ctx = (uint32_t *)arg;
    c4_observed_ctx_ptr = arg;
    c4_observed_value = *ctx;
    pmm_free_page(ctx);
}

static void c4_exit_immediately(void *arg)
{
    (void)arg;
    /* Returning hands off to task_entry_trampoline which calls task_exit(). */
}

/*
 * Verify that a heap-allocated ctx reaches the cleanup callback with its
 * payload intact and that the page is released back to the PMM afterward.
 * If the old static-array pattern were reintroduced, the page-free check
 * would still pass trivially (no allocation happened), so see the
 * multi-task test below for unique-pointer coverage.
 */
/* True once the free-page count is above the count held before the task
 * ran, so the ctx page is back. */
static bool c4_pages_back(void *ctx)
{
    return pmm_get_free_pages() >= *(size_t *)ctx + 1;
}

static long long c4_free_pages(void *ctx)
{
    (void)ctx;
    return (long long)pmm_get_free_pages();
}

static void test_component_cleanup_ctx_payload_preserved(void)
{
    c4_observed_value = 0;
    c4_observed_ctx_ptr = NULL;

    uint32_t *ctx = (uint32_t *)pmm_alloc_page();
    TEST_ASSERT_NOT_NULL(ctx);
    *ctx = 0xDEADBEEFu;

    size_t free_held = pmm_get_free_pages();

    struct task *t = task_create("c4_payload", c4_exit_immediately, NULL);
    TEST_ASSERT_NOT_NULL(t);
    task_set_cleanup(t, c4_cleanup_spy, ctx);
    scheduler_add_task_to_cpu(t, 0);

    /* Wall-clock bound (#1205): the same wait as the multi-task test below,
     * where a yield on CPU 0 can run other work for 1.16 to 5.3 ms (C1 run
     * 2), so the old 500-yield bound lasted at least 0.58 s with the NC
     * axis; 1 s, rounded up. */
    TEST_ASSERT_MESSAGE(test_wait_u32_nonzero("c4_payload",
                                              &c4_observed_value,
                                              TEST_WAIT_S(1)) >= 0,
                        "c4 cleanup callback never fired");
    TEST_ASSERT_EQUAL_UINT32(0xDEADBEEFu, c4_observed_value);
    TEST_ASSERT_EQUAL_PTR(ctx, (void *)c4_observed_ctx_ptr);

    /* The ctx page should return to the pool; the spy sets the value just
     * before freeing it, so wait for the count instead of a fixed number of
     * yields (the old 4 yields). A conservative >= check tolerates unrelated
     * test-harness allocations that may happen concurrently. */
    TEST_ASSERT_MESSAGE(test_wait_until_v("c4_payload_page", c4_pages_back,
                                          c4_free_pages, &free_held,
                                          TEST_WAIT_S(1)) >= 0,
        "cleanup did not free the per-task ctx page");
}

/*
 * Verify each task gets its OWN ctx pointer — i.e. no shared static array
 * is being reused across tasks. This is the core regression that IPC-C4
 * guards against: under the old pattern, task A and task B could both
 * receive &cleanup_ctxs[same_slot] and fire each other's cleanup.
 */
#define C4_MULTI_N 3
static volatile void *c4_multi_ptrs[C4_MULTI_N];
static volatile uint32_t c4_multi_values[C4_MULTI_N];
static volatile int c4_multi_done;

static void c4_multi_spy(void *arg)
{
    uint32_t *ctx = (uint32_t *)arg;
    int slot = (int)(*ctx & 0xFF);  /* low byte encodes which task */
    c4_multi_ptrs[slot] = arg;
    c4_multi_values[slot] = *ctx;
    pmm_free_page(ctx);
    __atomic_fetch_add(&c4_multi_done, 1, __ATOMIC_RELEASE);
}

static void test_component_cleanup_ctx_is_per_task(void)
{
    c4_multi_done = 0;
    for (int i = 0; i < C4_MULTI_N; i++) {
        c4_multi_ptrs[i] = NULL;
        c4_multi_values[i] = 0;
    }

    /* Start N tasks, each with a distinct heap-allocated ctx whose
     * contents encode the slot index. */
    for (int i = 0; i < C4_MULTI_N; i++) {
        uint32_t *ctx = (uint32_t *)pmm_alloc_page();
        TEST_ASSERT_NOT_NULL(ctx);
        *ctx = 0x1000u | (uint32_t)i;

        struct task *t = task_create("c4_multi", c4_exit_immediately, NULL);
        TEST_ASSERT_NOT_NULL(t);
        task_set_cleanup(t, c4_multi_spy, ctx);
        scheduler_add_task_to_cpu(t, 0);
    }

    /* Wait for all cleanups to fire, bounded by wall clock (#1205). The
     * old bound was 1,000 yields. On Pi 5 with the NC axis a yield in this
     * loop lasted 1.16 to 5.3 ms, because it ran another CPU-0 task, so
     * 1,000 of them lasted at least 1.16 s; the bare cost of 2.3 us per
     * yield (2.3 ms for 1,000) is below the 3.5 to 10.6 ms the cleanups
     * took on both kernels, so it is not the NC equivalent (C1 run 2).
     * 2 s, rounded up. */
    long long c4_us = test_wait_int_at_least("c4_multi", &c4_multi_done,
                                             C4_MULTI_N, TEST_WAIT_S(2));
    uart_printf("[test_wait] c4_multi: cleanups after %lld us (bound 2000000 us)\n",
                c4_us);
    TEST_ASSERT_MESSAGE(c4_us >= 0, "not all c4 cleanups fired");

    /* Each slot must have been touched exactly once with its own encoded
     * value — proving each task carried its own ctx. */
    for (int i = 0; i < C4_MULTI_N; i++) {
        TEST_ASSERT_EQUAL_UINT32(0x1000u | (uint32_t)i, c4_multi_values[i]);
        TEST_ASSERT_NOT_NULL((void *)c4_multi_ptrs[i]);
    }

    /* All ctx pointers must be distinct. */
    for (int i = 0; i < C4_MULTI_N; i++) {
        for (int j = i + 1; j < C4_MULTI_N; j++) {
            TEST_ASSERT_MESSAGE(c4_multi_ptrs[i] != c4_multi_ptrs[j],
                "per-task ctx pointers collided — static array regression?");
        }
    }
}

/* ============================================================================
 * Helper Function Tests
 * ============================================================================ */

/**
 * Test state name helper.
 */
static void test_component_state_name(void)
{
    TEST_ASSERT_EQUAL_STRING("loaded", component_state_name(COMPONENT_LOADED));
    TEST_ASSERT_EQUAL_STRING("initializing", component_state_name(COMPONENT_INITIALIZING));
    TEST_ASSERT_EQUAL_STRING("running", component_state_name(COMPONENT_RUNNING));
    TEST_ASSERT_EQUAL_STRING("suspended", component_state_name(COMPONENT_SUSPENDED));
    TEST_ASSERT_EQUAL_STRING("updating", component_state_name(COMPONENT_UPDATING));
    TEST_ASSERT_EQUAL_STRING("terminating", component_state_name(COMPONENT_TERMINATING));
    TEST_ASSERT_EQUAL_STRING("unloaded", component_state_name(COMPONENT_UNLOADED));
    TEST_ASSERT_EQUAL_STRING("unknown", component_state_name(99));
}

/**
 * Test type name helper.
 */
static void test_component_type_name(void)
{
    TEST_ASSERT_EQUAL_STRING("service", component_type_name(COMPONENT_TYPE_SERVICE));
    TEST_ASSERT_EQUAL_STRING("driver", component_type_name(COMPONENT_TYPE_DRIVER));
    TEST_ASSERT_EQUAL_STRING("application", component_type_name(COMPONENT_TYPE_APPLICATION));
    TEST_ASSERT_EQUAL_STRING("unknown", component_type_name(99));
}

/* ============================================================================
 * Test Runner
 * ============================================================================ */

/**
 * Run all component system tests.
 * Returns number of failures.
 */
int test_suite_component(void)
{
    UnityBegin("Component Tests");

    /* Registration tests */
    RUN_TEST(test_component_register_basic);
    RUN_TEST(test_component_register_types);
    RUN_TEST(test_component_register_null_params);
    RUN_TEST(test_component_register_invalid_type);
    RUN_TEST(test_component_register_exhaustion);

    /* Unregistration tests */
    RUN_TEST(test_component_unregister_basic);
    RUN_TEST(test_component_unregister_invalid_index);
    RUN_TEST(test_component_unregister_empty_slot);
    RUN_TEST(test_component_unregister_double);

    /* Query tests */
    RUN_TEST(test_component_get_info);
    RUN_TEST(test_component_task_link);
    RUN_TEST(test_component_task_cleanup_ends_link);
    RUN_TEST(test_component_get_info_null);
    RUN_TEST(test_component_get_info_invalid_index);
    RUN_TEST(test_component_get_info_empty_slot);
    RUN_TEST(test_component_find_by_name);
    RUN_TEST(test_component_find_not_found);
    RUN_TEST(test_component_find_null);

    /* State transition tests */
    RUN_TEST(test_component_state_transitions);
    RUN_TEST(test_component_state_invalid);
    RUN_TEST(test_component_state_invalid_index);
    RUN_TEST(test_component_state_illegal_transition);
    RUN_TEST(test_component_state_owner_only);

#if defined(ENABLE_BOOT_TESTS)
    /* Stop and hot swap */
    RUN_TEST(test_component_entry_without_task_is_stale);
    RUN_TEST(test_hot_swap_new_one_fails_to_initialize);
    RUN_TEST(test_hot_swap_excludes_another_start);
    RUN_TEST(test_hot_swap_new_one_ends_during_replay);
    RUN_TEST(test_component_unregister_waits_for_its_turn);
    RUN_TEST(test_component_ops_survive_a_killed_swap);
    RUN_TEST(test_component_start_killed_before_queueing);
    RUN_TEST(test_component_name_in_use_is_refused);
    RUN_TEST(test_subscribe_running_needs_the_running_task);
    RUN_TEST(test_hot_swap_ends_the_old_task);
    RUN_TEST(test_hot_swap_checks_the_new_one_first);
    RUN_TEST(test_hot_swap_new_one_does_not_start);
    RUN_TEST(test_hot_swap_state_is_for_its_target);
    RUN_TEST(test_hot_swap_old_one_does_not_stop);
#endif

    /* Slot reuse tests */
    RUN_TEST(test_component_slot_reuse);

    /* Cleanup ctx lifecycle (IPC-C4 regression) */
    RUN_TEST(test_component_cleanup_ctx_payload_preserved);
    RUN_TEST(test_component_cleanup_ctx_is_per_task);

    /* Helper function tests */
    RUN_TEST(test_component_state_name);
    RUN_TEST(test_component_type_name);

    int failures = UnityEnd();

    if (failures == 0) {
        uart_puts("[INFO] Component tests passed\n");
    } else {
        uart_printf("[FAIL] Component tests: %d failures\n", failures);
    }

    return failures;
}
