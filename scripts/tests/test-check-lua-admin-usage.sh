#!/bin/bash
#
# test-check-lua-admin-usage.sh - Host-only test for scripts/check-lua-admin-usage.py (#1483).
#
# Each case writes a small tree (kernel/src/lua_slm.c with an admin table,
# scripts/*.lua, a doc) and runs the check on it with --root.
set -euo pipefail

CHECK="$(cd "$(dirname "$0")/.." && pwd)/check-lua-admin-usage.py"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
fails=0

# expect <name> <exit status> <grep -E pattern or -> [paths...]
expect() {
    local name="$1" want="$2" pattern="$3" got=0 output
    shift 3
    output="$(python3 "$CHECK" --root "$WORK/t" "$@" 2>&1)" || got=$?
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

tree() {  # a fresh tree: admin table has component_run and shell_exec
    rm -rf "$WORK/t"; mkdir -p "$WORK/t/kernel/src" "$WORK/t/scripts" "$WORK/t/docs"
    cat > "$WORK/t/kernel/src/lua_slm.c" <<'C'
static const luaL_Reg slm_lib[] = {
    {"print", l_print},
    {NULL, NULL}
};
static const luaL_Reg slm_lib_admin[] = {
    {"component_run", l_component_run},
    {"shell_exec", l_shell_exec},
    {NULL, NULL}
};
C
    printf -- '-- Usage:  lua /mnt/files/safe.lua\nslm.print("hi")\n' > "$WORK/t/scripts/safe.lua"
}

tree
printf -- '-- Usage:  lua-admin /mnt/files/demo.lua\nslm.component_run("x")\n' > "$WORK/t/scripts/demo.lua"
printf 'Run `lua-admin /mnt/files/demo.lua`, or `lua /mnt/files/safe.lua`.\n' > "$WORK/t/docs/a.md"
expect "lua-admin usage and safe script under lua pass" 0 "PASS \(1 scripts need lua-admin\)"

tree
printf -- '-- Usage:  lua /mnt/files/demo.lua\nslm.component_run("x")\n' > "$WORK/t/scripts/demo.lua"
expect "usage line says lua for an admin script" 1 \
    "scripts/demo.lua:1: .lua /mnt/files/demo.lua. .*slm.component_run: use lua-admin"

tree
printf -- '-- Usage:  lua-admin /mnt/files/demo.lua\nslm.shell_exec("ls")\n' > "$WORK/t/scripts/demo.lua"
printf '```\nslmos> lua /mnt/files/demo.lua\n```\n' > "$WORK/t/docs/demo.md"
expect "doc shows lua for an admin script" 1 "docs/demo.md:2: .*slm.shell_exec"

tree
printf -- '-- Usage:  lua-admin /mnt/files/demo.lua\nslm.shell_exec("ls")\n' > "$WORK/t/scripts/demo.lua"
printf '"  lua /mnt/files/demo.lua   Run the demo\\n"\n' > "$WORK/t/kernel/src/help.c"
expect "help text in C shows lua for an admin script" 1 "kernel/src/help.c:1:"

tree
printf -- '-- Usage:  lua /mnt/files/opt.lua\nif slm.shell_exec == nil then return end\nslm.shell_exec("ls")\n' \
    > "$WORK/t/scripts/opt.lua"
printf -- '-- Usage:  lua /mnt/files/opt2.lua\nif not slm.component_run then return end\nslm.component_run("x")\n' \
    > "$WORK/t/scripts/opt2.lua"
expect "binding tested for nil first is optional" 0 "PASS \(0 scripts need lua-admin\)"

tree
printf -- '-- Usage:  lua-admin /mnt/files/demo.lua\nslm.component_run("x")\n' > "$WORK/t/scripts/demo.lua"
printf '### `lua /mnt/files/demo.lua` fails <!-- lua-admin-usage: ok -->\n' > "$WORK/t/docs/ts.md"
expect "marker allows a quoted wrong command" 0 -

tree
printf -- '-- Usage:  lua-admin /mnt/files/demo.lua\nslm.component_run("x")\n' > "$WORK/t/scripts/demo.lua"
mkdir -p "$WORK/t/docs/archive"
printf 'slmos> lua /mnt/files/demo.lua\n' > "$WORK/t/docs/archive/old.md"
expect "docs/archive is not scanned" 0 -

tree
printf -- 'lua_State *L; local x = "demo.lua"; -- lua-admin demo.lua\nslm.component_run("x")\n' \
    > "$WORK/t/scripts/demo.lua"
expect "lua_State, .lua and lua-admin are not invocations" 0 -

tree
sed -i 's/slm_lib_admin/slm_lib_other/' "$WORK/t/kernel/src/lua_slm.c"
expect "missing admin table is an error" 1 "no slm_lib_admin\[\] table"

if (( fails > 0 )); then
    echo "test-check-lua-admin-usage: $fails case(s) FAILED"
    exit 1
fi
echo "test-check-lua-admin-usage: all cases passed"
