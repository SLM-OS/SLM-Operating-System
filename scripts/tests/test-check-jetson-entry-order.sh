#!/bin/bash
#
# test-check-jetson-entry-order.sh - Host-only test for scripts/check-jetson-entry-order.py.
set -euo pipefail

CHECK="$(cd "$(dirname "$0")/.." && pwd)/check-jetson-entry-order.py"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
fails=0

# A refusal function that passes, appended to every kernel_main variant
# unless the case replaces it.
GOOD_REFUSE='
static void jetson_refuse_unsupported_entry(void)
{
    if (boot_entry_supported(slmos_boot_source)) {
        return;
    }
    print_boot_banner();
    if (slmos_boot_source == BOOT_SOURCE_DIRECT) {
        uart_puts("unsupported entry: Jetson boots UEFI-direct only "
                  "(boot source: direct load); halting\n");
    } else {
        uart_printf("unsupported entry: Jetson boots UEFI-direct only "
                    "(boot source: unknown %u); halting\n",
                    (unsigned)slmos_boot_source);
    }
    __asm__ volatile("msr daifset, #0xf\n\tisb" ::: "memory");
    for (;;) {
        __asm__ volatile("wfe" ::: "memory");
    }
}
'

run() {  # run <name> <exit status> <grep pattern or "-">; main.c on stdin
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

expect() {  # expect <name> <exit> <pattern>; kernel_main on stdin, good refusal appended
    { echo "$GOOD_REFUSE"; cat; } | run "$@"
}

expect "main.c's placement passes" 0 - <<'C'
void kernel_main(void *dtb)
{
#if defined(PLATFORM_JETSON_ORIN_NANO)
    disable_watchdog();
#endif
    /* Initialize UART for debug output */
    uart_init();

#if defined(PLATFORM_JETSON_ORIN_NANO)
    /* refuse before the first init stage */
    jetson_refuse_unsupported_entry();
#endif

    fdt_info_t fdt_info = {0};
    int dtb_ret = dtb_parse(dtb, &fdt_info);
    vmm_init();
    pmm_init();
}
C

expect "refusal before uart_init fails" 1 "before uart_init" <<'C'
void kernel_main(void *dtb)
{
#if defined(PLATFORM_JETSON_ORIN_NANO)
    jetson_refuse_unsupported_entry();
#endif
    uart_init();
    int dtb_ret = dtb_parse(dtb, &fdt_info);
}
C

expect "refusal after dtb_parse fails" 1 "after dtb_parse" <<'C'
void kernel_main(void *dtb)
{
    uart_init();
    int dtb_ret = dtb_parse(dtb, &fdt_info);
#if defined(PLATFORM_JETSON_ORIN_NANO)
    jetson_refuse_unsupported_entry();
#endif
}
C

expect "code between uart_init and the refusal fails" 1 "code between uart_init" <<'C'
void kernel_main(void *dtb)
{
    uart_init();
    bpmp_ping();
#if defined(PLATFORM_JETSON_ORIN_NANO)
    jetson_refuse_unsupported_entry();
#endif
    int dtb_ret = dtb_parse(dtb, &fdt_info);
}
C

expect "init stage before the refusal fails" 1 "vmm_init\\(\\) runs before" <<'C'
void kernel_main(void *dtb)
{
    vmm_init();
    uart_init();
#if defined(PLATFORM_JETSON_ORIN_NANO)
    jetson_refuse_unsupported_entry();
#endif
    int dtb_ret = dtb_parse(dtb, &fdt_info);
}
C

expect "missing refusal fails" 1 "found 0" <<'C'
void kernel_main(void *dtb)
{
    uart_init();
    int dtb_ret = dtb_parse(dtb, &fdt_info);
}
C

expect "two refusal calls fail" 1 "found 2" <<'C'
void kernel_main(void *dtb)
{
    uart_init();
#if defined(PLATFORM_JETSON_ORIN_NANO)
    jetson_refuse_unsupported_entry();
    jetson_refuse_unsupported_entry();
#endif
    int dtb_ret = dtb_parse(dtb, &fdt_info);
}
C

expect "refusal in a comment does not count" 1 "found 0" <<'C'
void kernel_main(void *dtb)
{
    uart_init();
    /* jetson_refuse_unsupported_entry(); */
    int dtb_ret = dtb_parse(dtb, &fdt_info);
}
C

expect "refusal under an if fails" 1 "inside a block" <<'C'
void kernel_main(void *dtb)
{
    uart_init();
#if defined(PLATFORM_JETSON_ORIN_NANO)
    if (!boot_source_is_uefi()) {
        jetson_refuse_unsupported_entry();
    }
#endif
    int dtb_ret = dtb_parse(dtb, &fdt_info);
}
C

expect "braceless if fails" 1 "code between uart_init|without a statement end" <<'C'
void kernel_main(void *dtb)
{
    uart_init();
#if defined(PLATFORM_JETSON_ORIN_NANO)
    if (x)
        jetson_refuse_unsupported_entry();
#endif
    int dtb_ret = dtb_parse(dtb, &fdt_info);
}
C

expect "refusal outside the Jetson #if fails" 1 "PLATFORM_JETSON_ORIN_NANO" <<'C'
void kernel_main(void *dtb)
{
    uart_init();
    jetson_refuse_unsupported_entry();
    int dtb_ret = dtb_parse(dtb, &fdt_info);
}
C

expect "refusal under #if 0 fails" 1 "PLATFORM_JETSON_ORIN_NANO" <<'C'
void kernel_main(void *dtb)
{
    uart_init();
#if 0
    jetson_refuse_unsupported_entry();
#endif
    int dtb_ret = dtb_parse(dtb, &fdt_info);
}
C

expect "refusal in an #else of the Jetson #if fails" 1 "PLATFORM_JETSON_ORIN_NANO" <<'C'
void kernel_main(void *dtb)
{
    uart_init();
#if defined(PLATFORM_JETSON_ORIN_NANO)
#else
    jetson_refuse_unsupported_entry();
#endif
    int dtb_ret = dtb_parse(dtb, &fdt_info);
}
C

expect "refusal as part of an expression fails" 1 "statement of its own" <<'C'
void kernel_main(void *dtb)
{
    uart_init();
#if defined(PLATFORM_JETSON_ORIN_NANO)
    (void)(x && (jetson_refuse_unsupported_entry(), 1));
#endif
    int dtb_ret = dtb_parse(dtb, &fdt_info);
}
C

GOOD_MAIN='
void kernel_main(void *dtb)
{
    uart_init();
#if defined(PLATFORM_JETSON_ORIN_NANO)
    jetson_refuse_unsupported_entry();
#endif
    int dtb_ret = dtb_parse(dtb, &fdt_info);
}
'

refusal() {  # refusal <name> <exit> <pattern>; refusal function on stdin
    { echo "$GOOD_MAIN"; cat; } | run "$@"
}

refusal "refusal that skips the decision fails" 1 "does not test boot_entry_supported" <<'C'
static void jetson_refuse_unsupported_entry(void)
{
    if (boot_source_is_uefi()) {
        return;
    }
    uart_puts("unsupported entry: Jetson boots UEFI-direct only (boot source: direct load); halting\n");
    __asm__ volatile("msr daifset, #0xf" ::: "memory");
    for (;;) {
        __asm__ volatile("wfe");
    }
}
C

refusal "refusal that resets via PSCI fails" 1 "calls psci_system_reset|mentions psci" <<'C'
static void jetson_refuse_unsupported_entry(void)
{
    if (boot_entry_supported(slmos_boot_source)) {
        return;
    }
    uart_puts("unsupported entry: Jetson boots UEFI-direct only (boot source: direct load); halting\n");
    psci_system_reset();
    __asm__ volatile("msr daifset, #0xf" ::: "memory");
    for (;;) {
        __asm__ volatile("wfe");
    }
}
C

refusal "refusal without the DAIF mask fails" 1 "does not mask DAIF" <<'C'
static void jetson_refuse_unsupported_entry(void)
{
    if (boot_entry_supported(slmos_boot_source)) {
        return;
    }
    uart_puts("unsupported entry: Jetson boots UEFI-direct only (boot source: direct load); halting\n");
    for (;;) {
        __asm__ volatile("wfe");
    }
}
C

refusal "refusal without the line fails" 1 "does not print the refusal line" <<'C'
static void jetson_refuse_unsupported_entry(void)
{
    if (boot_entry_supported(slmos_boot_source)) {
        return;
    }
    __asm__ volatile("msr daifset, #0xf" ::: "memory");
    for (;;) {
        __asm__ volatile("wfe");
    }
}
C

refusal "refusal that spins without wfe fails" 1 "does not loop on wfe" <<'C'
static void jetson_refuse_unsupported_entry(void)
{
    if (boot_entry_supported(slmos_boot_source)) {
        return;
    }
    uart_puts("unsupported entry: Jetson boots UEFI-direct only (boot source: direct load); halting\n");
    __asm__ volatile("msr daifset, #0xf" ::: "memory");
    for (;;) {
    }
}
C

refusal "refusal that touches other hardware fails" 1 "calls bpmp_init" <<'C'
static void jetson_refuse_unsupported_entry(void)
{
    if (boot_entry_supported(slmos_boot_source)) {
        return;
    }
    (void)bpmp_init();
    uart_puts("unsupported entry: Jetson boots UEFI-direct only (boot source: direct load); halting\n");
    __asm__ volatile("msr daifset, #0xf" ::: "memory");
    for (;;) {
        __asm__ volatile("wfe");
    }
}
C

{ echo "$GOOD_MAIN"; } | run "missing refusal definition fails" 1 "definition not found"

if [[ "$fails" -ne 0 ]]; then
    echo "test-check-jetson-entry-order: $fails failure(s)"
    exit 1
fi
echo "test-check-jetson-entry-order: all passed"
