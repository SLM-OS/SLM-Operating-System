"""Extract, from the session's machine-written log (Claude Code JSONL), the
Bash tool call(s) whose command contains every string given after the
output path, with the tool result: log timestamps, exact command, exact
output. Used for R2's kexec ELF staging record:
  extract-elfstage.py <log> <out> slmos-parity2b-sshd.elf scp sha256sum"""
import json, sys
log, out, needles = sys.argv[1], sys.argv[2], sys.argv[3:]
calls, results, order = {}, {}, []
for line in open(log):
    try:
        o = json.loads(line)
    except Exception:
        continue
    c = o.get("message", {}).get("content")
    if not isinstance(c, list):
        continue
    for b in c:
        if b.get("type") == "tool_use" and b.get("name") == "Bash":
            cmd = b.get("input", {}).get("command", "")
            if all(n in cmd for n in needles):
                if b["id"] not in calls:
                    order.append(b["id"])
                if calls.get(b["id"], (None,))[0] is None:
                    calls[b["id"]] = (o.get("timestamp"), cmd)
        if b.get("type") == "tool_result" and b.get("tool_use_id") in calls:
            cc = b.get("content")
            t = cc if isinstance(cc, str) else "".join(
                x.get("text", "") for x in cc if isinstance(x, dict))
            if results.get(b["tool_use_id"], (None,))[0] is None:
                results[b["tool_use_id"]] = (o.get("timestamp"), t)
with open(out, "w") as f:
    f.write("# Machine-written record extracted verbatim from the session log\n"
            f"# (Claude Code JSONL) by extract-elfstage.py; match: {needles}\n\n")
    for i in order:
        ts, cmd = calls[i]
        rts, res = results.get(i, (None, "<no result>"))
        f.write(f"=== call logged {ts}\n$ {cmd}\n--- result logged {rts}\n{res}\n\n")
print(len(order), "records")
