# Troubleshooting Guide

Common issues and solutions for SLM-OS development and hardware bring-up.

---

## Build Issues

### Permission denied during linking

**Symptom:**
```
ld: cannot open output file slmos.elf: Permission denied
```

**Causes:**
1. QEMU process holding lock on the ELF file
2. CLion or IDE indexing the build directory
3. Google Drive sync locking files

**Solutions:**
1. Kill any running QEMU processes:
   ```bash
   # Windows (from Cygwin/Git Bash)
   tasklist.exe | grep -i qemu
   taskkill.exe /F /PID <pid>

   # Or use Task Manager
   ```

2. Build to a local directory (not on Google Drive):
   ```bash
   make BUILD_DIR=/c/temp/slmos-build kernel
   ```

3. If using CLion, disable auto-reload in Settings > Build > CMake

### Rust compilation fails

**Symptom:**
```
error: could not find `aarch64-unknown-none` in target list
```

**Solution:**
Add the bare-metal target:
```bash
rustup target add aarch64-unknown-none
```

### "make: command not found"

**Solution:**
Use the full path to Cygwin make:
```bash
"C:/cygwin64/bin/make.exe" kernel
```

---

## QEMU Issues

### Kernel hangs silently (no output)

**Possible causes:**
1. Boot code crashes before UART init
2. Exception during early boot
3. MMU misconfiguration

**Debugging steps:**
1. Run with GDB:
   ```bash
   make debug    # In one terminal
   make gdb      # In another terminal
   ```

2. Set breakpoint at entry:
   ```gdb
   b _start
   c
   ```

3. Single-step through boot code:
   ```gdb
   si
   ```

### Exception at address 0x0

**Symptom:**
```
[EXCEPTION] Instruction Abort
  ELR: 0x0000000000000000
```

**Cause:** Null pointer dereference, likely due to:
- Uninitialized function pointer
- Stack corruption
- Context switch bug

**Solution:**
Check recent changes to task creation or context switch code. Verify `struct task` field offsets match assembly constants in `context.S`.

### Tests timeout

**Symptom:**
```
make: *** [test] Error 124
```

**Causes:**
1. Infinite loop in test code
2. Deadlock in scheduler
3. Test waiting for event that never occurs

**Solutions:**
1. Increase timeout:
   ```bash
   make TEST_TIMEOUT=120 test
   ```

2. Run interactively to see output:
   ```bash
   make run
   ```

3. Check for spinlock deadlocks (wrong lock ordering)

---

## Hardware Issues (Jetson)

Jetson boots UEFI-direct only (ADR 0018). The full list is in
[`jetson-boot.md`](jetson-boot.md), "Troubleshooting", and
[`deploy/jetson-uefi-direct.md`](deploy/jetson-uefi-direct.md),
"Troubleshooting".

### No serial output

**Symptoms:**
- Terminal shows nothing after power-on
- Or shows garbage characters

**Checklist:**
1. **Use the USB-C debug port** (not the power port). SLM-OS writes UARTC
   (`0x0C280000`), which the SPE firmware routes through the TCU to that
   port; input comes back through the TCU HSP mailbox. The 40-pin header
   UART (UARTA) is blocked by the CBB firewall at EL2 and is not used.
2. **Check baud rate:** 115200, 8N1.
3. **Check the firmware lines first:** if `F11 to enter Boot Manager Menu.`
   appears, the console path works and the problem is in SLM-OS's boot;
   capture the whole boot (labctl `serial_capture` in the lab).

### Kernel doesn't boot

**Symptoms:**
- UEFI menu appears but SLM-OS hangs
- `unsupported entry: Jetson boots UEFI-direct only (...); halting`
- Or immediate reboot after selecting SLM-OS

**Checklist:**
1. **`unsupported entry` line:** the image was not started through the EFI
   stub (for example an extlinux `LINUX /boot/slmos.elf` entry or a kexec
   from Linux). Deploy `slmos.bin` with `scripts/jetson-uefi-deploy.sh` and
   boot it through a UEFI entry ("SLM-OS NVMe" / "SLM-OS Direct", or the
   one-shot "SLM-OS Session").
2. **Check the ESP copy:** `scripts/jetson-uefi-deploy.sh --check` from SD
   Linux must exit 0 (`esp: fsck clean`, sha256 of `\EFI\SLMOS\SLMOS.efi`
   matching the build).
3. **`EFI_LOAD_ERROR` from the firmware:** the EFI stub found its link
   address unsafe to copy to (see `jetson-boot.md`).

### Exception during hardware init

**Symptom:**
```
[EXCEPTION] Data Abort at 0x...
  FAR: 0x03880000  (some hardware address)
```

**Cause:** Accessing hardware register that:
- Requires different clock/power configuration
- Has different address on Jetson vs QEMU
- Needs privilege level configuration

**Solution:**
1. Check if address matches expected peripheral (compare to Tegra TRM)
2. Verify platform detection is working
3. Ensure clocks/power domains are enabled before access

### Memory issues on Jetson

**Symptom:**
- Works on QEMU but crashes on Jetson
- Or only some memory is accessible

**Causes:**
1. Different RAM base address
2. Memory carve-outs for GPU/firmware
3. DRAM configuration differences

**Solutions:**
1. Check device tree for memory node:
   ```bash
   # On running Linux Jetson:
   cat /proc/device-tree/memory@80000000/reg | xxd
   ```

2. Verify `RAM_BASE` and `RAM_SIZE` in `platform.h` match actual hardware

3. Leave space for firmware/GPU carve-outs (typically first ~128MB reserved)

---

## Scheduler Issues

### Tasks never run

**Symptom:**
- Task created but entry function never executes
- `produced=0, consumed=0` in multi-task tests

**Causes:**
1. Task stuck in BLOCKED state
2. Scheduler not running on secondary CPUs
3. Task pinned to CPU that's not processing run queue

**Solutions:**
1. Check task state after creation
2. Verify secondary CPUs are running (`smp_boot()` succeeded)
3. Use `CPU_AFFINITY_ANY` instead of pinning

### Priority inversion symptoms

**Symptom:**
- High-priority task waits unexpectedly
- Low-priority task runs while high-priority blocked

**Solution:**
Use `pi_mutex_t` instead of `spinlock_t` for mutexes held across blocking operations.

### Context switch corruption

**Symptom:**
- Random crashes after task switch
- Register values wrong after yield()

**Cause:** `struct task` or `struct cpu_context` layout changed without updating assembly offsets.

**Solution:**
Both `context.S` files take `TASK_CONTEXT_OFFSET` and the `CTX_*` field offsets from `kernel/include/task_layout.h`, and `task.h` checks each one against `offsetof()` with `_Static_assert`, so a mismatch now fails the build. After a layout change, update `task_layout.h` to match the struct. If the symptom appears anyway, check hand-written assembly outside `context.S` that dereferences a task or context pointer with literal offsets.

---

## Memory Issues

### Page fault during model allocation

**Symptom:**
```
[EXCEPTION] Data Abort - Translation fault
```

**Causes:**
1. Model memory pools not initialized
2. Allocation request exceeds pool size
3. MMU mappings incomplete

**Solutions:**
1. Verify `rust_model_mem_init(MODEL_MEM_WEIGHT_MB, MODEL_MEM_WORKSPACE_MB)` is called during boot (call site in `kernel/src/main.c`)
2. Check the per-platform pool sizes in `kernel/include/config.h` — Jetson Orin Nano needs 2048/256 for SLM workloads; QEMU defaults of 256/128 will under-fit a 1.5 B parameter Q4_K_M model
3. Verify physical memory is mapped in page tables

### Memory leak detected

**Symptom:**
- Free page count decreases over time
- `pmm_get_free_pages()` shows fewer pages than expected

**Debugging:**
1. Use IPC memory leak test pattern:
   ```c
   size_t before = pmm_get_free_pages();
   // ... operations ...
   size_t after = pmm_get_free_pages();
   ASSERT(before == after);
   ```

2. Check for missing `free()` calls after allocation

3. Verify reference counting in shared resources

---

## IPC Issues

### Message queue timeout

**Symptom:**
```
msg_recv() returned IPC_ERR_TIMEOUT
```

**Causes:**
1. Producer not sending messages
2. Queue capacity too small
3. Timeout value too short

**Solutions:**
1. Verify producer task is running
2. Increase queue capacity in `msg_queue_create()`
3. Use `TIMEOUT_INFINITE` for blocking operations

### Shared memory access fault

**Symptom:**
```
[EXCEPTION] Data Abort accessing shared buffer
```

**Causes:**
1. Buffer not mapped in task's address space
2. Wrong permissions (writing to read-only)
3. Buffer freed while still mapped

**Solutions:**
1. Call `shm_map()` before accessing buffer
2. Check `SHM_PROT_*` flags match access pattern
3. Verify buffer lifetime extends beyond all mappings

---

## Debugging Tips

### Finding crash location

```bash
# Get address from exception output, then:
aarch64-none-elf-addr2line -e build/kernel/slmos.elf 0x40001234
```

### Dumping task state

Add to shell or debug code:
```c
extern void task_dump_all(void);  // Prints all task states
```

### Checking scheduler state

```c
extern void sched_dump_queues(void);  // Prints per-CPU run queues
```

### Verifying memory pools

```c
PoolStats stats = weight_pool_stats();
uart_printf("Weight pool: %zu/%zu blocks free\n",
    stats.free_blocks, stats.total_blocks);
```

---

## Getting Help

1. Check existing documentation in `docs/`
2. Review test cases in `kernel/tests/` for usage examples
3. Search for similar issues in git history
4. Check `FUTURE.md` for known limitations

---

## Phase 5: Model Loading and Inference Issues

### Stack Overflow During Model Loading or Inference

**Symptom:** Kernel panic (data abort, instruction abort) during `model load` or `model infer`.

**Cause:** The `ParsedOnnx` struct (~6KB) and `OperatorGraph` (~4KB) are stack-allocated. In debug builds, Rust creates larger stack frames. Combined with the inference engine call chain, total stack usage can exceed the limit.

**Fix:**
- Use Release builds (`BUILD_TYPE=Release` in Makefile) for smaller stack frames
- Stack size is configured in `kernel/include/config.h` as `STACK_SIZE` (currently 64KB)
- Reduce parser constants in `runtime/src/loader/onnx_parser.rs` (`MAX_NODES`, `MAX_INITIALIZERS`, `NAME_LEN`) if models exceed limits

### Model Memory Pool Exhaustion

**Symptom:** `model load` fails after loading/unloading several models, or tests hang during model loading.

**Cause:** The model memory pools (weight pool: 256MB, workspace pool: 128MB) allocate in 2MB blocks. Each model load consumes at least 1 weight block + 1 workspace block (4MB minimum). Repeated load/unload in test suites can exhaust available blocks.

**Fix:**
- Check pool status with `model pools`
- Ensure models are unloaded after use (`model unload <name>`)
- The registry `init()` function only initializes once — it does NOT free existing allocations

### Inference Engine Deadlock

**Symptom:** `model infer` or `rust_infer_classify` hangs indefinitely.

**Cause (fixed):** The `run_inference()` function acquired a spinlock but early-return on init failure (via `?` operator) skipped the unlock. All subsequent inference calls would spin forever.

**Fix:** This was fixed by replacing the `?` early return with an explicit `match` that ensures `engine_unlock()` is always called. If the issue recurs, check that all paths through `run_inference()` in `runtime/src/inference/engine.rs` release the `ENGINE_LOCK`.

### MMU Hang with EL0-Writable Kernel RAM

**Symptom:** System hangs at "Enabling MMU..." with no further output when the kernel's RAM mapping has AP=01. Setting `VMM_FLAG_USER` on that mapping doesn't get this far: `make_block_desc` panics with `VMM_FLAG_USER on block descriptor`.

**Cause:** Arm treats any region writable at EL0 as PXN at EL1. With AP=01 on the kernel's RAM mapping, the kernel can't fetch its own code, so the first fetch after MMU enable takes a permission fault. The vectors are on those pages too, so it faults repeatedly with no output. Forcing the AP bits on QEMU with a temporary patch, `-d int` shows repeated Prefetch Aborts with ESR `0x8600000e`. With AP=11, which isn't writable at EL0, fetches work and the first fault is a Data Abort on a kernel write (ESR `0x9600004e`). This was measured on QEMU; the rule is architectural, not specific to QEMU.

**Status:** Avoided by design: kernel pages keep AP=00, user pages live in per-task `TTBR0_EL1` tables, and `make_block_desc` rejects `VMM_FLAG_USER`. EL0 tasks are verified on Pi 5 (#697) and Jetson (#1079). See `docs/component-isolation.md` for details.

### ONNX Model Name Truncation

**Symptom:** Tensor names not found during inference (WeightNotFound error).

**Cause:** The ONNX parser uses fixed-size name buffers (`NAME_LEN=40` in parser, `TENSOR_NAME_LEN=40` in graph). ONNX models with tensor names longer than 39 characters will have their names truncated, causing name-mismatch errors during graph construction or inference.

**Fix:** Increase `NAME_LEN` and `TENSOR_NAME_LEN` if the target model has longer names. Be aware this increases struct sizes and stack usage.

---

## SLM (Small Language Model) Runtime

### `slm load` reports "file too large"

**Symptom:** `slm load /mnt/files/foo.gguf` returns `file too large (X bytes, cap Y)`.

**Cause:** GGUF buffer cap is `MAX_PLAUSIBLE_GGUF_BYTES` in `runtime/src/slm/registry.rs` — 2 GiB today, matching the PMM buddy max-order (`PMM_MAX_ORDER = 19`). Larger files would not fit a single contiguous PMM allocation. The C shell queries this cap via `rust_slm_max_gguf_bytes()` so both sides stay in lockstep.

**Fix:** Either use a smaller-quantization variant (Q4_K_M < Q8_0 < FP16) of the same model, or wait on the multi-block weight allocator (#550) which lifts the ceiling.

### `slm load` reports "failed to parse" on a file under the cap

**Symptom:** `slm load` rejects a known-good GGUF that's smaller than the size cap.

**Causes (in order of likelihood):**
1. File is truncated — verify with `stat /mnt/files/foo.gguf` and re-fetch via `scripts/fetch-slm.sh`.
2. SHA256 mismatch from a corrupted transfer — re-run the fetch script (it verifies after download).
3. GGUF version unsupported — the registry parses GGUF v3 only. Older v1/v2 files are rejected.

### GPU acceleration silently disabled on Jetson

**Symptom:** `slm prompt` runs but `slm stats <session>` reports CPU-only execution; `gpu use status` shows `inference: off`.

**Causes:**
1. Build was configured without `-DGA10B_FIRMWARE_DIR=…`. Re-configure with `make kernel PLATFORM=JETSON_ORIN_NANO` after running `scripts/tools/fetch-ga10b-firmware.sh` to populate `~/jetson-ga10b-firmware`.
2. Firmware directory was set but missing files — CMake emits a `WARNING` (not a fatal error) and disables embedding. Watch the configure output for `GA10B firmware: <path>` vs `GA10B firmware: ... missing files`. SLM-OS also logs `[GPU] GA10B firmware not embedded — compute disabled` at boot if the embed was disabled.
3. GA10B GSP loader code-path mismatch — the bringup runs the discrete-Ampere loader instead of the GA10B nvgpu loader. Tracked in #579; doesn't currently block CPU inference.

### Shell hangs streaming a large GGUF over UART

**Symptom:** `slm load <large-file>` causes the serial console to wedge for tens of seconds with no output.

**Cause:** UART is a serial bottleneck — at 115200 baud, transferring even progress bytes for a 1 GB file would saturate the link. The shell deliberately stays silent during PMM allocation + VFS read for files this size.

**Workaround:** Use telnet (`nc <ip> 2323`) instead of the serial console for any `slm` operation on files > ~10 MB. Telnet over Ethernet has orders-of-magnitude more bandwidth.

### `slm launch` rejects a sampler option

**Symptom:** `slm launch 0 --sampler topkp --temp 0.7` reports `unknown sampler kind` or similar.

**Cause:** Sampler kind names are case-sensitive and must match exactly: `greedy`, `temp`, `topk`, `topp`, `topkp` (the `topkp` form is the demo default). Numeric `SLM_SAMPLER_*` constants are also accepted.

### Rust heap exhaustion mid-decode

**Symptom:** Boot succeeds, `slm load` succeeds, `slm launch` succeeds — but `slm prompt` panics with `alloc::alloc::handle_alloc_error`.

**Cause:** KV cache + `ForwardScratch` outgrew the per-platform `RUST_HEAP_MB` set in `kernel/include/config.h` (Jetson 128 MB / Pi 5 64 MB / QEMU 4 MB). KV cache scales as `2 × n_layers × n_kv_heads × head_dim × ctx × 2 B`; a 4 K-context Qwen2.5-1.5B run needs ≈112 MB just for KV.

**Fix:** Either reduce the `--ctx` value at `slm launch` (drop from 4096 → 2048 → 1024), or bump `RUST_HEAP_MB` for the platform. Sizing rationale lives in the comment block above `RUST_HEAP_MB` in `<config.h>`.

---

*Last updated: April 2026*
