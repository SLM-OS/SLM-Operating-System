#!/usr/bin/env python3
"""decode_cfg.py - normalized summary of a PCI config space dump (#25).

Input: an `lspci -xxxx` style hex file (optional header line, then
"OFF: b0 b1 ... b15" rows, up to 4096 bytes). Works on either OS's dump;
it reads only the bytes, never the header text.

Output: one "key: value" line per field, in a fixed order, so two dumps
can be compared with diff:
  vendor/device, revision, class, header type, command/status bits,
  BARs (decoded type/prefetch/address; sizes are not in a dump),
  bridge bus numbers and windows (type 1), interrupt pin/line,
  capability list, PCIe cap (type, DevCtl MPS/MRRS, LnkCap/LnkSta
  speed+width, LnkCtl ASPM/CCC, DevCtl2 LTR, LnkCtl2 target speed),
  MSI (enable, 64-bit, multiple message capable/enabled, address, data),
  MSI-X (enable, function mask, table size, table/PBA BIR+offset),
  PM state, extended capability list.

Usage: decode_cfg.py <cfg.hex>
"""
import re
import sys

SPEEDS = {1: "2.5GT/s", 2: "5GT/s", 3: "8GT/s", 4: "16GT/s", 5: "32GT/s"}
CAP_NAMES = {0x01: "PM", 0x05: "MSI", 0x10: "PCIe", 0x11: "MSI-X", 0x03: "VPD",
             0x09: "Vendor", 0x0D: "SSVID"}
EXT_NAMES = {0x0001: "AER", 0x0002: "VC", 0x0003: "DSN", 0x000B: "Vendor",
             0x0010: "SR-IOV", 0x0018: "LTR", 0x0019: "SecPCIe", 0x001E: "L1SS",
             0x0025: "DLF", 0x0026: "PL16GT", 0x0027: "LaneMargin", 0x000D: "ACS",
             0x0015: "ResizableBAR", 0x001F: "PTM"}
PORT_TYPES = {0: "Endpoint", 1: "Legacy Endpoint", 4: "Root Port", 5: "Upstream Port",
              6: "Downstream Port", 7: "PCIe-PCI bridge", 9: "RC Integrated EP"}


def load(path):
    data = bytearray(4096)
    seen = 0
    rx = re.compile(r"^\s*([0-9a-fA-F]+):((?:\s+[0-9a-fA-F]{2}){1,16})\s*$")
    with open(path, encoding="utf-8", errors="replace") as f:
        for line in f:
            m = rx.match(line)
            if not m:
                continue
            off = int(m.group(1), 16)
            for i, b in enumerate(m.group(2).split()):
                if off + i < 4096:
                    data[off + i] = int(b, 16)
                    seen = max(seen, off + i + 1)
    return data, seen


def u8(d, o):
    return d[o]


def u16(d, o):
    return d[o] | d[o + 1] << 8


def u32(d, o):
    return u16(d, o) | u16(d, o + 2) << 16


def onoff(v):
    return "+" if v else "-"


def caps(d):
    out, pos, guard = [], u8(d, 0x34) & 0xFC, 0
    if not (u16(d, 0x06) & 0x10):
        return out
    while 0x40 <= pos < 0x100 and guard < 48:
        out.append((pos, u8(d, pos)))
        pos = u8(d, pos + 1) & 0xFC
        guard += 1
    return out


def ext_caps(d, seen):
    out, pos, guard = [], 0x100, 0
    while 0x100 <= pos < min(seen, 0x1000) and guard < 128:
        hdr = u32(d, pos)
        if hdr in (0, 0xFFFFFFFF):
            break
        out.append((pos, hdr & 0xFFFF, (hdr >> 16) & 0xF))
        pos = (hdr >> 20) & 0xFFC
        guard += 1
    return out


def main(argv):
    if len(argv) != 2:
        print(__doc__.strip().splitlines()[-1], file=sys.stderr)
        return 2
    d, seen = load(argv[1])
    p = []
    vid, did = u16(d, 0), u16(d, 2)
    p.append(f"id: {vid:04x}:{did:04x}")
    p.append(f"revision: {u8(d, 8):02x}")
    p.append(f"class: {u8(d, 0x0B):02x}{u8(d, 0x0A):02x}{u8(d, 0x09):02x}")
    ht = u8(d, 0x0E) & 0x7F
    p.append(f"header_type: {ht}")
    cmd, sta = u16(d, 4), u16(d, 6)
    p.append("command: 0x%04x I/O%s Mem%s BusMaster%s SERR%s DisINTx%s" % (
        cmd, onoff(cmd & 1), onoff(cmd & 2), onoff(cmd & 4), onoff(cmd & 0x100),
        onoff(cmd & 0x400)))
    p.append("status: 0x%04x Cap%s INTx%s" % (sta, onoff(sta & 0x10), onoff(sta & 0x08)))
    p.append(f"cache_line: {u8(d, 0x0C)}")

    nbars = 6 if ht == 0 else 2
    b = 0
    while b < nbars:
        v = u32(d, 0x10 + 4 * b)
        if v & 1:
            p.append(f"bar{b}: io 0x{v & ~3 & 0xFFFFFFFF:x}")
            b += 1
            continue
        typ = (v >> 1) & 3
        pref = "prefetchable" if v & 8 else "non-prefetchable"
        if typ == 2 and b + 1 < nbars:
            addr = (v & ~0xF) | (u32(d, 0x14 + 4 * b) << 32)
            p.append(f"bar{b}: mem64 {pref} 0x{addr:x}")
            p.append(f"bar{b + 1}: (upper half of bar{b})")
            b += 2
            continue
        p.append(f"bar{b}: mem32 {pref} 0x{v & ~0xF & 0xFFFFFFFF:x}")
        b += 1

    if ht == 1:
        p.append(f"bus: primary={u8(d, 0x18):02x} secondary={u8(d, 0x19):02x} "
                 f"subordinate={u8(d, 0x1A):02x}")
        iob, iol = u8(d, 0x1C), u8(d, 0x1D)
        io_base = ((iob & 0xF0) << 8) | (u16(d, 0x30) << 16 if iob & 1 else 0)
        io_lim = ((iol & 0xF0) << 8) | 0xFFF | (u16(d, 0x32) << 16 if iol & 1 else 0)
        p.append(f"io_window: 0x{io_base:x}-0x{io_lim:x}" if io_base <= io_lim
                 else "io_window: disabled")
        mb, ml = u16(d, 0x20), u16(d, 0x22)
        mem_base, mem_lim = (mb & 0xFFF0) << 16, ((ml & 0xFFF0) << 16) | 0xFFFFF
        p.append(f"mem_window: 0x{mem_base:x}-0x{mem_lim:x}" if mem_base <= mem_lim
                 else "mem_window: disabled")
        pb, pl = u16(d, 0x24), u16(d, 0x26)
        pbase = ((pb & 0xFFF0) << 16) | (u32(d, 0x28) << 32 if pb & 1 else 0)
        plim = ((pl & 0xFFF0) << 16) | 0xFFFFF | (u32(d, 0x2C) << 32 if pl & 1 else 0)
        p.append(f"pref_window: 0x{pbase:x}-0x{plim:x}" if pbase <= plim
                 else "pref_window: disabled")
        p.append(f"bridge_control: 0x{u16(d, 0x3E):04x}")

    pin = u8(d, 0x3D)
    p.append(f"interrupt_pin: {'INT' + 'ABCD'[pin - 1] if 1 <= pin <= 4 else 'none'}")
    p.append(f"interrupt_line: {u8(d, 0x3C)}")

    cl = caps(d)
    p.append("capabilities: " + (" ".join(f"[{o:02x}]{CAP_NAMES.get(i, hex(i))}"
                                          for o, i in cl) or "none"))
    for pos, cid in cl:
        if cid == 0x01:
            pmcsr = u16(d, pos + 4)
            p.append(f"pm_state: D{pmcsr & 3}")
        elif cid == 0x05:
            ctl = u16(d, pos + 2)
            is64 = bool(ctl & 0x80)
            addr = u32(d, pos + 4) | ((u32(d, pos + 8) << 32) if is64 else 0)
            data = u16(d, pos + (12 if is64 else 8))
            p.append("msi: Enable%s 64bit%s Maskable%s Count=%d/%d addr=0x%x data=0x%04x" % (
                onoff(ctl & 1), onoff(is64), onoff(ctl & 0x100),
                1 << ((ctl >> 4) & 7), 1 << ((ctl >> 1) & 7), addr, data))
        elif cid == 0x11:
            ctl = u16(d, pos + 2)
            tbl, pba = u32(d, pos + 4), u32(d, pos + 8)
            p.append("msix: Enable%s Masked%s Count=%d table=BAR%d+0x%x pba=BAR%d+0x%x" % (
                onoff(ctl & 0x8000), onoff(ctl & 0x4000), (ctl & 0x7FF) + 1,
                tbl & 7, tbl & ~7, pba & 7, pba & ~7))
        elif cid == 0x10:
            ecap = u16(d, pos + 2)
            p.append(f"pcie_type: {PORT_TYPES.get((ecap >> 4) & 0xF, (ecap >> 4) & 0xF)}")
            devctl = u16(d, pos + 8)
            p.append("devctl: MPS=%d MRRS=%d RlxdOrd%s NoSnoop%s ErrReport=%x" % (
                128 << ((devctl >> 5) & 7), 128 << ((devctl >> 12) & 7),
                onoff(devctl & 0x10), onoff(devctl & 0x800), devctl & 0xF))
            lnkcap = u32(d, pos + 0x0C)
            p.append("lnkcap: Speed %s Width x%d ASPM=%d" % (
                SPEEDS.get(lnkcap & 0xF, lnkcap & 0xF), (lnkcap >> 4) & 0x3F,
                (lnkcap >> 10) & 3))
            lnkctl, lnksta = u16(d, pos + 0x10), u16(d, pos + 0x12)
            p.append("lnkctl: ASPM=%d CommClk%s LBMIE%s" % (
                lnkctl & 3, onoff(lnkctl & 0x40), onoff(lnkctl & 0x400)))
            p.append("lnksta: Speed %s Width x%d SlotClk%s DLActive%s" % (
                SPEEDS.get(lnksta & 0xF, lnksta & 0xF), (lnksta >> 4) & 0x3F,
                onoff(lnksta & 0x1000), onoff(lnksta & 0x2000)))
            if (ecap & 0xF) >= 2:
                devctl2 = u16(d, pos + 0x28)
                lnkctl2 = u16(d, pos + 0x30)
                p.append(f"devctl2: LTR{onoff(devctl2 & 0x400)}")
                p.append("lnkctl2: TargetSpeed %s" % SPEEDS.get(lnkctl2 & 0xF, lnkctl2 & 0xF))
    el = ext_caps(d, seen)
    p.append("ext_capabilities: " + (" ".join(
        f"[{o:03x}]{EXT_NAMES.get(i, hex(i))}" for o, i, _ in el) or "none"))
    print("\n".join(p))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
