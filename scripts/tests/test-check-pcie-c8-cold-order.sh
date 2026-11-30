#!/bin/bash
#
# test-check-pcie-c8-cold-order.sh - Host-only test for scripts/check-pcie-c8-cold-order.py.
#
# Synthetic main.c / cold-file / helper snippets: a good sequence passes,
# and every rule fails when its order is reverted.
set -euo pipefail

CHECK="$(cd "$(dirname "$0")/.." && pwd)/check-pcie-c8-cold-order.py"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
fails=0

# run <name> <exit> <pattern or "-"> [extra checker args...]
# Uses $WORK/main.c, $WORK/cold.c and $WORK/helpers.c.
run() {
    local name="$1" want="$2" pattern="$3" got=0 output
    shift 3
    output="$(python3 "$CHECK" --main "$WORK/main.c" --cold "$WORK/cold.c" \
              --source "$WORK/helpers.c" "$@" 2>&1)" || got=$?
    if [[ "$got" != "$want" ]]; then
        echo "FAIL: $name: exit $got, wanted $want"; echo "$output"
        fails=$((fails + 1))
    elif [[ "$pattern" != "-" ]] && ! grep -qE "$pattern" <<<"$output"; then
        echo "FAIL: $name: no match for '$pattern'"; echo "$output"
        fails=$((fails + 1))
    else
        echo "PASS: $name"
    fi
}

GOOD_MAIN='
void kernel_main(void)
{
    int bpmp_rc = bpmp_init();
    if (bpmp_rc == 0) {
        (void)tegra_fan_init();
    }
    int c8_rc = tegra_pcie_c8_boot_hook(bpmp_rc);
    (void)c8_rc;
}
'

HOOK_TAIL='
int tegra_pcie_c8_cold_run(const struct c8_cfg *cfg)
{
    return tegra_pcie_c8_cold_run_ops(&tegra_pcie_c8_real_ops, cfg, NULL);
}

int tegra_pcie_c8_boot_hook_ops(const struct c8_ops *ops, int bpmp_rc, bool uefi_boot)
{
    if (bpmp_rc != 0 || !uefi_boot) {
        return 1;
    }
    return tegra_pcie_c8_cold_run_ops(ops, NULL, NULL);
}

int tegra_pcie_c8_boot_hook(int bpmp_rc)
{
    return tegra_pcie_c8_boot_hook_ops(&tegra_pcie_c8_real_ops, bpmp_rc, boot_source_is_uefi());
}
'

# The C1 layout: an ops-table sequence with its helpers in the cold file.
GOOD_OPS_RUN='
static void c8_refclk_on(const struct c8_ops *o)
{
    uint32_t pinmux = o->rd32(APPL_PINMUX);
    pinmux &= ~APPL_PINMUX_CLK_OUTPUT_IN_OVERRIDE_EN;
    o->wr32(APPL_PINMUX, pinmux);
}

static void c8_perst_release(const struct c8_ops *o)
{
    uint32_t pinmux = o->rd32(APPL_PINMUX);
    pinmux |= APPL_PINMUX_PEX_RST;
    o->wr32(APPL_PINMUX, pinmux);
}

int tegra_pcie_c8_cold_run_ops(const struct c8_ops *ops,
                               const struct c8_cfg *cfg, struct c8_result *res)
{
    if (tegra_pcie_c8_is_powered()) {
        return TEGRA_PCIE_ERR_ALREADY;
    }
    if (ops->pg_set(true) != 0) {
        return -1;
    }
    (void)ops->uphy_set(true);
    (void)ops->clk_set(true);
    (void)ops->rst_apb(false);
    (void)ops->rst_core(false);
    tegra_pcie_c8_vpcie3v3_enable();
    c8_refclk_on(ops);
    ops->wr32(APPL_CTRL, 0);
    c8_perst_release(ops);
    return 0;
}
'

# A direct-call sequence whose steps live in another file (--source, inlined).
GOOD_DIRECT_RUN='
static int c8_power(void)
{
    int rc = bpmp_pg_set_state(TEGRA234_POWER_DOMAIN_PCIEX1A, true);
    rc |= bpmp_clk_enable(TEGRA234_CLK_PEX1_C8_CORE);
    return rc;
}

int tegra_pcie_c8_cold_run_ops(const struct c8_ops *ops,
                               const struct c8_cfg *cfg, struct c8_result *res)
{
    (void)ops;
    if (!tegra_pcie_c8_is_powered()) {
        (void)0;
    }
    if (c8_power() != 0) {
        return -1;
    }
    tegra_pcie_c8_vpcie3v3_enable();
    c8_refclk_on();
    c8_perst_release();
    return 0;
}
'
GOOD_HELPERS='
static inline void appl_write(uint32_t off, uint32_t val)
{
    mmio_write32(APPL_BASE + off, val);
}

void c8_refclk_on(void)
{
    uint32_t v = appl_read(APPL_PINMUX);
    v &= ~APPL_PINMUX_CLK_OUTPUT_IN_OVERRIDE_EN;
    appl_write(APPL_PINMUX, v);
}

void c8_perst_release(void)
{
    uint32_t v = appl_read(APPL_PINMUX);
    v |= APPL_PINMUX_PEX_RST;
    appl_write(APPL_PINMUX, v);
}
'

setup() {  # setup <main> <cold run> <helpers>
    printf '%s\n' "$1" > "$WORK/main.c"
    printf '%s\n%s\n' "$2" "$HOOK_TAIL" > "$WORK/cold.c"
    printf '%s\n' "$3" > "$WORK/helpers.c"
}

# --- pending state --------------------------------------------------------
printf '%s\n' 'void kernel_main(void) { int bpmp_rc = bpmp_init(); }' > "$WORK/main.c"
rm -f "$WORK/cold.c"; : > "$WORK/helpers.c"
run "no cold file and no hook is pending (pass)" 0 "pending"
run "pending fails under --strict" 1 "pending" --strict
printf '%s\n' "$GOOD_MAIN" > "$WORK/main.c"
run "hook in main.c without the cold file fails" 1 "missing, but"

# --- good sequences ------------------------------------------------------
setup "$GOOD_MAIN" "$GOOD_OPS_RUN" ""
run "ops-table cold run (C1 layout) passes" 0 -
run "ops-table cold run passes under --strict" 0 - --strict
setup "$GOOD_MAIN" "$GOOD_DIRECT_RUN" "$GOOD_HELPERS"
run "direct cold run with helpers from --source passes" 0 -

# --- rule 1/2: vpcie3v3 and REFCLK before PERST# deassert ------------------
setup "$GOOD_MAIN" "$GOOD_OPS_RUN" ""
sed -i 's|^    tegra_pcie_c8_vpcie3v3_enable();|    c8_perst_release(ops);\n    tegra_pcie_c8_vpcie3v3_enable();|' "$WORK/cold.c"
run "PERST deassert before vpcie3v3 fails" 1 "perst_deassert .* comes before any vpcie3v3_enable"

setup "$GOOD_MAIN" "$GOOD_OPS_RUN" ""
sed -i 's|^    c8_refclk_on(ops);|    c8_perst_release(ops);\n    c8_refclk_on(ops);|' "$WORK/cold.c"
run "PERST deassert before REFCLK un-override fails" 1 \
    "perst_deassert .* comes before any refclk_unoverride"

setup "$GOOD_MAIN" "$GOOD_DIRECT_RUN" "$GOOD_HELPERS"
sed -i 's|^    c8_refclk_on();|    c8_perst_release();\n    c8_refclk_on();|' "$WORK/cold.c"
run "PERST deassert (--source helper) before REFCLK fails" 1 \
    "perst_deassert .*helpers.c.* comes before any refclk_unoverride"

setup "$GOOD_MAIN" "${GOOD_OPS_RUN/pinmux &= ~APPL_PINMUX_CLK_OUTPUT_IN_OVERRIDE_EN;/pinmux |= APPL_PINMUX_CLK_OUTPUT_IN_OVERRIDE_EN;}" ""
run "REFCLK override set instead of cleared fails" 1 "no refclk_unoverride step"

setup "$GOOD_MAIN" "${GOOD_OPS_RUN/tegra_pcie_c8_vpcie3v3_enable();/}" ""
run "missing vpcie3v3 enable fails" 1 "no vpcie3v3_enable step"

# --- rule 3: power before MMIO, predicate before MMIO --------------------
setup "$GOOD_MAIN" "$GOOD_OPS_RUN" ""
sed -i 's|^    if (ops->pg_set(true) != 0) {|    ops->wr32(APPL_CTRL, 1);\n    if (ops->pg_set(true) != 0) {|' "$WORK/cold.c"
run "wr32 before pg_set(true) fails" 1 "mmio at .* comes before any power_on"

setup "$GOOD_MAIN" "$GOOD_OPS_RUN" ""
sed -i 's|^    if (ops->pg_set(true) != 0) {|    (void)ops->rd8(0);\n    if (ops->pg_set(true) != 0) {|' "$WORK/cold.c"
run "rd8 (P2U / config window) before power-on fails" 1 "mmio at .* comes before any power_on"

setup "$GOOD_MAIN" "$GOOD_OPS_RUN" ""
sed -i 's|^    if (ops->pg_set(true) != 0) {|    c8_refclk_on(ops);\n    if (ops->pg_set(true) != 0) {|' "$WORK/cold.c"
run "helper MMIO before power-on fails" 1 "mmio at .* comes before any power_on"

ops_off="${GOOD_OPS_RUN/ops->pg_set(true)/ops->pg_set(false)}"
setup "$GOOD_MAIN" "${ops_off/ops->clk_set(true)/ops->clk_set(false)}" ""
run "pg_set(false) / clk_set(false) are not power-on" 1 "no power_on step"

setup "$GOOD_MAIN" "${GOOD_OPS_RUN/if (tegra_pcie_c8_is_powered()) \{/if (c8_link_up()) \{}" ""
run "MMIO without the power predicate fails" 1 "before the power predicate"

setup "$GOOD_MAIN" "$GOOD_DIRECT_RUN" "$GOOD_HELPERS"
sed -i 's|^    if (!tegra_pcie_c8_is_powered()) {|    c8_refclk_on();\n    if (!tegra_pcie_c8_is_powered()) {|' "$WORK/cold.c"
run "helper MMIO before the predicate fails" 1 "before the power predicate"

# --- rule 4: hook placement and UEFI-only decision -----------------------
setup "${GOOD_MAIN/int c8_rc = tegra_pcie_c8_boot_hook(bpmp_rc);/}" "$GOOD_OPS_RUN" ""
sed -i 's|^    int bpmp_rc = bpmp_init();|    (void)tegra_pcie_c8_boot_hook(0);\n    int bpmp_rc = bpmp_init();|' "$WORK/main.c"
run "hook before bpmp_init fails" 1 "before bpmp_init"

setup '
void kernel_main(void)
{
    int bpmp_rc = bpmp_init();
    if (boot_source_is_uefi()) {
        (void)tegra_pcie_c8_boot_hook(bpmp_rc);
    }
}' "$GOOD_OPS_RUN" ""
run "hook under a UEFI if in main.c fails" 1 "under the conditional"

setup '
void kernel_main(void)
{
    int bpmp_rc = bpmp_init();
    if (boot_source_is_uefi())
        (void)tegra_pcie_c8_boot_hook(bpmp_rc);
}' "$GOOD_OPS_RUN" ""
run "hook as a braceless if body fails" 1 "braceless"

setup '
void kernel_main(void)
{
    int bpmp_rc = bpmp_init();
    bpmp_rc = 0;
    (void)tegra_pcie_c8_boot_hook(bpmp_rc);
}' "$GOOD_OPS_RUN" ""
run "bpmp result changed before the hook fails" 1 "changed between bpmp_init"

setup '
void kernel_main(void)
{
    int bpmp_rc = bpmp_init();
    (void)tegra_pcie_c8_boot_hook(bpmp_rc);
    (void)tegra_pcie_c8_cold_run(NULL);
}' "$GOOD_OPS_RUN" ""
run "main.c calling the cold-run wrapper fails" 1 "cold entry point directly"

setup '
void kernel_main(void)
{
    int bpmp_rc = bpmp_init();
    (void)tegra_pcie_c8_boot_hook(bpmp_rc);
    (void)tegra_pcie_c8_cold_run_ops(&ops, NULL, NULL);
}' "$GOOD_OPS_RUN" ""
run "main.c calling cold_run_ops fails" 1 "cold entry point directly"

setup "$GOOD_MAIN" "$GOOD_OPS_RUN" ""
sed -i 's|    if (bpmp_rc != 0 \|\| !uefi_boot) {|    if (bpmp_rc != 0) {|' "$WORK/cold.c"
run "decision without the UEFI test fails" 1 "without testing uefi_boot"

setup "$GOOD_MAIN" "$GOOD_OPS_RUN" ""
sed -i 's|    if (bpmp_rc != 0 \|\| !uefi_boot) {|    if (!uefi_boot) {|' "$WORK/cold.c"
run "decision without the bpmp_rc test fails" 1 "without testing bpmp_rc"

setup "$GOOD_MAIN" "$GOOD_OPS_RUN" ""
sed -i 's|    return tegra_pcie_c8_cold_run_ops(ops, NULL, NULL);|    (void)tegra_pcie_c8_cold_run_ops(ops, NULL, NULL);\n    return tegra_pcie_c8_cold_run_ops(ops, NULL, NULL);|' "$WORK/cold.c"
run "decision calling cold_run_ops twice fails" 1 "2 times, expected once"

setup "$GOOD_MAIN" "$GOOD_OPS_RUN" ""
sed -i 's|    return tegra_pcie_c8_cold_run_ops(ops, NULL, NULL);|    return tegra_pcie_c8_cold_run(NULL);|' "$WORK/cold.c"
run "decision calling the real-ops wrapper fails" 1 "calls the wrapper tegra_pcie_c8_cold_run"

setup "$GOOD_MAIN" "$GOOD_OPS_RUN" ""
sed -i 's|bpmp_rc, boot_source_is_uefi());|bpmp_rc, true);|' "$WORK/cold.c"
run "hook not passing boot_source_is_uefi() fails" 1 "does not pass boot_source_is_uefi"

setup "$GOOD_MAIN" "$GOOD_OPS_RUN" ""
sed -i 's|    return tegra_pcie_c8_boot_hook_ops(&tegra_pcie_c8_real_ops, bpmp_rc, boot_source_is_uefi());|    (void)boot_source_is_uefi();\n    return tegra_pcie_c8_cold_run(NULL);|' "$WORK/cold.c"
run "hook calling the cold-run wrapper fails" 1 "calls tegra_pcie_c8_cold_run directly"

if [[ "$fails" -ne 0 ]]; then
    echo "test-check-pcie-c8-cold-order: $fails failure(s)"
    exit 1
fi
echo "test-check-pcie-c8-cold-order: all passed"
