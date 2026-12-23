#!/bin/bash
# Tests for scripts/ci/apt_install.sh (#1549): it removes every
# packages.microsoft.com source, in both apt formats, keeps the others, and
# stops if one is still active; and it stops and retries an apt-get that hangs
# (#1716). Also checks that no workflow or CI script calls apt directly. Needs
# no root and no network: apt-get and dpkg are stubs that record their calls
# (apt-get can hang); only `update --print-uris`, which contacts nothing, goes
# to the real apt-get where there is one.
set -u

ROOT=$(cd "$(dirname "$0")/../.." && pwd)
HELPER=$ROOT/scripts/ci/apt_install.sh
WORK=$(mktemp -d)
FAILS=0

# Each helper runs in the background in a session of its own (setsid), so that
# end_session can end all of it, whatever process groups it has made.
SESSION=
end_session() {
    [ -n "$SESSION" ] || return 0
    local try
    kill -KILL $! 2>/dev/null   # in case it has not got as far as setsid
    wait $! 2>/dev/null
    for ((try = 0; try < 1000; try++)); do
        pkill -KILL -s $! || break
    done
    SESSION=
}
trap 'end_session; rm -rf "$WORK"' EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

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
REAL_SLEEP=$(command -v sleep)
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
case " \$* " in
    *" update "*) stage=update ;;
    *" --download-only "*) stage=download ;;
    *)  # without a download before it, an install downloads the packages itself
        stage=install
        grep -q -- --download-only "$WORK/calls" || [ ! -s "$WORK/hang_download" ] || stage=download ;;
esac
# One line in hang_<stage> is one call that hangs. Its child ignores SIGTERM,
# like a package script that would go on holding the dpkg lock.
if [ -s "$WORK/hang_\$stage" ]; then
    # "slow": some bytes arrive before the call is stopped
    [ "\$(head -1 "$WORK/hang_\$stage")" != slow ] || echo data >> "$WORK/archives/partial/zstd.deb"
    sed -i 1d "$WORK/hang_\$stage"
    (trap '' TERM
     echo \$BASHPID >> "$WORK/children"
     "$WORK/expire" \$PPID "$WORK/limit"
     exec "$REAL_SLEEP" 600) &
    wait
fi
STUB
# expire <pid> <file>: end the limit of the nearest `timeout` from <pid> upwards,
# now that the hang is reached, and write its command line to <file>.
# SIGALRM is what timeout gets when its time is up. So no result depends on how
# fast the machine is: the limits themselves are minutes. Without a limit on the
# call, this is run_helper's own timeout. It signals only that process, in the
# session run_helper made: if it is gone, or its pid has a new owner, or a minute
# has passed, expire ends without a signal.
cat > "$WORK/expire" <<'STUB'
#!/bin/bash
look() {   # look <pid>: set comm, state, parent, session and start (its start time)
    local line f
    { read -r line < "/proc/$1/stat"; } 2>/dev/null || exit 1
    comm=${line#*(}
    comm=${comm%)*}
    read -ra f <<< "${line##*) }"
    state=${f[0]} parent=${f[1]} session=${f[3]} start=${f[19]}
}
look $$
own_session=$session
p=$1
look "$p"
until [ "$comm" = timeout ]; do
    p=$parent
    look "$p"
done
first=$start
tr '\0' ' ' < "/proc/$p/cmdline" > "$2"
while [ "$SECONDS" -lt 60 ]; do
    look "$p"
    [ "$comm $session $start" = "timeout $own_session $first" ] || exit 1
    # Asleep: it has started its command and waits.
    [ "$state" != S ] || { kill -ALRM "$p"; exit; }
done
exit 1
STUB
chmod +x "$WORK/expire"
cat > "$WORK/bin/dpkg" <<STUB
#!/bin/bash
echo "dpkg \$*" >> "$WORK/calls"
STUB
# Every package is installed, except the one named in half_installed: dpkg was
# killed while unpacking it, and only a --reinstall repairs that.
cat > "$WORK/bin/dpkg-query" <<STUB
#!/bin/bash
half=\$(cat "$WORK/half_installed" 2>/dev/null)
[ ! -e "$WORK/unrepairable" ] && grep -q -- "--reinstall \$half" "$WORK/calls" && half=
[[ \$* == *Eflag* ]] && { [ -z "\$half" ] || echo "reinstreq \$half"; exit 0; }
[ -n "\$half" ] && [ "\${*: -1}" = "\$half" ] && { echo half-installed; exit 0; }
echo installed
STUB
printf '#!/bin/sh\n' > "$WORK/bin/sleep"
chmod +x "$WORK"/bin/*

# run_helper <package>...; output in $WORK/out. A helper that puts no limit on a
# hanging call is stopped by the timeout here (exit code 124).
run_helper() {
    end_session
    rm -f "$WORK/calls" "$WORK/children"
    touch "$WORK/calls" "$WORK/children"
    rm -rf "$WORK/archives"
    mkdir -p "$WORK/archives/partial"
    SESSION=1
    PATH="$WORK/bin:$PATH" CI_APT_ETC="$WORK/apt" FAKE_URIS="${FAKE_URIS:-}" \
        CI_APT_LIMITS="601 602 603" CI_APT_ARCHIVES="$WORK/archives" \
        setsid timeout -k 10 900 bash "$HELPER" "$@" > "$WORK/out" 2>&1 &
    wait $!
}
# The recorded calls without their leading -o options.
calls() { sed -E 's/^(-o [^ ]+ )+//' "$WORK/calls"; }
# A child that was sent SIGKILL may take a while to go on a busy machine, so ask
# the kernel: one that was not is asleep with no SIGKILL (bit 8) pending.
children_alive() {
    local pid status end=$((SECONDS + 60))
    while read -r pid; do
        while [ "$SECONDS" -lt "$end" ] && status=$(cat "/proc/$pid/status" 2>/dev/null); do
            [[ $status =~ State:.Z ]] && break
            [[ $status =~ (SigPnd|ShdPnd):.[0-9a-f]*[13579bdf][0-9a-f][0-9a-f]$'\n' ]] && break
            [[ $status =~ State:.S ]] && return 0
        done
    done < "$WORK/children"
    return 1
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
check "update, download, then install of the packages" \
    test "$(calls)" = "update -q
install -y -q --no-install-recommends --download-only qemu-system-arm mtools
install -y -q --no-install-recommends qemu-system-arm mtools"
check "dpkg gets no pty: with one it leaves the process group that is killed" \
    not grep -qv -- '-o Dpkg::Use-Pty=0 ' "$WORK/calls"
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
check "... and names the packages" \
    grep -q 'ERROR: zstd not installed: apt-get update failed 3 times' "$WORK/out"

echo "ci-apt: hanging apt-get (#1716)"
end_session
SESSION=1
setsid "$REAL_SLEEP" 600 &
echo $! > "$WORK/children"
check "check finds a call that is left running" children_alive
update="update -q"
download="install -y -q --no-install-recommends --download-only zstd"
install="install -y -q --no-install-recommends zstd"
hang_once() {   # hang_once <stage> <its limit> <expected calls>
    echo x > "$WORK/hang_$1"
    run_helper zstd
    check "hang in $1: the second try succeeds" test $? -eq 0
    check "... the hanging call had its limit" grep -q "^timeout -k 10 $2 apt-get " "$WORK/limit"
    check "... with the expected calls" test "$(calls)" = "$3"
    check "... and nothing of the stopped call is left running" not children_alive
    rm -f "$WORK/hang_$1"
}
hang_once update 601 "$update
$update
$download
$install"
hang_once download 602 "$update
$download
$download
$install"
hang_once install 603 "$update
$download
$install
dpkg --configure -a
$install"
printf 'x\nx\nx\n' > "$WORK/hang_install"
run_helper zstd
check "every install hangs: gives up by itself" test $? -eq 1
check "... after three tries" test "$(calls | grep -cx -- "$install")" -eq 3
rm -f "$WORK/hang_install"
# apt-get install exits 0 for a half-installed package ("already the newest
# version"), so the helper must not take that for success.
echo zstd > "$WORK/half_installed"
run_helper mtools zstd
check "a half-installed package is reinstalled" test $? -eq 0
check "... before the second try" \
    test "$(calls | sed -n '/^dpkg/,$p' | sed -n 2p)" = "install -y -q --reinstall zstd"
touch "$WORK/unrepairable"
run_helper mtools zstd
check "... and if that does not help, the helper fails" test $? -eq 1
rm -f "$WORK/unrepairable"
echo other > "$WORK/half_installed"
run_helper zstd
check "a package that was not asked for does not fail the first try" \
    test "$(calls | grep -cx -- "$install")" -eq 1
rm -f "$WORK/half_installed"

echo "ci-apt: slow and dead downloads (#1716)"
downloads() { grep -c -- --download-only "$WORK/calls"; }
printf '%s\n' slow slow slow slow slow slow slow > "$WORK/hang_download"
run_helper zstd
check "a download that needs eight tries is waited for" test $? -eq 0
check "... with one update and one install" \
    test "$(calls | grep -cx -e "$update" -e "$install")" -eq 2
printf '%s\n' slow slow slow slow slow slow slow slow slow > "$WORK/hang_download"
run_helper zstd
check "still not there after eight: gives up by itself" test $? -eq 1
check "... after eight tries" test "$(downloads)" -eq 8
check "... without installing" not grep -q -- '--no-install-recommends zstd' "$WORK/calls"
check "... says which call was stopped" grep -q 'stopped after 602 s: apt-get .*--download-only' "$WORK/out"
check "... and names the packages" \
    grep -q 'ERROR: zstd not installed: download not finished after 8 tries' "$WORK/out"
printf '%s\n' slow slow slow > "$WORK/hang_download"
run_helper --download-tries 2 zstd
check "--download-tries 2 gives up after two" test "$? $(downloads)" = "1 2"
printf '%s\n' x x slow x x x x > "$WORK/hang_download"
run_helper zstd
check "no byte in three tries in a row: gives up early" test "$? $(downloads)" = "1 6"
check "... and says so" \
    grep -q 'ERROR: zstd not installed: no progress in 3 download tries' "$WORK/out"
rm -f "$WORK/hang_download"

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
