# Components: Concepts and a First Component

The component system and how to add a component to it. It replaces the
earlier `components.md` (concepts) and `component-development.md` (guide),
which now point here. It assumes a working build ([`../setup.md`](../setup.md),
[`../building.md`](../building.md)) and the QEMU shell
([`../getting-started.md`](../getting-started.md)). The component system's
status per platform is in
[`../fact-sheets/components.md`](../fact-sheets/components.md).

---

## What a component is

A component is a named, versioned unit of kernel code that runs as its own
task, talks to other components through a topic-based publish/subscribe
message router, and can be stopped, started and hot-swapped while the system
runs. Components are kernel code: they run at the kernel's exception level,
with no isolation from each other or from the kernel. Built-in components are
C functions compiled into the image and listed in the `builtin_components[]`
table in `kernel/src/component_runtime.c`; there is no loader for component
binaries.

The parts:

| Part | Where | Role |
|---|---|---|
| Registry | `runtime/src/component/` (Rust), `kernel/include/component.h` (C API) | Up to 16 registered components (`COMPONENT_MAX_COUNT`): name (31 characters), version, type, priority, state, task id |
| Built-in table and runtime | `kernel/src/component_runtime.c` | The six built-ins, `component_run()`, hot swap, direct channels |
| Message router | `runtime/src/msg_router.rs`, declarations in `kernel/include/slm_ffi.h` | Topics, subscriptions and per-subscriber mailboxes ([`../ipc.md`](../ipc.md)) |
| Shell | `kernel/src/shell_component.c` | The `component` and `msg` commands |
| Lua | `kernel/src/lua_slm.c` | `slm.component_*` and `slm.msg_*` ([`../lua.md`](../lua.md)) |

`runtime/src/component/manifest.rs` holds a key-value manifest parser
(`name=`, `version=`, `type=`, `priority=`) from the original design for
loadable components; nothing calls it outside its own tests. The VFS creates
an empty `/components/` directory for the same reason.

### Built-in components

`component builtins` lists them:

| Name | Type | Priority | What it does |
|---|---|---|---|
| `counter` | service | normal | Counts to 10 at 500 ms intervals, then exits |
| `echo` | service | idle | Echoes a message sent with `component send <msg>` (shared mailbox) |
| `listener` | service | idle | Prints every message on topic `events` |
| `sensor_monitor` | service | idle | Reads integers on `/sensors/data`; above 50 it publishes an alert on `/alerts/thresh` |
| `digit_classifier` | application | idle | On each message on `/input/digits`, runs the MNIST model and publishes `class=<n>` on `/output/class` |
| `slm-runner` | application | idle | Language-model service: prompts on `/slm/prompt`, tokens out on `/slm/token` ([`slm-component.md`](slm-component.md)) |

The services that wait for messages exit after 30 s with none (60 s for
`echo`).

`sensor_monitor`'s alert topic was `/alerts/threshold` until #1397: 17
bytes, over the router's 15-byte limit (next section), so every alert was
refused. It is `SENSOR_MONITOR_ALERT_TOPIC` in `component.h` now, and a
`static_assert` in `component_runtime.c` keeps it within the limit.

### Lifecycle

A component's state is one of `COMPONENT_LOADED`, `_INITIALIZING`,
`_RUNNING`, `_SUSPENDED`, `_UPDATING`, `_TERMINATING` and `_UNLOADED`
(`component.h`). `_SUSPENDED` is reserved: nothing sets it.

| State | Set when | By |
|---|---|---|
| `COMPONENT_LOADED` | Registered | `component_register()` |
| `COMPONENT_INITIALIZING` | After registration, before the task starts | `component_run()` |
| `COMPONENT_RUNNING` | The entry function's start-up has worked | The entry function |
| `COMPONENT_UPDATING` | The component is asked to stop | `component_stop()`, hot swap |
| `COMPONENT_TERMINATING` | The entry function is about to return | The entry function |
| `COMPONENT_UNLOADED` | The task has exited, or was killed | The cleanup callback `component_run()` installed, which first removes every subscription the component held. The registry slot is free from here on |

`component_transition(index, task_id, state)` is the only way to change a
state (#1876). It checks two things and changes nothing if either fails:

- **the owner:** the registry slot holds the id of the task that runs the
  component (0 while there is none), and only a caller that names that task is
  accepted (`COMPONENT_ERR_OWNER`). A task whose component was unregistered
  can't touch the next component at the same index;
- **the transition** (`COMPONENT_ERR_TRANSITION`):

| From | To |
|---|---|
| `LOADED` | `INITIALIZING` |
| `INITIALIZING` | `RUNNING`, `UPDATING`, `TERMINATING` |
| `RUNNING` | `UPDATING`, `TERMINATING` |
| `UPDATING` | `TERMINATING` |
| any of these | `UNLOADED` |

`RUNNING` also needs a task id in the entry. Each registered name is unique:
`component_register()` refuses one that is in use.

An entry function uses two wrappers that name the calling task:
`component_set_own_state(index, state)` and `component_keep_running(index)`,
which is false once the component was asked to stop or was unregistered.

`component_stop(name)` asks a component to stop and waits, up to 10 s
(`COMPONENT_STOP_TIMEOUT_MS`), until its task and its registry entry are gone.
A component that serializes its own starts and stops sets `.stop` in the table
and is stopped through that (`slm-runner`; its state stays `RUNNING` while the
stop is pending).

Starts, stops and hot swaps take turns. One that finds another under way waits
up to 3 s for it, then prints `Another component start, stop or swap is under
way` and fails without changing anything. So do `component register`,
`component unregister` and `slm runner start` and `stop`. A task killed in the
middle of one does not keep the others out.

`component run <name>` (or `component_run()`):

1. if the table entry sets `.run`, calls that instead and stops here (a
   component that serializes its own starts and stops, such as `slm-runner`,
   spawns itself with `component_spawn()`, which runs steps 2 to 5);
2. refuses a component that is running, or whose earlier task is still alive
   in any other state (starting or stopping); an entry without a task
   (registered by hand, or its start was killed) is replaced;
3. if the entry sets `.model_name`, makes sure that model is loaded first:
   it waits up to 2 s for an in-flight `model preload`, otherwise loads it
   itself (`mnist`, or a model file by its path), also when that preload
   fails or is killed. If the model can't be loaded, the start fails with a
   `[WARN]` line. A preload still loading after the 2 s is left to finish: no
   second load is started, the start fails the same way, and it can be tried
   again later. So it does while four preloads of other models are loading;
4. registers the component and sets it to `INITIALIZING`;
5. creates the task at the component's priority, pinned to CPU 0 (where the
   shell runs), and links the task to the registry slot.

### Messages

The router keeps up to 16 topics with up to 4 subscribers each, plus up to 8
wildcard subscriptions (a topic ending in `*` matches every topic with that
prefix, for example `/sensors/*`). Limits:

- **Topic names:** at most 15 bytes. Longer names are refused on subscribe and
  on publish (#69), with `[msg] ... topic name too long (max 15 bytes)` on the
  console. A buffer passed to `msg_router_receive()` for the topic needs
  `MSG_ROUTER_TOPIC_LEN` (16) bytes.
- **Messages:** at most 511 bytes; a longer publish is refused.
- **Delivery:** each subscriber has one mailbox slot. `msg_router_publish`
  waits up to 5 s for a subscriber that has not acknowledged its previous
  message; `msg_router_publish_nowait` drops and counts instead, and
  `msg_router_publish_reliable` reports per subscriber.
  `msg_router_publish_priority` adds a priority: a subscriber with several
  pending messages receives the highest first. A publisher that subscribes
  to its own topic uses `msg_router_publish_from`, so it is not waited on for
  its own copy (`slm.msg_publish` does this).

Two components can also talk over a direct channel, which bypasses the
topics: `component_direct_channel_create()`, `_send()`, `_receive()` and
`_ack()` (`component.h`).

### Hot swap

`component swap <old> <new>` (`component_hot_swap()`) replaces a running
component with another built-in (or a fresh instance of the same one) and
moves its topic subscriptions to the new one (exact topics; a wildcard
subscription is not moved, #1879); nothing else carries over. The steps:

1. check that the new name is a built-in and is not already running;
2. save the old component's subscriptions;
3. ask the old component to stop and wait until its task is gone, as
   `component_stop()` does. The two never run side by side: the new one usually
   gets the same registry index, and until #1174 the old task went on taking
   its messages;
4. start the new component and wait, up to 10 s
   (`COMPONENT_START_TIMEOUT_MS`), until it is `RUNNING`;
5. subscribe it to the saved topics. One that the router refuses is named in a
   warning, and the swap goes on without it.

Messages published between steps 3 and 5 reach no subscriber and are not kept.

What a failed swap leaves is printed, and is one of these:

| Failure | Old component | New component |
|---|---|---|
| Unknown name, the new one is already running, or another start, stop or swap is under way | Untouched | As it was |
| The old one does not stop within the limit | Registered and subscribed, state `UPDATING` (`slm-runner`: `RUNNING`); it ends when its task next checks | Not started |
| The new one does not start, or ends or hangs before it is `RUNNING` | Gone, with its subscriptions. It is not restored: its task and state no longer exist, and what stopped the new one (usually memory) would stop it too | Stopped and not registered. Exception: one that can't be stopped either (it hangs, or it is an `slm-runner` still opening its session) stays registered, without the saved topics; the swap says so |

`component_hot_swap_stateful()` (Lua `slm.component_hot_swap_stateful`, admin
only) also passes up to 256 bytes of state: between steps 3 and 4 the old
component's export callback fills a buffer, and the new one reads it with
`component_get_swap_state()` when it starts (`sensor_monitor` carries its alert
count this way). The buffer belongs to the task that this swap starts; a
component that never reads it leaves nothing for a later start. If the export
fails, the new component starts without state and a warning says so.

---

## Commands

```
component list                              Registered components and their states
component builtins                          The built-in table
component run <name>                        Start a built-in
component swap <old> <new>                  Hot-swap, keeping subscriptions
component send <msg>                        Send a message to the echo service
component register <name> <version> <type>  Register an entry by hand (no task)
component unregister <index>                Remove a registry entry no task runs
component status <name|index>               One component's details

msg send <topic> <data>                     Publish
msg list                                    Topics and subscribers
msg subscribe <topic> <idx>                 Subscribe component <idx> to a topic
```

A session in QEMU (`make run`):

```
slmos> component run listener
Component 'listener' v1.0 started (idx=0, task=9)
slmos> [listener] Started (component 0), subscribed to 'events'
msg send events hello
[listener] [events] "hello" (msg #1)
Message delivered to 1 subscriber(s)
slmos> msg list
Message Router (1 topics):
  Topic 'events' (1 subscribers):
    → component 'listener' (idx 0)
slmos> component list
Registered Components: 1
  Idx  Name                 Version   Type        State       Pri
  ---  ----                 -------   ----        -----       ---
    0  listener             1.0       service     running     idle
```

`listener` exits 30 s after its last message. The same steps from Lua, with
the hot swap, are `lua-admin /mnt/files/demo.lua`
([`../getting-started.md`](../getting-started.md#the-demo)).

`digit_classifier` is driven the same way. Continuing the session above,
from the same boot:

```
slmos> uptime
Uptime: 0:00:04
slmos> component run digit_classifier
[component] Model 'mnist' ready (idx 0) for digit_classifier
Component 'digit_classifier' v1.0 started (idx=1, task=10)
slmos> [digit_classifier] Started with model at slot 0
uptime
Uptime: 0:00:05
slmos> msg send /input/digits go
Message delivered to 1 subscriber(s)
slmos> [digit_classifier] Predicted class: 5
msg list
Message Router (2 topics):
  Topic 'events' (1 subscribers):
    → component 'listener' (idx 0)
  Topic '/input/digits' (1 subscribers):
    → component 'digit_classifier' (idx 1)
slmos> component list
Registered Components: 2
  Idx  Name                 Version   Type        State       Pri
  ---  ----                 -------   ----        -----       ---
    0  listener             1.0       service     running     idle
    1  digit_classifier     1.0       application running     idle
```

The model runs on an all-zero input, so the class is always 5. Before #1491
the shell went silent here: `digit_classifier` ran at `NORMAL` and polled with
`yield()`, so a command typed after `component run` was read only after its
30 s idle timeout, and a `msg send` then reached no running component. It
now sleeps 10 ms between mailbox polls and runs at `IDLE`. The test
`test_digit_classifier_leaves_cpu0_to_the_shell` (`kernel/tests/test_lua.c`)
checks that a task at the shell's priority on CPU 0 keeps running while it
waits, and the round trip above.

---

## Writing a component

The steps below add a built-in that watches temperature readings and
publishes an alert above a threshold. The code goes into
`kernel/src/component_runtime.c`, next to the existing entry functions, so it
can use that file's static helpers. There is no separate build step: the
component is part of the kernel.

### 1. The entry function

```c
static void temp_alert_entry(void *arg)
```

`arg` is the component's registry index, cast through `uintptr_t`. The
function does what can fail first, then sets `COMPONENT_RUNNING` (a hot swap
takes that to mean the start worked), and sets `COMPONENT_TERMINATING` before it
returns. Its loop ends when `component_keep_running()` turns false; the cleanup
callback does the rest:

```c
static void temp_alert_entry(void *arg)
{
    int comp_idx = (int)(uintptr_t)arg;
    if (msg_router_subscribe("/sensors/temp", comp_idx) != 0) {  /* 13 bytes: limit is 15 */
        uart_puts("[temp_alert] Failed to subscribe\r\n");
        component_set_own_state((uint32_t)comp_idx, COMPONENT_TERMINATING);
        return;
    }
    if (component_set_own_state((uint32_t)comp_idx, COMPONENT_RUNNING) != 0) {
        return;                                   /* asked to stop before it ran */
    }
    uart_puts("[temp_alert] Started, watching /sensors/temp\r\n");

    int alerts = 0;
    uint64_t start = hw_timeout_start();

    /* Exit after 60 s with no message, or when asked to stop. */
    while (!hw_timeout_expired(start, 60) && component_keep_running((uint32_t)comp_idx)) {
        char topic_buf[MSG_ROUTER_TOPIC_LEN];
        const char *data = msg_router_receive(comp_idx, topic_buf);

        if (data) {
            int value = 0;
            for (int i = 0; i < 10 && data[i] >= '0' && data[i] <= '9'; i++) {
                value = value * 10 + (data[i] - '0');
            }
            msg_router_ack(comp_idx);             /* frees the mailbox slot */

            if (value > 80) {
                msg_router_publish((const uint8_t *)"/alerts/temp",
                                   (const uint8_t *)"HIGH TEMP");
                alerts++;
                uart_printf("[temp_alert] HIGH: %d (alert #%d)\r\n", value, alerts);
            }
            start = hw_timeout_start();           /* restart the idle timeout */
        } else {
            task_sleep_ms(10);                    /* idle: give CPU 0 away */
        }
    }

    uart_printf("[temp_alert] Exiting (%d alerts)\r\n", alerts);
    component_set_own_state((uint32_t)comp_idx, COMPONENT_TERMINATING);
}
```

Points that matter:

- **Check `component_keep_running()` at least every few seconds.** It is how a
  hot swap stops the component. One that doesn't look within 10 s
  (`COMPONENT_STOP_TIMEOUT_MS`) makes the swap fail.
- **Ack every message** with `msg_router_ack()` once it is processed. Until
  then the slot stays full and publishers to this component wait (up to 5 s
  each).
- **Sleep when idle.** `task_sleep_ms()` in the empty branch gives CPU 0 to
  the shell and every other task there, whatever their priority, until the
  next poll. The router has no blocking receive, so a 10 ms poll is the
  pattern (`digit_classifier`, `slm-runner`). A `yield()` there only lets
  tasks of the same or higher priority run (see Priority below), and a loop
  with neither holds CPU 0 until the next timer tick.
- **Time with the hardware counter.** `hw_timeout_start()` and
  `hw_timeout_expired(start, seconds)` read the architectural counter
  (`timer_get_count()`), which runs whatever the interrupt state. The
  `pit_ticks` global that older examples used is bumped by every CPU's tick,
  so on ARM64 it is not wall time.
- **Keep topics to 15 bytes.** Both topics here fit; a longer name fails at
  subscribe or publish.
- Kernel C rules apply: C23 without GNU extensions, no libc headers, braces on
  every body ([`../../kernel/CLAUDE.md`](../../kernel/CLAUDE.md),
  [`../code-review-standards.md`](../code-review-standards.md)).

### 2. The table entry

Add the component to `builtin_components[]` in the same file:

```c
{
    .name = "temp_alert",
    .version = "1.0",
    .description = "Temperature threshold alerting",
    .type = COMPONENT_TYPE_SERVICE,
    .priority = COMPONENT_PRIORITY_IDLE,
    .entry = temp_alert_entry,
},
```

| Field | Type | Meaning |
|---|---|---|
| `name` | `const char *` | Unique; used by `component run <name>` (at most 31 characters) |
| `version` | `const char *` | Free-form, at most 15 characters |
| `description` | `const char *` | Shown by `component builtins` |
| `type` | `uint8_t` | `COMPONENT_TYPE_SERVICE`, `_DRIVER` or `_APPLICATION` |
| `priority` | `uint8_t` | `COMPONENT_PRIORITY_IDLE` (0), `_LOW` (2), `_NORMAL` (4), `_HIGH` (6), `_CRITICAL` (7); the task's scheduling priority |
| `entry` | `component_entry_t` | The entry function |
| `model_name` | `const char *` | Optional: an ONNX model that must be loaded before the task starts (only `"mnist"` can be loaded automatically; any other must already be loaded) |
| `run` | `int (*)(void)` | Optional: the component's own start, called by `component run` instead of the default spawn; it spawns with `component_spawn()` and returns the registry index or -1 |
| `stop` | `int (*)(void)` | Optional: the component's own stop, called by `component_stop()` and a hot swap instead of the state change; it waits for the task to end and returns 0, or a negative value |

Priority: `IDLE` is the shell's own priority, so the component and the shell
take turns on CPU 0. A higher priority runs before the shell whenever it is
ready, so a component at `NORMAL` or above makes the shell unresponsive until
it blocks (sleeps, waits) or exits. `yield()` does not help: the scheduler picks
the higher-priority task again. That is how `digit_classifier` starved the
shell until #1491: it ran at `NORMAL` and polled with `yield()`, so commands
typed after `component run digit_classifier` were read only after its 30 s
idle timeout. A component that waits for messages runs at `IDLE`, as
`temp_alert` above, `listener`, `digit_classifier` and `slm-runner` do. A
publisher above `IDLE` has one more trap: `msg_router_publish` waits for each
subscriber's ack with `yield()`, so a lower-priority subscriber on CPU 0 does
not run during that wait and the publish times out after 5 s.

### 3. Inference, if the component needs a model

```c
int model_idx = rust_model_find("mnist");          /* registry index, or -1 */
if (model_idx < 0) {
    uart_puts("[my_component] model not loaded\r\n");
    component_set_own_state((uint32_t)comp_idx, COMPONENT_TERMINATING);
    return;
}
int cls = rust_infer_classify((uint32_t)model_idx); /* argmax of the output, or < 0 */
```

`rust_infer_classify()` runs the model on an all-zero input and returns the
argmax as an integer, which keeps floating point out of kernel C.
`rust_infer(index, in, in_len, out, out_len)` takes an FP32 input and returns
the FP32 output. Both are declared in `kernel/include/slm_ffi.h`; the FFI is in
[`../ffi.md`](../ffi.md), and the ONNX operators the engine supports are in
[`../onnx-support.md`](../onnx-support.md). Setting `.model_name` in the table
entry loads the model before the task starts. `digit_classifier` is the full
example.

### 4. Build and try it

```bash
make run
```

```
slmos> component builtins
slmos> component run temp_alert
slmos> msg send /sensors/temp 75
slmos> msg send /sensors/temp 95
slmos> component list
```

The second message prints `[temp_alert] HIGH: 95 (alert #1)`.

### 5. Test it

Add the component's tests to the boot-test suites in `kernel/tests/`:
`test_component.c` covers the registry, stopping and hot swap, and `test_msg_router.c` and the
integration tests the router and the built-ins. Run them with `make test`.
How suites are written and registered is in [`../testing.md`](../testing.md).

---

## Source files

| File | Contents |
|---|---|
| `kernel/src/component_runtime.c` | The built-in table and entry functions, `component_run()`, hot swap, direct channels |
| `kernel/include/component.h` | Types, states, priorities, the C API |
| `kernel/include/slm_ffi.h` | Router and inference declarations |
| `kernel/src/shell_component.c` | `component` and `msg` shell commands |
| `runtime/src/component/` | Rust registry (`registry.rs`), types (`state.rs`), FFI (`mod.rs`), manifest parser (`manifest.rs`) |
| `runtime/src/msg_router.rs` | Message router |
| `kernel/tests/test_component.c` | Registry, stop and hot-swap tests |

---

*Last updated: 25 December 2026*
