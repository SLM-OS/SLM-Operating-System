//! Component Registry
//!
//! Manages the collection of loaded components.

use super::state::{ComponentInfo, ComponentState};
use core::cell::UnsafeCell;
use crate::sync::RtLock;

/// Maximum number of components that can be loaded simultaneously.
pub const MAX_COMPONENTS: usize = 16;

/// A wrapper that allows UnsafeCell to be used in statics.
/// SAFETY: Access is protected by REGISTRY_LOCK spinlock.
#[repr(transparent)]
struct SyncWrapper<T>(UnsafeCell<T>);

// SAFETY: We use a spinlock (REGISTRY_LOCK) to synchronize all access
unsafe impl<T> Sync for SyncWrapper<T> {}

impl<T> SyncWrapper<T> {
    const fn new(value: T) -> Self {
        SyncWrapper(UnsafeCell::new(value))
    }

    /// Get a raw pointer to the inner value.
    fn get(&self) -> *mut T {
        self.0.get()
    }
}

/// Global component registry.
///
/// Uses static storage to avoid heap allocation.
/// Protected by `REGISTRY_LOCK`.
static REGISTRY: SyncWrapper<Registry> = SyncWrapper::new(Registry::new());
/// IRQ-saving (#1104): every section is a short scan of the fixed slot
/// array with no allocation, so it is safe from any context.
static REGISTRY_LOCK: RtLock = RtLock::new("component::registry");

/// Component registry structure.
struct Registry {
    /// Component slots
    components: [ComponentInfo; MAX_COMPONENTS],
    /// Number of active components
    count: usize,
    /// Initialized flag
    initialized: bool,
}

impl Registry {
    /// Create a new, empty registry.
    const fn new() -> Self {
        Registry {
            components: [ComponentInfo::new(); MAX_COMPONENTS],
            count: 0,
            initialized: false,
        }
    }
}

/// Initialize the component registry.
pub fn init() {
    let _g = REGISTRY_LOCK.lock_irqsave();
    // SAFETY: We hold the lock, SyncUnsafeCell guarantees no other access
    unsafe {
        let reg = &mut *REGISTRY.get();
        if !reg.initialized {
            for slot in reg.components.iter_mut() {
                *slot = ComponentInfo::new();
            }
            reg.count = 0;
            reg.initialized = true;
        }
    }
}

/// Get the number of active components.
pub fn count() -> usize {
    let _g = REGISTRY_LOCK.lock_irqsave();
    // SAFETY: We hold the lock, SyncUnsafeCell guarantees no other access
    let c = unsafe { (*REGISTRY.get()).count };
    c
}

/// Register a new component.
///
/// Returns the slot index on success. A name that is in use is refused: starts,
/// stops and swaps look a component up by name, and a second entry could hide
/// the live one (#1876).
pub fn register(info: ComponentInfo) -> Result<usize, &'static str> {
    let _g = REGISTRY_LOCK.lock_irqsave();
    // SAFETY: We hold the lock, SyncUnsafeCell guarantees no other access
    let result = unsafe {
        let reg = &mut *REGISTRY.get();
        if reg.components.iter().any(|slot| slot.is_active() && slot.name == info.name) {
            return Err("Component name already registered");
        }
        // Find an empty slot
        let mut slot_idx = None;
        for (i, slot) in reg.components.iter().enumerate() {
            if !slot.is_active() {
                slot_idx = Some(i);
                break;
            }
        }

        match slot_idx {
            Some(idx) => {
                reg.components[idx] = info;
                reg.count += 1;
                Ok(idx)
            }
            None => Err("No free component slots"),
        }
    };
    result
}

/// Unregister a component by index.
pub fn unregister(index: usize) -> Result<(), &'static str> {
    let _g = REGISTRY_LOCK.lock_irqsave();
    // SAFETY: We hold the lock, SyncUnsafeCell guarantees no other access
    let result = unsafe {
        let reg = &mut *REGISTRY.get();
        if index >= MAX_COMPONENTS {
            Err("Invalid component index")
        } else if !reg.components[index].is_active() {
            Err("Component slot not active")
        } else {
            reg.components[index] = ComponentInfo::new();
            if reg.count > 0 {
                reg.count -= 1;
            }
            Ok(())
        }
    };
    result
}

/// Get component info by index.
pub fn get_by_index(index: usize) -> Option<ComponentInfo> {
    let _g = REGISTRY_LOCK.lock_irqsave();
    // SAFETY: We hold the lock, SyncUnsafeCell guarantees no other access
    let result = unsafe {
        let reg = &*REGISTRY.get();
        if index >= MAX_COMPONENTS {
            None
        } else if !reg.components[index].is_active() {
            None
        } else {
            Some(reg.components[index].clone())
        }
    };
    result
}

/// Find a component by name.
///
/// Returns the slot index if found.
pub fn find_by_name(name: &[u8]) -> Option<usize> {
    let _g = REGISTRY_LOCK.lock_irqsave();
    // SAFETY: REGISTRY_LOCK held — exclusive access to REGISTRY.
    unsafe {
        let reg = &*REGISTRY.get();
        for (i, slot) in reg.components.iter().enumerate() {
            if slot.is_active() {
                // Compare names
                let slot_name_len = slot.name.iter()
                    .position(|&b| b == 0)
                    .unwrap_or(slot.name.len());
                let slot_name = &slot.name[..slot_name_len];

                if slot_name.len() == name.len() && slot_name == name {
                    return Some(i);
                }
            }
        }
        None
    }
}

/// Record the task that runs a component. The id lives in the slot itself,
/// so `register` and `unregister` drop it: a task whose component was
/// replaced never matches the new one (#1554, #1563). A slot that another
/// task already has is refused (#1876).
pub fn set_task(index: usize, task_id: u32) -> Result<(), &'static str> {
    let _g = REGISTRY_LOCK.lock_irqsave();
    // SAFETY: REGISTRY_LOCK held: exclusive access to REGISTRY.
    let reg = unsafe { &mut *REGISTRY.get() };
    match reg.components.get_mut(index) {
        Some(slot) if slot.is_active() => {
            if slot.task_id != 0 && slot.task_id != task_id {
                return Err("Component slot has another task");
            }
            slot.task_id = task_id;
            Ok(())
        }
        _ => Err("Component slot not active"),
    }
}

/// Find the active component that task `task_id` runs. 0 means "no task"
/// and never matches.
pub fn find_by_task(task_id: u32) -> Option<usize> {
    if task_id == 0 {
        return None;
    }
    let _g = REGISTRY_LOCK.lock_irqsave();
    // SAFETY: REGISTRY_LOCK held: exclusive access to REGISTRY.
    let reg = unsafe { &*REGISTRY.get() };
    reg.components
        .iter()
        .position(|slot| slot.is_active() && slot.task_id == task_id)
}

/// Whether task `task_id` runs the component at `index` and that component is
/// in state Running: false once it was asked to stop, unregistered or replaced.
pub fn is_running(index: usize, task_id: u32) -> bool {
    let _g = REGISTRY_LOCK.lock_irqsave();
    // SAFETY: REGISTRY_LOCK held: exclusive access to REGISTRY.
    let reg = unsafe { &*REGISTRY.get() };
    task_id != 0
        && reg.components.get(index).is_some_and(|slot| {
            slot.is_active() && slot.task_id == task_id && slot.state == ComponentState::Running
        })
}

/// Why `transition` changed nothing.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum TransitionError {
    /// No component is registered at the index.
    NoComponent,
    /// The component there is run by another task (or by none).
    NotOwner,
    /// The state table does not allow the change.
    Illegal,
}

/// Change a component's state: the only writer of `state` for a registered
/// component (#1876). `task_id` names the task that runs the component, 0
/// before it has one. Under one lock hold it must match the task in the slot,
/// so a task whose component was replaced cannot change the replacement, and
/// `ComponentState::can_become` must allow the change.
///
/// `Unloaded` frees the slot and ends the task link, the way `unregister`
/// does.
pub fn transition(index: usize, task_id: u32, to: ComponentState) -> Result<(), TransitionError> {
    let _g = REGISTRY_LOCK.lock_irqsave();
    // SAFETY: REGISTRY_LOCK held: exclusive access to REGISTRY.
    let reg = unsafe { &mut *REGISTRY.get() };
    let slot = match reg.components.get_mut(index) {
        Some(slot) if slot.is_active() => slot,
        _ => return Err(TransitionError::NoComponent),
    };
    if slot.task_id != task_id {
        return Err(TransitionError::NotOwner);
    }
    // Nothing runs without a task.
    if !slot.state.can_become(to) || (to == ComponentState::Running && task_id == 0) {
        return Err(TransitionError::Illegal);
    }
    if to == ComponentState::Unloaded {
        *slot = ComponentInfo::new();
        reg.count = reg.count.saturating_sub(1);
    } else {
        slot.state = to;
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::sync::irq_sim_for_tests as sim;
    use crate::sync::lockdep;

    /// #1438: `msg_router_list` calls `component_get_info` inside the
    /// IRQ-saving `msg_router` guard, and `schedule()`'s zombie reap runs
    /// `component_task_cleanup` (`find_by_task`, `transition`) with the
    /// caller's IRQs, which can be masked. Both are safe only if no task
    /// ever holds `REGISTRY_LOCK` with IRQs on (a holder that can be
    /// preempted). Every registry operation runs here once from a task
    /// with IRQs on and once with IRQs masked, as those two paths do;
    /// lockdep must record the class as waited on with IRQs masked and
    /// never as held with IRQs on, and print no report for it.
    #[test]
    fn registry_lock_is_never_held_preemptible() {
        init();
        let mut info = ComponentInfo::new();
        info.set_name(b"s5-l6-1438");
        info.state = ComponentState::Running;
        for masked in [false, true] {
            sim::set_task(7);
            let flags = if masked { Some(sim::save()) } else { None };
            let idx = register(info.clone()).expect("free slot");
            assert_eq!(find_by_name(b"s5-l6-1438"), Some(idx));
            assert!(get_by_index(idx).is_some());
            assert!(count() >= 1);
            set_task(idx, 0x1554).unwrap();
            assert_eq!(find_by_task(0x1554), Some(idx));
            assert!(is_running(idx, 0x1554));
            transition(idx, 0x1554, ComponentState::Terminating).unwrap();
            unregister(idx).unwrap();
            if let Some(f) = flags {
                sim::restore(f);
            }
            sim::set_task(1);
        }
        assert!(lockdep::waited_irqs_off(&REGISTRY_LOCK));
        assert!(
            !lockdep::held_with_irqs_on(&REGISTRY_LOCK),
            "component::registry was held with IRQs on: a preempted holder would hang \
             msg_router_list or the zombie reap (#1438)"
        );
        assert!(!lockdep::last_report().contains("class=component::registry "));
    }

    fn registered(name: &[u8], state: ComponentState, task_id: u32) -> usize {
        init();
        let mut info = ComponentInfo::new();
        info.set_name(name);
        info.state = state;
        info.task_id = task_id;
        register(info).expect("free slot")
    }

    /// #1876: every pair of states, against the documented table.
    #[test]
    fn transition_follows_the_state_table() {
        use ComponentState::*;
        const ALL: [ComponentState; 7] =
            [Loaded, Initializing, Running, Suspended, Updating, Terminating, Unloaded];
        const ALLOWED: [(ComponentState, ComponentState); 13] = [
            (Loaded, Initializing),
            (Initializing, Running),
            (Initializing, Updating),
            (Initializing, Terminating),
            (Running, Updating),
            (Running, Terminating),
            (Updating, Terminating),
            (Loaded, Unloaded),
            (Initializing, Unloaded),
            (Running, Unloaded),
            (Suspended, Unloaded),
            (Updating, Unloaded),
            (Terminating, Unloaded),
        ];
        for from in ALL {
            for to in ALL {
                let allowed = ALLOWED.contains(&(from, to));
                assert_eq!(from.can_become(to), allowed, "{from:?} -> {to:?}");
                if from == Unloaded {
                    continue; // an empty slot, not a registered component
                }
                let idx = registered(b"fsm-table", from, 0x1876_0001);
                let got = transition(idx, 0x1876_0001, to);
                if allowed && to == Unloaded {
                    assert_eq!(got, Ok(()));
                    assert_eq!(find_by_task(0x1876_0001), None);
                    continue; // slot freed
                }
                let want = if allowed { (Ok(()), to) } else { (Err(TransitionError::Illegal), from) };
                assert_eq!((got, get_by_index(idx).unwrap().state), want, "{from:?} -> {to:?}");
                unregister(idx).unwrap();
            }
        }
    }

    /// #1876: a second entry of the same name could hide the live one from the
    /// lookups that starts, stops and swaps make.
    #[test]
    fn register_refuses_a_name_in_use() {
        let idx = registered(b"fsm-name", ComponentState::Loaded, 0);
        let mut twin = ComponentInfo::new();
        twin.set_name(b"fsm-name");
        twin.state = ComponentState::Loaded;
        assert!(register(twin.clone()).is_err());
        unregister(idx).unwrap();
        let again = register(twin).expect("the name is free again");
        unregister(again).unwrap();
    }

    /// #1876: RUNNING without a task would refuse every start of the component.
    #[test]
    fn running_needs_a_task() {
        let idx = registered(b"fsm-taskless", ComponentState::Initializing, 0);
        assert_eq!(transition(idx, 0, ComponentState::Running), Err(TransitionError::Illegal));
        set_task(idx, 0x1876_0004).unwrap();
        assert_eq!(transition(idx, 0x1876_0004, ComponentState::Running), Ok(()));
        unregister(idx).unwrap();
    }

    /// #1876: a task that no longer runs the component at its index, or a
    /// caller that claims no task, cannot change it, not even to a state the
    /// table allows.
    #[test]
    fn transition_refuses_a_task_that_is_not_the_owner() {
        let (old, new) = (0x1876_0002, 0x1876_0003);
        let idx = registered(b"fsm-owner", ComponentState::Running, new);
        for stranger in [old, 0] {
            for to in [ComponentState::Terminating, ComponentState::Unloaded] {
                assert_eq!(transition(idx, stranger, to), Err(TransitionError::NotOwner));
            }
            assert!(!is_running(idx, stranger));
        }
        assert!(set_task(idx, old).is_err() && set_task(idx, 0).is_err());
        assert!(is_running(idx, new));
        transition(idx, new, ComponentState::Updating).unwrap();
        assert!(!is_running(idx, new), "asked to stop");
        transition(idx, new, ComponentState::Unloaded).unwrap();
        assert_eq!(
            transition(MAX_COMPONENTS, new, ComponentState::Running),
            Err(TransitionError::NoComponent)
        );
    }
}
