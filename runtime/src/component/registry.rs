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

