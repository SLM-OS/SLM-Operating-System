# Components: Fact Sheet

Component system (lifecycle, hot swap, message routing) and the EL0 user-task
path it may one day run on. Concepts and how to write a component:
[`../tutorials/component.md`](../tutorials/component.md).

## Matrix

| Sub-capability | QEMU (ARM64) | Pi 5 | Jetson | x86-64 |
|---|---|---|---|---|
| Component model | Kernel-mode tasks registered by name in a 16-slot registry; six built-ins compiled in | Same | Same | Same |
| Lifecycle | States `LOADED`, `INITIALIZING`, `RUNNING`, `SUSPENDED` (reserved, unused), `UPDATING` (asked to stop), `TERMINATING`, `UNLOADED`; a built-in goes `INITIALIZING` → `RUNNING` → `TERMINATING` → `UNLOADED`. One function changes them (`component_transition`), and only for the task that runs the component and along the allowed transitions (#1876) | Same | Same | Same |
| Hot swap | ✅ `component swap`: the old task is stopped and gone before the new instance starts (#1174); subscriptions to exact topics move to it; stateful swap passes up to 256 bytes to that instance only (`component_hot_swap_stateful`) | ✅ | ✅ | ✅ |
| Cleanup of a reused slot | A task's cleanup frees the slot and its subscriptions only while the slot still names that task | Same | Same | Same |
| Built-in components | `counter`, `echo`, `listener`, `sensor_monitor`, `digit_classifier`, `slm-runner` | Same | Same | Same |
| EL0 task creation | `task_create_user` (inline EL0 entry, #697) and `task_create_user_elf` (embedded ELF, #734) | Same | Same | ❌ not built for x86-64 (no CPL 3 task path) |
| EL0 syscalls | `SYS_EXIT`, `SYS_YIELD`, `SYS_SEND`, `SYS_RECV`, `SYS_INFER`, `SYS_SLEEP`, `SYS_LOG`, `SYS_TOUCH_BLOCK`, `SYS_MMAP`, `SYS_MUNMAP` (#731) (`kernel/include/syscall.h`, `SYS_MAX` 10) | Same | Same | ❌ |
| Per-task user address space | ✅ `TTBR0_EL1` switched per task (#728) | ✅ | ✅ | ❌ |
| Per-task ASID | ✅ TLBI on slot recycle, no flush on switch (#738) | ✅ | ✅ | ❌ |
| EL0 hardware verification | ✅ `usertest`, `mmaptest`, `userelf` shell commands | ✅ verified on pi-5-2 (cooperative and hardware preemption) | ✅ verified on jetson-nano-2, all three after UEFI-direct (2026-12-02, #1313; earlier also after the kexec boot removed in ADR 0018, #1079) | ❌ commands not built |
| EL0 dynamic memory | ✅ `SYS_MMAP` returns a user VA; faults are served from PMM-owned pages | ✅ | ✅ | ❌ |
| Shell | `component list/builtins/run/swap/send/register/unregister/status`, `msg send/list/subscribe`, plus `run/usertest/mmaptest/userelf` for EL0 programs | Same | Same | Same, without the EL0 commands (`run` prints an error) |
| Lua bindings | `slm.component_count`, `component_list`, `component_find`; admin only (`lua-admin`): `slm.component_run`, `component_hot_swap`, `component_hot_swap_stateful` | Same | Same | Same |
| Message routing | 16 topics, 4 subscribers each, topic names up to 15 bytes, messages up to 511 bytes | Same | Same | Same |
| Monitoring | `component list` and `component status`; component tasks appear in `tasks` and `top` | Same | Same | Same |
| Demo | `slmos> lua-admin /mnt/files/demo.lua` (alerts on `/alerts/thresh` since #1397) | Same | Same | Same |

## What landed (April to May 2026)

- **#697 (PR-4): EL0 smoke task on Pi 5 hardware.** `task_create_user` runs
  an EL0 task with its own page table; checked by the `usertest` command.
- **#728: per-page PMM ownership and `vmm_user_unmap_page`.** The base for
  safe user-VA teardown.
- **#731: `SYS_MMAP` and `SYS_MUNMAP` for EL0 dynamic memory.** Checked by
  `mmaptest` (`mmap+write+read+munmap ok`).
- **#734: EL0 ELF loader.** `task_create_user_elf` parses an embedded ELF,
  sets up TTBR0 and jumps to its entry point; checked by `userelf`. `run`
  starts its programs the same way (#1693).
- **#738: per-task ASID tagging.** TLBI on slot recycle instead of a full
  flush on every switch.

What `slm-runner` still lacks to run at EL0 is the component-runtime shim that
wraps a long-lived EL0 task as a registered component (subscriptions,
publishing, hot swap). The EL0 bring-up itself is done.

## Not done

- **Components at EL0:** the EL0 task path works, but `component run` still
  creates kernel-mode tasks; wiring it to `task_create_user_elf` is the gap
  (isolation model: [`../component-isolation.md`](../component-isolation.md)).
- **x86-64 user mode:** `task_create_user` and the EL0 shell commands are
  compiled only for ARM64.
- **Loadable components:** a manifest parser exists in
  `runtime/src/component/manifest.rs`, but nothing loads component binaries;
  every component is compiled into the kernel. Signing and distribution are
  #41 (⏸️🎫, Icebox).
- **Persistence across reboot:** no component state survives a reboot.
- **Crash recovery:** hot swap is for planned replacement. A component that
  faults takes the kernel down.

## See also

- [`../tutorials/component.md`](../tutorials/component.md): the component
  system and how to write a component
- [`../component-isolation.md`](../component-isolation.md): isolation model,
  current and planned
- [`../ipc.md`](../ipc.md): message router and the other IPC mechanisms
- `kernel/src/component_runtime.c`, `kernel/include/component.h`,
  `kernel/include/syscall.h`
- Issues: #41 (signing and distribution); fixed: #1397 (alert topic over the 15-byte limit), #1491 (`digit_classifier` starved the shell)

*Last updated: 25 December 2026*
