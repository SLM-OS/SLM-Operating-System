"""List, from a Claude Code JSONL log (machine-written), every labctl power
call that acted (power_cycle / power_off / power_on with a confirm_token,
or power_on, which needs none) and every serial_send carrying F11, with the
log timestamp of the call and the first line of its result. Used to
reconcile R4's power-up tally with power-ups.tsv:
  extract-power-calls.py <agent-log.jsonl> <out>"""
import json, sys
log, out = sys.argv[1], sys.argv[2]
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
        if b.get("type") == "tool_use":
            n = b.get("name", "")
            inp = b.get("input", {})
            keep = False
            if n.endswith(("power_cycle", "power_off")) and inp.get("confirm_token"):
                keep = True
            elif n.endswith("power_on"):
                keep = True
            elif n.endswith("serial_send") and "F11" in json.dumps(inp):
                keep = True
            if keep and b["id"] not in calls:
                calls[b["id"]] = (o.get("timestamp"), n.split("__")[-1])
                order.append(b["id"])
        if b.get("type") == "tool_result" and b.get("tool_use_id") in calls:
            cc = b.get("content")
            t = cc if isinstance(cc, str) else "".join(
                x.get("text", "") for x in cc if isinstance(x, dict))
            results.setdefault(b["tool_use_id"], t.replace("\\n", " ")[:160])
with open(out, "w") as f:
    f.write("# extracted by extract-power-calls.py from the R4 builder's JSONL log\n")
    for i in order:
        ts, n = calls[i]
        f.write(f"{ts}\t{n}\t{results.get(i, '<no result>')}\n")
print(len(order), "calls")
