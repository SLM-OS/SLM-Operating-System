/*
 * shell_clocks.c - `clocks`: read the clock rates BPMP reports (#475).
 *
 * Memory and GPU clocks bound inference speed, and after a UEFI-direct
 * boot nothing like Linux's governors has raised them, so the rates have
 * to be looked at rather than assumed. `clocks emc <MHz>` requests an EMC
 * floor from BPMP's bandwidth manager (emc_hold.h); BPMP rounds it to a
 * rate in its DVFS table and may run faster for other clients.
 *
 * The rates printed are the ones BPMP was asked for. `clocks debug
 * clk/gpc0clk/pto_counter` prints the one it measures (#1541); any other
 * file of BPMP's debug tree can be read the same way.
 */

#include "bpmp.h"
#include "emc_hold.h"
#include "platform.h"
#include "shell.h"
#include "shell_internal.h"
#include "string.h"
#include "tegra234_clocks.h"
#include <stdint.h>

int cmd_clocks(int argc, char *argv[])
{
    (void)argc;     /* only the Jetson branch takes arguments */
    (void)argv;

    if (!bpmp_is_available()) {
        shell_puts("clocks: no BPMP on this platform\r\n");
        return 0;
    }
#if defined(PLATFORM_JETSON_ORIN_NANO)
    if (argc >= 3 && strcmp(argv[1], "debug") == 0) {
        int bad = 0;
        for (int i = 2; i < argc; i++) {
            char text[512];
            int rc = bpmp_debug_read(argv[i], text, sizeof(text));
            shell_printf("  %s rc=%d: %s\r\n", argv[i], rc, text);
            bad |= rc;
        }
        return bad ? -1 : 0;
    }
    if (argc == 3 && strcmp(argv[1], "gpc") == 0) {
        /* Experiment for #1541: ask BPMP for a GPU rate again. */
        uint32_t mhz = 0;
        if (shell_parse_uint(argv[2], &mhz) != 0 || mhz < 306u || mhz > 1020u) {
            shell_puts("Usage: clocks gpc <306-1020 MHz>\r\n");
            return -1;
        }
        static const uint32_t gpu_clks[] = { TEGRA234_CLK_GPUSYS, TEGRA234_CLK_GPC0CLK };
        for (unsigned i = 0; i < 2; i++) {
            uint64_t got = 0;
            int rc = bpmp_clk_set_rate(gpu_clks[i], (uint64_t)mhz * 1000000u, &got);
            shell_printf("  clk %u set %u MHz rc=%d got %llu Hz\r\n",
                         (unsigned)gpu_clks[i], (unsigned)mhz, rc, (unsigned long long)got);
        }
        return 0;
    }
    if (argc == 3 && strcmp(argv[1], "emc") == 0) {
        uint32_t mhz = 0;
        if (shell_parse_uint(argv[2], &mhz) != 0 || mhz == 0) {
            shell_puts("Usage: clocks [emc <MHz> | debug <path>...]\r\n");
            return -1;
        }
        if ((uint64_t)mhz * 1000000u > TEGRA234_EMC_MAX_HZ) {
            shell_printf("clocks: emc %u MHz is above the %llu MHz top rate\r\n",
                         (unsigned)mhz,
                         (unsigned long long)(TEGRA234_EMC_MAX_HZ / 1000000u));
            return -1;
        }
        /* A floor through the bandwidth manager, which the boot-time and
         * runtime checks then hold; an MRQ_CLK rate would not last
         * (#1161). */
        uint64_t got = 0;
        int rc = emc_hold_set_target((uint64_t)mhz * 1000000u, &got);
        if (rc != 0) {
            shell_printf("clocks: emc floor rc=%d\r\n", rc);
            return -1;
        }
        shell_printf("  emc floor %u MHz, BPMP chose %llu MHz\r\n", (unsigned)mhz,
                     (unsigned long long)(got / 1000000u));
    }
    static const struct {
        uint32_t id;
        const char *name;
    } clocks[] = {
        { TEGRA234_CLK_EMC,     "emc" },
        { TEGRA234_CLK_GPC0CLK, "gpc0clk" },
        { TEGRA234_CLK_GPC1CLK, "gpc1clk" },
        { TEGRA234_CLK_GPUSYS,  "gpusysclk" },
    };
    for (unsigned i = 0; i < sizeof(clocks) / sizeof(clocks[0]); i++) {
        uint64_t hz = 0;
        int rc = bpmp_clk_get_rate(clocks[i].id, &hz);
        if (rc != 0) {
            shell_printf("  %-10s rc=%d\r\n", clocks[i].name, rc);
        } else {
            shell_printf("  %-10s %llu MHz (%llu Hz)\r\n", clocks[i].name,
                         (unsigned long long)(hz / 1000000u),
                         (unsigned long long)hz);
        }
    }
    struct emc_hold_state h;
    emc_hold_get_status(&h);
    if (h.target_hz != 0) {
        shell_printf("  emc hold   floor %llu MHz: %u checks, %u drops (first after %s,"
                     " last after %s), %u restored\r\n",
                     (unsigned long long)(h.target_hz / 1000000u), (unsigned)h.checks,
                     (unsigned)h.drops, h.first_drop[0] ? h.first_drop : "-",
                     h.last_drop[0] ? h.last_drop : "-", (unsigned)h.reasserts);
    }
#endif
    return 0;
}

/*
 * `camstate` - the camera path's clocks and power domains as BPMP sees
 * them (#1235). BPMP queries only (CMD_CLK_IS_ENABLED, CMD_CLK_GET_RATE,
 * CMD_PG_GET_STATE): no camera MMIO is read, so it is safe after a
 * UEFI-direct boot, when those blocks may be unpowered. MRQ_RESET has no
 * state query, so reset lines are not shown.
 */
int cmd_camstate(int argc, char *argv[])
{
    (void)argc;
    (void)argv;

    if (!bpmp_is_available()) {
        shell_puts("camstate: no BPMP on this platform\r\n");
        return 0;
    }
#if defined(PLATFORM_JETSON_ORIN_NANO)
    static const struct {
        uint32_t id;
        const char *name;
    } cam_clocks[] = {
        { TEGRA234_CLK_I2C2,        "i2c2" },
        { TEGRA234_CLK_I2C3,        "i2c3" },
        { TEGRA234_CLK_EXTPERIPH1,  "extperiph1" },
        { TEGRA234_CLK_VI,          "vi" },
        { TEGRA234_CLK_VI_CONST,    "vi_const" },
        { TEGRA234_CLK_NVCSI,       "nvcsi" },
        { TEGRA234_CLK_NVCSILP,     "nvcsilp" },
        { TEGRA234_CLK_RCE_CPU_NIC, "rce_cpu_nic" },
        { TEGRA234_CLK_RCE_NIC,     "rce_nic" },
        { TEGRA234_CLK_RCE_CPU,     "rce_cpu" },
    };
    for (uint32_t i = 0; i < sizeof(cam_clocks) / sizeof(cam_clocks[0]); i++) {
        int on = -1;
        uint64_t hz = 0;
        int erc = bpmp_clk_is_enabled(cam_clocks[i].id, &on);
        int rrc = bpmp_clk_get_rate(cam_clocks[i].id, &hz);
        shell_printf("  camstate clk %-12s id=%3u enabled=%d (rc=%d) rate=%llu (rc=%d)\r\n",
                     cam_clocks[i].name, (unsigned)cam_clocks[i].id, on, erc,
                     (unsigned long long)hz, rrc);
    }
    static const struct {
        uint32_t id;
        const char *name;
    } cam_domains[] = {
        { TEGRA234_POWER_DOMAIN_VI,   "vi" },
        { TEGRA234_POWER_DOMAIN_ISPA, "ispa" },
    };
    for (uint32_t i = 0; i < sizeof(cam_domains) / sizeof(cam_domains[0]); i++) {
        int on = -1;
        int rc = bpmp_pg_get_state(cam_domains[i].id, &on);
        shell_printf("  camstate pg  %-12s id=%3u state=%d (rc=%d)\r\n",
                     cam_domains[i].name, (unsigned)cam_domains[i].id, on, rc);
    }
#endif
    return 0;
}
