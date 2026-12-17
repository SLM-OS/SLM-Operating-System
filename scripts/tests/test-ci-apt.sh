#!/bin/bash
# Tests for scripts/ci/apt_install.sh (#1549): it removes every
# packages.microsoft.com source, in both apt formats, keeps the others, and
# stops if one is still active. Also checks that no workflow or CI script
# calls apt directly. Needs no root and no network: apt-get is a stub that
# records its calls; only `update --print-uris`, which contacts nothing, goes
# to the real apt-get where there is one.
set -u

ROOT=$(cd "$(dirname "$0")/../.." && pwd)
HELPER=$ROOT/scripts/ci/apt_install.sh
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
FAILS=0

check() {   # check <description> <command>...
    local what=$1
    shift
    if "$@"; then
        echo "  PASS: $what"
    else
        echo "  FAIL: $what"
        FAILS=$((FAILS + 1))
    fi
}
not() { ! "$@"; }

# Lines that call apt, as file:line:text. Comment lines don't count.
direct_apt_calls() {
    grep -rnE '(^|[^[:alnum:]_./-])(/usr/bin/)?(apt|apt-get|aptitude|apt-fast)([^[:alnum:]_./-]|$)' "$@" |
        grep -vE '^[^:]+:[0-9]+:[[:space:]]*#' | grep -v '^[^:]*/ci/apt_install\.sh:'
}

mkdir -p "$WORK/bin"
REAL_APT=$(command -v apt-get || true)
cat > "$WORK/bin/apt-get" <<STUB
#!/bin/bash
if [[ " \$* " == *" --print-uris "* ]]; then
    [ -z "\$FAKE_URIS" ] || { echo "\$FAKE_URIS"; exit 0; }
    [ -z "$REAL_APT" ] || exec "$REAL_APT" "\$@"
    exit 0
fi
echo "\$*" >> "$WORK/calls"
if [[ " \$* " == *" update "* ]] && [ -s "$WORK/fail_updates" ]; then
    sed -i 1d "$WORK/fail_updates"
    exit 100
fi
STUB
printf '#!/bin/sh\n' > "$WORK/bin/sleep"
chmod +x "$WORK/bin/apt-get" "$WORK/bin/sleep"

run_helper() {   # run_helper <package>...; output in $WORK/out
    rm -f "$WORK/calls"
    touch "$WORK/calls"
    PATH="$WORK/bin:$PATH" CI_APT_ETC="$WORK/apt" FAKE_URIS="${FAKE_URIS:-}" \
        bash "$HELPER" "$@" > "$WORK/out" 2>&1
}

make_sources() {
    rm -rf "$WORK/apt"
    mkdir -p "$WORK/apt/sources.list.d"
    local d=$WORK/apt/sources.list.d
    cat > "$WORK/apt/sources.list" <<'S'
# Ubuntu sources have moved to sources.list.d/ubuntu.sources
deb http://archive.ubuntu.com/ubuntu noble main
deb https://packages.microsoft.com/repos/azure-cli noble main
S
    echo 'deb [arch=amd64,arm64,armhf] https://packages.microsoft.com/ubuntu/24.04/prod noble main' \
        > "$d/microsoft-prod.list"
    cat > "$d/any-name.sources" <<'S'
Types: deb
URIs: https://Packages.Microsoft.com/repos/edge
Suites: stable
Components: main
S
    # Both kinds in one file, and the host in a comment of the Ubuntu entry.
    cat > "$d/mixed.sources" <<'S'
# not packages.microsoft.com
Types: deb
URIs: http://archive.ubuntu.com/ubuntu
Suites: noble-updates
Components: main

Types: deb
URIs:
 https://packages.microsoft.com/repos/code
Suites: stable
Components: main

Types: deb
URIs: http://security.ubuntu.com/ubuntu
Suites: noble-security
Components: main
S
    cp "$d/mixed.sources" "$WORK/mixed.orig"
    cat > "$d/ubuntu.sources" <<'S'
Types: deb
URIs: mirror+file:/etc/apt/apt-mirrors.txt
Suites: noble
Components: main universe
S
    cp "$d/ubuntu.sources" "$WORK/ubuntu.orig"
}

active_entries() {
    cat "$WORK/apt/sources.list" "$WORK"/apt/sources.list.d/* | grep -v '^#'
}

echo "ci-apt: source removal"
make_sources
run_helper qemu-system-arm mtools
check "helper succeeds" test $? -eq 0
check "no packages.microsoft.com entry left in any file" \
    not grep -qi 'packages\.microsoft\.com' <(active_entries)
check "Ubuntu line kept in sources.list" \
    grep -qx 'deb http://archive.ubuntu.com/ubuntu noble main' "$WORK/apt/sources.list"
check "ubuntu.sources unchanged" \
    cmp -s "$WORK/ubuntu.orig" "$WORK/apt/sources.list.d/ubuntu.sources"
check "both Ubuntu entries kept in the mixed .sources file" \
    test "$(grep -c '^Suites: noble-' "$WORK/apt/sources.list.d/mixed.sources")" -eq 2
check "removed sources are printed" grep -q 'prod noble main' "$WORK/out"
check "update, then install of the packages" \
    test "$(sed 's/^-o [^ ]* //' "$WORK/calls")" = "update -q
install -y -q --no-install-recommends qemu-system-arm mtools"
[ "$FAILS" -eq 0 ] || sed 's/^/    | /' "$WORK/out"

echo "ci-apt: failures"
make_sources
FAKE_URIS="'https://packages.microsoft.com/x/dists/noble/InRelease' x 0" run_helper zstd
check "stops if apt still has the source" test $? -ne 0
check "... and says so" grep -q 'ERROR: packages.microsoft.com is still' "$WORK/out"
check "... before any update or install" test ! -s "$WORK/calls"
printf 'x\nx\n' > "$WORK/fail_updates"
run_helper zstd
check "update retried after two failures" test $? -eq 0
printf 'x\nx\nx\n' > "$WORK/fail_updates"
run_helper zstd
check "gives up after three failures" test $? -ne 0
check "... without installing" not grep -q install "$WORK/calls"

echo "ci-apt: apt only through the helper"
cat > "$WORK/bad.yml" <<'Y'
      - run: sudo apt-get update -q
      - run: |
          sudo apt install -y zstd
          /usr/bin/apt-get install zstd
Y
cat > "$WORK/good.yml" <<'Y'
      # apt-get update contacts Microsoft's server
      - run: sudo bash scripts/ci/apt_install.sh zstd
Y
check "check finds direct calls" test "$(direct_apt_calls "$WORK/bad.yml" /dev/null | wc -l)" -eq 3
check "check accepts the helper and comments" not direct_apt_calls "$WORK/good.yml" /dev/null
check "no direct apt call in .github or scripts/ci (use scripts/ci/apt_install.sh)" \
    not direct_apt_calls "$ROOT/.github" "$ROOT/scripts/ci"

if [ "$FAILS" -ne 0 ]; then
    echo "ci-apt: $FAILS check(s) FAILED"
    exit 1
fi
echo "ci-apt: all checks passed"
