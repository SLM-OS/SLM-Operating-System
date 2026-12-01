#!/usr/bin/env python3
"""Build a blind A/B critic packet for one #25 component.

Usage: critic_packet.py <component> <linux_dir> <slmos_dir> <out_dir> [--seed N]

Copies the component's file list from both bundle dirs, applies the same
normalisation to both (format-only differences that would identify a side:
trailing whitespace, lines about PCIe controllers other than C8, Linux GPIO
global numbers, regulator user counts), runs scrub.py, then assigns the two
sides to A and B at random. The side key goes to <out_dir>/../<component>-key.json,
outside the packet; the critic must never see it.
"""
import json
import os
import random
import re
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))

FILES = {
    "c1": ["appl.txt", "dbi.txt", "iatu.txt", "cfg_rc.hex", "cfg_ep.hex",
           "cfg_decoded_rc.txt", "cfg_decoded_ep.txt", "dt_supplies.txt",
           "cold_boots_c1.jsonl", "interrupt_evidence.json",
           "irq_burst_c1.txt", "boot_timeline_c1.txt", "msi_target.txt"],
    "c2": ["rtl_mmio.txt", "rtl_phy.txt", "ethtool.txt", "bundle_c2.json",
           "ping_1000.txt", "eee.txt", "eri_1e0.txt", "phy_rom_vs_ram.txt",
           "vlan5_from_test_pc.txt"],
    "c3": ["ping_1000.txt", "iperf3_tcp_dut_rx.json", "iperf3_tcp_dut_tx.json",
           "iperf3_udp_dut_rx.json", "iperf3_udp_dut_tx.json", "bulk_to_dut.json",
           "bulk_from_dut.json", "dhcp_10_wire.jsonl", "ip_link_after_bench.txt",
           "bundle.json"],
    # Staged with common names and formats by the lead (link flap: RJ45
    # carrier lines only, held-session seconds as integer epochs).
    "c4": ["link_flap.jsonl", "link_flap_ping.txt", "link_flap_carrier.txt",
           "link_flap_session.txt", "cold_boots.jsonl", "cable_absent_boot.txt"],
}

# Files only one side may have (SLM-OS-specific measurements): a bundle
# without one gets a neutral placeholder instead of failing the packet.
OPTIONAL = {"irq_burst_c1.txt", "boot_timeline_c1.txt", "msi_target.txt",
            "phy_rom_vs_ram.txt", "vlan5_from_test_pc.txt",
            "cable_absent_boot.txt"}

OTHER_RC = re.compile(r"^\s*14(100000|160000|1e0000)\.pcie.*$\n?", re.M)
NON_C8_GPIO = re.compile(r"^\s*gpio-\d+\s+\((PA\.00|PL\.02)\b.*$\n?", re.M)
GPIO_NUM = re.compile(r"\bgpio-\d+\b")
USERS = re.compile(r"\s+users=\d+")


def normalise(text):
    text = "\n".join(line.rstrip() for line in text.splitlines()) + "\n"
    text = OTHER_RC.sub("", text)
    text = NON_C8_GPIO.sub("", text)
    text = GPIO_NUM.sub("gpio-N", text)
    text = USERS.sub("", text)
    return text


def main():
    comp, lin, slm, out = sys.argv[1:5]
    seed = int(sys.argv[sys.argv.index("--seed") + 1]) if "--seed" in sys.argv else None
    rng = random.Random(seed)
    tmp = out + ".stage"
    shutil.rmtree(tmp, ignore_errors=True)
    shutil.rmtree(out, ignore_errors=True)
    sides = {"linux": lin, "slmos": slm}
    for name, d in sides.items():
        dst = os.path.join(tmp, name, "raw")
        os.makedirs(dst)
        for f in FILES[comp]:
            src = os.path.join(d, f)
            if not os.path.exists(src):
                if f in OPTIONAL:
                    with open(os.path.join(dst, f), "w") as fh:
                        fh.write("(no such file in this bundle)\n")
                    continue
                sys.exit("missing %s" % src)
            with open(src, encoding="utf-8", errors="replace") as fh:
                data = fh.read()
            with open(os.path.join(dst, f), "w") as fh:
                fh.write(normalise(data))
    labels = ["A", "B"]
    rng.shuffle(labels)
    key = {"linux": labels[0], "slmos": labels[1]}
    for name, label in key.items():
        subprocess.check_call([sys.executable, os.path.join(HERE, "scrub.py"),
                               os.path.join(tmp, name), os.path.join(out, label)])
    shutil.rmtree(tmp)
    with open(os.path.join(os.path.dirname(out.rstrip("/")), "%s-key.json" % comp), "w") as fh:
        json.dump(key, fh)
    print("packet:", out)


if __name__ == "__main__":
    main()
