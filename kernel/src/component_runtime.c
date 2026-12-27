/*
 * component_runtime.c - Component execution and built-in components
 *
 * Bridges the component registry (Rust) to the kernel task system (C).
 * Provides built-in component entry points and the `component run` command.
 *
 * A component becomes executable by:
 *   1. Registering metadata in the component registry
 *   2. Looking up a built-in entry point by name
 *   3. Creating a kernel task with that entry point
 *   4. Linking the task ID back to the component
 *   5. When the task exits, the component state is set to Unloaded
 *
 * States and their owner: component_transition() (component.h). A stop or a
 * hot swap asks the task to end and waits until it has (component_stop()).
 */

#include "component.h"
#include "kill_defer.h"
#include "model_preload.h"
#include "task.h"
#include "sched.h"
#include "slm_ffi.h"
/* IPC used by message router (M7); echo service uses simple mailbox */
#include "uart.h"
#include "debug.h"
#include "arch.h"
#include "timer.h"
#include "pmm.h"
#include "spinlock.h"
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

/* Hardware-counter timeout helper.
 * pit_ticks is a global that every CPU's tick bumps, so on ARM it is not
 * wall time (and before #1047 it didn't advance at all while Pi 5 tasks
 * ran, since they were IRQ-masked). Use timer_get_count(), which reads
 * the always-running hardware counter.
 *
 * Timeout values by component:
 *   echo_service:    60s — waits for user-initiated messages via shell
 *   listener:        30s — demo scenario, exits after inactivity
 *   sensor_monitor:  30s — demo scenario, resets on each received message
 *   digit_classifier:30s — demo scenario, resets on each inference
 *   echo send:        5s — shell command round-trip, should be near-instant */
static inline uint64_t hw_timeout_start(void) {
    return timer_get_count();
}
static inline int hw_timeout_expired(uint64_t start, uint32_t seconds) {
    uint64_t freq = timer_get_frequency();
    return (timer_get_count() - start) >= (freq * seconds);
}

/* ============================================================================
 * Component Task Cleanup
 *
 * When a component's task exits, update the component state to Unloaded.
 * ============================================================================ */

struct component_task_ctx {
    int component_idx;
    uint32_t task_id;
};

/* The token (kill_defer.h) of the task that serves the echo mailbox, 0 for
 * none. The task clears it when it stops listening; a killed one is told by
 * its token (#1871). */
static uint64_t echo_task;

static bool echo_serves(uint64_t token)
{
    return token != 0u && __atomic_load_n(&echo_task, __ATOMIC_ACQUIRE) == token &&
           !kill_defer_task_gone(token);
}

/* The echo task `self` stops listening. Leaves a later one's mark alone. */
static void echo_stop_serving(uint64_t self)
{
    __atomic_compare_exchange_n(&echo_task, &self, 0u, false, __ATOMIC_RELEASE,
                                __ATOMIC_RELAXED);
}

extern void msg_router_unsubscribe_all(int component_idx);

/*
 * Cleanup callback invoked by task_destroy() when a component task exits,
 * whether it returned or was killed. The ctx is heap-allocated per task (one
 * page) in component_spawn_builtin(): it names this task, so a task whose
 * slot was unregistered and reused leaves the new component alone.
 *
 * Until this runs the registry entry names the task, which is what makes a
 * start refuse a component that is still starting or stopping (#1164 review
 * W3). The unload frees the slot whatever state the task died in (#1563,
 * #1876), and in one step with the owner check, so nothing can take the slot
 * in between. The subscriptions go first: once the slot is free they could be
 * the next component's. TERMINATING goes before both, for a killed task:
 * from then on msg_router_subscribe_running() refuses it, so a hot swap can't
 * add a subscription after the unsubscribe.
 */
static void component_task_cleanup(void *arg)
{
    struct component_task_ctx *ctx = (struct component_task_ctx *)arg;
    if (!ctx) return;

    if (component_find_by_task(ctx->task_id) == ctx->component_idx) {
        (void)component_transition((uint32_t)ctx->component_idx, ctx->task_id,
                                   COMPONENT_TERMINATING);
        msg_router_unsubscribe_all(ctx->component_idx);
        (void)component_transition((uint32_t)ctx->component_idx, ctx->task_id,
                                   COMPONENT_UNLOADED);
    }
    DEBUG_PRINT("Component %d task exited", ctx->component_idx);

    pmm_free_page(ctx);
}

int component_set_own_state(uint32_t index, uint8_t state)
{
    return component_transition(index, task_current()->id, state);
}

bool component_keep_running(uint32_t index)
{
    return component_is_running(index, task_current()->id) != 0;
}

/* Test hook: run the cleanup a component task with `task_id` runs when it is
 * destroyed, against slot `idx`, as if that task had been spawned there. */
void component_test_run_cleanup(int idx, uint32_t task_id)
{
    struct component_task_ctx *ctx = pmm_alloc_page();
    if (!ctx) return;
    ctx->component_idx = idx;
    ctx->task_id = task_id;
    component_task_cleanup(ctx);
}

/* ============================================================================
 * Built-in Component: Counter Service
 *
 * A simple service that counts ticks and periodically reports.
 * Demonstrates component lifecycle (Running → Terminating → Unloaded).
 * ============================================================================ */

static void counter_service_entry(void *arg)
{
    int comp_idx = (int)(uintptr_t)arg;
    if (component_set_own_state((uint32_t)comp_idx, COMPONENT_RUNNING) != 0) {
        return;
    }

    uart_printf("[counter] Started (component %d)\n", comp_idx);

    uint32_t count = 0;
    for (int i = 0; i < 10; i++) {
        count++;
        extern void sleep_ms(uint32_t ms);
        sleep_ms(500);
        if (!component_keep_running((uint32_t)comp_idx)) {
            break;
        }

        if (i % 3 == 2) {
            uart_printf("[counter] Count: %u\n", count);
        }
    }

    uart_printf("[counter] Done (count=%u)\n", count);
    component_set_own_state((uint32_t)comp_idx, COMPONENT_TERMINATING);
}

/* ============================================================================
 * Built-in Component: Echo Service
 *
 * Listens on an IPC message queue and echoes messages back.
 * Demonstrates inter-component communication.
 * ============================================================================ */

/* Simple shared mailbox for echo service (avoids IPC queue complexity): one
 * message, for one echo task.
 *
 *   ECHO_EMPTY --sender--> ECHO_WAITS --echo task--> ECHO_PRINTS --echo task-->
 *   ECHO_ANSWERED --sender--> ECHO_EMPTY
 *
 * A sender can take its message back only from ECHO_WAITS, so nothing is
 * printed after its sender gave up. The next message has to wait until the
 * sender of the last one has seen the answer (or is gone), so no answer is
 * lost. A message whose echo task is gone may be replaced: its sender then
 * finds another number. All of it under echo_lock. */
enum echo_state { ECHO_EMPTY = 0, ECHO_WAITS, ECHO_PRINTS, ECHO_ANSWERED };

static DEFINE_SPINLOCK(echo_lock);
static struct {
    enum echo_state state;
    uint64_t receiver;      /* token of the echo task it is for */
    uint64_t sender;        /* token of the task that sent it */
    uint64_t number;        /* of this message; never 0 for one put in */
    uint32_t count;         /* messages printed since boot */
    char data[64];
} echo_mailbox;

/* The echo task `self` takes the message that waits for it, to print it: its
 * number, or 0 if none waits. */
static uint64_t echo_take(uint64_t self, char data[sizeof(echo_mailbox.data)])
{
    uint64_t number = 0;
    irq_flags_t flags = spin_lock_irqsave(&echo_lock);
    if (echo_mailbox.state == ECHO_WAITS && echo_mailbox.receiver == self) {
        number = echo_mailbox.number;
        echo_mailbox.state = ECHO_PRINTS;
        for (size_t i = 0; i < sizeof(echo_mailbox.data); i++) {
            data[i] = echo_mailbox.data[i];
        }
    }
    spin_unlock_irqrestore(&echo_lock, flags);
    return number;
}

/* The echo task has printed message `number`. */
static void echo_answer(uint64_t number)
{
    irq_flags_t flags = spin_lock_irqsave(&echo_lock);
    echo_mailbox.count++;
    if (echo_mailbox.state == ECHO_PRINTS && echo_mailbox.number == number) {
        echo_mailbox.state = ECHO_ANSWERED;
    }
    spin_unlock_irqrestore(&echo_lock, flags);
}

/* Put `message` in for the echo task that runs now: 1, with the message's
 * number. 0 if the mailbox is in use, -1 if no echo task runs. */
static int echo_put(const char *message, uint64_t *number)
{
    irq_flags_t flags = spin_lock_irqsave(&echo_lock);
    const uint64_t to = __atomic_load_n(&echo_task, __ATOMIC_ACQUIRE);
    int rc = -1;
    if (echo_serves(to)) {
        bool in_use = false;
        switch (echo_mailbox.state) {
        case ECHO_EMPTY:
            break;
        case ECHO_WAITS:
        case ECHO_PRINTS:
            in_use = echo_serves(echo_mailbox.receiver);
            break;
        case ECHO_ANSWERED:
            in_use = !kill_defer_task_gone(echo_mailbox.sender);
            break;
        }
        rc = in_use ? 0 : 1;
    }
    if (rc == 1) {
        size_t len = 0;
        while (message[len] && len < sizeof(echo_mailbox.data) - 1u) {
            echo_mailbox.data[len] = message[len];
            len++;
        }
        echo_mailbox.data[len] = '\0';
        echo_mailbox.receiver = to;
        echo_mailbox.sender = kill_defer_task_token();
        echo_mailbox.state = ECHO_WAITS;
        *number = ++echo_mailbox.number;
    }
    spin_unlock_irqrestore(&echo_lock, flags);
    return rc;
}

/* What became of the caller's message `number`: 1 printed, 0 nothing yet, -1
 * its echo task ended first, and with `give_up` -2: it still waited and was
 * taken back. Except for 0 the caller is done with the mailbox. */
static int echo_result(uint64_t number, bool give_up)
{
    int rc = -1;
    irq_flags_t flags = spin_lock_irqsave(&echo_lock);
    if (echo_mailbox.number == number) {
        if (echo_mailbox.state == ECHO_ANSWERED) {
            rc = 1;
        } else if (echo_serves(echo_mailbox.receiver)) {
            rc = give_up && echo_mailbox.state == ECHO_WAITS ? -2 : 0;
        }
        if (rc != 0) {
            echo_mailbox.state = ECHO_EMPTY;
        }
    }
    spin_unlock_irqrestore(&echo_lock, flags);
    return rc;
}

#if defined(ENABLE_BOOT_TESTS)
bool component_echo_unread_for_test(void)
{
    irq_flags_t flags = spin_lock_irqsave(&echo_lock);
    const bool unread = echo_mailbox.state == ECHO_WAITS && echo_serves(echo_mailbox.receiver);
    spin_unlock_irqrestore(&echo_lock, flags);
    return unread;
}

uint32_t component_echo_count_for_test(void)
{
    irq_flags_t flags = spin_lock_irqsave(&echo_lock);
    const uint32_t count = echo_mailbox.count;
    spin_unlock_irqrestore(&echo_lock, flags);
    return count;
}

static void (*echo_hook)(enum component_echo_point);        /* __atomic access only */

void component_echo_hook_for_test(void (*hook)(enum component_echo_point))
{
    __atomic_store_n(&echo_hook, hook, __ATOMIC_RELEASE);
}

static void echo_test_point(enum component_echo_point at)
{
    void (*hook)(enum component_echo_point) = __atomic_load_n(&echo_hook, __ATOMIC_ACQUIRE);
    if (hook) {
        hook(at);
    }
}
#endif

/* Print the message that waits for the echo task `self`, if there is one:
 * 1, or 0. -1 if the task is being killed. A kill waits until the message is
 * printed and answered, so its sender is told what happened. */
static int echo_serve(uint64_t self, int msg_num)
{
    char data[sizeof(echo_mailbox.data)];
    if (!kill_defer_enter_unforced()) {
        return -1;
    }
    const uint64_t number = echo_take(self, data);
    if (number != 0u) {
#if defined(ENABLE_BOOT_TESTS)
        echo_test_point(COMPONENT_ECHO_PRINTS);
#endif
        uart_printf("[echo] Received: \"%s\" (msg #%d)\n", data, msg_num);
        echo_answer(number);
    }
    kill_defer_exit_unforced();
    return number != 0u ? 1 : 0;
}

static void echo_service_entry(void *arg)
{
    int comp_idx = (int)(uintptr_t)arg;
    extern void sleep_ms(uint32_t ms);
    const uint64_t self = kill_defer_task_token();

    if (component_set_own_state((uint32_t)comp_idx, COMPONENT_RUNNING) != 0) {
        echo_stop_serving(self);        /* set by the start */
        return;
    }
    uart_printf("[echo] Started (component %d), listening for messages...\n", comp_idx);

    int msgs_received = 0;

    /* Poll shared mailbox for messages using yield() instead of sleep_ms().
     * Use hardware counter for time-based timeout (60 seconds). */
    uint64_t _hw_start = hw_timeout_start();
    while (!hw_timeout_expired(_hw_start, 60) && component_keep_running((uint32_t)comp_idx)) {
        const int served = echo_serve(self, msgs_received + 1);
        if (served < 0) {
            return;             /* being killed; echo_serves() tells by the token */
        }
        if (served > 0) {
            msgs_received++;
        } else {
            yield();
        }
    }

    if (msgs_received > 0) {
        uart_printf("[echo] Idle timeout after %d messages\n", msgs_received);
    }

    uart_printf("[echo] Done (%d messages)\n", msgs_received);
    component_set_own_state((uint32_t)comp_idx, COMPONENT_TERMINATING);
    echo_stop_serving(self);
}

/* ============================================================================
 * Built-in Component: Listener Service
 *
 * Subscribes to a topic via the message router and prints received messages.
 * Demonstrates the pub/sub IPC pattern (M7 MessageRouter).
 * ============================================================================ */

/* Message router API (msg_router.c) */
extern void msg_router_init(void);
extern int msg_router_subscribe(const char *topic_name, int component_idx);
/* msg_router_publish declared in slm_ffi.h */
extern const char *msg_router_receive(int component_idx, char *topic_out);
extern void msg_router_ack(int component_idx);

static void listener_service_entry(void *arg)
{
    int comp_idx = (int)(uintptr_t)arg;

    /* Subscribe to the "events" topic. RUNNING comes after what can fail: a
     * hot swap takes it to mean that the start worked. */
    if (msg_router_subscribe("events", comp_idx) != 0) {
        uart_printf("[listener] Failed to subscribe to 'events'\n");
        component_set_own_state((uint32_t)comp_idx, COMPONENT_TERMINATING);
        return;
    }

    if (component_set_own_state((uint32_t)comp_idx, COMPONENT_RUNNING) != 0) {
        return;
    }

    uart_printf("[listener] Started (component %d), subscribed to 'events'\n", comp_idx);

    int msgs_received = 0;
    uint64_t _hw_start = hw_timeout_start();
    while (!hw_timeout_expired(_hw_start, 30) && component_keep_running((uint32_t)comp_idx)) {
        char topic_buf[16];
        const char *data = msg_router_receive(comp_idx, topic_buf);
        if (data) {
            msgs_received++;
            uart_printf("[listener] [%s] \"%s\" (msg #%d)\n",
                        topic_buf, data, msgs_received);
            msg_router_ack(comp_idx);
            /* Reset timeout on activity */
            _hw_start = hw_timeout_start();
        } else {
            yield();
        }
    }

    uart_printf("[listener] Done (%d messages)\n", msgs_received);
    component_set_own_state((uint32_t)comp_idx, COMPONENT_TERMINATING);
}

/* ============================================================================
 * Built-in Component Table
 * ============================================================================ */

typedef void (*component_entry_t)(void *arg);

struct builtin_component {
    const char *name;
    const char *version;
    const char *description;
    uint8_t type;
    uint8_t priority;
    component_entry_t entry;
    const char *model_name;  /* Model to preload on start (NULL = none) */
    /* The component's own start, for one that serializes its starts and
     * stops itself. component_run calls it instead of spawning, and it
     * spawns with component_spawn. Returns the index or -1. NULL: none. */
    int (*run)(void);
    /* Its own stop, which component_stop calls instead of asking through
     * the state. Waits for the task to end. Returns 0, or negative if it
     * could not. NULL: the entry function polls component_keep_running. */
    int (*stop)(void);
};

/* ============================================================================
 * Phase 5 M5: Example SLM Components
 * ============================================================================ */

/*
 * Sensor Monitor — rule-based threshold monitoring (no ML).
 *
 * Subscribes to /sensors/data, checks if the value exceeds a threshold,
 * and publishes alerts to /alerts/thresh. Demonstrates component
 * lifecycle and message routing without model loading.
 */
static_assert(sizeof(SENSOR_MONITOR_ALERT_TOPIC) <= MSG_ROUTER_TOPIC_LEN,
              "sensor_monitor alert topic exceeds the router's topic limit");

/* State export for sensor_monitor stateful hot-swap.
 * Called from component_hot_swap_stateful after the old task has ended. */
static int sensor_monitor_alert_count = 0;

/* Expose for testing — verifies state was transferred */
int sensor_monitor_get_alert_count(void) { return sensor_monitor_alert_count; }

int sensor_monitor_export_state(uint8_t *buf, uint32_t max_size)
{
    if (max_size < 4) return -1;
    /* Simple serialization: 4-byte little-endian alert count */
    buf[0] = (uint8_t)(sensor_monitor_alert_count & 0xFF);
    buf[1] = (uint8_t)((sensor_monitor_alert_count >> 8) & 0xFF);
    buf[2] = (uint8_t)((sensor_monitor_alert_count >> 16) & 0xFF);
    buf[3] = (uint8_t)((sensor_monitor_alert_count >> 24) & 0xFF);
    return 4;
}

static void sensor_monitor_entry(void *arg)
{
    int comp_idx = (int)(uintptr_t)arg;

    /* Check for state from stateful hot-swap. Before anything else: a swap
     * that stops this instance before it ran exports the count, which must
     * then be this instance's and not that of an earlier one. */
    uint8_t state_buf[COMPONENT_STATE_MAX];
    uint32_t state_size = component_get_swap_state(state_buf, sizeof(state_buf));
    if (state_size >= 4) {
        sensor_monitor_alert_count = (int)(state_buf[0] | (state_buf[1] << 8) |
                                           (state_buf[2] << 16) | (state_buf[3] << 24));
        uart_printf("[sensor_monitor] Resumed with %d prior alerts\r\n",
                    sensor_monitor_alert_count);
    } else {
        sensor_monitor_alert_count = 0;
    }

    /* Subscribe to sensor data topic */
    if (msg_router_subscribe("/sensors/data", comp_idx) != 0) {
        uart_puts("[sensor_monitor] Failed to subscribe to '/sensors/data'\r\n");
        component_set_own_state((uint32_t)comp_idx, COMPONENT_TERMINATING);
        return;
    }

    if (component_set_own_state((uint32_t)comp_idx, COMPONENT_RUNNING) != 0) {
        return;
    }

    uart_puts("[sensor_monitor] Started, watching /sensors/data\r\n");

    uint64_t _hw_start = hw_timeout_start();

    while (!hw_timeout_expired(_hw_start, 30) && component_keep_running((uint32_t)comp_idx)) {
        char topic_buf[16];
        const char *data = msg_router_receive(
            comp_idx, topic_buf);

        if (data) {
            /* Parse integer value from message (simple atoi) */
            int value = 0;
            for (int i = 0; data[i] >= '0' && data[i] <= '9' && i < 10; i++) {
                value = value * 10 + (data[i] - '0');
            }

            msg_router_ack(comp_idx);

            /* Threshold check */
            if (value > 50) {
                char alert[60];
                int len = 0;
                const char *prefix = "ALERT: value=";
                for (int i = 0; prefix[i]; i++) alert[len++] = prefix[i];
                /* Append integer value */
                if (value >= 100) alert[len++] = '0' + (value / 100) % 10;
                if (value >= 10) alert[len++] = '0' + (value / 10) % 10;
                alert[len++] = '0' + value % 10;
                alert[len] = '\0';

                msg_router_publish((const uint8_t *)SENSOR_MONITOR_ALERT_TOPIC,
                                   (const uint8_t *)alert);
                sensor_monitor_alert_count++;
                uart_printf("[sensor_monitor] %s\r\n", alert);
            } else {
                uart_printf("[sensor_monitor] value=%d (normal)\r\n", value);
            }

            _hw_start = hw_timeout_start();  /* Reset timeout on activity */
        } else {
            yield();
        }
    }

    uart_printf("[sensor_monitor] Exiting (%d alerts issued)\r\n", sensor_monitor_alert_count);
    component_set_own_state((uint32_t)comp_idx, COMPONENT_TERMINATING);
}

/*
 * Digit Classifier — MNIST inference component.
 *
 * Subscribes to /input/digits, runs MNIST inference via the Rust inference
 * engine, and publishes classification results to /output/class.
 * Demonstrates the full AI inference pipeline within a component.
 *
 * Waits for a message by sleeping, not by a yield loop (#1491). It used to
 * run at NORMAL and yield(): a yield only picks a task of equal or higher
 * priority, so the shell (IDLE, also on CPU 0) never ran until the 30 s
 * idle timeout ended the component, and a `msg send /input/digits` typed
 * after `component run` reached no subscriber. The router has no blocking
 * receive, so it polls its mailbox every DIGIT_CLASSIFIER_IDLE_POLL_MS, as
 * slm-runner does.
 *
 * Prerequisites: MNIST model must be loaded via `model load /mnt/files/mnist.onnx`
 */
#define DIGIT_CLASSIFIER_IDLE_POLL_MS 10u

/* Set by digit_classifier_request_exit(): the running instance returns at
 * its next poll instead of waiting out its idle timeout. Cleared by
 * component_spawn_builtin before the task is queued, so a request made
 * before the new task first runs still stops it. */
static volatile uint32_t digit_classifier_exit_requested;

void digit_classifier_request_exit(void)
{
    __atomic_store_n(&digit_classifier_exit_requested, 1u, __ATOMIC_RELEASE);
}

static void digit_classifier_entry(void *arg)
{
    int comp_idx = (int)(uintptr_t)arg;

    /* Find the MNIST model */
    int model_idx = rust_model_find("mnist");
    if (model_idx < 0) {
        uart_puts("[digit_classifier] ERROR: MNIST model not loaded\r\n");
        uart_puts("[digit_classifier] Load with: model load /mnt/files/mnist.onnx\r\n");
        component_set_own_state((uint32_t)comp_idx, COMPONENT_TERMINATING);
        return;
    }

    uart_printf("[digit_classifier] Started with model at slot %d\r\n", model_idx);

    /* Subscribe to digit classification requests */
    if (msg_router_subscribe("/input/digits", comp_idx) != 0) {
        uart_puts("[digit_classifier] Failed to subscribe to '/input/digits'\r\n");
        component_set_own_state((uint32_t)comp_idx, COMPONENT_TERMINATING);
        return;
    }

    if (component_set_own_state((uint32_t)comp_idx, COMPONENT_RUNNING) != 0) {
        return;
    }

    uint64_t _hw_start = hw_timeout_start();
    int infer_count = 0;

    while (!hw_timeout_expired(_hw_start, 30) && component_keep_running((uint32_t)comp_idx) &&
           !__atomic_load_n(&digit_classifier_exit_requested, __ATOMIC_ACQUIRE)) {
        char topic_buf[16];
        const char *data = msg_router_receive(
            comp_idx, topic_buf);

        if (data) {
            msg_router_ack(comp_idx);

            /* Run inference (zero input — returns argmax class) */
            int predicted_class = rust_infer_classify((uint32_t)model_idx);

            if (predicted_class >= 0) {
                /* Publish classification result */
                char result[60];
                result[0] = 'c';
                result[1] = 'l';
                result[2] = 'a';
                result[3] = 's';
                result[4] = 's';
                result[5] = '=';
                result[6] = '0' + (char)(predicted_class % 10);
                result[7] = '\0';

                msg_router_publish((const uint8_t *)"/output/class\0",
                                   (const uint8_t *)result);
                infer_count++;
                uart_printf("[digit_classifier] Predicted class: %d\r\n",
                            predicted_class);
            } else {
                uart_puts("[digit_classifier] Inference failed\r\n");
            }

            _hw_start = hw_timeout_start();  /* Reset timeout */
        } else {
            task_sleep_ms(DIGIT_CLASSIFIER_IDLE_POLL_MS);
        }
    }

    uart_printf("[digit_classifier] Exiting (%d inferences)\r\n", infer_count);
    component_set_own_state((uint32_t)comp_idx, COMPONENT_TERMINATING);
}

/* ============================================================================
 * Phase SLM M8: slm-runner Component
 *
 * The slm-runner entry point lives in kernel/src/slm_runner.c and is
 * compiled as a separate static library (slm_runner) without
 * -mgeneral-regs-only — rust_slm_session_open and rust_slm_prompt take
 * f32 by value (AAPCS64 V0/V1) which this TU's default flags forbid.
 * Same isolation pattern as kernel/src/slm_shell.c.
 * ============================================================================ */

extern void slm_runner_entry(void *arg);
extern int slm_runner_component_run(void);
extern int slm_runner_stop(void);

static const struct builtin_component builtin_components[] = {
    {
        .name = "counter",
        .version = "1.0",
        .description = "Counts to 10 with 500ms intervals",
        .type = COMPONENT_TYPE_SERVICE,
        .priority = COMPONENT_PRIORITY_NORMAL,
        .entry = counter_service_entry,
    },
    {
        .name = "echo",
        .version = "1.0",
        .description = "Echoes IPC messages back to sender",
        .type = COMPONENT_TYPE_SERVICE,
        .priority = COMPONENT_PRIORITY_IDLE,  /* Same as shell to enable round-robin */
        .entry = echo_service_entry,
    },
    {
        .name = "listener",
        .version = "1.0",
        .description = "Listens on 'events' topic via message router",
        .type = COMPONENT_TYPE_SERVICE,
        .priority = COMPONENT_PRIORITY_IDLE,  /* Same as shell for round-robin */
        .entry = listener_service_entry,
    },
    /* Phase 5 M5: Example SLM components */
    {
        .name = "sensor_monitor",
        .version = "1.0",
        .description = "Rule-based sensor threshold monitoring",
        .type = COMPONENT_TYPE_SERVICE,
        .priority = COMPONENT_PRIORITY_IDLE,
        .entry = sensor_monitor_entry,
    },
    {
        .name = "digit_classifier",
        .version = "1.0",
        .description = "MNIST digit classification via inference engine",
        .type = COMPONENT_TYPE_APPLICATION,
        /* The shell's priority (#1491). Its sleep already lets the shell run
         * while it waits, but its publish on /output/class waits for each
         * subscriber's ack with yield() only, and a subscriber on CPU 0
         * below NORMAL would not run during that wait. */
        .priority = COMPONENT_PRIORITY_IDLE,
        .entry = digit_classifier_entry,
        .model_name = "mnist",
    },
    /* Phase SLM M8: language-model service component */
    {
        .name = "slm-runner",
        .version = "1.0.0",
        .description = "SLM prompt streaming via /slm/prompt → /slm/token",
        .type = COMPONENT_TYPE_APPLICATION,
        /* Same as the shell: a decode is minutes of CPU on CPU 0, and at any
         * higher priority the shell, and every client on it, never runs. */
        .priority = COMPONENT_PRIORITY_IDLE,
        .entry = slm_runner_entry,
        /* `slm runner start`, so it can't land on a start or stop under way. */
        .run = slm_runner_component_run,
        /* `slm runner stop`: also ends the prompt it is running. */
        .stop = slm_runner_stop,
    },
};

#define NUM_BUILTIN_COMPONENTS (sizeof(builtin_components) / sizeof(builtin_components[0]))

/* ============================================================================
 * Component Execution API
 * ============================================================================ */

static const struct builtin_component *builtin_lookup(const char *name)
{
    for (size_t i = 0; i < NUM_BUILTIN_COMPONENTS; i++) {
        /* strcmp equivalent */
        const char *a = name;
        const char *b = builtin_components[i].name;
        while (*a && *b && *a == *b) { a++; b++; }
        if (*a == '\0' && *b == '\0') {
            return &builtin_components[i];
        }
    }
    return NULL;
}

/* builtin_lookup for a name someone typed: lists the choices on a miss. */
static const struct builtin_component *builtin_find(const char *name)
{
    const struct builtin_component *bc = builtin_lookup(name);
    if (bc) {
        return bc;
    }

    uart_printf("Unknown component: '%s'\n", name);
    uart_printf("Available components:\n");
    for (size_t i = 0; i < NUM_BUILTIN_COMPONENTS; i++) {
        uart_printf("  %-12s %s — %s\n",
                    builtin_components[i].name,
                    builtin_components[i].version,
                    builtin_components[i].description);
    }
    return NULL;
}

static int component_spawn_builtin(const struct builtin_component *bc, const char *name);

/*
 * Run a built-in component by name: through its own start if it has one,
 * otherwise register it, create a task and link them.
 * Returns component index on success, -1 on failure.
 */
int component_run(const char *name)
{
    const struct builtin_component *bc = builtin_find(name);
    if (!bc) {
        return -1;
    }
    if (bc->run) {
        return bc->run();
    }
    return component_spawn_builtin(bc, name);
}

int component_spawn(const char *name)
{
    const struct builtin_component *bc = builtin_find(name);
    return bc ? component_spawn_builtin(bc, name) : -1;
}

/* One start, stop, swap or registry edit from the shell at a time. Each reads
 * the registry, sleeps, and acts on what it read, so two at once could give
 * one entry two tasks, stop the other's component or take its swap state
 * (#1174). The holder is a task id: a swap's own stop and start nest, and the
 * claim of a killed task is taken over. */
#define COMPONENT_OP_WAIT_MS 3000u      /* a start may wait 2 s for a model */
static uint32_t component_op_owner;     /* 0: free */
static uint32_t component_op_depth;     /* the owner's */

bool component_op_claim(void)
{
    const uint32_t self = task_current()->id;
    if (__atomic_load_n(&component_op_owner, __ATOMIC_ACQUIRE) == self) {
        component_op_depth++;
        return true;
    }

    const uint64_t start = timer_get_count();
    const uint64_t limit = timer_get_frequency() * COMPONENT_OP_WAIT_MS / 1000u;
    for (;;) {
        uint32_t holder = __atomic_load_n(&component_op_owner, __ATOMIC_ACQUIRE);
        if ((holder == 0u || task_get(holder) == NULL) &&
            __atomic_compare_exchange_n(&component_op_owner, &holder, self, false,
                                        __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
            component_op_depth = 1u;
            return true;
        }
        if (timer_get_count() - start >= limit) {
            uart_printf("Another component start, stop or swap is under way (task %u)\n",
                        holder);
            return false;
        }
        task_sleep_ms(1);
    }
}

void component_op_release(void)
{
    if (--component_op_depth == 0u) {
        __atomic_store_n(&component_op_owner, 0u, __ATOMIC_RELEASE);
    }
}

/* Why the component at `idx` can't be started, or NULL if it can: its entry
 * is stale. An entry that names a task is never stale. One without a task is,
 * for a caller that holds the claim: it was registered by hand, or its start
 * was killed. */
static const char *component_busy(int idx)
{
    component_info_t info;
    if (component_get_info((uint32_t)idx, &info) != 0) {
        return NULL;
    }
    if (info.state == COMPONENT_RUNNING) {
        return "already running";
    }
    if (info.task_id != 0u) {
        return "starting or stopping";
    }
    return NULL;
}

static void swap_state_bind(const struct builtin_component *bc, uint32_t task_id);

#if defined(ENABLE_BOOT_TESTS)
static bool test_fail_next_spawn;

void component_test_fail_next_spawn(void)
{
    test_fail_next_spawn = true;
}

/* Runs once the entry names the new task, before that task is queued. */
void (*component_test_link_hook)(void);
#endif

static int spawn_claimed(const struct builtin_component *bc, const char *name);

static int component_spawn_builtin(const struct builtin_component *bc, const char *name)
{
    if (!component_op_claim()) {
        return -1;
    }
    int idx = spawn_claimed(bc, name);
    component_op_release();
    return idx;
}

static int spawn_claimed(const struct builtin_component *bc, const char *name)
{
#if defined(ENABLE_BOOT_TESTS)
    if (test_fail_next_spawn) {
        test_fail_next_spawn = false;
        uart_printf("Component '%s': start fails for a test\n", name);
        return -1;
    }
#endif

    /* Check if already running */
    int existing = component_find(bc->name);
    if (existing >= 0) {
        const char *busy = component_busy(existing);
        if (busy) {
            uart_printf("Component '%s' is %s (idx %d)\n", name, busy, existing);
            return -1;
        }
        /* Remove stale entry */
        component_unregister((uint32_t)existing);
    }

    /* Preload model if component manifest declares one. Before the component
     * is registered: this can sleep, and an entry without a task could be
     * unregistered and its slot reused meanwhile.
     *
     * #64: loaded here, in this task, unless it is loaded already or a `model
     * preload` of it is under way (then this waits for it). For the built-in
     * MNIST (26 KB, <1 ms) a background task has no measurable benefit; a
     * script can preload a larger model before component_run. */
    if (bc->model_name) {
        const int model_idx = model_load_now(bc->model_name, 2000);
        if (model_idx == MODEL_PRELOAD_WAIT_TIMEOUT || model_idx == MODEL_PRELOAD_WAIT_BUSY) {
            /* A load of its own would make a second copy (#1869), and without
             * the model the component would end at once. */
            uart_printf("[WARN] Model '%s' is not loaded yet: %s not started, "
                        "try again once `model preload-status` shows no load\n",
                        bc->model_name, bc->name);
            return -1;
        }
        if (model_idx < 0) {
            uart_printf("[WARN] Model '%s' did not load: %s not started\n",
                        bc->model_name, bc->name);
            return -1;
        }
        uart_printf("[component] Model '%s' ready (idx %d) for %s\n",
                    bc->model_name, model_idx, bc->name);
    }

    /* Register in component system */
    int comp_idx = component_register(bc->name, bc->version, bc->type, bc->priority);
    if (comp_idx < 0) {
        uart_printf("Failed to register component '%s'\n", name);
        return -1;
    }

    if (component_transition((uint32_t)comp_idx, 0u, COMPONENT_INITIALIZING) != 0) {
        uart_printf("Component '%s' was unregistered while it started\n", name);
        return -1;
    }

    /* The cleanup ctx is heap-allocated per task so each task carries its own
     * reference to the registry slot: a surviving task from an earlier
     * generation cannot fire a cleanup against a new component that reused
     * the same index. The page is freed inside component_task_cleanup() when
     * the task exits. */
    struct component_task_ctx *ctx = pmm_alloc_page();
    if (!ctx) {
        uart_printf("Failed to allocate cleanup ctx for component '%s'\n", name);
        component_unregister((uint32_t)comp_idx);
        return -1;
    }

    /* Create task */
    struct task *task = task_create_with_priority(
        bc->name, bc->entry, (void *)(uintptr_t)comp_idx, bc->priority);

    if (!task) {
        uart_printf("Failed to create task for component '%s'\n", name);
        pmm_free_page(ctx);
        component_unregister((uint32_t)comp_idx);
        return -1;
    }

    /* Link task to component. The id is read here: the task can run, end and
     * be reclaimed as soon as it is queued below. */
    const uint32_t task_id = task->id;
    ctx->component_idx = comp_idx;
    ctx->task_id = task_id;
    task_set_cleanup(task, component_task_cleanup, ctx);

    /* IRQs off from the link to the queue. A task that is killed runs on to
     * its next switch, so this one gets there: an entry that names a task
     * which was never queued could be neither started, stopped nor killed. */
    irq_flags_t irq = irq_save();
    if (component_set_task((uint32_t)comp_idx, task_id) != 0) {
        irq_restore(irq);
        uart_printf("Component '%s' was unregistered while it started\n", name);
        scheduler_terminate_task(task);
        task_destroy(task);     /* frees ctx */
        return -1;
    }
#if defined(ENABLE_BOOT_TESTS)
    if (component_test_link_hook) {
        component_test_link_hook();
    }
#endif
    swap_state_bind(bc, task_id);

    /* Before the task starts. A message for an earlier echo task stays in the
     * mailbox, where it counts for nothing. */
    if (bc->entry == echo_service_entry) {
        __atomic_store_n(&echo_task, kill_defer_token_of(task), __ATOMIC_RELEASE);
    }
    if (bc->entry == digit_classifier_entry) {
        __atomic_store_n(&digit_classifier_exit_requested, 0u, __ATOMIC_RELEASE);
    }

    /* Pin component tasks to CPU 0 so they share the scheduler with shell
     * and IPC via shared memory is immediately visible (same CPU). */
    task->cpu_affinity = 0;

    /* Add to scheduler — don't yield here, timer preemption will start the task */
    scheduler_add_task(task);
    irq_restore(irq);

    uart_printf("Component '%s' v%s started (idx=%d, task=%u)\n",
                bc->name, bc->version, comp_idx, task_id);

    return comp_idx;
}

/* ============================================================================
 * Component Stop
 * ============================================================================ */

static uint32_t component_stop_timeout_ms = COMPONENT_STOP_TIMEOUT_MS;

#if defined(ENABLE_BOOT_TESTS)
void component_test_set_stop_timeout_ms(uint32_t ms)
{
    component_stop_timeout_ms = ms ? ms : COMPONENT_STOP_TIMEOUT_MS;
}
#endif

/* Whether a component's task has ended and its cleanup has freed the entry.
 * Both: the slot in the task table is freed first, the cleanup runs next. */
static bool component_task_gone(uint32_t task_id)
{
    return component_find_by_task(task_id) < 0 && task_get(task_id) == NULL;
}

/* component_stop for the component `info` was read from, both under the
 * claim: no other runner can have been started since, so `.stop` can only
 * reach the task that `info` names. Returns 0 or -2. */
static int component_stop_at(const char *name, int idx, const component_info_t *info)
{
    const uint32_t task_id = info->task_id;
    if (task_id == 0u) {
        /* Registered by hand, or its start was killed. */
        msg_router_unsubscribe_all(idx);
        component_unregister((uint32_t)idx);
        return 0;
    }
    if (task_id == task_current()->id) {
        uart_printf("Component '%s' can't stop itself\n", name);
        return -2;
    }

    const struct builtin_component *bc = builtin_lookup(name);
    if (bc && bc->stop) {
        component_info_t now;
        if (bc->stop() != 0 && component_get_info((uint32_t)idx, &now) == 0 &&
            now.task_id == task_id && now.state != COMPONENT_TERMINATING) {
            uart_printf("Component '%s' (task %u) did not stop\n", name, task_id);
            return -2;
        }
    } else {
        /* Ask. Refused only if there is nothing to ask: the task has been
         * asked before (UPDATING), is about to end (TERMINATING) or is gone.
         * The wait below is right for each. */
        (void)component_transition((uint32_t)idx, task_id, COMPONENT_UPDATING);
    }

    /* Sleep, not yield: the task may have a lower priority than this one. */
    const uint64_t start = timer_get_count();
    const uint64_t limit = timer_get_frequency() * component_stop_timeout_ms / 1000u;
    while (!component_task_gone(task_id)) {
        if (timer_get_count() - start >= limit) {
            uart_printf("Component '%s' (task %u) did not stop in %u ms; "
                        "it ends when it next checks\n",
                        name, task_id, component_stop_timeout_ms);
            return -2;
        }
        task_sleep_ms(1);
    }
    return 0;
}

int component_stop(const char *name)
{
    if (!component_op_claim()) {
        return -2;
    }
    component_info_t info;
    int idx = component_find(name);
    int rc = -1;
    if (idx >= 0 && component_get_info((uint32_t)idx, &info) == 0) {
        rc = component_stop_at(name, idx, &info);
    }
    component_op_release();
    return rc;
}

/*
 * Send a message to the echo service (for testing component IPC).
 */
int component_send_echo(const char *message)
{
    uint64_t number = 0;
    int put = 0;
#if defined(ENABLE_BOOT_TESTS)
    echo_test_point(COMPONENT_ECHO_LOOKS);
#endif
    uint64_t send_start = hw_timeout_start();
    for (;;) {
        /* Late, a message that is being printed is still waited for. */
        const bool late = hw_timeout_expired(send_start, 5);
        if (put == 0 && !late) {
            put = echo_put(message, &number);
#if defined(ENABLE_BOOT_TESTS)
            if (put > 0) {
                echo_test_point(COMPONENT_ECHO_SENT);
            }
#endif
        }
        if (put < 0) {
            uart_printf("Echo service not running\n");
            return -1;
        }
        const int result = put > 0 ? echo_result(number, late) : late ? -2 : 0;
        if (result > 0) {
            uart_printf("Message delivered to echo service\n");
            return 0;
        }
        if (result == -2) {
            uart_printf("Echo service did not acknowledge (5s timeout)\n");
            return -1;
        }
        if (result < 0) {
            uart_printf("Echo service ended before it printed the message\n");
            return -1;
        }
        /* Not yield(): that would keep the echo task (IDLE) off this CPU if
         * the sender's priority is higher. */
        task_sleep_ms(1);
    }
}

/*
 * Zero-copy message publish: passes data by reference.
 * For messages larger than the inline mailbox limit, this avoids
 * copying into each subscriber's mailbox. The data pointer must remain
 * valid until all subscribers acknowledge.
 *
 * Current implementation: delegates to msg_router_publish for small messages.
 * For large messages, subscribers get the same data pointer (zero-copy
 * within the shared address space). The caller must not free the data
 * until this function returns.
 */
int msg_router_publish_large(const char *topic_name, const char *data,
                             uint32_t data_len)
{
    /* For now, delegate to the standard publish path.
     * The shared address space means the subscriber can read the data
     * pointer directly — the publish function copies it into the mailbox,
     * but the caller's buffer remains valid. True zero-copy (passing only
     * a pointer through the mailbox) requires mailbox struct changes that
     * are deferred. This function establishes the API contract. */
    (void)data_len;
    return msg_router_publish((const uint8_t *)topic_name, (const uint8_t *)data);
}

/*
 * Direct component-to-component message channel.
 * Bypasses topic routing for known endpoints, providing lower latency
 * than the publish/subscribe path. Uses a simple shared mailbox per
 * registered channel.
 */
#define DIRECT_CHANNEL_MAX 4
#define DIRECT_MSG_MAX 64

struct direct_channel {
    int sender_idx;
    int receiver_idx;
    volatile uint32_t ready;
    volatile uint32_t ack;
    char data[DIRECT_MSG_MAX];
};

static struct direct_channel direct_channels[DIRECT_CHANNEL_MAX];
static DEFINE_SPINLOCK(direct_channel_lock);

int component_direct_channel_create(int sender_idx, int receiver_idx)
{
    /* Serialise slot allocation. Without the lock, two callers (e.g. Lua
     * scripts on different CPUs) could both observe sender_idx == -1 for
     * the same slot and overwrite each other's binding. */
    irq_flags_t f = spin_lock_irqsave(&direct_channel_lock);

    for (int i = 0; i < DIRECT_CHANNEL_MAX; i++) {
        if (direct_channels[i].sender_idx == -1) {
            direct_channels[i].sender_idx = sender_idx;
            direct_channels[i].receiver_idx = receiver_idx;
            direct_channels[i].ready = 0;
            direct_channels[i].ack = 0;
            spin_unlock_irqrestore(&direct_channel_lock, f);
            return i;
        }
    }

    spin_unlock_irqrestore(&direct_channel_lock, f);
    return -1;  /* No free channels */
}

int component_direct_send(int channel, const char *data, uint32_t len)
{
    if (channel < 0 || channel >= DIRECT_CHANNEL_MAX) return -1;
    struct direct_channel *ch = &direct_channels[channel];
    if (ch->sender_idx == -1) return -1;

    uint32_t copy = len < DIRECT_MSG_MAX ? len : DIRECT_MSG_MAX - 1;
    for (uint32_t i = 0; i < copy; i++) ch->data[i] = data[i];
    ch->data[copy] = '\0';

    __atomic_store_n(&ch->ack, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&ch->ready, 1, __ATOMIC_RELEASE);

    /* Wait for ack — 100ms timeout (bare-metal responses should be fast) */
    uint64_t start = timer_get_count();
    uint64_t limit = timer_get_frequency() / 10;
    while ((timer_get_count() - start) < limit) {
        if (__atomic_load_n(&ch->ack, __ATOMIC_ACQUIRE)) return 0;
        yield();
    }
    return -2;  /* Timeout */
}

const char *component_direct_receive(int channel)
{
    if (channel < 0 || channel >= DIRECT_CHANNEL_MAX) return NULL;
    struct direct_channel *ch = &direct_channels[channel];
    if (!__atomic_load_n(&ch->ready, __ATOMIC_ACQUIRE)) return NULL;
    return ch->data;
}

void component_direct_ack(int channel)
{
    if (channel < 0 || channel >= DIRECT_CHANNEL_MAX) return;
    __atomic_store_n(&direct_channels[channel].ready, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&direct_channels[channel].ack, 1, __ATOMIC_RELEASE);
}

void component_direct_init(void)
{
    for (int i = 0; i < DIRECT_CHANNEL_MAX; i++) {
        direct_channels[i].sender_idx = -1;
        direct_channels[i].receiver_idx = -1;
    }
}

/* State transfer buffer for stateful hot-swap.
 * Single global buffer — only one stateful swap can be in progress at a time.
 * `swap_state_lock` serialises the export side (swap_state_export), the
 * hand-over to the new task (swap_state_bind) and the import side
 * (component_get_swap_state), which run on different CPUs.
 *
 * The state belongs to one task: the one the swap starts. Task ids are not
 * reused, so state that task never read is refused to every later one; it
 * used to go to the next start that asked (#1174). Until that task exists the
 * state belongs to the swapping task, and only a start by that one binds it:
 * a swap can be killed between the export and its start. */
static struct {
    uint8_t data[COMPONENT_STATE_MAX];
    uint32_t size;                          /* 0 = no state */
    const struct builtin_component *target; /* who the swap is starting */
    uint32_t task_id;                       /* its task, 0 until created */
    uint32_t swapper;                       /* the task that swaps */
} swap_state_buf;
static DEFINE_SPINLOCK(swap_state_lock);

static void swap_state_discard(void)
{
    irq_flags_t f = spin_lock_irqsave(&swap_state_lock);
    swap_state_buf.size = 0;
    swap_state_buf.target = NULL;
    swap_state_buf.task_id = 0;
    spin_unlock_irqrestore(&swap_state_lock, f);
}

/* Save the ended component's state for `target`, which is about to start. */
static void swap_state_export(component_state_export_fn export_fn,
                              const struct builtin_component *target)
{
    /* The registered callbacks (sensor_monitor_export_state) are plain
     * memcpy-style helpers and do not yield, so the lock may be held. */
    irq_flags_t f = spin_lock_irqsave(&swap_state_lock);
    int exported = export_fn(swap_state_buf.data, COMPONENT_STATE_MAX);
    bool failed = exported < 0 || exported > (int)COMPONENT_STATE_MAX;
    swap_state_buf.size = failed ? 0u : (uint32_t)exported;
    swap_state_buf.target = target;
    swap_state_buf.task_id = 0;
    swap_state_buf.swapper = task_current()->id;
    spin_unlock_irqrestore(&swap_state_lock, f);

    if (failed) {
        uart_printf("[WARN] Hot-swap: state export failed (%d); '%s' starts without it\n",
                    exported, target->name);
    } else if (exported > 0) {
        uart_printf("Hot-swap: exported %d bytes of state\r\n", exported);
    }
}

/* The calling task has created `task_id` for `bc` and not queued it yet: if it
 * does so for a swap, that swap's state is for the new task. */
static void swap_state_bind(const struct builtin_component *bc, uint32_t task_id)
{
    irq_flags_t f = spin_lock_irqsave(&swap_state_lock);
    if (swap_state_buf.target == bc && swap_state_buf.task_id == 0u &&
        swap_state_buf.swapper == task_current()->id) {
        swap_state_buf.task_id = task_id;
    }
    spin_unlock_irqrestore(&swap_state_lock, f);
}

uint32_t component_get_swap_state(uint8_t *buf, uint32_t max_size)
{
    const uint32_t self = task_current()->id;
    irq_flags_t f = spin_lock_irqsave(&swap_state_lock);

    if (swap_state_buf.size == 0 || swap_state_buf.task_id != self) {
        spin_unlock_irqrestore(&swap_state_lock, f);
        return 0;
    }
    uint32_t copy_size = swap_state_buf.size;
    if (copy_size > max_size) copy_size = max_size;

    for (uint32_t i = 0; i < copy_size; i++) {
        buf[i] = swap_state_buf.data[i];
    }

    /* Clear after read — one-shot */
    swap_state_buf.size = 0;

    spin_unlock_irqrestore(&swap_state_lock, f);
    return copy_size;
}

extern void msg_router_get_subscriptions(
    int component_idx, char topic_names[][16], int *count_out, int max_topics);
extern int msg_router_subscribe_running(const char *topic_name, int component_idx,
                                        uint32_t task_id);

/* All the topics the router has (MAX_TOPICS, msg_router.rs), so the count it
 * returns never exceeds the array. */
#define SWAP_TOPICS_MAX 16

#if defined(ENABLE_BOOT_TESTS)
/* Runs between the old component's end and the new one's start. */
void (*component_test_swap_hook)(void);
/* Runs once the new one is RUNNING, before it gets the saved topics. */
void (*component_test_replay_hook)(int new_idx);
#endif

/* Wait until the component that was just started at `idx` is RUNNING, which
 * its entry function sets once everything that can fail has worked. Returns
 * its task id, or 0 if it ended, or was not RUNNING in time. */
static uint32_t wait_started(int idx)
{
    component_info_t first;
    if (component_get_info((uint32_t)idx, &first) != 0) {
        return 0;
    }
    const uint64_t start = timer_get_count();
    const uint64_t limit = timer_get_frequency() * COMPONENT_START_TIMEOUT_MS / 1000u;
    component_info_t info = first;
    while (info.state != COMPONENT_RUNNING) {
        if (info.state == COMPONENT_TERMINATING || timer_get_count() - start >= limit) {
            return 0;
        }
        task_sleep_ms(1);
        if (component_get_info((uint32_t)idx, &info) != 0 || info.task_id != first.task_id) {
            return 0;
        }
    }
    return first.task_id;
}

/*
 * Hot-swap a running component: stop the old one, start the new one, keep the
 * subscriptions. Checks what it can before it stops anything. What each
 * failure leaves is in component.h. The caller holds the claim. Returns the
 * new index, or -1.
 */
static int hot_swap_claimed(const char *old_name, const char *new_name,
                            component_state_export_fn export_fn)
{
    const struct builtin_component *new_bc = builtin_find(new_name);
    if (!new_bc) {
        uart_printf("Hot-swap: '%s' left as it is\n", old_name);
        return -1;
    }

    /* Find old component */
    int old_idx = component_find(old_name);
    if (old_idx < 0) {
        uart_printf("Hot-swap: component '%s' not found\n", old_name);
        return -1;
    }

    component_info_t info;
    if (component_get_info((uint32_t)old_idx, &info) != 0) {
        uart_printf("Hot-swap: cannot get info for component %d\n", old_idx);
        return -1;
    }

    int new_existing = component_find(new_name);
    const char *busy = (new_existing >= 0 && new_existing != old_idx) ?
        component_busy(new_existing) : NULL;
    if (busy) {
        uart_printf("Hot-swap: '%s' is %s; '%s' left as it is\n", new_name, busy, old_name);
        return -1;
    }

    /* Save the subscriptions: the old task's cleanup removes them. */
    char saved_topics[SWAP_TOPICS_MAX][16];
    int saved_count = 0;
    msg_router_get_subscriptions(old_idx, saved_topics, &saved_count, SWAP_TOPICS_MAX);

    /* Stop the old one. Nothing is started before its task is gone: the new
     * component usually gets the same index, and the old task would take its
     * messages (#1174). */
    if (component_stop_at(old_name, old_idx, &info) != 0) {
        uart_printf("Hot-swap: '%s' still registered, '%s' not started\n",
                    old_name, new_name);
        return -1;
    }

    swap_state_discard();
    if (export_fn) {
        swap_state_export(export_fn, new_bc);
    }

#if defined(ENABLE_BOOT_TESTS)
    if (component_test_swap_hook) {
        component_test_swap_hook();
    }
#endif

    /* Run the new component, wait until its own start-up has worked, and
     * subscribe it to the saved topics. */
    int new_idx = component_run(new_name);
    uint32_t new_task = new_idx >= 0 ? wait_started(new_idx) : 0u;
#if defined(ENABLE_BOOT_TESTS)
    if (new_task != 0u && component_test_replay_hook) {
        component_test_replay_hook(new_idx);
    }
#endif
    int moved = 0;
    for (int i = 0; new_task != 0u && i < saved_count; i++) {
        if (msg_router_subscribe_running(saved_topics[i], new_idx, new_task) == 0) {
            moved++;
        } else if (component_is_running((uint32_t)new_idx, new_task)) {
            uart_printf("[WARN] Hot-swap: '%s' could not be subscribed to '%s'\n",
                        new_name, saved_topics[i]);
        }
    }
    /* If it ended meanwhile, its cleanup removes what was added. */
    if (new_task != 0u && !component_is_running((uint32_t)new_idx, new_task)) {
        new_task = 0u;
    }

    if (new_task == 0u) {
        swap_state_discard();
        uart_printf("Hot-swap: '%s' was stopped, but '%s' does not run. '%s' and its "
                    "%d subscription(s) are not restored: start it with `component run`\n",
                    old_name, new_name, old_name, saved_count);
        /* End what is left of it. One that is stuck in its start-up, or a
         * slm-runner still opening its session, stays; the stop says so. */
        int left = component_find(new_name);
        if (left >= 0 && component_get_info((uint32_t)left, &info) == 0 &&
            component_stop_at(new_name, left, &info) != 0) {
            uart_printf("Hot-swap: '%s' is still registered (idx %d)\n", new_name, left);
        }
        return -1;
    }

    uart_printf("Hot-swap: '%s' (idx %d) -> '%s' (idx %d), %d of %d subscription(s) "
                "transferred\n", old_name, old_idx, new_name, new_idx, moved, saved_count);
    return new_idx;
}

static int hot_swap(const char *old_name, const char *new_name,
                    component_state_export_fn export_fn)
{
    if (!component_op_claim()) {
        return -1;
    }
    int idx = hot_swap_claimed(old_name, new_name, export_fn);
    component_op_release();
    return idx;
}

int component_hot_swap(const char *old_name, const char *new_name)
{
    return hot_swap(old_name, new_name, NULL);
}

int component_hot_swap_stateful(const char *old_name, const char *new_name,
                                component_state_export_fn export_fn)
{
    return hot_swap(old_name, new_name, export_fn);
}

/*
 * List available built-in components.
 */
void component_list_builtins(void)
{
    uart_printf("Built-in Components (%zu available):\n", NUM_BUILTIN_COMPONENTS);
    uart_printf("  %-12s %-8s %-11s %s\n", "Name", "Version", "Type", "Description");
    uart_printf("  %-12s %-8s %-11s %s\n", "----", "-------", "----", "-----------");
    for (size_t i = 0; i < NUM_BUILTIN_COMPONENTS; i++) {
        const struct builtin_component *bc = &builtin_components[i];
        uart_printf("  %-12s %-8s %-11s %s\n",
                    bc->name, bc->version,
                    bc->type == COMPONENT_TYPE_SERVICE ? "service" :
                    bc->type == COMPONENT_TYPE_DRIVER ? "driver" : "application",
                    bc->description);
    }
}
