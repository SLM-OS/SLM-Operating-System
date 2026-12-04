#!/bin/bash
# telnet-cmd.sh <ip> <outfile> : real telnet client (option negotiation on),
# sends `kernel status` after 3 s, keeps the session 3 s more, then closes.
ip=$1; out=$2
date -u +%FT%TZ > "$out.time"
{ sleep 3; printf 'kernel status\r\n'; sleep 3; } | timeout 15 telnet "$ip" 2323 > "$out" 2>&1
echo "exit=$?" >> "$out.time"
cat -v "$out" | tail -12
cat "$out.time"
