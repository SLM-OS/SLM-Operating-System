/*
 * Test Harness for SLM-OS
 *
 * Provides Unity output functions and test suite management.
 */

#ifndef TEST_HARNESS_H
#define TEST_HARNESS_H

#include "unity.h"

#include <stdbool.h>

/*
 * Initialize the test harness.
 * Must be called before running any tests.
 */
void test_harness_init(void);

/*
 * Run all test suites.
 * Returns total number of failures across all suites.
 */
int test_harness_run_all(void);

/* Calls `run` and returns its result, with the calling task's shell-session
 * binding afterwards exactly as it was before (no binding included). What
 * `ktest` runs its tests through (#1518). */
int test_harness_run_keeping_session(int (*run)(void));

/* One run at a time: true while the boot run or a `ktest` is in progress.
 * A `ktest` typed meanwhile returns TEST_HARNESS_KTEST_BUSY and leaves the
 * filter, its statistics and Unity's state alone. */
#define TEST_HARNESS_KTEST_BUSY 2
bool test_harness_run_busy(void);

/* The `ktest` command's handler, for the test of that refusal. */
int test_harness_ktest(int argc, char *argv[]);

/* True while a `ktest` typed in a shell runs (not during the boot run): the
 * board then has an operator, and whatever the tests did not make is the
 * operator's. */
bool test_harness_run_is_ktest(void);

/*
 * The single-run guard, with its owner. test_run_guard_begin() returns
 * TEST_RUN_TAKEN, TEST_RUN_BUSY (another task's run is alive; nothing
 * changed) or TEST_RUN_RECLAIMED: the owner was killed before it ended its
 * run, the caller owns the guard now, and `reset` (may be NULL) was called
 * once with the guard held. The harness has one guard for the boot run and
 * every `ktest`; the type is public for the test of the take-over.
 */
struct task;
struct test_run_guard {
    struct task *owner;         /* NULL: free */
    uint32_t     owner_gen;     /* the owner's slot generation */
};
#define TEST_RUN_TAKEN      0
#define TEST_RUN_RECLAIMED  1
#define TEST_RUN_BUSY       (-1)
int  test_run_guard_begin(struct test_run_guard *g, void (*reset)(void));
void test_run_guard_end(struct test_run_guard *g);
bool test_run_guard_busy(struct test_run_guard *g);

/* Puts back or removes what the fixtures of a run that did not end left
 * behind (hooks, test-owned sshd slots, the fixtures' own files, a daemon
 * or a network the fixture started). Called when a `ktest` takes the guard
 * over from a dead run; safe to call with no such state. The per-file reset
 * functions it calls: */
void test_harness_reset_fixtures(void);
void test_passwd_reset(void);
void test_sshd_reset(void);
void test_sshd_hostkey_retry_reset(void);

/* ============================================================================
 * Test Suite Declarations
 * ============================================================================ */

/* IPC tests (existing) */
int test_suite_ipc(void);
int test_suite_bench_kernel(void);
int test_suite_cross_cpu_wake(void);

/* Scheduler tests (existing) */
int test_suite_scheduler(void);

/* Model memory tests (new - calls into Rust) */
int test_suite_model_mem(void);

/* Cross-platform smoke test: asserts model_mem_init produced a usable
 * allocator on the active target. Runs on every PLATFORM. */
int test_suite_model_mem_smoke(void);

/* Eviction policy tests (Phase AI-Eviction M1/M2 — calls into Rust) */
int test_suite_eviction(void);

/* SLM loader / GGUF FFI tests (Phase SLM, M1.5 — calls into Rust) */
int test_suite_slm_load(void);

/* SLM shell verb dispatch tests (Phase SLM, M7.1 — calls into the
 * `slm` command family registered via builtin_commands[]) */
int test_suite_slm_shell(void);

/* SLM runner component tests (Phase SLM, M8.1 — exercises the
 * setup_session / handle_prompt boundary that drives /slm/prompt →
 * /slm/token → /slm/done streaming) */
int test_suite_slm_runner(void);

/* Dynamic-batching shell verb tests (#55 / PR #917 — covers
 * `infer batch ...` and `bench infer-stress` argument validation
 * + `infer batch on/off/config` FFI round-trip) */
int test_suite_infer_shell(void);

/* SLM GPU dispatch counter FFI tests (PR #831 — pins the contract
 * of `slm_runtime_dispatch_stats` / `_reset`: post-reset zeros,
 * out-of-range op_kind safety, NULL-tolerance, op-kind coverage) */
int test_suite_slm_dispatch_stats(void);

/* SLM golden tests against llama.cpp (#475, DoD item 7): ops, first-step
 * logits and greedy tokens through the production FFI. All platforms. */
int test_suite_slm_golden(void);

/* SLM weight pager (#1534): shell verb, SD card source, greedy tokens. */
int test_suite_slm_pager(void);

/* Priority inheritance mutex tests */
int test_suite_pi_mutex(void);
int test_suite_sched_lifecycle(void);

/* GPU subsystem tests */
int test_suite_gpu(void);

/* Component system tests */
int test_suite_component(void);

/* Virtual filesystem tests */
int test_suite_vfs(void);

/* Shell command tests */
int test_suite_shell(void);

/* Shell session pool / per-task binding tests */
int test_suite_shell_session(void);

/* Per-session command-history ring + ESC[A/B parser tests (#434) */
int test_suite_shell_history(void);

/* Runtime blob autoload config + boot replay tests */
int test_suite_blob_autoload(void);

/* Boot-media gate + keep-alive ref tests (#414) */
int test_suite_boot_media(void);

/* Sessions on the boot FAT volume (#802) */
int test_suite_boot_fat(void);

/* Telnet IAC state machine tests */
int test_suite_telnet(void);

/* /etc/telnetd.conf parser tests */
int test_suite_telnetd_config(void);

/* `telnetd` shell command + shell_io_tcp enumeration / kick tests */
int test_suite_telnetd_cmd(void);

/* TCP telemetry-feed server: filter / fanout / drop-oldest / pool */
int test_suite_tcp_telemetry_server(void);

/* VMM/TLB tests */
int test_suite_vmm(void);
int test_suite_coherency(void);   /* #1193, ARM64 only */
int test_suite_nc_axis(void);     /* #1193 cacheable placement, ARM64 only */
int test_suite_percpu_layout(void);   /* #1263 one cache line per per-CPU element */
#if defined(CONFIG_PD_WITNESS)
int test_suite_pd_witness(void);      /* #1287 seeded witness violations */
#endif
#if defined(CONFIG_LOCKDEP)
int test_suite_lockdep(void);         /* #1365 L2 seeded lockdep violations */
int test_suite_lockdep_final(void);   /* #1365 L2 no unlisted lockdep reports */
#endif

/* PMM buddy allocator tests */
int test_suite_pmm(void);

/* PCIe host-controller tests (ARM64 only — QEMU virt GPEX for now) */
int test_suite_pcie(void);

/* BPMP IPC tests (ARM64 only — stub behaviour on non-Jetson, live
 * hardware exercise via shell commands on Jetson). Related docs:
 * docs/jetson-pcie-investigation.md. */
int test_suite_bpmp(void);

/* PCIe C8 cold bring-up sequence against a mock (#25, ARM64 only). */
int test_suite_pcie_tegra_cold(void);

/* Inference-device abstraction tests (registry + fake backend;
 * cpu-mlp-specific cases gated on CONFIG_AI_SCHEDULER) */
int test_suite_inference_device(void);

/* Hailo-8 driver core tests (mocked platform ops) */
int test_suite_hailo(void);

/* Hailo boundary-trace framework: cmdline parser, masks, phase tracker */
int test_suite_hailo_trace(void);

/* Hailo BAR4 RE corpus parser + replay-step mechanism (#795 Task 0.4) */
int test_suite_hailo_replay(void);

/* HEF outer-header validator + nanopb freestanding smoke test */
int test_suite_hef(void);

/* HEF protobuf body parser (nanopb-driven, synthetic wire-format blobs) */
int test_suite_hef_parser(void);

/* LittleFS integration tests */
int test_suite_littlefs(void);

/* /mnt/files store on the SD card (#1551) */
int test_suite_files_store(void);

/* Writers report a failed close or sync (#1579) */
int test_suite_fs_write_errors(void);
int test_suite_sdhci_busy(void);

/* Networking tests (QEMU only) */
int test_suite_net(void);

/* HTTP URL parsing + shell dispatch tests */
int test_suite_net_http(void);
int test_suite_net_link(void);

/* test_session_end.c: a killed or stopped telnet or SSH session gives
 * everything back (#1802, #1578, #1427) */
int test_suite_session_end(void);
int test_suite_net_require(void);
int test_suite_netif_multi(void);
int test_suite_iperf3(void);
int test_suite_bulk_xfer(void);
int test_suite_tcp_paws(void);

/* USB core tests (platform-neutral; Phase 1 of #266) */
int test_suite_usb_core(void);

/* CDC-ECM class driver tests (ENABLE_NETWORKING; Phase 2 of #266) */
int test_suite_cdc_ecm(void);

/* XHCI ring primitive tests (platform-neutral; Phase 3A of #266) */
int test_suite_xhci_ring(void);

/* Tegra234 XHCI wrapper offset + CSB-paging tests (Phase 3A.2 of #266) */
int test_suite_xhci_tegra(void);

/* PORTSC decode + context layout (Phase 3A Step 5) */
int test_suite_xhci_device(void);

/* TRB builder tests (Phase 3A Step 6 + 7b) */
int test_suite_xhci_xfer(void);

/* Lua scripting tests */
int test_suite_lua(void);

/* libc-stub regression tests (strtol / strtod in lua_stubs.c) */
int test_suite_lua_stubs(void);

/* Multi-core integration tests (actual tasks across CPUs) */
int test_suite_integration(void);

/* x86-64 boot and platform tests (x86 only) */
int test_suite_x86_boot(void);

/* Model loader tests (ONNX parsing, registry - calls into Rust) */
int test_suite_model_loader(void);

/* Inference engine tests (tensor ops, end-to-end MNIST - calls into Rust) */
int test_suite_inference(void);

/* Model hot-swap tests (registry::swap_model + rust_model_swap FFI) */
int test_suite_model_swap(void);

/* GPU compute integration tests (capability detection, fallback - calls into Rust) */
int test_suite_gpu_compute(void);

/* Syscall infrastructure tests (dispatch, trap frame, user task creation) */
int test_suite_syscall(void);

/* `ubench`, EL0 system call and round trip bench (USER_BENCH=ON, #1673) */
int test_suite_bench_user(void);

/* Component integration tests (infer_classify, example components) */
int test_suite_components_m5(void);

/* DTB parser tests (BOOT-H1 bounds checks) */
int test_suite_dtb(void);

/* BCM mailbox property-tag buffer tests (#367, dynamic-kernel-replace Stage 1) */
int test_suite_bcm_mailbox(void);

/* Camera C-API + Tegra234 clock-id static_assert pins (#396) */
int test_suite_camera(void);

/* FatFs / FAT32 integration tests (#368, dynamic-kernel-replace Stage 2) */
int test_suite_fat32(void);

/* SDHCI block driver integration tests (#369, dynamic-kernel-replace Stage 3) */
int test_suite_sdhci(void);

/* `kernel` admin command surface tests (#370, dynamic-kernel-replace Stage 4) */
int test_suite_kernel_cmd(void);

/* SHA-256 vendored-library vector tests (#370, dynamic-kernel-replace Stage 4) */
int test_suite_sha256(void);

/* Crypto-quality RNG tests (#199a / #893) — jitter pool, source dispatch,
 * test-injection, chi-squared self-test. */
int test_suite_rng(void);

#if defined(NET_SSHD)
/* SSH daemon (#199a / #893) — sshd_get_stats public API + per-conn
 * RX ring round-trip / capacity / wrap / pool-cap behaviour. */
int test_suite_sshd(void);

/* SSH host-key persistence tests (#199b / #892). Same NET_SSHD gate
 * as the daemon itself; the TU only compiles when the host_key
 * module does. */
int test_suite_host_key(void);

/* Password DB + scrypt verify tests (#199d / #896). Exercises the
 * full /mnt/files/etc/passwd round-trip through the wolf_heap-backed
 * wolfssl scrypt allocation. */
int test_suite_passwd(void);

/* Dedicated wolfssl heap (#199d/#199e wolf_heap.c) — alloc / free /
 * realloc / double-free regression + magic-stamp violation. */
int test_suite_wolf_heap(void);

/* AES-GCM known answers (NIST GCM test cases 2, 4, 14, 16) and an
 * encrypt-rate print, through the hardened wolfCrypt (#1559). */
int test_suite_wolf_aes_gcm(void);

/* /etc/sshd.conf parser (#199c/#199e sshd_autostart.c) — decimal /
 * bool / line parsers in isolation. */
int test_suite_sshd_autostart(void);

/* sshd autostart tries a failed read of the stored host key again, and
 * nothing else (#1719); the RAM disk under /mnt/files fails its reads. */
int test_suite_sshd_hostkey_retry(void);
#endif

/* General-purpose FDT reader tests (kernel/lib/fdt) */
int test_suite_fdt(void);

/* ELF loader tests (BOOT-H2 bounds checks) */
int test_suite_elf(void);

/* Message router tests (Rust FFI, ARM64 only) */
int test_suite_msg_router(void);

/* GIC driver tests (GICv3 affinity round-trip, #909) */
int test_suite_gic(void);

/* Steal-deque unit tests (#59 Phase A) */
int test_suite_steal_deque(void);

/* Cooperative-preemption tests (issue #99 resolution) */
int test_suite_coop_preempt(void);

/* CPU resurrection supervisor tests (#216 Tier 2) */
int test_suite_cpu_supervisor(void);

/* MPIDR -> logical CPU id lookup tests (#647) */
int test_suite_mpidr_lookup(void);
int test_suite_event_wait(void);  /* WFE pause of the GPU wait (#1543) */

/* UEFI-direct boot: efi_check_relocation() decision tests (#26) */
int test_suite_efi_reloc(void);
int test_suite_boot_entropy(void);
int test_suite_boot_models(void);

/* Tegra234 CPU NDIV helpers (#1053) */
int test_suite_tegra_cpufreq(void);
int test_suite_tegra_fan(void);
int test_suite_emc_hold(void);
int test_suite_c8_guard(void);

/* Jetson UEFI-only entry decision (#1252, ADR 0018) */
int test_suite_boot_entry(void);

/* RTL8168 descriptor ring and hardware-sequence logic (#25) */
int test_suite_rtl8168_ring(void);
int test_suite_rtl8168_hw(void);

/* GA10B netlist / ctxsw surface / ACR LS blob builders (#1088) */
int test_suite_ga10b_netlist(void);
int test_suite_ga10b_ctxsw_ucode(void);
int test_suite_ga10b_acr_blob(void);
int test_suite_ga10b_pmu(void);   /* LS PMU RTOS host driver, fake BAR0 */
int test_suite_ga10b_chan(void);  /* GA10B VM / inst block / RAMFC / runlist */
int test_suite_gpu_chan_state(void); /* cold channel dispatch gate (#1171) */
int test_suite_slm_prog(void);    /* GPU program builder, arena, fallback (#475) */
int test_suite_ga10b_grctx(void); /* GA10B GR context encoders */
int test_suite_ga10b_cold(void);  /* GA10B cold bring-up pure helpers */
int test_suite_ga10b_mnist_pipeline(void); /* cold-boot MNIST GPU pipeline */
int test_suite_ga10b_cold_pipelines(void); /* cold-boot sched/eviction pipelines (#1092) */
int test_suite_oplib_gpu_as(void); /* oplib address space on the cold channel (#1092) */

/* ARM PMU primitive smoke tests (#874) */
int test_suite_pmu(void);

/* Scheduler trace buffer tests (#195) */
int test_suite_sched_trace(void);

/* bench stealing --assert-shares decision (#1216) */
int test_suite_steal_shares(void);
int test_suite_steal_races(void);   /* S2, #1365: #1216, #139, #1122 */

/* Boot-test filter parser + generated index (docs/testing.md) */
int test_suite_test_filter(void);

/* Fault-dump lock primitive; forced double fault under FAULT_DUMP_SELFTEST */
int test_suite_fault_dump(void);

/* Latency histogram + EWMA rate tests (admin & telemetry suite, M1) */
int test_suite_latency_hist(void);

/* Per-consumer GPU toggle tests (admin & telemetry suite, M2) */
int test_suite_gpu_consumer(void);

/* Tier-preference toggle tests (#664 — tensor-core stage 6). */
int test_suite_gpu_tier(void);

/* Operator library parser tests (#663 — tensor-core stage 5). */
int test_suite_operator_library(void);

/* In-kernel embedded operator-library handle tests (#714). */
int test_suite_oplib_pool(void);

/* W2 weights pool bump-allocator + staging tests
 * (docs/design/gpu-weights-pool.md). */
int test_suite_oplib_weights_pool(void);

/* Per-op dispatch metadata registry tests (#714, A.2). */
int test_suite_operator_dispatch(void);

/* Boot-time op-tier probe tests (#714, B.2). */
int test_suite_oplib_probe(void);

/* GPU dispatch circuit-breaker tests (#552 mitigation, PR #555). */
int test_suite_gpu_dispatch_breaker(void);
int test_suite_lockdep_gpu_uart(void);

/* Eviction + inference latency/rate tests (admin & telemetry suite, M3) */
int test_suite_admin_telemetry(void);

/* Telemetry feed pub/sub event counter tests (admin & telemetry, M4) */
int test_suite_telemetry_feed(void);
int test_suite_rtlock(void);   /* test_rtlock.c: Rust RtLock, net_pump path + priority (#1104) */
int test_suite_s5_l6(void);   /* test_s5_l6.c: lock-section audit unsafe rows (#1365 S5) */

int test_suite_el0_preempt(void);     /* test_el0_preempt.c: the tick preempts EL0 code (#1673) */
int test_suite_lua_task_kill(void);   /* test_lua_task_kill.c: a killed Lua task gives everything back (#1555) */
int test_suite_cpu_boost(void);   /* test_cpu_boost.c: the CPU clock after every way a prompt ends (#1544) */
int test_suite_prompt_kill(void); /* test_prompt_kill.c: a killed prompt releases what it held (#1636) */
int test_suite_kill_latch(void);  /* test_kill_latch.c: a killed task leaves no slot or running flag taken (#1869, #1871) */
int test_suite_cpu_par(void);    /* test_cpu_par.c: loops and the forward pass on several CPUs (#1170) */
int test_suite_input_wait(void);  /* test_input_wait.c: a shell reader with no input lets its CPU idle (#1543) */

/* Model engine registry + .meta parser tests (admin & telemetry, M5) */
int test_suite_model_engine(void);

#endif /* TEST_HARNESS_H */
