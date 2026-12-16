# Memory Management — Fact Sheet

Physical memory manager, virtual memory, caches, cross-CPU shared memory.

## Matrix

| Sub-capability | QEMU (ARM64) | Pi 5 | Jetson | x86-64 |
|---|---|---|---|---|
| PMM algorithm | Buddy allocator, orders 0-19 | same | same | same |
| PMM max block | 2 GB (order 19) | 2 GB | 2 GB | 2 GB |
| RAM in use | 1 GB (`QEMU_MEMORY` = `RAM_SIZE`) | 4 GB (`RAM_SIZE`, also on an 8 GB board) | ~6.7 GB (8 GB physical) | End of RAM in the Multiboot2 map, up to 20 GB; 1 GB under QEMU |
| RAM regions given to the PMM | 1 | 1 | 4 (skips the camera buffer, the NC block and OP-TEE) | 1 |
| How regions are added | `pmm_init` → `pmm_add_region_split` × 1 | same | `pmm_add_region_split` × 4 | same as QEMU |
| Ranges carved out of the regions | device tree blob and reservations, if any | firmware reservations (VideoCore), device tree blob | device tree reservations, EFI-loaded models | none |
| Pages freed with a user mapping | `VMM_FLAG_PMM_OWNED` | same | same | — |
| VMM granule | 4 KB | 4 KB | 4 KB | 4 KB base, only 2 MB pages used |
| Page table levels | 3 (L1/L2/L3); kernel uses 2 MB blocks | 3; kernel uses 1 GB and 2 MB blocks | 3; kernel uses 1 GB and 2 MB blocks | 4-level mode, 3 levels of tables (PML4/PDPT/PD) |
| Kernel page table | One boot L1 in both `TTBR0_EL1` and `TTBR1_EL1`; code runs at low identity addresses | same (EL2 registers through VHE) | same (EL2 registers through VHE) | `CR3`, one table |
| Per-task user table | ✅ `TTBR0_EL1` per EL0 task (#728) | ✅ | ✅ | ❌ |
| ASIDs | ✅ flushed when reused, no flush on a switch (#738) | ✅ | ✅ | ❌ (no PCID) |
| User memory mapping (EL0) | ✅ `SYS_MMAP` / `SYS_MUNMAP` (#731) | ✅ | ✅ | ❌ no user mode |
| EL0 ELF loader | ✅ `task_create_user_elf` (#734) | ✅ | ✅ | ❌ |
| Stack size (per task) | 256 KB (`STACK_SIZE`, #643) | same | same | same |
| Stack overflow detection | Bottom-of-stack canary (64 B) + SP-range check in `schedule()` (#644) | same | same | same |
| Kernel VA = PA? | Yes | Yes | Yes | Yes |
| Cache coherency between CPUs (hardware) | ✅ | ✅ ([ADR 0007](../adr/0007-cross-cpu-coherency.md)) | ✅ (ADR 0007) | ✅ |
| Manual cache maintenance (`cache.h`) | barriers only | device DMA, page tables, caches-off readers | same | barriers only |
| Non-cacheable DMA region | — | `0xFFE00000`, 2 MB, MAIR idx 2 | `0xBDE00000`, 2 MB, MAIR idx 2 | — |
| NC allocator | — | `ncmem_alloc` (bump) | Same | — |
| NC uses | — | device DMA (Ethernet, USB), `PI5_IRQ_DIAG` slots | device DMA (USB, USB Ethernet), camera channel | — |
| PMM, VMM, ASID and kbuf locks | IRQ-saving spinlocks (`pmm_lock`, `vmm_lock`, `asid_lock`, kbuf `g_lock`) | same | same | `pmm_lock`; no VMM locks (map fixed at boot) |
| Rust heap lock | IRQ-saving runtime lock (`IrqSafeHeap` in `runtime/src/lib.rs`) | same | same | same |
| When spinlocks become real locks | `vmm_init` sets `spinlock_hw_enabled` | same | same | from the start |
| Max tasks | 64 (`MAX_TASKS`) | 64 | 64 | 64 |
| C kernel heap | none; code allocates pages from the PMM, or `kbuf_alloc` for large buffers | same | same | none; PMM pages |
| Rust runtime heap (`RUST_HEAP_MB`) | 4 MB | 256 MB | 1 GB | 4 MB |
| RAM disk (`RAMDISK_DEFAULT_MB`) | 32 MB | 32 MB | 64 MB | 32 MB |
| Model weight pool (`MODEL_MEM_WEIGHT_MB`) | 256 MB / 128 blocks | 512 MB / 256 blocks | 1 GB / 512 blocks | 256 MB / 128 blocks |
| Model workspace pool (`MODEL_MEM_WORKSPACE_MB`) | 128 MB / 64 blocks | 256 MB / 128 blocks | 256 MB / 128 blocks | 128 MB / 64 blocks |

Sizes are defaults from `kernel/include/config.h`.

## Skipped / Blocked

- **Jetson OP-TEE carveout:** the 64 MB at `0xBE000000`-`0xC1FFFFFF` is secure-world memory. It is neither mapped nor given to the PMM.
- **Jetson memory above `0x240000000`:** not used, because firmware keeps reservations there. Only the device tree blob is mapped, read-only.
- **Pi 5 boards with 8 GB:** run with 4 GB (`RAM_SIZE`).
- **Higher-half kernel:** not implemented on any platform; every kernel runs at identity-mapped low addresses.
- **x86-64 user mode:** not implemented. The syscall path, per-task tables and ASIDs are ARM64 only.
- **x86-64 memory holes:** the PMM gets only the usable ranges of the Multiboot2 memory map (#1553). A boot without a map (the bzImage entry) assumes about 1 GB; its e820 is not read.
- **User pointer checks in syscalls:** #29.

## See also

- [`memory-map.md`](../memory-map.md): physical layout per platform, PMM
- [`mmu.md`](../mmu.md): page tables, attributes, TLB
- [`model-memory.md`](../model-memory.md): weight and workspace pools
- [`lockdep.md`](../lockdep.md): lock order checking
- `kernel/CLAUDE.md`: "Non-Cacheable DMA Memory", "Buddy Allocator (PMM)"

*Last updated: 15 December 2026*
