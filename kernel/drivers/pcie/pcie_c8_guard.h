/*
 * pcie_c8_guard.h - Power guard for the Tegra234 PCIe C8 root complex
 * and the RTL8168 behind it (the Jetson Orin Nano RJ45, #25).
 *
 * Every C8 register window is in a block that is unpowered and
 * unclocked unless something in this boot powered it:
 *   APPL        0x140a0000 (128 KB)
 *   CFG/ATU/DBI 0x2a000000-0x2a0bffff
 *   P2U         0x03f40000, 0x03f50000
 *   NIC BARs    0x35_2800_0000 (BAR4), 0x35_2800_4000 (BAR2)
 * A load or store to any of them while C8 is down is answered with an
 * external abort that BL31 turns into "Unhandled Exception in EL3",
 * which stops the board (the camera I2C case, #1235, is the same
 * failure). UEFI powers C8 down in ExitBootServices; Linux tears it
 * down on the way into kexec.
 *
 * Rules:
 *   - Code reaches C8 MMIO only after pcie_c8_mmio_check() (quiet) or
 *     pcie_c8_mmio_guard() (prints one line) returned PCIE_C8_OK.
 *   - A refusal returns one of the PCIE_C8_REFUSED_* codes, a failure
 *     one of the PCIE_C8_FAILED_* codes, so callers and tests can tell
 *     "not attempted, no MMIO made" from "attempted and did not work".
 *   - On a kexec boot (boot_source_is_uefi() false) everything is
 *     refused without asking whether C8 is powered: SLM-OS does not
 *     bring C8 up after kexec (settled decision, #25), and no state
 *     Linux left can be trusted.
 *
 * The powered predicate is C1's tegra_pcie_c8_is_powered() (cold
 * bring-up, kernel/drivers/pcie/pcie_tegra194.c). pcie_c8_guard.c holds
 * a weak default of it, so this file builds and links before C1's
 * strong definition exists; the default reports the record set by
 * pcie_c8_note_powered() (pcietrain after a successful
 * pcie_tegra_host_init). The predicate must be a
 * software flag: it must not read C8 registers itself.
 */
#ifndef PCIE_C8_GUARD_H
#define PCIE_C8_GUARD_H

#include <stdbool.h>
#include <stdint.h>

/* ---- Return codes ---- */

#define PCIE_C8_OK                     0
/* Refusals: nothing was attempted and no C8 register was touched. */
#define PCIE_C8_REFUSED_NOT_POWERED  (-20)  /* UEFI boot, C8 not powered */
#define PCIE_C8_REFUSED_KEXEC        (-21)  /* not a UEFI-direct boot */
#define PCIE_C8_REFUSED_NO_BPMP      (-22)  /* BPMP down: C8 cannot be powered */
/* Failures: bring-up was attempted and did not complete. */
#define PCIE_C8_FAILED_BRINGUP       (-23)  /* host init (clocks/resets/APPL) */
#define PCIE_C8_FAILED_LINK          (-24)  /* LTSSM never reached L0 */

static inline bool pcie_c8_rc_is_refusal(int rc)
{
    return rc == PCIE_C8_REFUSED_NOT_POWERED || rc == PCIE_C8_REFUSED_KEXEC ||
           rc == PCIE_C8_REFUSED_NO_BPMP;
}

static inline bool pcie_c8_rc_is_failure(int rc)
{
    return rc == PCIE_C8_FAILED_BRINGUP || rc == PCIE_C8_FAILED_LINK;
}

/* Short text for any code above ("ok", "refused: ...", "failed: ..."). */
const char *pcie_c8_strerror(int rc);

/* ---- Power state ---- */

/*
 * True when C8 is powered, clocked and out of reset in this boot.
 * No MMIO. Always false on a kexec boot.
 */
bool pcie_c8_is_powered(void);

/*
 * Interim record of a successful pcie_tegra_host_init() made by a
 * caller (pcietrain). Read only by the weak default of
 * tegra_pcie_c8_is_powered(); ignored once C1's definition links in.
 */
void pcie_c8_note_powered(bool powered);

/* ---- Guards ---- */

/*
 * PCIE_C8_OK when C8 MMIO is allowed now, else PCIE_C8_REFUSED_KEXEC
 * or PCIE_C8_REFUSED_NOT_POWERED. Prints nothing: for driver-internal
 * accessors and per-poll paths.
 */
int pcie_c8_mmio_check(void);

/*
 * pcie_c8_mmio_check() plus one diagnostic line naming `who` on a
 * refusal. For shell commands and one-shot boot steps.
 */
int pcie_c8_mmio_guard(const char *who);

/*
 * Bring-up guard for commands that power C8 themselves (pcietrain):
 * PCIE_C8_REFUSED_KEXEC with one diagnostic line on a kexec boot, else
 * PCIE_C8_OK. Does not ask whether C8 is powered.
 */
int pcie_c8_bringup_guard(const char *who);

/* ---- RJ45 boot decision ---- */

/*
 * Pure decision for the RJ45 boot step, tested as a table on QEMU:
 *   not UEFI-direct         -> PCIE_C8_REFUSED_KEXEC (power not asked)
 *   UEFI, BPMP down         -> PCIE_C8_REFUSED_NO_BPMP (power not asked)
 *   UEFI, BPMP up, C8 down  -> PCIE_C8_REFUSED_NOT_POWERED
 *   UEFI, BPMP up, C8 up    -> PCIE_C8_OK (register the NIC driver)
 * `c8_powered` is consulted only in the last two rows; a NULL pointer
 * reads as "not powered".
 */
int pcie_c8_nic_boot_decide(bool boot_is_uefi, bool bpmp_up,
                            bool (*c8_powered)(void));

/*
 * The boot step itself: runs the decision with the real boot source and
 * pcie_c8_is_powered(), prints one line ("rj45: ..."), and returns the
 * code. The caller registers the RTL8168 driver only on PCIE_C8_OK.
 * Makes no C8 access.
 */
int pcie_c8_nic_boot_hook(bool bpmp_up);

/* Code of the last pcie_c8_nic_boot_hook() call (PCIE_C8_OK before one). */
int pcie_c8_nic_boot_result(void);

#if defined(ENABLE_BOOT_TESTS)
/* -1: real predicate; 0: force "not powered"; 1: force "powered". */
void pcie_c8_guard_test_force_powered(int state);
/* Calls into the powered predicate, and refusals printed, since boot. */
extern uint32_t pcie_c8_guard_test_power_queries;
extern uint32_t pcie_c8_guard_test_refusals_printed;
#endif

#endif /* PCIE_C8_GUARD_H */
