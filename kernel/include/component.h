/**
 * @file component.h
 * @brief Component System Interface
 *
 * Provides the C API for the Rust component system.
 * Components are self-contained units of functionality that can be:
 * - Loaded and unloaded at runtime
 * - Hot-swapped without system restart
 * - Interconnected via message passing
 *
 * See docs/components.md for full documentation.
 */

#ifndef COMPONENT_H
#define COMPONENT_H

#include <stdbool.h>
#include <stdint.h>

/**
 * Maximum component name length (including null terminator)
 */
#define COMPONENT_MAX_NAME 32

/**
 * Maximum component version length
 */
#define COMPONENT_MAX_VERSION 16

/**
 * Maximum component description length
 */
#define COMPONENT_MAX_DESC 64

/**
 * Maximum number of components that can be loaded simultaneously
 */
#define COMPONENT_MAX_COUNT 16

/**
 * Component lifecycle states.
 */
typedef enum {
    COMPONENT_LOADED      = 0,  /**< Registered, no start yet */
    COMPONENT_INITIALIZING = 1, /**< Being started: no task yet, or not run yet */
    COMPONENT_RUNNING     = 2,  /**< Active and processing */
    COMPONENT_SUSPENDED   = 3,  /**< Reserved, unused: no transition leads here */
    COMPONENT_UPDATING    = 4,  /**< Asked to stop (hot swap, component_stop) */
    COMPONENT_TERMINATING = 5,  /**< Its task is about to end */
    COMPONENT_UNLOADED    = 6,  /**< Task gone, slot free */
} component_state_t;

/**
 * Component type classification.
 */
typedef enum {
    COMPONENT_TYPE_SERVICE     = 0, /**< Background service */
    COMPONENT_TYPE_DRIVER      = 1, /**< Hardware interface */
    COMPONENT_TYPE_APPLICATION = 2, /**< User-facing application */
} component_type_t;

/**
 * Component priority levels.
 */
typedef enum {
    COMPONENT_PRIORITY_IDLE     = 0,
    COMPONENT_PRIORITY_LOW      = 2,
    COMPONENT_PRIORITY_NORMAL   = 4,
    COMPONENT_PRIORITY_HIGH     = 6,
    COMPONENT_PRIORITY_CRITICAL = 7,
} component_priority_t;

/**
 * Component metadata and runtime state.
 *
 * This structure matches the Rust ComponentInfo struct exactly
 * for FFI compatibility.
 */
typedef struct {
    uint8_t name[COMPONENT_MAX_NAME];        /**< Null-terminated name */
    uint8_t version[COMPONENT_MAX_VERSION];  /**< Null-terminated version */
    uint8_t description[COMPONENT_MAX_DESC]; /**< Null-terminated description */
    uint8_t component_type;                  /**< component_type_t */
    uint8_t priority;                        /**< component_priority_t */
    uint8_t state;                           /**< component_state_t */
    uint8_t _pad;                            /**< Alignment padding */
    uint32_t task_id;                        /**< Associated task ID (0 = none) */
    uint32_t memory_kb;                      /**< Memory usage in KB */
    uint64_t switches;                       /**< Context switch count */
} component_info_t;

// =============================================================================
// System Lifecycle
// =============================================================================

/**
 * Initialize the component system.
 *
 * Must be called once during kernel boot before using component functions.
 *
 * @return 0 on success, -1 on error
 */
int component_system_init(void);

// =============================================================================
// Component Registration
// =============================================================================

/**
 * Register a new component.
 *
 * @param name Component name (null-terminated)
 * @param version Version string (null-terminated)
 * @param type Component type (0=service, 1=driver, 2=application)
 * @param priority Priority level (0-7)
 * @return Component index on success, -1 on error. A name that is registered
 *         already is an error: starts, stops and swaps go by name.
 */
int component_register(const char *name, const char *version,
                       uint8_t type, uint8_t priority);

/**
 * Unregister a component by index.
 *
 * @param index Component index from component_register()
 * @return 0 on success, -1 on error
 */
int component_unregister(uint32_t index);

// =============================================================================
// Component Query
// =============================================================================

/**
 * Get the number of registered components.
 *
 * @return Number of active components
 */
uint32_t component_count(void);

/**
 * Get component info by index.
 *
 * @param index Component index (0 to component_count()-1)
 * @param info Output parameter for component info
 * @return 0 on success, -1 on error
 */
int component_get_info(uint32_t index, component_info_t *info);

/**
 * Find a component by name.
 *
 * @param name Component name to search for
 * @return Component index if found, -1 if not found
 */
int component_find(const char *name);

/**
 * Record the task that runs a component. Unregistering the component, or
 * its state becoming COMPONENT_UNLOADED, ends the link.
 *
 * @param index Component index
 * @param task_id Task ID (0 = none)
 * @return 0 on success, -1 if no component is registered at index or another
 *         task runs it
 */
int component_set_task(uint32_t index, uint32_t task_id);

/**
 * Find the component that a task runs.
 *
 * @param task_id Task ID
 * @return Component index, or -1 if the task runs no registered component
 */
int component_find_by_task(uint32_t task_id);

// =============================================================================
// Runtime Operations
// =============================================================================

/**
 * Run a built-in component by name.
 *
 * Registers it in the component system, creates a task, and links them. A
 * component with its own start (slm-runner) goes through that instead.
 * Refuses while the component runs, or while a task it ran earlier is still
 * alive (starting or stopping). Starts, stops and hot swaps take turns: one
 * that finds another under way waits up to 3 s for it, then fails. Sleeps:
 * task context, no lock held.
 *
 * @param name Built-in component name (e.g., "counter", "echo", "listener")
 * @return Component index on success, -1 on error
 */
int component_run(const char *name);

#if defined(ENABLE_BOOT_TESTS)
/* Tests: whether a message waits in the echo mailbox, how many were printed
 * since boot, and a function called at these points (NULL: none). */
enum component_echo_point {
    COMPONENT_ECHO_LOOKS,       /* a sender, before it looks at the mailbox */
    COMPONENT_ECHO_SENT,        /* a sender, its message put in */
    COMPONENT_ECHO_PRINTS,      /* the echo task, before it prints a message */
};
bool component_echo_unread_for_test(void);
uint32_t component_echo_count_for_test(void);
void component_echo_hook_for_test(void (*hook)(enum component_echo_point));
#endif

/**
 * component_run without the component's own start: for that start itself
 * (slm_runner_start), which serializes its starts and stops.
 *
 * @return Component index on success, -1 on error
 */
int component_spawn(const char *name);

/**
 * Test hook: run the cleanup that a component task with `task_id` runs when
 * it is destroyed, against slot `idx`, as if that task had been spawned
 * there. Lets a test play a task from an earlier generation of a slot.
 *
 * @param idx Registry slot
 * @param task_id Task the cleanup speaks for
 */
void component_test_run_cleanup(int idx, uint32_t task_id);

/**
 * Take the turn that starts, stops and hot swaps take. For code that checks a
 * registry entry and then acts on it, and for a component's own start and
 * stop: those take this before any claim of their own, as a hot swap does.
 * Nests within a task. A task that is killed loses it. Sleeps up to 3 s: task
 * context, no lock held.
 *
 * @return true if taken: call component_op_release(). false if another task
 *         kept it; a message says which.
 */
bool component_op_claim(void);
void component_op_release(void);

/** How long component_stop() and a hot swap wait for a component's task to
 * end. slm-runner has its own, longer wait (slm_runner_stop). */
#define COMPONENT_STOP_TIMEOUT_MS 10000u

/** How long a hot swap waits for the new component to be COMPONENT_RUNNING. */
#define COMPONENT_START_TIMEOUT_MS 10000u

/**
 * Stop a component and wait until its task is gone.
 *
 * Asks the task to stop (state COMPONENT_UPDATING, or the component's own
 * stop), then waits, bounded, for the task's cleanup to free the registry
 * slot and its subscriptions. An entry that never had a task is just
 * unregistered. Sleeps: task context, no lock held.
 *
 * @param name Component name
 * @return 0 once it is gone. -1 if no such component is registered. -2 if it
 *         did not stop: it is still registered and still subscribed, the
 *         request stays, and it ends when its task next looks. Or the stop
 *         was refused (another start, stop or swap is under way, or it is the
 *         caller itself) and nothing changed.
 */
int component_stop(const char *name);

#if defined(ENABLE_BOOT_TESTS)
/** Tests: another COMPONENT_STOP_TIMEOUT_MS; 0 puts it back. */
void component_test_set_stop_timeout_ms(uint32_t ms);
/** Tests: make the next component start fail as if out of memory. */
void component_test_fail_next_spawn(void);
/** Tests: called in a hot swap after the old component's end and the export
 * of its state, before the new one's start. */
extern void (*component_test_swap_hook)(void);
/** Tests: called in a hot swap once the new component is RUNNING, before it
 * is subscribed to the saved topics. */
extern void (*component_test_replay_hook)(int new_idx);
/** Tests: called in a start once the registry entry names the new task,
 * before that task is queued. */
extern void (*component_test_link_hook)(void);
#endif

/**
 * Ask the running digit_classifier to return at its next mailbox poll
 * (within about 10 ms) instead of waiting out its 30 s idle timeout. For
 * tests; `component run digit_classifier` clears the request before it
 * queues the new task.
 */
void digit_classifier_request_exit(void);

/**
 * Topic sensor_monitor publishes its alerts on. At most 15 bytes: the
 * router refuses a longer name (#1397; it was "/alerts/threshold", 17
 * bytes, and every alert was refused).
 */
#define SENSOR_MONITOR_ALERT_TOPIC "/alerts/thresh"

/**
 * Hot-swap a running component with a new version.
 *
 * Saves the old component's topic subscriptions, stops it and waits for its
 * task to be gone (component_stop), then runs the new one, waits until it is
 * COMPONENT_RUNNING and subscribes it to the saved topics. The two never run
 * at the same time (#1174).
 *
 * Each failure prints what is left:
 *  - unknown names, a replacement that is already running, or another start,
 *    stop or swap under way: the old component is untouched;
 *  - the old one does not stop in time: as for component_stop() == -2, and
 *    the new one is not started;
 *  - the new one does not start, or ends or hangs before it is RUNNING: it is
 *    stopped, and neither runs. The old one is not restored: its task and its
 *    state are gone, and what kept the new one from starting (memory, usually)
 *    would stop a fresh old one too. If the new one can't be stopped either
 *    (it hangs, or it is a slm-runner still opening its session), it stays
 *    registered without the saved topics, and the message says so.
 *
 * A saved topic that the router refuses is named in a warning; the swap goes
 * on without it.
 *
 * @param old_name Name of the component to replace
 * @param new_name Name of the replacement component (built-in)
 * @return New component index on success, -1 on error
 */
int component_hot_swap(const char *old_name, const char *new_name);

// =============================================================================
// Stateful Hot-Swap
// =============================================================================

/**
 * Maximum state transfer buffer size for stateful hot-swap.
 */
#define COMPONENT_STATE_MAX 256

/**
 * State export callback type.
 * Called once the old component's task has ended, so that its state can't
 * change any more: the state must be in static storage. Called with a
 * spinlock held: it must not sleep, yield or print.
 * Should write serialized state into buf (up to COMPONENT_STATE_MAX bytes).
 * Returns number of bytes written, or -1 on error.
 */
typedef int (*component_state_export_fn)(uint8_t *buf, uint32_t max_size);

/**
 * Hot-swap with state transfer.
 *
 * component_hot_swap(), plus: once the old component has ended, the export
 * callback saves its state for the new one, which reads it with
 * component_get_swap_state(). If the callback fails, the new component
 * starts without state (a warning says so). The state is for the task this
 * swap starts and no other: one that never reads it leaves nothing behind
 * for a later start.
 *
 * @param old_name Name of the component to replace
 * @param new_name Name of the replacement component
 * @param export_fn Callback to export old component's state (may be NULL)
 * @return New component index on success, -1 on error
 */
int component_hot_swap_stateful(const char *old_name, const char *new_name,
                                component_state_export_fn export_fn);

/**
 * Take the state a stateful hot-swap saved for the calling task.
 * Called by the new component during initialization to import state.
 *
 * @param buf Output buffer to copy state into
 * @param max_size Size of output buffer
 * @return Number of bytes copied, or 0 if there is none for this task
 */
uint32_t component_get_swap_state(uint8_t *buf, uint32_t max_size);

// =============================================================================
// Direct Messaging
// =============================================================================

/**
 * Initialize direct messaging channels. Called during boot.
 */
void component_direct_init(void);

/**
 * Create a direct message channel between two components.
 * Bypasses topic routing for lower latency.
 *
 * @param sender_idx Sending component index
 * @param receiver_idx Receiving component index
 * @return Channel ID (>= 0) on success, -1 on error
 */
int component_direct_channel_create(int sender_idx, int receiver_idx);

/**
 * Send a message on a direct channel. Waits for acknowledgement.
 *
 * @param channel Channel ID from component_direct_channel_create()
 * @param data Message data
 * @param len Data length
 * @return 0 on success, -1 on invalid channel, -2 on timeout
 */
int component_direct_send(int channel, const char *data, uint32_t len);

/**
 * Check for a pending message on a direct channel.
 *
 * @param channel Channel ID
 * @return Pointer to message data, or NULL if no message
 */
const char *component_direct_receive(int channel);

/**
 * Acknowledge receipt of a direct message.
 *
 * @param channel Channel ID
 */
void component_direct_ack(int channel);

// =============================================================================
// State Management
// =============================================================================

/** component_transition() errors. Nothing was changed. */
#define COMPONENT_ERR_NONE       -1  /**< No component at the index */
#define COMPONENT_ERR_OWNER      -2  /**< Another task (or none) runs it */
#define COMPONENT_ERR_TRANSITION -3  /**< Not an allowed transition */

/**
 * Change a component's state. The only way to change it (#1876): the
 * registry checks the owner and the transition in one step.
 *
 * Allowed (ComponentState::can_become, runtime/src/component/state.rs):
 *   Loaded       -> Initializing
 *   Initializing -> Running, Updating, Terminating
 *   Running      -> Updating, Terminating
 *   Updating     -> Terminating
 *   any of them  -> Unloaded (frees the slot, ends the task link)
 * Running needs a task: refused for task_id 0.
 *
 * @param index Component index
 * @param task_id Task that runs the component, as in component_info_t
 *                (0 while it has none). A component that another task runs
 *                now, such as a replacement at the same index, is refused.
 * @param state New state (component_state_t value)
 * @return 0 on success, or a COMPONENT_ERR_* value
 */
int component_transition(uint32_t index, uint32_t task_id, uint8_t state);

/**
 * component_transition() for the calling task's own component.
 *
 * A component's entry function sets COMPONENT_RUNNING once everything in its
 * start-up that can fail has worked, and must return at once if that is
 * refused: it was asked to stop before it ran.
 */
int component_set_own_state(uint32_t index, uint8_t state);

/**
 * Whether a task runs the component at index and it is COMPONENT_RUNNING.
 *
 * @return 1 if so, else 0
 */
int component_is_running(uint32_t index, uint32_t task_id);

/**
 * Whether the calling task should go on running the component at index. A
 * component's main loop checks it at least every few seconds and ends when
 * it returns false: the component was asked to stop, or was unregistered.
 */
bool component_keep_running(uint32_t index);

/**
 * Get state name as string.
 *
 * @param state Component state value
 * @return Human-readable state name
 */
const char *component_state_name(component_state_t state);

/**
 * Get component type name as string.
 *
 * @param type Component type value
 * @return Human-readable type name
 */
const char *component_type_name(component_type_t type);

#endif /* COMPONENT_H */
