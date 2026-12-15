#!/usr/bin/env bash
# test-jetson-uefi-net-smoke.sh — host test for
# scripts/tests/jetson-uefi-net-smoke.sh (#1312): parses a captured
# `ifconfig` (escape sequences and \r included) and passes or fails each
# check correctly. ping, ip, ssh and iperf3 are stubs; the TCP shell is a
# small fake server on 127.0.0.2 / 127.0.0.3.
set -uo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
SMOKE="$HERE/jetson-uefi-net-smoke.sh"
T=$(mktemp -d)
trap 'kill $SRV 2>/dev/null; rm -rf "$T"' EXIT
fails=0
ok()   { echo "  ok   $*"; }
fail() { echo "  FAIL $*"; sed 's/^/       | /' "$T/out"; fails=$((fails + 1)); }

mkdir -p "$T/bin"
stub() { printf '#!/usr/bin/env bash\n%s\n' "$2" > "$T/bin/$1"; chmod +x "$T/bin/$1"; }
stub ping 'ip="${@: -1}"; grep -qx "$ip" "$T_DIR/ping_down" 2>/dev/null && { echo "3 packets transmitted, 0 received"; exit 1; }
echo "3 packets transmitted, 3 received, 0% packet loss"'
# ip neigh show <ip>: MACs from $T/neigh ("<ip> <mac>")
stub ip 'awk -v ip="$3" "\$1 == ip { print ip \" dev wlp4s0 lladdr \" \$2 \" REACHABLE\" }" "$T_DIR/neigh"'
stub ssh 'for a; do case "$a" in root@*) h=${a#root@} ;; esac; done
grep -qx "$h" "$T_DIR/ssh_down" 2>/dev/null && { echo "Permission denied"; exit 255; }
[ "$("$SSH_ASKPASS")" = "pw123" ] || { echo "Permission denied (password)"; exit 255; }
cat > /dev/null; printf "SLM-OS Debug Shell (ssh)\r\nslmos> net status\r\nNetwork: UP\r\n"; exit 255'
stub iperf3 'echo "{\"end\":{\"sum_received\":{\"bits_per_second\":93500000.0}}}"'

# Fake TCP shell: prompt, then "Network: UP" for `net status`.
cat > "$T/srv.py" <<'PY'
import socket, sys, threading
def serve(addr, port):
    s = socket.socket(); s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    s.bind((addr, port)); s.listen(4)
    while True:
        c, _ = s.accept()
        c.sendall(b"SLM-OS shell\r\nslmos> ")
        buf = b""
        while b"\n" not in buf:
            d = c.recv(100)
            if not d: break
            buf += d
        if buf.strip() == b"net status":
            c.sendall(b"Network: UP\r\n  Interface: eth0\r\nslmos> ")
        c.close()
port = int(sys.argv[1])
for a in ("127.0.0.2", "127.0.0.3"):
    threading.Thread(target=serve, args=(a, port), daemon=True).start()
threading.Event().wait()
PY
PORT=$((20000 + RANDOM % 20000))
python3 -I "$T/srv.py" "$PORT" & SRV=$!
# Wait until both fake shells answer (no fixed sleep). The probe reads the
# banner and sends an empty line, as a client would, so the server's
# connection ends cleanly instead of with a reset.
cat > "$T/probe.py" <<'PY'
import socket, sys
for a in ("127.0.0.2", "127.0.0.3"):
    c = socket.create_connection((a, int(sys.argv[1])), 1)
    c.recv(100); c.sendall(b"\n"); c.close()
PY
for _ in $(seq 250); do python3 -I "$T/probe.py" "$PORT" 2>/dev/null && break; sleep 0.02; done

ESC=$'\x1b'
cat > "$T/ifconfig.txt" <<EOF
${ESC}[1mslmos> ifconfig${ESC}[0m
eth0: flags=UP,DHCP(bound),DEFAULT
     ether 3c:6d:66:b5:49:08
     inet 127.0.0.2  netmask 255.255.255.0
     gateway 192.168.4.1
usb0: flags=UP,DHCP(bound)
     ether a0:ce:c8:0e:9a:21
     inet 127.0.0.3  netmask 255.255.255.0
     gateway 192.168.4.1
slmos>
EOF
sed -i 's/$/\r/' "$T/ifconfig.txt"
printf '127.0.0.2 3c:6d:66:b5:49:08\n127.0.0.3 a0:ce:c8:0e:9a:21\n' > "$T/neigh"

# The ssh stub answers at once, so the waits that give a real board time
# to answer are not needed here (the script defaults to 3 s and 1 s).
export T_DIR="$T" PATH="$T/bin:$PATH" TSH_PORT="$PORT" SSH_CMD_WAIT=0 SSH_EXIT_WAIT=0
run() { "$SMOKE" --ifconfig "$T/ifconfig.txt" --password pw123 --iperf-secs 1 "$@" > "$T/out" 2>&1; }
echo "test-jetson-uefi-net-smoke:"

if run && grep -q "net-smoke: PASS" "$T/out" && [ "$(grep -c ' PASS ' "$T/out")" = 12 ]; then
    ok "both interfaces: dhcp, ping, arp, tsh, ssh, iperf3 all PASS"
else fail "all-good run"; fi

: > "$T/neigh.bak"; cp "$T/neigh" "$T/neigh.bak"
printf '127.0.0.2 3c:6d:66:b5:49:08\n127.0.0.3 3c:6d:66:b5:49:08\n' > "$T/neigh"
if ! run && grep -qE "usb0 +arp +FAIL" "$T/out"; then ok "reply from the wrong NIC fails arp"
else fail "arp mismatch not caught"; fi
cp "$T/neigh.bak" "$T/neigh"

echo 127.0.0.3 > "$T/ping_down"
if ! run && grep -qE "usb0 +ping +FAIL" "$T/out" && grep -qE "eth0 +ping +PASS" "$T/out"; then ok "ping failure on one interface"
else fail "ping failure"; fi
rm "$T/ping_down"

if ! "$SMOKE" --ifconfig "$T/ifconfig.txt" --password wrong --iperf-secs 1 > "$T/out" 2>&1 \
   && grep -qE "eth0 +ssh +FAIL" "$T/out"; then ok "ssh login failure"
else fail "ssh failure"; fi

sed 's/usb0: flags=UP,DHCP(bound)/usb0: flags=UP,DHCP(selecting)/' "$T/ifconfig.txt" > "$T/if2"; mv "$T/if2" "$T/ifconfig.txt"
if ! run && grep -qE "usb0 +dhcp +FAIL" "$T/out"; then ok "unbound DHCP fails"
else fail "DHCP state"; fi

if ! "$SMOKE" --ifconfig "$T/ifconfig.txt" --require eth0,wlan0 --no-ssh --no-iperf3 > "$T/out" 2>&1 \
   && grep -qE "wlan0 +dhcp +FAIL +not in" "$T/out" && grep -qE "eth0 +ssh +SKIP" "$T/out"; then
    ok "missing interface fails; --no-ssh/--no-iperf3 skip"
else fail "missing interface / skips"; fi

TSH_PORT=$((PORT + 1))
export TSH_PORT
if ! run --require eth0 && grep -qE "eth0 +tsh +FAIL" "$T/out"; then ok "TCP shell unreachable fails"
else fail "tsh failure"; fi

# The ssh waits were 0 above; a real board keeps 3 s and 1 s.
: > "$T/out"
if grep -qF 'SSH_CMD_WAIT="${SSH_CMD_WAIT:-3}"; SSH_EXIT_WAIT="${SSH_EXIT_WAIT:-1}"' "$SMOKE"; then
    ok "ssh waits default to 3 s and 1 s"
else fail "ssh wait defaults changed"; fi

[ "$fails" -eq 0 ] && echo "test-jetson-uefi-net-smoke: PASS" || { echo "test-jetson-uefi-net-smoke: $fails FAILED"; exit 1; }
