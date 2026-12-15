#!/usr/bin/env bash
#
# jetson-uefi-net-smoke.sh — host half of the UEFI-direct networking smoke
# test (#1312). The board side (boot, `ifconfig`, `adduser`, `iperf3d
# start`) goes through labctl serial_send, as the /deploy-and-test skill's
# "Networking smoke mode" describes; this script never touches the serial
# console or ser2net. It reads the board's `ifconfig` output from a file
# and checks each required interface from the host:
#
#   dhcp    `ifconfig` shows the interface UP with DHCP(bound) and an inet
#           address
#   ping    the host reaches that address (3 ICMP echoes)
#   arp     the host's neighbour entry for the address is the interface's
#           own MAC (so the reply came from that NIC, not the other one)
#   tsh     the TCP shell on port 2323 answers `net status` with "Network: UP"
#   ssh     sshd on port 2222 accepts the password login; `net status` sent
#           on stdin answers Network: UP
#           (skipped with --no-ssh)
#   iperf3  a 5 s TCP run against the board's iperf3d on port 5201
#           reports a non-zero rate (skipped with --no-iperf3)
#
# Usage:
#   jetson-uefi-net-smoke.sh --ifconfig <file> [--require eth0,usb0]
#                            [--password <pw>] [--no-ssh] [--no-iperf3]
#                            [--iperf-secs N]
# Prints one line per check and a final "net-smoke: PASS" or
# "net-smoke: FAIL (<n> checks failed)"; exits 0 on PASS.
#
# Environment: IPERF3 (iperf3 binary, default `iperf3`), TSH_PORT (2323),
# SSH_PORT (2222), IPERF_PORT (5201). SSH_CMD_WAIT (3) and SSH_EXIT_WAIT (1)
# are the seconds the ssh check waits after sending `net status` and after
# `exit`, so the board's answer arrives before the session closes; the host
# test (stub ssh) sets them to 0.

set -uo pipefail

IFFILE=""; REQUIRE="eth0,usb0"; PASSWORD=""; DO_SSH=1; DO_IPERF=1; IPERF_SECS=5
while [ $# -gt 0 ]; do
    case "$1" in
        --ifconfig) IFFILE="$2"; shift 2 ;;
        --require) REQUIRE="$2"; shift 2 ;;
        --password) PASSWORD="$2"; shift 2 ;;
        --no-ssh) DO_SSH=0; shift ;;
        --no-iperf3) DO_IPERF=0; shift ;;
        --iperf-secs) IPERF_SECS="$2"; shift 2 ;;
        *) echo "net-smoke: unknown argument $1" >&2; exit 2 ;;
    esac
done
[ -f "$IFFILE" ] || { echo "net-smoke: --ifconfig <file> is required" >&2; exit 2; }
[ "$DO_SSH" = 0 ] || [ -n "$PASSWORD" ] || { echo "net-smoke: --password or --no-ssh" >&2; exit 2; }
IPERF3="${IPERF3:-iperf3}"
TSH_PORT="${TSH_PORT:-2323}"; SSH_PORT="${SSH_PORT:-2222}"; IPERF_PORT="${IPERF_PORT:-5201}"
SSH_CMD_WAIT="${SSH_CMD_WAIT:-3}"; SSH_EXIT_WAIT="${SSH_EXIT_WAIT:-1}"
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
fails=0
res() {  # <if> <check> <PASS|FAIL|SKIP> <detail>
    printf 'net-smoke: %-5s %-7s %-4s %s\n' "$1" "$2" "$3" "$4"
    [ "$3" != FAIL ] || fails=$((fails + 1))
}

# `ifconfig` blocks: "<if>: flags=..." then "ether <mac>", "inet <ip> ...".
# Serial captures may carry \r and escape sequences; strip them.
parse() {
    sed 's/\x1b\[[0-9;]*[A-Za-z]//g; s/\r//g' "$IFFILE" | awk -v want="$1" '
        /^[ \t]*[a-z]+[0-9]+: flags=/ { n = $1; sub(/^[ \t]*/, "", n); sub(/:$/, "", n); cur = n;
                                       if (cur == want) flags = $2; next }
        cur == want && $1 == "ether" { mac = $2 }
        cur == want && $1 == "inet"  { ip = $2 }
        END { print flags " " mac " " ip }'
}

# TCP shell: send `net status`, look for "Network: UP".
tsh() {
    python3 -I - "$1" "$TSH_PORT" <<'PY'
import socket, sys, time
s = socket.create_connection((sys.argv[1], int(sys.argv[2])), timeout=10)
s.settimeout(0.3)
def read(limit):
    buf, end = b"", time.time() + limit
    while time.time() < end:
        try:
            d = s.recv(65536)
        except socket.timeout:
            if buf.rstrip().endswith(b"slmos>"):
                break
            continue
        if not d:
            break
        buf += d
        if buf.rstrip().endswith(b"slmos>"):
            break
    return buf.decode("utf-8", "replace")
read(3)
s.sendall(b"net status\r\n")
out = read(10)
s.close()
sys.exit(0 if "Network: UP" in out else 1)
PY
}

IFS=, read -r -a IFACES <<< "$REQUIRE"
for ifn in "${IFACES[@]}"; do
    read -r flags mac ip <<< "$(parse "$ifn")"
    if [ -z "$flags" ]; then res "$ifn" dhcp FAIL "not in the ifconfig output"; continue; fi
    case "$flags" in
        *UP*DHCP\(bound\)*) [ -n "$ip" ] && res "$ifn" dhcp PASS "$ip ($flags)" \
                                || { res "$ifn" dhcp FAIL "bound but no inet line"; continue; } ;;
        *) res "$ifn" dhcp FAIL "flags $flags"; continue ;;
    esac

    if ping -c 3 -W 2 "$ip" > "$T/ping" 2>&1; then
        res "$ifn" ping PASS "$(grep -oE '[0-9]+ received' "$T/ping")"
    else res "$ifn" ping FAIL "$(tail -n 2 "$T/ping" | head -n 1)"; fi

    got=$(ip neigh show "$ip" 2>/dev/null | grep -oE 'lladdr [0-9a-f:]+' | cut -d' ' -f2)
    if [ -z "$mac" ]; then res "$ifn" arp SKIP "no ether line in ifconfig"
    elif [ "${got,,}" = "${mac,,}" ]; then res "$ifn" arp PASS "$got"
    else res "$ifn" arp FAIL "host sees ${got:-nothing} for $ip, $ifn is $mac"; fi

    if tsh "$ip" 2>"$T/tsh"; then res "$ifn" tsh PASS "port $TSH_PORT, net status: Network: UP"
    else res "$ifn" tsh FAIL "port $TSH_PORT: $(tail -n 1 "$T/tsh")"; fi

    if [ "$DO_SSH" = 1 ]; then
        printf '#!/bin/sh\nprintf "%%s\\n" "$SMOKE_PW"\n' > "$T/askpass"; chmod +x "$T/askpass"
        # SLM-OS's sshd starts its shell for an exec request too, so the
        # command goes in on stdin; the session ends with `exit` (ssh then
        # returns 255 as the board closes the channel, so judge the output).
        { printf 'net status\n'; sleep "$SSH_CMD_WAIT"; printf 'exit\n'; sleep "$SSH_EXIT_WAIT"; } \
          | SMOKE_PW="$PASSWORD" SSH_ASKPASS="$T/askpass" SSH_ASKPASS_REQUIRE=force DISPLAY=none \
            timeout 60 ssh -T -p "$SSH_PORT" -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null \
               -o PreferredAuthentications=password -o PubkeyAuthentication=no -o NumberOfPasswordPrompts=1 \
               -o ConnectTimeout=10 -o LogLevel=ERROR "root@$ip" > "$T/ssh" 2>&1
        if grep -q "Network: UP" "$T/ssh"; then
            res "$ifn" ssh PASS "port $SSH_PORT: password login, net status: Network: UP"
        else res "$ifn" ssh FAIL "port $SSH_PORT: $(tr -d '\r' < "$T/ssh" | grep -v '^$' | tail -n 1)"; fi
    else res "$ifn" ssh SKIP "--no-ssh"; fi

    if [ "$DO_IPERF" = 1 ]; then
        if timeout $((IPERF_SECS + 30)) "$IPERF3" -c "$ip" -p "$IPERF_PORT" -t "$IPERF_SECS" -J > "$T/iperf" 2>&1; then
            bps=$(python3 -I -c 'import json,sys; d=json.load(open(sys.argv[1])); print(int(d["end"]["sum_received"]["bits_per_second"]))' "$T/iperf" 2>/dev/null || echo 0)
            if [ "${bps:-0}" -gt 0 ]; then res "$ifn" iperf3 PASS "$(awk -v b="$bps" 'BEGIN { printf "%.1f Mbit/s", b / 1e6 }') TCP host->board, ${IPERF_SECS} s"
            else res "$ifn" iperf3 FAIL "no rate in the iperf3 JSON"; fi
        else res "$ifn" iperf3 FAIL "$(grep -m1 -oE '"error":[^,]*' "$T/iperf" || tail -n 1 "$T/iperf")"; fi
    else res "$ifn" iperf3 SKIP "--no-iperf3"; fi
done

if [ "$fails" -eq 0 ]; then echo "net-smoke: PASS"; exit 0; fi
echo "net-smoke: FAIL ($fails checks failed)"; exit 1
