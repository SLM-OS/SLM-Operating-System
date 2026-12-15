#!/usr/bin/env python3
"""fp.py [name...] : fix-proof matrix on the merged tree (.wt/FP).
Each entry: revert one fix by exact edit, build, run its proof tests in QEMU, count [FILTER] results."""
import subprocess,sys,os,re,time,tempfile
W='$REPO/.claude/worktrees/Scheduler-Correctness-Gauntlet/.wt/FP'
B='$SCRATCH'; L=B+'/fp/logs'
S='kernel/sched/sched.c';T='kernel/sched/task.c';SL='kernel/sched/task_sleep.c';PI='kernel/ipc/pi_mutex.c';SM='kernel/sched/smp.c'
AI='kernel/sched/ai/sched_ai.c';EX='kernel/arch/arm64/exceptions.c';AR='kernel/include/arch.h';LU='kernel/src/lua_slm.c'
TS='kernel/tests/test_scheduler.c';TW='kernel/tests/test_wait.c';TR='kernel/tests/test_slm_runner.c';RL='runtime/src/lib.rs'
CFG={ # build-dir name -> make args
 'ri':'RACE_INJECT=ON WORK_STEALING=ON',
 'riai':'RACE_INJECT=ON WORK_STEALING=ON AI_SCHED=ON',
 'sr':'RACE_INJECT=ON WORK_STEALING=ON SWITCH_CHECK=ON',
 'tc':'RACE_INJECT=ON WORK_STEALING=ON SWO_DIAG=ON',
 'wake':'SWITCH_WINDOW_TEST=ON RACE_INJECT=ON',
 'icount':'XWAKE_STRICT=ON',
 'ai':'AI_SCHED=ON',
 'def':'',
 'x86':'PLATFORM=X86_64 SWITCH_WINDOW_TEST=ON',
}
PDMF='test_pd_witness_seeded_each_kind_once,test_pdmf_unpinned_natural,test_pdmf_unpinned_read_gap,test_pdmf_masked_read_gap,test_pdmf_resume,test_pdmf_clear,test_pdmf_window_steal,test_pdmf_tramp,test_pdmf_first_run,test_pdmf_early_ret,test_pdmf_all,test_pdmf_steal,test_pdmf_steal_window,test_pdmf_steal_unpinned'
STEAL='test_steal_aba_recycled_slot,test_steal_midswitch_outgoing_task,test_pi_mutex_waiter_steal,test_task_current_migration'
DEQ='test_repeat_push_of_one_task_keeps_one_entry,test_repush_refreshes_generation,test_push_compacts_removed_slots,test_compaction_keeps_order_and_generation,test_max_tasks_distinct_pushes_fit'
MIG='test_migrate_third_cpu_keeps_assigned_cpu,test_migrate_follows_unlocked_mover,test_migrate_movers_stress_assigned_cpu,test_migrate_stolen_task_no_double_queue,test_migrate_stolen_mid_migration,test_migrate_blocked_hint_vs_wake,test_migrate_same_cpu_vs_landing'
KILL='test_kill_pi_mutex_waiter,test_kill_sleeping_task,test_kill_msg_queue_waiter,test_kill_msg_send_waiter,test_lua_kill_pi_mutex_waiter,test_lua_kill_sleeping_task,test_lua_kill_msg_send_waiter,test_terminate_sleeping_task,test_terminate_pi_mutex_waiter,test_terminate_msg_recv_waiter,test_kill_refuses_pi_mutex_holder,test_kill_ready_task,test_lua_kill_ready_task,test_kill_running_task,test_kill_before_block,test_terminate_in_transit_ready,test_set_affinity_in_transit,test_terminate_leaves_unsettled_blocked,test_kill_vs_wake,test_kill_vs_pi_fast_lock,test_terminate_vs_wake_enqueue,test_terminate_vs_real_steal,test_terminate_vs_real_rebalance'
TC='test_task_current_after_tick_and_migration,test_wake_during_switch_out_tc_forced,test_wake_during_switch_out_tc_witness,test_sleep_queue_slot_reuse_after_misread,test_wake_in_flight_skips_exited_task'
SQ='test_destroyed_sleeper_leaves_sleep_queue,test_sleep_wake_skips_terminated_sleeper,test_destroyed_linked_task_leaves_sleep_queue,test_sleep_wake_skips_terminated_linked_task'
WK='test_wake_in_switch_window,test_wake_in_idle_pre_wfi_window,test_spawn_returns_id_of_finished_task,test_release_of_picked_task'
IC='test_wake_of_idle_cpu_is_well_under_a_tick,test_wake_ping_pong_between_secondaries'
S5='test_s5_el0_syscall_daif,test_s5_heap_holder_high_waiter_same_cpu,test_s5_heap_holder_masked_waiter_same_cpu,test_s5_syscall_infer_with_engine_lock_held,test_s5_lua_subscribe_oom_releases_lock,test_s5_ai_hailo_assign_cpu_never_runs_device,test_s5_ai_hailo_set_policy_bounded_runs,test_s5_irqsave_section_blocks_tick'
FEN='test_affinity_any_avoids_isolated,test_round_robin_distributes_tasks,test_isolation_excludes_from_dispatch,test_policy_bypassed_for_explicit_affinity,test_proactive_load_balance_respects_isolation,test_policy_heuristic_distributes_tasks,test_ai_policy_switch_to_mlp_and_back,test_multiple_cores_isolated,test_distant_deadline_no_boost,test_deadline_100ms_boost_plus_one,test_deadline_50ms_boost_to_high,test_deadline_10ms_boost_to_critical,test_missed_deadline_boost_to_critical,test_benchmark_queue_operations,test_sched_runtime_thresholds_override_deadline_boost,test_pinned_task_runs_on_isolated,test_task_pinned_to_cpu0,test_policy_custom_assign_cpu_called,test_proactive_load_balance_inert_when_light,test_proactive_load_balance_redirect,test_proactive_load_balance_runtime_config_disable,test_proactive_load_balance_runtime_config_aggressive,test_sched_runtime_rebalance_controls_tick_migration,test_migrate_stolen_task_no_double_queue'
S6X='test_ffi_task_create_returns_id,test_runner_parks_without_a_lock,test_regs_every_cpu_reports'
IRQOFF=('''    irq_flags_t flags = irq_save_tick();
    uint32_t cpu = cpu_id();
    RACE_INJECT_POINT(RI_S2_TASK_CURRENT);
    struct task *t = task_current_on_cpu(cpu);
    irq_restore(flags);
''','''    uint32_t cpu = cpu_id();
    RACE_INJECT_POINT(RI_S2_TASK_CURRENT);
#if defined(CONFIG_RACE_INJECT)
    task_current_ri_gap(cpu);
#endif
    struct task *t = task_current_on_cpu(cpu);
''')
# entry: name,(cfg,tests,repeat,timeout), [(file,old,new[,count])], expected failing tests ('' = must all pass)
AN='static int migrate_task(struct task *task, uint32_t target_cpu, bool *unqueued)\n{'
TCOLD=('''    task_current_ri_gap(cpu_id());
#endif
    irq_flags_t flags = irq_save_tick();
    uint32_t cpu = cpu_id();
    RACE_INJECT_POINT(RI_S2_TASK_CURRENT);
    struct task *t = task_current_on_cpu(cpu);
    irq_restore(flags);
''','''#endif
    uint32_t cpu = cpu_id();   /* REVERT #1505: unmasked read */
    RACE_INJECT_POINT(RI_S2_TASK_CURRENT);
#if defined(CONFIG_RACE_INJECT)
    task_current_ri_gap(cpu);
#endif
    struct task *t = task_current_on_cpu(cpu);
''')
UE=(T,'    (void)task_sleep_unlink(task);\n    lockdep_task_exit(task);','    lockdep_task_exit(task);')
UD=(T,'     * task_lock under sleep_queue_lock. */\n    (void)task_sleep_unlink(task);','     * task_lock under sleep_queue_lock. */')
TEL='test_task_exit_leaves_sleep_queue'
CH='test_sleep_queue_slot_reuse_after_misread,test_wake_during_switch_out_tc_forced'
M=[
 ('R-S4-head','tc',TEL+','+SQ+','+CH,20,1500,[],''),
 ('R-S4-exit','tc',TEL,200,900,[UE],'any'),
 ('R-S4-unlinks','tc',TEL+','+SQ,20,900,[UE,UD],TEL),
 ('R-S4-chain-no1505','tc',CH,10,1500,[(T,)+TCOLD],''),
 ('R-S4-chain-no1505-unlinks','tc',CH,10,1500,[(T,)+TCOLD,UE,UD],'test_sleep_queue_slot_reuse_after_misread'),
 ('R-S3-1241-mainbody','ri',MIG,3,1200,[
   (S,'    irq_flags_t flags = task_wait_lock_inspect(task);','    irq_flags_t flags = irq_save(); /* REVERT #1241 */',1,AN),
   (S,'    task_wait_unlock(task, flags);\n    if (!settled) {','    irq_restore(flags);\n    if (!settled) {',1,AN),
   (S,'        if (task->assigned_cpu != old_cpu) {\n            /* Moved','        if (0 && task->assigned_cpu != old_cpu) {\n            /* Moved',1,AN),
   (S,'                rc = 1;                 /* in transit: not moved (case 1) */','                rc = 0; task->assigned_cpu = target_cpu; /* REVERT */',1,AN)],
  'test_migrate_third_cpu_keeps_assigned_cpu'), ('R-S0-release-old','wake','test_release_of_picked_task',500,900,[(TS,'        live += (__atomic_load_n(&t->on_cpu, __ATOMIC_ACQUIRE) != 0) ? 1 : 0;\n    }\n    irq_restore(flags);\n    /* Reap with IRQs on: a target may still be running a picked task. */\n    for (int i = 0; i < created; i++) {','        live += (__atomic_load_n(&t->on_cpu, __ATOMIC_ACQUIRE) != 0) ? 1 : 0;\n        t->id = 0; held[i].t = NULL; /* REVERT: old fake free */\n    }\n    irq_restore(flags);\n    /* Reap with IRQs on: a target may still be running a picked task. */\n    for (int i = 0; i < created; i++) {')],'any'),
 ('R-S0-release-head','wake','test_release_of_picked_task',500,900,[],''),
 ('R-S1-M3','ri','test_pdmf_resume,test_pdmf_window_steal,test_pdmf_all,test_pdmf_steal_window,test_pdmf_pin_gap',10,900,'S1M3','any'),
 ('head-wake','wake',WK,20,600,[], ''),
 ('head-icount','icount',IC,1,600,[], ''),
 ('head-x86','x86','test_wake_in_switch_window',20,300,[], ''),
 ('head-pdmf','ri',PDMF,3,1200,[], ''),
 ('head-steal','sr',STEAL,20,900,[], ''),
 ('head-deque','def',DEQ,5,300,[], ''),
 ('head-mig','ri',MIG,5,1200,[], ''),
 ('head-kill','ri',KILL,5,1800,[], ''),
 ('head-tc','tc',TC+','+SQ,20,1200,[], ''),
 ('head-s5','ai',S5,20,900,[], ''),
 ('head-fence','riai',FEN+','+S6X,20,1800,[], ''),

 ('S0-sev','icount',IC,1,600,[(SM,'#if defined(SMP_NOTIFY_SGI)\n    /* IRQs masked so','#if 0 /* REVERT */\n    /* IRQs masked so')],'test_wake_of_idle_cpu_is_well_under_a_tick,test_wake_ping_pong_between_secondaries'),
 ('S0-prewfi','wake',WK,10,600,[(S,'if (!waiting && !smp_idle_wake_seen(idle_cpu)) {','if (!waiting) { /* REVERT */',3)],'test_wake_in_idle_pre_wfi_window'),
 ('S0-x86drop','x86','test_wake_in_switch_window',10,300,[('kernel/arch/x86_64/platform_x86.c','__atomic_store_n(&smp_resched_ipi_dropped[cpu].v, 1, __ATOMIC_RELAXED);','/* REVERT */')],'test_wake_in_switch_window'),
 ('S0-spawn','wake',WK,10,600,[('kernel/src/slm_ffi.c','    RACE_INJECT_POINT(RI_S0_SPAWN_AFTER_ADD);\n\n    return id;','    RACE_INJECT_POINT(RI_S0_SPAWN_AFTER_ADD);\n    (void)id;\n    return task->id; /* REVERT */')],'test_spawn_returns_id_of_finished_task'),
 ('S0-release','wake','test_release_of_picked_task',200,600,[('kernel/include/sched_test_release.h','    scheduler_terminate_task(h.t);\n    (void)task_destroy_gen(h.t, h.gen);','    h.t->id = 0; /* REVERT: the old fake free */')],'test_release_of_picked_task'),

 ('S1-M1-1229','ri',PDMF,1,1200,[(S,'PD_STORE(now_cpu, 0, PDW_SITE_SCHED_CLEAR);','PD_STORE(this_cpu, 0, PDW_SITE_SCHED_CLEAR);')],'any'),
 ('S1-M2-wrongcpu','ri',PDMF,1,1200,[(S,'PD_STORE(this_cpu, 1, PDW_SITE_SCHED_SET);','PD_STORE((this_cpu + 1) % cpu_count, 1, PDW_SITE_SCHED_SET);')],'any'),
 ('S1-M4c-tramp','ri',PDMF,1,1200,'S1M4c','any'),
 ('S1-M3-pin','ri',PDMF,1,1200,'S1M3','any'),

 ('S2-gen','sr',STEAL,10,900,[(S,'            if (candidate->generation != captured_gen) {','            if (0 && candidate->generation != captured_gen) {')],'test_steal_aba_recycled_slot'),
 ('S2-oncpu','sr',STEAL,10,900,[(S,'    if (next == rq->idle_task || next == current ||','    if (1 || next == rq->idle_task || next == current ||')],'test_steal_midswitch_outgoing_task,test_pi_mutex_waiter_steal'),
 ('S2-taskcurrent','sr',STEAL,10,900,[(T,)+IRQOFF],'test_task_current_migration'),
 ('S2-nodedup','def',DEQ,2,300,[('kernel/sched/steal_deque.c','        if (d->buf[i & DEQUE_MASK] == t) {\n            d->gen_buf','        if (0 && d->buf[i & DEQUE_MASK] == t) {\n            d->gen_buf')],'test_repeat_push_of_one_task_keeps_one_entry'),
 ('S2-nocompact','def',DEQ,2,300,[('kernel/sched/steal_deque.c','        steal_deque_compact(d);\n        size','        if (0) { steal_deque_compact(d); }\n        size')],'test_push_compacts_removed_slots'),
 ('S2-cap32','def',DEQ,2,300,[('kernel/include/steal_deque.h','#define STEAL_DEQUE_CAPACITY 64','#define STEAL_DEQUE_CAPACITY 32'),('kernel/include/steal_deque.h','_Static_assert(STEAL_DEQUE_CAPACITY >= MAX_TASKS,','_Static_assert(1 || STEAL_DEQUE_CAPACITY >= MAX_TASKS,')],'test_max_tasks_distinct_pushes_fit'),

 ('S3-1241','ri',MIG,3,1200,[(S,'                rc = 1;                 /* in transit: not moved (case 1) */','                rc = 1; task->assigned_cpu = target_cpu; /* REVERT */')],'test_migrate_third_cpu_keeps_assigned_cpu'),
 ('S3-mutN','ri',MIG,3,1200,'S3mutN','test_migrate_follows_unlocked_mover'),
 ('S3-mutD','ri',MIG,3,1200,[(S,'            if (remove_from_cpu_queue_locked(task, old_cpu)) {\n                add_to_cpu_queue_locked(task, target_cpu);','            if (remove_from_cpu_queue_locked(task, old_cpu) || true) {\n                add_to_cpu_queue_locked(task, target_cpu);')],'test_migrate_stolen_mid_migration'),
 ('S3-oldD','ri',MIG,3,1200,'S3oldD','test_migrate_same_cpu_vs_landing'),
 ('S3-mutA','ri',MIG+','+KILL,2,1800,[(T,'    task_wait_quiesce(t);\n    t->wait_kind','    t->wait_kind'),(PI,'    task_wait_quiesce(self);\n','')],'test_migrate_blocked_hint_vs_wake,test_kill_vs_pi_fast_lock'),
 ('S3-mutB','ri',MIG+','+KILL,2,1800,[(T,'    t->in_transit = 1;\n    __atomic_store_n(&t->state, TASK_READY','    __atomic_store_n(&t->state, TASK_READY')],'test_terminate_vs_wake_enqueue'),
 ('S3-mutC','ri',KILL,2,1800,[(S,'''            } else if (owner_ok &&
                       __atomic_load_n(&task->in_transit, __ATOMIC_ACQUIRE) == 0 &&
                       task->assigned_cpu == cpu) {''','''            } else if (owner_ok) {''')],'test_terminate_in_transit_ready'),
 ('S3-mutR','ri',KILL,2,1800,[(S,'''scheduler_terminate_task retries instead). */
        candidate->in_transit = 1;''','''scheduler_terminate_task retries instead). */''')],'test_terminate_vs_real_rebalance'),
 ('S3-mutS','ri',KILL,2,1800,[(S,'                candidate->in_transit = 1;\n            }\n\n#if defined(CONFIG_RACE_INJECT)','            }\n\n#if defined(CONFIG_RACE_INJECT)')],'test_terminate_vs_real_steal'),
 ('S3-1147-nodetach','ri',KILL,1,1800,[(T,'            detach = task_detach_wait_locked(t);\n            done = detach == TASK_DETACH_DONE;','            t->state = TASK_TERMINATED; done = true; /* REVERT #1147 */')],'test_kill_sleeping_task,test_kill_pi_mutex_waiter,test_kill_msg_queue_waiter'),
 ('S3-1147-holder','ri',KILL,1,1800,[(T,'        if (__atomic_load_n(&t->pi_mutexes_held, __ATOMIC_RELAXED) != 0) {\n            task_wait_unlock(t, flags);\n            return TASK_KILL_HOLDS_LOCK;','        if (0) {\n            task_wait_unlock(t, flags);\n            return TASK_KILL_HOLDS_LOCK;')],'test_kill_refuses_pi_mutex_holder'),

 ('S4-taskcurrent','tc',TC,5,1200,[(T,)+IRQOFF],'test_wake_during_switch_out_tc_witness'),
 ('S4-state','tc',TC+','+SQ,5,1200,[(SL,'        t->wait_kind != TASK_WAIT_SLEEP) {\n        return false;\n    }','        t->wait_kind != TASK_WAIT_SLEEP) {\n        /* REVERT: woken anyway */\n    }')],'test_wake_in_flight_skips_exited_task,test_sleep_wake_skips_terminated_linked_task'),
 ('S4-destroy','tc',SQ,5,600,[(T,'     * task_lock under sleep_queue_lock. */\n    (void)task_sleep_unlink(task);','     * task_lock under sleep_queue_lock. */')],'test_destroyed_linked_task_leaves_sleep_queue'),
 ('S4-exit','tc',TC+','+SQ,5,1200,[(T,'    (void)task_sleep_unlink(task);\n    lockdep_task_exit(task);','    lockdep_task_exit(task);')],''),
 ('S4-unlinks','tc',TC+','+SQ,5,1200,[(T,'    (void)task_sleep_unlink(task);\n    lockdep_task_exit(task);','    lockdep_task_exit(task);'),(T,'     * task_lock under sleep_queue_lock. */\n    (void)task_sleep_unlink(task);','     * task_lock under sleep_queue_lock. */')],'test_sleep_queue_slot_reuse_after_misread'),

 ('S5-1439','ai',S5,3,600,[(EX,'uint64_t daif_task = arch_el0_syscall_daif(daif_entry, tf->spsr,\n                                                   task_runs_masked(task_current()));','uint64_t daif_task = daif_entry; /* REVERT */')],'test_s5_syscall_infer_with_engine_lock_held,test_s5_el0_syscall_daif'),
 ('S5-1439-r3mask','ai',S5,3,600,[(AR,'#define ARCH_EL0_SYSCALL_DAIF_FROM_SPSR 0x3C0u','#define ARCH_EL0_SYSCALL_DAIF_FROM_SPSR 0x80u')],'test_s5_el0_syscall_daif'),
 ('S5-heap','ai',S5,3,600,[(RL,'self.lock.lock_irqsave();','loop { if let Some(g) = self.lock.try_lock() { break g; } core::hint::spin_loop(); };',3),(RL,'super::ALLOCATOR.lock.lock_irqsave();','loop { if let Some(g) = super::ALLOCATOR.lock.try_lock() { break g; } core::hint::spin_loop(); };')],'test_s5_heap_holder_high_waiter_same_cpu,test_s5_heap_holder_masked_waiter_same_cpu'),
 ('S5-1449','ai',S5,3,600,[(LU,'''    lua_pushvalue(L, 2);
    int ref = luaL_ref(L, LUA_REGISTRYINDEX);

    irq_flags_t flags = spin_lock_irqsave(&lua_msg_subs_lock);''','''    irq_flags_t flags = spin_lock_irqsave(&lua_msg_subs_lock);
    lua_pushvalue(L, 2); /* REVERT */
    int ref = luaL_ref(L, LUA_REGISTRYINDEX);''')],'test_s5_lua_subscribe_oom_releases_lock'),
 ('S5-1448-direct','ai',S5,3,600,[(AI,'''     || !cached_hailo_dev) {
        return -1;
    }
''','''     || !cached_hailo_dev) {
        return -1;
    }
    if (1) { return ai_hailo_run_device(state, action); } /* REVERT */
''',1,'static int ai_schedule_mlp_via_hailo(const float *state,')],'test_s5_ai_hailo_assign_cpu_never_runs_device'),
 ('S5-1448-noself','ai',S5,3,600,[(AI,'    if (wid != 0u && task->id == wid) {','    if (0 && wid != 0u && task->id == wid) {')],'test_s5_ai_hailo_set_policy_bounded_runs'),
 ('S5-1448-nogen','ai',S5,3,600,[(AI,'            if (gen == ai_hailo_req.gen) {','            if (1 || gen == ai_hailo_req.gen) {')],'test_s5_ai_hailo_set_policy_bounded_runs'),
 ('S5-1448-noidclear','ai',S5,3,600,[(AI,'&ai_hailo_worker_id, &mine, 0u, false,','&ai_hailo_worker_id, &mine, mine, false,')],'test_s5_ai_hailo_set_policy_bounded_runs'),
 ('S5-1448-noage','ai',S5,3,600,[(AI,'    if (have && slm_get_time_ns() - ai_hailo_req.action_ns','    if (0 && have && slm_get_time_ns() - ai_hailo_req.action_ns')],'test_s5_ai_hailo_set_policy_bounded_runs'),

 ('S6-nofence','riai',FEN,5,1800,'S6nofence','any'),
 ('S6-1513','riai','test_ffi_task_create_returns_id',20,300,[(TS,'''    while (__atomic_load_n(gate, __ATOMIC_ACQUIRE) == 0 &&
           timer_get_count() - t0 < 2u * f) {
        yield();
    }''','''    (void)gate; (void)f; (void)t0;
    yield(); /* REVERT */''')],'test_ffi_task_create_returns_id'),
 ('S6-1184','riai','test_runner_parks_without_a_lock',10,600,'S6runner','test_runner_parks_without_a_lock'),
 ('S6-1260-stall-new','ri','test_regs_every_cpu_reports',2,300,'S6stall','test_regs_every_cpu_reports'),
 ('Q-S6-1260-stall-old','ri','test_regs_every_cpu_reports',1,110,'S6stallold','hang'),
 ('P-S0-release-head','wake','test_release_of_picked_task',500,900,[],''),
 ('P-S0-release-inplace','wake','test_release_of_picked_task',500,900,[('kernel/include/sched_test_release.h','    scheduler_terminate_task(h.t);\n    (void)task_destroy_gen(h.t, h.gen);','    h.t->id = 0; /* REVERT: the old fake free */')],'any'),
]
def sh(c,**k): return subprocess.run(c,shell=True,cwd=W,capture_output=True,text=True,**k)
def edit(f,old,new,count=1,after=None):
    p=f'{W}/{f}';s=open(p).read();base=0
    if after:
        base=s.rindex(after) if s.count(after) else -1
        if base<0: raise SystemExit(f'anchor missing {f}')
    n=s.count(old,base)
    if after: n=min(n,1)
    if n!=count: raise SystemExit(f'EDIT MISMATCH {f}: want {count} got {n}: {old[:60]!r}')
    open(p,'w').write(s[:base]+s[base:].replace(old,new,count))
def patch(p):
    r=sh(f'patch -p1 -F3 --no-backup-if-mismatch < {p}')
    if r.returncode: raise SystemExit(f'PATCH FAIL {p}\n{r.stdout}')
def special(k):
    if k=='S1M4c': patch(f'{B}/S1/r4/evidence/M4c-mutation.patch')
    elif k=='S1M3': patch(f'{B}/S1/r2/evidence/M3-mutation.patch')
    elif k=='S3mutN':
        edit(S,'''        if (task->assigned_cpu != old_cpu) {
            /* Moved between the snapshot and the locks: retry from the
             * queue it is on now. */
            SWO_RQ_DISOWN(second);
            spin_unlock(SPINLOCK_AT(rq_lock, second));
            rq_unlock_masked(first);
            continue;
        }
''','')
    elif k=='S3oldD':
        c='''            bool changed =
                __atomic_load_n(&task->assigned_cpu, __ATOMIC_RELAXED) != old_cpu;
'''
        edit(S,'            RACE_INJECT_POINT(RI_S3_MIGRATE_SAMECPU);\n'+c,'')
        edit(S,'            bool transit =\n',c+'            RACE_INJECT_POINT(RI_S3_MIGRATE_SAMECPU);\n            bool transit =\n')
    elif k=='S6nofence': patch(f'{B}/S6/r4/evidence/variant-s6-r4-mut-nofence.patch')
    elif k=='S6stall': patch(f'{B}/S6/r4/evidence/variant-s6-r4-mut-A.patch')
    elif k=='S6stallold':
        sh('git checkout c4890b0e -- kernel/tests/test_coherency.c')
        s=open(f'{B}/S6/r4/evidence/variant-s6-r4-mut-A.patch').read()
        body='\n'.join(l[1:] for l in s.split('\n') if l.startswith('+') and not l.startswith('+++') and l.strip() not in('+    mut_stall_begin();','+    mut_stall_end();'))
        edit('kernel/tests/test_coherency.c','static void test_regs_every_cpu_reports(void)\n{','#include "sched.h"\n#include "task.h"\n#include "spinlock.h"\n#include "smp.h"\n#include "timer.h"\n'+body.replace('static void mut_stall_end','static __attribute__((unused)) void mut_stall_end')+'\nstatic void test_regs_every_cpu_reports(void)\n{\n    mut_stall_begin();')
    elif k=='S6runner':
        a='''    RUNNER_RACE_WINDOW();
    bcap_clear();
    int ask_rc = shell_execute("slm ask hi");
    ASSERT_OUTPUT("answering a prompt");
    TEST_ASSERT_EQUAL_INT(-1, ask_rc);
    slm_runner_get_status(&st);
    TEST_ASSERT_EQUAL_UINT32(1u, st.busy);
'''
        edit(TR,a,'')
        edit(TR,'    RUNNER_RACE_WINDOW();\n    char done[256];','''    RUNNER_RACE_WINDOW();
    bcap_clear();
    if (st.busy) { /* REVERT: old order */
        int rc = shell_execute("slm ask hi");
        if (rc != 0) { ASSERT_OUTPUT("answering a prompt"); }
    }
    char done[256];''')
def run(m):
    name,cfg,tests,rep,to,ed,exp=m
    tl=tests.split(',')
    if len(tl)>16:
        out=[]
        for i in range(0,len(tl),12):
            sub=tl[i:i+12]
            e=exp
            if exp not in('','any','hang'):
                e=','.join(t for t in exp.split(',') if t in sub)
                if not e: continue
            out.append(run((f'{name}.{i//12+1}',cfg,','.join(sub),rep,to,ed,e)))
        return '\n         '.join(out)
    sh('git reset -q && git checkout -q -- . ')
    d=sh('git status --porcelain --untracked-files=no').stdout
    if d: raise SystemExit('dirty '+d)
    if isinstance(ed,str): special(ed)
    else:
        for e in ed: edit(*e)
    sh(f'git diff HEAD > {L}/{name}.patch')
    bd=f'build/fp-{cfg}'; t0=time.time()
    r=subprocess.run([B+'/qslot','fp-b-'+name,'bash','-lc',f'make kernel-test KERNEL_TEST_BUILD_DIR={bd} {CFG[cfg]} TEST_FILTER={tests} TEST_REPEAT={rep}'],cwd=W,capture_output=True,text=True)
    open(f'{L}/{name}.build.log','w').write(r.stdout+r.stderr)
    if r.returncode: return f'{name}: BUILD FAIL rc={r.returncode}'
    out=f'{L}/{name}.log'
    if cfg=='x86':
        sh(f'mkdir -p {bd}/iso/boot/grub && cp {bd}/slmos.elf {bd}/iso/boot/kernel.elf')
        open(f'{W}/{bd}/iso/boot/grub/grub.cfg','w').write('set timeout=0\nset default=0\nmenuentry "t" { multiboot2 /boot/kernel.elf; boot; }\n')
        sh(f'grub-mkrescue -o {bd}/t.iso {bd}/iso')
        q=f'qemu-system-x86_64 -machine q35 -cpu max -smp cores=4 -m 1G -nographic -accel tcg,tb-size=128 -device isa-debug-exit,iobase=0x501,iosize=2 -cdrom {bd}/t.iso'
        cmd=f'systemd-run --user --scope -q -p MemoryMax=3G -p CPUQuota=200% timeout {to} {q}'
    else:
        ic='-icount shift=0,sleep=off' if cfg=='icount' else ''
        img=f'{B}/fp/sd.img'
        sh(f'rm -f {img}; truncate -s 4G {img}')
        cmd=(f'systemd-run --user --scope -q -p MemoryMax=3G -p CPUQuota=200% timeout {to} qemu-system-aarch64 -machine virt -cpu cortex-a76 -smp cores=4 -m 1G -nographic '
         f'-accel tcg,tb-size=128 {ic} -global virtio-mmio.force-legacy=false -device virtio-net-device,netdev=net0 -netdev user,id=net0 -device virtio-rng-pci,bus=pcie.0 '
         f'-drive id=slmos-sd,if=none,format=raw,file={img} -device sdhci-pci -device sd-card,drive=slmos-sd -semihosting -kernel {bd}/slmos.elf')
    rc=subprocess.run([B+'/qslot','fp-q-'+name,'bash','-c',f'cd {W}; {cmd} > {out} 2>&1 < /dev/null & p=$!; while kill -0 $p 2>/dev/null; do if grep -aq "System halted" {out}; then sleep 3; kill $p; break; fi; sleep 1; done; wait $p']).returncode
    s=open(out,errors='replace').read()
    res={x[1]:(x[0],x[2]) for x in re.findall(r'\[FILTER\] \[(PASS|FAIL|IGNORE)\] (\S+)(.*)',s)}
    npass=sum(v[0]=='PASS' for v in res.values())
    bad=sorted(k.rstrip(':') for k,v in res.items() if v[0]!='PASS')
    inl=sorted(set(re.findall(r'(test_\w+):FAIL',s))|set(re.findall(r'\[FAIL\] (test_\w+)',s)))
    want=tests.split(',')
    missing=[t for t in want if not any(t==k.rstrip(':') for k in res)]
    extra=[l.strip()[:150] for l in s.split('\n') if re.search(r'KERNEL PANIC|PANIC:|PD_WITNESS.*unexpected|PD-WITNESS.*FAIL|schedule returned',l)][:3]
    if 'System halted' in s: extra=['HALTED']+extra
    if exp=='': v='OK' if rc==(1 if cfg=='x86' else 0) and not bad and not missing else 'CHECK'
    elif exp=='any': v='OK' if bad or inl or 'HALTED' in extra or 'unexpected count changed' in s else 'CHECK'
    elif exp=='hang': v='OK' if rc==124 else 'CHECK'
    else: v='OK' if all(t in bad or t in inl for t in exp.split(',')) else 'CHECK'
    return f'{v} {name} [{cfg} x{rep}] qemu_rc={rc} {time.time()-t0:.0f}s pass={npass}/{len(want)} notpass={bad} inline_fail={inl} noresult={missing} {extra}'
def dry():
    for m in M:
        if not m[0].startswith('R-'): continue
        sh('git reset -q && git checkout -q -- . ')
        try:
            special(m[5]) if isinstance(m[5],str) else [edit(*e) for e in m[5]]
            print('applies',m[0])
        except SystemExit as e: print('NO',m[0],e)
    sh('git reset -q && git checkout -q -- . ')
if __name__=='__main__' and sys.argv[1:]==['dry']:
    dry(); sys.exit()
if __name__=='__main__':
    sel=sys.argv[1:]
    for m in M:
        if sel and not any(m[0]==x or (x.endswith('*') and m[0].startswith(x[:-1])) for x in sel): continue
        try: r=run(m)
        except SystemExit as e: r=f'ERROR {m[0]}: {e}'
        print(time.strftime('%H:%M:%S'),r,flush=True)
        open(B+'/fp/results.txt','a').write(time.strftime('%F %T ')+sh('git rev-parse --short HEAD').stdout.strip()+' '+r+'\n')
    sh('git reset -q && git checkout -q -- . ')
