#!/usr/bin/env python3
"""Cold-boot summary for the #25 final run, both sides, same derivation.

Prints power-on to first ping (median/min/max), power-on to C8 L0 derived
as in c1_slice.py (poweron_to_ping_s - (dhcp_bound_s - pcie_c8_link_up_s),
applied to BOTH sides here), and link-up to DHCP bound. Writes the SLM-OS
C1 slice final/slmos/c1/cold_boots_c1.jsonl (keys as c1_slice.py).

Usage (from docs/evidence/nic-25): python3 tools/final_cold_boots.py
"""
import json
import statistics as st


def rows(p):
    return [json.loads(line) for line in open(p) if line.strip()]


def main():
    for name, p in (("slmos", "final/slmos/raw/cold_boots.jsonl"),
                    ("linux", "linux-reference/raw/cold_boots.jsonl")):
        r = rows(p)
        x = [a["poweron_to_ping_s"] for a in r]
        k = [a["kernel"] for a in r]
        l0 = [round(a - (b["dhcp_bound_s"] - b["pcie_c8_link_up_s"]), 2) for a, b in zip(x, k)]
        lu = [round(b["dhcp_bound_s"] - b["eth_link_up_s"], 3) for b in k]
        sp = sorted(set(b["speed"] for b in k))
        print("%s: %d boots, speed %s" % (name, len(r), sp))
        print("  poweron_to_ping_s median %.2f min %.2f max %.2f  %s" % (st.median(x), min(x), max(x), x))
        print("  poweron_to_l0_s (derived) median %.2f min %.2f max %.2f" % (st.median(l0), min(l0), max(l0)))
        print("  eth link up -> DHCP bound s median %.3f min %.3f max %.3f" % (st.median(lu), min(lu), max(lu)))
        if name == "slmos":
            with open("final/slmos/c1/cold_boots_c1.jsonl", "w") as f:
                for a, v in zip(r, l0):
                    f.write(json.dumps({"boot": a["boot"], "poweron_to_l0_s": v,
                                        "ltssm": "0x11", "ep_id": "10ec:8168"}) + "\n")


if __name__ == "__main__":
    main()
