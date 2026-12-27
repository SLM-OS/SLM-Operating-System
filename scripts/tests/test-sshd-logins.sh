#!/bin/bash
# Host test for the verdicts of scripts/sshd-logins.py and
# scripts/test-sshd-logins.sh (#1838), with no server, QEMU or ssh: a login
# alone over the time limit fails; guesses that were checked only before or
# after the timed logins fail; a guessing client or a login whose thread
# raised fails; a final `sshd status` that did not return, printed no status
# line or shows a stopped server fails; a clean run passes.
set -u
here="$(cd "$(dirname "$0")/../.." && pwd)"
out="$(bash "$here/scripts/test-sshd-logins.sh" --self-test 2>&1)" || {
    echo "$out"; echo "FAIL: test-sshd-logins.sh --self-test"; exit 1; }
echo "$out" | grep -q "^sshd-logins self-test: PASS$" || {
    echo "$out"; echo "FAIL: sshd-logins.py self-test did not report PASS"; exit 1; }
echo "$out" | grep -q "^test-sshd-logins self-test: PASS$" || {
    echo "$out"; echo "FAIL: wrapper self-test did not report PASS"; exit 1; }
if echo "$out" | grep -q "FAIL"; then
    echo "$out"; echo "FAIL: a check failed but the status was 0"; exit 1
fi
echo "PASS: test-sshd-logins self-tests ($(echo "$out" | grep -c '^  ok  ') checks)"
