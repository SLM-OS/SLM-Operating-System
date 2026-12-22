/*
 * shell_clocks.c - `clocks`: read the clock rates BPMP reports (#475).
 *
 * Memory and GPU clocks bound inference speed, and after a UEFI-direct
 * boot nothing like Linux's governors has raised them, so the rates have
 * to be looked at rather than assumed. The clock governor (cpu_boost.h, #39)
 * lowers them while nothing runs; `clocks fixed` holds them high for a
 * benchmark, and `clocks emc <MHz>` tries another memory clock. BPMP rounds
 * that to a rate in its DVFS table.
 */

#include "bench_kernel.h"
#include "bpmp.h"
#include "cpu_boost.h"
#include "emc_hold.h"
#include "platform.h"
#include "shell.h"
#include "shell_internal.h"
#include "smp.h"
#include "string.h"
#include "tegra234_clocks.h"
#include "tegra_cpufreq.h"
#include <stdint.h>

/* The clock modes (#39). Test kernels have them on every platform, for the
 * governor's tests. */
#if defined(PLATFORM_JETSON_ORIN_NANO) || defined(ENABLE_BOOT_TESTS)

static const char *clocks_error(int rc)
{
    switch (rc) {
    case CPU_BOOST_ERR_NONE:
        return "the clock governor is not running";
    case CPU_BOOST_ERR_BUSY:
        return "an earlier change is not finished";
    case CPU_BOOST_ERR_TIMEOUT:
        return "the clock governor did not answer; see `clocks`";
    default:
        return "a clock did not follow; see the rates in `clocks`";
    }
}

/* clocks fixed | auto | emc <MHz>. The governor makes the change; this only
 * asks and waits. */
static int clocks_change(int argc, char *argv[])
{
    int rc;
    if (argc == 2 && strcmp(argv[1], "fixed") == 0) {
        rc = cpu_boost_set_mode(CPU_BOOST_FIXED);
    } else if (argc == 2 && strcmp(argv[1], "auto") == 0) {
        rc = cpu_boost_set_mode(CPU_BOOST_AUTO);
    } else if (argc == 3 && strcmp(argv[1], "emc") == 0) {
        uint32_t mhz = 0;
        if (shell_parse_uint(argv[2], &mhz) != 0 || mhz == 0) {
            shell_puts("Usage: clocks emc <MHz>\r\n");
            return -1;
        }
        if (mhz > CPU_BOOST_EMC_HIGH_HZ / 1000000u) {
            shell_printf("clocks: emc %u MHz is above the %u MHz top rate\r\n",
                         (unsigned)mhz, (unsigned)(CPU_BOOST_EMC_HIGH_HZ / 1000000u));
            return -1;
        }
        uint32_t got = 0;
        rc = cpu_boost_set_manual("EMC", mhz * 1000000u, &got);
        if (rc == 0 && got / 1000000u > mhz) {
            shell_printf("  emc floor %u MHz, now at %u MHz: BPMP may hold it higher "
                         "for some seconds\r\n", (unsigned)mhz, (unsigned)(got / 1000000u));
        } else if (rc == 0) {
            shell_printf("  emc floor %u MHz, BPMP chose %u MHz\r\n", (unsigned)mhz,
                         (unsigned)(got / 1000000u));
        }
    } else {
        shell_puts("Usage: clocks [fixed | auto | emc <MHz>]\r\n");
        return -1;
    }
    if (rc != 0) {
        shell_printf("clocks %s: FAILED, %s\r\n", argv[1], clocks_error(rc));
        return -1;
    }
    return 0;
}

/* `cpu ndiv <n>`: every core's clock, in manual mode like `clocks emc`. */
int clocks_cpu_ndiv(int argc, char *argv[])
{
    uint32_t ndiv = 0;
    if (argc != 3 || shell_parse_uint(argv[2], &ndiv) != 0) {
        shell_printf("usage: cpu ndiv <%u-%u>  (MHz = 12.8 x NDIV; 105 = 1344, 135 = 1728)\r\n",
                     (unsigned)TEGRA234_NDIV_MIN, (unsigned)TEGRA234_NDIV_MAX);
        return -1;
    }
    if (tegra234_cpufreq_pin_target(ndiv) == 0) {
        shell_printf("cpu ndiv: %u refused (allowed %u-%u)\r\n", (unsigned)ndiv,
                     (unsigned)TEGRA234_NDIV_MIN, (unsigned)TEGRA234_NDIV_MAX);
        return -1;
    }
    uint32_t got = 0;
    int rc = cpu_boost_set_manual("CPU", tegra234_ndiv_to_khz(ndiv) * 1000u, &got);
#if defined(PLATFORM_JETSON_ORIN_NANO)
    if (rc == CPU_BOOST_ERR_NONE) {
        /* No governor since boot: nobody else touches the registers. */
        rc = tegra234_cpufreq_set_all(ndiv) == (int)cpu_count ? 0 : CPU_BOOST_ERR_CLOCK;
        got = tegra234_ndiv_to_khz(tegra234_cpufreq_get_ndiv(0)) * 1000u;
    }
#endif
    if (rc != 0) {
        shell_printf("cpu ndiv %u: FAILED, %s\r\n", (unsigned)ndiv, clocks_error(rc));
        return -1;
    }
    shell_printf("cpu ndiv: every core asks for %u MHz; `clocks auto` ends manual mode\r\n",
                 (unsigned)(got / 1000000u));
    return 0;
}

/* The speed each core runs at, counted. Its clock register only holds what it
 * asks for, and a cluster runs at its highest core's request. */
void clocks_print_measured(void)
{
    shell_puts("  cpu ran at");
    for (uint32_t c = 0; c < cpu_count; c++) {
        const uint32_t mhz = bench_cpu_mhz(c);
        if (mhz != 0) {
            shell_printf(" %u", (unsigned)mhz);
        } else {
            shell_puts(" -");
        }
    }
    shell_puts(" MHz, measured over 2 ms each\r\n");
}

/* What to say after an EMC rate: why it is not at its floor, or nothing. */
const char *clocks_emc_note(uint64_t hz)
{
    struct cpu_boost_status s;
    cpu_boost_get_status(&s);
    const bool lowered = s.available && s.mode == CPU_BOOST_AUTO && s.holders == 0 &&
                         !s.raised;
    return lowered && hz > CPU_BOOST_EMC_LOW_HZ + CPU_BOOST_EMC_LOW_HZ / 100u
               ? "; BPMP still holds the memory higher, it comes down within seconds"
               : "";
}

/* What keeps the clocks where they are, so that a busy CPU nobody expects is
 * not taken for a clock that fails to come down. */
static void clocks_print_reason(const struct cpu_boost_status *s)
{
    shell_puts("  because    ");
    if (s->mode == CPU_BOOST_FIXED) {
        shell_puts("`clocks fixed` was given\r\n");
        return;
    }
    if (s->mode == CPU_BOOST_MANUAL) {
        shell_puts("a rate was set by hand\r\n");
        return;
    }
    const uint32_t inferences = s->holders - s->loads;
    if (inferences != 0) {
        shell_printf("%u inference(s) running", (unsigned)inferences);
    }
    if (s->loads != 0) {
        shell_printf("%s%u model load(s) or launch(es) running",
                     inferences != 0 ? "; " : "", (unsigned)s->loads);
    }
    if (s->busy_cpus != 0) {
        shell_printf("%sbusy CPU:", s->holders != 0 ? "; " : "");
        for (uint32_t c = 0; c < cpu_count; c++) {
            if ((s->busy_cpus & (1u << c)) != 0) {
                shell_printf(" %u", (unsigned)c);
            }
        }
    }
    if (s->holders != 0 || s->busy_cpus != 0) {
        shell_puts(inferences != 0 ? "" : " (CPU and EMC only)");
    } else {
        shell_puts(s->raised && s->retry_ms == 0
                       ? "hold after an inference, a model load or a busy CPU"
                       : "no inference, no model load and no busy CPU");
    }
    shell_puts("\r\n");
}

static void clocks_print_governor(void)
{
    static const char *const modes[] = {
        [CPU_BOOST_AUTO] = "auto", [CPU_BOOST_FIXED] = "fixed",
        [CPU_BOOST_MANUAL] = "manual",
    };
    struct cpu_boost_status s;
    cpu_boost_get_status(&s);
    if (!s.available) {
        shell_puts("  governor   not running: the clocks stay as they are\r\n");
        return;
    }
    shell_printf("  mode       %s, %u clock changes since it was set\r\n",
                 modes[s.mode], (unsigned)s.changes);
    const char *what = "clocks lowered";
    if (!s.governor_alive) {
        what = "KILLED; the fan task, if it runs, replaces it within 2 s";
    } else if (s.mode == CPU_BOOST_FIXED) {
        what = "holding the clocks high";
    } else if (s.mode == CPU_BOOST_MANUAL) {
        what = "changing nothing";
    } else if (s.holders != 0 || s.busy_cpus != 0) {
        what = s.wanted_high ? "clocks high" : "clocks NOT all high (see the log)";
    } else if (s.retry_ms != 0) {
        what = "lowering FAILED, trying again";
    } else if (s.raised) {
        what = "clocks high, about to be lowered";
    }
    shell_printf("  governor   %s; %u inference(s) or load(s) running, %u since "
                 "boot, %u failed raises, %u failed restores\r\n",
                 what, (unsigned)s.holders, (unsigned)s.begun,
                 (unsigned)s.raise_failures, (unsigned)s.restore_failures);
    clocks_print_reason(&s);
    if (!s.watches_busy) {
        return;
    }
    shell_puts("  cpu load  ");
    for (uint32_t c = 0; c < cpu_count; c++) {
        if (s.load[c] < 0) {
            shell_puts(" -");
        } else {
            shell_printf(" %d", (int)s.load[c]);
        }
    }
    shell_printf(" %%, at the governor's last look; hold after a busy CPU %u ms\r\n",
                 (unsigned)s.busy_hold_ms);
}
#endif

int cmd_clocks(int argc, char *argv[])
{
    (void)argc;     /* only the platforms with clock modes take arguments */
    (void)argv;

#if defined(PLATFORM_JETSON_ORIN_NANO) || defined(ENABLE_BOOT_TESTS)
    if (argc >= 2 && clocks_change(argc, argv) != 0) {
        return -1;
    }
    clocks_print_governor();
    clocks_print_measured();
#endif
    if (!bpmp_is_available()) {
        shell_puts("clocks: no BPMP on this platform\r\n");
        return 0;
    }
#if defined(PLATFORM_JETSON_ORIN_NANO)
    shell_puts("  cpu asks  ");
    for (uint32_t c = 0; c < cpu_count; c++) {
        shell_printf(" %u", (unsigned)(tegra234_ndiv_to_khz(
                                tegra234_cpufreq_get_ndiv(c)) / 1000u));
    }
    shell_puts(" MHz\r\n");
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
            shell_printf("  %-10s %llu MHz (%llu Hz)%s\r\n", clocks[i].name,
                         (unsigned long long)(hz / 1000000u),
                         (unsigned long long)hz,
                         clocks[i].id == TEGRA234_CLK_EMC ? clocks_emc_note(hz) : "");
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
