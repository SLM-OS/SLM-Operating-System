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
        }
        /* tegra_i2c_cam_boot_hook(x) in a comment does not count */
        int cam_i2c_rc = tegra_i2c_cam_boot_hook(bpmp_rc);
        if (cam_i2c_rc < 0) {
            WARN("x");
        }
    }
C

expect "another result variable name passes" 0 - <<'C'
        int st = bpmp_init();
        (void)tegra_i2c_cam_boot_hook(st);
C

expect "hook before bpmp_init fails" 1 "before bpmp_init" <<'C'
    (void)tegra_i2c_cam_boot_hook(0);
    int bpmp_rc = bpmp_init();
C

expect "hook not given bpmp_init's result fails" 1 "statement of its own" <<'C'
        int bpmp_rc = bpmp_init();
        (void)tegra_i2c_cam_boot_hook(0);
C

expect "hook under a UEFI if fails" 1 "under the conditional" <<'C'
        int bpmp_rc = bpmp_init();
        if (!boot_source_is_uefi()) {
            (void)tegra_i2c_cam_boot_hook(bpmp_rc);
        }
C

expect "hook in a same-line else fails" 1 "under the conditional" <<'C'
        int bpmp_rc = bpmp_init();
        if (bpmp_rc == 0) {
            x();
        } else {
            (void)tegra_i2c_cam_boot_hook(bpmp_rc);
        }
C

expect "direct tegra_i2c_cold_run in main.c fails" 1 "cold entry point directly" <<'C'
        int bpmp_rc = bpmp_init();
        (void)tegra_i2c_cam_boot_hook(bpmp_rc);
        if (boot_source_is_uefi()) {
            (void)tegra_i2c_cold_run(ops, &tegra_i2c_cam_bus, &r);
        }
C

expect "same-line braced if fails" 1 "statement of its own" <<'C'
        int bpmp_rc = bpmp_init();
        if (!boot_source_is_uefi()) { rc = tegra_i2c_cam_boot_hook(bpmp_rc); }
C

expect "braceless if fails" 1 "braceless" <<'C'
        int bpmp_rc = bpmp_init();
        if (!boot_source_is_uefi())
            rc = tegra_i2c_cam_boot_hook(bpmp_rc);
C

expect "braceless else fails" 1 "braceless" <<'C'
        int bpmp_rc = bpmp_init();
        if (x) {
            y();
        } else
            (void)tegra_i2c_cam_boot_hook(bpmp_rc);
C

expect "&& short-circuit fails" 1 "statement of its own" <<'C'
        int bpmp_rc = bpmp_init();
        (void)(boot_source_is_uefi() && tegra_i2c_cam_boot_hook(bpmp_rc));
C

expect "ternary fails" 1 "statement of its own" <<'C'
        int bpmp_rc = bpmp_init();
        int rc = cond ? 1 : tegra_i2c_cam_boot_hook(bpmp_rc);
C

expect "reassigned result fails" 1 "changed between bpmp_init" <<'C'
        int bpmp_rc = bpmp_init();
        bpmp_rc = boot_source_is_uefi() ? -1 : 0;
        int rc = tegra_i2c_cam_boot_hook(bpmp_rc);
C

expect "compound-assigned result fails" 1 "changed between bpmp_init" <<'C'
        int bpmp_rc = bpmp_init();
        bpmp_rc |= flag;
        int rc = tegra_i2c_cam_boot_hook(bpmp_rc);
C

expect "#if 0 around the call fails" 1 "inside a #if" <<'C'
        int bpmp_rc = bpmp_init();
#if 0
        int rc = tegra_i2c_cam_boot_hook(bpmp_rc);
#endif
C

expect "closed #if before the call and == compare pass" 0 - <<'C'
        int bpmp_rc = bpmp_init();
#if defined(X)
        foo();
#endif
        if (bpmp_rc == 0) {
            bar();
        }
        int rc = tegra_i2c_cam_boot_hook(bpmp_rc);
C

expect "braceless if with a two-line condition fails" 1 "braceless" <<'C'
        int bpmp_rc = bpmp_init();
        if (!boot_source_is_uefi() &&
            bpmp_rc == 0)
            (void)tegra_i2c_cam_boot_hook(bpmp_rc);
C

expect "Allman if with { on its own line fails" 1 "under the conditional" <<'C'
        int bpmp_rc = bpmp_init();
        if (!boot_source_is_uefi())
        {
            (void)tegra_i2c_cam_boot_hook(bpmp_rc);
        }
C

expect "&& compare on the result passes" 0 - <<'C'
        int bpmp_rc = bpmp_init();
        if (a && bpmp_rc == 0) {
            b();
        }
        const int cam_i2c_rc = tegra_i2c_cam_boot_hook(bpmp_rc);
C

expect "address of the result fails" 1 "changed between bpmp_init" <<'C'
        int bpmp_rc = bpmp_init();
        poke(&bpmp_rc);
        int rc = tegra_i2c_cam_boot_hook(bpmp_rc);
C

expect "missing hook fails" 1 "found 0" <<'C'
        int bpmp_rc = bpmp_init();
C

expect "two hook calls fail" 1 "found 2" <<'C'
        int bpmp_rc = bpmp_init();
        (void)tegra_i2c_cam_boot_hook(bpmp_rc);
        (void)tegra_i2c_cam_boot_hook(bpmp_rc);
C

# --cold / --imx219 rules. A main.c that passes, reused below.
cat > "$WORK/good_main.c" <<'C'
        int bpmp_rc = bpmp_init();
        (void)tegra_i2c_cam_boot_hook(bpmp_rc);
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
int tegra_i2c_cam_boot_hook_ops(const struct tegra_i2c_cold_ops *ops,
                                struct tegra_i2c_bus *bus, int bpmp_rc, bool uefi_boot,
                                struct tegra_i2c_cold_result *result)
{
    if (bpmp_rc != 0 || !uefi_boot) {
        return 1;
    }
    return tegra_i2c_cold_run(ops, bus, result);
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

# --imx219: one bring-up path. A good imx219_cam_bus_check /
# imx219_cam_bus_bring_up pair, appended to the power-on variants below.
GOOD_TAIL='
static int imx219_cam_bus_bring_up(void)
{
    return tegra_i2c_cam_bring_up();
}

static int imx219_cam_bus_check(void)
{
    if (tegra_i2c_bus_is_powered(&tegra_i2c_cam_bus)) {
        return 0;
    }
    if (__atomic_load_n(&imx219_cam_bus_wedged, __ATOMIC_ACQUIRE)) {
        return -7;
    }
    int init_rc = imx219_cam_bus_bring_up();
    return init_rc;
}
'

{ cat <<'C'; echo "$GOOD_TAIL"; } | expect_extra "power_on through imx219_cam_bus_check passes" --imx219 0 -
int imx219_power_on(void)
{
    int rc = imx219_cam_bus_check();
    if (rc != 0) {
        return -1;
    }
    return 0;
}
C

{ cat <<'C'; echo "$GOOD_TAIL"; } | expect_extra "a locking wrapper over power_on_hw passes" --imx219 0 -
int imx219_power_on(void)
{
    if (imx219_session_lock(&imx219_sess) != 0) {
        return -103;
    }
    int rc = imx219_power_on_locked();
    imx219_session_unlock(&imx219_sess);
    return rc;
}

static int imx219_power_on_hw(void)
{
    int rc = imx219_cam_bus_check();
    return rc;
}
C

{ cat <<'C'; echo "$GOOD_TAIL"; } | expect_extra "power_on_hw calling tegra_i2c_cam_bring_up directly fails" --imx219 1 "imx219_power_on_hw calls tegra_i2c_cam_bring_up\\(\\) directly"
int imx219_power_on(void)
{
    return imx219_power_on_locked();
}

static int imx219_power_on_hw(void)
{
    int rc = tegra_i2c_bus_is_powered(&tegra_i2c_cam_bus)
           ? 0 : imx219_cam_bus_is_wedged() ? -7 : tegra_i2c_cam_bring_up();
    return rc;
}
C

{ cat <<'C'; echo "$GOOD_TAIL"; } | expect_extra "power_on calling tegra_i2c_init directly fails" --imx219 1 "calls tegra_i2c_init"
int imx219_power_on(void)
{
    int rc = imx219_cam_bus_check();
    if (rc != 0) {
        rc = tegra_i2c_init(&tegra_i2c_cam_bus);
    }
    return rc;
}
C

{ cat <<'C'; echo "$GOOD_TAIL"; } | expect_extra "power_on_hw without the bus check fails" --imx219 1 "imx219_power_on_hw calls imx219_cam_bus_check\\(\\) 0 times"
int imx219_power_on(void)
{
    return imx219_power_on_locked();
}

static int imx219_power_on_hw(void)
{
    return 0;
}
C

{ cat <<'C'; echo "$GOOD_TAIL"; } | expect_extra "the check in the wrapper instead of power_on_hw fails" --imx219 1 "imx219_power_on calls imx219_cam_bus_check\\(\\) 1 times"
int imx219_power_on(void)
{
    (void)imx219_cam_bus_check();
    return imx219_power_on_locked();
}

static int imx219_power_on_hw(void)
{
    return imx219_cam_bus_check();
}
C

expect_extra "a bus check that skips the wedged flag fails" --imx219 1 "without testing imx219_cam_bus_wedged" <<'C'
int imx219_power_on(void)
{
    return imx219_cam_bus_check();
}

static int imx219_cam_bus_bring_up(void)
{
    return tegra_i2c_cam_bring_up();
}

static int imx219_cam_bus_check(void)
{
    if (tegra_i2c_bus_is_powered(&tegra_i2c_cam_bus)) {
        return 0;
    }
    int init_rc = imx219_cam_bus_bring_up();
    if (init_rc == -4) {
        __atomic_store_n(&imx219_cam_bus_wedged, true, __ATOMIC_RELEASE);
    }
    return init_rc;
}
C

expect_extra "a bus check that reaches tegra_i2c_cam_bring_up directly fails" --imx219 1 "imx219_cam_bus_check calls tegra_i2c_cam_bring_up\\(\\) directly" <<'C'
int imx219_power_on(void)
{
    return imx219_cam_bus_check();
}

static int imx219_cam_bus_bring_up(void)
{
    return tegra_i2c_cam_bring_up();
}

static int imx219_cam_bus_check(void)
{
    if (__atomic_load_n(&imx219_cam_bus_wedged, __ATOMIC_ACQUIRE)) {
        return -7;
    }
    (void)imx219_cam_bus_bring_up();
    return tegra_i2c_cam_bring_up();
}
C

{ cat <<'C'; echo "$GOOD_TAIL"; } | expect_extra "a second tegra_i2c_cam_bring_up caller in the file fails" --imx219 1 "called outside imx219_cam_bus_bring_up"
int imx219_power_on(void)
{
    return imx219_cam_bus_check();
}

int imx219_retry_bus(void)
{
    return tegra_i2c_cam_bring_up();
}
C

if [[ "$fails" -ne 0 ]]; then
    echo "test-check-cam-i2c-cold-order: $fails failure(s)"
    exit 1
fi
echo "test-check-cam-i2c-cold-order: all passed"
