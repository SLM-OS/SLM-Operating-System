#!/bin/bash
# Self-test for scripts/check-ubench-code.py, with a stand-in for objdump that
# prints one text file per function: a good image passes, and each image that
# lost one step, or gained one where it must not be, fails.
set -u
here="$(cd "$(dirname "$0")/../.." && pwd)"
chk="$here/scripts/check-ubench-code.py"
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT

# objdump ... --disassemble=<name> <directory>
cat > "$tmp/objdump" <<'EOF'
#!/bin/bash
for a in "$@"; do case "$a" in --disassemble=*) name="${a#*=}";; esac; last="$a"; done
cat "$last/$name" 2>/dev/null || true
EOF
chmod +x "$tmp/objdump"

insns() {  # insns <file> <"mnemonic operands">...: one instruction per line
    local f="$1" a=$((0x1000)); shift
    for i in "$@"; do
        printf '    %x:\t00000000 \t%s\t%s\n' "$a" "${i%% *}" "${i#* }"
        a=$((a + 4))
    done > "$f"
}

good() {  # good <directory>
    local d="$tmp/$1"
    local in=("ldtr x1, [x0]" "ldtr x2, [x0, #8]" "ldtr x3, [x0, #16]" "ldtr x4, [x0, #24]" "ldtr x1, [x0]")
    local out=("${in[@]/ldtr/sttr}")
    mkdir "$d"
    insns "$d/bench_user_syscall" "ldr x1, [x2]" "b 1008 <f+0x8>" "subs x1, x1, #0x1" \
        "b.ne 1004 <f+0x4>  // b.any" "dsb nsh" "isb " "cmp x0, x3" "sbc x4, xzr, xzr" "csdb "
    insns "$d/ub_sys_null" "ret "
    insns "$d/ub_sys_planned" "csdb " "${in[@]}"
    insns "$d/ub_sys_call" "csdb " "${in[@]}" "${out[@]}"
    insns "$d/ub_sys_reply_wait" "csdb " "${in[@]}" "${out[@]}"
    insns "$d/ub_sys_receive" "csdb " "${out[@]}"
    insns "$d/ub_sys_reply" "csdb " "${in[@]}"
    insns "$d/ub_sys_call_plain" "ldr x1, [x0]"
    insns "$d/ub_sys_reply_wait_plain" "ldr x1, [x0]"
}

run() { python3 "$chk" --objdump "$tmp/objdump" "$tmp/$1" > "$tmp/out" 2>&1; }

bad() {  # bad <name> <function> <sed expression> <expected message>
    good "$1"
    sed -i "$3" "$tmp/$1/$2"
    if run "$1"; then
        echo "FAIL: $1 was not flagged"; exit 1
    fi
    if ! grep -q "^check-ubench-code: $2: $4" "$tmp/out"; then
        echo "FAIL: $1 was flagged for another reason"; cat "$tmp/out"; exit 1
    fi
}

good ok
if ! run ok; then
    echo "FAIL: the good image was rejected"; cat "$tmp/out"; exit 1
fi

loop='the branch-history loop'
bad no-back-branch  bench_user_syscall 's/b\.ne/nop/' "$loop"
bad branch-elsewhere bench_user_syscall 's/b\.ne\t1004/b.ne\t1008/' "$loop"
bad step-of-two     bench_user_syscall 's/#0x1$/#0x2/' "$loop"
bad no-isb          bench_user_syscall 's/isb/nop/' "$loop"
bad dsb-ish         bench_user_syscall 's/nsh/ish/' "$loop"
bad no-number-mask  bench_user_syscall 's/csdb/nop/' "$loop"
bad no-function     bench_user_syscall 'd' 'not found'
bad no-handle-mask  ub_sys_planned 's/csdb/nop/' '0 csdb'
bad plain-copy-in   ub_sys_planned 's/ldtr/ldr/' '0 ldtr'
bad lost-word-loop  ub_sys_call '$d' '4 sttr'
bad plain-copy-out  ub_sys_receive 's/sttr/str/' '0 sttr'
bad hardened-plain  ub_sys_call_plain 's/ldr/ldtr/' '1 ldtr'
bad no-handler      ub_sys_reply 'd' 'not found'
echo "test-check-ubench-code: ok"
