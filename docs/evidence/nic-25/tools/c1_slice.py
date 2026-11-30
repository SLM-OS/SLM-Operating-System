#!/usr/bin/env python3
"""Lead-side normalisation of the C1 benchmark slice (#25).

Writes, for both sides, the two files whose raw sources differ in shape:
  cold_boots_c1.jsonl    keys: boot, poweron_to_l0_s, ltssm, ep_id
  interrupt_evidence.json same keys on both sides

Linux poweron_to_l0_s is DERIVED: poweron_to_ping_s - (dhcp_bound_s -
pcie_c8_link_up_s), all from linux-reference/raw/cold_boots.jsonl. The
subtracted term is a pure kernel-time delta, so the result is power-on to C8
L0 plus the host's ping-poll latency after the lease (<0.5 s): it slightly
overstates Linux's time. SLM-OS's kernel_l0_s is dropped because it counts
from SoC reset and has no Linux counterpart.

Usage (from docs/evidence/nic-25): python3 tools/c1_slice.py
Outputs: linux-reference/raw/{cold_boots_c1.jsonl,interrupt_evidence.json},
         slmos/c1/critic/{cold_boots_c1.jsonl,interrupt_evidence.json}
"""
import json
import os

MECH = ("MSI-X vector 0 via the root complex's DesignWare internal MSI "
        "controller to one GIC SPI")


def main():
    rows = [json.loads(l) for l in open("linux-reference/raw/cold_boots.jsonl")]
    with open("linux-reference/raw/cold_boots_c1.jsonl", "w") as f:
        for r in rows:
            k = r["kernel"]
            v = round(r["poweron_to_ping_s"] - (k["dhcp_bound_s"] - k["pcie_c8_link_up_s"]), 2)
            f.write(json.dumps({"boot": r["boot"], "poweron_to_l0_s": v,
                                "ltssm": "0x11", "ep_id": "10ec:8168"}) + "\n")
    os.makedirs("slmos/c1/critic", exist_ok=True)
    rows = [json.loads(l) for l in open("slmos/c1/raw/cold_boots_c1.jsonl")]
    with open("slmos/c1/critic/cold_boots_c1.jsonl", "w") as f:
        for r in rows:
            f.write(json.dumps({k: r[k] for k in ("boot", "poweron_to_l0_s", "ltssm", "ep_id")}) + "\n")
    lin = {"mechanism": MECH, "msix_enabled_in_cfg": True, "vectors_in_use": 1,
           "evidence": "interrupt counter for vector 0 = 162 at capture time, during "
                       "normal operation (link up, DHCP, ssh traffic)",
           "boots_with_working_interrupt": "10/10 (device passed traffic on every cold boot)",
           "delivery_latency_ms": None, "delivery_latency_definition": None}
    slm = {"mechanism": MECH, "msix_enabled_in_cfg": True, "vectors_in_use": 1,
           "evidence": "per boot, 1 + 500 device interrupts (RTL8168 timer) on vector 0, "
                       "one at a time, DBI MSI_INTR0_STATUS cleared between them: 500/500 "
                       "delivered on every boot; no packet traffic (no NIC driver in this slice)",
           "boots_with_working_interrupt": "10/10 (500/500 delivered on every cold boot)",
           "delivery_latency_ms": 0.0165,
           "delivery_latency_definition": "median over the burst of device event to handler "
                       "entry, upper bound; per-boot medians 16.5-17.4 us, p99 <= 19.9 us "
                       "(slmos/c1/raw/irq_burst_c1.txt)"}
    json.dump(lin, open("linux-reference/raw/interrupt_evidence.json", "w"), indent=1)
    json.dump(slm, open("slmos/c1/critic/interrupt_evidence.json", "w"), indent=1)
    for p in ("linux-reference/raw/cold_boots_c1.jsonl", "slmos/c1/critic/cold_boots_c1.jsonl"):
        xs = sorted(json.loads(l)["poweron_to_l0_s"] for l in open(p))
        print(p, "min", xs[0], "median", round((xs[4] + xs[5]) / 2, 2), "max", xs[-1])


if __name__ == "__main__":
    main()
