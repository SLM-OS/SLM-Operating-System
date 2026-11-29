#!/bin/bash
#
# test-check-cam-i2c-cold-order.sh - Host-only test for scripts/check-cam-i2c-cold-order.py.
set -euo pipefail

CHECK="$(cd "$(dirname "$0")/.." && pwd)/check-cam-i2c-cold-order.py"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
fails=0

expect() {  # expect <name> <exit status> <grep pattern or "-">; source on stdin
    local name="$1" want="$2" pattern="$3" got=0 output
    cat > "$WORK/main.c"
    output="$(python3 "$CHECK" "$WORK/main.c" 2>&1)" || got=$?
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

expect "main.c's placement passes" 0 - <<'C'
    {
        int bpmp_rc = bpmp_init();
        if (bpmp_rc == 0) {
            (void)tegra_fan_init();
            /* tegra_i2c_cam_cold() in a comment does not count */
            if (boot_source_is_uefi()) {
                int cam_i2c_rc = tegra_i2c_cam_cold();
                if (cam_i2c_rc != 0) {
                    WARN("x");
                }
            }
        }
    }
C

expect "before bpmp_init fails" 1 "before bpmp_init" <<'C'
    int early = tegra_i2c_cam_cold();
    {
        int bpmp_rc = bpmp_init();
        if (bpmp_rc == 0) {
        }
    }
C

expect "without the UEFI guard fails" 1 "boot_source_is_uefi" <<'C'
        int bpmp_rc = bpmp_init();
        if (bpmp_rc == 0) {
            (void)tegra_i2c_cam_cold();
        }
C

expect "outside the bpmp_rc block fails" 1 "outside the block that runs only when bpmp_init" <<'C'
        int bpmp_rc = bpmp_init();
        if (bpmp_rc == 0) {
            (void)tegra_fan_init();
        }
        if (boot_source_is_uefi()) {
            (void)tegra_i2c_cam_cold();
        }
C

expect "compound UEFI condition and another variable name pass" 0 - <<'C'
        int bpmp_status = bpmp_init();
        bool responding = true;
        if (bpmp_status == 0) {
            if (responding && boot_source_is_uefi()) {
                (void)tegra_i2c_cam_cold();
            }
        }
C

expect "if (bpmp_init() == 0) gate passes" 0 - <<'C'
        if (bpmp_init() == 0) {
            if (boot_source_is_uefi() && cam_enabled) {
                (void)tegra_i2c_cam_cold();
            }
        }
C

expect "closed UEFI block before the call fails" 1 "boot_source_is_uefi" <<'C'
        int bpmp_rc = bpmp_init();
        if (bpmp_rc == 0) {
            if (boot_source_is_uefi()) {
                emc_hold_boot_begin();
            }
            (void)tegra_i2c_cam_cold();
        }
C

expect "missing call fails" 1 "found 0" <<'C'
        int bpmp_rc = bpmp_init();
        if (bpmp_rc == 0) {
        }
C

expect "two calls fail" 1 "found 2" <<'C'
        int bpmp_rc = bpmp_init();
        if (bpmp_rc == 0) {
            if (boot_source_is_uefi()) {
                (void)tegra_i2c_cam_cold();
                (void)tegra_i2c_cam_cold();
            }
        }
C

# --cold / --imx219 rules. A main.c that passes, reused below.
cat > "$WORK/good_main.c" <<'C'
        int bpmp_rc = bpmp_init();
        if (bpmp_rc == 0) {
            if (boot_source_is_uefi()) {
                (void)tegra_i2c_cam_cold();
            }
        }
C

expect_extra() {  # expect_extra <name> <flag> <exit> <pattern or "-">; file on stdin
    local name="$1" flag="$2" want="$3" pattern="$4" got=0 output
    cat > "$WORK/extra.c"
    output="$(python3 "$CHECK" "$WORK/good_main.c" "$flag" "$WORK/extra.c" 2>&1)" || got=$?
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

expect_extra "cold sequence through ops passes" --cold 0 - <<'C'
int tegra_i2c_cold_run(const struct tegra_i2c_cold_ops *ops,
                       struct tegra_i2c_bus *bus,
                       struct tegra_i2c_cold_result *result)
{
    if (ops->bpmp_init() != 0) {
        return -10;
    }
    int rc = ops->clk_set_parent(bus->clk_id, bus->parent_clk_id, &parent);
    rc = ops->init(bus);   /* tegra_i2c_init( in a comment is fine */
    return rc;
}
int tegra_i2c_bring_up_ops(const struct tegra_i2c_cold_ops *ops,
                           struct tegra_i2c_bus *bus, bool uefi_boot,
                           struct tegra_i2c_cold_result *result)
{
    if (uefi_boot && !tegra_i2c_bus_is_powered(bus)) {
        return tegra_i2c_cold_run(ops, bus, result);
    }
    return ops->init(bus);
}
C

expect_extra "direct tegra_i2c_init before set_parent fails" --cold 1 "calls tegra_i2c_init" <<'C'
int tegra_i2c_cold_run(const struct tegra_i2c_cold_ops *ops,
                       struct tegra_i2c_bus *bus,
                       struct tegra_i2c_cold_result *result)
{
    (void)tegra_i2c_init(bus);
    int rc = ops->clk_set_parent(bus->clk_id, bus->parent_clk_id, &parent);
    return rc;
}
int tegra_i2c_bring_up_ops(const struct tegra_i2c_cold_ops *ops,
                           struct tegra_i2c_bus *bus, bool uefi_boot,
                           struct tegra_i2c_cold_result *result)
{
    return ops->init(bus);
}
C

expect_extra "direct bpmp call in bring_up fails" --cold 1 "calls bpmp_clk_enable" <<'C'
int tegra_i2c_cold_run(const struct tegra_i2c_cold_ops *ops,
                       struct tegra_i2c_bus *bus,
                       struct tegra_i2c_cold_result *result)
{
    return ops->init(bus);
}
int tegra_i2c_bring_up_ops(const struct tegra_i2c_cold_ops *ops,
                           struct tegra_i2c_bus *bus, bool uefi_boot,
                           struct tegra_i2c_cold_result *result)
{
    (void)bpmp_clk_enable(bus->clk_id);
    return ops->init(bus);
}
C

expect_extra "power_on through tegra_i2c_cam_bring_up passes" --imx219 0 - <<'C'
int imx219_power_on(void)
{
    int rc = tegra_i2c_cam_bring_up();
    if (rc != 0) {
        return -1;
    }
    return 0;
}
C

expect_extra "power_on calling tegra_i2c_init directly fails" --imx219 1 "calls tegra_i2c_init" <<'C'
int imx219_power_on(void)
{
    int rc;
    if (false) {
        rc = tegra_i2c_cam_bring_up();
    } else {
        rc = tegra_i2c_init(&tegra_i2c_cam_bus);
    }
    return rc;
}
C

expect_extra "power_on without the bring-up call fails" --imx219 1 "0 times" <<'C'
int imx219_power_on(void)
{
    return 0;
}
C

if [[ "$fails" -ne 0 ]]; then
    echo "test-check-cam-i2c-cold-order: $fails failure(s)"
    exit 1
fi
echo "test-check-cam-i2c-cold-order: all passed"
