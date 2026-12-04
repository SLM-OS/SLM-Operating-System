"""Extract, from the session's machine-written log (JSONL), every Bash tool
call whose command ran rawtcp.py against port 2323 for `kernel status`,
with the tool result. Writes one record per call: log timestamp, the exact
command, and the exact output (which begins with a `date -u` line)."""
import json, sys
log, out = sys.argv[1], sys.argv[2]
calls, results = {}, {}
order = []
for line in open(log):
    try:
        o = json.loads(line)
    except Exception:
        continue
    m = o.get("message", {})
    c = m.get("content")
    if not isinstance(c, list):
        continue
    for b in c:
        if b.get("type") == "tool_use" and b.get("name") == "Bash":
            cmd = b.get("input", {}).get("command", "")
            if "rawtcp.py" in cmd and '"kernel status"' in cmd and "R3/boot-0" in cmd:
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
    f.write("# Machine-written record of the R3.11 raw TCP invocations, extracted\n"
            "# verbatim from the session log (Claude Code JSONL transcript) by\n"
            "# extract-rawtcp.py. Each record: tool-call log timestamp, the exact\n"
            "# command, result log timestamp, the exact output (first line is the\n"
            "# command's own `date -u`).\n\n")
    for i in order:
        ts, cmd = calls[i]
        rts, res = results.get(i, (None, "<no result>"))
        f.write(f"=== call logged {ts}\n$ {cmd}\n--- result logged {rts}\n{res}\n\n")
print(len(order), "records")
