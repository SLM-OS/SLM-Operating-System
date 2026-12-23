#!/bin/bash
# Install Ubuntu packages on a CI runner without contacting
# packages.microsoft.com (#1549). Every apt step in .github/workflows goes
# through this script; scripts/tests/test-ci-apt.sh checks that.
#
#   sudo scripts/ci/apt_install.sh <package>...
#
# GitHub's runner image enables Microsoft's repository. SLM-OS needs nothing
# from it, but `apt-get update` contacts it and fails when it answers 403.
# The entries are found by their host, not by file name, because the image
# decides the names.
#
# Exits non-zero unless every package is installed: without the firmware
# package, for one, the kernel would build with only a warning (#1716).
#
# CI_APT_ETC (default /etc/apt) and CI_APT_LIMITS are for the test.
set -euo pipefail

BLOCKED_HOST=packages.microsoft.com
APT_ETC=${CI_APT_ETC:-/etc/apt}

if [ $# -eq 0 ]; then
    echo "usage: sudo $0 <package>..." >&2
    exit 2
fi

# Without a pty, dpkg stays in apt's process group, where limited() reaches it.
apt=(apt-get -o "Dir::Etc=$APT_ETC" -o Acquire::http::Timeout=30
     -o DPkg::Lock::Timeout=60 -o Dpkg::Use-Pty=0)
# Seconds for each update, download and install. Three tries take 13 minutes
# if every download hangs, and under 25 if the other calls hang too; the
# tightest job that installs packages on GitHub's image has 30.
read -r update_s download_s install_s <<< "${CI_APT_LIMITS:-90 240 120}"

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

# The mirrors fail now and then, and some runners get a 109 MB package at
# 60-220 kB/s (#1716), which apt's own timeout does not stop because data keeps
# arriving. So: three tries, each call with a limit. The download is a step of
# its own: stopping it leaves dpkg alone, and the next try continues the
# partial file.
install_packages() {
    limited "$update_s" "${apt[@]}" update -q &&
        limited "$download_s" "${apt[@]}" install -y -q --no-install-recommends --download-only "$@" &&
        limited "$install_s" "${apt[@]}" install -y -q --no-install-recommends "$@" &&
        all_installed "$@"
}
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
    install_packages "$@" && exit 0
    echo "apt_install: try $try of 3 failed" >&2
    [ "$try" -lt 3 ] || break
    sleep "$((try * 10))"
    repair
done
echo "apt_install: ERROR: not installed after 3 tries: $*" >&2
exit 1
