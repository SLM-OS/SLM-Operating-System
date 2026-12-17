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
# CI_APT_ETC (default /etc/apt) is for the test.
set -euo pipefail

BLOCKED_HOST=packages.microsoft.com
APT_ETC=${CI_APT_ETC:-/etc/apt}

if [ $# -eq 0 ]; then
    echo "usage: sudo $0 <package>..." >&2
    exit 2
fi

apt=(apt-get -o "Dir::Etc=$APT_ETC")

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
uris=$("${apt[@]}" update --print-uris)
if grep -iF "$BLOCKED_HOST" <<< "$uris" >&2; then
    echo "apt_install: ERROR: $BLOCKED_HOST is still an active apt source (above)" >&2
    exit 1
fi
echo "apt_install: active sources:"
sed -n "s/^'\(.*\)\/dists\/\([^/]*\)\/InRelease'.*/    \1 \2/p" <<< "$uris"

# The Ubuntu mirrors fail now and then: three tries.
for try in 1 2 3; do
    "${apt[@]}" update -q && break
    [ "$try" -lt 3 ] || { echo "apt_install: ERROR: apt-get update failed 3 times" >&2; exit 1; }
    sleep "$((try * 10))"
done
"${apt[@]}" install -y -q --no-install-recommends "$@"
