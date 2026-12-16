# Lua Scripting — Fact Sheet

In-kernel Lua 5.4.7 with kernel bindings and a REPL. Usage, return values and
limits of each function are in [`lua.md`](../lua.md).

## Matrix

| Sub-capability | QEMU (ARM64) | Pi 5 | Jetson | x86-64 |
|---|---|---|---|---|
| Interpreter | ✅ Lua 5.4.7, 32-bit integers and floats | Same | Same | Same |
| Open libraries | base, `table`, `string`, `math` | Same | Same | Same |
| REPL (`lua`, `lua-admin`) | ✅ | ✅ | ✅ | ✅ |
| One-liner (`lua -e "code"`) | ✅ | ✅ | ✅ | ✅ |
| Script file (`lua <path> [args]`) | ✅ up to 32766 bytes | Same | Same | Same |
| State lifetime | One state per command; the plain `lua` REPL of a remote session keeps its state until the session closes | Same | Same | Same |
| Safe surface (`lua_slm_newstate()`) | `slm_lib_safe` and `slm.camera` | Same | Same | Same |
| Admin surface (`lua_slm_newstate_admin()`) | Adds `slm_lib_admin`, the camera setters and `slm.hailo` | Same | Same | Same, without `slm.hailo` |
| Lua-defined tasks (`task_create`) | ✅ up to 16, each with its own safe-surface state | Same | Same | Same |
| Message callbacks (`msg_subscribe`) | ✅ 32 subscriptions over all states, run at yield points | Same | Same | Same |
| Real camera behind `slm.camera` | Mock frame only | Mock frame only | ✅ IMX219 | Mock frame only |
| Hailo-8L behind `slm.hailo` | Reports not available | Loads; inference does not complete (frozen, [ADR 0017](../adr/0017-hailo-path.md)) | Reports not available | No table |
| Demo scripts in `/mnt/files` | ✅ embedded, written at boot | Same | Same | Same |
| Lua tests in `make test` | ✅ `kernel/tests/test_lua.c` | Runs in the test kernel | Runs in the test kernel | Not built |

## Bindings

Registered in `kernel/src/lua_slm.c`. The set is the same on every platform
except as noted.

| Table | Functions |
|---|---|
| Safe bindings (`slm_lib_safe`) | `print`, `uptime`, `uptime_us`, `mem_stats`, `tasks`, `sleep`, `yield`, `version`, `cpu_count`, `cpu_id`, `component_count`, `component_list`, `component_find`, `model_stats`, `model_find`, `msg_publish`, `msg_publish_priority`, `msg_subscribe`, `msg_unsubscribe`, `msg_drain`, `sched_policy`, `sched_stats`, `sched_policy_list`, `ai_sched_stats`, `ai_sched_decision`, `sched_aitrace_stats`, `sched_decision_rate`, `latency_histogram`, `gpu_use_get`, `gpu_use_status`, `eviction_decision_rate`, `inference_rate`, `telemetry_publish`, `telemetry_subscribe`, `telemetry_unsubscribe`, `telemetry_stats`, `model_engines`, `model_meta`, `cpu_info`, `term_size`, `vmm_stats`, `ipc_stats`, `eviction_policy`, `eviction_stats`, `model_list`, `model_info`, `infer_stats`, `infer_batch_status`, `gpu_status`, `read_line`, `try_getc`, `telnetd_status`, `telnetd_sessions`, `telemetryd_status`, `telemetryd_sessions` |
| Admin bindings (`slm_lib_admin`) | `component_run`, `component_hot_swap`, `component_hot_swap_stateful`, `model_infer`, `model_infer_bytes`, `model_infer_file`, `model_load_mnist`, `model_pin`, `model_preload`, `model_preload_wait`, `model_unpin`, `model_bench`, `model_load`, `model_swap`, `gpu_run_mnist`, `gpu_set_mnist_input`, `gpu_set_mnist_input_fill`, `gpu_use_set`, `model_launch`, `infer_batch_mode`, `infer_batch_config`, `infer_stress`, `sched_set_policy`, `sched_aitrace_start`, `sched_aitrace_stop`, `sched_aitrace_clear`, `sched_aitrace_dump`, `task_migrate`, `task_create`, `task_kill`, `task_set_priority`, `task_pin`, `eviction_set_policy`, `eviction_model_status`, `eviction_model_load`, `eviction_model_activate`, `eviction_model_rollback`, `eviction_model_clear`, `sched_model_status`, `sched_model_load`, `sched_model_activate`, `sched_model_rollback`, `sched_model_clear`, `shell_exec`, `telnetd_start`, `telnetd_stop`, `telnetd_kick`, `telemetryd_start`, `telemetryd_stop`, `telemetryd_kick`, `http_get` |
| `slm.camera` (safe) | `bayer_stats`, `imx219_capture_status`, `open`, `capture`, `close`, `preprocess_mnist`, `flatfield_capture`, `flatfield_clear`, `flatfield_valid`, `flatfield_get`, `flatfield_anchor` |
| `slm.camera` (admin) | `imx219_set_gain`, `imx219_get_gain`, `imx219_set_exposure`, `imx219_get_exposure`, `imx219_session_reset` |
| `slm.hailo` (admin), not on x86-64 | `load`, `infer`, `unload`, `status` |

- `sched_aitrace_*` exist only with `AI_SCHED=ON`, and `telnetd_*`,
  `telemetryd_*` and `http_get` only with networking.
- `telemetry_publish`, `telemetry_subscribe` and `telemetry_unsubscribe` are
  aliases of the `msg_*` functions.
- `model_launch` uses the engine registry, whose working engines are `raw` and
  `mnist`. Language models have no binding; they run through the `slm` shell
  command.

## Skipped / Blocked

- **Trust boundary:** the split keeps scripts on the safe surface away from
  the mutating functions. It does not authenticate anyone: every shell
  session, including telnet, can run `lua-admin`. Bytecode is not verified.
- **`debug`, `os`, `io`, `package`, `coroutine`, `utf8`:** not opened.
- **LuaJIT or another VM:** not in scope.
- **Reloading a running script:** not supported; run it again.

## See also

- [`lua.md`](../lua.md)
- `kernel/src/lua_slm.c`, `kernel/src/lua_shell.c`, `kernel/src/lua_stubs.c`
- `test_slm_safe_state_lacks_admin_bindings` in `kernel/tests/test_lua.c`:
  the safe surface does not reach admin functions or `slm.hailo`

*Last updated: 15 December 2026*
