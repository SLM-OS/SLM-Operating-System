#!/bin/bash
#
# test-check-efi-ssh-wired.sh - Host-only test for scripts/check-efi-ssh-wired.py.
#
# The checker must pass the tree's own efi_stub.c and fail every way the
# stub's efi_ssh_load() call can stop working while the QEMU tests still
# pass (#1400, review round 1 "coverage gap").
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
CHECK="$ROOT/scripts/check-efi-ssh-wired.py"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
fails=0

GOOD='
static efi_status_t efi_exit_boot(efi_handle_t handle) { return 0; }
void *efi_stub_entry(efi_handle_t handle, efi_system_table_t *sys_table,
                     void *image)
{
    if (handle == 0) {
        return 0;
    }
    efi_models_load(sys_table, &model_cfg, &slmos_boot_models, &model_stats);

#if defined(NET_SSHD)
    /* efi_ssh_load(handle, sys_table, &slmos_boot_ssh); in a comment is not a call */
    efi_ssh_load(handle, sys_table, &slmos_boot_ssh);
#endif

    status = efi_exit_boot(handle);
    return image;
}
'

run() {  # run <name> <exit status> <grep pattern or "-">; efi_stub.c on stdin
    local name="$1" want="$2" pattern="$3" got=0 output
    cat > "$WORK/efi_stub.c"
    echo 'set(S kernel/arch/arm64/efi_ssh.c)' > "$WORK/CMakeLists.txt"
    output="$(python3 "$CHECK" --stub "$WORK/efi_stub.c" --cmake "$WORK/CMakeLists.txt" 2>&1)" || got=$?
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
mutate() {  # mutate <name> <pattern> <sed expression on GOOD>
    run "$1" 1 "$2" < <(sed -E "$3" <<<"$GOOD")
}

run "good stub passes" 0 "OK" <<<"$GOOD"

mutate "call removed" "called 0 times" '/^    efi_ssh_load\(/d'
mutate "call commented out" "called 0 times" 's|^    (efi_ssh_load\(.*;)$|    /* \1 */|'
mutate "call in a string" "called 0 times" 's|^    (efi_ssh_load\(.*;)$|    efi_print(sys_table, "\1");|'
mutate "call twice" "called 2 times" 's|^    (efi_ssh_load\(.*;)$|    \1\n    \1|'
mutate "another record" "is not .efi_ssh_load\(handle, sys_table, &slmos_boot_ssh\)" 's|&slmos_boot_ssh\);$|\&scratch);|'
# The image handle decides which volume is read (#1400 review round 3).
mutate "without the image handle" "is not .efi_ssh_load\(handle, sys_table, &slmos_boot_ssh\)" 's|^    efi_ssh_load\(handle, |    efi_ssh_load(|'
mutate "another handle" "is not .efi_ssh_load\(handle, sys_table, &slmos_boot_ssh\)" 's|^    efi_ssh_load\(handle, |    efi_ssh_load(device, |'
mutate "handle is not the entry parameter" "first parameter is not" 's|^void \*efi_stub_entry\(efi_handle_t handle,|void *efi_stub_entry(efi_handle_t image,|'
mutate "under #if 0" "conditions open at the call" 's|^#if defined\(NET_SSHD\)$|#if 0|'
mutate "under a second condition" "conditions open at the call" 's|^#if defined\(NET_SSHD\)$|#if defined(NET_SSHD)\n#if defined(NEVER_SET)|; s|^#endif$|#endif\n#endif|'
mutate "in the #else branch" "#else branch" 's|^#if defined\(NET_SSHD\)$|#if !defined(NET_SSHD)\n#else|'
mutate "unconditional" "conditions open at the call: none" '/^#if defined\(NET_SSHD\)$/d; /^#endif$/d'
mutate "under if (0)" "nested block" 's|^    (efi_ssh_load\(.*;)$|    if (0) {\n    \1\n    }|'
mutate "under if without braces" "not a statement of its own" 's|^    (efi_ssh_load\(.*;)$|    if (0)\n    \1|'
mutate "after ExitBootServices" "after efi_models_load\(\) and before" 's|^    status = efi_exit_boot\(handle\);$||; s|^#if defined\(NET_SSHD\)$|    status = efi_exit_boot(handle);\n#if defined(NET_SSHD)|'
mutate "before the models" "after efi_models_load\(\) and before" 's|^    efi_models_load\(.*$||; s|^    status = efi_exit_boot\(handle\);$|    efi_models_load(sys_table);\n    status = efi_exit_boot(handle);|'
mutate "in another function" "not in efi_stub_entry" 's|^    (efi_ssh_load\(.*;)$||; s|^static efi_status_t efi_exit_boot\(efi_handle_t handle\) \{ return 0; \}$|static void other(void)\n{\n#if defined(NET_SSHD)\n    efi_ssh_load(handle, sys_table, \&slmos_boot_ssh);\n#endif\n}|'

# The source file must be built.
cat > "$WORK/efi_stub.c" <<<"$GOOD"
echo '# kernel/arch/arm64/efi_ssh.c' > "$WORK/CMakeLists.txt"
if out="$(python3 "$CHECK" --stub "$WORK/efi_stub.c" --cmake "$WORK/CMakeLists.txt" 2>&1)"; then
    echo "FAIL: efi_ssh.c not in the build passed"; fails=$((fails + 1))
elif ! grep -q "is not a kernel source" <<<"$out"; then
    echo "FAIL: efi_ssh.c not in the build: wrong reason"; echo "$out"; fails=$((fails + 1))
else
    echo "PASS: efi_ssh.c missing from CMakeLists.txt"
fi

# The built image (objdump text).
dis() {  # dis <name> <exit status> <pattern>; disassembly on stdin
    local name="$1" want="$2" pattern="$3" got=0 output
    cat > "$WORK/dis.txt"
    output="$(python3 "$CHECK" --disassembly "$WORK/dis.txt" 2>&1)" || got=$?
    if [[ "$got" != "$want" ]] || ! grep -qE "$pattern" <<<"$output"; then
        echo "FAIL: $name: exit $got, wanted $want with '$pattern'"; echo "$output"
        fails=$((fails + 1))
    else
        echo "PASS: $name"
    fi
}
dis "image with the call" 0 "OK" <<'EOF'
0000000040081000 <efi_stub_entry>:
    40081000:	stp	x29, x30, [sp, #-16]!
    40081004:	bl	40082000 <efi_models_load>
    40081008:	bl	40083000 <efi_ssh_load>
    4008100c:	ret

0000000040083000 <efi_ssh_load>:
    40083000:	ret
EOF
dis "image without the call" 1 "does not call efi_ssh_load" <<'EOF'
0000000040081000 <efi_stub_entry>:
    40081000:	stp	x29, x30, [sp, #-16]!
    40081004:	bl	40082000 <efi_models_load>
    4008100c:	ret

0000000040083000 <other>:
    40083000:	bl	40083000 <efi_ssh_load>
EOF
dis "image without the stub" 1 "no efi_stub_entry" <<'EOF'
0000000040081000 <kernel_main>:
    40081000:	ret
EOF

# The tree's own files pass.
if python3 "$CHECK" --stub "$ROOT/kernel/arch/arm64/efi_stub.c" --cmake "$ROOT/CMakeLists.txt" >/dev/null; then
    echo "PASS: the tree's efi_stub.c"
else
    echo "FAIL: the tree's efi_stub.c"; fails=$((fails + 1))
fi

if [[ "$fails" != 0 ]]; then
    echo "test-check-efi-ssh-wired: $fails FAILED"
    exit 1
fi
echo "test-check-efi-ssh-wired: all passed"
