#!/usr/bin/env python3
"""check-imx219-session.py - IMX219 sensor-state changes reach the session, under its lock (#1235).

The capture sequence (which steps a capture needs, given the session
state) and the register-write funnel live in
kernel/drivers/camera/imx219_session.c and are QEMU-tested over fakes.
The funnel, imx219_session_write_table(), reports every MODE_SELECT
write to the session itself, however the table it writes is declared.
What QEMU cannot run is the Jetson-only driver; this check pins its side:

  1. The driver's only I2C writer is imx219_i2c_write_reg (every
     tegra_i2c_write* call sits there), it is referenced only by
     imx219_write_table, and imx219_write_table hands it to
     imx219_session_write_table(&imx219_sess, ...). So every register
     write, MODE_SELECT included, passes the self-reporting funnel.
     imx219_session_write_table and the stream notes are not called
     anywhere else in the driver.
  2. imx219_power_on_hw is called only by imx219_power_on_locked, which
     reports note_power_on(&imx219_sess, rc == 0); imx219_power_off_locked
     reports note_power_off(&imx219_sess).
  3. Every public function of the driver as Jetson compiles it (test-only
     ENABLE_BOOT_TESTS hooks aside) is a thin wrapper, except the cam_i2c
     bus-level functions in BUS_PUBLIC, which must stay off the session:
         [prelude: no session, no driver statics, no public calls]
         if (imx219_session_lock(&imx219_sess) != 0) { return R; }
         [TYPE x =] helper(...);          (one static helper of this file)
         imx219_session_unlock(&imx219_sess);
         [return x;]
     where R is pinned by the return type: int -> IMX219_SESS_ERR_RECURSIVE,
     void -> nothing, bool -> false, pointer -> NULL, anything else -> 0u.
     Static functions never take or drop the lock and never call a public
     function of the driver (the runtime refuses the second lock, but the
     call fails). Every lock call sits in a checked wrapper. The capture
     goes through imx219_session_capture_locked, after imx219_cam_bus_check.
  4. Nothing else under kernel/ (tests and the session/header files
     aside) names MODE_SELECT or an alias of it, writes over I2C on
     tegra_i2c_cam_bus or to IMX219_I2C_ADDR, or touches imx219_sess.
     Outside-driver writes are caught only when they name
     &tegra_i2c_cam_bus or IMX219_I2C_ADDR (a bus pointer passed in
     from elsewhere is not traced).

Earlier versions also whitelisted register-table entries and MODE_SELECT
spellings inside the driver; the self-reporting funnel makes those
redundant, so they are gone (rule 1 is what keeps every write on it).

Usage: check-imx219-session.py [imx219.c [kernel-dir]]
"""
import os
import re
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
DEFAULT_DRIVER = os.path.join(ROOT, "kernel/drivers/camera/imx219.c")
DEFAULT_HEADER = os.path.join(ROOT, "kernel/include/imx219.h")
DEFAULT_TREE = os.path.join(ROOT, "kernel")
WRITER = "imx219_i2c_write_reg"
# Public cam_i2c bus-level functions (#1235 guard): they touch only the bus
# and its wedged flag, so they are not session wrappers; they must stay
# off the session and the sensor.
BUS_PUBLIC = {"imx219_cam_bus_rc_from_init", "imx219_cam_bus_is_wedged",
              "imx219_cam_bus_clear_wedged", "imx219_cam_bus_note_boot_bring_up"}
# The cam_i2c bring-up (BPMP reset pulse, tegra_i2c_init) may only be
# reached under the session lock: each entry point below may be called
# only from the functions listed (statics never lock; publics are locked
# wrappers), and BUS_PUBLIC functions call no static of the driver.
# imx219_power_on_hw is a static reached only through
# imx219_power_on_locked (rule 2), which runs under the lock; its step 5
# uses the same imx219_cam_bus_check, so every bring-up honours the
# sticky wedged flag.
BRING_UP_CALLERS = {
    "tegra_i2c_cam_bring_up": {"imx219_cam_bus_bring_up"},
    "imx219_cam_bus_bring_up": {"imx219_cam_bus_check"},
    "imx219_cam_bus_check": {"imx219_capture_locked", "imx219_cam_bus_ensure_powered",
                             "imx219_power_on_hw"},
}
COMMENT = re.compile(r"/\*.*?\*/|//[^\n]*", re.S)
# A top-level definition: starts at column 0, any qualifiers, a return
# type with optional '*'s (possibly on the previous line), name, params, '{'.
FUNC = re.compile(
    r"^(?P<static>static\s+)?(?P<rtype>(?:(?:inline|const|volatile|unsigned|signed|struct|enum|union)\s+)*"
    r"[A-Za-z_]\w*[\s\*]+?)(?P<name>[A-Za-z_]\w*)\s*\((?P<params>[^;{}()]*)\)\s*\{", re.M)
# A file-scope static variable (no '(' before '=' or ';').
STATIC_VAR = re.compile(
    r"^static\s+(?:const\s+|volatile\s+)*(?:struct\s+\w+|\w+)[\s\*]+(\w+)\s*(?:\[[^\]]*\])?\s*[=;]", re.M)
MODE_VALUE = r"(?:0[xX]0*100|256)[uU]?\b"
DEFINE_0100 = re.compile(r"^\s*#\s*define\s+(\w+)\s+\(?\s*" + MODE_VALUE + r"\s*\)?\s*$", re.M)
I2C_WRITE_ANY = re.compile(r"\btegra_i2c_write\w*\s*\(")
LOCK_CALL = re.compile(r"\bimx219_session_lock\s*\(")
SHAPE = re.compile(
    r"^\{(?P<pre>.*?)"
    r"if\s*\(\s*imx219_session_lock\s*\(\s*&imx219_sess\s*\)\s*!=\s*0\s*\)\s*\{\s*"
    r"return\b\s*(?P<refuse>[^;]*?)\s*;\s*\}\s*"
    r"(?:(?P<decl>[A-Za-z_][\w \t\*]*?)\b(?P<var>\w+)\s*=\s*)?"
    r"(?P<helper>\w+)\s*\((?P<args>[^;]*)\)\s*;\s*"
    r"imx219_session_unlock\s*\(\s*&imx219_sess\s*\)\s*;\s*"
    r"(?:return\s+(?P<ret>\w+)\s*;\s*)?\}$", re.S)


def strip_comments(text):
    return COMMENT.sub(lambda m: "\n" * m.group(0).count("\n"), text)


def norm(text):
    return re.sub(r"\s+", "", text)


def brace_end(text, start):
    depth = 0
    for i in range(start, len(text)):
        if text[i] == "{":
            depth += 1
        elif text[i] == "}":
            depth -= 1
            if depth == 0:
                return i + 1
    return len(text)


def jetson_view(text):
    """The driver as the Jetson build compiles it (#1235 port): of each
    `#if defined(PLATFORM_JETSON_ORIN_NANO)` block keep the first branch
    and drop its #else; drop `#if defined(ENABLE_BOOT_TESTS)` blocks (test
    hooks, not shipped); keep every other conditional as written. Dropped
    lines become blank so line numbers still match."""
    out = []
    stack = []   # per open #if: "jetson", "tests" or "other"
    keep = []    # per open #if: is the current branch kept
    for line in text.split("\n"):
        d = re.match(r"^\s*#\s*(if|ifdef|ifndef|elif|else|endif)\b(.*)$", line)
        visible = all(keep)
        if d:
            kind, rest = d.group(1), d.group(2)
            if kind in ("if", "ifdef", "ifndef"):
                if re.search(r"defined\s*\(\s*PLATFORM_JETSON_ORIN_NANO\s*\)", rest) and kind == "if":
                    stack.append("jetson")
                    keep.append(True)
                elif re.search(r"defined\s*\(\s*ENABLE_BOOT_TESTS\s*\)", rest) and kind == "if":
                    stack.append("tests")
                    keep.append(False)
                else:
                    stack.append("other")
                    keep.append(True)
                out.append("")
                continue
            if kind in ("elif", "else") and stack:
                if stack[-1] == "jetson":
                    keep[-1] = False
                out.append("")
                continue
            if kind == "endif" and stack:
                stack.pop()
                keep.pop()
                out.append("")
                continue
        out.append(line if visible else "")
    return "\n".join(out)


def functions(text):
    """(name, is_static, line, start, end, body, rtype) per top-level definition."""
    out = []
    for m in FUNC.finditer(text):
        if m.group("name") in ("if", "while", "for", "switch", "return", "sizeof"):
            continue
        start = m.end() - 1
        end = brace_end(text, start)
        out.append((m.group("name"), bool(m.group("static")),
                    text.count("\n", 0, m.start()) + 1, m.start(), end, text[start:end],
                    " ".join(m.group("rtype").split())))
    return out


def refusal_for(rtype):
    if "*" in rtype:
        return "NULL"
    base = rtype.replace("const ", "").strip()
    return {"int": "IMX219_SESS_ERR_RECURSIVE", "void": "", "bool": "false"}.get(base, "0u")


def line_of(text, pos):
    return text.count("\n", 0, pos) + 1


def mode_aliases(*paths):
    names = {"IMX219_REG_MODE_SELECT"}
    for path in paths:
        if path and os.path.exists(path):
            with open(path, encoding="utf-8", errors="replace") as f:
                names.update(DEFINE_0100.findall(strip_comments(f.read())))
    return names


def check_driver(path):
    with open(path, encoding="utf-8", errors="replace") as f:
        text = jetson_view(strip_comments(f.read()))
    bad = []
    funcs = functions(text)
    by_name = {f[0]: f for f in funcs}
    statics = {f[0] for f in funcs if f[1]}
    publics = {f[0] for f in funcs if not f[1]}
    static_vars = set(STATIC_VAR.findall(text))

    def enclosing(pos):
        for f in funcs:
            if f[3] <= pos < f[4]:
                return f[0]
        return None

    def need(name, call):
        f = by_name.get(name)
        if f is None:
            bad.append(f"{path}: {name} not found")
            return None
        if norm(call) not in norm(f[5]):
            bad.append(f"{path}:{f[2]}: {name} does not call {call}")
            return None
        return f

    # 1. Every write passes the self-reporting funnel.
    for m in I2C_WRITE_ANY.finditer(text):
        where = enclosing(m.start())
        if where != WRITER:
            bad.append(f"{path}:{line_of(text, m.start())}: I2C write in {where or 'file scope'}; "
                       f"only {WRITER} may write, through imx219_write_table")
    for m in re.finditer(r"\b" + WRITER + r"\b", text):
        where = enclosing(m.start())
        if where not in (WRITER, "imx219_write_table"):
            bad.append(f"{path}:{line_of(text, m.start())}: {WRITER} used in "
                       f"{where or 'file scope'}; only imx219_write_table may hand it to the funnel")
    f = need("imx219_write_table", f"imx219_session_write_table(&imx219_sess, seq, n, {WRITER},")
    if f is not None:
        uses = len(re.findall(r"\b" + WRITER + r"\b", f[5]))
        if uses != 1:
            bad.append(f"{path}:{f[2]}: imx219_write_table names {WRITER} {uses} times; only "
                       "once, as the funnel's 4th argument (no direct fast path)")
    for m in re.finditer(r"\bimx219_session_write_table\s*\(", text):
        if enclosing(m.start()) != "imx219_write_table":
            bad.append(f"{path}:{line_of(text, m.start())}: imx219_session_write_table called in "
                       f"{enclosing(m.start()) or 'file scope'}; go through imx219_write_table")
    for m in re.finditer(r"\bimx219_session_note_(?:stream_on|stream_off|reg_write)\s*\(", text):
        bad.append(f"{path}:{line_of(text, m.start())}: {enclosing(m.start()) or 'file scope'} "
                   "reports stream state by hand; the register funnel does that")

    # 2. Power notes.
    need("imx219_power_on_locked", "imx219_session_note_power_on(&imx219_sess, rc == 0)")
    need("imx219_power_off_locked", "imx219_session_note_power_off(&imx219_sess)")
    for f in funcs:
        if f[0] not in ("imx219_power_on_locked", "imx219_power_on_hw") and \
                re.search(r"\bimx219_power_on_hw\s*\(", f[5]):
            bad.append(f"{path}:{f[2]}: {f[0]} calls imx219_power_on_hw directly; "
                       "call imx219_power_on_locked so the session sees the LP-11 step")

    # 3. Wrappers, helpers, lock placement.
    wrappers = set()
    # Public functions that take the session lock (all but BUS_PUBLIC).
    locking = sorted(publics - BUS_PUBLIC)
    public_call = re.compile(r"\b(" + "|".join(locking) + r")\s*\(") if locking else None
    static_ref = re.compile(r"\b(" + "|".join(sorted(static_vars)) + r")\b") if static_vars else None
    for name, is_static, ln, _a, _b, body, rtype in funcs:
        if name in BUS_PUBLIC:
            if re.search(r"\bimx219_sess\b|\bimx219_session_\w+\s*\(|\bimx219_write_table\s*\(", body):
                bad.append(f"{path}:{ln}: bus-level {name} touches the sensor session")
            for c in re.finditer(r"\b(\w+)\s*\(", body[1:]):
                if c.group(1) in statics:
                    bad.append(f"{path}:{ln}: bus-level {name} calls static {c.group(1)} "
                               "without the session lock")
            if public_call is not None:
                for c in public_call.finditer(body[1:]):
                    if c.group(1) not in BUS_PUBLIC:
                        bad.append(f"{path}:{ln}: bus-level {name} calls sensor function {c.group(1)}")
            continue
        if is_static:
            if re.search(r"\bimx219_session_(?:un)?lock\s*\(", body):
                bad.append(f"{path}:{ln}: static {name} takes or drops imx219_sess.lock; "
                           "only the public wrappers may")
            if public_call is not None:
                for c in public_call.finditer(body[1:]):
                    bad.append(f"{path}:{ln}: static {name} calls public {c.group(1)}, which "
                               "takes the lock again; call its static helper instead")
            continue
        m = SHAPE.match(body)
        if m is None:
            bad.append(f"{path}:{ln}: public {name} is not a thin wrapper (lock or refuse; one "
                       "helper call; unlock; return its value)")
            continue
        pre = m.group("pre")
        if re.search(r"\bimx219_sess\b|\bimx219_session_", pre):
            bad.append(f"{path}:{ln}: public {name} touches the session before the lock")
        if static_ref is not None:
            for r in static_ref.finditer(pre):
                bad.append(f"{path}:{ln}: public {name} reads driver state ({r.group(1)}) before the lock")
        if public_call is not None:
            for c in public_call.finditer(pre):
                bad.append(f"{path}:{ln}: public {name} calls public {c.group(1)} before the lock")
        want = refusal_for(rtype)
        if norm(m.group("refuse")) != norm(want):
            bad.append(f"{path}:{ln}: public {name} ({rtype}) must refuse with "
                       f"'return{(' ' + want) if want else ''};', not "
                       f"'return{(' ' + m.group('refuse')) if m.group('refuse') else ''};'")
        if m.group("helper") not in statics:
            bad.append(f"{path}:{ln}: public {name} calls {m.group('helper')} under the lock; "
                       "the helper must be a static function of this file")
        if m.group("var") is not None and m.group("ret") != m.group("var"):
            bad.append(f"{path}:{ln}: public {name} must return the helper's value")
        if m.group("var") is None and m.group("ret") is not None:
            bad.append(f"{path}:{ln}: public {name} returns something other than the helper's value")
        wrappers.add(name)
    for m in LOCK_CALL.finditer(text):
        where = enclosing(m.start())
        if where not in wrappers and where not in statics:
            bad.append(f"{path}:{line_of(text, m.start())}: imx219_session_lock outside a "
                       f"checked wrapper ({where or 'unparsed code'})")
    for callee, allowed in BRING_UP_CALLERS.items():
        # A file-scope prototype ("static int f(void);") declares, it does
        # not call; a call at file scope would not compile.
        proto = re.compile(r"^[ \t]*(?:static[ \t]+)?(?:inline[ \t]+)?[A-Za-z_][\w \t\*]*?\b"
                           + callee + r"\s*\((?:void|[^()]*\b(?:int|bool|char|struct|const|"
                           r"uint\w*|size_t)\b[^()]*)\)\s*;", re.M)
        decl_at = {line_of(text, m.start()) for m in proto.finditer(text)}
        for m in re.finditer(r"\b" + callee + r"\s*\(", text):
            where = enclosing(m.start())
            if where == callee:
                continue
            if where is None and line_of(text, m.start()) in decl_at:
                continue
            if where not in allowed:
                bad.append(f"{path}:{line_of(text, m.start())}: {callee} reached from "
                           f"{where or 'file scope'}; the cam_i2c bring-up must run under "
                           f"the session lock (only {', '.join(sorted(allowed))})")
    need("imx219_capture_pipeline_locked", "imx219_session_capture_locked(&imx219_sess,")
    # The capture checks the cam_i2c bus (under the lock) before the
    # pipeline, so a refused capture never starts the RCE session.
    f = by_name.get("imx219_capture_locked")
    if f is None:
        bad.append(f"{path}: imx219_capture_locked not found")
    elif not re.match(r"^\{\s*int\s+rc\s*=\s*imx219_cam_bus_check\s*\(\s*\)\s*;\s*"
                      r"if\s*\(\s*rc\s*!=\s*0\s*\)\s*\{\s*return\s+rc\s*;\s*\}\s*"
                      r"return\s+imx219_capture_pipeline_locked\s*\(\s*out\s*\)\s*;\s*\}$", f[5]):
        bad.append(f"{path}:{f[2]}: imx219_capture_locked must be exactly 'rc = imx219_cam_bus_check(); "
                   "if (rc != 0) { return rc; } return imx219_capture_pipeline_locked(out);'")
    return bad


def check_tree(tree, driver, header):
    bad = []
    driver_abs = os.path.abspath(driver)
    aliases = mode_aliases(driver, header)
    mode_name = re.compile(r"\b(?:" + "|".join(sorted(aliases)) + r")\b")
    for root, dirs, files in os.walk(tree):
        dirs[:] = [d for d in dirs if d != "tests"]
        for name in sorted(files):
            if not name.endswith((".c", ".h")):
                continue
            path = os.path.join(root, name)
            if os.path.abspath(path) == driver_abs or name in ("imx219_session.c",
                                                                "imx219_session.h",
                                                                "imx219.h"):
                continue
            with open(path, encoding="utf-8", errors="replace") as f:
                text = strip_comments(f.read())
            for pat, what in ((mode_name, "names MODE_SELECT"),
                              (re.compile(r"\btegra_i2c_write\w*\s*\(\s*&?\s*tegra_i2c_cam_bus\b"),
                               "writes on the camera I2C bus"),
                              (re.compile(r"\btegra_i2c_write\w*\s*\([^;]*\bIMX219_I2C_ADDR\b"),
                               "writes to the IMX219 over I2C"),
                              (re.compile(r"\bimx219_sess\b"), "touches imx219_sess"),
                              (re.compile(r"\bimx219_session_(?:note_\w+|write_table)\s*\("),
                               "reports session state")):
                for m in pat.finditer(text):
                    bad.append(f"{path}:{line_of(text, m.start())}: {what} outside "
                               "the IMX219 driver; go through imx219.h")
    return bad


def main(argv):
    driver = argv[1] if len(argv) > 1 else DEFAULT_DRIVER
    tree = argv[2] if len(argv) > 2 else (DEFAULT_TREE if len(argv) <= 1 else None)
    bad = check_driver(driver)
    if tree:
        bad += check_tree(tree, driver, DEFAULT_HEADER)
    for b in bad:
        print(f"check-imx219-session: {b} (#1235)")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
