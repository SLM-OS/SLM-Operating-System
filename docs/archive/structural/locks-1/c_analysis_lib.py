"""Shared pieces of the C-side lock-audit analysis: the indirect call sites
the static call graph cannot follow (resolved by hand, keyed by the call
site gcc reports for its "__indirect_call" edge), and the IRQs-off root
groups.

Every indirect call site that a lock section or an IRQs-off root group can
reach and that is NOT in INDIRECT is reported as unresolved by
c_analysis.py, so a missing edge shows up in the output instead of being
silently absent."""
import os
import re

import cg

_ASSIGN = ['ai_mlp_assign_cpu', 'ai_ppo_assign_cpu', 'ai_hailo_assign_cpu',
           'ai_xgb_assign_cpu', 'heuristic_assign_cpu', 'fallback_assign_cpu']
_BLK = {
    'read': ['ramdisk_read', 'sdhci_blkdev_read', 'persistent_lfs_read'],
    'prog': ['ramdisk_prog', 'sdhci_blkdev_prog', 'persistent_lfs_prog'],
    'erase': ['ramdisk_erase', 'sdhci_blkdev_erase', 'persistent_lfs_erase'],
    'sync': ['ramdisk_sync', 'sdhci_blkdev_sync', 'persistent_lfs_sync'],
}

INDIRECT = {
    # oplib_cold.c: raw_tlb_invalidate is the address space's original
    # tlb_invalidate (oplib_cold.c:70), cold_tlb_invalidate (oplib_gpu_as.c:105)
    'kernel/gpu/oplib_cold.c:60': ['cold_tlb_invalidate'],
    'kernel/gpu/oplib_cold.c:229': ['cold_tlb_invalidate'],
    # slm_gpu_call_locked's fn(arg): every callback passed to it in the tree
    # (`git grep slm_gpu_call_locked(`, as dispatch_callers.py lists them)
    'kernel/src/slm_ffi.c:1343': ['cold_tlb_locked_cb', 'gpu_launch_kernel_locked_cb', 'gpu_run_mnist_locked_cb',
                                  'gpu_submit_compute_locked_cb', 'gpu_submit_locked_cb', 'oplib_rmsnorm_locked_cb',
                                  'oplib_rope_locked_cb', 'oplib_smoke_locked_cb', 'publish_locked',
                                  'store_active_locked', 'wpool_publish_cb'],
    # gic_lookup_handler(irq)() in el1_irq_handler: every gic_register_handler target
    'kernel/arch/arm64/exceptions.c:386': ['macb_irq_handler', 'c8_intr_isr', 'c8_msi_isr',
                                           'virtio_net_irq_handler'] +
                                          ['mip1_trampoline_%d' % i for i in range(8)],
    # mip1_slots[n].handler (pcie_bcm2712.c:1153-1169): the only binder is hailo_pi5.c:488
    **{'kernel/drivers/pcie/pcie_bcm2712.c:%d' % (1162 + i): ['hailo_msi_trampoline'] for i in range(8)},
    # user_irq_handler (hailo_pi5.c:455-460), set by hailo_control.c:519/756
    'kernel/ai_accel/hailo/hailo_pi5.c:458': ['control_msi_handler'],
    # g_msi_handler[v] (pcie_tegra234_c8_cold.c:1215-1217), set by eth_rtl8169.c:453
    'kernel/drivers/pcie/pcie_tegra234_c8_cold.c:1217': ['rtl_msi_handler'],
    # x86 irq_handlers[irq] (idt.c:280): platform_x86.c:84, timer_x86.c:179, virtio_net_pci.c:797
    'kernel/arch/x86_64/idt.c:280': ['lapic_timer_irq', 'resched_ipi_handler', 'virtio_net_pci_irq_handler'],
    # active_policy->assign_cpu / ->tick
    'kernel/sched/sched.c:1347': _ASSIGN,
    'kernel/sched/sched.c:3336': _ASSIGN,
    'kernel/sched/sched.c:3128': ['heuristic_tick'],
    # syscall_table[sysno] (syscall.c:357-388)
    'kernel/src/syscall.c:388': ['sys_exit_handler', 'sys_yield_handler', 'sys_send_handler',
                                 'sys_recv_handler', 'sys_infer_handler', 'sys_sleep_handler',
                                 'sys_log_handler', 'sys_touch_block_handler', 'sys_mmap_handler',
                                 'sys_munmap_handler'],
    # LittleFS lfs->cfg->read/prog/sync/erase: config set at littlefs_slm.c:328-331 and :441-444
    'kernel/lib/littlefs/lfs.c:95': ['lfs_blkdev_read'],
    'kernel/lib/littlefs/lfs.c:116': ['lfs_blkdev_read'],
    'kernel/lib/littlefs/lfs.c:181': ['lfs_blkdev_prog'],
    'kernel/lib/littlefs/lfs.c:220': ['lfs_blkdev_sync'],
    'kernel/lib/littlefs/lfs.c:277': ['lfs_blkdev_erase'],
    # dev->ops->read/prog/erase/sync: the three blkdev_ops tables
    # (ramdisk.c:111, sdhci.c:854, persistent_lfs_store.c:439)
    'kernel/fs/littlefs_slm.c:127': _BLK['read'],
    'kernel/fs/littlefs_slm.c:143': _BLK['prog'],
    'kernel/fs/littlefs_slm.c:158': _BLK['erase'],
    'kernel/fs/littlefs_slm.c:173': _BLK['sync'],
    # export_fn in component_hot_swap_stateful: lua_slm.c export_registry (:399-402)
    'kernel/src/component_runtime.c:914': ['sensor_monitor_export_state'],
    # FatFs disk_read/disk_write/disk_ioctl: fatfs_attached_dev->ops (the same three tables)
    'kernel/lib/fatfs/diskio.c:106': _BLK['read'],
    'kernel/lib/fatfs/diskio.c:129': _BLK['prog'],
    'kernel/lib/fatfs/diskio.c:145': _BLK['sync'],
    # LittleFS internal callbacks: the address-taken callback functions of lfs.c
    # (addr_taken.py kernel/lib/littlefs/lfs.c, the cb-typed subset)
    **{'kernel/lib/littlefs/lfs.c:%d' % l: ['lfs_alloc_lookahead', 'lfs_dir_commit_commit',
                                             'lfs_dir_commit_size', 'lfs_dir_find_match',
                                             'lfs_dir_traverse_filter', 'lfs_fs_parent_match',
                                             'lfs_fs_size_count']
       for l in (1047, 1058, 1281, 3001, 3022, 4654, 4687)},
    # Lua: allocator, panic and warning functions installed by luaL_newstate
    # (lauxlib.c:1108-1113, the only state constructor used, lua_slm.c:4989)
    'kernel/lib/lua/src/lmem.c:153': ['l_alloc'],
    'kernel/lib/lua/src/lmem.c:167': ['l_alloc'],
    'kernel/lib/lua/src/lmem.c:180': ['l_alloc'],
    'kernel/lib/lua/src/lmem.c:206': ['l_alloc'],
    'kernel/lib/lua/src/ldo.c:130': ['panic'],
    'kernel/lib/lua/src/lstate.c:426': ['warnfoff', 'warnfon', 'warnfcont'],
    # lua_sethook is never called in the tree, so the hook pointer is always NULL
    'kernel/lib/lua/src/ldo.c:353': [],
    # Hailo platform ops: the only hailo_platform is hailo_pi5.c:565-574
    **{'kernel/ai_accel/hailo/hailo_core.c:%d' % l: ['pi5_write32'] for l in (109, 112, 114, 117, 120, 140, 142)},
    'kernel/ai_accel/hailo/hailo_core.c:131': ['pi5_read32'],
    'kernel/ai_accel/hailo/hailo_core.c:133': ['pi5_read32'],
    'kernel/ai_accel/hailo/hailo_core.c:123': ['pi5_mb'],
    'kernel/ai_accel/hailo/hailo_core.c:144': ['pi5_mb'],
    'kernel/ai_accel/hailo/hailo_core.c:208': ['pi5_bar4_write'],
    # BPMP: post-op hook (emc_hold.c:265) and the IVC doorbell callbacks (mrq.c:73-76)
    'kernel/drivers/bpmp/bpmp.c:39': ['post_op_hook'],
    'kernel/drivers/bpmp/ivc.c:138': ['ring_bpmp_doorbell'],
    'kernel/drivers/bpmp/ivc.c:169': ['ring_bpmp_doorbell'],
    'kernel/drivers/bpmp/ivc.c:190': ['ring_bpmp_doorbell'],
    'kernel/drivers/bpmp/ivc.c:153': ['bpmp_has_notified'],
    'kernel/drivers/bpmp/ivc.c:154': ['ack_bpmp_notification'],
    # EMC hold ops (emc_hold.c:145-148)
    'kernel/drivers/emc_hold.c:39': ['bpmp_emc_get'],
    'kernel/drivers/emc_hold.c:67': ['bpmp_emc_get'],
    'kernel/drivers/emc_hold.c:91': ['bpmp_emc_get'],
    'kernel/drivers/emc_hold.c:58': ['bpmp_emc_request'],
    'kernel/drivers/emc_hold.c:89': ['bpmp_emc_request'],
    # PCIe host_ops: pcie_bcm2712.c:1346-1353, pcie_qemu_gpex.c:190-197
    'kernel/drivers/pcie/pcie_core.c:636': ['bcm2712_config_read16', 'gpex_config_read16'],
    'kernel/drivers/pcie/pcie_core.c:676': ['bcm2712_config_read16', 'gpex_config_read16'],
    'kernel/drivers/pcie/pcie_core.c:640': ['bcm2712_config_read32', 'gpex_config_read32'],
    'kernel/drivers/pcie/pcie_core.c:643': ['bcm2712_config_write32', 'gpex_config_write32'],
    'kernel/drivers/pcie/pcie_core.c:665': ['bcm2712_map_bar', 'gpex_map_bar'],
    'kernel/drivers/pcie/pcie_core.c:680': ['bcm2712_config_read8', 'gpex_config_read8'],
    'kernel/drivers/pcie/pcie_core.c:684': ['bcm2712_config_read8', 'gpex_config_read8'],
    'kernel/drivers/pcie/pcie_core.c:685': ['bcm2712_config_read8', 'gpex_config_read8'],
    'kernel/drivers/pcie/pcie_core.c:705': ['bcm2712_alloc_msi', 'gpex_alloc_msi'],
    'kernel/drivers/pcie/pcie_core.c:728': ['bcm2712_bind_irq_handler', 'gpex_bind_irq_handler'],
    # gpu_drv->sync_for_gpu (gpu_nvidia.c:264, gpu_stub.c:200)
    'kernel/gpu/gpu.c:163': ['nvidia_sync_for_gpu', 'stub_sync_for_gpu'],
    # lwIP netif->output (lwip_slm.c:1118, netif.c:174 loopback, :324 null) and the
    # only pbuf custom free in the build (ip4_frag.c:836)
    'kernel/lib/lwip/src/core/ipv4/ip4.c:1041': ['etharp_output', 'netif_loop_output_ipv4', 'netif_null_output_ip4'],
    'kernel/lib/lwip/src/core/ipv4/ip4_frag.c:872': ['etharp_output', 'netif_loop_output_ipv4', 'netif_null_output_ip4'],
    'kernel/lib/lwip/src/core/pbuf.c:770': ['ipfrag_free_pbuf_custom'],
    # sched_policy_heuristic.assign_cpu (sched_heuristic.c:175) and the AI infer_fn
    # arguments of ai_assign_cpu_common (sched_ai.c:274, :361, :367, :677)
    'kernel/sched/ai/sched_ai.c:118': ['heuristic_assign_cpu'],
    'kernel/sched/ai/sched_ai.c:129': ['heuristic_assign_cpu'],
    'kernel/sched/ai/sched_xgb.c:99': ['heuristic_assign_cpu'],
    'kernel/sched/ai/sched_xgb.c:118': ['heuristic_assign_cpu'],
    'kernel/sched/ai/sched_xgb.c:139': ['heuristic_assign_cpu'],
    'kernel/sched/ai/sched_ai.c:89': ['ai_schedule_mlp_via_device', 'test_forced_infer', 'ai_schedule_ppo',
                                      'ai_schedule_mlp_via_hailo'],
    # task->cleanup (task_set_cleanup callers: component_runtime.c:697, elf.c:537)
    'kernel/sched/task.c:930': ['component_task_cleanup', 'elf_cleanup'],
    # g_test_create_hook: set only by kernel/tests (NULL in production builds)
    'kernel/src/boot_media.c:33': [],
    # builtin_components[].run (component_runtime.c:524, the only .run)
    'kernel/src/component_runtime.c:571': ['slm_runner_component_run'],
    # now() argument: dump_now (fault_dump.c) is the only non-test caller's argument
    'kernel/src/fault_dump.c:71': ['dump_now'],
    'kernel/src/fault_dump.c:82': ['dump_now'],
    'kernel/src/fault_dump.c:86': ['dump_now'],
    'kernel/src/kprintf.c:69': ['dump_now'],
    'kernel/src/kprintf.c:76': ['dump_now'],
    # kprintf output sinks (kprintf.c:179, :192; kprintf_float.c:417 is a test sink)
    **{'kernel/src/kprintf.c:%d' % l: ['uart_out_putc', 'buf_out_putc']
       for l in (240, 253, 284, 286, 326, 365, 372, 377, 426, 428, 552, 553, 593, 603, 604)},
    **{'kernel/src/kprintf_float.c:%d' % l: ['uart_out_putc', 'buf_out_putc', 'test_buf_putc']
       for l in (318, 360, 362, 365, 368)},
    # shell io->write (shell_io_tcp.c:1090/:1494, shell_io_uart.c:68)
    'kernel/src/shell_io.c:102': ['tcp_write_buf', 'uart_write'],
    # telnet parser ops (shell_io_tcp.c:520-526)
    'kernel/src/telnet.c:21': ['telnet_send_to_peer'],
    'kernel/src/telnet.c:32': ['telnet_send_to_peer'],
    'kernel/src/telnet.c:243': ['telnet_send_to_peer'],
    'kernel/src/telnet.c:178': ['telnet_on_naws'],
    'kernel/src/telnet.c:194': ['telnet_on_term_type'],
    'kernel/src/telnet.c:236': ['telnet_on_interrupt'],
    'kernel/src/telnet.c:214': ['telnet_inject_rx'],
    'kernel/src/telnet.c:312': ['telnet_inject_rx'],
    'kernel/src/telnet.c:315': ['telnet_inject_rx'],
    'kernel/src/telnet.c:337': ['telnet_inject_rx'],
    # inference_device ops->run (inference_device_hailo.c:3068, inference_cpu.c:114)
    'kernel/inference/inference_device.c:121': ['hailo_backend_run', 'cpu_mlp_run'],
    # lwIP netif->linkoutput (lwip_slm.c:1119)
    'kernel/lib/lwip/src/netif/ethernet.c:320': ['slm_netif_output'],
    # shell_putc sess->io->write (as shell_io.c:102)
    'kernel/src/shell.c:899': ['tcp_write_buf', 'uart_write'],
    # slm_runner_test_start_hook: set only by kernel/tests
    'kernel/src/slm_runner.c:799': [],
    # alloc_fn = hailo_platform->dma_alloc / dma_alloc_low (hailo_pi5.c:569-570)
    'kernel/ai_accel/hailo/hailo_tensor.c:70': ['pi5_dma_alloc', 'pi5_dma_alloc_low'],
    'kernel/ai_accel/hailo/hailo_vdma.c:85': ['pi5_dma_alloc', 'pi5_dma_alloc_low'],
    # RTL8168 core: dev->tx_release (eth_rtl8169.c:509), dev->dma ops (:280-282),
    # WR8 -> hw->io->wr8 (eth_rtl8169_hw.c:26; io ops eth_rtl8169.c:257)
    'kernel/drivers/eth_rtl8169_hw.c:1250': ['net_driver_tx_release'],
    'kernel/drivers/eth_rtl8169_hw.c:1276': ['net_driver_tx_release'],
    'kernel/drivers/eth_rtl8169_hw.c:1350': ['dma_clean'],
    'kernel/drivers/eth_rtl8169_hw.c:1351': ['dma_addr'],
    'kernel/drivers/eth_rtl8169_hw.c:1354': ['mmio_wr8'],
    'kernel/drivers/eth_rtl8169_hw.c:1129': ['rtl_link_event'],      # eth_rtl8169.c:504
    'kernel/drivers/eth_rtl8169_hw.c:1646': ['rtl_link_event'],
    'kernel/drivers/eth_rtl8169_hw.c:1626': ['mmio_rd8'],            # RD8/RD16/WR16 -> io ops :256-257
    'kernel/drivers/eth_rtl8169_hw.c:1659': ['mmio_rd16'],
    'kernel/drivers/eth_rtl8169_hw.c:1675': ['mmio_wr16'],
    'kernel/drivers/eth_rtl8169_hw.c:1678': ['mmio_wr16'],
    # lwIP: netif->input (lwip_slm.c:1218-1219), the cyclic timer table (timeouts.c,
    # lwip_cyclic_timers), no netif status callback is ever set in the tree
    'kernel/net/lwip_slm.c:1736': ['ethernet_input'],
    'kernel/lib/lwip/src/core/timeouts.c:390': ['tcp_tmr', 'ip_reass_tmr', 'etharp_tmr', 'dhcp_coarse_tmr',
                                                'dhcp_fine_tmr', 'acd_tmr', 'igmp_tmr', 'dns_tmr', 'nd6_tmr',
                                                'ip6_reass_tmr', 'mld6_tmr', 'dhcp6_tmr', 'tcpip_tcp_timer',
                                                'lwip_cyclic_timer'],
    'kernel/lib/lwip/src/core/netif.c:504': [],
    # cyclic->handler: the same lwip_cyclic_timers table
    'kernel/lib/lwip/src/core/timeouts.c:241': ['tcp_tmr', 'ip_reass_tmr', 'etharp_tmr', 'dhcp_coarse_tmr',
                                                'dhcp_fine_tmr', 'acd_tmr', 'igmp_tmr', 'dns_tmr', 'nd6_tmr',
                                                'ip6_reass_tmr', 'mld6_tmr', 'dhcp6_tmr'],
    # dns found callback: no SLM caller of dns_gethostbyname, so no request is ever queued
    'kernel/lib/lwip/src/core/dns.c:983': [],
    # json_object_walk visitors (iperf3_proto.c:335, :583, :601)
    'kernel/net/iperf3_proto.c:142': ['params_visit', 'stream_visit', 'results_visit'],
    'kernel/src/telnet.c:290': ['telnet_send_to_peer'],
    'kernel/lib/lua/src/lstate.c:282': ['l_alloc'],
}
# lwIP callback dispatch (TCP_EVENT_*, pcb->recv for raw/udp): the targets are
# the callbacks registered with tcp_recv/tcp_sent/tcp_err/tcp_accept/tcp_poll/
# udp_recv/raw_recv outside kernel/lib (LWIP_CALLBACKS below) plus lwIP's own
# tcp_recv_null default.
for _s in ('kernel/lib/lwip/src/core/raw.c:178', 'kernel/lib/lwip/src/core/udp.c:404',
           'kernel/lib/lwip/src/core/tcp.c:622', 'kernel/lib/lwip/src/core/tcp.c:1568',
           'kernel/lib/lwip/src/core/tcp.c:1581', 'kernel/lib/lwip/src/core/tcp_in.c:454',
           'kernel/lib/lwip/src/core/tcp_in.c:475', 'kernel/lib/lwip/src/core/tcp_in.c:508',
           'kernel/lib/lwip/src/core/tcp_in.c:548', 'kernel/lib/lwip/src/core/tcp_in.c:618',
           'kernel/lib/lwip/src/core/tcp_in.c:674', 'kernel/lib/lwip/src/core/tcp_in.c:930',
           'kernel/lib/lwip/src/core/tcp_in.c:973', 'kernel/lib/lwip/src/core/tcp.c:1413',
           'kernel/lib/lwip/src/core/tcp.c:1428'):
    INDIRECT[_s] = 'LWIP_CALLBACKS'

# Ops-table calls resolved by field name: a site whose text is
# `<object>-><field>(` gets every `.field = fn` initialiser in the listed
# files (the only definitions of that ops struct in the tree).
PATTERNS = {
    'hailo_platform': ['kernel/ai_accel/hailo/hailo_pi5.c'],
    'gsp_platform': ['kernel/arch/arm64/nvidia_gsp_platform.c', 'kernel/arch/x86_64/nvidia_gsp_platform.c'],
    # C8 ops (pcie_tegra194.c:230-245 hardware, :265-280 stub)
    'o': ['kernel/drivers/pcie/pcie_tegra194.c'],
    'g_ops': ['kernel/drivers/pcie/pcie_tegra194.c'],
    'driver': ['kernel/drivers/eth_rtl8169.c', 'kernel/drivers/macb.c', 'kernel/drivers/virtio_net.c',
               'kernel/drivers/virtio_net_pci.c'],
}
# The same, scoped to the file holding the call site: (file, pointer var) ->
# files whose `.field = fn` initialisers list the targets.
PATTERNS_IN = {
    # struct ga10b_gpu_ops: the only instance is cold_gpu_ops (ga10b_cold.c:1013)
    ('kernel/gpu/nvidia/ga10b_chan.c', 'ops'): ['kernel/gpu/nvidia/ga10b_cold.c'],
    # operator metadata table (operator_dispatch.c, 7 kinds x build_cbuf/launch_shape)
    ('kernel/gpu/operator_dispatch.c', 'meta'): ['kernel/gpu/operator_dispatch.c'],
    # struct oplib_as: the only instance is oplib_gpu_as.c:104-106
    ('kernel/gpu/oplib_gpu_as.c', 'as'): ['kernel/gpu/oplib_gpu_as.c'],
    # c->ops is the cold struct ga10b_gpu_ops (ga10b_cold.c:1013)
    ('kernel/gpu/oplib_gpu_as.c', 'ops'): ['kernel/gpu/nvidia/ga10b_cold.c'],
}
ROOT = '.'
_SRC = {}


def _line(path, n):
    if path not in _SRC:
        try:
            _SRC[path] = open(os.path.join(ROOT, path), errors='replace').read().split('\n')
        except OSError:
            _SRC[path] = []
    L = _SRC[path]
    return L[n - 1] if 0 < n <= len(L) else ''


def resolve(site):
    """Targets for an indirect call site, or None when unresolved."""
    if site in INDIRECT:
        v = INDIRECT[site]
        return LWIP_CALLBACKS + ['tcp_recv_null'] if v == 'LWIP_CALLBACKS' else v
    f, _, n = site.rpartition(':')
    m = re.search(r'\b(\w+)->(\w+)\s*\(', _line(f, int(n)) if n.isdigit() else '')
    if m and (m.group(1) in PATTERNS or (f, m.group(1)) in PATTERNS_IN):
        out = []
        for tf in PATTERNS_IN.get((f, m.group(1)), PATTERNS.get(m.group(1), [])):
            for l in open(os.path.join(ROOT, tf), errors='replace'):
                for t in re.findall(r'\.%s\s*=\s*(\w+)' % m.group(2), l):
                    if t != 'NULL' and t not in out:
                        out.append(t)
        return out
    return None


# Indirect sites deliberately left unresolved: Lua's protected-call body and
# its C-function dispatch. Any Lua C function or Lua function can be the
# target. From the lua_slm.c lock sections every path to them starts with an
# error raised inside luaL_ref / luaL_unref (luaD_throw, luaG_runerror: the
# message handler, __close / metamethod calls, the panic function). The
# record handles that error escape as one hazard (#1449) instead of
# enumerating every function; luaL_unref cannot raise there (see the rows).
LEFT_UNRESOLVED = {
    'kernel/lib/lua/src/ldo.c:144': 'luaD_rawrunprotected (*f)(L, ud): protected-call body',
    'kernel/lib/lua/src/ldo.c:529': 'luaD_precall (*f)(L): any Lua C function',
}

LWIP_CALLBACKS = ['accept_cb', 'ctrl_err_cb', 'ctrl_recv_cb', 'data_err_cb', 'data_recv_cb',
                  'data_sent_cb', 'on_accept', 'on_err', 'on_recv', 'on_sent', 'on_tcp_err',
                  'on_tcp_recv', 'rx_err_cb', 'rx_recv_cb', 'tx_err_cb', 'tx_recv_cb', 'tx_sent_cb']


def keys_for(name, allkeys):
    if name in allkeys:
        return [name]
    return [k for k in allkeys if k.endswith('::' + name)] or [name]


MISSING = set()   # INDIRECT targets with no definition in the loaded build

# Direct edges that exist in the graph but cannot run, each with the reason
# read from the source. add_indirect() removes them. Keep this list short:
# every entry is a claim the record repeats.
CUT = {
    # tcp_shell_server.c on_accept frees only the session it allocated a few
    # lines earlier (:194 -> :208 / :231). A fresh session has no Lua state
    # (shell_session.c:237 skips lua_slm_close when s->lua is NULL) and no
    # open xput file (shell_xput_session_close_for finds nothing), so the
    # free cannot reach Lua, LittleFS or the block devices from net_poll.
    ('kernel/src/tcp_shell_server.c::on_accept', 'shell_session_free'):
        'on_accept frees only a session it has just allocated (no Lua state, no xput file)',
}


def add_indirect(g, allkeys):
    """Add an edge from every function holding a resolved indirect site to its targets."""
    MISSING.clear()
    for d in {t for ts in INDIRECT.values() if isinstance(ts, list) for t in ts}:  # (pattern targets are read from ops tables)
        if d not in allkeys and not any(k.endswith('::' + d) for k in allkeys):
            MISSING.add(d)
    for fn, sites in cg.INDIRECT_SITES.items():
        for s in sites:
            for d in (resolve(s) or ()):
                for k in keys_for(d, allkeys):
                    g[fn].add(k)
    for (a, b) in CUT:
        for ka in keys_for(a, allkeys) if '::' not in a else [a]:
            for kb in keys_for(b, allkeys):
                g.get(ka, set()).discard(kb)


def unresolved(seen):
    """Indirect call sites inside the reached functions that INDIRECT does not resolve."""
    out = set()
    for fn in seen:
        for s in cg.INDIRECT_SITES.get(fn, ()):
            if resolve(s) is None:
                out.add(s)
    return sorted(out)


def groups(root):
    gr = {
        'ISR': ['el1_irq_handler', 'el1_fiq_handler', 'maybe_arm_resched_trampoline', 'exception_handler'],
        'SYSCALL': ['el0_sync_handler', 'el0_serror_handler'],
        'FAULT': ['el1_sync_handler', 'el1_serror_handler'],
        'SCHED': ['schedule'],
    }
    # net_poll's lwip_core_lock() section (irq_save-based) and the lwIP
    # callbacks it runs: every call made between lwip_slm.c:1908 and :2018,
    # plus every function registered with tcp_recv/tcp_sent/tcp_err/
    # tcp_accept/tcp_poll/udp_recv outside kernel/lib.
    src = open(os.path.join(root, 'kernel/net/lwip_slm.c')).read().split('\n')
    KW = {'if', 'for', 'while', 'switch', 'return', 'sizeof'}
    sec = set()
    for s in src[1907:2018]:
        sec |= {c for c in re.findall(r'\b([A-Za-z_]\w*)\s*\(', s) if c not in KW}
    gr['NETPOLL'] = sorted(sec - {'lwip_core_lock', 'lwip_core_unlock'}) + LWIP_CALLBACKS
    return gr
