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

expect "outside the bpmp_rc block fails" 1 "outside the bpmp_rc" <<'C'
        int bpmp_rc = bpmp_init();
        if (bpmp_rc == 0) {
            (void)tegra_fan_init();
        }
        if (boot_source_is_uefi()) {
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

if [[ "$fails" -ne 0 ]]; then
    echo "test-check-cam-i2c-cold-order: $fails failure(s)"
    exit 1
fi
echo "test-check-cam-i2c-cold-order: all passed"
