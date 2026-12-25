/*
 * test_elf.c - ELF loader regression tests
 *
 * Covers elf_validate() bounds handling against truncated/crafted headers
 * (BOOT-H2 in docs/archive/code-reviews/code-review-2026-04-12.md).
 */

#include "unity.h"
#include "../include/elf.h"
#include "../include/string.h"
#include "../include/vmm.h"
#include "../include/pmm.h"
#include "../include/task.h"
#include "../include/shell.h"
#include "../include/shell_io.h"
#include "../include/shell_session.h"
#include "test_wait.h"
#include <stdbool.h>
#include <stdint.h>

/* Build a minimally valid ELF64 header for the current target machine.
 * The header claims program-header metadata so the phdr-bounds branch is
 * exercised; the file buffer itself is provided separately by each test. */
static void fill_ehdr(Elf64_Ehdr *ehdr,
                      uint64_t e_phoff,
                      uint16_t e_phnum)
{
    /* zero then populate */
    for (size_t i = 0; i < sizeof(*ehdr); i++) {
        ((uint8_t *)ehdr)[i] = 0;
    }
    *(uint32_t *)ehdr->e_ident = ELF_MAGIC;
    ehdr->e_ident[4] = ELFCLASS64;
    ehdr->e_ident[5] = ELFDATA2LSB;
    ehdr->e_type = ET_EXEC;
#if defined(PLATFORM_X86_64)
    ehdr->e_machine = 0x3E;  /* EM_X86_64 */
#else
    ehdr->e_machine = EM_AARCH64;
#endif
    ehdr->e_version = 1;
    ehdr->e_phentsize = sizeof(Elf64_Phdr);
    ehdr->e_phoff = e_phoff;
    ehdr->e_phnum = e_phnum;
}

static void test_elf_validate_rejects_tiny_buffer(void)
{
    Elf64_Ehdr ehdr;
    fill_ehdr(&ehdr, sizeof(Elf64_Ehdr), 0);
    TEST_ASSERT_EQUAL_INT(ELF_ERR_TRUNCATED,
                          elf_validate(&ehdr, sizeof(Elf64_Ehdr) - 1));
}

static void test_elf_validate_accepts_no_phdrs(void)
{
    /* Zero program headers, phoff == sizeof(Ehdr) → always in bounds. */
    Elf64_Ehdr ehdr;
    fill_ehdr(&ehdr, sizeof(Elf64_Ehdr), 0);
    TEST_ASSERT_EQUAL_INT(ELF_OK, elf_validate(&ehdr, sizeof(Elf64_Ehdr)));
}

/* BOOT-H2 regression: e_phoff beyond buffer must be rejected. */
static void test_elf_validate_rejects_phoff_past_size(void)
{
    Elf64_Ehdr ehdr;
    fill_ehdr(&ehdr, /*e_phoff*/ 4096, /*e_phnum*/ 1);
    TEST_ASSERT_EQUAL_INT(ELF_ERR_TRUNCATED, elf_validate(&ehdr, 1024));
}

/* BOOT-H2 regression: e_phoff + e_phnum*sizeof(Phdr) past size rejected. */
static void test_elf_validate_rejects_phdr_array_truncated(void)
{
    Elf64_Ehdr ehdr;
    /* Header + one full phdr = sizeof(Ehdr) + 56. Claim 10 phdrs. */
    fill_ehdr(&ehdr, sizeof(Elf64_Ehdr), 10);
    /* Buffer only covers header + 1 phdr's worth of trailing space. */
    size_t size = sizeof(Elf64_Ehdr) + sizeof(Elf64_Phdr);
    TEST_ASSERT_EQUAL_INT(ELF_ERR_TRUNCATED, elf_validate(&ehdr, size));
}

/* BOOT-H2 regression: e_phoff near UINT64_MAX with small phnum must be
 * caught even if the 32-bit-mode addition would wrap to a small sum. */
static void test_elf_validate_rejects_overflow_phoff(void)
{
    Elf64_Ehdr ehdr;
    fill_ehdr(&ehdr, /*e_phoff*/ (uint64_t)-64, /*e_phnum*/ 2);
    TEST_ASSERT_EQUAL_INT(ELF_ERR_TRUNCATED, elf_validate(&ehdr, 4096));
}

#if !defined(PLATFORM_X86_64)
/* ===========================================================================
 * Segment-bounds overflow regressions (PR #465), on elf_load_user since the
 * kernel-mode loader is gone (#1693)
 *
 * A crafted phdr with values near UINT64_MAX could wrap `p_offset +
 * p_filesz` or `p_vaddr + p_memsz` to a small sum and pass a naive bounds
 * check. Tests below construct minimal in-memory ELF buffers exercising
 * both overflow scenarios.
 * =========================================================================== */

/* Build a minimal ELF with a valid header and N phdrs. The
 * phdr table is placed immediately after the ehdr; trailing space for
 * segment data is left out — these tests should fail in segment
 * validation before any memory is allocated. */
static void build_phdr_elf(uint8_t *buf, size_t cap, size_t *out_size,
                           const Elf64_Phdr *phdrs, uint16_t n)
{
    Elf64_Ehdr *ehdr = (Elf64_Ehdr *)buf;
    fill_ehdr(ehdr, sizeof(Elf64_Ehdr), n);
    size_t phdr_off = sizeof(Elf64_Ehdr);
    size_t total = phdr_off + (size_t)n * sizeof(Elf64_Phdr);
    TEST_ASSERT_TRUE(total <= cap);
    for (uint16_t i = 0; i < n; i++) {
        Elf64_Phdr *p = (Elf64_Phdr *)(buf + phdr_off + i * sizeof(Elf64_Phdr));
        *p = phdrs[i];
    }
    *out_size = total;
}

/* Load a one-phdr ELF into a fresh user L1; returns the loader's result. */
static int load_one_phdr(const Elf64_Phdr *phdr)
{
    uint8_t buf[sizeof(Elf64_Ehdr) + sizeof(Elf64_Phdr)];
    size_t size = 0;
    uint64_t l1_pa = 0;
    uint64_t entry = 0;

    build_phdr_elf(buf, sizeof(buf), &size, phdr, 1);
    if (size == 0 || vmm_create_user_l1(&l1_pa) != 0) {
        return ELF_ERR_NOMEM;
    }
    int rc = elf_load_user(buf, size, l1_pa, &entry);
    vmm_destroy_user_l1(l1_pa);
    return rc;
}

/* p_offset near UINT64_MAX with non-zero p_filesz must be rejected
 * even though the unsigned addition would wrap to a small sum. */
static void test_elf_load_user_rejects_p_offset_overflow(void)
{
    Elf64_Phdr phdr;
    for (size_t i = 0; i < sizeof(phdr); i++) ((uint8_t *)&phdr)[i] = 0;
    phdr.p_type = PT_LOAD;
    phdr.p_offset = (uint64_t)-32;   /* Near UINT64_MAX. */
    phdr.p_filesz = 64;              /* Wraps to ~32 if added naively. */
    phdr.p_vaddr = USER_TEXT_VA;
    phdr.p_memsz = 64;

    TEST_ASSERT_EQUAL_INT(ELF_ERR_TRUNCATED, load_one_phdr(&phdr));
}

/* p_vaddr near UINT64_MAX with non-zero p_memsz must be rejected
 * even though the unsigned addition would wrap to a small end. */
static void test_elf_load_user_rejects_p_vaddr_overflow(void)
{
    Elf64_Phdr phdr;
    for (size_t i = 0; i < sizeof(phdr); i++) ((uint8_t *)&phdr)[i] = 0;
    phdr.p_type = PT_LOAD;
    phdr.p_offset = sizeof(Elf64_Ehdr) + sizeof(Elf64_Phdr);
    phdr.p_filesz = 0;               /* Skip the file-bounds check. */
    phdr.p_vaddr = (uint64_t)-32;    /* Near UINT64_MAX. */
    phdr.p_memsz = 64;               /* Wraps to ~32 if added naively. */

    TEST_ASSERT_EQUAL_INT(ELF_ERR_TRUNCATED, load_one_phdr(&phdr));
}

/* Embedded EL0 hello ELF (kernel/src/user_hello_embed.S). The build
 * system always supplies this on ARM64 platforms — used both as a
 * runtime artefact (`run hello`, `userelf`) and as a ready-made
 * fixture for the elf_load_user / task_create_user_elf tests. */
extern const uint8_t user_hello_elf_start[];
extern const uint8_t user_hello_elf_end[];

static void test_elf_load_user_loads_embedded_blob(void)
{
    size_t blob_len = (size_t)(user_hello_elf_end - user_hello_elf_start);
    uint64_t l1_pa = 0;
    TEST_ASSERT_EQUAL_INT(0, vmm_create_user_l1(&l1_pa));
    TEST_ASSERT_NOT_EQUAL(0, l1_pa);

    uint64_t entry = 0;
    int rc = elf_load_user(user_hello_elf_start, blob_len, l1_pa, &entry);
    TEST_ASSERT_EQUAL_INT(ELF_OK, rc);
    /* Entry must be inside the loaded ELF window. */
    TEST_ASSERT_TRUE(entry >= USER_TEXT_VA);
    TEST_ASSERT_TRUE(entry < USER_ELF_STACK_PAGE_VA);

    vmm_destroy_user_l1(l1_pa);
}

static void test_elf_load_user_pmm_neutral(void)
{
    struct pmm_stats before, after;
    pmm_get_stats(&before);

    size_t blob_len = (size_t)(user_hello_elf_end - user_hello_elf_start);
    uint64_t l1_pa = 0;
    TEST_ASSERT_EQUAL_INT(0, vmm_create_user_l1(&l1_pa));

    uint64_t entry = 0;
    int rc = elf_load_user(user_hello_elf_start, blob_len, l1_pa, &entry);
    TEST_ASSERT_EQUAL_INT(ELF_OK, rc);

    /* vmm_destroy_user_l1 walks user-region L3 leaves and frees every
     * PMM_OWNED page back to PMM. After the round trip, free pages
     * must be at least where they started — net-neutral or better. */
    vmm_destroy_user_l1(l1_pa);

    pmm_get_stats(&after);
    TEST_ASSERT_MESSAGE(after.free_pages >= before.free_pages,
                        "elf_load_user + destroy leaked pages");
}

static void test_elf_load_user_rejects_garbage(void)
{
    uint64_t l1_pa = 0;
    TEST_ASSERT_EQUAL_INT(0, vmm_create_user_l1(&l1_pa));

    uint8_t buf[64];
    memset(buf, 0, sizeof(buf));

    uint64_t entry = 0;
    int rc = elf_load_user(buf, sizeof(buf), l1_pa, &entry);
    TEST_ASSERT_NOT_EQUAL(ELF_OK, rc);

    vmm_destroy_user_l1(l1_pa);
}

static void test_elf_load_user_rejects_null_args(void)
{
    uint64_t entry = 0;
    /* NULL blob */
    TEST_ASSERT_EQUAL_INT(ELF_ERR_INVALID,
                          elf_load_user(NULL, 1, 0x1000, &entry));
    /* NULL entry_out */
    size_t blob_len = (size_t)(user_hello_elf_end - user_hello_elf_start);
    TEST_ASSERT_EQUAL_INT(ELF_ERR_INVALID,
                          elf_load_user(user_hello_elf_start, blob_len,
                                        0x1000, NULL));
    /* Zero L1 PA */
    TEST_ASSERT_EQUAL_INT(ELF_ERR_INVALID,
                          elf_load_user(user_hello_elf_start, blob_len,
                                        0, &entry));
}

static void test_task_create_user_elf_populates_task(void)
{
    size_t blob_len = (size_t)(user_hello_elf_end - user_hello_elf_start);
    struct task *t = task_create_user_elf("elf_t",
                                          user_hello_elf_start, blob_len, 4);
    TEST_ASSERT_NOT_NULL(t);
    TEST_ASSERT_EQUAL_INT(1, t->is_user);
    TEST_ASSERT_NOT_EQUAL(0, t->user_l1_pa);
    TEST_ASSERT_EQUAL_UINT64(USER_ELF_STACK_TOP, t->user_stack_top);
    TEST_ASSERT_EQUAL_UINT64(USER_MMAP_VA_START, t->user_va_next);
    /* Entry must lie in the user code range we loaded into. */
    uint64_t entry = (uint64_t)(uintptr_t)t->user_entry;
    TEST_ASSERT_TRUE(entry >= USER_TEXT_VA);
    TEST_ASSERT_TRUE(entry < USER_ELF_STACK_PAGE_VA);

    /* Tear down without ever scheduling. task_destroy frees the L1
     * (which reclaims every PMM_OWNED leaf the loader installed) and
     * the stack page. */
    t->state = TASK_TERMINATED;
    task_destroy(t);
}
#endif /* !PLATFORM_X86_64 */

/* Console output of one shell command, kept for the `run` tests. */
static char run_out[1024];
static size_t run_out_len;

static void run_out_write(struct shell_io *io, const char *buf, size_t len)
{
    (void)io;
    for (size_t i = 0; i < len && run_out_len + 1 < sizeof(run_out); i++) {
        run_out[run_out_len++] = buf[i];
    }
    run_out[run_out_len] = '\0';
}

static void run_out_flush(struct shell_io *io)
{
    (void)io;
}

static bool run_out_is_open(struct shell_io *io)
{
    (void)io;
    return true;
}

#define RUN_NO_SESSION (-1000)   /* run_captured: no session free */

/* Run one command in a session that writes to run_out. */
static int run_captured(const char *cmdline)
{
    struct task *self = task_current();
    struct shell_session *s = shell_session_alloc();
    struct shell_io io;

    if (!s) {
        return RUN_NO_SESSION;
    }
    memset(&io, 0, sizeof(io));
    io.write = run_out_write;
    io.flush = run_out_flush;
    io.is_open = run_out_is_open;
    s->io = &io;
    run_out_len = 0;
    run_out[0] = '\0';

    shell_session_bind(self, s);
    int rc = shell_execute(cmdline);
    shell_session_unbind(self);
    s->io = NULL;
    shell_session_free(s);
    return rc;
}

#if !defined(PLATFORM_X86_64)
/* The task id `run` printed as "(task N)", or 0. */
static uint32_t run_out_task_id(void)
{
    const char *p = strstr(run_out, "(task ");
    uint32_t id = 0;

    if (p) {
        for (p += strlen("(task "); *p >= '0' && *p <= '9'; p++) {
            id = id * 10u + (uint32_t)(*p - '0');
        }
    }
    return id;
}

#if defined(ENABLE_BOOT_TESTS)
/* exceptions.c, boot tests only: the task that made the last EL0 syscall. */
extern uint32_t el0_syscall_daif_task_for_test;

static bool run_task_gone(void *ctx)
{
    const struct task *t = task_get(*(const uint32_t *)ctx);

    return t == NULL || t->state == TASK_TERMINATED;
}

/* #1693: `run` starts its program at EL0. SYS_EXIT is hello's last act, so
 * the last system call that came from EL0 has to be the program's. */
static void test_shell_run_starts_program_in_user_mode(void)
{
    __atomic_store_n(&el0_syscall_daif_task_for_test, 0u, __ATOMIC_RELEASE);

    TEST_ASSERT_TRUE_MESSAGE(run_captured("run hello") == 0, run_out);
    uint32_t id = run_out_task_id();
    TEST_ASSERT_TRUE_MESSAGE(id != 0, run_out);
    TEST_ASSERT_TRUE_MESSAGE(test_wait_until("run hello exits", run_task_gone,
                                             &id, TEST_WAIT_S(5)) >= 0,
                             "the program did not exit");
    TEST_ASSERT_EQUAL_UINT32(id, __atomic_load_n(&el0_syscall_daif_task_for_test,
                                                 __ATOMIC_ACQUIRE));
}
#endif /* ENABLE_BOOT_TESTS */

/* An EL0 program gets no argv, so arguments are refused, not dropped. */
static void test_shell_run_refuses_arguments(void)
{
    TEST_ASSERT_TRUE_MESSAGE(run_captured("run hello one") == -1, run_out);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(run_out, "take no arguments"), run_out);
    TEST_ASSERT_EQUAL_UINT32(0, run_out_task_id());
}

/* "test" was the program that ran in kernel mode until #1693. */
static void test_shell_run_refuses_unknown_program(void)
{
    TEST_ASSERT_TRUE_MESSAGE(run_captured("run test") == -1, run_out);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(run_out, "Unknown program: test"), run_out);
}

static void test_shell_run_lists_programs(void)
{
    TEST_ASSERT_EQUAL_INT(0, run_captured("run"));
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(run_out, "hello"), run_out);
}
#else
/* x86-64 has no user mode, and `run` has no kernel-mode fallback (#1693). */
static void test_shell_run_needs_user_mode(void)
{
    TEST_ASSERT_TRUE_MESSAGE(run_captured("run hello") == -1, run_out);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(run_out, "no user mode"), run_out);
}
#endif

int test_suite_elf(void)
{
    UnityBegin("ELF Loader Tests");

    RUN_TEST(test_elf_validate_rejects_tiny_buffer);
    RUN_TEST(test_elf_validate_accepts_no_phdrs);
    RUN_TEST(test_elf_validate_rejects_phoff_past_size);
    RUN_TEST(test_elf_validate_rejects_phdr_array_truncated);
    RUN_TEST(test_elf_validate_rejects_overflow_phoff);

#if !defined(PLATFORM_X86_64)
    /* PR-465 segment-bounds overflow regressions. */
    RUN_TEST(test_elf_load_user_rejects_p_offset_overflow);
    RUN_TEST(test_elf_load_user_rejects_p_vaddr_overflow);

    /* EL0 ELF loader. */
    RUN_TEST(test_elf_load_user_loads_embedded_blob);
    RUN_TEST(test_elf_load_user_pmm_neutral);
    RUN_TEST(test_elf_load_user_rejects_garbage);
    RUN_TEST(test_elf_load_user_rejects_null_args);
    RUN_TEST(test_task_create_user_elf_populates_task);

    /* The `run` command (#1693). */
#if defined(ENABLE_BOOT_TESTS)
    RUN_TEST(test_shell_run_starts_program_in_user_mode);
#endif
    RUN_TEST(test_shell_run_refuses_arguments);
    RUN_TEST(test_shell_run_refuses_unknown_program);
    RUN_TEST(test_shell_run_lists_programs);
#else
    RUN_TEST(test_shell_run_needs_user_mode);
#endif

    return UnityEnd();
}
