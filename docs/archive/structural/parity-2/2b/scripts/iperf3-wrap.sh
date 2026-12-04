#!/bin/sh
exec ssh -o BatchMode=yes root@192.168.4.136 iperf3 "$@"
