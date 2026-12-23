#!/bin/bash
# Host test for scripts/ssh-handshake-time.sh (#1559), with stub ssh and
# sshpass on PATH (no network, no board): N runs reach the prompt and print
# the three phases and median/min/max; a host key other than ssh-ed25519, a
# fingerprint mismatch, a session with no prompt and a missing SSHPASS fail;
# the killed session leaves no stub process behind.
set -u
here="$(cd "$(dirname "$0")/../.." && pwd)"
script="$here/scripts/ssh-handshake-time.sh"
tmp="$(mktemp -d)"
trap 'pkill -f "$tmp/bin/ssh" 2> /dev/null; rm -rf "$tmp"' EXIT
mkdir -p "$tmp/bin"

cat > "$tmp/bin/sshpass" <<'EOF'
#!/bin/bash
[ "$1" = -e ] && shift
[ -n "${SSHPASS:-}" ] || { echo "stub sshpass: no SSHPASS" >&2; exit 3; }
exec "$@"
EOF
cat > "$tmp/bin/ssh" <<'EOF'
#!/bin/bash
[ "$1" = -V ] && { echo "OpenSSH_stub" >&2; exit 0; }
key="${STUB_KEY:-ssh-ed25519 SHA256:STUBKEY}"
echo "debug1: Connecting to host [127.0.0.1] port 2222." >&2
sleep 0.05; echo "debug1: Connection established." >&2
sleep 0.05; printf 'debug1: Server host key: %s\r\n' "$key" >&2   # CR LF, as OpenSSH -v
sleep 0.05; echo "debug1: SSH2_MSG_NEWKEYS received" >&2
sleep 0.10; echo "Authenticated to 127.0.0.1 ([127.0.0.1]:2222) using \"password\"." >&2
if [ "${STUB_MODE:-ok}" = ok ]; then
    sleep 0.05; printf 'SLM-OS Debug Shell\r\nslmos> '
fi
sleep 30
EOF
chmod +x "$tmp/bin/sshpass" "$tmp/bin/ssh"
export PATH="$tmp/bin:$PATH"
export SSHPASS=pw

fail() { echo "FAIL: $1"; cat "$tmp/out"; exit 1; }

bash "$script" -n 3 --pause 0 --csv "$tmp/runs.csv" \
    --fingerprint SHA256:STUBKEY 127.0.0.1 > "$tmp/out" 2>&1 || fail "3 good runs did not exit 0"
grep -q '^total (s): n=3 median ' "$tmp/out" || fail "no median line"
[ "$(grep -cE '^[123] +0\.[0-9]{3} +0\.[0-9]{3} +0\.[0-9]{3} +0\.[0-9]{3}  ssh-ed25519 SHA256:STUBKEY$' "$tmp/out")" = 3 ] \
    || fail "expected 3 run lines with tcp, kex, auth and total"
awk -F, 'NR > 1 && !($2 < $3 && $3 < $4 && $4 < $5) { bad = 1 } END { exit bad || NR != 4 }' \
    "$tmp/runs.csv" || { cat "$tmp/runs.csv"; fail "csv phases not increasing or not 3 rows"; }
sleep 0.5
pgrep -f "$tmp/bin/ssh" > /dev/null && fail "a stub ssh outlived its run"

STUB_KEY="ssh-rsa SHA256:OTHER" bash "$script" -n 1 127.0.0.1 > "$tmp/out" 2>&1 \
    && fail "an ssh-rsa host key was accepted"
grep -q "not ssh-ed25519" "$tmp/out" || fail "no host key type reason"

bash "$script" -n 1 --fingerprint SHA256:WRONG 127.0.0.1 > "$tmp/out" 2>&1 \
    && fail "a fingerprint mismatch was accepted"
grep -q "is not the expected SHA256:WRONG" "$tmp/out" || fail "no fingerprint reason"

STUB_MODE=noprompt bash "$script" -n 1 --timeout 2 127.0.0.1 > "$tmp/out" 2>&1 \
    && fail "a session with no prompt passed"
grep -q "FAIL: no prompt within 2s" "$tmp/out" || fail "no timeout reason"

SSHPASS= bash "$script" 127.0.0.1 > "$tmp/out" 2>&1
[ $? -eq 2 ] || fail "missing SSHPASS was not a usage error"
echo "test-ssh-handshake-time: ok"
