# gdb-multiarch -batch -x gdbswitch.py ; parameters from env:
#   GS_PORT, GS_START (bl yield after the stamp), GS_END (partner's
#   slm_get_time_ns call), GS_COUNT (address of ctx.count), GS_OUT, GS_N
# Waits for the bench loop (ctx.count >= 200), then single-steps one CPU
# from GS_START to GS_END (QEMU gdbstub default: no IRQs or timers while
# stepping) and writes one pc per line. GS_N samples, 50 switches apart.
import gdb, os
port = os.environ["GS_PORT"]; start = int(os.environ["GS_START"], 16)
end = int(os.environ["GS_END"], 16); cnt = int(os.environ["GS_COUNT"], 16)
out = open(os.environ["GS_OUT"], "w"); n = int(os.environ.get("GS_N", "5"))
gdb.execute("set pagination off")
gdb.execute("set confirm off")
gdb.execute("target remote :%s" % port)
gdb.execute("set scheduler-locking step")
bp = gdb.Breakpoint("*0x%x" % start)
inf = gdb.selected_inferior()
def count():
    return int.from_bytes(inf.read_memory(cnt, 4).tobytes(), "little")
done = 0
want = 200
while done < n:
    gdb.execute("continue")
    c = count()
    if c < want:
        continue
    bp.enabled = False
    th = gdb.selected_thread()
    out.write("# sample %d thread %s ctx.count=%d\n" % (done, th.num, c))
    steps = 0
    pcs = []
    while True:
        gdb.execute("stepi", to_string=True)
        pc = int(gdb.parse_and_eval("$pc")) & 0xffffffffffffffff
        steps += 1
        pcs.append(pc)
        if pc == end or steps > 20000:
            break
    for p in pcs:
        out.write("%x\n" % p)
    out.write("# steps %d (end %s)\n" % (steps, "reached" if pcs[-1] == end else "NOT reached"))
    out.flush()
    done += 1
    want = c + 50
    bp.enabled = True
bp.delete()
out.close()
gdb.execute("detach")
