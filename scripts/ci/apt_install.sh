#!/bin/bash
# Install Ubuntu packages on a CI runner without contacting
# packages.microsoft.com (#1549). Every apt step in .github/workflows goes
# through this script; scripts/tests/test-ci-apt.sh checks that.
#
#   sudo scripts/ci/apt_install.sh [--download-tries <n>] <package>...
#
# The download gets up to <n> tries of 4 minutes. The default 8 (32 minutes)
# suits a job with a timeout-minutes of 45; other jobs pass their own <n>,
# which scripts/tests/test-ci-cells.py checks.
#
# GitHub's runner image enables Microsoft's repository. SLM-OS needs nothing
# from it, but `apt-get update` contacts it and fails when it answers 403.
# The entries are found by their host, not by file name, because the image
# decides the names.
#
# Exits non-zero unless every package is installed: without the firmware
# package, for one, the kernel would build with only a warning (#1716).
#
# CI_APT_ETC (default /etc/apt), CI_APT_ARCHIVES and CI_APT_LIMITS are for the
# test.
set -euo pipefail

BLOCKED_HOST=packages.microsoft.com
APT_ETC=${CI_APT_ETC:-/etc/apt}

ARCHIVES=${CI_APT_ARCHIVES:-/var/cache/apt/archives}
download_tries=8

if [ "${1:-}" = --download-tries ] && [[ ${2:-} =~ ^[1-9][0-9]*$ ]]; then
    download_tries=$2
    shift 2
fi
if [ $# -eq 0 ] || [[ $1 == -* ]]; then
    echo "usage: sudo $0 [--download-tries <n>] <package>..." >&2
    exit 2
fi

# Without a pty, dpkg stays in apt's process group, where limited() reaches it.
apt=(apt-get -o "Dir::Etc=$APT_ETC" -o Acquire::http::Timeout=30
     -o DPkg::Lock::Timeout=60 -o Dpkg::Use-Pty=0)
# Seconds for each update, download and install. The package lists are 13 MB,
# 3.5 minutes at 60 kB/s.
read -r update_s download_s install_s <<< "${CI_APT_LIMITS:-240 240 120}"

# Remove entries from the .list (one per line) and .sources (deb822, one per
# paragraph) files, keeping every other entry of the same file. Comments
# don't count as entries.
shopt -s nullglob
for f in "$APT_ETC/sources.list" "$APT_ETC"/sources.list.d/*.{list,sources}; do
    grep -v '^[[:space:]]*#' "$f" 2>/dev/null | grep -qiF "$BLOCKED_HOST" || continue
    echo "apt_install: removing $BLOCKED_HOST from $f:"
    sed 's/^/    /' "$f"
    new=$(mktemp)
    if [[ $f == *.sources ]]; then
        sed 's/^[[:space:]]*$//' "$f" | awk -v host="$BLOCKED_HOST" '
            BEGIN { RS = ""; ORS = "\n\n" }
            { entry = tolower($0); gsub(/(^|\n)#[^\n]*/, "", entry) }
            !index(entry, host)' > "$new"
    else
        awk -v host="$BLOCKED_HOST" \
            '/^[[:space:]]*#/ || !index(tolower($0), host)' "$f" > "$new"
    fi
    cat "$new" > "$f"   # keeps the file's owner and mode
    rm -f "$new"
done

# Ask apt itself what it would fetch, so an entry missed above stops the job
# here. --print-uris contacts nothing.
uris=$(timeout -k 10 60 "${apt[@]}" update --print-uris)
if grep -iF "$BLOCKED_HOST" <<< "$uris" >&2; then
    echo "apt_install: ERROR: $BLOCKED_HOST is still an active apt source (above)" >&2
    exit 1
fi
echo "apt_install: active sources:"
sed -n "s/^'\(.*\)\/dists\/\([^/]*\)\/InRelease'.*/    \1 \2/p" <<< "$uris"

# Run a command for at most <seconds>. If it is stopped, kill what is left of
# its process group (`timeout` makes one, with its own pid), so that no dpkg or
# package script goes on holding the dpkg lock.
limited() {   # limited <seconds> <command>...
    local seconds=$1 rc=0 pid
    shift
    timeout -k 10 "$seconds" "$@" &
    pid=$!
    wait "$pid" || rc=$?
    if [ "$rc" -eq 124 ] || [ "$rc" -eq 137 ]; then
        kill -KILL -- "-$pid" 2>/dev/null || true
        echo "apt_install: stopped after $seconds s: $*" >&2
    fi
    return "$rc"
}

packages=$*
give_up() {
    echo "apt_install: ERROR: $packages not installed: $1" >&2
    exit 1
}

# The mirrors fail now and then: three tries.
for try in 1 2 3; do
    limited "$update_s" "${apt[@]}" update -q && break
    [ "$try" -lt 3 ] || give_up "apt-get update failed 3 times"
    sleep "$((try * 10))"
done

# Some runners get the 109 MB firmware package at 60-220 kB/s (#1716). apt's
# own timeout does not stop that, because data keeps arriving. Each try is a
# new connection that continues the partial file, so a slow download still
# gets there; one that brings nothing three times in a row is given up. The
# download is a step of its own because stopping it leaves dpkg alone.
downloaded() {   # bytes of packages in apt's cache, partial files included
    { find "$ARCHIVES" -name '*.deb' -printf '%s\n' 2>/dev/null || true; } |
        awk '{ n += $1 } END { printf "%d", n }'
}
idle=0
have=$(downloaded)
for ((try = 1; ; try++)); do
    limited "$download_s" "${apt[@]}" install -y -q --no-install-recommends --download-only "$@" && break
    now=$(downloaded)
    echo "apt_install: download try $try of $download_tries: $((now - have)) bytes more, $now in all" >&2
    if [ "$now" -gt "$have" ]; then idle=0; else idle=$((idle + 1)); fi
    have=$now
    [ "$idle" -lt 3 ] || give_up "no progress in 3 download tries"
    [ "$try" -lt "$download_tries" ] || give_up "download not finished after $try tries"
    sleep "$((idle * 10))"
done

# apt-get exits 0 for a package that a stopped dpkg left half unpacked: it is
# "already the newest version".
all_installed() {
    local pkg state
    for pkg in "$@"; do
        state=$(dpkg-query -W -f '${db:Status-Status}' "$pkg") || return 1
        [ "$state" = installed ] ||
            { echo "apt_install: $pkg is $state, not installed" >&2; return 1; }
    done
}
# Finish what a stopped install left half configured or half unpacked. If this
# fails, so does the next try.
repair() {
    local broken
    limited "$install_s" dpkg --configure -a || true
    broken=$(dpkg-query -W -f '${db:Status-Eflag} ${binary:Package}\n' |
        sed -n 's/^reinstreq //p') || true
    # shellcheck disable=SC2086  # one word per package
    [ -z "$broken" ] || limited "$install_s" "${apt[@]}" install -y -q --reinstall $broken || true
}
for try in 1 2 3; do
    limited "$install_s" "${apt[@]}" install -y -q --no-install-recommends "$@" &&
        all_installed "$@" && exit 0
    echo "apt_install: install try $try of 3 failed" >&2
    [ "$try" -lt 3 ] || give_up "installation failed 3 times"
    sleep "$((try * 10))"
    repair
done
