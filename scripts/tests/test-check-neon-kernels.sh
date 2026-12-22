#!/bin/bash
#
# test-check-neon-kernels.sh - Host-only test for scripts/check-neon-kernels.py.
#
# Generates objdump-style text with one good loop per kernel, checks that it
# passes, then breaks one thing at a time and checks that it is reported.
set -euo pipefail

CHECK="$(cd "$(dirname "$0")/.." && pwd)/check-neon-kernels.py"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
fails=0

# expect <name> <exit status> <grep pattern>; reads $WORK/dis
expect() {
    local name="$1" want="$2" pattern="$3" got=0 output
    output="$(python3 "$CHECK" --disassembly "$WORK/dis" 2>&1)" || got=$?
    if [[ "$got" != "$want" ]]; then
        echo "FAIL: $name: exit $got, wanted $want"; echo "$output"
        fails=$((fails + 1))
    elif ! grep -qE -- "$pattern" <<<"$output"; then
        echo "FAIL: $name: no match for '$pattern'"; echo "$output"
        fails=$((fails + 1))
    else
        echo "PASS: $name"
    fi
}

# kernel <name> <instructions separated by ;>: a function whose loop holds an
# ld1 and the instructions. Code outside the loop may call and use the stack.
# neon_act_* have no loop; they spill around the vector code, as a Debug build.
kernel() {
    local sym="_ZN11slm_runtime9inference4fp16${#1}${1}17h0123456789abcdefE" op loop=1
    [[ "$1" != neon_act_* ]] || loop=0
    printf '%016x <%s>:\n' "$addr" "$sym"
    if [[ "$loop" == 1 ]]; then
        insn "str	x30, [sp, #-16]!"
        insn "bl	1000 <memset>"
    else
        insn "sub	sp, sp, #0x20"
        insn "str	x0, [sp, #8]"
    fi
    local top="$addr"
    insn "ld1	{v0.16b}, [x0], #16"
    local IFS=';'
    for op in $2; do insn "$op"; done
    if [[ "$loop" == 1 ]]; then
        insn "$(printf 'b.ne	%x <%s+0x8>  // b.any' "$top" "$sym")"
    else
        insn "str	w8, [sp, #28]"
        insn "add	sp, sp, #0x20"
    fi
    insn "ret"
    echo
}
insn() {
    printf '  %x:	%s\n' "$addr" "$1"
    addr=$((addr + 4))
}

# tree [<kernel> <instructions>]: every kernel, one of them replaced ("" omits).
tree() {
    addr=$((0x40080000))
    local entry name ops
    for entry in \
        "neon_dot_q4_k|sdot	v1.4s, v0.16b, v2.16b" \
        "neon_dot_q5_0|sdot	v1.4s, v0.16b, v2.16b;tbl	v1.16b, {v0.16b}, v2.16b" \
        "neon_dot_q8_0|sdot	v1.4s, v0.16b, v2.16b" \
        "neon_dot_q6_k|tbl	v1.16b, {v0.16b}, v2.16b;fmul	v1.4s, v1.4s, v2.4s;fadd	v3.4s, v3.4s, v1.4s" \
        "neon_act_max_bits|umax	v1.4s, v1.4s, v0.4s" \
        "neon_act_round|fcvtas	v1.4s, v0.4s" \
        "neon_f16_widen|fcvtl	v1.4s, v0.4h;fcvtl2	v2.4s, v0.8h" \
        "neon_f16_narrow|fcvtn	v1.4h, v0.4s;fcvtn2	v1.8h, v0.4s" \
        "neon_f16_dot|fcvtl	v1.4s, v0.4h;fcvtl2	v2.4s, v0.8h;fmul	v1.4s, v1.4s, v2.4s;fadd	v3.4s, v3.4s, v1.4s" \
        "neon_f16_axpy|fcvtl	v1.4s, v0.4h;fcvtl2	v2.4s, v0.8h;fmul	v1.4s, v1.4s, v2.4s;fadd	v3.4s, v3.4s, v1.4s" \
        "neon_kv_dot3|fcvtl	v1.4s, v0.4h;fcvtl2	v2.4s, v0.8h;fmla	v3.4s, v1.4s, v2.4s" \
        "neon_kv_sum3|fcvtl	v1.4s, v0.4h;fcvtl2	v2.4s, v0.8h;fmul	v1.4s, v1.4s, v2.4s;fadd	v3.4s, v3.4s, v1.4s" \
        "neon_silu_mul|fdiv	v1.4s, v0.4s, v2.4s;fcvtn	v1.4h, v0.4s;fcvtn2	v1.8h, v0.4s" \
        "neon_exp_sum|fmul	v1.4s, v1.4s, v2.4s;fadd	v3.4s, v3.4s, v1.4s" \
        "neon_scale_max|fmul	v1.4s, v1.4s, v2.4s;fcmgt	v3.4s, v3.4s, v1.4s" \
        "neon_f16_sum_sq|fcvtl	v1.4s, v0.4h;fcvtl2	v2.4s, v0.8h;fmla	v3.4s, v1.4s, v1.4s" \
        "neon_norm_scale|fmul	v1.4s, v1.4s, v2.4s;fcvtn	v1.4h, v0.4s;fcvtn2	v1.8h, v0.4s" \
        "neon_add_f16_f32|fadd	v1.4s, v1.4s, v2.4s;fcvtn	v1.4h, v0.4s;fcvtn2	v1.8h, v0.4s" \
        "neon_rope_interleaved|ld2	{v2.4s, v3.4s}, [x1], #32;fmul	v1.4s, v1.4s, v2.4s;fcvtn2	v1.8h, v0.4s" \
        "neon_rope_split|ld2	{v2.4s, v3.4s}, [x1], #32;fmul	v1.4s, v1.4s, v2.4s;fcvtn2	v1.8h, v0.4s"
    do
        name="${entry%%|*}" ops="${entry#*|}"
        if [[ "$name" == "${1:-}" ]]; then
            [[ -n "$2" ]] || continue
            ops="$2"
        fi
        kernel "$name" "$ops"
    done > "$WORK/dis"
}

SDOT="sdot	v1.4s, v0.16b, v2.16b"

tree
expect "good kernels pass, prologue call and stack use allowed" 0 "20 kernels OK"

tree neon_dot_q4_k "$SDOT;ldrb	w8, [x0, #1]"
expect "byte load in a loop" 1 "neon_dot_q4_k: loop at .*byte access"

tree neon_dot_q8_0 "$SDOT;strb	w8, [x1]"
expect "byte store in a loop" 1 "neon_dot_q8_0: loop at .*byte access"

tree neon_dot_q4_k "$SDOT;bl	2000 <OUTLINED_FUNCTION_12>"
expect "outlined call in a loop" 1 "call at .*OUTLINED_FUNCTION_12"

tree neon_dot_q8_0 "$SDOT;ldr	q0, [sp, #32]"
expect "stack access in a loop" 1 "stack access"

tree neon_dot_q8_0 "mul	v1.4s, v0.4s, v2.4s"
expect "integer dot replaced" 1 "neon_dot_q8_0: .*no sdot"

tree neon_act_round "fcvtas	v1.4s, v0.4s;ldrb	w8, [x0, #1]"
expect "byte load in a kernel without a loop" 1 "neon_act_round: code at .*byte access"

tree neon_act_round "ldr	q0, [sp, #32];fcvtas	v1.4s, v0.4s"
expect "stack access inside a kernel without a loop" 1 "neon_act_round: code at .*stack access"

tree neon_act_max_bits "umax	v1.4s, v1.4s, v0.4s;bl	2000 <OUTLINED_FUNCTION_3>"
expect "call in a kernel without a loop" 1 "neon_act_max_bits: code at .*call at"

tree neon_f16_axpy ""
expect "missing kernel" 1 "neon_f16_axpy: not in the kernel"

tree
sed -i 's/ld1	{v0.16b}, \[x0\], #16/ld1	{v0.b}[0], [x0]/' "$WORK/dis"
expect "single-lane loads only" 1 "no vector load"
if grep -q "neon_rope_[a-z]*: .*no vector load" <<<"$(python3 "$CHECK" --disassembly "$WORK/dis" 2>&1)"; then
    echo "FAIL: ld2 does not count as a vector load"; fails=$((fails + 1))
else
    echo "PASS: ld2 counts as a vector load"
fi

tree
sed -i 's/b\.ne	[0-9a-f]*/b.ne	7fffffff/' "$WORK/dis"
expect "no loop" 1 "no loop found"

: > "$WORK/dis"
expect "empty disassembly" 1 "not in the kernel"

if python3 "$CHECK" "$WORK/no-such.elf" >/dev/null 2>&1; then
    echo "FAIL: unreadable ELF passed"; fails=$((fails + 1))
else
    echo "PASS: unreadable ELF fails"
fi

if [[ "$fails" -ne 0 ]]; then
    echo "$fails case(s) failed"; exit 1
fi
