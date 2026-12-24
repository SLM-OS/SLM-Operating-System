/*
 * kernel-jetson.ld - Linker script for SLM-OS on Jetson Orin Nano
 *
 * Memory layout for Jetson Orin Nano (Tegra234):
 *   RAM starts at 0x80000000 (standard ARM64 layout)
 *   Kernel is loaded at RAM base
 *
 * Segment layout:
 *   .text segment (RX) - code and read-only data
 *   .data segment (RW) - initialized and uninitialized data
 */

ENTRY(_start)

/*
 * Program headers define ELF segments with proper permissions.
 * This eliminates the RWX warning by separating code from data.
 */
PHDRS
{
    text PT_LOAD FLAGS(5);   /* PF_R | PF_X = 0x5 (read + execute) */
    data PT_LOAD FLAGS(6);   /* PF_R | PF_W = 0x6 (read + write) */
}

MEMORY
{
    /* Jetson Orin Nano: 8GB RAM starting at 0x80000000 */
    RAM (rwx) : ORIGIN = 0x80000000, LENGTH = 1024M
}

SECTIONS
{
    /* ================================================================
     * TEXT SEGMENT (RX) - Code and read-only data
     * ================================================================ */

    /* Code section - starts at RAM base.
     * EXCLUDE_FILE pulls user_smoke.c.obj out of the main .text/.rodata
     * so the .text.user output below gets it instead. */
    .text : {
        __text_start = .;
        KEEP(*(.text.boot))     /* Boot code first */
        *(EXCLUDE_FILE(*user_smoke.c.obj) .text)
        *(EXCLUDE_FILE(*user_smoke.c.obj) .text.*)
        __text_end = .;
    } > RAM :text

    /* Read-only data - same segment as code */
    .rodata : {
        __rodata_start = .;
        *(EXCLUDE_FILE(*user_smoke.c.obj) .rodata)
        *(EXCLUDE_FILE(*user_smoke.c.obj) .rodata.*)
        __rodata_end = .;
    } > RAM :text

    /* User-mode smoke section (#697 PR-4) — page-aligned + page-padded
     * so the per-task L1 can map exactly this range with VMM_FLAG_USER
     * without leaking adjacent kernel text/rodata. Stays inside the
     * .text PE segment (the next `.data ALIGN(0x10000)` keeps the PE
     * SectionAlignment invariant intact). */
    .text.user ALIGN(4096) : {
        __text_user_start = .;
        *(.text.user .text.user.*)
        *(.rodata.user .rodata.user.*)
        . = ALIGN(4096);
        __text_user_end = .;
    } > RAM :text

    /* ================================================================
     * DATA SEGMENT (RW) - Initialized and uninitialized data
     * ================================================================ */

    /* Initialized data — aligned to PE SectionAlignment (64KB) for proper
     * PE/COFF .data section layout. */
    .data ALIGN(0x10000) : {
        __data_start = .;
        *(.data .data.*)
        /* The GOT holds the addresses of weak symbols (mock_camera_frame_*,
         * hailo_fw_*, hailo_control_signal_driver_shutdown). Left as an
         * orphan, ld put it after __data_end: the former kexec boot loaded
         * it (it is in the ELF segment), but the UEFI-direct path copies
         * and loads only up to __data_end, so the GOT was whatever was in
         * RAM there (#1224). scripts/test-jetson-uefi-layout.sh checks that
         * nothing with file contents lies past __data_end. */
        *(.got .got.plt .igot .igot.plt)
        /* Pad to PE FileAlignment (512 bytes) for SizeOfRawData compliance */
        . = ALIGN(0x200);
        __data_end = .;
    } > RAM :data

    /* Uninitialized data (BSS) */
    .bss : {
        . = ALIGN(16);
        __bss_start = .;
        . = 0x0; *CMakeFiles/slmos.elf.dir/kernel/arch/arm64/boot.S.obj(.bss)
        . = 0x40; *CMakeFiles/slmos.elf.dir/kernel/arch/arm64/exceptions.c.obj(.bss)
        . = 0x80; *CMakeFiles/slmos.elf.dir/kernel/arch/arm64/pmu.c.obj(.bss)
        . = 0x4c0; *CMakeFiles/slmos.elf.dir/kernel/arch/arm64/rng.c.obj(.bss)
        . = 0x4c8; *CMakeFiles/slmos.elf.dir/kernel/gpu/nvidia/gsp.c.obj(.bss)
        . = 0x4d8; *CMakeFiles/slmos.elf.dir/kernel/gpu/nvidia/ga10b_bringup.c.obj(.bss)
        . = 0x628; *CMakeFiles/slmos.elf.dir/kernel/gpu/nvidia/ga10b_cold.c.obj(.bss)
        . = 0x40b0; *CMakeFiles/slmos.elf.dir/kernel/gpu/nvidia/ga10b_mnist_embed.c.obj(.bss)
        . = 0x4560; *CMakeFiles/slmos.elf.dir/kernel/gpu/nvidia/ga10b_cold_pipelines_embed.c.obj(.bss)
        . = 0x5508; *CMakeFiles/slmos.elf.dir/kernel/arch/arm64/nvidia_gsp_platform.c.obj(.bss)
        . = 0x5510; *CMakeFiles/slmos.elf.dir/kernel/mm/pmm.c.obj(.bss)
        . = 0x228000; *CMakeFiles/slmos.elf.dir/kernel/mm/ncmem.c.obj(.bss)
        . = 0x229050; *CMakeFiles/slmos.elf.dir/kernel/mm/kbuf.c.obj(.bss)
        . = 0x249180; *CMakeFiles/slmos.elf.dir/kernel/sched/task.c.obj(.bss)
        . = 0x259400; *CMakeFiles/slmos.elf.dir/kernel/sched/task_sleep.c.obj(.bss)
        . = 0x259440; *CMakeFiles/slmos.elf.dir/kernel/sched/sched.c.obj(.bss)
        . = 0x25f700; *CMakeFiles/slmos.elf.dir/kernel/sched/sched_heuristic.c.obj(.bss)
        . = 0x25f708; *CMakeFiles/slmos.elf.dir/kernel/src/sched_trace.c.obj(.bss)
        . = 0x26f720; *CMakeFiles/slmos.elf.dir/kernel/src/gpu_consumer.c.obj(.bss)
        . = 0x26f740; *CMakeFiles/slmos.elf.dir/kernel/src/gpu_tier.c.obj(.bss)
        . = 0x26f750; *CMakeFiles/slmos.elf.dir/kernel/gpu/slm_prog.c.obj(.bss)
        . = 0x270110; *CMakeFiles/slmos.elf.dir/kernel/gpu/nvidia/ga10b_cold_pipelines.c.obj(.bss)
        . = 0x2704c8; *CMakeFiles/slmos.elf.dir/kernel/gpu/oplib_pool.c.obj(.bss)
        . = 0x270538; *CMakeFiles/slmos.elf.dir/kernel/gpu/oplib_weights_pool.c.obj(.bss)
        . = 0x280538; *CMakeFiles/slmos.elf.dir/kernel/gpu/oplib_dispatch.c.obj(.bss)
        . = 0x280540; *CMakeFiles/slmos.elf.dir/kernel/gpu/oplib_cold.c.obj(.bss)
        . = 0x280a08; *CMakeFiles/slmos.elf.dir/kernel/src/admin_telemetry.c.obj(.bss)
        . = 0x280f40; *CMakeFiles/slmos.elf.dir/kernel/sched/smp.c.obj(.bss)
        . = 0x481fc0; *CMakeFiles/slmos.elf.dir/kernel/sched/preempt.c.obj(.bss)
        . = 0x482688; *CMakeFiles/slmos.elf.dir/kernel/sched/cpu_boost.c.obj(.bss)
        . = 0x4829d8; *CMakeFiles/slmos.elf.dir/kernel/sched/cpu_boost_tegra.c.obj(.bss)
        . = 0x482a50; *CMakeFiles/slmos.elf.dir/kernel/ipc/ipc.c.obj(.bss)
        . = 0x482d80; *CMakeFiles/slmos.elf.dir/kernel/ipc/pi_mutex.c.obj(.bss)
        . = 0x482e08; *CMakeFiles/slmos.elf.dir/kernel/drivers/uart_tegra.c.obj(.bss)
        . = 0x482e20; *CMakeFiles/slmos.elf.dir/kernel/drivers/tegra_fan.c.obj(.bss)
        . = 0x482e58; *CMakeFiles/slmos.elf.dir/kernel/drivers/emc_hold.c.obj(.bss)
        . = 0x482f00; *CMakeFiles/slmos.elf.dir/kernel/drivers/bpmp/bpmp.c.obj(.bss)
        . = 0x482f18; *CMakeFiles/slmos.elf.dir/kernel/drivers/bpmp/hsp.c.obj(.bss)
        . = 0x482f38; *CMakeFiles/slmos.elf.dir/kernel/drivers/bpmp/mrq.c.obj(.bss)
        . = 0x482f58; *CMakeFiles/slmos.elf.dir/kernel/drivers/i2c/i2c_tegra_cold.c.obj(.bss)
        . = 0x482f80; *CMakeFiles/slmos.elf.dir/kernel/drivers/camera/imx219.c.obj(.bss)
        . = 0x482fc1; *CMakeFiles/slmos.elf.dir/kernel/drivers/camera/imx219_session.c.obj(.bss)
        . = 0x482fc8; *CMakeFiles/slmos.elf.dir/kernel/drivers/camrtc/camrtc.c.obj(.bss)
        . = 0x483000; *CMakeFiles/slmos.elf.dir/kernel/drivers/camrtc/camrtc_capture.c.obj(.bss)
        . = 0x483048; *CMakeFiles/slmos.elf.dir/kernel/drivers/gic.c.obj(.bss)
        . = 0x483568; *CMakeFiles/slmos.elf.dir/kernel/drivers/timer.c.obj(.bss)
        . = 0x483580; *CMakeFiles/slmos.elf.dir/kernel/drivers/blkdev.c.obj(.bss)
        . = 0x4835d8; *CMakeFiles/slmos.elf.dir/kernel/drivers/pcie/pcie_core.c.obj(.bss)
        . = 0x4846e8; *CMakeFiles/slmos.elf.dir/kernel/drivers/pcie/pcie_tegra194.c.obj(.bss)
        . = 0x485000; *CMakeFiles/slmos.elf.dir/kernel/drivers/pcie/pcie_tegra234_c8_cold.c.obj(.bss)
        . = 0x489000; *CMakeFiles/slmos.elf.dir/kernel/drivers/pcie/pcie_c8_guard.c.obj(.bss)
        . = 0x489008; *CMakeFiles/slmos.elf.dir/kernel/inference/inference_device.c.obj(.bss)
        . = 0x489038; *CMakeFiles/slmos.elf.dir/kernel/inference/inference_device_hailo.c.obj(.bss)
        . = 0x48a530; *CMakeFiles/slmos.elf.dir/kernel/ai_accel/hailo/hailo_core.c.obj(.bss)
        . = 0x48a540; *CMakeFiles/slmos.elf.dir/kernel/ai_accel/hailo/hailo_control.c.obj(.bss)
        . = 0x48c4dc; *CMakeFiles/slmos.elf.dir/kernel/ai_accel/hailo/hailo_trace.c.obj(.bss)
        . = 0x48c4e8; *CMakeFiles/slmos.elf.dir/kernel/ai_accel/hailo/hef_parser.c.obj(.bss)
        . = 0x48c5e0; *CMakeFiles/slmos.elf.dir/kernel/src/kprintf.c.obj(.bss)
        . = 0x48c5e8; *CMakeFiles/slmos.elf.dir/kernel/src/fault_dump.c.obj(.bss)
        . = 0x48c638; *CMakeFiles/slmos.elf.dir/kernel/src/shell.c.obj(.bss)
        . = 0x48cc68; *CMakeFiles/slmos.elf.dir/kernel/src/shell_session.c.obj(.bss)
        . = 0x4a3c80; *CMakeFiles/slmos.elf.dir/kernel/src/shell_sys.c.obj(.bss)
        . = 0x4b5180; *CMakeFiles/slmos.elf.dir/kernel/src/bench_kernel.c.obj(.bss)
        . = 0x4bb000; *CMakeFiles/slmos.elf.dir/kernel/src/coherency.c.obj(.bss)
        . = 0x4be880; *CMakeFiles/slmos.elf.dir/kernel/src/shell_fs.c.obj(.bss)
        . = 0x4ee888; *CMakeFiles/slmos.elf.dir/kernel/src/kill_defer.c.obj(.bss)
        . = 0x4eeec0; *CMakeFiles/slmos.elf.dir/kernel/src/cpu_par.c.obj(.bss)
        . = 0x4ef510; *CMakeFiles/slmos.elf.dir/kernel/src/component_runtime.c.obj(.bss)
        . = 0x4ef800; *CMakeFiles/slmos.elf.dir/kernel/src/blob_autoload.c.obj(.bss)
        . = 0x4f1488; *CMakeFiles/slmos.elf.dir/kernel/src/camera.c.obj(.bss)
        . = 0x4f2108; *CMakeFiles/slmos.elf.dir/kernel/src/dtb.c.obj(.bss)
        . = 0x4f2650; *CMakeFiles/slmos.elf.dir/kernel/src/vfs.c.obj(.bss)
        . = 0x4f6478; *CMakeFiles/slmos.elf.dir/kernel/fs/fs_lock.c.obj(.bss)
        . = 0x4f6480; *CMakeFiles/slmos.elf.dir/kernel/fs/littlefs_slm.c.obj(.bss)
        . = 0x52ccd0; *CMakeFiles/slmos.elf.dir/kernel/fs/files_mount.c.obj(.bss)
        . = 0x52cce8; *CMakeFiles/slmos.elf.dir/kernel/lib/fatfs/ff.c.obj(.bss)
        . = 0x52cd80; *CMakeFiles/slmos.elf.dir/kernel/lib/fatfs/diskio.c.obj(.bss)
        . = 0x52cd88; *CMakeFiles/slmos.elf.dir/kernel/drivers/sdhci.c.obj(.bss)
        . = 0x52cd98; *CMakeFiles/slmos.elf.dir/kernel/drivers/persistent_lfs_store.c.obj(.bss)
        . = 0x52cdf8; *CMakeFiles/slmos.elf.dir/kernel/src/boot_media.c.obj(.bss)
        . = 0x52ce30; *CMakeFiles/slmos.elf.dir/kernel/src/kernel_cmd.c.obj(.bss)
        . = 0x52d078; *CMakeFiles/slmos.elf.dir/kernel/src/fat_entry.c.obj(.bss)
        . = 0x52d6b0; *CMakeFiles/slmos.elf.dir/kernel/src/slm_ffi.c.obj(.bss)
        . = 0x52fb88; *CMakeFiles/slmos.elf.dir/kernel/gpu/gpu.c.obj(.bss)
        . = 0x52fb98; *CMakeFiles/slmos.elf.dir/kernel/gpu/gpu_nvidia.c.obj(.bss)
        . = 0x52fbc8; *CMakeFiles/slmos.elf.dir/kernel/drivers/eth_rtl8169.c.obj(.bss)
        . = 0x5428a8; *CMakeFiles/slmos.elf.dir/kernel/usb/core/usb_core.c.obj(.bss)
        . = 0x542c48; *CMakeFiles/slmos.elf.dir/kernel/usb/class/cdc_ecm.c.obj(.bss)
        . = 0x542fc8; *CMakeFiles/slmos.elf.dir/kernel/drivers/usb/xhci/xhci.c.obj(.bss)
        . = 0x5430e0; *CMakeFiles/slmos.elf.dir/kernel/drivers/usb/xhci/xhci_device.c.obj(.bss)
        . = 0x543448; *CMakeFiles/slmos.elf.dir/kernel/drivers/usb/xhci/xhci_xfer.c.obj(.bss)
        . = 0x543808; *CMakeFiles/slmos.elf.dir/kernel/drivers/usb/xhci/xusb_t234_cold.c.obj(.bss)
        . = 0x54380c; *CMakeFiles/slmos.elf.dir/kernel/net/sys_arch.c.obj(.bss)
        . = 0x543818; *CMakeFiles/slmos.elf.dir/kernel/net/lwip_slm.c.obj(.bss)
        . = 0x544310; *CMakeFiles/slmos.elf.dir/kernel/net/iperf3d.c.obj(.bss)
        . = 0x565c28; *CMakeFiles/slmos.elf.dir/kernel/net/bulk_xfer.c.obj(.bss)
        . = 0x567df0; *CMakeFiles/slmos.elf.dir/kernel/src/net_shell.c.obj(.bss)
        . = 0x567e00; *CMakeFiles/slmos.elf.dir/kernel/src/shell_io_tcp.c.obj(.bss)
        . = 0x9ad730; *CMakeFiles/slmos.elf.dir/kernel/src/tcp_shell_server.c.obj(.bss)
        . = 0x9ad760; *CMakeFiles/slmos.elf.dir/kernel/src/tcp_telemetry_server.c.obj(.bss)
        . = 0x9b1988; *CMakeFiles/slmos.elf.dir/kernel/src/rng.c.obj(.bss)
        . = 0x9b1a38; *CMakeFiles/slmos.elf.dir/kernel/tests/unity.c.obj(.bss)
        . = 0x9b1a68; *CMakeFiles/slmos.elf.dir/kernel/tests/test_harness.c.obj(.bss)
        . = 0x9b1a70; *CMakeFiles/slmos.elf.dir/kernel/tests/test_filter.c.obj(.bss)
        . = 0x9b2310; *CMakeFiles/slmos.elf.dir/kernel/tests/test_fault_dump.c.obj(.bss)
        . = 0x9b2338; *CMakeFiles/slmos.elf.dir/kernel/tests/test_wait.c.obj(.bss)
        . = 0x9b23b8; *CMakeFiles/slmos.elf.dir/kernel/tests/test_pi_mutex.c.obj(.bss)
        . = 0x9b2430; *CMakeFiles/slmos.elf.dir/kernel/tests/test_sched_lifecycle.c.obj(.bss)
        . = 0x9b2780; *CMakeFiles/slmos.elf.dir/kernel/tests/test_steal_deque.c.obj(.bss)
        . = 0x9d74c0; *CMakeFiles/slmos.elf.dir/kernel/tests/test_steal_races.c.obj(.bss)
        . = 0x9d7620; *CMakeFiles/slmos.elf.dir/kernel/tests/test_bench_kernel.c.obj(.bss)
        . = 0x9d9560; *CMakeFiles/slmos.elf.dir/kernel/tests/test_cross_cpu_wake.c.obj(.bss)
        . = 0x9df750; *CMakeFiles/slmos.elf.dir/kernel/tests/test_operator_library.c.obj(.bss)
        . = 0x9e1000; *CMakeFiles/slmos.elf.dir/kernel/tests/test_oplib_weights_pool.c.obj(.bss)
        . = 0x9e4000; *CMakeFiles/slmos.elf.dir/kernel/tests/test_gpu_dispatch_breaker.c.obj(.bss)
        . = 0x9e4004; *CMakeFiles/slmos.elf.dir/kernel/tests/test_lockdep_gpu_uart.c.obj(.bss)
        . = 0x9e4008; *CMakeFiles/slmos.elf.dir/kernel/tests/test_rtlock.c.obj(.bss)
        . = 0x9e4250; *CMakeFiles/slmos.elf.dir/kernel/tests/test_s5_l6.c.obj(.bss)
        . = 0x9e4258; *CMakeFiles/slmos.elf.dir/kernel/tests/test_shell.c.obj(.bss)
        . = 0xefd888; *CMakeFiles/slmos.elf.dir/kernel/tests/test_shell_session.c.obj(.bss)
        . = 0xefe0a0; *CMakeFiles/slmos.elf.dir/kernel/tests/test_blob_autoload.c.obj(.bss)
        . = 0xf07cc0; *CMakeFiles/slmos.elf.dir/kernel/tests/test_boot_media.c.obj(.bss)
        . = 0xf07cd0; *CMakeFiles/slmos.elf.dir/kernel/tests/test_telnetd_cmd.c.obj(.bss)
        . = 0xf07cd8; *CMakeFiles/slmos.elf.dir/kernel/tests/test_pmm.c.obj(.bss)
        . = 0xf0fd68; *CMakeFiles/slmos.elf.dir/kernel/tests/test_pmu.c.obj(.bss)
        . = 0xf0fd6c; *CMakeFiles/slmos.elf.dir/kernel/tests/test_inference_device.c.obj(.bss)
        . = 0xf10000; *CMakeFiles/slmos.elf.dir/kernel/tests/test_hailo.c.obj(.bss)
        . = 0x1226000; *CMakeFiles/slmos.elf.dir/kernel/tests/test_hailo_replay.c.obj(.bss)
        . = 0x1226388; *CMakeFiles/slmos.elf.dir/kernel/tests/test_hef_parser.c.obj(.bss)
        . = 0x123e388; *CMakeFiles/slmos.elf.dir/kernel/tests/test_littlefs.c.obj(.bss)
        . = 0x123e498; *CMakeFiles/slmos.elf.dir/kernel/tests/test_files_store.c.obj(.bss)
        . = 0x124c1e8; *CMakeFiles/slmos.elf.dir/kernel/tests/test_fs_write_errors.c.obj(.bss)
        . = 0x129b888; *CMakeFiles/slmos.elf.dir/kernel/tests/test_fat32.c.obj(.bss)
        . = 0x12bcad0; *CMakeFiles/slmos.elf.dir/kernel/tests/test_sdhci.c.obj(.bss)
        . = 0x12c0418; *CMakeFiles/slmos.elf.dir/kernel/tests/test_kernel_cmd.c.obj(.bss)
        . = 0x12d17c8; *CMakeFiles/slmos.elf.dir/kernel/tests/test_camera.c.obj(.bss)
        . = 0x16ac2f0; *CMakeFiles/slmos.elf.dir/kernel/tests/test_pcie_tegra_cold.c.obj(.bss)
        . = 0x16c63b8; *CMakeFiles/slmos.elf.dir/kernel/tests/test_rng.c.obj(.bss)
        . = 0x16c73b8; *CMakeFiles/slmos.elf.dir/kernel/tests/test_boot_entropy.c.obj(.bss)
        . = 0x16c7400; *CMakeFiles/slmos.elf.dir/kernel/tests/test_dtb.c.obj(.bss)
        . = 0x16c8448; *CMakeFiles/slmos.elf.dir/kernel/tests/test_fdt.c.obj(.bss)
        . = 0x16c8680; *CMakeFiles/slmos.elf.dir/kernel/tests/test_scheduler.c.obj(.bss)
        . = 0x16ccd00; *CMakeFiles/slmos.elf.dir/kernel/tests/test_eviction.c.obj(.bss)
        . = 0x16fb140; *CMakeFiles/slmos.elf.dir/kernel/tests/test_slm_load.c.obj(.bss)
        . = 0x16fc140; *CMakeFiles/slmos.elf.dir/kernel/tests/test_slm_shell.c.obj(.bss)
        . = 0x1701a30; *CMakeFiles/slmos.elf.dir/kernel/tests/test_slm_runner.c.obj(.bss)
        . = 0x1708928; *CMakeFiles/slmos.elf.dir/kernel/tests/test_model_loader.c.obj(.bss)
        . = 0x1709568; *CMakeFiles/slmos.elf.dir/kernel/tests/test_syscall.c.obj(.bss)
        . = 0x17099a8; *CMakeFiles/slmos.elf.dir/kernel/tests/test_component.c.obj(.bss)
        . = 0x170a000; *CMakeFiles/slmos.elf.dir/kernel/tests/test_vmm.c.obj(.bss)
        . = 0x170e000; *CMakeFiles/slmos.elf.dir/kernel/tests/test_coherency.c.obj(.bss)
        . = 0x17125e8; *CMakeFiles/slmos.elf.dir/kernel/tests/test_nc_axis.c.obj(.bss)
        . = 0x1712600; *CMakeFiles/slmos.elf.dir/kernel/tests/test_percpu_layout.c.obj(.bss)
        . = 0x1713000; *CMakeFiles/slmos.elf.dir/kernel/tests/test_net.c.obj(.bss)
        . = 0x17168a8; *CMakeFiles/slmos.elf.dir/kernel/tests/test_net_http.c.obj(.bss)
        . = 0x1716ee0; *CMakeFiles/slmos.elf.dir/kernel/tests/test_net_link.c.obj(.bss)
        . = 0x1716f00; *CMakeFiles/slmos.elf.dir/kernel/tests/test_net_require.c.obj(.bss)
        . = 0x1717548; *CMakeFiles/slmos.elf.dir/kernel/tests/test_iperf3.c.obj(.bss)
        . = 0x17185e0; *CMakeFiles/slmos.elf.dir/kernel/tests/test_bulk_xfer.c.obj(.bss)
        . = 0x1719e20; *CMakeFiles/slmos.elf.dir/kernel/tests/test_netif_multi.c.obj(.bss)
        . = 0x1719e70; *CMakeFiles/slmos.elf.dir/kernel/tests/test_tcp_paws.c.obj(.bss)
        . = 0x171ad00; *CMakeFiles/slmos.elf.dir/kernel/tests/test_usb_core.c.obj(.bss)
        . = 0x171ad78; *CMakeFiles/slmos.elf.dir/kernel/tests/test_cdc_ecm.c.obj(.bss)
        . = 0x171c000; *CMakeFiles/slmos.elf.dir/kernel/tests/test_lua.c.obj(.bss)
        . = 0x179d000; *CMakeFiles/slmos.elf.dir/kernel/tests/test_integration.c.obj(.bss)
        . = 0x179d0e8; *CMakeFiles/slmos.elf.dir/kernel/tests/test_msg_router.c.obj(.bss)
        . = 0x179d2f4; *CMakeFiles/slmos.elf.dir/kernel/tests/test_gic.c.obj(.bss)
        . = 0x179d300; *CMakeFiles/slmos.elf.dir/kernel/tests/test_efi_reloc.c.obj(.bss)
        . = 0x179dd00; *CMakeFiles/slmos.elf.dir/kernel/tests/test_boot_models.c.obj(.bss)
        . = 0x17b5550; *CMakeFiles/slmos.elf.dir/kernel/tests/test_emc_hold.c.obj(.bss)
        . = 0x17b5580; *CMakeFiles/slmos.elf.dir/kernel/tests/test_c8_guard.c.obj(.bss)
        . = 0x17b5600; *CMakeFiles/slmos.elf.dir/kernel/tests/test_rtl8168_ring.c.obj(.bss)
        . = 0x17b5700; *CMakeFiles/slmos.elf.dir/kernel/tests/test_rtl8168_hw.c.obj(.bss)
        . = 0x17e2b00; *CMakeFiles/slmos.elf.dir/kernel/tests/test_ga10b_netlist.c.obj(.bss)
        . = 0x17e2d00; *CMakeFiles/slmos.elf.dir/kernel/tests/test_ga10b_ctxsw_ucode.c.obj(.bss)
        . = 0x17e37b0; *CMakeFiles/slmos.elf.dir/kernel/tests/test_ga10b_acr_blob.c.obj(.bss)
        . = 0x17f8000; *CMakeFiles/slmos.elf.dir/kernel/tests/test_ga10b_pmu.c.obj(.bss)
        . = 0x1916000; *CMakeFiles/slmos.elf.dir/kernel/tests/test_ga10b_chan.c.obj(.bss)
        . = 0x194c000; *CMakeFiles/slmos.elf.dir/kernel/tests/test_ga10b_grctx.c.obj(.bss)
        . = 0x19f1000; *CMakeFiles/slmos.elf.dir/kernel/tests/test_ga10b_mnist_pipeline.c.obj(.bss)
        . = 0x1b83000; *CMakeFiles/slmos.elf.dir/kernel/tests/test_ga10b_cold_pipelines.c.obj(.bss)
        . = 0x1d9c000; *CMakeFiles/slmos.elf.dir/kernel/tests/test_oplib_gpu_as.c.obj(.bss)
        . = 0x1f63000; *CMakeFiles/slmos.elf.dir/kernel/lib/lwip/src/core/dns.c.obj(.bss)
        . = 0x1f634d0; *CMakeFiles/slmos.elf.dir/kernel/lib/lwip/src/core/ip.c.obj(.bss)
        . = 0x1f634f8; *CMakeFiles/slmos.elf.dir/kernel/lib/lwip/src/core/mem.c.obj(.bss)
        . = 0x2363540; *CMakeFiles/slmos.elf.dir/kernel/lib/lwip/src/core/memp.c.obj(.bss)
        . = 0x2501280; *CMakeFiles/slmos.elf.dir/kernel/lib/lwip/src/core/netif.c.obj(.bss)
        . = 0x2501318; *CMakeFiles/slmos.elf.dir/kernel/lib/lwip/src/core/pbuf.c.obj(.bss)
        . = 0x2501320; *CMakeFiles/slmos.elf.dir/kernel/lib/lwip/src/core/raw.c.obj(.bss)
        . = 0x2501328; *CMakeFiles/slmos.elf.dir/kernel/lib/lwip/src/core/stats.c.obj(.bss)
        . = 0x2501450; *CMakeFiles/slmos.elf.dir/kernel/lib/lwip/src/core/tcp.c.obj(.bss)
        . = 0x2501488; *CMakeFiles/slmos.elf.dir/kernel/lib/lwip/src/core/tcp_in.c.obj(.bss)
        . = 0x25014f8; *CMakeFiles/slmos.elf.dir/kernel/lib/lwip/src/core/timeouts.c.obj(.bss)
        . = 0x2501508; *CMakeFiles/slmos.elf.dir/kernel/lib/lwip/src/core/udp.c.obj(.bss)
        . = 0x2501510; *CMakeFiles/slmos.elf.dir/kernel/lib/lwip/src/core/ipv4/dhcp.c.obj(.bss)
        . = 0x2501558; *CMakeFiles/slmos.elf.dir/kernel/lib/lwip/src/core/ipv4/etharp.c.obj(.bss)
        . = 0x25016ea; *CMakeFiles/slmos.elf.dir/kernel/lib/lwip/src/core/ipv4/ip4.c.obj(.bss)
        . = 0x25016f0; *CMakeFiles/slmos.elf.dir/kernel/lib/lwip/src/core/ipv4/ip4_addr.c.obj(.bss)
        . = 0x2501700; *CMakeFiles/slmos.elf.dir/kernel/lib/lwip/src/core/ipv4/ip4_frag.c.obj(.bss)
        . = 0x2501710; *liblua.a:lua_stubs.c.obj(.bss)
        . = 0x26018e8; *liblua.a:lua_slm.c.obj(.bss)
        . = 0x26025a0; *libslm_runner.a:slm_runner.c.obj(.bss)
        . = 0x2602830; *libai_sched.a:sched_ai.c.obj(.bss)
        . = 0x2603278; *libai_sched.a:sched_xgb.c.obj(.bss)
        . = 0x2603298; *libai_sched.a:runtime_model.c.obj(.bss)
        . = 0x29899c0; *libai_sched.a:workloads.c.obj(.bss)
        . = 0x298a1c8; *libai_sched.a:sched_trace_ai.c.obj(.bss)
        *CMakeFiles/slmos.elf.dir/kernel/mm/vmm.c.obj(.bss)
        *CMakeFiles/slmos.elf.dir/kernel/tests/test_elf.c.obj(.bss)
        *(.bss .bss.*)
        *(COMMON)
        . = ALIGN(16);
        __bss_end = .;
    } > RAM :data

    /*
     * Stack - 16 KB, placed after BSS
     *
     * IMPORTANT: The stack must be part of the image's memory footprint
     * (up to __kernel_end) so that a loader reserves memory for it. It was
     * once just symbols outside any section, and the former kexec boot's
     * segment allocation did not include it (#1252 removed that boot).
     */
    .stack (NOLOAD) : {
        . = ALIGN(16);
        __stack_bottom = .;
        . = . + 0x4000;         /* 16 KB stack */
        __stack_top = .;
    } > RAM :data

    /* End of kernel image — align to SectionAlignment for PE SizeOfImage */
    . = ALIGN(0x10000);
    __kernel_end = .;

    /* Kernel virtual size (includes BSS) for PE SizeOfImage and the
     * ARM64 header's image_size (#1244) */
    _kernel_size = __kernel_end - _start;

    /* Kernel file size (excludes BSS): the UEFI relocation copy length,
     * used by boot.S's caches-off fallback copy (the stub's primary-path
     * copy, efi_prerelocate, uses __data_end - _start, the same value) */
    _kernel_file_size = __data_end - _start;

    /* PE .text section: code + rodata (everything before .data).
     * With .data at 64KB alignment, this is automatically section-aligned. */
    _kernel_code_size = __data_start - _start - 0x10000;

    /* PE .data section: initialized data.
     * VA = file offset of .data (relative to image base).
     * Raw size = .data content rounded up to FileAlignment (512 bytes).
     * Virtual size covers through __kernel_end so UEFI zero-fills the
     * BSS + stack portion when mapping .data into memory. This is what
     * lets the W^X-enforcing UEFI firmware map the whole region as
     * writable + non-executable, unblocking boot.S's BSS clear. */
    _kernel_data_va = __data_start - _start;
    _kernel_data_size = __data_end - __data_start;
    _kernel_data_file = __data_start - _start;
    _kernel_data_virtual_size = __kernel_end - __data_start;

    /* Discard unwanted sections */
    /DISCARD/ : {
        *(.comment)
        *(.note*)
        *(.eh_frame*)
    }
}

/* Sanity checks
 *
 * 64 MB image ceiling. The original 16 MB cap (0x81000000) was a
 * defensive bound from before AI_SCHED's weight blobs (~6 MB across
 * MLP + PPO) and the accumulated camera / network / telemetry
 * drivers pushed the bare-metal image past 13 MB. The 32 MB
 * intermediate cap (0x82000000) was sized for an 18-20 MB
 * `AI_SCHED=ON` build; #61 matrix capture measured the actual
 * post-AI build at ~34 MB (.bss alone is ~27 MB once `sched_dense_pool`,
 * `ctx_pool`, and `t_r16_synth_buffer` are linked in alongside the
 * MLP+PPO weight blobs), so 32 MB was too tight. 64 MB matches the
 * Pi 5 cap, stays well below the OP-TEE carveout at 0xBE000000,
 * and leaves headroom for further driver work before the next bump
 * is needed. */
ASSERT(__kernel_end < 0x84000000, "Kernel image too large!")

/* #1197: mmu_enable invalidates [_start, __kernel_end) by VA before the
 * primary turns its caches on (vmm_boot_caches_off_range). The BSS
 * clear and the boot stack are written with caches off, so both must
 * lie inside that range. */
ASSERT(__bss_start >= _start && __bss_end <= __kernel_end,
       "BSS outside the caches-off invalidate range (#1197)")
ASSERT(__stack_bottom >= _start && __stack_top <= __kernel_end,
       "Boot stack outside the caches-off invalidate range (#1197)")

/* PE/COFF invariants (SectionAlignment=0x10000, FileAlignment=0x200).
 * These must hold for UEFI to accept the PE/COFF image built from
 * this layout. Each assert would catch a specific regression in the
 * PE header or in the linker-emitted section boundaries. */

/* .data's VirtualAddress must be SectionAlignment-aligned. */
ASSERT((__data_start - _start) % 0x10000 == 0,
    "PE error: .data VA not aligned to SectionAlignment (64KB)")

/* .data's SizeOfRawData must be FileAlignment-aligned. */
ASSERT((__data_end - __data_start) % 0x200 == 0,
    "PE error: .data SizeOfRawData not aligned to FileAlignment (512)")

/* .text's SizeOfRawData must be FileAlignment-aligned. Holds today
 * because _kernel_code_size = __data_start - _start - 0x10000 and
 * __data_start is SectionAlignment-aligned (0x10000 ≫ 0x200), but
 * assert explicitly so a future linker change that moves .data onto
 * a smaller alignment breaks the build instead of producing an
 * invalid PE. */
ASSERT(_kernel_code_size % 0x200 == 0,
    "PE error: .text SizeOfRawData not aligned to FileAlignment (512)")

/* .data's PointerToRawData must be FileAlignment-aligned — same
 * reasoning as SizeOfRawData. `_kernel_data_file` is defined above
 * as `__data_start - _start`, so this tracks the section's file
 * placement. */
ASSERT(_kernel_data_file % 0x200 == 0,
    "PE error: .data PointerToRawData not aligned to FileAlignment (512)")

/* SizeOfImage must be SectionAlignment-aligned. `_kernel_size` is
 * already `__kernel_end - _start` where __kernel_end is forced
 * 0x10000-aligned above, so this is a belt-and-braces check in case
 * someone moves the ALIGN. */
ASSERT(_kernel_size % 0x10000 == 0,
    "PE error: SizeOfImage not aligned to SectionAlignment (64KB)")

/* .text and .data must not overlap. .text ends at VA 0x10000 +
 * _kernel_code_size; .data starts at VA _kernel_data_va. Would
 * catch the QEMU-linker bug where _kernel_code_size incorrectly
 * included the .data range. */
ASSERT(_kernel_data_va >= 0x10000 + _kernel_code_size,
    "PE error: .text and .data sections overlap")

/* .data's end VA (VirtualAddress + VirtualSize) must equal
 * SizeOfImage, i.e. no gap between .data and the end of the mapped
 * image. Would catch a _kernel_data_virtual_size miscalculation. */
ASSERT(_kernel_data_va + _kernel_data_virtual_size == _kernel_size,
    "PE error: .data end VA != SizeOfImage (layout inconsistency)")

/* Early EL2 VBAR (UEFI-direct diagnostic) invariants.
 *
 * The `jetson_early_vbar_el2` table in boot.S is loaded into
 * VBAR_EL2 by efi_stub_entry post-EBS. ARM64 requires VBAR to be
 * 0x800 (2048-byte) aligned — an unaligned table silently
 * misroutes every exception to garbage. The `.balign 0x800`
 * directive should take care of this, but assert explicitly so a
 * future edit (moving the table, wrapping it in an extra section,
 * inserting code before it) breaks the build instead of producing
 * a quietly-broken binary. */
ASSERT((jetson_early_vbar_el2 & 0x7FF) == 0,
    "Jetson early VBAR_EL2 table is not 2KB-aligned (ARM64 VBAR requirement)")

/* The handler writes 56 bytes (7 × uint64_t: magic, ESR, ELR, FAR,
 * SPSR, HCR, CurrentEL) into `jetson_early_fault_slot`. BSS gives
 * us 64 bytes; if someone shrinks the `.skip` the handler will run
 * off the end of the slot and stomp whatever BSS variable follows.
 * Pin the size via the next-symbol check. The first declared BSS
 * symbol after the slot is `__bss_end` if the slot is last in BSS,
 * but boot.S places the slot early in BSS so we can't rely on
 * that; instead use a paired marker symbol, defined below. */
ASSERT(jetson_early_fault_slot_end - jetson_early_fault_slot >= 64,
    "jetson_early_fault_slot too small (handler writes 56 bytes, need ≥ 64)")
