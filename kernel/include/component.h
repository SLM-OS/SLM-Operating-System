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
    COMPONENT_LOADED      = 0,  /**< Binary loaded into memory */
    COMPONENT_INITIALIZING = 1, /**< Init function running */
    COMPONENT_RUNNING     = 2,  /**< Active and processing */
    COMPONENT_SUSPENDED   = 3,  /**< Temporarily paused */
    COMPONENT_UPDATING    = 4,  /**< Being replaced by new version */
    COMPONENT_TERMINATING = 5,  /**< Shutdown in progress */
    COMPONENT_UNLOADED    = 6,  /**< Resources freed */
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
 * @return Component index on success, -1 on error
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
 * @return 0 on success, -1 if no component is registered at index
 */
int component_set_task(uint32_t index, uint32_t task_id);

/**
 * End a task's link to a component. Does nothing if the component at index
 * is linked to another task (a replacement that reused the index).
 *
 * @param index Component index
 * @param task_id Task whose link ends
 */
void component_clear_task(uint32_t index, uint32_t task_id);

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
 * alive (starting or stopping).
 *
 * @param name Built-in component name (e.g., "counter", "echo", "listener")
 * @return Component index on success, -1 on error
 */
int component_run(const char *name);

#if defined(ENABLE_BOOT_TESTS)
/* Tests: whether a message waits in the echo mailbox, how many were taken
 * since boot, and a function that each sender calls before it looks at the
 * mailbox (NULL: none). */
bool component_echo_unread_for_test(void);
uint32_t component_echo_count_for_test(void);
void component_echo_send_hook_for_test(void (*hook)(void));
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
 * Saves the old component's topic subscriptions, unregisters the old
 * component, runs the new one, and re-subscribes to the saved topics.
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
 * State transfer buffer for stateful hot-swap.
 *
 * During component_hot_swap_stateful(), the old component's state_export
 * callback fills this buffer. The new component reads it via
 * component_get_swap_state() during initialization.
 */
typedef struct {
    uint8_t data[COMPONENT_STATE_MAX];  /**< Serialized component state */
    uint32_t size;                       /**< Bytes written (0 = no state) */
    int valid;                           /**< 1 if state was exported */
} component_swap_state_t;

/**
 * State export callback type.
 * Called on the old component before teardown.
 * Should write serialized state into buf (up to COMPONENT_STATE_MAX bytes).
 * Returns number of bytes written, or -1 on error.
 */
typedef int (*component_state_export_fn)(uint8_t *buf, uint32_t max_size);

/**
 * Hot-swap with state transfer.
 *
 * Calls the export callback on the old component, saves state + subscriptions,
 * tears down old, starts new, restores subscriptions. New component retrieves
 * state via component_get_swap_state().
 *
 * @param old_name Name of the component to replace
 * @param new_name Name of the replacement component
 * @param export_fn Callback to export old component's state (may be NULL)
 * @return New component index on success, -1 on error
 */
int component_hot_swap_stateful(const char *old_name, const char *new_name,
                                component_state_export_fn export_fn);

/**
 * Get the state buffer from the most recent stateful hot-swap.
 * Called by the new component during initialization to import state.
 *
 * @param buf Output buffer to copy state into
 * @param max_size Size of output buffer
 * @return Number of bytes copied, or 0 if no state available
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

/**
 * Set component state.
 *
 * Valid state transitions:
 *   Loaded -> Initializing -> Running
 *   Running <-> Suspended
 *   Running -> Updating -> Running
 *   Any -> Terminating -> Unloaded
 *
 * @param index Component index
 * @param state New state (component_state_t value)
 * @return 0 on success, -1 on error
 */
int component_set_state(uint32_t index, uint8_t state);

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
