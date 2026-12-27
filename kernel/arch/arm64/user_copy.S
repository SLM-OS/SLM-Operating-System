/*
 * user_copy.S - unprivileged copies between kernel and user memory
 * (ADR 0019 section 3.2, #1673). The C side is kernel/src/uaccess.c.
 *
 * Every access to user memory here is LDTR, LDTRB, STTR or STTRB. They are
 * checked with EL0's permissions when executed at EL1, and at EL2 when
 * HCR_EL2.{E2H,TGE} is {1,1} (Arm ARM C3.2.7), so they work unchanged on QEMU
 * (EL1) and on the Pi 5 and the Jetson (EL2 with VHE). PSTATE.PAN does not
 * apply to them. An ordinary load or store of the same address would fault,
 * because the kernel runs with PAN set.
 *
 * A fault in one of them is expected: the address may be unmapped, or
 * read-only for a store. Each such instruction has an entry in
 * user_copy_extable, a pair (address of the instruction, address to resume
 * at). user_copy_fixup() looks the faulting PC up there; no other instruction
 * in the kernel is forgiven a fault.
 *
 * The callers have checked the range against the user window and masked the
 * address (uaccess.c). These routines use caller-saved registers only and no
 * stack.
 */

    .pushsection .rodata.uaccess_extable, "a"
    .balign 8
    .global user_copy_extable
user_copy_extable:
    .popsection

/* One instruction that may fault, and where to continue if it does. */
.macro USER fixup:req, insn:vararg
9990:
    \insn
    .pushsection .rodata.uaccess_extable, "a"
    .quad   9990b, \fixup
    .popsection
.endm

    .section .text

/*
 * int __user_copy_in(void *dst, uint64_t usrc, size_t len)
 * 0 when all of it was copied, 1 after a fault.
 */
    .global __user_copy_in
    .type __user_copy_in, %function
__user_copy_in:
    cmp     x2, #32
    b.lo    2f
1:  USER .Lcopy_fault, ldtr x3, [x1]
    USER .Lcopy_fault, ldtr x4, [x1, #8]
    USER .Lcopy_fault, ldtr x5, [x1, #16]
    USER .Lcopy_fault, ldtr x6, [x1, #24]
    stp     x3, x4, [x0]
    stp     x5, x6, [x0, #16]
    add     x0, x0, #32
    add     x1, x1, #32
    sub     x2, x2, #32
    cmp     x2, #32
    b.hs    1b
2:  cmp     x2, #8
    b.lo    4f
3:  USER .Lcopy_fault, ldtr x3, [x1]
    str     x3, [x0], #8
    add     x1, x1, #8
    sub     x2, x2, #8
    cmp     x2, #8
    b.hs    3b
4:  cbz     x2, 6f
5:  USER .Lcopy_fault, ldtrb w3, [x1]
    strb    w3, [x0], #1
    add     x1, x1, #1
    subs    x2, x2, #1
    b.ne    5b
6:  mov     x0, #0
    ret
    .size __user_copy_in, . - __user_copy_in

/*
 * int __user_copy_out(uint64_t udst, const void *src, size_t len)
 * 0 when all of it was copied, 1 after a fault.
 */
    .global __user_copy_out
    .type __user_copy_out, %function
__user_copy_out:
    cmp     x2, #32
    b.lo    2f
1:  ldp     x3, x4, [x1]
    ldp     x5, x6, [x1, #16]
    USER .Lcopy_fault, sttr x3, [x0]
    USER .Lcopy_fault, sttr x4, [x0, #8]
    USER .Lcopy_fault, sttr x5, [x0, #16]
    USER .Lcopy_fault, sttr x6, [x0, #24]
    add     x0, x0, #32
    add     x1, x1, #32
    sub     x2, x2, #32
    cmp     x2, #32
    b.hs    1b
2:  cmp     x2, #8
    b.lo    4f
3:  ldr     x3, [x1], #8
    USER .Lcopy_fault, sttr x3, [x0]
    add     x0, x0, #8
    sub     x2, x2, #8
    cmp     x2, #8
    b.hs    3b
4:  cbz     x2, 6f
5:  ldrb    w3, [x1], #1
    USER .Lcopy_fault, sttrb w3, [x0]
    add     x0, x0, #1
    subs    x2, x2, #1
    b.ne    5b
6:  mov     x0, #0
    ret
    .size __user_copy_out, . - __user_copy_out

.Lcopy_fault:
    mov     x0, #1
    ret

/*
 * long __user_strncpy_in(char *dst, uint64_t usrc, size_t max)
 * Copies bytes up to and including a NUL, at most max. Returns the length
 * without the NUL, -1 after a fault, -2 if max bytes held no NUL. The caller
 * has checked that the first byte is inside the user window and that max
 * bytes from there do not leave it.
 */
    .global __user_strncpy_in
    .type __user_strncpy_in, %function
__user_strncpy_in:
    mov     x4, x0                  /* LDTRB has no register offset */
1:  cbz     x2, 3f
    USER .Lstr_fault, ldtrb w3, [x1]
    strb    w3, [x0], #1
    add     x1, x1, #1
    sub     x2, x2, #1
    cbnz    w3, 1b
    sub     x0, x0, x4
    sub     x0, x0, #1              /* without the NUL */
    ret
3:  mov     x0, #-2
    ret
.Lstr_fault:
    mov     x0, #-1
    ret
    .size __user_strncpy_in, . - __user_strncpy_in

#if defined(ENABLE_BOOT_TESTS)
/*
 * int user_direct_read_for_test(const void *usrc)
 * Boot-test kernels only: the load a handler must not use. It is in the
 * table so that the fault PAN raises ends the test's call with -1 instead of
 * halting the kernel. Returns the byte if the load is allowed.
 */
    .global user_direct_read_for_test
    .type user_direct_read_for_test, %function
user_direct_read_for_test:
    USER .Ldirect_fault, ldrb w0, [x0]
    ret
.Ldirect_fault:
    mov     w0, #-1
    ret
    .size user_direct_read_for_test, . - user_direct_read_for_test
#endif

    .pushsection .rodata.uaccess_extable, "a"
    .global user_copy_extable_end
user_copy_extable_end:
    .popsection
