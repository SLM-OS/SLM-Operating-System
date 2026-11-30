/*
 * pcie_c8_guard.c - Power guard for Tegra234 PCIe C8 and the RJ45 NIC
 * behind it (#25). See pcie_c8_guard.h for the rules.
 *
 * Built on every platform so the decision table and the refusal paths
 * run in the QEMU test suite. Nothing here touches C8 registers.
 */
#include "pcie_c8_guard.h"
#include "boot_source.h"
#include "debug.h"

#include <stddef.h>

bool tegra_pcie_c8_is_powered(void);

static bool g_noted_powered;

/*
 * Default for C1's predicate (cold bring-up of C8 after a UEFI-direct
 * boot, pcie_tegra194.c). A weak definition rather than a weak
 * reference: the strong one in pcie_tegra194.c replaces it at link time,
 * and no undefined weak symbol (a GOT entry in the UEFI image) is left
 * behind on any platform. Until then it reports the pcietrain record.
 */
__attribute__((weak)) bool tegra_pcie_c8_is_powered(void)
{
    return __atomic_load_n(&g_noted_powered, __ATOMIC_ACQUIRE);
}
static int g_nic_boot_result = PCIE_C8_OK;

#if defined(ENABLE_BOOT_TESTS)
static int g_test_force = -1;
uint32_t pcie_c8_guard_test_power_queries;
uint32_t pcie_c8_guard_test_refusals_printed;

void pcie_c8_guard_test_force_powered(int state)
{
    __atomic_store_n(&g_test_force, state, __ATOMIC_RELEASE);
}
#endif

const char *pcie_c8_strerror(int rc)
{
    switch (rc) {
    case PCIE_C8_OK:
        return "ok";
    case PCIE_C8_REFUSED_NOT_POWERED:
        return "refused: PCIe C8 not powered";
    case PCIE_C8_REFUSED_KEXEC:
        return "refused: kexec boot (C8 is brought up only after a UEFI-direct boot)";
    case PCIE_C8_REFUSED_NO_BPMP:
        return "refused: BPMP unavailable, C8 cannot be powered";
    case PCIE_C8_FAILED_BRINGUP:
        return "failed: C8 host init";
    case PCIE_C8_FAILED_LINK:
        return "failed: C8 link did not reach L0";
    default:
        return "unknown";
    }
}

/* The predicate without the kexec short-circuit. */
static bool c8_powered_raw(void)
{
#if defined(ENABLE_BOOT_TESTS)
    __atomic_fetch_add(&pcie_c8_guard_test_power_queries, 1u, __ATOMIC_RELAXED);
    int force = __atomic_load_n(&g_test_force, __ATOMIC_ACQUIRE);
    if (force >= 0) {
        return force != 0;
    }
#endif
    return tegra_pcie_c8_is_powered();
}

bool pcie_c8_is_powered(void)
{
    if (!boot_source_is_uefi()) {
        return false;
    }
    return c8_powered_raw();
}

void pcie_c8_note_powered(bool powered)
{
    __atomic_store_n(&g_noted_powered, powered, __ATOMIC_RELEASE);
}

int pcie_c8_mmio_check(void)
{
    if (!boot_source_is_uefi()) {
        return PCIE_C8_REFUSED_KEXEC;
    }
    return c8_powered_raw() ? PCIE_C8_OK : PCIE_C8_REFUSED_NOT_POWERED;
}

static void print_refusal(const char *who, int rc)
{
#if defined(ENABLE_BOOT_TESTS)
    __atomic_fetch_add(&pcie_c8_guard_test_refusals_printed, 1u, __ATOMIC_RELAXED);
#endif
    WARN("%s: %s; no C8 register access made (rc=%d)",
         who != NULL ? who : "pcie-c8", pcie_c8_strerror(rc), rc);
}

int pcie_c8_mmio_guard(const char *who)
{
    int rc = pcie_c8_mmio_check();
    if (rc != PCIE_C8_OK) {
        print_refusal(who, rc);
    }
    return rc;
}

int pcie_c8_bringup_guard(const char *who)
{
    if (!boot_source_is_uefi()) {
        print_refusal(who, PCIE_C8_REFUSED_KEXEC);
        return PCIE_C8_REFUSED_KEXEC;
    }
    return PCIE_C8_OK;
}

int pcie_c8_nic_boot_decide(bool boot_is_uefi, bool bpmp_up,
                            bool (*c8_powered)(void))
{
    if (!boot_is_uefi) {
        return PCIE_C8_REFUSED_KEXEC;
    }
    if (!bpmp_up) {
        return PCIE_C8_REFUSED_NO_BPMP;
    }
    if (c8_powered == NULL || !c8_powered()) {
        return PCIE_C8_REFUSED_NOT_POWERED;
    }
    return PCIE_C8_OK;
}

int pcie_c8_nic_boot_hook(bool bpmp_up)
{
    int rc = pcie_c8_nic_boot_decide(boot_source_is_uefi(), bpmp_up,
                                     c8_powered_raw);
    __atomic_store_n(&g_nic_boot_result, rc, __ATOMIC_RELEASE);

    switch (rc) {
    case PCIE_C8_OK:
        INFO("rj45: PCIe C8 powered; RTL8168 driver may register");
        break;
    case PCIE_C8_REFUSED_KEXEC:
        WARN("rj45: kexec boot: RJ45 (RTL8168 on PCIe C8) not started, "
             "it needs a UEFI-direct boot; no C8 access made (rc=%d)", rc);
        break;
    case PCIE_C8_REFUSED_NO_BPMP:
        WARN("rj45: BPMP unavailable, PCIe C8 cannot be powered: RJ45 "
             "not started; no C8 access made (rc=%d)", rc);
        break;
    default:
        WARN("rj45: PCIe C8 not powered (C8 bring-up did not complete): "
             "RJ45 not started; no C8 access made (rc=%d)", rc);
        break;
    }
    return rc;
}

int pcie_c8_nic_boot_result(void)
{
    return __atomic_load_n(&g_nic_boot_result, __ATOMIC_ACQUIRE);
}
