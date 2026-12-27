#!/usr/bin/env python3
"""check-efi-ssh-wired.py - the EFI stub really reads the SSH files (#1400).

sshd's host key and user file reach a UEFI-direct kernel only through one
call in the stub: efi_ssh_load(handle, sys_table, &slmos_boot_ssh) in
efi_stub_entry() (kernel/arch/arm64/efi_stub.c). kernel/tests/test_boot_ssh.c
calls efi_ssh_load() itself against a fake firmware, so with the stub's own
call removed every QEMU test still passes and a board would make a new host
key at every boot. The end-to-end test that would notice, `make
test-qemu-uefi`, needs UEFI firmware and is not run by CI. This check is.

Source rules (efi_stub.c):
  - efi_ssh_load(handle, sys_table, &slmos_boot_ssh); appears exactly once, as a
    statement of its own at the top level of efi_stub_entry()'s body (not
    under an if, a loop or another block); `handle` is that function's
    first parameter, the image handle, through which the reader finds the
    volume the image was loaded from (it reads no other);
  - the only preprocessor condition around it is `#if defined(NET_SSHD)`
    (no `#if 0`, no #else branch, no second condition);
  - it comes after the efi_models_load(...) call and before the
    efi_exit_boot(...) call, that is, while the firmware's file protocols
    are alive.
Build rule (CMakeLists.txt): kernel/arch/arm64/efi_ssh.c is a kernel source.

With --elf (a NET_SSHD=ON ARM64 kernel that has the stub), the built image
is checked too: efi_stub_entry contains a `bl` to efi_ssh_load. CI runs
that on the qemu-test-NET_SSHD=ON test kernel.

usage: check-efi-ssh-wired.py [--stub FILE] [--cmake FILE]
       check-efi-ssh-wired.py --elf ELF | --disassembly FILE
Exits 1 with a reason when a rule is broken.
"""
import argparse
import re
import subprocess
import sys

OBJDUMP = "aarch64-none-elf-objdump"
COMMENT = re.compile(r"/\*.*?\*/|//[^\n]*", re.S)
STRING = re.compile(r'"(?:\\.|[^"\\])*"')
CALL = re.compile(r"\befi_ssh_load\s*\(")
# `handle` is efi_stub_entry()'s image handle: the stub finds the boot
# volume through it and reads no other volume.
EXACT = re.compile(r"\befi_ssh_load\s*\(\s*handle\s*,\s*sys_table\s*,\s*&\s*slmos_boot_ssh\s*\)\s*;")
ENTRY_HANDLE = re.compile(r"\befi_stub_entry\s*\(\s*efi_handle_t\s+handle\s*,")
ENTRY = re.compile(r"\bvoid\s*\*\s*efi_stub_entry\s*\([^)]*\)\s*\{")
SSH_IF = re.compile(r"^#\s*if\s+defined\s*\(\s*NET_SSHD\s*\)\s*$|^#\s*ifdef\s+NET_SSHD\s*$")


def fail(msg):
    print("check-efi-ssh-wired: FAIL: " + msg)
    sys.exit(1)


def blank(match):
    """Replace a comment or string by spaces, keeping newlines and offsets."""
    return re.sub(r"[^\n]", " ", match.group(0))


def check_source(path):
    try:
        text = open(path, encoding="utf-8").read()
    except OSError as e:
        fail("%s: %s" % (path, e))
    text = STRING.sub(blank, COMMENT.sub(blank, text))

    entry = ENTRY.search(text)
    if not entry:
        fail("%s: no efi_stub_entry() definition" % path)
    if not ENTRY_HANDLE.search(entry.group(0)):
        fail("%s: efi_stub_entry()'s first parameter is not `efi_handle_t "
             "handle` (the image handle the SSH reader finds the boot volume "
             "through)" % path)
    # The function body: from its opening brace to the matching one.
    depth = 0
    end = None
    for i in range(entry.end() - 1, len(text)):
        if text[i] == "{":
            depth += 1
        elif text[i] == "}":
            depth -= 1
            if depth == 0:
                end = i
                break
    if end is None:
        fail("%s: efi_stub_entry() has no end" % path)

    calls = [m.start() for m in CALL.finditer(text)]
    if len(calls) != 1:
        fail("%s: efi_ssh_load() is called %d times, expected exactly once "
             "(the stub would not read \\slmos\\ssh)" % (path, len(calls)))
    at = calls[0]
    if not (entry.end() <= at < end):
        fail("%s: the efi_ssh_load() call is not in efi_stub_entry()" % path)
    if not EXACT.match(text, at):
        fail("%s: the call is not `efi_ssh_load(handle, sys_table, &slmos_boot_ssh);`" % path)

    # Top level of the body, and a statement of its own.
    body_before = text[entry.end():at]
    if body_before.count("{") != body_before.count("}"):
        fail("%s: efi_ssh_load() is called inside a nested block (under an "
             "if or a loop), not at the top level of efi_stub_entry()" % path)
    prev = re.sub(r"(?m)^[ \t]*#.*$", "", body_before).rstrip()
    if prev and prev[-1] not in ";{}":
        fail("%s: efi_ssh_load() is not a statement of its own (it follows "
             "`%s`)" % (path, prev[-20:].strip()))

    # Preprocessor conditions open at the call.
    stack = []
    for line in text[:at].split("\n"):
        s = line.strip()
        if re.match(r"#\s*if", s):
            stack.append([s, False])
        elif re.match(r"#\s*(else|elif)", s):
            if stack:
                stack[-1][1] = True
        elif re.match(r"#\s*endif", s):
            if stack:
                stack.pop()
    if len(stack) != 1 or stack[0][1] or not SSH_IF.match(stack[0][0]):
        shown = ", ".join(c + (" (#else branch)" if e else "") for c, e in stack) or "none"
        fail("%s: efi_ssh_load() must be under `#if defined(NET_SSHD)` only; "
             "conditions open at the call: %s" % (path, shown))

    models = [m.start() for m in re.finditer(r"\befi_models_load\s*\(", text)
              if entry.end() <= m.start() < end]
    exits = [m.start() for m in re.finditer(r"\befi_exit_boot\s*\(", text)
             if entry.end() <= m.start() < end]
    if not models or not exits:
        fail("%s: efi_stub_entry() has no efi_models_load() or no "
             "efi_exit_boot() call to place the SSH read between" % path)
    if not (max(models) < at < min(exits)):
        fail("%s: efi_ssh_load() must come after efi_models_load() and before "
             "efi_exit_boot() (the firmware's file protocols end there)" % path)


def check_cmake(path):
    try:
        text = open(path, encoding="utf-8").read()
    except OSError as e:
        fail("%s: %s" % (path, e))
    lines = [l for l in text.split("\n")
             if "kernel/arch/arm64/efi_ssh.c" in l and not l.lstrip().startswith("#")]
    if not lines:
        fail("%s: kernel/arch/arm64/efi_ssh.c is not a kernel source" % path)


def check_disassembly(text, what):
    body = None
    for line in text.split("\n"):
        m = re.match(r"^[0-9a-f]+ <(.+)>:$", line)
        if m:
            if body is not None:
                break
            if m.group(1) == "efi_stub_entry":
                body = []
            continue
        if body is not None:
            body.append(line)
    if body is None:
        fail("%s: no efi_stub_entry (not an ARM64 kernel with the EFI stub)" % what)
    if not any(re.search(r"\bbl\s+[0-9a-f]+ <efi_ssh_load>", l) for l in body):
        fail("%s: efi_stub_entry does not call efi_ssh_load: this image "
             "never reads \\slmos\\ssh (was it built with NET_SSHD=ON?)" % what)


def main():
    ap = argparse.ArgumentParser(add_help=True)
    ap.add_argument("--stub", default="kernel/arch/arm64/efi_stub.c")
    ap.add_argument("--cmake", default="CMakeLists.txt")
    ap.add_argument("--elf")
    ap.add_argument("--disassembly")
    args = ap.parse_args()

    if args.elf or args.disassembly:
        if args.disassembly:
            try:
                text = open(args.disassembly, encoding="utf-8", errors="replace").read()
            except OSError as e:
                fail("%s: %s" % (args.disassembly, e))
            check_disassembly(text, args.disassembly)
        else:
            try:
                text = subprocess.run([OBJDUMP, "-d", "--no-show-raw-insn", args.elf],
                                      check=True, capture_output=True,
                                      text=True, errors="replace").stdout
            except (OSError, subprocess.CalledProcessError) as e:
                fail("%s: objdump failed: %s" % (args.elf, e))
            check_disassembly(text, args.elf)
        print("check-efi-ssh-wired: OK (%s: efi_stub_entry calls efi_ssh_load)"
              % (args.elf or args.disassembly))
        return
    check_source(args.stub)
    check_cmake(args.cmake)
    print("check-efi-ssh-wired: OK (efi_stub_entry reads the SSH files under "
          "NET_SSHD, between efi_models_load and efi_exit_boot)")


if __name__ == "__main__":
    main()
