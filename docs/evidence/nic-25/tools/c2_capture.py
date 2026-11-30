#!/usr/bin/env python3
"""c2_capture.py - #25 C2 (RTL8168 driver) evidence: split + bundle.

  c2_capture.py split <serial.log> <out_dir>
      Cut the `rtl dump` output (between the "=== rtl:<name> ===" markers)
      out of a serial capture and write <out_dir>/raw/rtl_mmio.txt,
      rtl_phy.txt, rtl_mmd.txt and ethtool.txt in the line formats of
      linux_regs.sh (rtl_mmio.txt, rtl_phy.txt) and `ethtool <if>; -i;
      -c; -g; -k | grep ': on'` (ethtool.txt). The status and stats
      sections go to <out_dir>/raw/rtl_status.txt and rtl_stats.txt.

  c2_capture.py bundle <raw_dir> <bundle.json> [--note=<axis>=<text> ...]
      Derive the C2 axes from the raw files alone, so the same command
      builds the Linux reference's numbers from linux-reference/raw/ and
      the SLM-OS numbers from slmos/c2/raw/.

Axes: chip_version, mac_address, link_speed, link_duplex, autoneg,
rx_config, tx_config, cplus_cmd, intr_mask, intr_mitigation,
rx_ring_size, tx_ring_size, rx_checksum_offload, tx_checksum_offload,
scatter_gather, tcp_segmentation_offload, tx_vlan_offload; one-line
notes per axis (--note=axis=text) go under "notes".
"""
import json
import os
import re
import sys

SECTIONS = {"mmio": "rtl_mmio.txt", "phy": "rtl_phy.txt", "mmd": "rtl_mmd.txt",
            "eee": "eee.txt", "eri": "eri_1e0.txt", "ethtool": "ethtool.txt",
            "status": "rtl_status.txt", "stats": "rtl_stats.txt"}
MARK = re.compile(r"^=== rtl:(\w+) ===\s*$")
PROMPT = re.compile(r"^(slmos>\s*)+")


def split(log_path, out_dir):
    raw = os.path.join(out_dir, "raw")
    os.makedirs(raw, exist_ok=True)
    cur, buf = None, {}
    with open(log_path, errors="replace") as f:
        for line in f:
            line = PROMPT.sub("", line.rstrip("\r\n").replace("\r", ""))
            m = MARK.match(line)
            if m:
                cur = m.group(1) if m.group(1) in SECTIONS else None
                if cur is not None:
                    buf[cur] = []
                continue
            if cur is not None:
                buf[cur].append(line)
    missing = [s for s in ("mmio", "phy", "ethtool") if s not in buf]
    if missing:
        sys.exit("c2_capture: sections missing from %s: %s" % (log_path, ", ".join(missing)))
    for name, lines in buf.items():
        while lines and lines[-1] == "":
            lines.pop()
        with open(os.path.join(raw, SECTIONS[name]), "w") as f:
            f.write("\n".join(lines) + "\n")
    if len(buf["mmio"]) != 64 or len(buf["phy"]) != 32:
        sys.exit("c2_capture: expected 64 MMIO and 32 PHY lines, got %d and %d"
                 % (len(buf["mmio"]), len(buf["phy"])))


def read_regs(raw):
    regs = {}
    with open(os.path.join(raw, "rtl_mmio.txt")) as f:
        for line in f:
            p = line.split()
            if len(p) == 3:
                regs[int(p[1], 16)] = int(p[2], 16)
    return regs


def axis(value, unit, samples=None):
    return {"value": value, "unit": unit, "samples": samples if samples is not None else [value]}


def bundle(raw, out, notes=None):
    regs = read_regs(raw)
    eth = open(os.path.join(raw, "ethtool.txt")).read()
    tx = regs[0x40]
    m0, m4 = regs[0x00], regs[0x04]
    mac = [(m0 >> (8 * i)) & 0xFF for i in range(4)] + [m4 & 0xFF, (m4 >> 8) & 0xFF]

    def field(name):
        m = re.search(r"^\s*" + re.escape(name) + r":\s*(.*)$", eth, re.M)
        return m.group(1).strip() if m else None

    def ring(name):
        m = re.search(r"Current hardware settings:.*?^" + name + r":\s*(\S+)", eth, re.M | re.S)
        return int(m.group(1)) if m and m.group(1).isdigit() else None

    speed = field("Speed")
    speed_v = int(re.sub(r"\D", "", speed)) if speed and re.search(r"\d", speed) else None
    on = lambda key: "on" if re.search(r"^" + re.escape(key) + r": on", eth, re.M) else "off"
    b = {
        "chip_version": axis("0x%03x" % ((tx >> 20) & 0xFCF), "XID (TxConfig>>20 & 0xfcf)",
                             ["0x%08X" % tx]),
        "mac_address": axis(":".join("%02x" % x for x in mac), "MAC0/MAC4"),
        "link_speed": axis(speed_v, "Mb/s"),
        "link_duplex": axis(field("Duplex"), "ethtool"),
        "autoneg": axis(field("Auto-negotiation"), "ethtool"),
        "rx_config": axis("0x%08X" % regs[0x44], "RxConfig (0x44)"),
        "tx_config": axis("0x%08X" % tx, "TxConfig (0x40)"),
        "cplus_cmd": axis("0x%04X" % (regs[0xE0] & 0xFFFF), "CPlusCmd (0xE0)"),
        "intr_mask": axis("0x%04X" % (regs[0x3C] & 0xFFFF), "IntrMask (0x3C)"),
        "intr_mitigation": axis("0x%04X" % (regs[0xE0] >> 16), "IntrMitigate (0xE2)"),
        "rx_ring_size": axis(ring("RX"), "descriptors"),
        "tx_ring_size": axis(ring("TX"), "descriptors"),
        "rx_checksum_offload": axis(on("rx-checksumming"), "ethtool -k"),
        "tx_checksum_offload": axis(on("tx-checksumming"), "ethtool -k"),
        "scatter_gather": axis(on("scatter-gather"), "ethtool -k"),
        "tcp_segmentation_offload": axis(on("tcp-segmentation-offload"), "ethtool -k"),
        "tx_vlan_offload": axis(on("tx-vlan-offload"), "ethtool -k"),
    }
    if notes:
        b["notes"] = dict(notes)
    with open(out, "w") as f:
        json.dump(b, f, indent=1, sort_keys=True)
        f.write("\n")


def main(argv):
    if len(argv) == 3 and argv[0] == "split":
        split(argv[1], argv[2])
    elif len(argv) >= 3 and argv[0] == "bundle":
        notes = [a[len("--note="):].split("=", 1) for a in argv[3:] if a.startswith("--note=")]
        bundle(argv[1], argv[2], notes)
    else:
        sys.exit(__doc__)


if __name__ == "__main__":
    main(sys.argv[1:])
