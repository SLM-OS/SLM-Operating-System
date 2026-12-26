#!/usr/bin/env python3
"""sshd-logins.py: simultaneous SSH password logins to an SLM-OS sshd (#1838).

One scrypt password check needs 32 MB of the 48 MB heap all SSH sessions
share, so sshd runs one check at a time and the others wait their turn
(docs/security.md "Password checks run one at a time"). This tool shows it
from the client side, against QEMU (scripts/test-sshd-logins.sh boots it)
or a board:

  rounds   --rounds R --sizes 2,3,4: R rounds; in each, N logins with the
           right password start at the same moment (N taken from --sizes in
           turn). Every login must reach the shell prompt.
  guess    --guessers G --timed K: K logins alone, one after the other, give
           the time of a login. Then G clients keep sending a wrong password
           (one connection per guess) while K more logins with the right
           password run, one after the other. Each must succeed, within
           (G + 1) x the slowest login alone x 1.25 + 3 s: a check waits for
           at most the G checks queued before it. No guess may get in.

The password comes from the environment variable SSHPASS (never the command
line). Each login is its own `sshpass -e ssh` with an empty known-hosts file.

Outcome of one login, from what OpenSSH printed:
  ok           the shell prompt arrived
  denied       "Permission denied": the server answered "wrong password"
  not-checked  "Received disconnect": the server could not check the
               password in time or had no memory (reason 12 or 7)
  other        anything else (no prompt in time, connection refused or
               closed, "sshd: pool exhausted")

Exit status: 0 when every right-password login was ok (and, in guess mode,
within the bound and no guess got in), 1 otherwise, 2 on a usage error.

Run one instance at a time against a board.
"""

import argparse
import os
import shutil
import signal
import subprocess
import sys
import tempfile
import threading
import time

PROMPT = b"slmos>"


def classify(prompt_seen, err):
    if prompt_seen:
        return "ok"
    if b"Permission denied" in err:
        return "denied"
    if b"Received disconnect" in err:
        return "not-checked"
    return "other"


def login(args, password, tmp, tag, timeout):
    """One login. Returns (outcome, seconds, last stderr line)."""
    kh = os.path.join(tmp, "known_hosts.%s" % tag)
    open(kh, "w").close()
    env = dict(os.environ, SSHPASS=password)
    cmd = [
        "sshpass", "-e", "ssh", "-T", "-p", str(args.port),
        "-o", "HostKeyAlgorithms=ssh-ed25519",
        "-o", "PreferredAuthentications=password",
        "-o", "PubkeyAuthentication=no",
        "-o", "NumberOfPasswordPrompts=1",
        "-o", "UserKnownHostsFile=" + kh,
        "-o", "GlobalKnownHostsFile=/dev/null",
        "-o", "StrictHostKeyChecking=accept-new",
        "-o", "ControlMaster=no",
        "-o", "ConnectTimeout=%d" % timeout,
        "%s@%s" % (args.user, args.host),
    ]
    errpath = os.path.join(tmp, "err.%s" % tag)
    t0 = time.monotonic()
    with open(errpath, "wb") as errf:
        p = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                             stderr=errf, env=env, start_new_session=True)
        out = b""
        seen = False
        os.set_blocking(p.stdout.fileno(), False)
        while time.monotonic() - t0 < timeout:
            try:
                chunk = p.stdout.read()
            except BlockingIOError:
                chunk = None
            if chunk:
                out += chunk
                if PROMPT in out:
                    seen = True
                    break
            elif p.poll() is not None:
                break
            else:
                time.sleep(0.01)
        t = time.monotonic() - t0
        if seen:
            # Leave the shell, so the session slot is free for the next round.
            try:
                p.stdin.write(b"exit\r")
                p.stdin.flush()
                p.stdin.close()
            except OSError:
                pass
            try:
                p.wait(timeout=10)
            except subprocess.TimeoutExpired:
                pass
        if p.poll() is None:
            try:
                os.killpg(p.pid, signal.SIGTERM)
            except OSError:
                pass
            p.wait()
    with open(errpath, "rb") as f:
        err = f.read()
    outcome = classify(seen, err)
    lines = [l for l in err.decode("utf-8", "replace").splitlines() if l.strip()]
    if not lines and out:
        lines = [l for l in out.decode("utf-8", "replace").splitlines() if l.strip()]
    # The line that names the outcome (it carries the disconnect reason
    # number), else the last one.
    told = [l for l in lines
            if "Received disconnect" in l or "Permission denied" in l]
    return outcome, t, ((told or lines)[-1].strip() if lines else "")


def run_rounds(args, tmp):
    sizes = [int(s) for s in args.sizes.split(",")]
    attempts = ok = 0
    by_outcome = {}
    by_size = {}
    for r in range(1, args.rounds + 1):
        n = sizes[(r - 1) % len(sizes)]
        results = [None] * n
        start = threading.Barrier(n)

        def one(i):
            start.wait()
            results[i] = login(args, args.password, tmp, "r%d.%d" % (r, i),
                               args.timeout)

        threads = [threading.Thread(target=one, args=(i,)) for i in range(n)]
        for t in threads:
            t.start()
        for t in threads:
            t.join()
        good = sum(1 for o, _, _ in results if o == "ok")
        attempts += n
        ok += good
        s = by_size.setdefault(n, [0, 0])
        s[0] += good
        s[1] += n
        for o, _, _ in results:
            by_outcome[o] = by_outcome.get(o, 0) + 1
        print("round %3d: %d of %d logins ok   [%s]" % (
            r, good, n,
            "  ".join("%s %.1fs" % (o, t) for o, t, _ in results)), flush=True)
        for o, _, last in results:
            if o != "ok":
                print("           %s: %s" % (o, last), flush=True)
        time.sleep(args.pause)
    print("logins at the same moment: %d of %d succeeded in %d rounds (%s)" % (
        ok, attempts, args.rounds,
        ", ".join("%d of %d with %d at once" % (by_size[n][0], by_size[n][1], n)
                  for n in sorted(by_size))))
    print("outcomes: " + ", ".join("%s %d" % kv for kv in sorted(by_outcome.items())))
    return ok == attempts


def run_guess(args, tmp):
    alone = []
    for i in range(args.timed):
        o, t, last = login(args, args.password, tmp, "a%d" % i, args.timeout)
        print("alone %d: %s %.1fs" % (i + 1, o, t), flush=True)
        if o != "ok":
            print("         %s" % last)
            print("guess: a login alone failed; nothing measured")
            return False
        alone.append(t)
        time.sleep(args.pause)
    bound = (args.guessers + 1) * max(alone) * 1.25 + 3.0

    stop = threading.Event()
    guesses = {}
    lock = threading.Lock()

    def guesser(g):
        k = 0
        while not stop.is_set():
            o, _, last = login(args, "wrong-" + args.password[::-1], tmp,
                               "g%d.%d" % (g, k), args.timeout)
            with lock:
                guesses[o] = guesses.get(o, 0) + 1
                if o not in ("denied", "ok"):
                    print("         guessing client %d: %s: %s" % (g + 1, o, last),
                          flush=True)
            k += 1
            stop.wait(args.guess_pause)

    threads = [threading.Thread(target=guesser, args=(g,))
               for g in range(args.guessers)]
    for t in threads:
        t.start()
    # Let every guessing client get to its first password check.
    time.sleep(max(alone))

    passed = 0
    times = []
    for i in range(args.timed):
        o, t, last = login(args, args.password, tmp, "w%d" % i, args.timeout)
        within = o == "ok" and t <= bound
        print("with %d guessing clients, login %d: %s %.1fs%s" % (
            args.guessers, i + 1, o, t, "" if within else "   <-- FAIL"),
            flush=True)
        if o != "ok":
            print("         %s" % last)
        passed += 1 if within else 0
        times.append(t)
        time.sleep(args.pause)
    good = passed == args.timed
    stop.set()
    for t in threads:
        t.join()

    total = sum(guesses.values())
    print("login alone: %s s (slowest %.1f s); bound with %d guessing clients: "
          "%.1f s" % (" ".join("%.1f" % t for t in alone), max(alone),
                      args.guessers, bound))
    print("right password beside %d guessing clients: %d of %d ok within the "
          "bound (%s s)" % (args.guessers, passed, args.timed,
                            " ".join("%.1f" % t for t in times)))
    print("wrong-password logins: %d (%s)" % (
        total, ", ".join("%s %d" % kv for kv in sorted(guesses.items()))))
    if guesses.get("ok", 0) != 0:
        print("guess: a wrong password got in")
        good = False
    if total == 0:
        print("guess: the guessing clients made no attempt")
        good = False
    return good


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("host")
    ap.add_argument("-p", "--port", type=int, default=2222)
    ap.add_argument("-u", "--user", default="root")
    ap.add_argument("--rounds", type=int, default=0)
    ap.add_argument("--sizes", default="2,3,4",
                    help="logins per round, taken in turn (default 2,3,4)")
    ap.add_argument("--guessers", type=int, default=0)
    ap.add_argument("--timed", type=int, default=5,
                    help="guess mode: right-password logins per phase")
    ap.add_argument("--guess-pause", type=float, default=0.5,
                    help="seconds between one client's guesses")
    ap.add_argument("--timeout", type=int, default=90,
                    help="seconds to wait for one login's prompt")
    ap.add_argument("--pause", type=float, default=1.0,
                    help="seconds between rounds")
    args = ap.parse_args()
    args.password = os.environ.get("SSHPASS", "")
    if not args.password:
        print("sshd-logins: set SSHPASS to the user's password", file=sys.stderr)
        return 2
    if args.rounds <= 0 and args.guessers <= 0:
        print("sshd-logins: give --rounds and/or --guessers", file=sys.stderr)
        return 2
    try:
        sizes = [int(s) for s in args.sizes.split(",")]
    except ValueError:
        sizes = []
    if not sizes or min(sizes) < 1:
        print("sshd-logins: --sizes takes positive integers", file=sys.stderr)
        return 2
    for tool in ("ssh", "sshpass"):
        if shutil.which(tool) is None:
            print("sshd-logins: %s not found" % tool, file=sys.stderr)
            return 2

    print("sshd-logins: %s@%s:%d, password auth, prompt '%s'" % (
        args.user, args.host, args.port, PROMPT.decode()), flush=True)
    good = True
    with tempfile.TemporaryDirectory() as tmp:
        if args.rounds > 0:
            good = run_rounds(args, tmp) and good
        if args.guessers > 0:
            good = run_guess(args, tmp) and good
    print("sshd-logins: %s" % ("PASS" if good else "FAIL"))
    return 0 if good else 1


if __name__ == "__main__":
    sys.exit(main())
