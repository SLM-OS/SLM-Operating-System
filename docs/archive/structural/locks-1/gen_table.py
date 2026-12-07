#!/usr/bin/env python3
"""Generate the audit table rows (markdown) from the analysis outputs.

usage: gen_table.py <worktree> <workdir>
reads  <workdir>/c_sections2.txt g2s2.txt c_ctx2.txt sr2-*.txt (S-check per build)
       g3_hits.txt g4_hits.txt g3_facts.txt g4_facts.txt
writes the table to stdout."""
import sys, os, re, collections, glob

root, wd = sys.argv[1], sys.argv[2]

def rd(n):
    return open(os.path.join(wd, n)).read().split('\n')

# ---------------------------------------------------------------- C rows
secs = []
for line in rd('c_sections2.txt'):
    m = re.match(r'(\S+) \[(\S+)\] lock=(.*?) end=(\S+) calls=(.*)$', line.strip())
    if m:
        secs.append(m.groups())
ctx = {}
for line in rd('c_ctx2.txt'):
    if ' | ' in line:
        p = line.split(' | ')
        ctx[p[0]] = p[3].replace('ctx=', '')

WATCH = collections.defaultdict(set)
for fn in sorted(glob.glob(os.path.join(wd, 'sr2-*.txt'))):
    cur = None
    for line in open(fn):
        if line.startswith('== '):
            cur = line[3:].split()[0]
        elif cur and line.startswith('   watch: '):
            WATCH[cur].add(line.split()[1] + ' ' + line.split()[2])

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
    ('kernel/sched/sched.c', 'SPINLOCK_AT(rq_lock, cpu)'): 'run queues: schedule(), tick, add/migrate (15 wrapper call sites: 13 rq_lock_irqsave, 2 rq_lock_masked)',
    ('kernel/sched/sched.c', 'SPINLOCK_AT(rq_lock, old_cpu)'): 'sched_migrate_task second run-queue lock',
    ('kernel/sched/sched.c', 'SPINLOCK_AT(rq_lock, target_cpu)'): 'sched_migrate_task second run-queue lock',
    ('kernel/sched/sched.c', 'SPINLOCK_AT(steal_deque_lock, cpu)'): 'steal deques: add/terminate (task, ISR wake path)',
    ('kernel/sched/sched.c', 'SPINLOCK_AT(steal_deque_lock, victim)'): 'steal deques: thief in schedule()/idle',
    ('kernel/sched/smp.c', '&test_lock'): 'boot spinlock self-test only',
    ('kernel/sched/task.c', '&task_lock'): 'task table: task create/destroy (tasks, lwIP accept, schedule() zombie reap)',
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

HAZ_ = 'wake_one (ipc.c:148) calls scheduler_add_task under the lock (:378, :498), and assign_cpu then spins with IRQs masked on the plain xgb STORE_LOCK (ai_xgb, #1104) or blocks in hailo_backend_run (ai_hailo: pi_mutex_lock, task_sleep_ms, #1448)'
C_NOTE = {
    'kernel/include/spinlock.h:418': ('n/a', 'definition of spin_lock_irqsave (irq_save() then spin_lock()), not a section', ''),
    'kernel/include/spinlock.h:422': ('n/a', 'the spin_lock() call inside the spin_lock_irqsave definition, not a section', ''),
    'kernel/include/spinlock.h:140': ('n/a', 'definition of spin_lock, not a section', ''),
    'kernel/include/spinlock.h:100': ('n/a', 'comment (SPINLOCK_ARRAY usage example), not a section', ''),
    'kernel/include/spinlock.h:102': ('n/a', 'comment, not a section', ''),
    'kernel/ai_accel/hailo/hailo_infer.c:71': ('n/a', 'comment proposing a future infer_lock; no such lock exists', ''),
    'kernel/sched/task.c:33': ('safe', R1 + '; macro TASK_LOCK_IRQSAVE; sections at its uses: task_alloc :213-235, task_create_with_priority :310-333, task_destroy_impl :867-926; inside them only task-table edits, alloc_task_slot, str_copy, SLOT_TRACE, pmm_free_pages (pmm_lock, irqsave, nests) and ERROR/WARN prints (UART under the lock, out of class); the task cleanup callback (component_task_cleanup, elf_cleanup) runs after the release at :926 (task.c:930); S-check: no blocking call, no plain lock', ''),
    'kernel/fs/littlefs_slm.c:539': ('safe', R1 + '; macro VALIDATE_FILE; sections at its uses: littlefs_file_read :550-553, littlefs_file_write :561-564, littlefs_file_seek :572-575, littlefs_file_size :582-584, littlefs_file_sync :591-593, littlefs_file_truncate :600-602; each calls one lfs_file_* under the lock, which reaches the LittleFS block callbacks (lfs_blkdev_read/prog/erase/sync -> ramdisk, SDHCI or persistent-store ops, all irqsave locks); S-check over all five builds: no blocking call, no plain lock; out of class: lfs_file_sync -> lfs_blkdev_sync -> persistent_lfs_sync -> persistent_lfs_flush_image runs boot_media_acquire, pmm_alloc_pages, FatFs f_mount/f_open/f_write and an SDHCI write of the LittleFS image with IRQs masked under mnt->lock (#1450)', ''),
    'kernel/sched/sched.c:172': ('safe', R1 + '; wrapper rq_lock_irqsave_l returns holding the lock; the S-check runs each caller\'s section (rq_lock_irqsave to its rq_unlock_irqrestore, 13 call sites in 12 functions, listed in sections-*.txt) in all five builds: no blocking call, no Rust export, no plain lock; no site spins on another CPU\'s on_cpu under it (kernel/CLAUDE.md rule)', ''),
    'kernel/sched/sched.c:189': ('safe', 'R2: plain spin_lock in rq_lock_masked_l, called only from schedule() after it masks IRQs (comment sched.c:186, #1242; sections schedule :2599-2601 and :2648-2845); every other rq_lock taker is irqsave; the S-check hit (component_get_info / component_set_state, plain REGISTRY_LOCK) is task_destroy_gen at :2690/:2709, which runs after rq_unlock_masked at :2670, outside the section (its own IRQs-off spin is #1438); uart_printf / panic under the lock are diagnostics (out of class)', ''),
    'kernel/sched/sched.c:1656': ('safe', 'R2: second run-queue lock in sched_migrate_task, taken after rq_lock_irqsave of the first (sched.c:1655), IRQs already masked; CPU-id lock order', ''),
    'kernel/sched/sched.c:1660': ('safe', 'R2: as sched.c:1656 (other branch of the CPU-id order)', ''),
    'kernel/sched/smp.c:498': ('safe', 'R3: boot self-test spinlock_run_tests on its own static test_lock; no other taker', ''),
    'kernel/sched/smp.c:546': ('safe', 'R3: boot self-test spinlock_run_tests on its own static test_lock; no other taker', ''),
    'kernel/ipc/ipc.c:132': ('unsafe', 'block_on_queue returns holding the lock into the msg_send_priority (:351-380) and msg_recv (:467-500) loops; there %s; yield() at :129 runs after the release at :126' % HAZ_, '#1104, #1448'),
    'kernel/ipc/ipc.c:334': ('unsafe', 'irqsave section to :380; %s; the yield() at :355 and block_on_queue run with the lock dropped (:354, :126)' % HAZ_, '#1104, #1448'),
    'kernel/ipc/ipc.c:356': ('unsafe', 'irqsave re-acquire after yield(), section to :380; %s' % HAZ_, '#1104, #1448'),
    'kernel/ipc/ipc.c:450': ('unsafe', 'irqsave section to :500; %s; the yield() at :471 and block_on_queue run with the lock dropped (:470, :126)' % HAZ_, '#1104, #1448'),
    'kernel/ipc/ipc.c:472': ('unsafe', 'irqsave re-acquire after yield(), section to :500; %s' % HAZ_, '#1104, #1448'),
    'kernel/ipc/pi_mutex.c:119': ('safe', R1 + '; section to :154: the slow path drops the guard at :154 before schedule() at :164; try_boost_owner / sched_reposition_task under it take only irqsave run-queue locks (S-check)', ''),
    'kernel/ipc/pi_mutex.c:208': ('safe', R1 + '; INFO print under the guard is out of class (#1127); scheduler_add_task_to_cpu runs after the release (:281)', ''),
    'kernel/src/lua_slm.c:1107': ('unsafe', 'irqsave section to :1158 (l_msg_subscribe); luaL_ref (:1121) can grow the registry table (lauxlib.c:686-687 -> luaH_resize); on out-of-memory luaM_error longjmps to the enclosing lua_pcall with lua_msg_subs_lock held and IRQs masked, and with no protected caller the panic path prints over telnet (sleep_ms) under the lock; msg_router_subscribe under it takes MSG_ROUTER_LOCK (IRQ-saving, nests)', '#1449'),
    'kernel/src/lua_slm.c:1175': ('safe', R1 + '; section to :1186; luaL_unref (lauxlib.c:692-700) rewrites t[ref] and t[freelist], both present after the luaL_ref that made ref, so luaH_setint finds the slots and neither allocates nor raises; the S-check paths through luaH_newkey / luaH_resize need an absent key', ''),
    'kernel/src/lua_slm.c:1209': ('safe', R1 + '; section to :1218; luaL_unref of a live subscription ref, as lua_slm.c:1175 (no allocation, no error)', ''),
    'kernel/src/slm_ffi.c:760': ('safe', R1 + '; dispatch_lock_acquire returns holding the lock (:764) to 15 slm_ffi.c callers, whose sections the S-check runs (sections-*.txt), and slm_gpu_call_locked runs 11 callbacks under it (fn(arg) at :1343, resolved); with the GPU ops tables resolved (ga10b_chan.c ops, operator metadata, oplib_cold tlb_invalidate) none of them reaches a Rust export, a blocking call or an unresolved indirect site in any of the five call graphs (dispatch_callers.py, dispatch-*.txt); UART under the lock is out of class (#1140, #1434)', ''),
    'kernel/drivers/camrtc/camrtc.c:498': ('safe', R1 + '; ' + SECOK + '; long IRQs-off poll is out of class (#466)', ''),
    'kernel/drivers/usb/xhci/xhci_xfer.c:129': ('safe', R1 + '; ' + SECOK + '; the returned pointer outlives the lock (#467, out of class)', ''),
    'kernel/src/component_runtime.c:908': ('safe', R1 + '; section to :927; export_fn (call site :914, resolved) is sensor_monitor_export_state (component_runtime.c:305-314, memcpy only); component_hot_swap runs after the release (:934)', ''),
    'kernel/inference/inference_device_hailo.c:2216': ('safe', R1 + '; slot claim loop only (2216-2257); context_switch_load and RPCs run after the release', ''),
    'kernel/sched/task_sleep.c:80': ('safe', R1 + '; schedule() runs after the release (task_sleep.c:93-105)', ''),
    'kernel/sched/task_sleep.c:117': ('safe', R1 + '; wakes (scheduler_add_task) run after the release (task_sleep.c:133-145)', ''),
    'kernel/sched/task_sleep.c:156': ('safe', R1 + '; scheduler_add_task runs after the release (task_sleep.c:192-195)', ''),
    'kernel/src/shell_io_tcp.c:600': ('safe', R1 + '; section to :629; yield() in tcp_read_buf runs after the release', ''),
    'kernel/src/shell_io_tcp.c:749': ('safe', R1 + '; section to :786; the S-check hit is the ring-full branch: it releases at :753, then tcp_write_timeout_bail (:761) or sleep_ms (:765) and `continue` re-acquire, so neither runs under the lock', ''),
    'kernel/src/shell_io_tcp.c:828': ('safe', R1 + '; section to :867; the ring-full branch releases at :832 before tcp_write_timeout_bail (:834) and sleep_ms (:837), as shell_io_tcp.c:749', ''),
    'kernel/drivers/i2c/i2c_tegra_xfer.c:62': ('safe', R1 + '; i2c_bus_acquire returns holding the lock (:64) to its callers in this file, whose sections the S-check runs (tegra_i2c_write_reg16 :214-219, _write_reg16_val16 :240-245, _read_reg16 :260-268, tegra_i2c_dump_status :298-310): no blocking call, no plain lock', ''),
    'kernel/sched/ai/runtime_model.c:571': ('safe', R1 + '; section to :603 (sched_model_lock nests inside, released at :602); rust_sched_xgb_stage_blob is called before the lock (runtime_model.c:559)', ''),
    'kernel/sched/ai/runtime_model.c:618': ('safe', R1 + '; rust_sched_xgb_validate_blob is called before the lock (runtime_model.c:610)', ''),
    'kernel/sched/ai/runtime_model.c:730': ('safe', R1 + '; rust_sched_xgb_clear is called before the lock (runtime_model.c:720)', ''),
}
for l in [55, 87, 120, 147, 155, 163, 170, 177, 184]:
    C_NOTE.setdefault('kernel/src/boot_media.c:%d' % l, ('safe', R1 + '; ' + SECOK + '; f_mount serialisation is out of class (#802)', ''))

def extent(fn, end):
    """'(fn, to :N)' or, for macro / wrapper rows, every use or call site."""
    if end.startswith(('macro:', 'wrap:')):
        kind, rng = end.split(':', 1)
        fns = fn.split('+')
        parts = []
        for i, r in enumerate(rng.split(',')):
            r0 = r.split('^')[0]
            held = r.split('^')[1:]
            name = fns[i] if i < len(fns) else '?'
            parts.append('%s :%s' % (name, r0) + (' (returns holding at :%s)' % ',:'.join(held) if held else ''))
        return ('macro, sections at its uses: ' if kind == 'macro' else
                'returns holding; sections at its callers: ') + '; '.join(parts)
    return '%s, to :%s' % (fn, end)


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
            cls, reason, iss = 'safe', '%s; %s (%s)' % (R1, SECOK, extent(fn, end)), ''
        if site in WATCH and cls == 'safe':
            reason += ('; out of class: the section reaches persistent_lfs_flush_image (FatFs and an SD write '
                       'of the LittleFS image with IRQs masked), an IRQs-off latency problem (#1450)')
        if cls == 'n/a':
            lk = '-'
        name = lock if lock not in ('?',) else '-'
        out.append((site, grep, name, prim, '%s; %s' % (lk, ctx_text(site)) if cls != 'n/a' else '-', cls, reason, iss))
    return out

G2 = set()
for line in rd('g2s2.txt'):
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
        return (site, grep, lk, prim, 'component tasks, Lua, shell (IRQs on); IRQs-off spinners: msg_router_list, schedule() zombie reap', 'unsafe',
                UNSAFE_PLAIN + ': preemptible holder (%s); msg_router_list spins on this lock inside its IRQ-saving guard (msg_router.rs:1546), '
                'and schedule() reaps a zombie with the caller\'s IRQ state (sched.c:2671, :2709): task_destroy_impl -> component_task_cleanup '
                '(task.c:930) -> component_get_info / component_set_state spin on it with IRQs masked from the tick, EL0 faults and syscalls' % who, ISSUE[f])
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
