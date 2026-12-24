#!/usr/bin/env python3
"""Tests for the gate on CI's build cells (#1570).

A build cell that fails must fail CI unless the ALLOWED_TO_FAIL list in
.github/workflows/build-matrix.yml names it. Covers the list's validation
(scripts/ci/build_matrix.py), the cell's exit code (build_cell.sh, with a stub
`make`), the summary's verdict (summarize.py) and the workflow's own list and
wiring, the debug-checks cells (#1701), and the qemu-test jobs' names and
x86-64 entry (#1616). Needs no toolchain and no network.
"""

import importlib.util
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import textwrap
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CI = os.path.join(ROOT, "scripts", "ci")
WORKFLOW = os.path.join(ROOT, ".github", "workflows", "build-matrix.yml")


def run(cmd, cwd=ROOT, **env):
    return subprocess.run(cmd, cwd=cwd, env={**os.environ, **env}, text=True,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE)


def plan(allowed):
    return run([sys.executable, os.path.join(CI, "build_matrix.py"), "github"], ALLOWED_TO_FAIL=allowed)


def cell_result(cid, rc):
    """A result.json as build_cell.sh writes it."""
    return dict(id=cid, platform="QEMU_VIRT", target="kernel", make_args="", extra_cmake="", rc=rc,
                status="fail" if rc else "ok", seconds=1, warnings_total=0, warnings_unique=0,
                notes=[], first_errors=[])


def workflow():
    with open(WORKFLOW) as f:
        return f.read()


def workflow_allowed():
    """The workflow's ALLOWED_TO_FAIL list, or None without the block."""
    m = re.search(r"^( +)ALLOWED_TO_FAIL: \|\n((?:\1 .*\n|\s*\n)*)", workflow(), re.M)
    return textwrap.dedent(m[2]) if m else None


class AllowedList(unittest.TestCase):
    def flags(self, allowed):
        r = plan(allowed)
        self.assertEqual(r.returncode, 0, r.stderr)
        cells = json.loads(r.stdout.removeprefix("matrix="))["include"]
        self.assertTrue(all(isinstance(c["allowed_to_fail"], bool) for c in cells))
        return [c["id"] for c in cells if c["allowed_to_fail"]]

    def rejected(self, allowed, message):
        r = plan(allowed)
        self.assertNotEqual(r.returncode, 0)
        self.assertIn("::error", r.stderr)
        self.assertIn(message, r.stderr)
        self.assertNotIn("matrix=", r.stdout)

    def test_listed_cells_are_marked(self):
        self.assertEqual(self.flags("pi5-wide  # #1597\n\n# a comment line\nqemu-wide # #1597 why\n"),
                         ["qemu-wide", "pi5-wide"])

    def test_empty_list(self):
        self.assertEqual(self.flags(""), [])

    def test_bad_entries_rejected(self):
        self.rejected("pi5-wyde  # #1597\n", "'pi5-wyde' is not a cell")
        self.rejected("x86-NET_SSHD=ON  # #1\n", "is not a cell")  # a skipped cell
        self.rejected("pi5-wide\n", "'pi5-wide' has no issue number")
        self.rejected("pi5-wide  # broken\n", "'pi5-wide' has no issue number")
        self.rejected("pi5-wide  # #1\npi5-wide  # #1\n", "'pi5-wide' is listed twice")

    def test_list_in_workflow_is_valid(self):
        text = workflow_allowed()
        self.assertIsNotNone(text, "no ALLOWED_TO_FAIL block in the workflow")
        listed = [line for line in text.splitlines() if line.strip() and line.strip()[0] != "#"]
        self.assertEqual(len(self.flags(text)), len(listed))


class Matrix(unittest.TestCase):
    def test_debug_checks_cells(self):
        """Every platform builds a production kernel with LOCKDEP and
        PD_WITNESS on, and the cell gates: it is not on the workflow's
        ALLOWED_TO_FAIL list (#1701). The options are on in the test
        kernels, so no other cell shows that a shell image links."""
        allowed = workflow_allowed()
        self.assertIsNotNone(allowed, "no ALLOWED_TO_FAIL block in the workflow")
        r = plan(allowed)
        self.assertEqual(r.returncode, 0, r.stderr)
        cells = {c["id"]: c for c in json.loads(r.stdout.removeprefix("matrix="))["include"]}
        for short, platform in (("qemu", "QEMU_VIRT"), ("pi5", "RASPI5"),
                                ("jetson", "JETSON_ORIN_NANO"), ("x86", "X86_64")):
            c = cells.get(f"{short}-debug-checks")
            self.assertIsNotNone(c, f"no {short}-debug-checks cell")
            self.assertEqual((c["platform"], c["target"], c["make_args"], c["extra_cmake"], c["allowed_to_fail"]),
                             (platform, "kernel", "LOCKDEP=ON PD_WITNESS=ON", "", False))


class Workflow(unittest.TestCase):
    def test_wiring(self):
        text = workflow()
        self.assertEqual(re.findall(r"^ *continue-on-error: (.*)$", text, re.M),
                         ["${{ matrix.allowed_to_fail }}"])
        summary = text[text.index("\n  summary:\n"):]
        self.assertIn("\n    if: always()\n", summary)
        self.assertIn("\n    needs: [plan, build]\n", summary)

    def verdict(self, rc):
        """Exit status of the summary job's verdict step, run as GitHub runs it
        (bash -e), for a matrix of one gating cell whose build exited with rc."""
        # The step may have a name, exactly these two env lines and a script,
        # so no `if:` or other key can switch it off.
        m = re.search(r"^      - name: Results of all cells\n"
                      r"        env:\n"
                      r"          MATRIX: \$\{\{ needs\.plan\.outputs\.matrix \}\}\n"
                      r"          BUILD_RESULT: \$\{\{ needs\.build\.result \}\}\n"
                      r"        run: \|\n((?:          .*\n)+)(?=      - )", workflow(), re.M)
        self.assertIsNotNone(m, "the summary job's verdict step lost an env line or gained a key")
        with tempfile.TemporaryDirectory() as d:
            os.symlink(os.path.join(ROOT, "scripts"), f"{d}/scripts")
            os.makedirs(f"{d}/ci-out/cell-a")
            with open(f"{d}/ci-out/cell-a/result.json", "w") as f:
                json.dump(cell_result("a", rc), f)
            matrix = json.dumps(dict(include=[dict(id="a", allowed_to_fail=False)]))
            r = run(["bash", "-e", "-c", textwrap.dedent(m[1])], cwd=d, MATRIX=matrix,
                    BUILD_RESULT="failure" if rc else "success", GITHUB_STEP_SUMMARY=f"{d}/step.md")
            self.assertTrue(os.path.getsize(f"{d}/summary.md"), r.stderr)
            return r.returncode

    def test_qemu_test_jobs(self):
        """The qemu-test jobs (#1616): each check is named by a written-out id,
        so required checks keep their names, and the x86-64 suite is one of
        them, with what grub-mkrescue and QEMU x86-64 need."""
        text = workflow()
        job = text[text.index("\n  qemu-test:\n"):]
        job = job[:re.search(r"\n  [a-z][a-z0-9-]*:\n", job[1:]).start() + 1]
        self.assertIn("\n    name: ${{ matrix.id }}\n", job)
        entries = re.findall(r"^          - id: (\S+)\n((?:            \S.*\n|          *#.*\n)*)", job, re.M)
        ids = [i for i, _ in entries]
        self.assertEqual(ids, ["qemu-test-default", "qemu-test-NET_SSHD=ON",
                               "qemu-test-steal-races", "qemu-test-board-config",
                               "qemu-test-el0-preempt", "qemu-test-X86_64"])
        for i, body in entries:
            for key in ("make_args", "qemu", "packages"):
                self.assertRegex(body, rf"(?m)^            {key}: ", f"{i} has no {key}")
        # Every entry's whole make_args (#1630): a TEST_FILTER added to one
        # would pass with most of the suite not run. Only el0-preempt has one
        # (#1673); El0PreemptHook checks that it names its whole suite.
        self.assertEqual({i: re.findall(r"(?m)^            make_args: (.*)$", body) for i, body in entries}, {
            "qemu-test-default": ['""'],
            "qemu-test-NET_SSHD=ON": ['"NET_SSHD=ON RUNTIME_TEST=OFF"'],
            "qemu-test-steal-races": ['"STEAL_RACES=ON"'],
            # The scheduler options Pi 5 and Jetson ship (#1702).
            "qemu-test-board-config": ['"AI_SCHED=ON WORK_STEALING=ON RUNTIME_TEST=OFF"'],
            "qemu-test-el0-preempt": ['"SECONDARY_PREEMPT=ON RUNTIME_TEST=OFF TEST_FILTER='
                                      'test_el0_loop_shares_its_cpu,test_el0_loop_can_be_killed,'
                                      'test_el0_loop_killed_while_queued,'
                                      'test_el0_registers_kept_when_preempted"'],
            "qemu-test-X86_64": ['"PLATFORM=X86_64"']})
        # What STEAL_RACES=ON runs: the four race tests, and the forced tick
        # of #1515, which no other job forces.
        with open(os.path.join(ROOT, "Makefile")) as f:
            races = re.search(r"(?m)^STEAL_RACE_TESTS := (\S+)$", f.read())
        self.assertEqual(races[1].split(","), [
            "test_steal_aba_recycled_slot", "test_steal_midswitch_outgoing_task",
            "test_pi_mutex_waiter_steal", "test_task_current_migration",
            "test_stress_mixed_priorities"])
        x86 = dict(entries)["qemu-test-X86_64"]
        self.assertIn("qemu: qemu-system-x86_64\n", x86)
        pkgs = re.search(r"packages: (.*)\n", x86)[1].split()
        for p in ("qemu-system-x86", "grub-common", "grub-pc-bin", "xorriso", "mtools"):
            self.assertIn(p, pkgs)
        # The two steps that decide the verdict: only a name and a script (no
        # `if:`, `continue-on-error`, `shell:` or env), and the script's
        # commands exactly these, so nothing can swallow the exit code
        # (`|| true`, a pipe) or skip the step.
        self.assertEqual(self.step(job, "QEMU"), [
            "sudo bash scripts/ci/apt_install.sh ${{ matrix.packages }}",
            "${{ matrix.qemu }} --version | head -1"])
        self.assertEqual(self.step(job, "make test ${{ matrix.make_args }}"), [
            'export PATH="$ARM_TOOLCHAIN_DIR/bin:$PATH"',
            "bash scripts/ci/make_test_quarantine.sh ${{ matrix.make_args }} TEST_TIMEOUT=600"])
        header = job[:job.index("\n    steps:\n")]
        for key in ("if", "continue-on-error", "defaults"):
            self.assertNotRegex(header, rf"(?m)^    {key}:", f"qemu-test has a job-level {key}:")
        self.assertNotIn("continue-on-error", job)
        # make_test_quarantine.sh takes its list and its make from these.
        self.assertNotIn("MAKE_TEST_QUARANTINE", text)
        self.assertNotRegex(text, r"(?m)^ +MAKE:")

    def step(self, job, name):
        """The commands (non-comment script lines) of the step with this
        name, after checking it has no key but name and run."""
        m = re.search(rf"^      - name: {re.escape(name)}\n((?:        .*\n|\s*\n)*)", job, re.M)
        self.assertIsNotNone(m, f"no step {name!r}")
        body = m[1]
        keys = re.findall(r"^        ([a-z-]+):", body, re.M)
        self.assertEqual(keys, ["run"], f"step {name!r} has keys {keys}")
        script = body[body.index("        run: |\n") + len("        run: |\n"):]
        return [line.strip() for line in script.splitlines()
                if line.strip() and not line.strip().startswith("#")]

    def test_apt_download_tries_fit_the_jobs(self):
        """Each job that installs packages gives a slow download (#1716) this
        many tries of 4 minutes, which leave its other work 5 minutes or more."""
        found = {}
        for job in re.split(r"\n(?=  [a-z][a-z0-9-]*:\n)", workflow()):
            for tries in re.findall(r"^ +sudo bash scripts/ci/apt_install\.sh(?: --download-tries (\d+))? ", job, re.M):
                limit = int(re.search(r"^    timeout-minutes: (\d+)$", job, re.M)[1])
                found[job.strip().split(":")[0]] = (int(tries or 8), limit)
        # The runner image has host-test's package: nothing is downloaded.
        self.assertEqual(found.pop("host-test"), (8, 10))
        self.assertEqual({job: tries for job, (tries, _) in found.items()},
                         {"build": 12, "qemu-test": 8, "test-sched-wake": 6})
        for job, (tries, limit) in found.items():
            self.assertLessEqual(tries * 4 + 5, limit, job)

    def test_summary_job_takes_the_verdict(self):
        self.assertEqual(self.verdict(0), 0)
        self.assertNotEqual(self.verdict(2), 0)


class BuildCell(unittest.TestCase):
    def build(self, make_rc):
        with tempfile.TemporaryDirectory() as d:
            stub = os.path.join(d, "make")
            with open(stub, "w") as f:
                f.write(f"#!/bin/sh\necho 'x.c:1: warning: w'\nexit {make_rc}\n")
            os.chmod(stub, 0o755)
            r = run(["bash", os.path.join(CI, "build_cell.sh")], PATH=d + ":" + os.environ["PATH"],
                    CELL_ID="qemu-default", CELL_PLATFORM="QEMU_VIRT", CELL_TARGET="kernel",
                    CELL_MAKE_ARGS="", CELL_EXTRA_CMAKE="", CELL_OUT=d + "/out")
            with open(d + "/out/result.json") as f:
                result = json.load(f)
            self.assertTrue(os.path.getsize(d + "/out/build.log"))
            return r.returncode, result["status"], result["rc"]

    def test_failed_build_fails_the_cell_and_is_recorded(self):
        self.assertEqual(self.build(2), (2, "fail", 2))

    def test_good_build_passes(self):
        self.assertEqual(self.build(0), (0, "ok", 0))

    def wide(self, platform, query):
        """Build a wide cell; `query` is the stub's answer to the TIDY_WIDE_*
        query. Returns (exit code, arguments of the kernel build or None)."""
        with tempfile.TemporaryDirectory() as d:
            with open(d + "/make", "w") as f:
                f.write(f"""#!/bin/sh
case " $* " in *" _ci_wide "*) {query};; *) echo "$*" > {d}/built;; esac
""")
            os.chmod(d + "/make", 0o755)
            r = run(["bash", os.path.join(CI, "build_cell.sh")], PATH=d + ":" + os.environ["PATH"],
                    CELL_ID="x-wide", CELL_PLATFORM=platform, CELL_TARGET="wide",
                    CELL_MAKE_ARGS="", CELL_EXTRA_CMAKE="", CELL_OUT=d + "/out")
            built = None
            if os.path.exists(d + "/built"):
                with open(d + "/built") as f:
                    built = f.read()
            return r.returncode, built

    def test_wide_cell_builds_the_makefiles_wide_arguments(self):
        for platform in ("QEMU_VIRT", "RASPI5", "JETSON_ORIN_NANO", "X86_64"):
            rc, built = self.wide(platform, f'exec {shutil.which("make")} "$@"')
            self.assertEqual(rc, 0)
            self.assertIn("RACE_INJECT=ON", built)
            self.assertIn("-DCOOP_PREEMPT=ON", built)

    def test_wide_cell_fails_without_wide_arguments(self):
        for query in ("printf ' \\n-DA=ON\\n-DB\\n'", "printf 'A=ON\\n \\n-DB\\n'",
                      "printf '\\n\\n\\n'", "exit 2"):
            rc, built = self.wide("QEMU_VIRT", query)
            self.assertNotEqual(rc, 0, query)
            self.assertIsNone(built, query)


class El0PreemptHook(unittest.TestCase):
    """scripts/check-el0-preempt-hook.py (#1673) on made-up disassembly, and
    the build job's step that runs it on every Pi 5 and Jetson kernel."""

    HOOK = ["mov x0, sp", "bl 300 <preempt_el0_irq_exit>"]
    # preempt_el0_irq_exit() at 0x300, one address per instruction. The early
    # return (nothing pending) goes to 0x307, past the mask.
    EXIT = ["stp x29, x30, [sp, #-48]!", "cbz w1, 307 <preempt_el0_irq_exit+0x7>",
            "mrs x21, daif", "msr daif, x19", "bl 500 <schedule>", "msr daif, x21",
            "ldr x21, [sp, #32]", "ldp x29, x30, [sp], #48", "ret"]

    # The symbol only test kernels have, as objdump -t prints it.
    COUNTS = "0000000000ded288 g     O .bss\t0000000000000020 preempt_el0_counts\n"
    REJECTED = "an instruction not known to leave memory alone"

    def check(self, irq=HOOK, fiq=HOOK, trampoline=True, options=(), order=None, hook=EXIT, symbols=""):
        def vector(name, handler, hook):
            body = order or ["stp x0, x1, [sp]", f"bl 100 <{handler}>", *hook,
                             "ldr x0, [sp, #784]", "msr fpcr, x0", "ldp x0, x1, [sp]", "eret"]
            return f"0000000000000200 <{name}>:\n" + "".join(f" {i:x}:\t{x}\n" for i, x in enumerate(body, 0x200))
        text = symbols + vector("el0_irq", "el1_irq_handler", irq) + vector("el0_fiq", "el1_fiq_handler", fiq)
        if trampoline:
            text += "0000000000000400 <resched_trampoline>:\n 400:\teret\n"
            if hook:
                text += "0000000000000300 <preempt_el0_irq_exit>:\n" + "".join(
                    f" {i:x}:\t{x}\n" for i, x in enumerate(hook, 0x300))
        with tempfile.NamedTemporaryFile("w", suffix=".dis") as f:
            f.write(text)
            f.flush()
            r = run([sys.executable, os.path.join(ROOT, "scripts", "check-el0-preempt-hook.py"),
                     *options, "--disassembly", f.name])
        self.assertEqual(r.stderr, "")
        return r.returncode, r.stdout

    def test_good_kernel_passes(self):
        self.assertEqual(self.check()[0], 0)
        self.assertEqual(self.check(options=["--require"])[0], 0)

    def test_missing_hook_fails(self):
        for vector, kw in (("el0_irq", dict(irq=[])), ("el0_fiq", dict(fiq=[]))):
            rc, out = self.check(**kw)
            self.assertEqual(rc, 1)
            self.assertIn(f"{vector}: 0 calls of preempt_el0_irq_exit", out)

    def test_misplaced_or_skipped_hook_fails(self):
        call = "bl 100 <el1_irq_handler>"
        lockdep = "bl 180 <lockdep_irq_exit>"
        # A test kernel's order is good; the swapped one is not.
        rc, out = self.check(irq=[lockdep, *self.HOOK], fiq=[lockdep, *self.HOOK])
        self.assertEqual(rc, 0, out)
        for body, message in (
                ([call, *self.HOOK, lockdep, "msr fpcr, x0", "eret"], "not the last call"),
                ([call, *self.HOOK, "blr x1", "msr fpcr, x0", "eret"], "not the last call"),
                ([*self.HOOK, call, "msr fpcr, x0", "eret"], "not called between"),
                ([call, "msr fpcr, x0", *self.HOOK, "eret"], "not called between"),
                ([call, "mov x0, x1", self.HOOK[1], "msr fpcr, x0", "eret"], "not passed the trap frame"),
                ([call, "cbz x0, 210 <el0_irq+0x10>", *self.HOOK, "msr fpcr, x0", "eret"], "can skip")):
            rc, out = self.check(order=body)
            self.assertEqual(rc, 1, body)
            self.assertIn(message, out)

    def test_interrupts_masked_after_schedule(self):
        """On every path from schedule() to the return."""
        start, after = self.EXIT[:4], self.EXIT[6:]
        call, mask = "bl 500 <schedule>", "msr daif, x21"
        # Both arms of a branch after the call mask: good.
        rc, out = self.check(hook=[*start, call, "tbz w0, #3, 307 <preempt_el0_irq_exit+0x7>",
                                   mask, mask, "ret"])
        self.assertEqual(rc, 0, out)
        for body, message in (
                (None, "no preempt_el0_irq_exit"),
                ([*start, call, *after], "does not mask interrupts"),
                ([*start, mask, call, *after], "does not mask interrupts"),
                ([*start, call, mask, "msr daifclr, #0x2", *after], "does not mask interrupts"),
                # Only one arm masks, by a conditional and by a plain branch.
                ([*start, call, "cbz x0, 307 <preempt_el0_irq_exit+0x7>", mask, "ret"],
                 "does not mask interrupts"),
                ([*start, call, "b.eq 307 <preempt_el0_irq_exit+0x7> // b.none", mask, "ret"],
                 "does not mask interrupts"),
                ([*start, call, "b 307 <preempt_el0_irq_exit+0x7>", mask, "ret"],
                 "does not mask interrupts"),
                # Without the mask the compiler makes the call a branch.
                ([*start, *after[:-1], "b 500 <schedule>"], "that returns here"),
                ([*start, call, mask, "ret", "b 500 <schedule>"], "that returns here"),
                ([*start, call, mask, "b 600 <other>"], "leaves the function"),
                ([*start, call, mask, "br x3"], "leaves the function"),
                ([*start, call, mask], "leaves the function")):
            rc, out = self.check(hook=body)
            self.assertEqual(rc, 1, body)
            self.assertIn(message, out)

    def test_no_write_after_schedule(self):
        """The task may be on another CPU after schedule(): a second
        reschedule_pending[cpu].v = 0 there clears the old CPU's flag."""
        start, after = self.EXIT[:4], self.EXIT[6:]
        call, mask = "bl 500 <schedule>", "msr daif, x21"
        # The function's own stack, and the clear before schedule(): good.
        for body in ([*start, call, "str x0, [sp, #40]", mask, *after],
                     [*start, "str wzr, [x20, x1]", call, mask, *after],
                     [*start, "ldclr w1, w0, [x20]", call, mask, *after]):
            rc, out = self.check(hook=body)
            self.assertEqual(rc, 0, out)
        for insn in ("str wzr, [x20, x1]", "ldclr w1, w0, [x20]", "swp wzr, w0, [x20]",
                     "dc zva, x20", ".inst 0x00000001 ; undefined", "bl 600 <other>", "blr x3"):
            for body in ([*start, call, insn, mask, *after], [*start, call, mask, insn, *after]):
                rc, out = self.check(hook=body)
                self.assertEqual(rc, 1, body)
                self.assertIn(f"{self.REJECTED}: {insn}", out)
        # On one path only.
        rc, out = self.check(hook=[*start, call, mask, "cbz x0, 308 <preempt_el0_irq_exit+0x8>",
                                   "ret", "str wzr, [x20]", "ret"])
        self.assertEqual(rc, 1)
        self.assertIn(self.REJECTED, out)

    def test_atomic_add_only_where_the_counters_are(self):
        """The counters' atomic add is a write like any other in a kernel
        without them, that is, in every production kernel."""
        start, after = self.EXIT[:4], self.EXIT[6:]
        for insn in ("ldadd x0, x0, [x19]", "stadd x0, [x19]"):
            body = [*start, "bl 500 <schedule>", "msr daif, x21", insn, *after]
            rc, out = self.check(hook=body, symbols=self.COUNTS)
            self.assertEqual(rc, 0, out)
            for symbols in ("", self.COUNTS.replace("preempt_el0_counts", "preempt_el0_counts_x")):
                rc, out = self.check(hook=body, symbols=symbols)
                self.assertEqual(rc, 1, body)
                self.assertIn(f"{self.REJECTED}: {insn}", out)

    def test_what_may_follow_schedule(self):
        """The rule itself, over the instruction set."""
        spec = importlib.util.spec_from_file_location(
            "hook_checker", os.path.join(ROOT, "scripts", "check-el0-preempt-hook.py"))
        checker = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(checker)
        allowed = checker.leaves_memory_alone
        for counts in (False, True):
            for insn in ("ldp x29, x30, [sp], #48", "ldr x21, [sp, #32]", "ldrb w0, [x1]", "ldar w0, [x1]",
                         "mrs x0, daif", "msr daif, x21", "msr daifset, #0x2", "mov x0, #0x1 // #1",
                         "cmp x22, x0", "add x19, x19, #0x6e0", "adrp x0, 80772000 <x>", "nop",
                         "str x0, [sp]", "strb w0, [sp, #7]", "stur w0, [sp, #-4]",
                         "stp x0, x1, [sp, #16]", "stp x0, x1, [sp, #-16]!"):
                self.assertTrue(allowed(insn, counts), insn)
            rejected = [
                # Stores: only through sp, at a constant offset. The stack
                # through another register, x29 for one, is not exempt.
                *(f"{op} w0, [{at}]" for op in ("str", "strb", "strh", "stur", "sturb", "sturh")
                  for at in ("x20", "x20, #4", "x29", "x29, #24", "sp, x1")),
                "str w0, [x20], #4", "str w0, [x20, #4]!", "stp x0, x1, [x29, #16]",
                "stnp x0, x1, [x20]", "stlr w0, [x20]", "stlrb w0, [x20]", "stlur w0, [x20]",
                "sttr w0, [x20]", "st1 {v0.16b}, [x20]", "stxr w1, w0, [x20]", "stlxr w1, w0, [x20]",
                "stxp w2, x0, x1, [x20]", "stg x0, [x20]", "stzgm x0, [x20]", "st64b x0, [x20]",
                # Atomics: every operation, ordering and size, and the st<op>
                # aliases; compare and swap; a load that begins an exclusive.
                *(f"{op}{order}{size} w1, w0, [x20]" for order in ("", "a", "l", "al") for size in ("", "b", "h")
                  for op in ("ldadd", "ldclr", "ldset", "ldeor", "ldsmax", "ldsmin", "ldumax", "ldumin",
                             "swp", "cas")),
                *(f"{op}{order} w1, [x20]" for order in ("", "l")
                  for op in ("stadd", "stclr", "stset", "steor", "stsmax", "stsmin", "stumax", "stumin")),
                "ldaddal x1, x0, [x20]", "ldclrp x0, x1, [x20]", "swpp x0, x1, [x20]",
                "caspal w0, w1, w2, w3, [x20]", "ldxr w0, [x20]",
                # Cache and system instructions, calls, exceptions, copies.
                "dc zva, x20", "dc gva, x20", "dc ivac, x20", "sys #3, C7, C4, #1, x20", "msr tpidr_el1, x0",
                "msr daif, xzr", "bl 600 <other>", "blr x3", "blraaz x3", "svc #0x0", "hvc #0x0", "smc #0x0",
                "cpyfp [x0]!, [x1]!, x2!", "setp [x0]!, x1!, x2", ".inst 0x00000001 ; undefined"]
            for insn in rejected:
                self.assertFalse(allowed(insn, counts), insn)
        # The counters are 64 bits wide, reschedule_pending[cpu].v is 32.
        for insn in ("ldadd x1, x0, [x20]", "stadd x1, [x20]"):
            self.assertTrue(allowed(insn, True), insn)
            self.assertFalse(allowed(insn, False), insn)

    def test_kernel_without_secondary_preempt(self):
        self.assertEqual(self.check(irq=[], fiq=[], trampoline=False)[0], 0)
        self.assertEqual(self.check(irq=[], fiq=[], trampoline=False, options=["--require"])[0], 1)

    def test_ci_runs_it(self):
        self.assertIn("""
        run: bash scripts/ci/build_cell.sh
""", workflow())
        self.assertRegex(workflow(), r"""
      - name: EL0 preemption hook \(Pi 5, Jetson\)
        if: matrix\.platform == 'RASPI5' \|\| matrix\.platform == 'JETSON_ORIN_NANO'
        run: \|
          python3 scripts/check-el0-preempt-hook\.py \$\{\{ \(endsWith\(matrix\.id, '-default'\) \|\| matrix\.target == 'kernel-test'\) && '--require' \|\| '' \}\} \\
            build/\$\{\{ matrix\.target == 'kernel-test' && 'kernel-test' \|\| 'kernel' \}\}/slmos\.elf
""")
        # The board cells that must have the hook, as that expression picks
        # them: none of them turns SECONDARY_PREEMPT off.
        r = run([sys.executable, os.path.join(CI, "build_matrix.py")])
        required = {c["id"]: c for c in json.loads(r.stdout)["cells"]
                    if c["platform"] in ("RASPI5", "JETSON_ORIN_NANO")
                    and (c["id"].endswith("-default") or c["target"] == "kernel-test")}
        self.assertEqual(set(required), {f"{b}-{c}" for b in ("pi5", "jetson")
                                         for c in ("default", "test-kernel", "BOOT_TESTS_HW_SET=ON")})
        for c in required.values():
            self.assertNotRegex(c["make_args"] + c["extra_cmake"], "PREEMPT|HW_TICK")
        # The QEMU job that runs the hook: its tests also pass on a kernel
        # without SECONDARY_PREEMPT, so its image is checked too.
        self.assertIn("""
      - name: EL0 preemption hook in the test kernel
        if: matrix.id == 'qemu-test-el0-preempt'
        run: |
          export PATH="$ARM_TOOLCHAIN_DIR/bin:$PATH"
          python3 scripts/check-el0-preempt-hook.py --require build/kernel-test/slmos.elf
""", workflow())

    def test_qemu_job_names_every_test(self):
        """qemu-test-el0-preempt's TEST_FILTER is the whole suite."""
        with open(os.path.join(ROOT, "kernel", "tests", "test_el0_preempt.c"), encoding="utf-8") as f:
            tests = re.findall(r"RUN_TEST\((\w+)\)", f.read())
        self.assertGreater(len(tests), 2)
        self.assertEqual(re.findall(r"TEST_FILTER=([\w,]+)", workflow()), [",".join(tests)])


class Summary(unittest.TestCase):
    def summarize(self, matrix, results, build_result="success"):
        """matrix: {id: allowed}, or None for no plan output; results: {id: rc}."""
        with tempfile.TemporaryDirectory() as d:
            for cid, rc in results.items():
                os.makedirs(f"{d}/ci-out/cell-{cid}")
                with open(f"{d}/ci-out/cell-{cid}/result.json", "w") as f:
                    json.dump(cell_result(cid, rc), f)
            with open(f"{d}/matrix.json", "w") as f:
                if matrix is not None:
                    json.dump(dict(include=[dict(id=c, allowed_to_fail=a) for c, a in matrix.items()]), f)
            r = run([sys.executable, os.path.join(CI, "summarize.py"), f"{d}/ci-out", f"{d}/matrix.json",
                     f"{d}/summary.json"], BUILD_RESULT=build_result)
            self.assertIn("## Build matrix:", r.stdout, r.stderr)
            self.assertTrue(os.path.isfile(f"{d}/summary.json"))
            return r

    def passes(self, *args):
        r = self.summarize(*args)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertNotIn("::error", r.stderr)
        return r

    def fails(self, message, *args):
        r = self.summarize(*args)
        self.assertEqual(r.returncode, 1, r.stderr)
        self.assertIn("::error", r.stderr)
        self.assertIn(message, r.stderr)

    def test_all_built(self):
        self.assertNotIn("::warning", self.passes({"a": False, "b": False}, {"a": 0, "b": 0}).stderr)

    def test_gating_cell_failed(self):
        self.fails("1 cell(s) failed: b", {"a": False, "b": False}, {"a": 0, "b": 2}, "failure")

    def test_allowed_cell_failed(self):
        r = self.passes({"a": False, "b": True}, {"a": 0, "b": 2})
        self.assertIn("| `b` | kernel | fail (allowed) |", r.stdout)
        self.assertNotIn("::warning", r.stderr)

    def test_gating_cell_without_result(self):
        self.fails("1 cell(s) have no result", {"a": False, "b": False}, {"a": 0})
        self.fails("1 cell(s) have no result", {"a": False}, {})

    def test_allowed_cell_without_result(self):
        # GitHub's result for the build job when a cell allowed to fail times out.
        r = self.passes({"a": False, "b": True}, {"a": 0}, "cancelled")
        self.assertIn("no result (allowed)", r.stdout)

    def test_allowed_cell_built_gives_warning(self):
        r = self.passes({"a": False, "b": True}, {"a": 0, "b": 0})
        self.assertRegex(r.stderr, r"::warning .*allowed to fail, but built.*: b\n")

    def test_no_matrix(self):
        self.fails("no build matrix", None, {}, "skipped")

    def test_job_failed_after_a_good_build(self):
        self.fails("the build job's result is 'failure'", {"a": False}, {"a": 0}, "failure")

    def test_results_of_an_earlier_attempt(self):
        """Re-run all jobs after a green run (#1619): the first attempt's
        results are still there, so only the build job's result tells."""
        for result in ("cancelled", "skipped", ""):
            with self.subTest(result=result):
                self.fails(f"the build job's result is {result!r}", {"a": False, "b": False},
                           {"a": 0, "b": 0}, result)

    def test_allowed_cell_explains_only_cancelled(self):
        matrix = {"a": False, "b": True}
        self.passes(matrix, {"a": 0, "b": 2}, "cancelled")
        self.fails("result is 'cancelled'", matrix, {"a": 0, "b": 0}, "cancelled")
        for result in ("failure", "skipped"):
            with self.subTest(result=result):
                self.fails(f"result is {result!r}", matrix, {"a": 0}, result)


if __name__ == "__main__":
    unittest.main()
