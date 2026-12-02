#!/bin/bash
#
# test-check-c8-guard.sh - Host-only test for scripts/check-c8-guard.py (#25).
# Runs the check on the real tree, then on copies of one file with one
# rule broken, and on a fixture tree with a C8 window named outside the
# guarded drivers.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
CHECK="$ROOT/scripts/check-c8-guard.py"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
fails=0

result() {  # result <name> <want> <got> <pattern> <output>
    local name="$1" want="$2" got="$3" pattern="$4" output="$5"
    if [[ "$got" != "$want" ]]; then
        echo "FAIL: $name: exit $got, wanted $want"; echo "$output"
        fails=$((fails + 1))
    elif [[ "$pattern" != "-" ]] && ! grep -qE -- "$pattern" <<<"$output"; then
        echo "FAIL: $name: no match for '$pattern'"; echo "$output"
        fails=$((fails + 1))
    else
        echo "PASS: $name"
    fi
}

# expect <name> <which: shell|rtl|main> <exit> <pattern> <perl substitution>
expect() {
    local name="$1" which="$2" want="$3" pattern="$4" edit="$5" got=0 output src
    case "$which" in
        shell) src="$ROOT/kernel/src/shell_sys.c" ;;
        rtl)   src="$ROOT/kernel/drivers/eth_rtl8169.c" ;;
        main)  src="$ROOT/kernel/src/main.c" ;;
    esac
    perl -0pe "$edit" "$src" > "$WORK/$which.c"
    if cmp -s "$src" "$WORK/$which.c"; then
        echo "FAIL: $name: the edit changed nothing (source drifted?)"
        fails=$((fails + 1))
        return
    fi
    output="$(python3 "$CHECK" --root "$ROOT" "--$which" "$WORK/$which.c" 2>&1)" || got=$?
    result "$name" "$want" "$got" "$pattern" "$output"
}

got=0; output="$(python3 "$CHECK" --root "$ROOT" 2>&1)" || got=$?
result "the tree passes" 0 "$got" - "$output"

expect "rtldiag without its guard fails" shell 1 "cmd_rtldiag: .*rtl8169_" \
    's/int guard_rc = pcie_c8_mmio_guard\("rtldiag"\);/int guard_rc = PCIE_C8_OK;/'
expect "pcietrain without the bring-up guard fails" shell 1 "cmd_pcietrain: .*bpmp_init" \
    's/int guard_rc = pcie_c8_bringup_guard\("pcietrain"\);/int guard_rc = PCIE_C8_OK;/'
expect "pcietrain reading registers before the mmio guard fails" shell 1 \
    "cmd_pcietrain: .*pcie_tegra_read_snapshot" \
    's/guard_rc = pcie_c8_mmio_guard\("pcietrain"\);/guard_rc = PCIE_C8_OK;/'
expect "refresh without its check fails" rtl 1 "rtl8169_refresh_rc_state: .*appl_read32" \
    's/if \(pcie_c8_mmio_check\(\) != PCIE_C8_OK \|\|/if (0 ||/'
expect "an unconditional rtl8169_register fails" main 1 "not the body" \
    's/if \(pcie_c8_nic_boot_hook\(bpmp_is_available\(\)\) == PCIE_C8_OK\) \{/{/'
expect "a second rtl8169_register fails" main 1 "called 2 times" \
    's/(emc_hold_boot_step\("cdc_ecm_probe"\);)/$1\n        rtl8169_register();/'

# Fixture tree: a stray APPL read outside the guarded drivers.
mkdir -p "$WORK/tree/kernel/src" "$WORK/tree/kernel/drivers"
cp "$ROOT/kernel/src/shell_sys.c" "$ROOT/kernel/src/main.c" "$WORK/tree/kernel/src/"
cp "$ROOT/kernel/drivers/eth_rtl8169.c" "$WORK/tree/kernel/drivers/"
printf 'unsigned f(void) { return *(volatile unsigned *)(0x140a0000UL + 0xd0); }\n' \
    > "$WORK/tree/kernel/drivers/stray.c"
got=0; output="$(python3 "$CHECK" --root "$WORK/tree" 2>&1)" || got=$?
result "a raw APPL address outside the drivers fails" 1 "$got" "stray.c:1: .*0x140a0000" "$output"
printf 'unsigned g(void) { return *(volatile unsigned *)(TEGRA_PCIE_C8_DBI_BASE); }\n' \
    > "$WORK/tree/kernel/drivers/stray.c"
got=0; output="$(python3 "$CHECK" --root "$WORK/tree" 2>&1)" || got=$?
result "a C8 macro outside the drivers fails" 1 "$got" "stray.c:1: .*TEGRA_PCIE_C8_DBI_BASE" "$output"
printf '/* 0x140a0000 is APPL */\nint h;\n' > "$WORK/tree/kernel/drivers/stray.c"
got=0; output="$(python3 "$CHECK" --root "$WORK/tree" 2>&1)" || got=$?
result "an address in a comment passes" 0 "$got" - "$output"

if [[ $fails -ne 0 ]]; then
    echo "$fails failure(s)"
    exit 1
fi
echo "all passed"
