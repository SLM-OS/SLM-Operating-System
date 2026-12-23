#!/bin/bash
#
# test-check-emc-rate-path.sh - Host-only test for scripts/check-emc-rate-path.py.
set -euo pipefail

CHECK="$(cd "$(dirname "$0")/.." && pwd)/check-emc-rate-path.py"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
fails=0

expect() {  # expect <name> <exit status> <grep pattern or "-">; source on stdin
    # SRC names the file, for the rules that depend on it.
    local name="$1" want="$2" pattern="$3" got=0 output file="$WORK/${SRC:-src.c}"
    cat > "$file"
    output="$(python3 "$CHECK" "$file" 2>&1)" || got=$?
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

# The post-xhci request main.c made before #1161.
expect "main.c's MRQ_CLK request fails" 1 "src.c:3: EMC rate set through MRQ_CLK" <<'C'
        if (boot_source_is_uefi()) {
            uint64_t before = 0, after = 0;
            int emc_rc = bpmp_clk_set_rate(TEGRA234_CLK_EMC,
                                           TEGRA234_EMC_MAX_HZ, &after);
        }
C

expect "the shell's old clocks emc request fails" 1 "src.c:2:" <<'C'
        uint64_t got = 0;
        int rc = bpmp_clk_set_rate(TEGRA234_CLK_EMC,
                                   (uint64_t)mhz * 1000000u, &got);
C

expect "slm_prog's local id fails" 1 "src.c:1:" <<'C'
int rc = bpmp_clk_set_rate( T234_CLK_EMC , 3199000000u, &got);
C

expect "the bare id fails" 1 "src.c:1:" <<'C'
int rc = bpmp_clk_set_rate(31u, 3199000000u, NULL);
C

SRC=emc_hold.c expect "emc_hold.c's floor passes" 0 - <<'C'
int rc = bpmp_emc_floor_khz(BPMP_BWMGR_CLIENT_CPU_CLUSTER0, 3199000u, &got);
C

# slm_prog.c asked for this one until #39, and it kept the EMC up for good.
expect "another client's floor fails" 1 "src.c:1: bpmp_emc_floor_khz.*governor" <<'C'
int rc = bpmp_emc_floor_khz(BPMP_BWMGR_CLIENT_GPU, 3199000u, &set);
C

SRC=cpu_boost_tegra.c expect "the governor's target passes" 0 - <<'C'
return emc_hold_set_target(hz, NULL);
C

expect "a target set beside the governor fails" 1 "src.c:2: emc_hold_set_target" <<'C'
        uint64_t got = 0;
        int rc = emc_hold_set_target((uint64_t)mhz * 1000000u, &got);
C

wiring() {  # wiring <name> <exit status> <grep pattern or "-"> <main.c body> <fan body>
    local got=0 output
    mkdir -p "$WORK/kernel/src" "$WORK/kernel/drivers"
    printf '%s\n' "$4" > "$WORK/kernel/src/main.c"
    printf '%s\n' "$5" > "$WORK/kernel/drivers/tegra_fan.c"
    output="$(python3 "$CHECK" "$WORK/kernel" 2>&1)" || got=$?
    if [[ "$got" != "$2" ]] || { [[ "$3" != "-" ]] && ! grep -qE "$3" <<<"$output"; }; then
        echo "FAIL: $1: exit $got, wanted $2 and '$3'"; echo "$output"
        fails=$((fails + 1))
    else
        echo "PASS: $1"
    fi
}

MAIN='emc_hold_boot_end(); tegra_fan_start(); c = cpu_boost_tegra_config(); cpu_boost_start(c);'
FAN='for (;;) { emc_hold_runtime_check(); cpu_boost_keepalive(); task_sleep_ms(n); }'
wiring "governor started and kept alive" 0 - "$MAIN" "$FAN"
wiring "governor started before boot is over" 1 "main.c: no .*emc_hold_boot_end" \
    'c = cpu_boost_tegra_config(); cpu_boost_start(c); tegra_fan_start(); emc_hold_boot_end();' "$FAN"
wiring "governor not started" 1 "main.c: no cpu_boost_start" \
    'emc_hold_boot_end(); tegra_fan_start(); c = cpu_boost_tegra_config(); /* cpu_boost_start(c) */' "$FAN"
wiring "governor not kept alive" 1 "tegra_fan.c: no cpu_boost_keepalive" "$MAIN" \
    'for (;;) { emc_hold_runtime_check(); task_sleep_ms(n); } cpu_boost_start();'

expect "reading the rate passes" 0 - <<'C'
(void)bpmp_clk_get_rate(TEGRA234_CLK_EMC, &before);
C

expect "other clocks pass" 0 - <<'C'
int rrc = bpmp_clk_set_rate(id, GA10B_COLD_CLK_RATE_MAX_HZ, &actual);
int r2 = bpmp_clk_set_rate(TEGRA234_CLK_PWM3, want, &got);
int r3 = bpmp_clk_set_rate(310, want, &got);
C

expect "a comment passes" 0 - <<'C'
/* never bpmp_clk_set_rate(TEGRA234_CLK_EMC, ...) here */
// nor bpmp_clk_set_rate(T234_CLK_EMC, x, y)
C

if [[ "$fails" -ne 0 ]]; then
    echo "test-check-emc-rate-path: $fails failure(s)"
    exit 1
fi
echo "test-check-emc-rate-path: all passed"
