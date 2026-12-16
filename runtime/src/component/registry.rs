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
/// Returns the slot index on success.
pub fn register(info: ComponentInfo) -> Result<usize, &'static str> {
    let _g = REGISTRY_LOCK.lock_irqsave();
    // SAFETY: We hold the lock, SyncUnsafeCell guarantees no other access
    let result = unsafe {
        let reg = &mut *REGISTRY.get();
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
/// replaced never matches the new one (#1554, #1563).
pub fn set_task(index: usize, task_id: u32) -> Result<(), &'static str> {
    let _g = REGISTRY_LOCK.lock_irqsave();
    // SAFETY: REGISTRY_LOCK held: exclusive access to REGISTRY.
    let reg = unsafe { &mut *REGISTRY.get() };
    match reg.components.get_mut(index) {
        Some(slot) if slot.is_active() => {
            slot.task_id = task_id;
            Ok(())
        }
        _ => Err("Component slot not active"),
    }
}

/// End the link of task `task_id` to a component. Does nothing if the slot
/// names another task: a replacement that reused the index keeps its link.
pub fn clear_task(index: usize, task_id: u32) {
    let _g = REGISTRY_LOCK.lock_irqsave();
    // SAFETY: REGISTRY_LOCK held: exclusive access to REGISTRY.
    let reg = unsafe { &mut *REGISTRY.get() };
    if let Some(slot) = reg.components.get_mut(index) {
        if slot.task_id == task_id {
            slot.task_id = 0;
        }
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

/// Set component state.
pub fn set_state(index: usize, state: ComponentState) -> Result<(), &'static str> {
    let _g = REGISTRY_LOCK.lock_irqsave();
    // SAFETY: We hold the lock, SyncUnsafeCell guarantees no other access
    let result = unsafe {
        let reg = &mut *REGISTRY.get();
        if index >= MAX_COMPONENTS {
            Err("Invalid component index")
        } else if !reg.components[index].is_active() {
            Err("Component slot not active")
        } else {
            reg.components[index].state = state;
            // Unloaded frees the slot, the way unregister does. Without this
            // every component task that exited left `count` one too high.
            if matches!(state, ComponentState::Unloaded) && reg.count > 0 {
                reg.count -= 1;
            }
            Ok(())
        }
    };
    result
}


#[cfg(test)]
mod tests {
    use super::*;
    use crate::sync::irq_sim_for_tests as sim;
    use crate::sync::lockdep;

    /// #1438: `msg_router_list` calls `component_get_info` inside the
    /// IRQ-saving `msg_router` guard, and `schedule()`'s zombie reap runs
    /// `component_task_cleanup` (`clear_task`, `get_info`, `set_state`) with the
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
            clear_task(idx, 0x1555); // another task's link stays
            assert_eq!(find_by_task(0x1554), Some(idx));
            clear_task(idx, 0x1554);
            assert_eq!(find_by_task(0x1554), None);
            set_state(idx, ComponentState::Suspended).unwrap();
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
}
