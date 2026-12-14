#!/usr/bin/env python3
"""qtrace.py <elf> <log> <port> <gdb-env-file>: boot a production QEMU_VIRT
image (virt, cortex-a76, 4 CPUs, 1G, icount shift=0) with a gdbstub, wait
for the shell prompt, attach gdb-multiarch running gdbswitch.py (its
GS_* parameters in <gdb-env-file>, KEY=VALUE lines), send `bench context`,
wait for gdb to finish, then kill QEMU. Guards: systemd-run MemoryMax=3G
CPUQuota=200%, timeout 900, tb-size 128. Call through qslot."""
import os, subprocess, sys, time, select
elf, out, port, envf = sys.argv[1:5]
T = os.path.dirname(os.path.abspath(__file__))
qemu = ["qemu-system-aarch64", "-icount", "shift=0,sleep=off", "-machine", "virt",
        "-cpu", "cortex-a76", "-smp", "cores=4", "-m", "1G", "-nographic",
        "-semihosting", "-accel", "tcg,tb-size=128", "-gdb", "tcp:127.0.0.1:" + port,
        "-kernel", elf]
argv = ["systemd-run", "--user", "--scope", "-q", "-p", "MemoryMax=3G",
        "-p", "CPUQuota=200%", "timeout", "900"] + qemu
p = subprocess.Popen(argv, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                     stderr=subprocess.STDOUT, bufsize=0)
log = open(out, "wb"); log.write(("# cmd: " + " ".join(argv) + "\n").encode())
buf = b""
def pump(tmo, pat=None):
    global buf
    t0 = time.time()
    while time.time() - t0 < tmo:
        r, _, _ = select.select([p.stdout], [], [], 0.5)
        if r:
            d = os.read(p.stdout.fileno(), 65536)
            if not d:
                return False
            log.write(d); log.flush(); buf += d
            if pat and pat in buf:
                buf = b""
                return True
        if pat is None and g.poll() is not None:
            return True
    return False
ok = pump(300, b"slmos>")
env = dict(os.environ)
for line in open(envf):
    if "=" in line:
        k, v = line.strip().split("=", 1); env[k] = v
env["GS_PORT"] = port
g = subprocess.Popen(["gdb-multiarch", "-nx", "-batch", "-x", T + "/gdbswitch.py", elf],
                     env=env, stdout=open(out + ".gdb", "w"), stderr=subprocess.STDOUT)
time.sleep(5)
p.stdin.write(b"bench context\r"); p.stdin.flush()
pump(600)
log.write(("\n# gdb rc=%s\n" % g.poll()).encode())
p.terminate()
try:
    p.wait(10)
except Exception:
    p.kill()
log.close()
print("done", ok, g.poll())
