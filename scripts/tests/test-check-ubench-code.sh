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
    local cin="bl 2000 <copy_from_user>" cout="bl 3000 <copy_to_user>"
    mkdir "$d"
    for v in el0_sync el0_irq el0_fiq el0_serror; do
        insns "$d/$v" "ldr x1, [x2]" "b 1008 <f+0x8>" "subs x1, x1, #0x1" \
            "b.ne 1004 <f+0x4>  // b.any" "dsb nsh" "isb " "bl 5000 <handler>"
    done
    insns "$d/syscall_dispatch" "cmp x0, x3" "sbc x4, xzr, xzr" "csdb "
    insns "$d/bench_user_syscall" "cmp x0, x3" "sbc x4, xzr, xzr" "csdb "
    insns "$d/copy_from_user" "csdb " "bl 4000 <__user_copy_in>"
    insns "$d/copy_to_user" "csdb " "b 4100 <__user_copy_out>"   # a tail call counts
    insns "$d/__user_copy_in" "${in[@]}" "ldtrb w1, [x0]"
    insns "$d/__user_copy_out" "${out[@]}" "sttrb w1, [x0]"
    insns "$d/ub_sys_null" "ret "
    insns "$d/ub_sys_planned" "csdb " "$cin"
    insns "$d/ub_sys_call" "csdb " "$cin" "$cout"
    insns "$d/ub_sys_reply_wait" "csdb " "$cin" "$cout"
    insns "$d/ub_sys_receive" "csdb " "$cout"
    insns "$d/ub_sys_reply" "csdb " "$cin"
}

mode=""
run() { python3 "$chk" --objdump "$tmp/objdump" $mode "$tmp/$1" > "$tmp/out" 2>&1; }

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
bad no-back-branch  el0_sync 's/b\.ne/nop/' "$loop"
bad branch-elsewhere el0_irq 's/b\.ne\t1004/b.ne\t1008/' "$loop"
bad step-of-two     el0_fiq 's/#0x1$/#0x2/' "$loop"
bad no-isb          el0_serror 's/isb/nop/' "$loop"
bad dsb-ish         el0_sync 's/nsh/ish/' "$loop"
bad loop-after-call el0_sync '1s/ldr\tx1, \[x2\]/bl\t5000 <handler>/' "$loop"
bad no-vector       el0_irq 'd' 'not found'
bad no-number-mask  syscall_dispatch 's/csdb/nop/' 'the masked call number'
bad no-bench-mask   bench_user_syscall 's/csdb/nop/' 'the masked call number'
bad no-dispatcher   bench_user_syscall 'd' 'not found'
bad no-handle-mask  ub_sys_planned 's/csdb/nop/' '0 csdb'
bad no-copy-in      ub_sys_planned 's/bl\t2000 <copy_from_user>/nop/' '0 copy_from_user'
bad no-copy-out     ub_sys_receive 's/bl\t3000 <copy_to_user>/nop/' '0 copy_to_user'
bad own-copy-in     ub_sys_call '$a\    2000:\t00000000 \tldtr\tx1, [x0]' '1 ldtr'
bad null-copies     ub_sys_null '$a\    2000:\t00000000 \tbl\t2000 <copy_from_user>' '1 copy_from_user'
bad no-handler      ub_sys_reply 'd' 'not found'
bad no-address-mask copy_from_user 's/csdb/nop/' '0 csdb'
bad copy-not-called copy_to_user 's/<__user_copy_out>/<memcpy>/' 'no call of __user_copy_out'
bad plain-copy-in   __user_copy_in 's/ldtr\tx/ldr\tx/' '1 ldtr'
bad lost-word-loop  __user_copy_out '1,2d' '4 sttr'
bad no-copy-routine __user_copy_in 'd' 'not found'

# --kernel-only: an image without ubench passes; the kernel's own steps are
# still required.
kernel_only() {  # kernel_only <directory>: a good image without the bench
    good "$1"
    rm "$tmp/$1"/ub_sys_* "$tmp/$1/bench_user_syscall"
}
kernel_only bare
if run bare; then
    echo "FAIL: an image without ubench passed the full check"; exit 1
fi
mode="--kernel-only"
if ! run bare; then
    echo "FAIL: --kernel-only rejected a good image without ubench"; cat "$tmp/out"; exit 1
fi
for case in "el0_fiq s/dsb/nop/" "syscall_dispatch s/csdb/nop/" "__user_copy_out s/sttr/str/"; do
    kernel_only "bare-${case%% *}"
    sed -i "${case#* }" "$tmp/bare-${case%% *}/${case%% *}"
    if run "bare-${case%% *}"; then
        echo "FAIL: --kernel-only did not flag ${case%% *}"; exit 1
    fi
done
echo "test-check-ubench-code: ok"
