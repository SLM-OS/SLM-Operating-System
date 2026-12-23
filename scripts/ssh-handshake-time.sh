#!/bin/bash
# ssh-handshake-time.sh [options] <host>
#
# #1559: time SSH logins to an SLM-OS board from the lab host, from the
# client's start (TCP connect) through key exchange and password
# authentication to the first shell prompt. Runs N logins one after the
# other with the same OpenSSH client, the ssh-ed25519 host key type and the
# same password user, prints each run and the median, min and max.
#
# Each run also prints when OpenSSH's -v log reached three points, as
# seconds from the start of the run:
#   tcp   "Connection established."    (TCP connect done)
#   kex   "SSH2_MSG_NEWKEYS received"  (key exchange done)
#   auth  "Authenticated to"           (password accepted; includes the
#                                       board's scrypt check)
#   total the prompt pattern seen on the session's output
#
# The password comes from the environment variable SSHPASS (never the
# command line); sshpass -e passes it to ssh. Each run uses a fresh empty
# known_hosts and accepts the key it is offered; give --fingerprint (from
# the board's `sshd fingerprint` on the serial console) to fail any run
# whose host key differs.
#
# Options:
#   -n N              logins (default 5)
#   -p PORT           port (default 2222)
#   -u USER           user (default root)
#   --fingerprint FP  expected host key, SHA256:... (default: not checked)
#   --prompt RE       grep -E pattern for the prompt (default 'slmos>')
#   --timeout S       seconds allowed per login (default 60; sshd drops a
#                     session that hasn't authenticated within 60 s)
#   --pause S         seconds between logins (default 3)
#   --csv FILE        also write run,tcp,kex,auth,total to FILE
#
# Exit 0 when all N logins reached the prompt; 1 when any did not (the run
# is printed as FAIL with the end of its ssh log); 2 on a usage error.
#
# Example (lab host; the board at the serial console has run
# `adduser root <password>`):
#   SSHPASS='<password>' scripts/ssh-handshake-time.sh -n 5 \
#       --fingerprint SHA256:cMCrlbtl... 192.168.1.50
set -u

N=5 PORT=2222 USER_NAME=root FP="" PROMPT='slmos>' TIMEOUT=60 PAUSE=3 CSV=""
usage() { sed -n '2,/^set -u/p' "$0" | sed '$d; s/^# \{0,1\}//'; exit 2; }
while [ $# -gt 0 ]; do
    case "$1" in
        -n) N="$2"; shift 2 ;;
        -p) PORT="$2"; shift 2 ;;
        -u) USER_NAME="$2"; shift 2 ;;
        --fingerprint) FP="$2"; shift 2 ;;
        --prompt) PROMPT="$2"; shift 2 ;;
        --timeout) TIMEOUT="$2"; shift 2 ;;
        --pause) PAUSE="$2"; shift 2 ;;
        --csv) CSV="$2"; shift 2 ;;
        -h|--help) usage ;;
        -*) echo "ssh-handshake-time: unknown option $1" >&2; exit 2 ;;
        *) break ;;
    esac
done
[ $# -eq 1 ] || { echo "ssh-handshake-time: give exactly one host" >&2; exit 2; }
HOST="$1"
case "$N" in ''|*[!0-9]*|0) echo "ssh-handshake-time: -n must be a positive integer" >&2; exit 2 ;; esac
[ -n "${SSHPASS:-}" ] || { echo "ssh-handshake-time: set SSHPASS to the user's password" >&2; exit 2; }
for t in ssh sshpass setsid; do
    command -v "$t" > /dev/null || { echo "ssh-handshake-time: $t not found" >&2; exit 2; }
done

tmp="$(mktemp -d)"
pid=""
cleanup() { [ -n "$pid" ] && kill -TERM -- "-$pid" 2> /dev/null; rm -rf "$tmp"; }
trap cleanup EXIT

now() { date +%s.%N; }
# Seconds from $1 to $2, three decimals.
delta() { awk -v a="$1" -v b="$2" 'BEGIN { printf "%.3f", b - a }'; }
# The time stamp of the first log line containing $2 in timestamped log $1.
stamp_of() { grep -m1 -F -- "$2" "$1" | cut -d' ' -f1; }

echo "ssh-handshake-time: $N logins to $USER_NAME@$HOST:$PORT ($(ssh -V 2>&1)," \
    "host key ssh-ed25519, password auth, prompt '$PROMPT')"
[ -n "$CSV" ] && echo "run,tcp_s,kex_s,auth_s,total_s" > "$CSV"
printf '%-4s %8s %8s %8s %8s  %s\n' run tcp kex auth total "host key"

fails=0
totals=()
for i in $(seq 1 "$N"); do
    out="$tmp/out.$i" err="$tmp/err.$i" kh="$tmp/known_hosts.$i"
    : > "$out"; : > "$kh"
    t0="$(now)"
    # Its own process group (setsid), so one kill ends sshpass, ssh and the
    # sleep that holds stdin open until the prompt is seen. Every stderr line
    # is time-stamped as it arrives.
    setsid bash -c 'sleep "$0" | exec sshpass -e ssh "$@"' "$TIMEOUT" \
        -v -T -p "$PORT" \
        -o HostKeyAlgorithms=ssh-ed25519 \
        -o PreferredAuthentications=password,keyboard-interactive \
        -o PubkeyAuthentication=no -o NumberOfPasswordPrompts=1 \
        -o UserKnownHostsFile="$kh" -o GlobalKnownHostsFile=/dev/null \
        -o StrictHostKeyChecking=accept-new -o ControlMaster=no \
        -o ConnectTimeout="$TIMEOUT" \
        "$USER_NAME@$HOST" \
        < /dev/null > "$out" \
        2> >(while IFS= read -r line; do printf '%s %s\n' "$(now)" "$line"; done > "$err") &
    pid=$!
    status=""
    t_end=""
    deadline="$(awk -v a="$t0" -v s="$TIMEOUT" 'BEGIN { printf "%.3f", a + s }')"
    while :; do
        if grep -qE -- "$PROMPT" "$out"; then t_end="$(now)"; status=ok; break; fi
        if ! kill -0 "$pid" 2> /dev/null; then status="ssh exited before the prompt"; break; fi
        if awk -v a="$(now)" -v d="$deadline" 'BEGIN { exit !(a > d) }'; then
            status="no prompt within ${TIMEOUT}s"; break
        fi
        sleep 0.01
    done
    kill -TERM -- "-$pid" 2> /dev/null; wait "$pid" 2> /dev/null; pid=""
    sleep 0.2   # let the stderr time-stamper finish

    # OpenSSH ends its -v lines with CR LF: drop the CR and trailing blanks.
    hostkey="$(grep -m1 -o 'Server host key: .*' "$err" | tr -d '\r' \
        | sed 's/^Server host key: //; s/[[:space:]]*$//')"
    if [ "$status" = ok ] && [ "${hostkey%% *}" != ssh-ed25519 ]; then
        status="host key is '${hostkey:-none}', not ssh-ed25519"
    fi
    if [ "$status" = ok ] && [ -n "$FP" ] && [ "${hostkey#* }" != "$FP" ]; then
        status="host key ${hostkey#* } is not the expected $FP"
    fi

    tcp="$(stamp_of "$err" 'Connection established.')"
    kex="$(stamp_of "$err" 'SSH2_MSG_NEWKEYS received')"
    auth="$(stamp_of "$err" 'Authenticated to')"
    tcp_s="${tcp:+$(delta "$t0" "$tcp")}" kex_s="${kex:+$(delta "$t0" "$kex")}"
    auth_s="${auth:+$(delta "$t0" "$auth")}"
    if [ "$status" = ok ]; then
        total_s="$(delta "$t0" "$t_end")"
        totals+=("$total_s")
        printf '%-4s %8s %8s %8s %8s  %s\n' "$i" "${tcp_s:--}" "${kex_s:--}" \
            "${auth_s:--}" "$total_s" "$hostkey"
        [ -n "$CSV" ] && echo "$i,$tcp_s,$kex_s,$auth_s,$total_s" >> "$CSV"
    else
        fails=$((fails + 1))
        printf '%-4s FAIL: %s\n' "$i" "$status"
        tail -n 8 "$err" | sed 's/^/     ssh: /'
        [ -n "$CSV" ] && echo "$i,$tcp_s,$kex_s,$auth_s,FAIL" >> "$CSV"
    fi
    [ "$i" -lt "$N" ] && sleep "$PAUSE"
done

if [ "${#totals[@]}" -gt 0 ]; then
    printf '%s\n' "${totals[@]}" | sort -n | awk '
        { v[NR] = $1 }
        END {
            med = (NR % 2) ? v[(NR + 1) / 2] : (v[NR / 2] + v[NR / 2 + 1]) / 2
            printf "total (s): n=%d median %.3f min %.3f max %.3f\n", NR, med, v[1], v[NR]
        }'
fi
if [ "$fails" -gt 0 ]; then
    echo "ssh-handshake-time: $fails of $N logins failed"
    exit 1
fi
exit 0
