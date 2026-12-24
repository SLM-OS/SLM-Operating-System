/*
 * exec_probe.h - expected instruction-fetch faults, for tests (#1693).
 *
 * A test calls an address that must not be executable. The exception handler
 * recognises that one fault on that CPU and returns to the probe instead of
 * halting. Boot-test kernels only.
 */

#ifndef EXEC_PROBE_H
#define EXEC_PROBE_H

#if defined(ENABLE_BOOT_TESTS)

#include <stdbool.h>
#include <stdint.h>
#include "smp.h"

struct exec_probe {
    uint64_t target;    /* address the probe is about to call; 0 = none */
    uint64_t resume;    /* where the handler returns to after the fault */
};

extern struct exec_probe exec_probes[MAX_CPUS];     /* test_pmm.c */

/*
 * Called by the exception handler for an instruction fetch that the page
 * tables refused. True: it is this CPU's expected fault, and *pc is where to
 * continue. Each probe is good for one fault.
 */
static inline bool exec_probe_take(uint64_t fault_addr, uint64_t *pc)
{
    struct exec_probe *p = &exec_probes[cpu_id()];

    if (p->target == 0 || p->target != fault_addr) {
        return false;
    }
    p->target = 0;
    *pc = p->resume;
    return true;
}

#endif /* ENABLE_BOOT_TESTS */

#endif /* EXEC_PROBE_H */
