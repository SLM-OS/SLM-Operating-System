/*
 * pcie_tegra194.h — Tegra234 PCIe root complex C8 (pcie@140a0000).
 *
 * C8 carries the onboard RTL8168 (10EC:8168) of the Jetson Orin Nano
 * Super Dev Kit. After a UEFI-direct boot it is cold: edk2's
 * PcieControllerDxe tears it down at ExitBootServices (L2, REFCLK cut,
 * core and APB resets asserted, core clock off, controller disabled in
 * BPMP, power domain gated). Touching APPL, DBI, the iATU, the config
 * window or the P2U PHYs in that state raises "Unhandled Exception in
 * EL3" and stops the board, so every C8 MMIO access in SLM-OS goes
 * through tegra_pcie_c8_is_powered() first (#25).
 *
 * The cold bring-up (pcie_tegra_c8_cold.c) follows Linux's order:
 *   power domain on (genpd)            tegra_pcie_dw_probe
 *   MRQ_UPHY controller state on       tegra_pcie_config_controller
 *   vpcie3v3 on (DT supply, PAA.05) + 100 ms T_PVPERL
 *   core clock on, APB reset off       -> APPL reachable
 *   HW_HOT_RST, P2U, APPL setup (REFCLK out not overridden, CLKREQ
 *   overridden), core reset off        -> DBI and iATU reachable
 *   DBI host setup + dw_pcie_setup_rc  tegra_pcie_dw_host_init
 *   core clock 500 MHz, interrupts on
 *   PERST# pulse + LTSSM_EN, wait L0   tegra_pcie_dw_start_link
 *   bus 1 enumeration, BARs, MSI-X through the DesignWare iMSI-RX.
 *
 * References: ~/slmos-ref/linux/linux-pcie-tegra194.c,
 * linux-pcie-designware{,-host}.c, linux-phy-tegra194-p2u.c,
 * ~/slmos-ref/tegra-l4t/edk2-nvidia-pciecontrollerdxe.c.
 */

#ifndef PCIE_TEGRA194_H
#define PCIE_TEGRA194_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ------------------------------------------------------------------ */
/* Return codes. Every C8 entry point returns 0 or one of these.       */
/* ------------------------------------------------------------------ */
#define TEGRA_PCIE_OK                  0
/* Refused: C8 is not powered (SLM-OS has not brought it up in this
 * boot, or powered it down again). No C8 MMIO was touched. Same value
 * and meaning as PCIE_C8_REFUSED_NOT_POWERED (pcie_c8_guard.h); the
 * other TEGRA_PCIE_ERR_* codes (-30..-39) stay clear of C4's -20..-24. */
#define TEGRA_PCIE_ERR_NOT_POWERED   (-20)
/* Failed: BPMP unavailable, or a BPMP power/UPHY/clock/reset step
 * returned an error. MMIO may or may not have been touched (see log). */
#define TEGRA_PCIE_ERR_BPMP          (-31)
/* Failed: link training did not reach L0 within the timeout. */
#define TEGRA_PCIE_ERR_LINK          (-32)
/* Failed: link up, but bus 1 dev 0 returned no device (all-ones). */
#define TEGRA_PCIE_ERR_NO_DEVICE     (-33)
/* Failed: endpoint BAR sizing/assignment did not fit the MEM/IO window. */
#define TEGRA_PCIE_ERR_BAR           (-34)
/* Failed: interrupt self-test saw no delivery. */
#define TEGRA_PCIE_ERR_IRQ           (-35)
/* Refused: another bring-up or power-down is in progress. */
#define TEGRA_PCIE_ERR_BUSY          (-36)
/* Refused: bad argument (NULL ops, offset out of range, ...). */
#define TEGRA_PCIE_ERR_ARG           (-37)
/* Failed: the vpcie3v3 supply (DT regulator + GPIO) could not be
 * found or driven. */
#define TEGRA_PCIE_ERR_SUPPLY        (-38)
/* Refused: the link is not up, so the endpoint's config space and
 * BARs are not reachable. No MMIO was touched. */
#define TEGRA_PCIE_ERR_NO_LINK       (-39)
/* Refused: C8 is already powered; tegra_pcie_c8_power_off() first. A
 * cold run only ever touches a block it has just powered itself. */
#define TEGRA_PCIE_ERR_ALREADY       (-30)

/* Short name of a return code for logs ("not powered", "link", ...). */
const char *tegra_pcie_strerror(int rc);

/* ------------------------------------------------------------------ */
/* Predicates (no MMIO, no BPMP traffic; safe from any context).       */
/* ------------------------------------------------------------------ */

/*
 * True iff SLM-OS powered C8 in this boot and has not powered it down:
 * power domain on, UPHY controller on, core clock on, APB and core
 * resets deasserted. While true, APPL (0x140a0000), DBI (0x2a080000),
 * the iATU (0x2a040000) and the P2U PHYs may be read and written.
 * The config window (0x2a000000) and the endpoint BARs additionally
 * need tegra_pcie_c8_link_is_up().
 *
 * It is false on every boot until tegra_pcie_c8_cold_run() (UEFI-direct
 * boot hook or the `c8` shell command) or pcie_tegra_host_init() gets
 * past the core-reset deassert: APPL is not reachable until SLM-OS
 * powers C8 itself.
 */
bool tegra_pcie_c8_is_powered(void);

/* True iff the last link training reached L0 and nothing has taken the
 * link down since (cached state, no MMIO). Implies is_powered. */
bool tegra_pcie_c8_link_is_up(void);

/* ---- #25 C2: endpoint access users (begin) ----
 * A predicate alone cannot protect a BAR access: power-off could clear
 * the flags and gate the clocks between the check and the access. An
 * endpoint driver brackets every BAR access sequence with
 * tegra_pcie_c8_access_begin() (true: the endpoint is enumerated and
 * usable, and stays powered until the matching _end) /
 * tegra_pcie_c8_access_end(). Usable means a cold run that enumerated
 * the endpoint and passed the MSI-X self-test completed since the last
 * power-down, host init or retrain (a run with `noenum` / `noirq` does
 * not count); L0 alone is not enough. Power-off,
 * host init and retrain clear the flags first, then wait for every user
 * to leave (bounded, C8_ACCESS_DRAIN_US); on a timeout they refuse with
 * TEGRA_PCIE_ERR_BUSY (WARN, flags restored, nothing torn down).
 * Callable from any context, IRQ handlers included; keep the bracketed
 * sequence short (well under the drain bound; no sleeping inside).
 * tegra_pcie_c8_generation() changes each time a cold run that
 * enumerated and passed the MSI-X self-test completes, so a driver can
 * tell that C8 was powered off and on again and re-open. */
bool     tegra_pcie_c8_access_begin(void);
void     tegra_pcie_c8_access_end(void);
/* Count a user without opening access: for a caller that dropped its
 * bracket mid-sequence and could not retake it, so its pending _end()
 * stays balanced. It must make no C8 access until that _end(). */
void     tegra_pcie_c8_access_hold(void);
/* Powered-only bracket for root-port diagnostics (APPL, DBI, iATU, and
 * endpoint config once the caller also checked link_is_up inside it):
 * true while C8 is powered, enumerated or not; end with
 * tegra_pcie_c8_access_end(). Power-off clears the powered flag and
 * drains it like access_begin. Retrain drains the users already inside
 * but leaves C8 powered, so new root-port readers may enter during it:
 * harmless for APPL/DBI/iATU reads, and endpoint config reads still
 * check link_is_up. Same short-sequence rule (slmos-review W1, #25). */
bool     tegra_pcie_c8_powered_begin(void);
uint32_t tegra_pcie_c8_generation(void);
uint32_t tegra_pcie_c8_access_users(void);
uint32_t tegra_pcie_c8_access_drain_timeouts(void);
/* True while the endpoint is held in reset with C8's clocks gated (a
 * completed power-down, or not powered yet in this boot): it cannot DMA,
 * so a driver may give back buffers it had handed to it. Unlike
 * !is_powered(), this is false during a power-down's drain window. */
bool     tegra_pcie_c8_endpoint_quiesced(void);
/* ---- #25 C2: endpoint access users (end) ---- */

/* ------------------------------------------------------------------ */
/* Cold bring-up                                                        */
/* ------------------------------------------------------------------ */

/* Variant switches, so one boot can test one change at a time from the
 * shell. tegra_pcie_c8_default_cfg() matches Linux. */
struct tegra_pcie_c8_cfg {
    bool     enable_vpcie3v3;      /* drive the DT vpcie3v3 supply on */
    bool     clear_refclk_override;/* clear APPL_PINMUX CLK_OUTPUT_IN_OVERRIDE{,_EN} */
    bool     enumerate;            /* bus 1 enumeration + BARs after L0 */
    bool     irq_test;             /* MSI-X self-test after enumeration */
    uint32_t link_timeout_ms;      /* L0 wait after PERST# release */
};
struct tegra_pcie_c8_cfg tegra_pcie_c8_default_cfg(void);

/* Steps of the cold bring-up, in order; result.step is the last one
 * started (the failing one on error). */
enum tegra_pcie_c8_step {
    C8_STEP_NONE = 0,
    C8_STEP_BPMP,
    C8_STEP_PG,
    C8_STEP_UPHY,
    C8_STEP_SUPPLY,
    C8_STEP_CLK,
    C8_STEP_APB_RST,
    C8_STEP_APPL,
    C8_STEP_CORE_RST,
    C8_STEP_DBI,
    C8_STEP_LINK,
    C8_STEP_ENUM,
    C8_STEP_IRQ,
    C8_STEP_DONE,
    C8_STEP_COUNT
};
const char *tegra_pcie_c8_step_name(enum tegra_pcie_c8_step s);

/* Supply state as read back from the DT-described GPIO. */
struct tegra_pcie_c8_gpio_state {
    bool     valid;                /* GPIO located and read */
    uint32_t enable_config;        /* per-pin ENABLE_CONFIG */
    uint32_t output_control;       /* per-pin OUTPUT_CONTROL */
    uint32_t output_value;         /* per-pin OUTPUT_VALUE */
    uint32_t input;                /* per-pin INPUT */
};

/* What the DT says about C8's supplies (from the firmware DTB). */
struct tegra_pcie_c8_dt {
    bool     found;                /* pcie@140a0000 located */
    uint32_t vddio_pex_ctl_phandle;/* 0 = absent */
    uint32_t vpcie3v3_phandle;     /* 0 = absent */
    uint32_t vpcie12v_phandle;     /* 0 = absent */
    uint32_t num_lanes;            /* 0 = absent */
    uint32_t max_link_speed;       /* 0 = absent */
    uint32_t pci_domain;           /* linux,pci-domain, 0xFFFFFFFF = absent */
    /* vpcie3v3 regulator node */
    bool     vreg_found;
    char     vreg_node[48];        /* node name, e.g. regulator-vdd-3v3-pcie */
    char     vreg_compat[32];
    char     vreg_name[32];        /* regulator-name */
    uint32_t vreg_min_uv, vreg_max_uv;
    uint32_t vreg_gpio_phandle, vreg_gpio_pin, vreg_gpio_flags;
    bool     vreg_active_high;     /* enable-active-high present */
    bool     vreg_always_on, vreg_boot_on;
    uint32_t vreg_startup_delay_us;
    bool     vreg_gpio_is_aon;     /* gpio phandle is the AON controller */
    uintptr_t vreg_gpio_base;      /* per-pin window, 0 = not resolved */
    char     vreg_gpio_label[12];  /* e.g. "PAA.05" */
    uint32_t vreg_gpio_line;       /* line number within the AON controller */
    /* vddio-pex-ctl regulator node */
    bool     vddio_found;
    char     vddio_node[48];
    char     vddio_compat[32];
    char     vddio_name[32];
    uint32_t vddio_min_uv, vddio_max_uv;
    bool     vddio_always_on;
};

/* Result of the last cold run (for the shell and the evidence dump). */
struct tegra_pcie_c8_result {
    bool     ran;
    int      rc;
    enum tegra_pcie_c8_step step;
    int      bpmp_rc;              /* rc of the failing BPMP call */
    int      asfound_pg;           /* PCIEX4CA state before the run (-1 unknown) */
    int      asfound_clk;          /* core clock state before the run (-1 unknown) */
    struct tegra_pcie_c8_gpio_state asfound_gpio; /* vpcie3v3 GPIO before the run */
    bool     supply_was_on;        /* vpcie3v3 GPIO read high before we drove it */
    bool     supply_driven;        /* we drove it on in this run */
    uint32_t pinmux_before;        /* APPL_PINMUX right after APB reset release */
    uint32_t pinmux_after;
    uint32_t ltssm;                /* final LTSSM state (APPL_DEBUG[8:3]) */
    uint32_t appl_debug, appl_link_status;
    uint16_t lnksta;               /* RC PCIe LnkSta at link-up */
    uint32_t rc_id;                /* DBI 0x00 */
    uint32_t ep_id;                /* bus 1 dev 0 0x00, 0 = not read */
    uint64_t core_clk_hz;          /* rate BPMP granted */
    uint64_t t_perst_release_us;   /* timer at PERST# deassert */
    uint64_t t_l0_us;              /* timer at L0 (0 = never) */
    uint64_t t_l0_counter;         /* raw counter value at L0 */
    /* Boot timeline, raw generic-counter values (counts from SoC reset):
     * cold run entry, power + APPL/DBI setup done (core reset released),
     * PERST# deassert, L0. */
    uint64_t ts_hook, ts_powered, ts_perst, ts_l0;
    uint64_t counter_hz;
    uint64_t bar_cpu[6];           /* CPU address per BAR (0 = none) */
    uint64_t bar_size[6];
    bool     bar_is_io[6];
    uint32_t msi_addr;             /* DWC iMSI-RX target */
    uint32_t irq_count;            /* MSI vector 0 deliveries seen in the self-test */
    uint32_t irq_wait_us;          /* first self-test: arm to handler (timer period dominated) */
    uint32_t irq_burst_n, irq_burst_ok;   /* burst: interrupts attempted / delivered */
    uint32_t irq_lat_min_ns, irq_lat_med_ns, irq_lat_p99_ns, irq_lat_max_ns;
                                   /* burst: device event to handler entry (upper bound) */
    int      irq_rc;
};

/*
 * Everything the bring-up touches, so the QEMU suite can run the real
 * sequence against a mock. Return conventions follow bpmp.h (0 ok,
 * non-zero error).
 */
struct tegra_pcie_c8_ops {
    bool     (*bpmp_ready)(void);
    int      (*pg_set)(bool on);
    int      (*pg_get)(int *on_out);
    int      (*uphy_set)(bool on);
    int      (*clk_set)(bool on);
    int      (*clk_is_enabled)(int *on_out);
    int      (*clk_set_rate)(uint64_t hz, uint64_t *got_out);
    int      (*rst_apb)(bool assert);
    int      (*rst_core)(bool assert);
    /* DT: fill *dt from the firmware DTB; 0 ok. */
    int      (*dt_read)(struct tegra_pcie_c8_dt *dt);
    /* Supply GPIO at a resolved per-pin window. */
    int      (*gpio_drive)(uintptr_t pin_base, bool high);
    int      (*gpio_read)(uintptr_t pin_base, struct tegra_pcie_c8_gpio_state *st);
    uint32_t (*rd32)(uintptr_t pa);
    void     (*wr32)(uintptr_t pa, uint32_t v);
    uint16_t (*rd16)(uintptr_t pa);
    void     (*wr16)(uintptr_t pa, uint16_t v);
    uint8_t  (*rd8)(uintptr_t pa);
    void     (*wr8)(uintptr_t pa, uint8_t v);
    void     (*udelay)(uint32_t us);
    uint64_t (*now_us)(void);
    uint64_t (*counter)(void);
    uint64_t (*counter_hz)(void);
    /* "intr" SPI (356): attach the AER/link handler; disable it (storm). */
    int      (*intr_attach)(void);
    void     (*intr_disable)(void);
    /* MSI: register/enable the iMSI-RX SPI handler; 0 ok. */
    int      (*irq_attach)(void);
    /* Address the endpoint writes for an MSI (DWC iMSI-RX target). */
    uint32_t (*msi_target)(void);
};

/* The real table (BPMP, MMIO, AON GPIO, GIC). Off Jetson every hook
 * refuses, so a cold run fails at C8_STEP_BPMP without touching
 * anything. */
extern const struct tegra_pcie_c8_ops tegra_pcie_c8_real_ops;

/*
 * Run the cold bring-up with `ops` and `cfg` (NULL = default cfg).
 * Safe on any boot: nothing is touched before BPMP has powered and
 * clocked the controller. A run on an already powered C8 first powers
 * it down (link down, resets on, clock off, UPHY off, PG off, supply
 * left as is) so each run starts from the edk2 torn-down state.
 * Returns TEGRA_PCIE_OK or a TEGRA_PCIE_ERR_*; *result (optional) gets
 * the details.
 */
int tegra_pcie_c8_cold_run_ops(const struct tegra_pcie_c8_ops *ops,
                               const struct tegra_pcie_c8_cfg *cfg,
                               struct tegra_pcie_c8_result *result);
int tegra_pcie_c8_cold_run(const struct tegra_pcie_c8_cfg *cfg);

/* Drive the DT vpcie3v3 supply on and wait T_PVPERL (part of the cold
 * run, exposed for tests). TEGRA_PCIE_OK or TEGRA_PCIE_ERR_SUPPLY. */
int tegra_pcie_c8_vpcie3v3_enable(const struct tegra_pcie_c8_ops *o,
                                  const struct tegra_pcie_c8_dt *dt,
                                  struct tegra_pcie_c8_result *r);

/* Parse C8's supplies from a flattened DT (the firmware DTB). */
int tegra_pcie_c8_dt_parse(const void *blob, struct tegra_pcie_c8_dt *dt);

/* MSI through the DesignWare iMSI-RX (SPI 357). The SPI handler calls
 * tegra_pcie_c8_msi_dispatch() with the MSI_INTR0_STATUS bits it
 * cleared; a driver claims a vector (0..31, the MSI/MSI-X data value)
 * with tegra_pcie_c8_msi_set_handler, which also unmasks it (fn NULL
 * masks it again). The handler runs in IRQ context with IRQs masked.
 * Takes its own powered bracket around the DBI mask update, so it is
 * safe with or without a caller's bracket (brackets nest).
 * Returns TEGRA_PCIE_OK, _ERR_ARG or _ERR_NOT_POWERED. */
int tegra_pcie_c8_msi_set_handler(uint32_t vec, void (*fn)(void *arg), void *arg);
void tegra_pcie_c8_msi_dispatch(uint32_t status);
/* The dedicated 4 KiB page used as the iMSI-RX target: page aligned,
 * inside the kernel image, below the PMM heap (never allocatable). */
const void *tegra_pcie_c8_msi_page(void);

/* MSI-X/MSI target address the endpoint must write (0 until powered). */
uint32_t tegra_pcie_c8_msi_addr(void);
/* iMSI-RX vector 0 deliveries seen by the SPI handler since boot. */
uint32_t tegra_pcie_c8_msi_count(void);

/* C8 "intr" SPI (356): handler body (called by the GIC handler), number
 * of deliveries, and AER root errors seen (Root Error Command = 0x7). */
void tegra_pcie_c8_intr_dispatch(void);
uint32_t tegra_pcie_c8_intr_count(void);
uint32_t tegra_pcie_c8_root_err_count(void);

/* Power C8 down again (the edk2 teardown minus L2), supply off too when
 * `supply_off`. Returns TEGRA_PCIE_OK or TEGRA_PCIE_ERR_*. */
int tegra_pcie_c8_power_off_ops(const struct tegra_pcie_c8_ops *ops, bool supply_off);
int tegra_pcie_c8_power_off(bool supply_off);

/* #1347: test_pcie_tegra_cold.c runs this driver through mock ops; it
 * saves the real C8 software state first and restores it at its end,
 * so a real, powered C8 (and the RTL8168 on it) is usable afterwards.
 * Two slots, so a case can save and restore inside the suite's own
 * save. Restore returns false when nothing was saved in the slot.
 * Built in every kernel, because CMakeLists.txt compiles the test files
 * into every image (they run only in ENABLE_BOOT_TESTS kernels). */
#define TEGRA_PCIE_C8_TEST_SLOTS 2
void tegra_pcie_c8_test_save(int slot);
bool tegra_pcie_c8_test_restore(int slot);
/* #1875: called by pcie_tegra_start_link just before it takes the
 * transition lock, so a test can power C8 off there. NULL removes it. */
void tegra_pcie_c8_test_start_link_hook(void (*hook)(void));

/* One INFO line with the boot timeline (stub entry/exit, kernel entry,
 * cold-run start, powered, PERST# deassert, L0) in seconds from SoC reset. */
void tegra_pcie_c8_print_timeline(const struct tegra_pcie_c8_result *r);
/* The same line ("timeline s: ...") into buf, for the shell's `c8
 * status` (which prints through the session, serial or TCP). False and
 * buf untouched when the result has no counter frequency. */
bool tegra_pcie_c8_format_timeline(char *buf, size_t len,
                                   const struct tegra_pcie_c8_result *r);

/* Copy of the last run's result (ran == false if none). */
void tegra_pcie_c8_last_result(struct tegra_pcie_c8_result *out);

/* Boot hook for main.c, called right after bpmp_init() with its rc:
 * runs the cold bring-up only on a UEFI-direct boot with BPMP up.
 * Returns TEGRA_PCIE_C8_HOOK_SKIPPED when it did not run. */
#define TEGRA_PCIE_C8_HOOK_SKIPPED 1
int tegra_pcie_c8_boot_hook_ops(const struct tegra_pcie_c8_ops *ops,
                                int bpmp_rc, bool uefi_boot);
int tegra_pcie_c8_boot_hook(int bpmp_rc);

/* ------------------------------------------------------------------ */
/* Guarded access (refuse with TEGRA_PCIE_ERR_NOT_POWERED / _NO_LINK). */
/* ------------------------------------------------------------------ */

/* Regions for tegra_pcie_c8_read32. */
enum tegra_pcie_c8_region {
    C8_REGION_APPL = 0,   /* 0x140a0000, needs power */
    C8_REGION_DBI,        /* 0x2a080000, needs power (bus 0 config) */
    C8_REGION_ATU,        /* 0x2a040000, needs power */
    C8_REGION_EP_CFG,     /* bus 1 dev 0 fn 0 config, needs link */
};
int tegra_pcie_c8_read32(enum tegra_pcie_c8_region region, uint32_t off,
                         uint32_t *val_out);

/*
 * Supply/GPIO readback and DT view; never touches C8 MMIO (AON GPIO is
 * always powered). Returns TEGRA_PCIE_OK or TEGRA_PCIE_ERR_SUPPLY.
 */
int tegra_pcie_c8_supply_state(struct tegra_pcie_c8_dt *dt,
                               struct tegra_pcie_c8_gpio_state *gpio);

/* ------------------------------------------------------------------ */
/* Evidence dumps (formats of docs/evidence/nic-25/tools/linux_regs.sh) */
/* ------------------------------------------------------------------ */

/* Line sink; the shell passes a UART printer, tests a buffer. */
typedef void (*tegra_pcie_c8_emit_fn)(void *ctx, const char *line);

/* "NAME ADDR VALUE" lines for the APPL / DBI / iATU register lists of
 * linux_regs.sh. Refuse (no output) unless powered. */
int tegra_pcie_c8_dump_appl_ops(const struct tegra_pcie_c8_ops *ops,
                                tegra_pcie_c8_emit_fn emit, void *ctx);
int tegra_pcie_c8_dump_dbi_ops(const struct tegra_pcie_c8_ops *ops,
                               tegra_pcie_c8_emit_fn emit, void *ctx);
int tegra_pcie_c8_dump_iatu_ops(const struct tegra_pcie_c8_ops *ops,
                                tegra_pcie_c8_emit_fn emit, void *ctx);
/* 4096-byte config space as "OFF: b0 b1 ... b15" lines (lspci -xxxx
 * body). ep = false: RC (DBI); ep = true: bus 1 dev 0 (needs link). */
int tegra_pcie_c8_dump_cfg_ops(const struct tegra_pcie_c8_ops *ops, bool ep,
                               tegra_pcie_c8_emit_fn emit, void *ctx);

/* dt_supplies.txt: DT properties + supply readback (layout of the
 * linux_regs.sh DT section). g may be NULL. */
int tegra_pcie_c8_dump_dt_supplies(const struct tegra_pcie_c8_dt *dt,
                                   const struct tegra_pcie_c8_gpio_state *g,
                                   tegra_pcie_c8_emit_fn emit, void *ctx);

/* Format one register line exactly as linux_regs.sh's rd() does:
 * "%-36s 0x%08x 0x%08X". Exposed for tests. buf >= 64 bytes. */
void tegra_pcie_c8_format_reg(char *buf, size_t len, const char *name,
                              uint64_t addr, uint32_t val);

/* ------------------------------------------------------------------ */
/* Legacy entry points used by `pcietrain` (C4 owns the command).      */
/* ------------------------------------------------------------------ */

/* Power + APPL + DBI setup (cold run up to, not including, PERST#).
 * Returns 0 or TEGRA_PCIE_ERR_*. */
int pcie_tegra_host_init(void);

/* PERST# pulse + LTSSM_EN + wait for L0.
 * Returns 0 on L0, TEGRA_PCIE_ERR_LINK on timeout, TEGRA_PCIE_ERR_NOT_POWERED
 * if host init has not run or C8 was powered off since, TEGRA_PCIE_ERR_BUSY
 * during another transition or with an endpoint user inside. */
int pcie_tegra_start_link(uint32_t timeout_ms, uint32_t *ltssm_out);

/* Bus 1 dev 0 VID/DID through a Type 0 config window.
 * Returns 0, TEGRA_PCIE_ERR_NOT_POWERED or TEGRA_PCIE_ERR_NO_LINK. */
int pcie_tegra_probe_endpoint(uint32_t *vid_did_out);

/* Diagnostic snapshot used by the pcietrain shell command. Every field
 * except `powered` is zero when C8 is not powered (no MMIO then). */
struct pcie_tegra_snapshot {
    uint32_t appl_ctrl;
    uint32_t appl_debug;
    uint32_t appl_pinmux;
    uint32_t appl_link_status;
    uint32_t dbi_bus0_vid_did;
    uint32_t ltssm_state;      /* APPL_DEBUG[8:3] */
    bool     ltssm_en;
    bool     rc_alive;
    bool     powered;          /* tegra_pcie_c8_is_powered() at read time */
};

/* Returns TEGRA_PCIE_OK, or TEGRA_PCIE_ERR_NOT_POWERED (no MMIO made). */
int pcie_tegra_read_snapshot(struct pcie_tegra_snapshot *out);

#endif /* PCIE_TEGRA194_H */
