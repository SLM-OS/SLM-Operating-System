#!/bin/bash
# Self-test for scripts/check-ubench-code.py, with a stand-in for objdump that
# prints one text file per function: a good image passes, and each image that
# lost one step, or gained one where it must not be, fails.
set -u
here="$(cd "$(dirname "$0")/../.." && pwd)"
chk="$here/scripts/check-ubench-code.py"
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT

# objdump -d -j .text <directory>: every file, under a header with its name
cat > "$tmp/objdump" <<'EOF'
#!/bin/bash
for a in "$@"; do last="$a"; done
for f in "$last"/*; do
    [ -f "$f" ] || continue
    printf '0000000000001000 <%s>:\n' "$(basename "$f")"
    cat "$f"
    echo
done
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
    # The mask as GCC emits it (sbc printed as ngc), and as written (sbc), with
    # another instruction between the csdb and the use.
    local mask=("cmp x0, x3" "ngc x4, xzr" "csdb " "and x0, x0, x4")
    local mask2=("cmp x1, x5" "sbc x6, xzr, xzr" "csdb " "mov x9, x2" "and x1, x6, x1")
    mkdir "$d"
    for v in el0_sync el0_irq el0_fiq el0_serror; do
        insns "$d/$v" "ldr x1, [x2]" "b 1008 <f+0x8>" "subs x1, x1, #0x1" \
            "b.ne 1004 <f+0x4>  // b.any" "dsb nsh" "isb " "bl 5000 <handler>"
    done
    insns "$d/syscall_dispatch" "${mask[@]}" "ldr x1, [x2, x0, lsl #3]"
    insns "$d/bench_user_syscall" "${mask2[@]}"
    insns "$d/sys_send_handler" "${mask[@]}"
    insns "$d/sys_recv_handler" "${mask[@]}"
    insns "$d/sys_log_handler" "${mask2[@]}"
    insns "$d/copy_from_user" "${mask[@]}" "bl 4000 <__user_copy_in>"
    insns "$d/copy_to_user" "${mask[@]}" "b 4100 <__user_copy_out>"   # a tail call counts
    insns "$d/strncpy_from_user" "${mask[@]}" "bl 4200 <__user_strncpy_in>"
    insns "$d/__user_copy_in" "${in[@]}" "stp x1, x2, [x5]" "ldtrb w1, [x0]" "strb w1, [x5], #1"
    insns "$d/__user_copy_out" "ldp x1, x2, [x5]" "${out[@]}" "ldrb w1, [x5], #1" "sttrb w1, [x0]"
    insns "$d/__user_strncpy_in" "ldtrb w3, [x1]" "strb w3, [x0], #1"
    # The Rust entry points: one masks two calls away in its module, through
    # an outlined function; the other masks in itself.
    insns "$d/rust_infer" "bl 6000 <OUTLINED_FUNCTION_7>" "ret "
    insns "$d/OUTLINED_FUNCTION_7" "b 6100 <_ZN11slm_runtime6loader8registry10ModelLease7acquire17hE>"
    insns "$d/_ZN11slm_runtime6loader8registry10ModelLease7acquire17hE" "${mask[@]}"
    insns "$d/rust_model_touch" "${mask2[@]}"
    insns "$d/ub_sys_null" "ret "
    insns "$d/ub_sys_planned" "${mask[@]}" "$cin" "${mask2[@]}"
    insns "$d/ub_sys_call" "${mask[@]}" "$cin" "$cout"
    insns "$d/ub_sys_reply_wait" "${mask[@]}" "$cin" "$cout"
    insns "$d/ub_sys_receive" "${mask[@]}" "$cout"
    insns "$d/ub_sys_reply" "${mask[@]}" "$cin"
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
nomask='the masked index'
stray='a csdb that is not part of a mask sequence'
bad no-number-mask  syscall_dispatch 's/csdb/nop/' "$nomask"
bad no-bench-mask   bench_user_syscall 's/csdb/nop/' "$nomask"
bad no-dispatcher   bench_user_syscall 'd' 'not found'
# A CSDB alone is not a mask: each part of the sequence, and its use.
bad csdb-and-ret    syscall_dispatch '/cmp/d; /ngc/d; /and/d; s/ldr.*/ret\t/' "$stray"
bad mask-no-cmp     syscall_dispatch 's/cmp\tx0, x3/mov\tx0, x3/' "$stray"
bad mask-no-sbc     syscall_dispatch 's/ngc\tx4, xzr/mov\tx4, xzr/' "$stray"
bad mask-not-zero   bench_user_syscall 's/sbc\tx6, xzr, xzr/sbc\tx6, x7, xzr/' "$stray"
bad mask-unused     syscall_dispatch 's/and\tx0, x0, x4/nop\t/' "$stray"
bad mask-other-reg  syscall_dispatch 's/and\tx0, x0, x4/and\tx0, x0, x5/' "$stray"
bad mask-rewritten  bench_user_syscall 's/mov\tx9, x2/mov\tx6, x2/' "$stray"
bad mask-as-dest    syscall_dispatch 's/and\tx0, x0, x4/and\tx4, x0, x5/' "$stray"
bad no-send-mask    sys_send_handler 's/csdb/nop/' "$nomask"
bad no-recv-mask    sys_recv_handler '/and/d' "$stray"
bad no-log-mask     sys_log_handler 's/csdb/nop/' "$nomask"
bad no-send-handler sys_send_handler 'd' 'not found'
bad no-handle-mask  ub_sys_call 's/csdb/nop/' '0 masked index'
bad one-planned-mask ub_sys_planned '0,/csdb/s/csdb/nop/' '1 masked index'
bad no-copy-in      ub_sys_planned 's/bl\t2000 <copy_from_user>/nop/' '0 copy_from_user'
bad no-copy-out     ub_sys_receive 's/bl\t3000 <copy_to_user>/nop/' '0 copy_to_user'
bad own-copy-in     ub_sys_call '$a\    2000:\t00000000 \tldtr\tx1, [x0]' '1 ldtr'
bad own-byte-copy   ub_sys_reply '$a\    2000:\t00000000 \tsttrb\tw1, [x0]' '1 sttrb'
bad null-copies     ub_sys_null '$a\    2000:\t00000000 \tbl\t2000 <copy_from_user>' '1 copy_from_user'
bad no-handler      ub_sys_reply 'd' 'not found'
bad no-address-mask copy_from_user 's/csdb/nop/' '0 masked index'
bad address-mask-unused copy_to_user '/and/d' "$stray"
bad copy-not-called copy_to_user 's/<__user_copy_out>/<memcpy>/' 'no call of __user_copy_out'
bad lost-word-in    __user_copy_in '1d' '4 ldtr,'
bad lost-word-loop  __user_copy_out '2,3d' '3 sttr,'
bad no-copy-routine __user_copy_in 'd' 'not found'
# Word and byte accesses apart: a byte tail that is an ordinary load or store
# while every word access is still the unprivileged one.
bad plain-byte-in   __user_copy_in 's/ldtrb/ldrb/' '0 ldtrb'
bad plain-byte-in2  __user_copy_in 's/ldtrb/ldrb/' 'an ordinary load (ldrb)'
bad plain-word-in   __user_copy_in '1s/ldtr\tx1/ldr\tx1/' 'an ordinary load (ldr)'
bad extra-plain-in  __user_copy_in '$a\    2000:\t00000000 \tldp\tx1, x2, [x0]' 'an ordinary load (ldp)'
bad plain-byte-out  __user_copy_out 's/sttrb/strb/' '0 sttrb'
bad plain-byte-out2 __user_copy_out 's/sttrb/strb/' 'an ordinary store (strb)'
bad plain-word-out  __user_copy_out '2s/sttr\tx1/str\tx1/' 'an ordinary store (str)'
# The string copy.
bad str-no-mask     strncpy_from_user 's/csdb/nop/' '0 masked index'
bad str-mask-unused strncpy_from_user '/and/d' "$stray"
bad str-not-called  strncpy_from_user 's/<__user_strncpy_in>/<strncpy>/' 'no call of __user_strncpy_in'
bad str-plain-load  __user_strncpy_in 's/ldtrb/ldrb/' '0 ldtrb'
bad str-plain-load2 __user_strncpy_in 's/ldtrb/ldrb/' 'an ordinary load (ldrb)'
bad no-str-wrapper  strncpy_from_user 'd' 'not found'
bad no-str-routine  __user_strncpy_in 'd' 'not found'
# The Rust entry points.
rust='no masked index'
good rust-no-mask
sed -i 's/csdb/nop/' "$tmp/rust-no-mask/_ZN11slm_runtime6loader8registry10ModelLease7acquire17hE"
if run rust-no-mask || ! grep -q "^check-ubench-code: rust_infer: $rust" "$tmp/out"; then
    echo "FAIL: rust_infer without a mask in loader::registry passed"; cat "$tmp/out"; exit 1
fi
bad rust-touch-none rust_model_touch 's/csdb/nop/' "$rust"
bad rust-touch-stray rust_model_touch 's/sbc\tx6, xzr, xzr/mov\tx6, xzr/' "$rust"
bad no-rust-entry   rust_infer 'd' 'not found'

# A mask in a function of another module does not count for rust_infer, and
# nor does one further away than the depth allows.
good rust-elsewhere
mv "$tmp/rust-elsewhere/_ZN11slm_runtime6loader8registry10ModelLease7acquire17hE" \
   "$tmp/rust-elsewhere/_ZN11slm_runtime4sync6RtLock4lock17hE"
sed -i 's/<_ZN11slm_runtime6loader8registry10ModelLease7acquire17hE>/<_ZN11slm_runtime4sync6RtLock4lock17hE>/' \
    "$tmp/rust-elsewhere/OUTLINED_FUNCTION_7"
if run rust-elsewhere || ! grep -q "^check-ubench-code: rust_infer: $rust" "$tmp/out"; then
    echo "FAIL: a mask in another module counted for rust_infer"; cat "$tmp/out"; exit 1
fi
good rust-too-far
prev=rust_infer
for n in 1 2 3 4 5 6 7; do
    insns "$tmp/rust-too-far/$prev" "bl 7000 <hop$n>"
    prev="hop$n"
done
insns "$tmp/rust-too-far/$prev" "bl 6100 <_ZN11slm_runtime6loader8registry10ModelLease7acquire17hE>"
if run rust-too-far || ! grep -q "^check-ubench-code: rust_infer: $rust" "$tmp/out"; then
    echo "FAIL: a mask eight calls away counted for rust_infer"; cat "$tmp/out"; exit 1
fi

# An unoptimised build (BUILD_TYPE=Debug, which CI builds). The mask goes
# through the stack between the csdb and the and, and the helpers are not
# inlined: the copy wrappers call user_va_nospec, the Rust mask is 5 calls
# from rust_infer.
spill=("cmp x0, x1" "ngc x0, xzr" "csdb " "str x0, [sp, #16]" "ldr x1, [sp, #16]" \
       "ldr x0, [sp, #48]" "and x1, x1, x0")
unopt() {  # unopt <directory>: the good image, as an unoptimised build has it
    good "$1"
    local d="$tmp/$1" f prev=rust_infer n
    for f in syscall_dispatch sys_send_handler sys_recv_handler sys_log_handler; do
        insns "$d/$f" "${spill[@]}"
    done
    insns "$d/user_va_nospec" "${spill[@]}" "ret "
    insns "$d/copy_from_user" "bl 8000 <user_va_nospec>" "bl 4000 <__user_copy_in>"
    insns "$d/copy_to_user" "bl 8000 <user_va_nospec>" "bl 4100 <__user_copy_out>"
    insns "$d/strncpy_from_user" "bl 8000 <user_va_nospec>" "bl 4200 <__user_strncpy_in>"
    rm "$d/OUTLINED_FUNCTION_7"
    for n in 1 2 3 4; do
        insns "$d/$prev" "bl 7000 <hop$n>"
        prev="hop$n"
    done
    insns "$d/$prev" "bl 6100 <_ZN11slm_runtime6loader8registry10ModelLease7acquire17hE>"
    insns "$d/_ZN11slm_runtime6loader8registry10ModelLease7acquire17hE" "${spill[@]}"
}
unopt unopt-ok
if ! run unopt-ok; then
    echo "FAIL: the unoptimised good image was rejected"; cat "$tmp/out"; exit 1
fi
unopt_bad() {  # unopt_bad <name> <file to edit> <sed expression> <function: message>
    unopt "$1"
    sed -i "$3" "$tmp/$1/$2"
    if run "$1"; then
        echo "FAIL: $1 was not flagged"; exit 1
    fi
    if ! grep -q "^check-ubench-code: $4" "$tmp/out"; then
        echo "FAIL: $1 was flagged for another reason"; cat "$tmp/out"; exit 1
    fi
}
# The value loaded for the and is not the mask: the slot was written again,
# another slot was loaded, the mask never reached the stack.
unopt_bad spill-slot-rewritten syscall_dispatch 's/ldr\tx1, \[sp, #16\]/str\tx5, [sp, #16]\n    2000:\t00000000 \tldr\tx1, [sp, #16]/' "syscall_dispatch: $stray"
unopt_bad spill-other-slot sys_send_handler 's/ldr\tx1, \[sp, #16\]/ldr\tx1, [sp, #24]/' "sys_send_handler: $stray"
unopt_bad spill-not-stored sys_log_handler 's/str\tx0, \[sp, #16\]/str\tx7, [sp, #16]/' "sys_log_handler: $stray"
# The helper: without its mask, with a CSDB alone, or a function that masks
# but is not a mask helper by name.
unopt_bad helper-no-mask user_va_nospec 's/csdb/nop/' 'copy_from_user: 0 masked index'
unopt_bad helper-stray user_va_nospec '/and/d' 'copy_to_user: 0 masked index'
unopt "helper-other-name"
mv "$tmp/helper-other-name/user_va_nospec" "$tmp/helper-other-name/user_va_check"
sed -i 's/<user_va_nospec>/<user_va_check>/' "$tmp/helper-other-name"/copy_from_user \
    "$tmp/helper-other-name"/copy_to_user "$tmp/helper-other-name"/strncpy_from_user
if run helper-other-name || ! grep -q '^check-ubench-code: strncpy_from_user: 0 masked index' "$tmp/out"; then
    echo "FAIL: a call of a function that is not a mask helper counted as a masked index"; cat "$tmp/out"; exit 1
fi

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
for case in "el0_fiq s/dsb/nop/" "syscall_dispatch s/csdb/nop/" "__user_copy_out s/sttr/str/" \
            "sys_send_handler /and/d" "strncpy_from_user s/csdb/nop/" "__user_strncpy_in s/ldtrb/ldrb/" \
            "rust_model_touch s/csdb/nop/"; do
    kernel_only "bare-${case%% *}"
    sed -i "${case#* }" "$tmp/bare-${case%% *}/${case%% *}"
    if run "bare-${case%% *}"; then
        echo "FAIL: --kernel-only did not flag ${case%% *}"; exit 1
    fi
done
echo "test-check-ubench-code: ok"
