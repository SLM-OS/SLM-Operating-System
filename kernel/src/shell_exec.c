/*
 * shell_exec.c - ELF execution commands for SLM-OS shell
 *
 * Commands: elftest, run, kill
 * Includes the table of built-in programs that `run` starts.
 */

#include "shell.h"
#include "shell_internal.h"
#include "uart.h"
#include "elf.h"
#include "task.h"
#include "kill_defer.h"
#include "sched.h"
#include "string.h"
#include <stdint.h>
#include <stddef.h>

#if !defined(PLATFORM_X86_64)
/* ============================================================================
 * Built-in programs
 *
 * ELF files embedded in the kernel image. `run` lists them, `run <name>`
 * starts one in user mode (EL0).
 * ============================================================================ */

typedef struct {
    const char *name;           /* Program name */
    const char *description;    /* Short description */
    const uint8_t *start;       /* First byte of the ELF file */
    const uint8_t *end;         /* One past its last byte */
} elf_program_t;

/* user/hello, embedded by user_hello_embed.S. */
extern const uint8_t user_hello_elf_start[];
extern const uint8_t user_hello_elf_end[];

static const elf_program_t elf_programs[] = {
    {"hello", "Print one line from user mode and exit",
     user_hello_elf_start, user_hello_elf_end},
};

#define NUM_ELF_PROGRAMS (sizeof(elf_programs) / sizeof(elf_programs[0]))

/*
 * Find an ELF program by name.
 */
static const elf_program_t *find_elf_program(const char *name)
{
    for (size_t i = 0; i < NUM_ELF_PROGRAMS; i++) {
        if (strcmp(name, elf_programs[i].name) == 0) {
            return &elf_programs[i];
        }
    }
    return NULL;
}
#endif /* !PLATFORM_X86_64 */

/*
 * elftest - Test ELF loader with a minimal handcrafted ELF
 */
int cmd_elftest(int argc, char *argv[])
{
    (void)argc;
    (void)argv;

    shell_puts("ELF Loader Test:\r\n\r\n");

    /* Test 1: Invalid data (not an ELF) */
    shell_puts("  Test 1: Invalid data... ");
    uint8_t not_elf[] = "This is not an ELF file";
    int ret = elf_validate(not_elf, sizeof(not_elf));
    if (ret == ELF_ERR_INVALID) {
        shell_puts("PASS (correctly rejected)\r\n");
    } else {
        shell_printf("FAIL (expected ELF_ERR_INVALID, got %d)\r\n", ret);
    }

    /* Test 2: Truncated file */
    shell_puts("  Test 2: Truncated file... ");
    uint8_t truncated[] = {0x7f, 'E', 'L', 'F'};
    ret = elf_validate(truncated, sizeof(truncated));
    if (ret == ELF_ERR_TRUNCATED) {
        shell_puts("PASS (correctly rejected)\r\n");
    } else {
        shell_printf("FAIL (expected ELF_ERR_TRUNCATED, got %d)\r\n", ret);
    }

    /* Test 3: Minimal valid ELF64 header (wrong arch) */
    shell_puts("  Test 3: Wrong architecture... ");
    uint8_t wrong_arch[64] = {0};
    wrong_arch[0] = 0x7f; wrong_arch[1] = 'E'; wrong_arch[2] = 'L'; wrong_arch[3] = 'F';
    wrong_arch[4] = 2;    /* ELFCLASS64 */
    wrong_arch[5] = 1;    /* ELFDATA2LSB */
    wrong_arch[6] = 1;    /* EV_CURRENT */
    /* e_type at offset 16 */
    wrong_arch[16] = 2;   /* ET_EXEC */
    /* e_machine at offset 18 - x86_64 */
    wrong_arch[18] = 0x3E;
    ret = elf_validate(wrong_arch, sizeof(wrong_arch));
    if (ret == ELF_ERR_ARCH) {
        shell_puts("PASS (correctly rejected)\r\n");
    } else {
        shell_printf("FAIL (expected ELF_ERR_ARCH, got %d)\r\n", ret);
    }

    /* Test 4: Minimal valid ARM64 ELF header */
    shell_puts("  Test 4: Valid ARM64 header... ");
    uint8_t valid_header[64] = {0};
    valid_header[0] = 0x7f; valid_header[1] = 'E'; valid_header[2] = 'L'; valid_header[3] = 'F';
    valid_header[4] = 2;    /* ELFCLASS64 */
    valid_header[5] = 1;    /* ELFDATA2LSB */
    valid_header[6] = 1;    /* EV_CURRENT */
    /* e_type at offset 16 */
    valid_header[16] = 2;   /* ET_EXEC */
    /* e_machine at offset 18 - AARCH64 */
    valid_header[18] = 183; /* EM_AARCH64 */
    /* e_phentsize at offset 54 */
    valid_header[54] = 56;  /* sizeof(Elf64_Phdr) */
    /* e_phnum at offset 56 = 0, so no segments to validate */
    ret = elf_validate(valid_header, sizeof(valid_header));
    if (ret == ELF_OK) {
        shell_puts("PASS (accepted)\r\n");
    } else {
        shell_printf("FAIL (expected ELF_OK, got %d: %s)\r\n", ret, elf_strerror(ret));
    }

    shell_puts("\r\nELF loader validation tests complete.\r\n");
    shell_puts("Note: Full load tests require an actual ELF binary.\r\n");

    return 0;
}

/*
 * run [<name>] - List the built-in programs, or start one in user mode
 */
#if defined(PLATFORM_X86_64)
int cmd_run(int argc, char *argv[])
{
    (void)argc;
    (void)argv;
    shell_puts("run: programs run in user mode, and x86-64 has no user mode yet\r\n");
    return -1;
}
#else
int cmd_run(int argc, char *argv[])
{
    /* No arguments: list available programs */
    if (argc < 2) {
        shell_puts("Available programs:\r\n\r\n");
        for (size_t i = 0; i < NUM_ELF_PROGRAMS; i++) {
            shell_printf("  %-12s %s\r\n",
                        elf_programs[i].name,
                        elf_programs[i].description);
        }
        shell_puts("\r\nUsage: run <name>\r\n");
        return 0;
    }

    /* Find the program by name */
    const elf_program_t *prog = find_elf_program(argv[1]);
    if (!prog) {
        shell_printf("Unknown program: %s\r\n", argv[1]);
        shell_puts("Use 'run' to list available programs.\r\n");
        return -1;
    }

    /* A user task starts without argv, so say so instead of dropping them. */
    if (argc > 2) {
        shell_puts("run: programs take no arguments\r\n");
        return -1;
    }

    struct task *task = task_create_user_elf(prog->name, prog->start,
                                             (size_t)(prog->end - prog->start),
                                             TASK_PRIORITY_DEFAULT);
    if (!task) {
        shell_printf("run: could not start '%s'\r\n", prog->name);
        return -1;
    }

    /* Before it is queued: from then on the task may exit and be freed. */
    shell_printf("Starting '%s' in user mode (task %u)\r\n",
                 prog->name, task->id);

    /* Runs on the CPU that copied its code in, like the other EL0 commands:
     * the loader does not sync the instruction caches (#736). */
    task_set_affinity(task, cpu_id());
    scheduler_add_task(task);
    return 0;
}
#endif /* PLATFORM_X86_64 */

/* The longest wait `kill` takes for a task in an SLM prompt. */
#define KILL_WAIT_MAX_MS 600000u

/*
 * kill <pid> [wait-ms] - Terminate a task by ID
 */
int cmd_kill(int argc, char *argv[])
{
    if (argc < 2) {
        shell_puts("Usage: kill <pid> [wait-ms]\r\n");
        shell_puts("  Terminates a task by its process ID.\r\n");
        shell_puts("  Use 'tasks' to see running task IDs.\r\n");
        return -1;
    }

    uint32_t pid;
    if (shell_parse_uint(argv[1], &pid) != 0) {
        shell_printf("Invalid PID: %s\r\n", argv[1]);
        return -1;
    }
    uint32_t wait_ms = 0;       /* KILL_DEFER_WAIT_MS */
    if (argc > 2 && (shell_parse_uint(argv[2], &wait_ms) != 0 || wait_ms == 0u ||
                     wait_ms > KILL_WAIT_MAX_MS)) {
        shell_printf("Invalid wait: %s (1 to %u ms)\r\n", argv[2], KILL_WAIT_MAX_MS);
        return -1;
    }

    /* Find the task */
    struct task *target = task_get(pid);
    if (!target) {
        shell_printf("No task with PID %lu\r\n", (unsigned long)pid);
        return -1;
    }
    /* Pins this occupant of the slot for task_kill (#1147). */
    uint32_t target_gen = target->generation;

    /* Don't allow killing the current task (shell) */
    struct task *current = task_current();
    if (target == current) {
        shell_puts("Cannot kill the current task (shell)\r\n");
        return -1;
    }

    /* Don't allow killing idle tasks. Use the O(1) flag-bit predicate
     * `is_idle_task()` (Linux PF_IDLE pattern) — replaces a previous
     * name-based check which could be defeated by a user-renamed task
     * happening to start with `idle_` and would miss any future idle
     * with a different naming convention. */
    if (is_idle_task(target)) {
        shell_puts("Cannot kill idle tasks\r\n");
        return -1;
    }

    /* Check if already terminated */
    if (target->state == TASK_TERMINATED) {
        shell_printf("Task %lu is already terminated\r\n", (unsigned long)pid);
        return 0;
    }

    shell_printf("Killing task '%s' (pid=%lu)...\r\n", target->name, (unsigned long)pid);

    /* task_kill (#1147) takes the task out of whatever it waits in (pi_mutex
     * wait queue, sleep queue, message-queue wait list) or off its run queue
     * under that structure's lock before it marks it TERMINATED, so no later
     * unlock, deadline or send can make the reclaimed slot READY, and it
     * refuses a task that holds a pi_mutex. The old sequence here (plain
     * TERMINATED store, scheduler_remove_task, task_destroy) left a blocked
     * target linked in its wait. The generation pins the slot looked up
     * above. A task inside an SLM prompt is asked to stop instead and ends
     * once the prompt has released its gate, session, locks and memory
     * (#1636, kill_defer.h); one that does not within the wait is stopped
     * by force (#1641). */
    int rc = task_kill_deferring_wait(target, target_gen, wait_ms);
    switch (rc) {
    case TASK_KILL_OK:
        shell_puts("Task terminated.\r\n");
        return 0;
    case TASK_KILL_FORCED:
        shell_puts("Task killed by force: it did not stop in time, so its SLM "
                   "prompt did not clean up. Its memory is lost until a "
                   "reboot; `slm status` names a session that needs a "
                   "reload\r\n");
        return 0;
    case TASK_KILL_PENDING:
        shell_puts("Kill pending: the task is in an SLM prompt that has not "
                   "stopped yet and could not be stopped by force; it ends "
                   "when the prompt does\r\n");
        return 0;
    case TASK_KILL_ALREADY:
        shell_printf("Task %lu is already terminated\r\n", (unsigned long)pid);
        return 0;
    case TASK_KILL_GONE:
        shell_printf("Task %lu exited before it could be killed\r\n",
                     (unsigned long)pid);
        return 0;
    case TASK_KILL_HOLDS_LOCK:
        shell_puts("Refused: the task holds a lock (pi_mutex); killing it would "
                   "leave the lock held forever\r\n");
        return -1;
    case TASK_KILL_LEAKED:
        shell_puts("Task terminated, but its slot could not be reclaimed\r\n");
        return -1;
    default:
        shell_printf("Kill failed (%d)\r\n", rc);
        return -1;
    }
}
