#!/usr/bin/env python3
"""sshd-logins.py: simultaneous SSH password logins to an SLM-OS sshd (#1838).

One scrypt password check needs 32 MB of the 48 MB heap all SSH sessions
share, so sshd runs one check at a time and the others wait their turn
(docs/security.md "Password checks run one at a time"). This tool shows it
from the client side, against QEMU (scripts/test-sshd-logins.sh boots it)
or a board:

  rounds   --rounds R --sizes 2,3,4: R rounds; in each, N logins with the
           right password start at the same moment (N taken from --sizes in
           turn). Every login must reach the shell prompt within --limit
           seconds (default 60, the server's own limit for a login).
  guess    --guessers G --timed K: K logins alone, one after the other, give
           the time of a login; each must succeed within --limit like any
           other. Then G clients keep sending a wrong password
           (one connection per guess, --guess-pause seconds apart; 0 = the
           next guess starts as soon as the last one ended) while K more
           logins with the right password run, one after the other. Each
           must succeed, within (G + 1) x the slowest login alone x 1.25 +
           3 s and within --limit: a check waits for at most the G checks
           queued before it. No guess may get in. The guesses must have
           been checked while the timed logins ran: every guessing client
           needs a guess answered "Permission denied" within the
           measured interval (first timed login's start to the last one's
           shell prompt), every timed login needs one beside it (between
           its start and its prompt, the time that is measured, not while
           the client closes afterwards), and none may end
           "not checked". A run whose guesses were checked only before or
           after the timed logins did not load the queue, so it shows
           nothing about the bound and fails. A guessing client or a login
           whose thread failed fails the run too.

  --self-test (alone): checks these verdicts with stand-in logins, no server.

The password comes from the environment variable SSHPASS (never the command
line). Each login is its own `sshpass -e ssh` with an empty known-hosts file.

Outcome of one login, from what OpenSSH printed:
  ok           the shell prompt arrived
  denied       "Permission denied": the server answered "wrong password"
  not-checked  "Received disconnect": the server could not check the
               password in time or had no memory (reason 12 or 7)
  other        anything else (no prompt in time, connection refused or
               closed, "sshd: pool exhausted")

Exit status: 0 when every right-password login was ok within --limit (and,
in guess mode, within the bound, no guess got in and the guesses were
checked), 1 otherwise, 2 on a usage error.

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


def run_rounds(args, tmp, login_fn=login):
    sizes = [int(s) for s in args.sizes.split(",")]
    attempts = ok = late = 0
    slowest = 0.0
    by_outcome = {}
    by_size = {}
    for r in range(1, args.rounds + 1):
        n = sizes[(r - 1) % len(sizes)]
        # A login whose thread fails counts as a failed login.
        results = [("other", 0.0, "the login's thread did not finish")] * n
        start = threading.Barrier(n)

        def one(i):
            try:
                start.wait()
                results[i] = login_fn(args, args.password, tmp,
                                      "r%d.%d" % (r, i), args.timeout)
            except Exception as e:  # pylint: disable=broad-except
                results[i] = ("other", 0.0, "the login's thread failed: %r" % (e,))

        threads = [threading.Thread(target=one, args=(i,)) for i in range(n)]
        for t in threads:
            t.start()
        for t in threads:
            t.join()
        good = sum(1 for o, t, _ in results if o == "ok" and t <= args.limit)
        attempts += n
        ok += good
        s = by_size.setdefault(n, [0, 0])
        s[0] += good
        s[1] += n
        for o, t, _ in results:
            by_outcome[o] = by_outcome.get(o, 0) + 1
            if o == "ok":
                slowest = max(slowest, t)
                if t > args.limit:
                    late += 1
        print("round %3d: %d of %d logins ok   [%s]" % (
            r, good, n,
            "  ".join("%s %.1fs" % (o, t) for o, t, _ in results)), flush=True)
        for o, t, last in results:
            if o != "ok":
                print("           %s: %s" % (o, last), flush=True)
            elif t > args.limit:
                print("           ok after %.1f s, over the %.0f s limit: FAIL"
                      % (t, args.limit), flush=True)
        time.sleep(args.pause)
    print("logins at the same moment: %d of %d succeeded within %.0f s in %d "
          "rounds (%s); slowest %.1f s" % (
              ok, attempts, args.limit, args.rounds,
              ", ".join("%d of %d with %d at once" % (
                  by_size[n][0], by_size[n][1], n) for n in sorted(by_size)),
              slowest))
    print("outcomes: " + ", ".join("%s %d" % kv for kv in sorted(by_outcome.items()))
          + (", of the ok ones %d over the limit" % late if late else ""))
    return ok == attempts


def alone_problems(alone, limit):
    """What is wrong with the logins alone: [(outcome, seconds)], each must
    be ok and within `limit` like any other right-password login."""
    msgs = []
    for i, (o, t) in enumerate(alone, 1):
        if o != "ok":
            msgs.append("login alone %d failed (%s)" % (i, o))
        elif t > limit:
            msgs.append("login alone %d took %.1f s, over the %.0f s limit"
                        % (i, t, limit))
    return msgs


def answered_within(end, b0, b1):
    """A guess is checked when it is answered, at its end: whether that
    moment lies in the interval. A guess that only began before a login's
    prompt and was answered after it was checked too late to have been in
    that login's way."""
    return b0 <= end <= b1


def guess_problems(guessers, records, timed, errors):
    """What is wrong with the guessing part.

    records: (client, start, end, outcome) of every guess; timed: (start,
    shell prompt) of every right-password login beside them, the interval
    that is measured against the bound (a login's client takes longer to
    close than to log in, and a guess checked during that close loaded
    nothing that was measured); errors: what the
    guessing clients' threads reported. Times are time.monotonic().

    The bound is about a login that waits behind checks of guesses, so the
    guesses must have been checked while the timed logins ran: a guess
    answered "Permission denied" before the first of them or after the last
    shows nothing. Every guessing client needs one such guess within the
    measured interval (first timed login's start to the last one's
    prompt), and every timed login needs one beside it.
    """
    msgs = ["a guessing client's thread failed: %s" % e for e in errors]
    by = {}
    for _, _, _, o in records:
        by[o] = by.get(o, 0) + 1
    if by.get("ok", 0) != 0:
        msgs.append("a wrong password got in")
    if not records:
        msgs.append("the guessing clients made no attempt")
    if by.get("not-checked", 0) != 0:
        msgs.append("%d guess(es) ended \"not checked\": the server gave up "
                    "on password checks during the run" % by["not-checked"])
    if not timed:
        msgs.append("no right-password login ran beside the guessing clients")
        return msgs
    m0 = min(s for s, _ in timed)
    m1 = max(e for _, e in timed)
    denied = [(g, s, e) for g, s, e, o in records if o == "denied"]
    for g in range(guessers):
        if not any(c == g and answered_within(e, m0, m1)
                   for c, _, e in denied):
            msgs.append("guessing client %d had no guess checked (no "
                        "\"Permission denied\") while the timed logins ran: "
                        "the queue was not loaded as the bound assumes"
                        % (g + 1))
    for i, (s0, e0) in enumerate(timed, 1):
        if not any(answered_within(e, s0, e0) for _, _, e in denied):
            msgs.append("no guess was checked while timed login %d ran" % i)
    return msgs


def run_guess(args, tmp, login_fn=login, clock=time.monotonic):
    alone = []
    for i in range(args.timed):
        o, t, last = login_fn(args, args.password, tmp, "a%d" % i,
                              args.timeout)
        print("alone %d: %s %.1fs" % (i + 1, o, t), flush=True)
        alone.append((o, t))
        if o != "ok":
            print("         %s" % last)
            break
        time.sleep(args.pause)
    problems = alone_problems(alone, args.limit)
    if problems:
        for m in problems:
            print("guess: %s" % m)
        print("guess: the logins alone did not pass; nothing measured")
        return False
    alone = [t for _, t in alone]
    bound = min((args.guessers + 1) * max(alone) * 1.25 + 3.0, args.limit)

    stop = threading.Event()
    guesses = {}
    denied_by = [0] * args.guessers
    records = []
    errors = []
    lock = threading.Lock()

    def guesser(g):
        k = 0
        try:
            while not stop.is_set():
                s = clock()
                o, _, last = login_fn(args, "wrong-" + args.password[::-1],
                                      tmp, "g%d.%d" % (g, k), args.timeout)
                e = clock()
                with lock:
                    records.append((g, s, e, o))
                    guesses[o] = guesses.get(o, 0) + 1
                    if o == "denied":
                        denied_by[g] += 1
                    if o not in ("denied", "ok"):
                        print("         guessing client %d: %s: %s"
                              % (g + 1, o, last), flush=True)
                k += 1
                stop.wait(args.guess_pause)
        except Exception as e:  # pylint: disable=broad-except
            with lock:
                errors.append("client %d: %r" % (g + 1, e))

    threads = [threading.Thread(target=guesser, args=(g,))
               for g in range(args.guessers)]
    for t in threads:
        t.start()
    # Let every guessing client get to its first password check.
    time.sleep(max(alone))

    passed = 0
    times = []
    timed = []
    for i in range(args.timed):
        s = clock()
        o, t, last = login_fn(args, args.password, tmp, "w%d" % i,
                              args.timeout)
        # The login's interval ends at its prompt (`t` after its start), not
        # when login_fn returns: that is up to 10 s later, after the shell
        # was left, and a guess checked in that time was not checked beside
        # the login.
        timed.append((s, s + t))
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
    print("login alone: %s s (slowest %.1f s); bound with %d guessing clients "
          "%.1f s apart: %.1f s" % (" ".join("%.1f" % t for t in alone),
                                    max(alone), args.guessers,
                                    args.guess_pause, bound))
    print("right password beside %d guessing clients: %d of %d ok within the "
          "bound (%s s)" % (args.guessers, passed, args.timed,
                            " ".join("%.1f" % t for t in times)))
    print("wrong-password logins: %d (%s); checked and denied, by client: %s" % (
        total, ", ".join("%s %d" % kv for kv in sorted(guesses.items())),
        " ".join(str(n) for n in denied_by)))
    m0 = min(s for s, _ in timed)
    m1 = max(e for _, e in timed)
    during = [sum(1 for c, _, e, o in records
                  if c == g and o == "denied" and answered_within(e, m0, m1))
              for g in range(args.guessers)]
    print("of those, checked and denied while the timed logins ran (%.1f s), "
          "by client: %s" % (m1 - m0, " ".join(str(n) for n in during)))
    for m in guess_problems(args.guessers, records, timed, errors):
        print("guess: %s" % m)
        good = False
    return good


def self_test():
    """The verdicts, without a server. Exit status 0 when all hold."""
    import types
    bad = []

    def check(name, cond):
        print("  %s: %s" % ("ok  " if cond else "FAIL", name))
        if not cond:
            bad.append(name)

    # The logins alone are held to the limit.
    check("a login alone of 59 s passes a 60 s limit",
          not alone_problems([("ok", 59.0)], 60.0))
    check("a login alone of 61 s fails a 60 s limit",
          bool(alone_problems([("ok", 2.0), ("ok", 61.0)], 60.0)))
    check("a login alone that is denied fails",
          bool(alone_problems([("denied", 1.0)], 60.0)))

    # Guesses must be checked while the timed logins run. Timed logins at
    # 100-110 and 111-120; three guessing clients.
    timed = [(100.0, 110.0), (111.0, 120.0)]
    during = [(g, 101.0 + g, 109.0, "denied") for g in range(3)] + \
             [(g, 112.0, 118.0 + g / 10.0, "denied") for g in range(3)]
    check("guesses checked beside every timed login pass",
          not guess_problems(3, during, timed, []))
    before = [(g, 10.0, 90.0, "denied") for g in range(3)]
    check("guesses checked only before the timed logins fail",
          bool(guess_problems(3, before, timed, [])))
    after = [(g, 121.0, 130.0, "denied") for g in range(3)]
    check("guesses checked only after the timed logins fail",
          bool(guess_problems(3, after, timed, [])))
    check("a client with no checked guess during the timed logins fails",
          bool(guess_problems(3, [r for r in during if r[0] != 1] +
                              [(1, 10.0, 90.0, "denied")], timed, [])))
    check("a timed login with no guess checked beside it fails",
          bool(guess_problems(3, [r for r in during if r[1] < 111.0], timed,
                              [])))
    check("a guess begun before a timed login's prompt and answered after "
          "it does not count for that login",
          bool(guess_problems(3, [(g, 105.0, 110.5, "denied")
                                  for g in range(3)] +
                              [r for r in during if r[1] >= 111.0], timed,
                              [])))
    check("guesses that only overlap as \"other\" fail",
          bool(guess_problems(3, [(g, s, e, "other") for g, s, e, _ in during],
                              timed, [])))
    check("a failed guessing thread fails",
          bool(guess_problems(3, during, timed, ["client 1: boom"])))
    check("a guess that was not checked fails",
          bool(guess_problems(3, during + [(0, 105.0, 106.0, "not-checked")],
                              timed, [])))
    check("a wrong password that got in fails",
          bool(guess_problems(3, during + [(0, 105.0, 106.0, "ok")], timed,
                              [])))
    check("no guess at all fails", bool(guess_problems(3, [], timed, [])))

    # The same through run_guess and run_rounds, with a stand-in for the
    # login. `seconds` is what the stand-in reports, not time that passes.
    def args_for(**kw):
        a = types.SimpleNamespace(password="pw", timed=2, guessers=2,
                                  guess_pause=0.0, limit=60.0, timeout=5,
                                  pause=0.0, rounds=2, sizes="2,3")
        a.__dict__.update(kw)
        return a

    def stand_in(right_seconds, wrong, raise_late=False):
        # raise_late: the guesses are denied as in a good run, and one
        # raises while the last timed login is still open, so that a failed
        # thread is the only thing wrong with the run.
        state = {"right": 0, "late": False}

        def fn(args, password, tmp, tag, timeout):
            if password == args.password:
                state["right"] += 1
                time.sleep(0.05)
                if raise_late and state["right"] == 2 * args.timed:
                    state["late"] = True
                    time.sleep(0.2)
                return ("ok", right_seconds, "")
            if wrong == "raise" or state["late"]:
                raise RuntimeError("stand-in failure")
            time.sleep(0.01)
            return (wrong, 0.01, "")
        return fn

    def stand_in_teardown():
        # A right-password login reaches its prompt after 0.04 s and returns
        # 0.6 s later (the shell being left). Guesses are denied only in
        # that later time; before it they end as "other".
        state = {"leaving": False}

        def fn(args, password, tmp, tag, timeout):
            if password == args.password:
                time.sleep(0.05)
                state["leaving"] = True
                time.sleep(0.6)
                state["leaving"] = False
                return ("ok", 0.04, "")
            denied = state["leaving"]
            time.sleep(0.01)
            return ("denied" if denied else "other", 0.01, "")
        return fn

    import contextlib
    import io
    quiet = io.StringIO()
    slow_out = io.StringIO()
    teardown_out = io.StringIO()
    with contextlib.redirect_stdout(slow_out):
        slow_alone = run_guess(args_for(), None, stand_in(61.0, "denied"))
    with contextlib.redirect_stdout(teardown_out):
        # The pause keeps a guess that was denied as the first login's shell
        # was left from running on into the second login.
        teardown_only = run_guess(args_for(pause=0.2), None,
                                  stand_in_teardown())
    teardown_why = [ln for ln in teardown_out.getvalue().splitlines()
                    if ln.startswith("guess: ")]
    with contextlib.redirect_stdout(quiet):
        ok_run = run_guess(args_for(), None, stand_in(1.0, "denied"))
        thread_fails = run_guess(args_for(), None, stand_in(1.0, "raise"))
        not_checked = run_guess(args_for(), None, stand_in(1.0, "other"))
    late_out = io.StringIO()
    with contextlib.redirect_stdout(late_out):
        late_raise = run_guess(args_for(), None,
                               stand_in(1.0, "denied", raise_late=True))
    late_why = [ln for ln in late_out.getvalue().splitlines()
                if ln.startswith("guess: ")]
    with contextlib.redirect_stdout(quiet):
        rounds_ok = run_rounds(args_for(), None, stand_in(1.0, "denied"))
        rounds_slow = run_rounds(args_for(), None, stand_in(61.0, "denied"))

        def raising(args, password, tmp, tag, timeout):
            raise RuntimeError("stand-in failure")
        rounds_fail = run_rounds(args_for(), None, raising)
    check("run_guess: denied guesses beside the logins pass", ok_run)
    # For that reason, and before anything is measured: without the limit
    # on the logins alone the run would still fail, later, on the bound.
    check("run_guess: a login alone reported as 61 s fails, as over the "
          "limit, with nothing measured",
          not slow_alone and
          "login alone 1 took 61.0 s, over the 60 s limit"
          in slow_out.getvalue() and
          "nothing measured" in slow_out.getvalue() and
          "with 2 guessing clients" not in slow_out.getvalue())
    check("run_guess: guesses denied only after the timed logins' prompts "
          "(while the shell is left) fail, for every timed login",
          not teardown_only and
          sum("no guess was checked while timed login" in ln
              for ln in teardown_why) == 2)
    check("run_guess: a guessing thread that raises fails", not thread_fails)
    check("run_guess: guesses that are never denied fail", not not_checked)
    check("run_guess: a guessing thread that raises late fails, and for "
          "that reason alone",
          not late_raise and len(late_why) >= 1 and
          all("thread failed" in ln for ln in late_why))
    check("run_rounds: logins within the limit pass", rounds_ok)
    check("run_rounds: logins reported as 61 s fail", not rounds_slow)
    check("run_rounds: a login thread that raises fails", not rounds_fail)

    print("sshd-logins self-test: %s" % ("FAIL: " + "; ".join(bad) if bad
                                         else "PASS"))
    return 1 if bad else 0


def main():
    if sys.argv[1:] == ["--self-test"]:
        return self_test()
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
    ap.add_argument("--guess-pause", type=float, default=0.0,
                    help="seconds between one client's guesses (default 0: "
                         "no pause)")
    ap.add_argument("--limit", type=float, default=60.0,
                    help="seconds a right-password login may take (default "
                         "60, the server's limit for a login)")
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
