#!/usr/bin/env bash
# ssh-login-check.sh <ip> <user> <password-file> <label> [wrong]
#
# The client side of one boot of the #1400 hardware series (round 2). It
# prints, on stdout:
#   1. the host key fingerprint a client sees (ssh-keyscan, port 2222);
#   2. a password login as <user>: ssh runs with LogLevel=VERBOSE, so its own
#      "Authenticated to <ip> ... using "password"" line shows the method, and
#      the session types `kernel status`, `sshd fingerprint`,
#      `ls /mnt/files/etc` and `ls /boot`;
#   3. with a fifth argument `wrong`: one login with a password that is not
#      the user's (16 random hex digits, made here and printed, since it is
#      nobody's password).
# After each login it prints ssh's own exit status (PIPESTATUS, through
# sshpass), not the status of a filter after it. That status is 255 after a
# good session too: SLM-OS's sshd closes the connection when the client's
# input ends and sends no exit-status message, so OpenSSH reports "closed by
# remote host". The proof of a login is ssh's "Authenticated to ..." line
# and the shell output after it; a refused password prints
# "Permission denied (password)" and no "Authenticated" line.
#
# The password is read by sshpass from <password-file> and is never printed;
# the file stays outside the repository. Public-key authentication is off
# and one password prompt is allowed, so a login that succeeds used the
# password.
set -u
IP="${1:?usage: $0 <ip> <user> <password-file> <label> [wrong]}"
USER_NAME="${2:?user}"
PWFILE="${3:?password file}"
LABEL="${4:?label}"
WRONG="${5:-}"
PORT=2222
OPTS=(-o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=VERBOSE
      -o ConnectTimeout=30 -o PreferredAuthentications=password -o PubkeyAuthentication=no
      -o NumberOfPasswordPrompts=1 -p "$PORT")

echo "== $LABEL: ssh-keyscan -p $PORT -t ed25519 $IP | ssh-keygen -lf -   ($(date -u +%Y-%m-%dT%H:%M:%SZ))"
tries=0
fp=""
while [ "$tries" -lt 12 ]; do
    fp=$(timeout 20 ssh-keyscan -T 10 -p "$PORT" -t ed25519 "$IP" 2>/dev/null | ssh-keygen -lf - 2>/dev/null | cut -d' ' -f1,2,4)
    [ -n "$fp" ] && break
    tries=$((tries + 1))
    sleep 5
done
echo "${fp:-NO KEY (no answer on port $PORT after $tries tries)}"

echo "== $LABEL: password login as $USER_NAME (password not shown)"
printf 'kernel status\rsshd fingerprint\rls /mnt/files/etc\rls /boot\r' \
    | timeout 90 sshpass -f "$PWFILE" ssh -tt "${OPTS[@]}" "$USER_NAME@$IP" 2>&1 | tr -d '\r'
echo "== $LABEL: ssh exit status ${PIPESTATUS[1]}"

if [ "$WRONG" = wrong ]; then
    bad=$(od -An -N8 -tx1 /dev/urandom | tr -d ' \n')
    echo "== $LABEL: login as $USER_NAME with a wrong password ($bad, random, nobody's)"
    printf 'kernel status\r' \
        | timeout 90 sshpass -p "$bad" ssh -tt "${OPTS[@]}" "$USER_NAME@$IP" 2>&1 | tr -d '\r'
    echo "== $LABEL: ssh exit status ${PIPESTATUS[1]} (255 = ssh refused, 5 = sshpass saw the password refused)"
fi
