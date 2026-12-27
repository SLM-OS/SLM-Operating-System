# Virtual Memory and the MMU

How SLM-OS uses the MMU: page tables, address spaces, memory attributes, TLB
maintenance and page faults. Physical layout and the page allocator are in
[`memory-map.md`](memory-map.md).

Most of this document is about ARM64 (`kernel/mm/vmm.c`,
`kernel/include/vmm.h`, `kernel/arch/arm64/mmu.S`). x86-64 has its own small
implementation, described [at the end](#x86-64-paging).

---

## Overview

- The kernel runs at **low, identity-mapped addresses**: VA equals PA. There
  is no high-half kernel.
- Kernel mappings are 2 MB and 1 GB blocks. 4 KB pages are used for EL0 tasks,
  for the read-only device tree mapping on Jetson, and for the 2 MB blocks in
  which the kernel's code, constants or writable data start.
- Only the kernel's code is executable. Code and constants are read-only
  (#1693).
- Each EL0 task has its own top-level table and an ASID. Kernel tasks share
  the boot table.
- There is no demand paging. A fault in the kernel stops the CPU, except in
  the user-copy routines, where it makes the copy return an error (#1673); a
  fault at EL0 ends the task.

### Exception level

QEMU runs the kernel at EL1. Pi 5 and Jetson run it at EL2 with VHE
(`HCR_EL2.E2H` = 1, `TGE` = 1; [ADR 0009](adr/0009-el2-vhe.md)). With VHE the
names `SCTLR_EL1`, `TCR_EL1`, `TTBR0_EL1`, `TTBR1_EL1`, `MAIR_EL1`, `ESR_EL1`
and `FAR_EL1` reach the EL2 registers, so the same MMU code serves both.
`ELR` and `SPSR` are not redirected: code uses `KERN_ELR` / `KERN_SPSR` from
`kernel/arch/arm64/el_regs.h`. This document uses the `_EL1` names, as the
code does.

---

## Address spaces

SLM-OS uses 39-bit virtual addresses with a 4 KB granule, so a walk starts at
level 1:

```
┌────────┬────────┬────────┬────────────┐
│ [38:30]│ [29:21]│ [20:12]│   [11:0]   │
│ L1 idx │ L2 idx │ L3 idx │   Offset   │
│ 9 bits │ 9 bits │ 9 bits │  12 bits   │
└────────┴────────┴────────┴────────────┘
  1 GB     2 MB     4 KB
```

Each table has 512 entries. An L1 entry is a 1 GB block or points to an L2
table, an L2 entry is a 2 MB block or points to an L3 table, and an L3 entry
is a 4 KB page.

### One boot table in both TTBRs

`vmm_init()` builds one L1 table (`l1_table`), and `mmu_enable()` loads it
into both `TTBR0_EL1` and `TTBR1_EL1`. Every kernel mapping is therefore
visible twice:

| View | Register | Address of physical address PA | Used by |
|---|---|---|---|
| Low (identity) | TTBR0 | PA | all kernel code and data |
| High alias | TTBR1 | `KERNEL_VA_BASE \| PA` (`KERNEL_VA_BASE` = `0xFFFFFF8000000000`) | `get_l2_table()` through `PA_TO_KVA()`, and the kbuf window |

The **kbuf window** (`0xFFFFFF8800000000` to `0xFFFFFF9000000000`,
`kernel/include/kbuf.h`) is the one range with no low counterpart in use.
`kbuf_alloc()` in `kernel/mm/kbuf.c` returns a plain identity-mapped block
when the PMM has one large enough, and otherwise maps separate 2 MB chunks
there so that the buffer is virtually contiguous.

### Low address layout

```
0x0000000000 ┌───────────────────────────────────┐
             │  Kernel identity mappings:        │
             │  RAM and MMIO, L1 entries 0-255   │
0x4000000000 ├───────────────────────────────────┤ USER_VA_BASE
             │  User window, L1 entries 256-511  │
0x8000000000 └───────────────────────────────────┘ USER_VA_LIMIT
```

In the boot table the user window is empty on every platform. QEMU's PCIe
configuration space (ECAM) lies at physical `0x4010000000`, which as an
identity mapping would be the first user L1 entry; the kernel maps it at the
alias `QEMU_ECAM_KVA` (`0x3FD0000000`, L1 entry 255) instead (#1673).

### Kernel mappings per platform

`vmm_setup_platform()` fills the boot table. RAM is mapped Normal Write-Back,
Inner Shareable. Peripherals are mapped as Device memory in 2 MB blocks, only
where a driver needs them.

**Permissions (#1693).** No kernel mapping is writable and executable:

| Memory | Linker symbols | The kernel may |
|---|---|---|
| Code | `_start` to `__rodata_start` | read, execute |
| Constants, and built-in EL0 code (`.text.user`) | `__rodata_start` to `__data_start` | read |
| `.data`, `.bss` with the boot stacks, all other RAM (heaps, task stacks, model memory, page tables), peripherals | the rest | read, write |

`make_ram_entry()` decides for each 2 MB of RAM. A block in which the
permissions change points to a static L3 table (`l3_image_edge`), which decides
page by page; there are three such places, so at most three tables. The linker
scripts align all three to a page. Pages of EL0 tasks are never executable by
the kernel, and EL0 runs its built-in code through a mapping of its own.

A write to code or a constant is a permission fault, and stops the CPU like any
other kernel fault. The shell's `poke` refuses these addresses, in both views,
before it writes (`vmm_touches_code_or_constants()`). The permissions limit the CPUs only: a device that writes
memory by DMA does not go through these tables. The tables themselves are
writable, so kernel code can still change a mapping on purpose.
`SCTLR_EL1.WXN`, which makes every writable page not executable, stays off:
the tables have no page that is both, and the first test below checks that.

`test_code_and_constants_are_mapped_read_only` walks the live tables.
`test_memory_permissions_on_every_cpu` tries on each CPU to run code from the
constants, the data, a heap, a stack and free memory, and to write to code and
to a constant (both in `kernel/tests/test_pmm.c`).

| Platform | RAM | Other |
|---|---|---|
| QEMU | L1[1], 2 MB blocks | L1[0] peripherals; L1[255] ECAM (an alias, physical `0x4010000000`) |
| Jetson | L1[2] and L1[3], 2 MB blocks without the OP-TEE range; L1[4] to L1[8], 1 GB blocks; one non-cacheable 2 MB block | L1[0] peripherals; L1[1] SYSRAM; L1[212] RTL8168 BAR |
| Pi 5 | L1[0], which holds the image, 2 MB blocks; L1[1] and L1[2], 1 GB blocks; L1[3], 2 MB blocks with the last one non-cacheable | L1[64] PCIe and SD; L1[65] GIC and SoC; L1[110] PCIe x1 window, filled when a BAR is mapped; L1[124] RP1 |

On Jetson, UEFI leaves the device tree above the mapped RAM.
`vmm_map_firmware_dtb()` maps it read-only with 4 KB pages, so that nothing
next to it becomes reachable. A blob that needs more than two L3 tables is
left unmapped with a warning.

### User address spaces

An EL0 task gets its own L1 table from `vmm_create_user_l1()`. Entries 0-255
are copied from the boot table, so the kernel stays mapped while the task
runs; entries 256-511 start empty. The copies point to the same L2 tables, so
a later kernel change inside an existing L2 table is seen by every task. A
new entry in the boot L1 table itself would not be, so there is none
(ADR 0019 section 1, #1673):

- `vmm_kernel_l1_prepare()`, called from `kernel_main` before
  `scheduler_init()`, fills the entries that used to be filled on demand: the
  32 of the kernel-buffer window (`KBUF_VA_BASE` to `KBUF_VA_LIMIT`,
  `kernel/mm/kbuf.c`), each with an empty L2 table (32 pages, 128 KB). It
  then prints how many of the 256 kernel entries are in use and checks that
  each late mapping of the platform is there: the firmware device tree, every
  boot model's first and last byte, and the PCIe windows (QEMU: the ECAM
  alias; Jetson: the C8 configuration window and the RTL8168 BAR window;
  Pi 5: the PCIe root complex). A missing one, or an entry it could not
  fill, is an `[ERROR]` line, and the function records that the table is not
  complete. The boot goes on, without user processes.
- `vmm_create_user_l1()` makes a table only when the last preparation
  completed; before one has run, or after one that failed, it prints
  `vmm_create_user_l1: refused, the kernel level-1 table is ...` and returns
  an error, which both task constructors pass on.
- The first `vmm_create_user_l1()` that succeeds closes the table: the copy
  and the close are one step under `vmm_lock`. From then on `vmm_ensure_kernel_l2_table()`
  on an empty entry panics (`vmm: kernel level-1 slot N filled after the
  first user process`). Mapping into an entry that exists is unaffected.

A boot prints, for example on QEMU,
`vmm: kernel level-1 table: 37 of 256 slots in use before the first user
process`. Tests: `test_kernel_l1_is_closed_after_the_first_process` and
`test_no_user_table_after_a_failed_l1_prepare` (`kernel/tests/test_uaccess.c`);
the panic itself is taken in `make test-user-copies`
([`testing.md`](testing.md#user-copies-pan-and-speculation-set-up-1673)).

| Address | Constant | Contents |
|---|---|---|
| 256 GB | `USER_TEXT_VA` | built-in EL0 code (`.text.user`), or the first page of an ELF |
| + 4 KB | `USER_STACK_PAGE_VA` | stack page of a built-in EL0 task |
| + 1 MB - 4 KB | `USER_ELF_STACK_PAGE_VA` | stack page of an ELF task |
| + 1 MB | `USER_MMAP_VA_START` | `SYS_MMAP` window, to 512 GB |

User pages are 4 KB, installed by `vmm_user_map_page()` and marked
non-global, so TLB entries carry the task's ASID. Pages the task owns also
carry `PTE_SW_PMM_OWNED`: `vmm_destroy_user_l1()` returns those pages and the
task's L2 and L3 tables to the PMM. Pages without the mark (the shared
built-in code) are only unmapped.

`schedule()` calls `vmm_user_addrspace_switch()` when it switches to an EL0
task (that task's table and ASID) and when it switches from an EL0 task to a
kernel task (boot table, ASID 0). A switch between two kernel tasks leaves
TTBR0 alone. The switch needs no TLB invalidate, because entries are
tagged with the ASID.

ASIDs 1 to 255 (`VMM_USER_ASID_MAX`) come from `vmm_alloc_asid()`. An ASID
that was used before is flushed from every CPU's TLB when it is handed out
again. `MAX_TASKS` is 64, so the range cannot run out.

How a task is created and what it may call is in
[`component-isolation.md`](component-isolation.md) and
[`api/syscalls.md`](api/syscalls.md).

### The kernel and user pointers

While a syscall runs, the calling task's table is still in TTBR0, so the
kernel reaches user memory through the same addresses. It does so only in
`copy_from_user()` and `copy_to_user()` (`kernel/include/uaccess.h`), which
check the range against the user window and then use `LDTR` / `STTR`: the CPU
applies the task's EL0 permissions to those accesses, at EL1 (QEMU) and at
EL2 with E2H and TGE set (the boards). A fault in one of them resumes at a
fixup address and the routine returns an error
([`api/syscalls.md`](api/syscalls.md#pointer-checks)).

Every other kernel access to a user address faults, because the kernel runs
with Privileged Access Never set (#1673): each CPU clears `SCTLR.SPAN`, so
every exception entry sets `PSTATE.PAN`, and sets `PSTATE.PAN` itself for the
code that runs before the first exception (`cpu_security_init_this_cpu()`,
`kernel/arch/arm64/cpu_security.c`; on Jetson `boot.S` does the same on the
boot CPU before any C code, so that the state never depends on what the
firmware left, #1079). Until #1673 the handlers read user memory with ordinary
loads and PAN had to be off.

---

## Descriptors and attributes

The field definitions are in `kernel/include/vmm.h`.

**Lower attributes (bits [11:2]):**

| Bits | Field | Use in SLM-OS |
|---|---|---|
| [4:2] | AttrIndx | index into MAIR |
| [7:6] | AP | access permission, below |
| [9:8] | SH | 11 (Inner) for Normal memory, 00 for Device |
| [10] | AF | access flag, always 1 |
| [11] | nG | not global; set on user pages |

| AP | Kernel | EL0 |
|---|---|---|
| 00 | Read/write | None |
| 01 | Read/write | Read/write |
| 10 | Read-only | None |
| 11 | Read-only | Read-only |

**Upper attributes:**

| Bits | Field | Use in SLM-OS |
|---|---|---|
| [53] | PXN | kernel may not execute |
| [54] | UXN | EL0 may not execute |
| [55] | `PTE_SW_GPU_MAPPED` | software: mapped to the GPU |
| [56] | `PTE_SW_MODEL_PAGE` | software: model data |
| [57] | `PTE_SW_INFERENCE_HOT` | software: hot inference page |
| [58] | `PTE_SW_PMM_OWNED` | software: free the page with the mapping |

Blocks are never accessible from EL0: `make_block_desc()` and
`make_l1_block_desc()` panic if given `VMM_FLAG_USER`. A region that EL0 can
write is implicitly PXN, so one such flag on kernel RAM would stop the kernel
from fetching its own code
([`component-isolation.md`](component-isolation.md#known-limitations)).

### Memory types (MAIR)

| Index | Value | Type | Used for |
|---|---|---|---|
| 0 | `0x00` | Device-nGnRnE | all MMIO (`VMM_FLAG_DEVICE`) |
| 1 | `0x04` | Device-nGnRE | defined, no flag selects it |
| 2 | `0x44` | Normal Non-Cacheable | DMA block (`VMM_FLAG_NOCACHE`) |
| 3 | `0xFF` | Normal Write-Back | RAM, the default |

Write-Back Inner Shareable memory is coherent between all CPUs on both boards
([ADR 0007](adr/0007-cross-cpu-coherency.md)), so state shared between CPUs
needs no special mapping. `VMM_FLAG_NONSHARE` (Normal memory, Non-shareable)
exists only for the `coherency neg` diagnostic.

### Translation control (TCR)

`TCR_EL1_VALUE` sets: 39-bit regions for both TTBRs (T0SZ = T1SZ = 25), 4 KB
granules, Inner Shareable Write-Back table walks, 40-bit physical addresses,
and 16-bit ASIDs (`TCR_AS`). Both table walks are enabled; TTBR0 holds the
address the kernel runs at.

---

## Turning the MMU on

### Boot CPU

`vmm_init()`:

1. Fills the static page tables (`vmm_setup_platform()`) and cleans them to
   memory.
2. Calls `mmu_enable()` (`kernel/arch/arm64/mmu.S`), which runs with
   interrupts masked and touches no memory:
   - invalidates the kernel image by address if the data cache was off
     (#1197), because everything so far was written straight to DRAM and a
     stale line would hide it;
   - invalidates the TLB and the instruction cache;
   - writes MAIR, TCR and both TTBRs, then sets the M, C and I bits of SCTLR;
   - restores the caller's DAIF (#1198) and returns. The return works because
     the code is identity-mapped.
3. Publishes `secondary_mmu_ttbr`, `secondary_mmu_mair` and
   `secondary_mmu_tcr` for the other CPUs.
4. Sets `spinlock_hw_enabled`. Until then spinlocks are only barriers, because
   exclusive loads and stores need cacheable memory on these cores.

`vmm_init()` runs before `pmm_init()`, and uses no allocated memory.

### Secondary CPUs

A secondary CPU starts with its MMU and caches off. `kernel/arch/arm64/smp_boot.S`
reads the three `secondary_mmu_*` words, loads the same table into both
TTBRs, and turns the MMU on before it enters C. Those words are read with the
caches off, so `smp_init()` cleans them to memory first. The boot sequence is
in [`smp.md`](smp.md#bringing-up-the-secondary-cpus-on-arm64).

---

## Changing kernel mappings

| Call | Effect |
|---|---|
| `vmm_map_block(virt, phys, flags)` | maps one 2 MB block |
| `vmm_unmap_block(virt)` | unmaps one 2 MB block |
| `vmm_map_region(virt, phys, size, flags)` | maps a run of 2 MB blocks as one operation |
| `vmm_ensure_kernel_l2_table(virt)` | allocates the L2 table for a range that has none |

They are serialized by `vmm_lock` (IRQ-saving) and invalidate the TLB
themselves. The lock order is kbuf's `g_lock`, then `vmm_lock`, then
`pmm_lock`: `kbuf_alloc()` maps and allocates under its lock, and
`vmm_ensure_kernel_l2_table()` allocates a table under `vmm_lock`. Per-task tables have no lock of their own.

`vmm_virt_to_phys()` and `vmm_is_mapped()` look only at the boot table, at
whatever level it maps the address. `vmm_unmap_block()` refuses a block that is
split into pages.

Page-table writes are also cleaned to the Point of Coherency
(`cache_clean_range()`). The memory itself is coherent between CPUs; the clean
is for readers with caches off, as at secondary boot.

---

## TLB maintenance

```c
void vmm_invalidate_tlb(uint64_t virt);
void vmm_invalidate_tlb_range(uint64_t start, uint64_t end);
void vmm_invalidate_tlb_all(void);
void vmm_invalidate_tlb_asid(uint64_t virt, uint16_t asid);
void vmm_invalidate_tlb_asid_all(uint16_t asid);
```

All of them use the Inner Shareable forms, which reach every CPU without an
interrupt:

| Instruction | Invalidates |
|---|---|
| `TLBI VAAE1IS` | one address, all ASIDs |
| `TLBI VAE1IS` | one address, one ASID |
| `TLBI ASIDE1IS` | everything with one ASID |
| `TLBI VMALLE1IS` | everything |

A range of more than 32 pages becomes a full flush. The order is always the
same: write the entry, `dsb ishst`, TLBI, `dsb ish`, `isb`.

An invalidate is needed after changing an entry's address or permissions and
after unmapping. It is not needed on a context switch.

**Unmapping a page that will be freed (#1070).** The order is unmap,
invalidate, *then* free. Freeing first lets a stale TLB entry (or a
speculative walk that cached the old leaf) reach a page the allocator
has already given to someone else. `vmm_user_unmap_range()` does this
for user pages with one TLB invalidate for the whole range. Its first
pass clears only each leaf's valid bit, so the address and
`PTE_SW_PMM_OWNED` stay in the ignored descriptor for the second pass,
which frees the owned pages and zeroes the entries. `sys_munmap` and
`sys_mmap`'s failure rollback use it, and `vmm_user_unmap_page()` is the
one-page case. Before #1070 the rollback freed pages with no TLB
invalidate at all, while the next `mmap` reused the same VAs.

Tests are in `kernel/tests/test_vmm.c`. The remap tests
(`test_remap_requires_invalidation`, `test_remap_with_full_flush`,
`test_remap_with_range_invalidation`, `test_sequential_remaps`,
`test_rapid_remap_stress`) change entries behind the TLB's back and check the
explicit invalidate; `test_public_remap_invalidates_tlb` checks that the
public map calls do it themselves; `test_user_unmap_range_frees_after_flush`
covers #1070. Others cover user tables, ASIDs, the non-global bit and
`mmu_enable()`.

---

## Page faults

The handlers are in `kernel/arch/arm64/exceptions.c`.

| Where the fault happened | Handler | Result |
|---|---|---|
| At EL0 | `el0_sync_handler()` → `handle_user_fault()` | diagnostics, then `task_exit()`; the kernel continues |
| In `copy_from_user()` / `copy_to_user()`, on the user address | `el1_sync_handler()` → `user_copy_fixup()` | the copy returns -1 and the syscall an error; nothing is printed ([above](#the-kernel-and-user-pointers)) |
| Anywhere else in the kernel, including inside a syscall | `el1_sync_handler()` → `handle_page_fault()` | diagnostics, then the CPU stops |

A CPU that stops is powered off through PSCI on Pi 5 and waits in a `wfi` loop
elsewhere. The kernel dump looks like this:

```
*********************************
***       PAGE FAULT          ***
*********************************

Type:    Data Abort (WRITE)
Address: 0xdeadbeef
Reason:  Translation fault, level 3

Task Context:
  Task ID:   5
  Task Name: worker
  CPU:       1

Fault Location:
  ELR (PC):  0x400abcde

Raw Exception State:
  ...
```

After it come the general registers and a check of every task's stack canary.

Useful syndrome values (`ESR_EL1`):

| Exception class (EC) | Meaning |
|---|---|
| `0x15` | `SVC` from AArch64 (a syscall) |
| `0x20` / `0x21` | instruction abort from EL0 / from the kernel |
| `0x24` / `0x25` | data abort from EL0 / from the kernel |

| Fault status (ISS bits [5:0]) | Meaning |
|---|---|
| `0x04`-`0x07` | translation fault, level 0-3: not mapped |
| `0x08`-`0x0B` | access flag fault |
| `0x0C`-`0x0F` | permission fault |
| `0x10`-`0x14` | synchronous external abort |
| `0x21` | alignment fault |

For a data abort, bit 6 (WnR) is 1 for a write.

---

## x86-64 paging

x86-64 uses 4-level paging with one identity map of 2 MB pages. All tables are
static, in `entry64.S`.

- **Boot tables:** `kernel/arch/x86_64/trampoline32.S` maps the first 4 GB,
  all of it executable, before it enters long mode.
- **Kernel tables:** `vmm_init()` in `kernel/arch/x86_64/platform_x86.c` reads
  the end of RAM from the Multiboot2 memory map, and `x86_kernel_map_init()`
  (`vmm_x86.c`) maps 4 GB or up to the end of RAM plus 2 GB, at most 20 GB. It
  sets `EFER.NXE` and loads the new table into CR3. A bzImage entry leaves the
  loader's tables at that point too.
- The permissions are those of ARM64 above (#1693), from `KERNEL_PHYS` on. The
  2 MB pages in which they change are split into 4 KB pages. A CPU without the
  NX bit gets a warning at boot, and all its memory stays executable.
- Every CPU sets `CR0.WP`. Without it the kernel could write to read-only
  pages.
- An AP turns paging on while it runs at 0x8000, outside the image, so it
  starts on the boot tables. It then jumps into the image
  (`ap_enter_kernel` in `ap_trampoline.S`), sets `EFER.NXE` and loads the
  kernel tables. The order matters: without NXE the NX bit is reserved, and an
  entry that has it set faults on every access.
- Every page is present. There are no user pages and no per-task tables, so
  EL0-style tasks do not exist on x86-64.
- Device registers are identity-mapped too. A 64-bit PCI BAR can lie above
  the map (QEMU's firmware puts it at 768 GB when the guest has RAM above
  4 GB), so a driver takes the address from `pci_map_bar()`
  (`kernel/arch/x86_64/pci.c`), which maps the range if needed or returns NULL
  with an error line (#1564).
- `vmm_map_region()` (`kernel/arch/x86_64/vmm_x86.c`) does that mapping:
  uncached, not executable 2 MB pages, with new tables from the page
  allocator. It accepts only device or non-cacheable identity mappings. Pages
  already present keep their attributes; inside the identity map made at boot
  they are write-back, and the firmware's MTRRs decide the memory type. No TLB
  flush is needed because only entries that were not present change.
- `vmm_unmap_block()` is not supported and returns -1.

---

## References

- [`memory-map.md`](memory-map.md): physical layout and the PMM
- [`api/kernel.md`](api/kernel.md#virtual-memory-manager-vmmh): function reference
- [ADR 0007](adr/0007-cross-cpu-coherency.md): coherency between CPUs;
  [ADR 0009](adr/0009-el2-vhe.md): EL2 with VHE
- [Learn the Architecture: AArch64 Memory Model](https://documentation-service.arm.com/static/6298a839b334256d9ea8af70)
- [Learn the Architecture: AArch64 Memory Attributes](https://documentation-service.arm.com/static/63a43e333f28e5456434e18b)

---

*Last updated: 25 December 2026*
