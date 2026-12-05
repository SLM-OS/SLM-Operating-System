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

# The inputs go through a file, not a pipe: `... | run` would run `run`
# in a subshell, and its fails increment would be lost.
expect() {  # expect <name> <exit> <pattern>; kernel_main on stdin, good refusal appended
    { echo "$GOOD_REFUSE"; cat; } > "$WORK/in.c"
    run "$@" < "$WORK/in.c"
}

expect "main.c's placement passes" 0 - <<'C'
void kernel_main(void *dtb)
{
    slmos_ts_kernel_entry = slmos_read_counter();
#if defined(PLATFORM_JETSON_ORIN_NANO)
    __asm__ volatile(
        "clrex\n"       /* Clear exclusive monitor */
        "sevl\n"
        "wfe\n"
        ::: "memory"
    );
    {
        volatile uint32_t *wdt_unlock = (volatile uint32_t *)(WDT_BASE + WDT_UNLOCK);
        volatile uint32_t *wdt_cmd = (volatile uint32_t *)(WDT_BASE + WDT_CMD);
        *wdt_unlock = WDT_UNLOCK_PATTERN;
        __asm__ volatile("dsb sy" ::: "memory");
        *wdt_cmd = WDT_CMD_DISABLE;
        __asm__ volatile("dsb sy" ::: "memory");
    }
#endif /* PLATFORM_JETSON_ORIN_NANO */
#define JETSON_EARLY_UART_TEST 0
#if JETSON_EARLY_UART_TEST
    early_uart_probe();
#endif
#if defined(PLATFORM_RASPI5)
    {
        volatile uint32_t *gpio2_data = (volatile uint32_t *)0x107D517C04ULL;
        for (int i = 0; i < 3; i++) {
            *gpio2_data |= (1 << 9);
        }
    }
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

expect "a call before uart_init in a Jetson block fails" 1 "not on the allowlist: .\\(void\\)bpmp_ping\\(\\)" <<'C'
void kernel_main(void *dtb)
{
#if defined(PLATFORM_JETSON_ORIN_NANO)
    (void)bpmp_ping();
#endif
    uart_init();
#if defined(PLATFORM_JETSON_ORIN_NANO)
    jetson_refuse_unsupported_entry();
#endif
    int dtb_ret = dtb_parse(dtb, &fdt_info);
}
C

expect "an unconditional MMIO write before uart_init fails" 1 "not on the allowlist: .\\*reg=1" <<'C'
void kernel_main(void *dtb)
{
    slmos_ts_kernel_entry = slmos_read_counter();
    *reg = 1;
    uart_init();
#if defined(PLATFORM_JETSON_ORIN_NANO)
    jetson_refuse_unsupported_entry();
#endif
    int dtb_ret = dtb_parse(dtb, &fdt_info);
}
C

expect "inline asm beyond clrex/sevl/wfe/dsb fails" 1 "not on the allowlist: .__asm__" <<'C'
void kernel_main(void *dtb)
{
#if defined(PLATFORM_JETSON_ORIN_NANO)
    __asm__ volatile("msr daifclr, #2" ::: "memory");
#endif
    uart_init();
#if defined(PLATFORM_JETSON_ORIN_NANO)
    jetson_refuse_unsupported_entry();
#endif
    int dtb_ret = dtb_parse(dtb, &fdt_info);
}
C

expect "code under an undecidable #if counts as compiled" 1 "not on the allowlist: .net_probe\\(\\)" <<'C'
void kernel_main(void *dtb)
{
#ifdef ENABLE_SOMETHING
    net_probe();
#endif
    uart_init();
#if defined(PLATFORM_JETSON_ORIN_NANO)
    jetson_refuse_unsupported_entry();
#endif
    int dtb_ret = dtb_parse(dtb, &fdt_info);
}
C

expect "an if before the refusal fails" 1 "not on the allowlist: .if\\(x\\)" <<'C'
void kernel_main(void *dtb)
{
#if defined(PLATFORM_JETSON_ORIN_NANO)
    if (x) {
        *wdt_cmd = WDT_CMD_DISABLE;
    }
#endif
    uart_init();
#if defined(PLATFORM_JETSON_ORIN_NANO)
    jetson_refuse_unsupported_entry();
#endif
    int dtb_ret = dtb_parse(dtb, &fdt_info);
}
C

expect "code in the #else of the Jetson #if is not compiled" 0 - <<'C'
void kernel_main(void *dtb)
{
#if defined(PLATFORM_JETSON_ORIN_NANO)
    *wdt_cmd = WDT_CMD_DISABLE;
#else
    other_platform_setup();
#endif
    uart_init();
#if defined(PLATFORM_JETSON_ORIN_NANO)
    jetson_refuse_unsupported_entry();
#endif
    int dtb_ret = dtb_parse(dtb, &fdt_info);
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
    { echo "$GOOD_MAIN"; cat; } > "$WORK/in.c"
    run "$@" < "$WORK/in.c"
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

echo "$GOOD_MAIN" > "$WORK/in.c"
run "missing refusal definition fails" 1 "definition not found" < "$WORK/in.c"

# A refusal made a no-op or left without its halt (integration critic S4).
refusal "refusal with return; inserted first fails" 1 "first statement is not" <<'C'
static void jetson_refuse_unsupported_entry(void)
{
    return;
    if (boot_entry_supported(slmos_boot_source)) {
        return;
    }
    print_boot_banner();
    uart_puts("unsupported entry: Jetson boots UEFI-direct only (boot source: direct load); halting\n");
    __asm__ volatile("msr daifset, #0xf\n\tisb" ::: "memory");
    for (;;) {
        __asm__ volatile("wfe" ::: "memory");
    }
}
C

refusal "refusal with a statement ahead of the decision fails" 1 "first statement is not" <<'C'
static void jetson_refuse_unsupported_entry(void)
{
    print_boot_banner();
    if (boot_entry_supported(slmos_boot_source)) {
        return;
    }
    uart_puts("unsupported entry: Jetson boots UEFI-direct only (boot source: direct load); halting\n");
    __asm__ volatile("msr daifset, #0xf\n\tisb" ::: "memory");
    for (;;) {
        __asm__ volatile("wfe" ::: "memory");
    }
}
C

refusal "refusal with the halt loop removed fails" 1 "does not end in the halt" <<'C'
static void jetson_refuse_unsupported_entry(void)
{
    if (boot_entry_supported(slmos_boot_source)) {
        return;
    }
    print_boot_banner();
    uart_puts("unsupported entry: Jetson boots UEFI-direct only (boot source: direct load); halting\n");
    __asm__ volatile("msr daifset, #0xf\n\tisb" ::: "memory");
    __asm__ volatile("wfe" ::: "memory");
}
C

refusal "refusal with a bounded halt loop fails" 1 "does not end in the halt" <<'C'
static void jetson_refuse_unsupported_entry(void)
{
    if (boot_entry_supported(slmos_boot_source)) {
        return;
    }
    print_boot_banner();
    uart_puts("unsupported entry: Jetson boots UEFI-direct only (boot source: direct load); halting\n");
    __asm__ volatile("msr daifset, #0xf\n\tisb" ::: "memory");
    for (int i = 0; i < 1; i++) {
        __asm__ volatile("wfe" ::: "memory");
    }
}
C

# Integration critic round 2, R2: a second exit that skips the halt.
refusal "refusal with return; before the halt fails" 1 "return statements" <<'C'
static void jetson_refuse_unsupported_entry(void)
{
    if (boot_entry_supported(slmos_boot_source)) {
        return;
    }
    print_boot_banner();
    uart_puts("unsupported entry: Jetson boots UEFI-direct only (boot source: direct load); halting\n");
    return;
    __asm__ volatile("msr daifset, #0xf\n\tisb" ::: "memory");
    for (;;) {
        __asm__ volatile("wfe" ::: "memory");
    }
}
C

refusal "refusal with a second early return fails" 1 "return statements" <<'C'
static void jetson_refuse_unsupported_entry(void)
{
    if (boot_entry_supported(slmos_boot_source)) {
        return;
    }
    if (slmos_boot_source == BOOT_SOURCE_DIRECT) {
        return;
    }
    print_boot_banner();
    uart_puts("unsupported entry: Jetson boots UEFI-direct only (boot source: direct load); halting\n");
    __asm__ volatile("msr daifset, #0xf\n\tisb" ::: "memory");
    for (;;) {
        __asm__ volatile("wfe" ::: "memory");
    }
}
C

refusal "refusal that jumps past the halt fails" 1 "uses goto" <<'C'
static void jetson_refuse_unsupported_entry(void)
{
    if (boot_entry_supported(slmos_boot_source)) {
        return;
    }
    print_boot_banner();
    uart_puts("unsupported entry: Jetson boots UEFI-direct only (boot source: direct load); halting\n");
    goto out;
    __asm__ volatile("msr daifset, #0xf\n\tisb" ::: "memory");
    for (;;) {
        __asm__ volatile("wfe" ::: "memory");
    }
out:
    ;
}
C

refusal "braceless decision and while (1) halt pass" 0 - <<'C'
static void jetson_refuse_unsupported_entry(void)
{
    if (boot_entry_supported(slmos_boot_source))
        return;
    print_boot_banner();
    uart_puts("unsupported entry: Jetson boots UEFI-direct only (boot source: direct load); halting\n");
    __asm__ volatile("msr daifset, #0xf" ::: "memory");
    while (1)
        __asm__ volatile("wfe");
}
C

if [[ "$fails" -ne 0 ]]; then
    echo "test-check-jetson-entry-order: $fails failure(s)"
    exit 1
fi
echo "test-check-jetson-entry-order: all passed"
