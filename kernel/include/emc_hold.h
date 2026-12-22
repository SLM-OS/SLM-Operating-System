/*
 * emc_hold.h - Keep the Jetson memory clock (EMC) at the rate SLM-OS asked
 * for, and find out what moves it (#1161).
 *
 * UEFI leaves EMC at 204 MHz. A rate set with MRQ_CLK does not last:
 * the next recompute by BPMP's bandwidth manager (any MRQ_BWMGR_INT
 * request, or an event inside BPMP about 250 ms after the first request
 * of a UEFI-direct boot) puts it back to 204 MHz. A floor requested
 * through MRQ_BWMGR_INT is part of that computation and holds. See
 * "Memory clock" in docs/deploy/jetson-uefi-direct.md.
 *
 * The core below reads the rate back, counts a drop below the target,
 * notes where it was seen, and asks again. It is platform independent:
 * the BPMP calls come in through struct emc_hold_ops, so a test can
 * drive it with a fake.
 *
 * On Jetson, emc_hold_boot_begin() also installs a BPMP post-request hook
 * (bpmp_set_post_op_hook) so every BPMP request made during boot (GPU,
 * XUSB, fan) is followed by a readback, and a drop is attributed to the
 * request after which it was first seen. After boot the fan task checks
 * every 2 s.
 */
#ifndef EMC_HOLD_H
#define EMC_HOLD_H

#include <stdbool.h>
#include <stdint.h>

struct emc_hold_ops {
    /* Current rate in Hz. 0 on success. */
    int (*get_rate)(uint64_t *hz);
    /* Ask for hz again; *got is the rate BPMP reports. 0 on success. */
    int (*request)(uint64_t hz, uint64_t *got);
};

#define EMC_HOLD_WHERE_LEN 48

struct emc_hold_state {
    const struct emc_hold_ops *ops;
    uint64_t target_hz;      /* rate to hold; 0 = observe only */
    uint64_t last_hz;        /* rate seen at the previous check */
    uint32_t checks;         /* readbacks that succeeded */
    uint32_t read_errors;    /* readbacks that failed */
    uint32_t drops;          /* readbacks below target_hz */
    uint32_t reasserts;      /* re-requests after a drop that read back >= target */
    int last_request_rc;     /* result of the latest re-request (0 = sent) */
    char first_drop[EMC_HOLD_WHERE_LEN];   /* where the first drop was seen */
    char last_drop[EMC_HOLD_WHERE_LEN];    /* where the latest drop was seen */
};

/* Result of one emc_hold_check. */
enum emc_hold_result {
    EMC_HOLD_OK = 0,          /* at or above target (or observe only) */
    EMC_HOLD_RESTORED,        /* was below target, re-request brought it back */
    EMC_HOLD_STILL_LOW,       /* was below target, re-request did not help */
    EMC_HOLD_READ_ERROR,      /* a readback failed: the rate is unknown */
};

void emc_hold_init(struct emc_hold_state *s, const struct emc_hold_ops *ops,
                   uint64_t target_hz);

/*
 * Read the rate. If it is below target_hz, count a drop, record `where`,
 * and request target_hz again. *before_hz / *after_hz (either may be NULL)
 * get the rate read and, after a re-request, the rate read back. Only a
 * readback counts a re-request as restored: if the readback after it
 * fails, the result is EMC_HOLD_READ_ERROR (read_errors counts it, the
 * drop stays counted, reasserts does not) and *after_hz is left at the
 * rate read before.
 */
enum emc_hold_result emc_hold_check(struct emc_hold_state *s, const char *where,
                                    uint64_t *before_hz, uint64_t *after_hz);

/* What one emc_hold_set request got. */
struct emc_hold_grant {
    int rc;              /* the request's result (0 = granted) */
    uint64_t reply_hz;   /* the rate BPMP reported choosing */
    int read_rc;         /* the readback after the request */
    uint64_t read_hz;    /* that readback, valid when read_rc == 0 */
};

/*
 * Request hz and, only if BPMP grants it, hold what was granted: the
 * target becomes min(hz, readback), or min(hz, reply) when the readback
 * fails. A refused request (BPMP answers -ENOTSUP with the current rate
 * for a floor above its table, for one) leaves the target unchanged, so
 * the checks do not chase a rate BPMP will not give. Returns g->rc.
 */
int emc_hold_set(struct emc_hold_state *s, uint64_t hz, struct emc_hold_grant *g);

/* ---- Jetson boot and runtime binding (stubs elsewhere) ---- */

/*
 * After bpmp_init: log the rate UEFI left, request the target as a
 * bandwidth-manager floor (MRQ_BWMGR_INT), read it back, and arm the
 * per-BPMP-request watch. Boot steps
 * then call emc_hold_boot_step(); emc_hold_boot_end() disarms the watch
 * and prints a summary.
 */
void emc_hold_boot_begin(void);
void emc_hold_boot_step(const char *step);
void emc_hold_boot_end(void);

/* Periodic check from a task (runtime drop detection): the fan task
 * calls it every poll (2 s). A drop is logged and the floor requested
 * again. No-op until a floor has been requested. */
void emc_hold_runtime_check(void);

/*
 * Request a new floor, higher or lower, and, if BPMP grants it, hold the
 * granted rate (emc_hold_set). Called by the clock governor only
 * (cpu_boost_tegra.c); `make check-emc-rate-path` keeps it so. SLM-OS asks
 * for no floor in another client's name, because BPMP takes the highest of
 * them all and the EMC could then not be lowered (#39). BPMP may also keep
 * the EMC above the floor by itself, for some seconds after memory traffic.
 * 0 on success; *got is the rate BPMP chose.
 */
int emc_hold_set_target(uint64_t hz, uint64_t *got);

/* Snapshot of the global state for the `clocks` shell command. */
void emc_hold_get_status(struct emc_hold_state *out);

#endif /* EMC_HOLD_H */
