#!/usr/bin/env python3
"""Generate the audit table rows (markdown) from the analysis outputs.

usage: gen_table.py <worktree> <workdir>
reads  <workdir>/c_sections.txt c_ctx.txt sections_reach_all.txt g3_hits.txt g4_hits.txt
       g3_facts.txt g4_facts.txt
writes the table to stdout."""
import sys, os, re, collections

root, wd = sys.argv[1], sys.argv[2]

def rd(n):
    return open(os.path.join(wd, n)).read().split('\n')

# ---------------------------------------------------------------- C rows
secs = []
for line in rd('c_sections.txt'):
    m = re.match(r'(\S+) \[(\S+)\] lock=(.*?) end=(\S+) calls=(.*)$', line.strip())
    if m:
        secs.append(m.groups())
ctx = {}
for line in rd('c_ctx.txt'):
    if ' | ' in line:
        p = line.split(' | ')
        ctx[p[0]] = p[3].replace('ctx=', '')

CTXTXT = {
    'ISR': 'ISR', 'SYSCALL': 'EL0 syscall', 'NETPOLL': 'net_poll/lwIP cb', 'SCHED': 'schedule()',
    'FAULT': 'fault handler',
}

def ctx_text(site):
    c = ctx.get(site, '')
    if c == 'task-only':
        return 'tasks only (no IRQs-off root reaches it)'
    if c.startswith('no-node'):
        return 'not a call-graph node (inlined, macro or not built); callers by reading'
    return 'tasks + ' + ', '.join(CTXTXT[x] for x in c.split(','))

# Per-lock caller summaries (by reading), keyed by file and lock expression.
CLOCK = {
    ('kernel/ai_accel/hailo/hailo_control.c', '&control_waiter_lock'): 'Hailo MSI handler (ISR) and the waiting control task',
    ('kernel/ai_accel/hailo/hailo_core.c', '&atr0_lock'): 'Hailo BAR4 window read/write from driver tasks',
    ('kernel/ai_accel/hailo/hailo_pi5.c', '&irq_lock'): 'Hailo MSI handler registration (task)',
    ('kernel/drivers/blkdev.c', '&blkdev_lock'): 'block-device registry (boot, VFS tasks)',
    ('kernel/drivers/bpmp/mrq.c', '&g_mrq_lock'): 'BPMP MRQ send from driver/shell tasks',
    ('kernel/drivers/camrtc/camrtc.c', '&g_camrtc_lock'): 'camera RCE message send (tasks)',
    ('kernel/drivers/emc_hold.c', '&g_hold_lock'): 'EMC floor hold (boot, shell, fan/thermal tasks)',
    ('kernel/drivers/i2c/i2c_tegra.c', '&bus->lock'): 'Tegra I2C bus state (cold bring-up, camera tasks)',
    ('kernel/drivers/i2c/i2c_tegra_xfer.c', '&bus->lock'): 'Tegra I2C transfer entry (camera tasks)',
    ('kernel/drivers/macb.c', '&tx_lock'): 'MACB TX path (net_pump) and TX reap',
    ('kernel/drivers/pcie/pcie_bcm2712.c', '&cfg_lock'): 'BCM2712 config-space accessors (boot, drivers)',
    ('kernel/drivers/pcie/pcie_bcm2712.c', '&msi_lock'): 'BCM2712 MSI vector alloc/bind (driver init)',
    ('kernel/drivers/persistent_lfs_store.c', '&priv->lock'): 'LittleFS block-device callbacks, flush task',
    ('kernel/drivers/ramdisk.c', '&priv->lock'): 'ramdisk block callbacks (VFS tasks)',
    ('kernel/drivers/sdhci.c', '&p->lock'): 'SDHCI block read/prog (VFS tasks)',
    ('kernel/drivers/tegra_fan.c', '&g_fan_lock'): 'fan control task and shell `thermal fan`',
    ('kernel/drivers/usb/xhci/xhci_xfer.c', '&xhci_urb_slot_lock'): 'xHCI URB slot table (USB tasks, event polling)',
    ('kernel/drivers/virtio_net.c', '&rx_lock'): 'virtio-net RX (net_pump)',
    ('kernel/drivers/virtio_net.c', '&tx_lock'): 'virtio-net TX (net_pump) and its IRQ handler',
    ('kernel/drivers/virtio_net_pci.c', '&pci_net.rx_lock'): 'virtio-net-pci RX (net_pump)',
    ('kernel/drivers/virtio_net_pci.c', '&pci_net.tx_lock'): 'virtio-net-pci TX (net_pump) and its IRQ handler',
    ('kernel/fs/littlefs_slm.c', '&mnt->lock'): 'LittleFS VFS ops (shell, Lua, telnet tasks)',
    ('kernel/fs/littlefs_slm.c', '&mounts_lock'): 'LittleFS mount table (mount/unmount)',
    ('kernel/inference/inference_device_hailo.c', '&slots_lock'): 'Hailo backend model slots (shell, ai_hailo policy)',
    ('kernel/ipc/ipc.c', '&buffer->lock'): 'shared-buffer map/unmap (tasks)',
    ('kernel/ipc/ipc.c', '&ipc_state.lock'): 'IPC queue/buffer tables (tasks)',
    ('kernel/ipc/ipc.c', 'lock'): 'block_on_queue re-acquire for msg_send/msg_recv',
    ('kernel/ipc/ipc.c', '&queue->lock'): 'message queue send/recv (tasks)',
    ('kernel/ipc/pi_mutex.c', '&mutex->guard'): 'pi_mutex lock/unlock (tasks)',
    ('kernel/ipc/pi_mutex.c', '&pi_floor.lock'): 'PI floor update from pi_mutex lock/unlock',
    ('kernel/mm/kbuf.c', '&g_lock'): 'kbuf allocator (drivers, tasks)',
    ('kernel/mm/pmm.c', '&pmm_lock'): 'PMM alloc/free/stats (all subsystems)',
    ('kernel/mm/vmm.c', '&asid_lock'): 'ASID alloc/free (task create/destroy, reaper)',
    ('kernel/mm/vmm.c', '&vmm_lock'): 'kernel page-table updates (tasks)',
    ('kernel/net/ssh/sshd.c', '&c->lock'): 'sshd per-connection ring (lwIP callbacks, session task)',
    ('kernel/net/ssh/sshd.c', '&g_mod_lock'): 'sshd module state (lwIP accept, session tasks, shell)',
    ('kernel/net/ssh/wolf_heap.c', '&g_lock'): 'wolfSSH heap (sshd tasks)',
    ('kernel/sched/ai/runtime_model.c', '&sched_model_lock'): 'sched model store (shell/Lua staging, AI policies in assign_cpu)',
    ('kernel/sched/ai/runtime_model.c', '&sched_model_stage_lock'): 'sched model staging scratch (shell/Lua)',
    ('kernel/sched/sched.c', 'SPINLOCK_AT(rq_lock, cpu)'): 'run queues: schedule(), tick, add/migrate (17 wrapper call sites)',
    ('kernel/sched/sched.c', 'SPINLOCK_AT(rq_lock, old_cpu)'): 'sched_migrate_task second run-queue lock',
    ('kernel/sched/sched.c', 'SPINLOCK_AT(rq_lock, target_cpu)'): 'sched_migrate_task second run-queue lock',
    ('kernel/sched/sched.c', 'SPINLOCK_AT(steal_deque_lock, cpu)'): 'steal deques: add/terminate (task, ISR wake path)',
    ('kernel/sched/sched.c', 'SPINLOCK_AT(steal_deque_lock, victim)'): 'steal deques: thief in schedule()/idle',
    ('kernel/sched/smp.c', '&test_lock'): 'boot spinlock self-test only',
    ('kernel/sched/task_sleep.c', '&sleep_queue_lock'): 'sleep queue: task_sleep_ms (task), tick wake (ISR), MSI wake (ISR)',
    ('kernel/src/boot_media.c', '&g_boot_media_lock'): 'FatFs boot-media acquire/release (shell, model load)',
    ('kernel/src/component_runtime.c', '&direct_channel_lock'): 'component direct channels (component tasks)',
    ('kernel/src/component_runtime.c', '&swap_state_lock'): 'hot-swap state buffer (shell/Lua, component task)',
    ('kernel/src/lua_slm.c', '&lua_msg_subs_lock'): 'Lua msg subscriptions (Lua tasks)',
    ('kernel/src/lua_slm.c', '&lua_state_slots_lock'): 'Lua state slots (Lua tasks)',
    ('kernel/src/lua_stubs.c', '&heap_lock'): 'Lua/libc malloc/free/realloc (Lua tasks; lwIP accept via session free)',
    ('kernel/src/rng.c', '&g_rng_lock'): 'kernel RNG (boot, tasks)',
    ('kernel/src/shell_io_tcp.c', '&ctx->rx_lock'): 'telnet RX ring: lwIP recv cb (net_poll) and shell task',
    ('kernel/src/shell_io_tcp.c', '&ctx->tx_lock'): 'telnet TX ring: shell task and net_poll drain',
    ('kernel/src/shell_io_tcp.c', '&pool_lock'): 'telnet context pool (lwIP accept, session teardown)',
    ('kernel/src/shell_session.c', '&pool_lock'): 'shell session pool (lwIP accept, session teardown)',
    ('kernel/src/slm_ffi.c', '&g_gpu_dispatch_lock'): 'GPU dispatch: shell verbs, MNIST/sched-MLP/eviction/oplib callers',
}

R1 = ('R1: irqsave masks DAIF.I before spinning, so the holder is neither preempted nor '
      'interrupted on its CPU')
SECOK = 'section makes no blocking call and takes no plain lock (S-check)'

C_NOTE = {
    'kernel/include/spinlock.h:418': ('n/a', 'definition of spin_lock_irqsave (irq_save() then spin_lock()), not a section', ''),
    'kernel/include/spinlock.h:422': ('n/a', 'the spin_lock() call inside the spin_lock_irqsave definition, not a section', ''),
    'kernel/include/spinlock.h:140': ('n/a', 'definition of spin_lock, not a section', ''),
    'kernel/include/spinlock.h:100': ('n/a', 'comment (SPINLOCK_ARRAY usage example), not a section', ''),
    'kernel/include/spinlock.h:102': ('n/a', 'comment, not a section', ''),
    'kernel/ai_accel/hailo/hailo_infer.c:71': ('n/a', 'comment proposing a future infer_lock; no such lock exists', ''),
    'kernel/sched/task.c:33': ('safe', R1 + '; macro TASK_LOCK_IRQSAVE, used by task_create/task_destroy/task lookups (task.c); those sections only edit the task table', ''),
    'kernel/sched/sched.c:172': ('safe', R1 + '; wrapper rq_lock_irqsave_l used by 17 rq_lock_irqsave/rq_lock_masked call sites; no site spins on another CPU\'s on_cpu under it (kernel/CLAUDE.md rule)', ''),
    'kernel/sched/sched.c:189': ('safe', 'R2: plain spin_lock in rq_lock_masked_l, called only from schedule() after it masks IRQs (comment sched.c:186, #1242); every other rq_lock taker is irqsave', ''),
    'kernel/sched/sched.c:1656': ('safe', 'R2: second run-queue lock in sched_migrate_task, taken after rq_lock_irqsave of the first (sched.c:1655), IRQs already masked; CPU-id lock order', ''),
    'kernel/sched/sched.c:1660': ('safe', 'R2: as sched.c:1656 (other branch of the CPU-id order)', ''),
    'kernel/sched/smp.c:498': ('safe', 'R3: boot self-test spinlock_run_tests on its own static test_lock; no other taker', ''),
    'kernel/sched/smp.c:546': ('safe', 'R3: boot self-test spinlock_run_tests on its own static test_lock; no other taker', ''),
    'kernel/ipc/ipc.c:132': ('safe', R1 + '; block_on_queue releases (ipc.c:127) before yield() and re-acquires here, returning the lock to the msg_send/msg_recv loop', ''),
    'kernel/ipc/ipc.c:356': ('safe', R1 + '; wake_one (ipc.c:148) calls scheduler_add_task under this lock, which reaches ai_xgb_assign_cpu -> xgb STORE_LOCK (that lock is unsafe, see its rows); this holder itself is IRQs-off', ''),
    'kernel/ipc/ipc.c:450': ('safe', R1 + '; releases before block_on_queue/yield (ipc.c:466-471); wake_one -> scheduler_add_task under the lock at ipc.c:497 reaches xgb STORE_LOCK (unsafe, see its rows)', ''),
    'kernel/ipc/ipc.c:472': ('safe', R1 + '; re-acquire after yield(); wake_one -> scheduler_add_task at ipc.c:497 under the lock reaches xgb STORE_LOCK (unsafe, see its rows)', ''),
    'kernel/ipc/pi_mutex.c:119': ('safe', R1 + '; slow path drops the guard (pi_mutex.c:153) before schedule() (:164)', ''),
    'kernel/ipc/pi_mutex.c:208': ('safe', R1 + '; INFO print under the guard is out of class (#1127); scheduler_add_task_to_cpu runs after the release (:281)', ''),
    'kernel/src/lua_slm.c:1175': ('safe', R1 + '; luaL_unref under the lock allocates through lua_stubs malloc (heap_lock, irqsave, nests safely); its out-of-memory path aborts with the lock held (out of class)', ''),
    'kernel/src/lua_slm.c:1209': ('safe', R1 + '; as lua_slm.c:1175 (luaL_unref under the lock)', ''),
    'kernel/src/slm_ffi.c:760': ('safe', R1 + '; dispatch_lock_acquire returns holding the lock to 15 slm_ffi.c callers, and slm_gpu_call_locked runs 11 callbacks under it; none of them reaches a Rust export or a blocking call in the Jetson call graph (dispatch_callers.py); UART under the lock is out of class (#1140, #1434)', ''),
    'kernel/drivers/camrtc/camrtc.c:498': ('safe', R1 + '; ' + SECOK + '; long IRQs-off poll is out of class (#466)', ''),
    'kernel/drivers/usb/xhci/xhci_xfer.c:129': ('safe', R1 + '; ' + SECOK + '; the returned pointer outlives the lock (#467, out of class)', ''),
    'kernel/src/component_runtime.c:908': ('safe', R1 + '; export_fn under the lock is sensor_monitor_export_state (component_runtime.c:305-314, memcpy only); component_hot_swap runs after the release (:928)', ''),
    'kernel/inference/inference_device_hailo.c:2216': ('safe', R1 + '; slot claim loop only (2216-2257); context_switch_load and RPCs run after the release', ''),
    'kernel/sched/task_sleep.c:80': ('safe', R1 + '; schedule() runs after the release (task_sleep.c:93-105)', ''),
    'kernel/sched/task_sleep.c:117': ('safe', R1 + '; wakes (scheduler_add_task) run after the release (task_sleep.c:133-145)', ''),
    'kernel/sched/task_sleep.c:156': ('safe', R1 + '; scheduler_add_task runs after the release (task_sleep.c:192-195)', ''),
    'kernel/src/shell_io_tcp.c:600': ('safe', R1 + '; yield() in tcp_read_buf runs after the release (shell_io_tcp.c:629)', ''),
    'kernel/src/shell_io_tcp.c:749': ('safe', R1 + '; sleep_ms in tcp_write_buf runs after the release (shell_io_tcp.c:752)', ''),
    'kernel/src/shell_io_tcp.c:828': ('safe', R1 + '; the wait in tcp_write_raw_buf runs after the release', ''),
    'kernel/sched/ai/runtime_model.c:571': ('safe', R1 + '; rust_sched_xgb_stage_blob is called before the lock (runtime_model.c:559)', ''),
    'kernel/sched/ai/runtime_model.c:618': ('safe', R1 + '; rust_sched_xgb_validate_blob is called before the lock (runtime_model.c:610)', ''),
    'kernel/sched/ai/runtime_model.c:730': ('safe', R1 + '; rust_sched_xgb_clear is called before the lock (runtime_model.c:720)', ''),
}
for l in [55, 87, 120, 147, 155, 163, 170, 177, 184]:
    C_NOTE.setdefault('kernel/src/boot_media.c:%d' % l, ('safe', R1 + '; ' + SECOK + '; f_mount serialisation is out of class (#802)', ''))

def ctrows():
    out = []
    missing = set(C_NOTE) - {x[0] for x in secs}
    if missing:
        raise SystemExit('C_NOTE sites not in sections: %s' % sorted(missing))
    for site, fn, lock, end, calls in secs:
        f = site.split(':')[0]
        grep = 'G2' if site in G2 else 'G1'
        prim = 'spin_lock' if grep == 'G2' else 'spin_lock_irqsave'
        lk = CLOCK.get((f, lock), lock)
        if site in C_NOTE:
            cls, reason, iss = C_NOTE[site]
        else:
            cls, reason, iss = 'safe', '%s; %s (%s, to :%s)' % (R1, SECOK, fn, end), ''
        if cls == 'n/a':
            lk = '-'
        name = lock if lock not in ('?',) else '-'
        out.append((site, grep, name, prim, '%s; %s' % (lk, ctx_text(site)) if cls != 'n/a' else '-', cls, reason, iss))
    return out

G2 = set()
for line in rd('g2_sections.txt'):
    if line.strip():
        G2.add(line.split(' ')[0])

# ---------------------------------------------------------------- Rust rows
facts = {}
for n in ('g3_facts.txt', 'g4_facts.txt'):
    for line in rd(n):
        if ' | ' in line:
            p = [x.strip() for x in line.split(' | ')]
            d = dict(x.split('=', 1) for x in p[1:])
            facts[p[0]] = d

RLOCK = {   # file -> (lock name, primitive, IRQs-off acquirer?)
    'runtime/src/component/registry.rs': ('component REGISTRY_LOCK', 'AtomicBool spin, IRQs untouched (plain)'),
    'runtime/src/inference/engine.rs': ('ENGINE_LOCK', 'AtomicBool spin (plain)'),
    'runtime/src/inference/ops.rs': ('OPS_LOCK', 'AtomicBool spin (plain)'),
    'runtime/src/loader/registry.rs': ('model registry LOCK', 'AtomicBool spin (plain)'),
    'runtime/src/mm/eviction/registry.rs': ('eviction REGISTRY_LOCK', 'AtomicBool spin (plain)'),
    'runtime/src/mm/eviction/store.rs': ('eviction STORE_LOCK', 'AtomicBool spin (plain)'),
    'runtime/src/mm/model_mem.rs': ('model_mem LOCK', 'AtomicBool spin, IRQ-saving (slm_irq_save)'),
    'runtime/src/mm/weight_cache.rs': ('weight_cache LOCK', 'AtomicBool spin (plain)'),
    'runtime/src/msg_router.rs': ('MSG_ROUTER_LOCK', 'AtomicBool spin, IRQ-saving (slm_irq_save)'),
    'runtime/src/sched/inference.rs': ('SCHED_LOCK', 'AtomicBool spin (plain)'),
    'runtime/src/sched/xgb.rs': ('xgb STORE_LOCK', 'AtomicBool spin (plain)'),
    'runtime/src/slm/registry.rs': ('SLM_LOCK', 'AtomicBool spin (plain)'),
    'runtime/src/slm/session.rs': ('SESSION_LOCK', 'AtomicBool spin (plain)'),
    'runtime/src/lib.rs': ('ALLOCATOR (LockedHeap)', 'spin::Mutex in linked_list_allocator (plain)'),
    'runtime/src/slm/decoder.rs': ('test statics (OUTPUT, IDS_SEEN, STOP_HANDLE)', 'std::sync::Mutex (host test)'),
    'runtime/src/slm/gpu_program.rs': ('test statics (soft::KNOBS, STATE, DEFERRED)', 'std::sync::Mutex (host test)'),
}
SAFE_PLAIN = ('R5: plain guard (holder preemptible), but no IRQs-off context reaches any acquisition of '
              'this lock (export reachability: IRQs-off exports reach none of its acquire nodes)')
UNSAFE_PLAIN = 'R6: plain guard'
R4 = 'R4: guard masks IRQs (slm_irq_save) before spinning; holder not preemptible'

ISSUE = {
    'runtime/src/sched/xgb.rs': '#1104',
    'runtime/src/component/registry.rs': '#1438',
    'runtime/src/inference/engine.rs': '#1439',
    'runtime/src/inference/ops.rs': '#1439',
    'runtime/src/loader/registry.rs': '#1439',
    'runtime/src/lib.rs': '#1435',
}

def rrow(site, grep):
    f = site.split(':')[0]
    d = facts.get(site, {})
    fn = d.get('fn', '?')
    lk, prim = RLOCK[f]
    offs = d.get('irqs_off_callers', '-')
    test = d.get('test') == 'yes'
    iss = ''
    if test:
        if f in ('runtime/src/slm/decoder.rs', 'runtime/src/slm/gpu_program.rs'):
            return (site, grep, lk, prim, 'host unit tests only', 'safe',
                    'R7: inside #[cfg(test)] (%s); host process, not in the kernel image, no IRQ context' % fn, '')
        return (site, grep, lk, prim, 'host unit tests only', 'safe',
                'R7: %s is #[cfg(test)]; not in the kernel image' % fn, '')
    # special rows
    if site == 'runtime/src/msg_router.rs:445':
        return (site, grep, '-', '-', '-', 'n/a', 'doc comment ("No nested SpinGuard::new() calls"), not a section', '')
    if f == 'runtime/src/msg_router.rs':
        if fn == 'msg_router_list':
            return (site, grep, lk, prim, 'shell `msg list` (shell_component.c:267)', 'unsafe',
                    'holds this IRQ-saving guard and calls component_get_info (msg_router.rs:1546), which spins on the '
                    'plain component REGISTRY_LOCK with IRQs masked; a preempted registry holder on this CPU never runs again', '#1438')
        c = 'tasks' + (' + IRQs-off: %s' % offs if offs != '-' else '')
        return (site, grep, lk, prim, c, 'safe', R4 + '; %s takes no plain lock and does not allocate inside the guard (fn_reaches: %s)' % (fn, d.get('fn_reaches')), '')
    if f == 'runtime/src/mm/model_mem.rs':
        c = 'tasks' + (' + IRQs-off: %s' % offs if offs != '-' else '')
        extra = ''
        if d.get('fn_reaches', '') not in ('model_mem::LOCK(irqsave)', '-'):
            extra = '; the other locks %s reaches are taken outside the guard scope (allocation before, eviction/registry calls after; model_mem.rs:612-628 rule)' % fn
        return (site, grep, lk, prim, c, 'safe', R4 + extra, '')
    if f == 'runtime/src/mm/eviction/registry.rs' and fn == 'try_with_active_policy':
        return (site, grep, lk, 'one-shot compare_exchange (try-lock)', 'tasks + IRQs-off: rust_eviction_get_stats (net_poll telemetry)', 'safe',
                'R8: try-lock, never spins; returns None when held (registry.rs:206-211)', '')
    if f == 'runtime/src/lib.rs':
        if fn == 'rust_heap_init':
            return (site, grep, lk, prim, 'boot only (main.c:717, before scheduler_start main.c:1118)', 'safe',
                    'R3: single boot call before any task or IRQ consumer exists; not preemptible yet', '')
        return (site, grep, lk, prim, 'shell `mem` (task, IRQs on); every Rust alloc/free takes the same lock', 'unsafe',
                UNSAFE_PLAIN + ': preemptible holder of a lock that an IRQs-off path spins on: xgb predict drops its Arc<XgbCascade> clone in IRQ context and can free it (#1436)', '#1435')
    if f in ('runtime/src/mm/eviction/registry.rs', 'runtime/src/mm/eviction/store.rs', 'runtime/src/mm/weight_cache.rs',
             'runtime/src/sched/inference.rs', 'runtime/src/slm/registry.rs', 'runtime/src/slm/session.rs'):
        if f == 'runtime/src/sched/inference.rs' and fn == 'run_dispatcher':
            lk2, prim2 = 'SCRATCH_LOCK', 'AtomicBool spin with sched_yield (plain)'
            return (site, grep, lk2, prim2, 'batched-inference tasks', 'safe', SAFE_PLAIN + '; spinner also yields', '')
        callers = 'tasks (shell, Lua, model load)' if offs == '-' else offs
        note = ''
        if d.get('ir_nodes') == '0':
            note = '; %s not in the runtime IR (no caller, or generic)' % fn
        return (site, grep, lk, prim, callers, 'safe', SAFE_PLAIN + note, '')
    if f == 'runtime/src/component/registry.rs':
        if fn == 'init':
            return (site, grep, lk, prim, 'boot only (component_system_init, main.c:732)', 'safe',
                    'R3: boot call before scheduler_start (main.c:1118); no other task exists yet', '')
        who = 'guard constructor SpinGuard::new, used by every acquisition below' if fn == 'new' else fn
        return (site, grep, lk, prim, 'component tasks, Lua, shell (IRQs on); IRQs-off spinner: msg_router_list', 'unsafe',
                UNSAFE_PLAIN + ': preemptible holder (%s); msg_router_list spins on this lock inside its IRQ-saving guard (msg_router.rs:1546)' % who, ISSUE[f])
    if f == 'runtime/src/sched/xgb.rs':
        if fn == 'predict':
            return (site, grep, lk, prim, 'IRQs-off: %s' % IRQS_OFF_TXT['rust_sched_xgb_predict'], 'unsafe',
                    UNSAFE_PLAIN + ': spinner with IRQs masked (assign_cpu from the tick, MSI handler, lwIP accept, ipc wake_one) on a lock whose holders run with IRQs on', ISSUE[f])
        return (site, grep, lk, prim, 'shell/Lua slm.sched_model_* and ai_xgb init (tasks, IRQs on)', 'unsafe',
                UNSAFE_PLAIN + ': preemptible holder (%s) of a lock predict spins on from IRQ context' % fn, ISSUE[f])
    if f in ('runtime/src/inference/engine.rs', 'runtime/src/inference/ops.rs', 'runtime/src/loader/registry.rs'):
        if fn == 'get_weight_table':
            return (site, grep, lk, prim, 'none (no caller in the tree)', 'safe',
                    'dead code: `git grep get_weight_table` finds only the definition', '')
        role = []
        if fn == 'new':
            role.append('guard constructor (every acquisition of this lock goes through it)')
        if offs != '-':
            role.append('spinner with IRQs masked via EL0 SYS_INFER (%s)' % offs)
        role.append('preemptible holder from tasks (shell infer, model load, dispatcher)')
        return (site, grep, lk, prim, 'tasks (IRQs on)' + ('; EL0 SYS_INFER (IRQs masked)' if offs != '-' else ''), 'unsafe',
                UNSAFE_PLAIN + ': ' + '; '.join(role) + '; SYS_INFER reaches this lock with IRQs masked', ISSUE[f])
    raise SystemExit('unhandled rust row ' + site)

IRQS_OFF_TXT = {'rust_sched_xgb_predict': 'timer ISR, Hailo MSI ISR, lwIP on_accept, ipc queue->lock (via scheduler_add_task -> ai_xgb_assign_cpu)'}

rows = ctrows()
for n, grep in (('g3_hits.txt', 'G3'), ('g4_hits.txt', 'G4')):
    for line in rd(n):
        if line.strip():
            f, ln, _ = line.split(':', 2)
            rows.append(rrow('%s:%s' % (f, ln), grep))

print('| # | site | grep | lock | primitive | callers\' contexts | class | reason | issue |')
print('|---|---|---|---|---|---|---|---|---|')
for i, r in enumerate(rows, 1):
    cells = [str(i)] + ['`%s`' % r[0]] + list(r[1:])
    cells = [c.replace('|', '\\|') for c in cells]
    print('| ' + ' | '.join(cells) + ' |')
cnt = collections.Counter((r[1], r[5]) for r in rows)
print()
print('<!-- counts', dict(cnt), '-->')
