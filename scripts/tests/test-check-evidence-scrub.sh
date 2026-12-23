#!/bin/bash
#
# test-check-evidence-scrub.sh - Host-only test for scripts/check-evidence-scrub.py.
#
# Each case writes one evidence file into a scratch git repository and runs the
# check, --fix or --verify on it. The addresses and names are made up.
set -euo pipefail

CHECK="$(cd "$(dirname "$0")/.." && pwd)/check-evidence-scrub.py"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
R="$WORK/repo"
E="$R/docs/evidence/run"
MAC=02:aa:bb:cc:dd:0e
fails=0

ok()  { echo "PASS: $1"; }
bad() { echo "FAIL: $1"; fails=$((fails + 1)); }

# run <args...>: the check's output in $out, its status in $rc
run() { rc=0; out="$(python3 "$CHECK" --root "$R" "$@" 2>&1)" || rc=$?; }

fresh() {
    rm -rf "$R"; mkdir -p "$E"
    git -C "$R" init -q
    echo '*.log' > "$R/.gitignore"
    echo "clean" > "$E/clean.txt"
}
commit() {
    git -C "$R" add -A
    git -C "$R" -c user.name=t -c user.email=t@example.invalid commit -qm "$1"
}

# expect <name> <0|1> <printf format>: a check of one file with this content
expect() {
    fresh; printf "$3" > "$E/case.txt"
    run
    if [ "$rc" = "$2" ]; then ok "$1"; else bad "$1 (exit $rc): $out"; fi
}

expect "clean tree passes" 0 'idle 6.6 W\n'
expect "MAC with colons" 1 "link/ether $MAC brd\n"
expect "MAC with dashes, upper case" 1 '02-AA-BB-CC-DD-0E\n'
expect "MAC right after 'MAC:'" 1 "MAC:$MAC\n"
expect "MAC after a word ending in hex letters" 1 "iface:$MAC\n"
expect "broadcast address" 1 'brd ff:ff:ff:ff:ff:ff\n'
expect "UEFI's bare MAC" 1 'UEFI PXEv4 (MAC:02AABBCCDD0E)\n'
expect "MAC in an interface name" 1 'enx02aabbccdd0e: UP\n'
expect "MAC after NUL and invalid UTF-8" 1 "\\\\000\\\\377 $MAC\n"
expect "home path" 1 'cd /home/someone/projects\n'
expect "home path at the end of the file" 1 'HOME=/home/someone'
expect "placeholders pass" 0 'link <mac> ~/projects /home/<user>/x enx<mac>\n'
expect "key fingerprint is no MAC" 0 '02:aa:bb:cc:dd:0e:11:22:33:44:55:66:77:88:99:00\n'
expect "PCI serial number is no MAC" 0 '01-00-00-00-68-4c-e0-00\n'
expect "date and time are no MAC" 0 '2026-12-23-10-20-30 10:20:30\n'
expect "sha256 is no MAC" 0 'c9b035fd4583dfd55daea42eb25b03471ec50607fc25bfd17aa94453e64b4a0a\n'

fresh; echo "$MAC" > "$E/case.txt"; run
case "$out" in *"$MAC"*) bad "the value is printed" ;; *) ok "the value is not printed" ;; esac
case "$out" in *"docs/evidence/run/case.txt: 1 x MAC address, first in line 1"*) ok "file and line are named" ;; *) bad "file not named: $out" ;; esac

# git ignores a new .log; the check sees it once it is added.
fresh; echo "$MAC" > "$E/case.log"; git -C "$R" add -f docs/evidence/run/case.log; run
[ "$rc" = 1 ] && ok "a force-added .log is read" || bad "a force-added .log is read"

fresh; mv "$E/clean.txt" "$E/enx02aabbccdd0e.txt"; run
[ "$rc" = 1 ] && ok "MAC in a file name" || bad "MAC in a file name"

rm -rf "$R/docs/evidence"; run
[ "$rc" = 1 ] && ok "no evidence at all is an error" || bad "no evidence at all is an error"

# --fix and --verify: raw bytes, line endings and a tar archive.
fresh
printf 'a\r\nb\000\377 %s\r/home/someone/x ~ <mac>\n' "$MAC" > "$E/raw.txt"
printf 'a\r\nb\000\377 <mac>\r~/x ~ <mac>\n' > "$WORK/want.txt"
mkdir "$WORK/m"; echo "eth0 $MAC" > "$WORK/m/two.log"; echo "/home/someone" > "$WORK/m/one.log"
chmod 640 "$WORK/m/two.log"; touch -d '2026-01-02 03:04:05.6' "$WORK/m/one.log"
tar -C "$WORK/m" -cJf "$E/logs.tar.xz" ./two.log ./one.log
echo "$MAC" | gzip > "$E/other.gz"
commit before
run docs/evidence/run/logs.tar.xz
[ "$rc" = 1 ] && [[ "$out" == *'logs.tar.xz!./two.log'* && "$out" == *'logs.tar.xz!./one.log'* ]] \
    && ok "archive members are read" || bad "archive members are read: $out"
run docs/evidence/run/other.gz
[ "$rc" = 1 ] && ok ".gz content is read" || bad ".gz content is read"
run --fix
[ "$rc" = 1 ] && [[ "$out" == *"2 file(s) scrubbed, 1 left"* ]] && ok "--fix leaves and reports a .gz" || bad "--fix: $out"
git -C "$R" rm -qf docs/evidence/run/other.gz; git -C "$R" commit -qm x --author 't <t@example.invalid>' 2>/dev/null \
    || git -C "$R" -c user.name=t -c user.email=t@example.invalid commit -qm x
cmp -s "$E/raw.txt" "$WORK/want.txt" && ok "--fix changes only the spans" || bad "--fix changes only the spans"
[ "$(tar -tJvf "$E/logs.tar.xz" | awk '{print $1, $6}')" = "$(printf -- '-rw-r----- ./two.log\n%s ./one.log' "$(stat -c %A "$WORK/m/one.log")")" ] \
    && ok "--fix keeps member order and modes" || bad "member order or modes: $(tar -tJvf "$E/logs.tar.xz")"
run
[ "$rc" = 0 ] && ok "a fixed tree passes" || bad "a fixed tree passes: $out"
run --verify HEAD
[ "$rc" = 0 ] && [[ "$out" == *"2 changed files (3 with"*"2 MAC addresses and 2 home paths replaced, 0 file"* ]] \
    && ok "--verify accepts a fix" || bad "--verify accepts a fix: $out"
cp "$E/raw.txt" "$WORK/keep"
printf 'X' | dd of="$E/raw.txt" bs=1 conv=notrunc status=none; run --verify HEAD
[ "$rc" = 1 ] && ok "--verify catches a changed byte" || bad "--verify catches a changed byte"
{ cat "$WORK/keep"; echo more; } > "$E/raw.txt"; run --verify HEAD
[ "$rc" = 1 ] && ok "--verify catches an added line" || bad "--verify catches an added line"
sed 's/^a/<mac>/' "$WORK/keep" > "$E/raw.txt"; run --verify HEAD
[ "$rc" = 1 ] && ok "--verify catches a marker for something else" || bad "--verify catches a marker for something else"
cp "$WORK/keep" "$E/raw.txt"
printf 'eth0 <mac>\n' > "$WORK/m/two.log"; echo "~" > "$WORK/m/one.log"
tar -C "$WORK/m" -cJf "$E/logs.tar.xz" ./one.log ./two.log; run --verify HEAD
[ "$rc" = 1 ] && ok "--verify catches reordered members" || bad "--verify catches reordered members"

if [ "$fails" -ne 0 ]; then
    echo "check-evidence-scrub self-test: $fails case(s) failed"
    exit 1
fi
echo "check-evidence-scrub self-test: all cases passed"
