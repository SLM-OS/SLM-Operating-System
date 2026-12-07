"""Shared pieces of the C-side lock-audit analysis: the indirect edges the
static call graph cannot see, and the IRQs-off root groups."""
import os, re

INDIRECT = {
    # gic_lookup_handler(irq)() in el1_irq_handler (exceptions.c:383-386):
    # every gic_register_handler target
    'el1_irq_handler': ['macb_irq_handler', 'c8_intr_isr', 'c8_msi_isr', 'virtio_net_irq_handler'] +
                       ['mip1_trampoline_%d' % i for i in range(8)],
    # mip1_slots[n].handler (pcie_bcm2712.c:1153-1161): the only binder is hailo_pi5.c:488
    **{'mip1_trampoline_%d' % i: ['hailo_msi_trampoline'] for i in range(8)},
    # user_irq_handler (hailo_pi5.c:455-460), set by hailo_control.c:519/756
    'hailo_msi_trampoline': ['control_msi_handler'],
    # tegra_pcie_c8_msi_set_handler (eth_rtl8169.c:453)
    'tegra_pcie_c8_msi_dispatch': ['rtl_msi_handler'],
    # x86 IDT irq table (irq_register targets: platform_x86.c:84, timer_x86.c:179, virtio_net_pci.c:797)
    'exception_handler': ['lapic_timer_irq', 'resched_ipi_handler', 'virtio_net_pci_irq_handler'],
    # active_policy->assign_cpu (sched.c:1347, :3336) / ->tick (sched.c:3128)
    'scheduler_add_task': ['ai_mlp_assign_cpu', 'ai_ppo_assign_cpu', 'ai_hailo_assign_cpu',
                           'ai_xgb_assign_cpu', 'heuristic_assign_cpu', 'fallback_assign_cpu'],
    'sched_set_task_affinity': ['ai_mlp_assign_cpu', 'ai_ppo_assign_cpu', 'ai_hailo_assign_cpu',
                                'ai_xgb_assign_cpu', 'heuristic_assign_cpu', 'fallback_assign_cpu'],
    'scheduler_tick': ['heuristic_tick'],
    # syscall_table[sysno] in syscall_dispatch (syscall.c:358-367, :382)
    'syscall_dispatch': ['sys_exit_handler', 'sys_yield_handler', 'sys_send_handler',
                         'sys_recv_handler', 'sys_infer_handler', 'sys_sleep_handler',
                         'sys_log_handler', 'sys_touch_block_handler', 'sys_mmap_handler',
                         'sys_munmap_handler'],
}

LWIP_CALLBACKS = ['accept_cb', 'ctrl_err_cb', 'ctrl_recv_cb', 'data_err_cb', 'data_recv_cb',
                  'data_sent_cb', 'on_accept', 'on_err', 'on_recv', 'on_sent', 'on_tcp_err',
                  'on_tcp_recv', 'rx_err_cb', 'rx_recv_cb', 'tx_err_cb', 'tx_recv_cb', 'tx_sent_cb']


def keys_for(name, allkeys):
    if name in allkeys:
        return [name]
    return [k for k in allkeys if k.endswith('::' + name)] or [name]


def add_indirect(g, allkeys):
    for src, dsts in INDIRECT.items():
        for s in keys_for(src, allkeys):
            for d in dsts:
                for k in keys_for(d, allkeys):
                    g[s].add(k)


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
