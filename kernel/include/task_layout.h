/*
 * task_layout.h - struct task / struct cpu_context offsets used by assembly
 *
 * Single source of the byte offsets that the context-switch code
 * (kernel/arch/arm64/context.S and kernel/arch/x86_64/context.S) uses to
 * reach a task's saved registers. Both context.S files #include this
 * header, and task.h includes it too and pins every value with a
 * _Static_assert on offsetof(), so a struct change that moves a field
 * the assembly depends on fails the C build on that architecture
 * instead of corrupting registers at the first context switch.
 *
 * Only #defines live here: the header is preprocessed by the assembler,
 * which cannot parse C declarations or _Static_assert. The asserts are
 * in task.h, right after struct task.
 *
 * To change the layout: edit the struct in task.h, update the matching
 * value here, and build. A missed value is a compile error.
 */

#ifndef TASK_LAYOUT_H
#define TASK_LAYOUT_H

/* offsetof(struct task, context) on both architectures:
 *   0x00 id (4), 0x04 name[16], 0x14 state (4), 0x18 next (8). */
#define TASK_CONTEXT_OFFSET     0x20

#if defined(PLATFORM_X86_64)
/* offsetof(struct cpu_context, <field>), x86-64 */
#define CTX_RBX     0x00
#define CTX_RBP     0x08
#define CTX_R12     0x10
#define CTX_R13     0x18
#define CTX_R14     0x20
#define CTX_R15     0x28
#define CTX_RSP     0x30
#define CTX_RIP     0x38
#define CTX_RFLAGS  0x40
/* 0x48: 8-byte pad (_pad0) so the fxsave area is 16-byte aligned. */
#define CTX_FXSAVE  0x50    /* 512-byte FXSAVE area (D2 / P1-6) */

#else /* ARM64 */
/* offsetof(struct cpu_context, <field>), ARM64 */
#define CTX_X19     0x00
#define CTX_X20     0x08
#define CTX_X21     0x10
#define CTX_X22     0x18
#define CTX_X23     0x20
#define CTX_X24     0x28
#define CTX_X25     0x30
#define CTX_X26     0x38
#define CTX_X27     0x40
#define CTX_X28     0x48
#define CTX_X29     0x50
#define CTX_X30     0x58
#define CTX_SP      0x60
#define CTX_SP_EL0  0x68    /* right after CTX_SP: context.S pairs the two */
#define CTX_V0      0x70    /* v0-v31, 32 * 16 = 512 bytes */
#define CTX_FPCR    0x270
#define CTX_FPSR    0x278
#define CTX_DAIF    0x280
#define CTX_TPIDR_EL0 0x288
#define CTX_SIZE    0x290
#endif /* PLATFORM_X86_64 */

#endif /* TASK_LAYOUT_H */
