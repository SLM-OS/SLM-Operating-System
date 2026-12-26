/*
 * panic.c - Kernel panic handler for SLM-OS
 */

#include "uart.h"
#include "debug.h"
#include "task.h"
#include "smp.h"
#include "slot_trace.h"
#include "fault_dump.h"
#include "platform.h"     /* RAM_BASE / RAM_SIZE for stack-dump bounds */
#include <stdint.h>
#include <stdarg.h>

#if defined(PLATFORM_X86_64)
/*
 * x86-64 register dump for panic diagnostics.
 */
static void dump_registers(void)
{
    uint64_t rsp, cr2;
    __asm__ volatile("mov %%rsp, %0" : "=r"(rsp));
    __asm__ volatile("mov %%cr2, %0" : "=r"(cr2));

    struct task *current = task_current();
    uint32_t task_id = current ? current->id : 0xFFFFFFFF;
    const char *task_name = current ? current->name : "<none>";

    uart_puts_unlocked("Task Context:\n");
    uart_printf_unlocked("  Task ID:   %lu\n", task_id);
    uart_printf_unlocked("  Task Name: %s\n", task_name);
    uart_printf_unlocked("  CPU:       0\n");

    uart_puts_unlocked("\nRegister Dump:\n");
    uart_printf_unlocked("  RSP:  0x%lx\n", rsp);
    uart_printf_unlocked("  CR2:  0x%lx  (page fault address)\n", cr2);
}

#else /* ARM64 */
#include "el_regs.h"
/*
 * Read ARM64 system registers for exception debugging. ESR_EL1 and
 * FAR_EL1 are VHE-redirected (silently target *_EL2 when E2H=1), but
 * ELR/SPSR are not — those use KERN_ELR_NAME / KERN_SPSR_NAME from
 * el_regs.h to read the live exception state at the EL the kernel
 * is actually running on.
 */
static inline uint64_t read_esr_el1(void)
{
    uint64_t val;
    __asm__ volatile("mrs %0, esr_el1" : "=r"(val));
    return val;
}

static inline uint64_t read_elr_el1(void)
{
    uint64_t val;
    __asm__ volatile("mrs %0, " KERN_ELR_NAME : "=r"(val));
    return val;
}

static inline uint64_t read_far_el1(void)
{
    uint64_t val;
    __asm__ volatile("mrs %0, far_el1" : "=r"(val));
    return val;
}

static inline uint64_t read_spsr_el1(void)
{
    uint64_t val;
    __asm__ volatile("mrs %0, " KERN_SPSR_NAME : "=r"(val));
    return val;
}

static inline uint64_t read_sp(void)
{
    uint64_t val;
    __asm__ volatile("mov %0, sp" : "=r"(val));
    return val;
}

/*
 * Decode ESR_EL1 exception class for human-readable output.
 */
static const char *decode_exception_class(uint32_t ec)
{
    switch (ec) {
    case 0x00: return "Unknown reason";
    case 0x01: return "Trapped WFI/WFE";
    case 0x0E: return "Illegal execution state";
    case 0x15: return "SVC instruction (AArch64)";
    case 0x18: return "Trapped MSR/MRS (AArch64)";
    case 0x20: return "Instruction Abort (lower EL)";
    case 0x21: return "Instruction Abort (same EL)";
    case 0x22: return "PC alignment fault";
    case 0x24: return "Data Abort (lower EL)";
    case 0x25: return "Data Abort (same EL)";
    case 0x26: return "SP alignment fault";
    case 0x2C: return "Trapped FP exception";
    case 0x2F: return "SError interrupt";
    case 0x30: return "Breakpoint (lower EL)";
    case 0x31: return "Breakpoint (same EL)";
    case 0x32: return "Software Step (lower EL)";
    case 0x33: return "Software Step (same EL)";
    case 0x34: return "Watchpoint (lower EL)";
    case 0x35: return "Watchpoint (same EL)";
    case 0x3C: return "BRK instruction (AArch64)";
    default:   return "Reserved/Unknown";
    }
}

/*
 * Dump system registers and task context useful for debugging.
 */
static void dump_registers(void)
{
    uint64_t esr = read_esr_el1();
    uint64_t elr = read_elr_el1();
    uint64_t far = read_far_el1();
    uint64_t spsr = read_spsr_el1();
    uint64_t sp = read_sp();

    /* Extract exception class from ESR (bits 31:26) */
    uint32_t ec = (esr >> 26) & 0x3F;

    /* Get current task info */
    struct task *current = task_current();
    uint32_t task_id = current ? current->id : 0xFFFFFFFF;
    const char *task_name = current ? current->name : "<none>";
    uint32_t current_cpu = cpu_id();

    uart_puts_unlocked("Task Context:\n");
    uart_printf_unlocked("  Task ID:   %lu\n", task_id);
    uart_printf_unlocked("  Task Name: %s\n", task_name);
    uart_printf_unlocked("  CPU:       %lu\n", current_cpu);

    uart_puts_unlocked("\nRegister Dump:\n");
    uart_printf_unlocked("  SP:       0x%lx\n", sp);
    uart_printf_unlocked("  ELR_EL1:  0x%lx  (return address)\n", elr);
    uart_printf_unlocked("  SPSR_EL1: 0x%lx\n", spsr);
    uart_printf_unlocked("  ESR_EL1:  0x%lx\n", esr);
    uart_printf_unlocked("  EC:       0x%x (%s)\n", ec, decode_exception_class(ec));
    uart_printf_unlocked("  FAR_EL1:  0x%lx  (fault address)\n", far);
}
#endif /* PLATFORM_X86_64 */

/* panic() was called by a dump that is being printed (an ASSERT in a helper,
 * say). `caller` is where; the other values are the last exception's. */
static void __attribute__((noreturn)) nested_panic(uint64_t caller)
{
#if defined(PLATFORM_X86_64)
    uint64_t cr2;
    __asm__ volatile("mov %%cr2, %0" : "=r"(cr2));
    /* No vector: this was a call. 0xff is none of the CPU's exceptions. */
    fault_dump_nested_halt("panic() call (vector 255, RIP = caller)", caller, 0xff, cr2);
#else
    fault_dump_nested_halt("panic() call (ELR = caller, ESR/FAR = last exception)",
                           caller, read_esr_el1(), read_far_el1());
#endif
}

/* Mask interrupts and take this CPU out of placement. */
static void panic_enter(void)
{
    /* Disable interrupts to prevent further issues */
#if defined(PLATFORM_X86_64)
    __asm__ volatile("cli");
#else
    __asm__ volatile("msr daifset, #0xF");
#endif

    /* Only this CPU halts below; the others keep running. Take it out of
     * placement (#1692). CPU 0 is left out as in handle_page_fault(). */
    if (cpu_id() != 0) {
        smp_set_cpu_online(cpu_id(), false);
    }
}

static void panic_dump_and_halt(const char *fmt, va_list args)
    __attribute__((noreturn));

/*
 * Panic - halt the system with an error message.
 *
 * Prints a panic message and register dump to UART, then halts.
 */
void panic(const char *fmt, ...)
{
    panic_enter();

    /* One dump at a time, every line tagged with this CPU (fault_dump.h). */
    if (fault_dump_begin() == FAULT_DUMP_NESTED) {
        nested_panic((uint64_t)(uintptr_t)__builtin_return_address(0));
    }

    va_list args;
    va_start(args, fmt);
    panic_dump_and_halt(fmt, args);
}

/* For a handler whose dump is already open (debug.h). */
void panic_in_dump(const char *fmt, ...)
{
    panic_enter();

    va_list args;
    va_start(args, fmt);
    panic_dump_and_halt(fmt, args);
}

static void panic_dump_and_halt(const char *fmt, va_list args)
{
    uart_puts_unlocked("\n\n");
    uart_puts_unlocked("*********************************\n");
    uart_puts_unlocked("***      KERNEL PANIC         ***\n");
    uart_puts_unlocked("*********************************\n\n");

    uart_vprintf(fmt, args);  /* vprintf is already unlocked */

    uart_puts_unlocked("\n\n");
    dump_registers();

#if defined(CONFIG_SLOT_TRACE)
    /* #1213 slot trace: a panic is a first fault too. */
    slot_trace_dump("panic", 0, 0, 0);
#endif

    /* #601 Bug B diagnostic: dump task stack canary state + the
     * stack contents around the current SP. If any task's canary
     * is broken, the offset + corrupted bytes get logged. Even if
     * canaries are intact, the SP-region dump shows what's living
     * on the stack at the moment of the panic — a corrupt return
     * address there will be visible alongside its surrounding
     * stack-frame context.
     *
     * x86-64 panics can use the QEMU monitor / GDB stub for stack
     * inspection (and the page-fault handler dumps CR2/RSP), so the
     * stack-content dump below is ARM64-only — adding it on x86-64
     * is straightforward (`mov %%rsp, %0`) but hasn't been needed
     * yet. */
    {
        uart_puts_unlocked("\nStack canary check:\n");
        int broken = task_canary_check_all_unlocked();
        if (broken == 0) {
            uart_puts_unlocked("  All task canaries intact.\n");
        }

        /* Stack dump near SP. On AArch64 we can read SP via mrs
         * then dump 256 bytes (32 quadwords) around it. Stack grows
         * down, so dump from SP-64 to SP+192 to capture the
         * immediately-active frames + a bit below for canary visibility.
         *
         * Address-range guard: a severely corrupted SP (the bug class
         * this dump exists to diagnose) could land outside known RAM,
         * and dereferencing such a pointer would re-fault inside the
         * panic handler — turning a debuggable panic into a hang or
         * recursive panic. Bound the dump window to [RAM_BASE,
         * RAM_BASE + RAM_SIZE) and skip the dump if the start falls
         * outside. We accept slightly truncating the high end if the
         * range straddles RAM_BASE+RAM_SIZE. */
#if !defined(PLATFORM_X86_64)
        {
            uint64_t sp;
            __asm__ volatile("mov %0, sp" : "=r"(sp));
            uint64_t start = (sp - 64) & ~0x7ULL;
            uint64_t end_excl = start + 32 * 8;
            const uint64_t ram_lo = (uint64_t)RAM_BASE;
            const uint64_t ram_hi = ram_lo + (uint64_t)RAM_SIZE;
            if (start < ram_lo || start >= ram_hi) {
                uart_printf_unlocked(
                    "\nStack dump around SP=0x%lx skipped — outside "
                    "RAM window [0x%lx..0x%lx); SP likely corrupted.\n",
                    (unsigned long)sp,
                    (unsigned long)ram_lo,
                    (unsigned long)ram_hi);
            } else {
                /* Clamp end to RAM_HI so we never read past mapped DRAM. */
                if (end_excl > ram_hi) end_excl = ram_hi;
                uart_printf_unlocked("\nStack dump around SP=0x%lx:\n", sp);
                const uint64_t *p = (const uint64_t *)(uintptr_t)start;
                uint64_t rows = (end_excl - start) / 8u;
                for (uint64_t row = 0; row < rows; row++) {
                    uint64_t addr = start + row * 8;
                    uint64_t v = p[row];
                    /* ASCII view of the 8 bytes for spotting strings. */
                    char ascii[9];
                    for (int j = 0; j < 8; j++) {
                        uint8_t b = (uint8_t)(v >> (j * 8));
                        ascii[j] = (b >= 0x20 && b < 0x7F) ? (char)b : '.';
                    }
                    ascii[8] = '\0';
                    uart_printf_unlocked("  0x%lx: 0x%016lx  \"%s\"%s\n",
                                         (unsigned long)addr,
                                         (unsigned long)v, ascii,
                                         (addr == sp) ? "  <- SP" : "");
                }
            }
        }
#endif
    }

    uart_puts_unlocked("\nSystem halted.\n");
    fault_dump_end();

    /* Infinite loop - system is dead */
    while (1) {
#if defined(PLATFORM_X86_64)
        __asm__ volatile("hlt");
#else
        __asm__ volatile("wfi");
#endif
    }
}
