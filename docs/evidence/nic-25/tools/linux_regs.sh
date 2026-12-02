#!/bin/sh
# Register and state capture for the Linux reference side of the #25 bundle.
# Runs ON jetson-nano-2 under stock Jetson Linux (root). Read-only.
# Output: one file per section in $1 (default ./raw), lines "NAME ADDR VALUE".
# Only offsets the Linux driver itself defines are read: an unbacked Tegra
# offset can SError into EL3 and stop the board.
set -u
OUT=${1:-./raw}
IF=${IF:-enP8p1s0}
RC=0008:00:00.0
EP=0008:01:00.0
mkdir -p "$OUT"
rd() { printf '%-36s 0x%08x %s\n' "$1" "$2" "$(busybox devmem "$2" 32)"; }

# --- APPL (pcie@140a0000 "appl"), offsets from pcie-tegra194.c ---
APPL=0x140a0000
{
for kv in PINMUX:0x000 CTRL:0x004 INTR_EN_L0_0:0x008 INTR_STATUS_L0:0x00C \
          INTR_EN_L1_0_0:0x01C INTR_STATUS_L1_0_0:0x020 INTR_STATUS_L1_1:0x02C \
          INTR_STATUS_L1_2:0x030 INTR_STATUS_L1_3:0x034 INTR_STATUS_L1_6:0x03C \
          INTR_STATUS_L1_7:0x040 INTR_EN_L1_8_0:0x044 INTR_STATUS_L1_8_0:0x04C \
          INTR_STATUS_L1_9:0x054 INTR_STATUS_L1_10:0x058 INTR_STATUS_L1_11:0x064 \
          INTR_STATUS_L1_13:0x074 INTR_STATUS_L1_14:0x078 INTR_STATUS_L1_15:0x07C \
          INTR_STATUS_L1_17:0x088 INTR_EN_L1_18:0x090 INTR_STATUS_L1_18:0x094 \
          MSI_CTRL_1:0x0AC MSI_CTRL_2:0x0B0 LEGACY_INTX:0x0B8 LTR_MSG_1:0x0C4 \
          LTR_MSG_2:0x0C8 LINK_STATUS:0x0CC DEBUG:0x0D0 RADM_STATUS:0x0E4 \
          DM_TYPE:0x100 CFG_BASE_ADDR:0x104 CFG_IATU_DMA_BASE_ADDR:0x108 \
          CFG_MISC:0x110 CFG_SLCG_OVERRIDE:0x114 CAR_RESET_OVRD:0x12C; do
  rd "APPL_${kv%%:*}" $((APPL + ${kv#*:}))
done
} > "$OUT/appl.txt"

# --- DBI: type-1 header 0x00-0xFF, PCIe cap, port logic link regs, MSI ctrl ---
DBI=0x2a080000
{
o=0; while [ $o -lt 256 ]; do rd "DBI_HDR_$(printf %03X $o)" $((DBI + o)); o=$((o + 4)); done
o=$((0x70)); while [ $o -lt $((0x70 + 0x3C)) ]; do rd "DBI_PCIECAP_$(printf %03X $o)" $((DBI + o)); o=$((o + 4)); done
for kv in PORT_AFR:0x70C PORT_LINK_CONTROL:0x710 PORT_DEBUG0:0x728 PORT_DEBUG1:0x72C \
          GEN2_CTRL:0x80C MSI_ADDR_LO:0x820 MSI_ADDR_HI:0x824 MSI_INTR0_ENABLE:0x828 \
          MSI_INTR0_MASK:0x82C MSI_INTR0_STATUS:0x830 GEN3_RELATED:0x890 \
          GEN3_EQ_CONTROL:0x8A8 MISC_CONTROL_1:0x8BC IATU_VIEWPORT:0x900 \
          AMBA_ERROR_RESPONSE:0x8D0 DLF_CAP:0x2F8; do
  rd "DBI_${kv%%:*}" $((DBI + ${kv#*:}))
done
} > "$OUT/dbi.txt"

# --- iATU (unrolled, "atu_dma"): 8 outbound + 2 inbound regions ---
ATU=0x2a040000
{
for dir in OB:0x000 IB:0x100; do
  n=8; [ "${dir%%:*}" = IB ] && n=2
  i=0; while [ $i -lt $n ]; do
    base=$((ATU + i * 0x200 + ${dir#*:}))
    for kv in CTRL1:0x00 CTRL2:0x04 LBAR:0x08 UBAR:0x0C LIMIT:0x10 LTAR:0x14 UTAR:0x18 ULIMIT:0x20; do
      rd "IATU_${dir%%:*}${i}_${kv%%:*}" $((base + ${kv#*:}))
    done
    i=$((i + 1))
  done
done
} > "$OUT/iatu.txt"

# --- PCI config + link state ---
lspci -vvv -s $RC > "$OUT/lspci_rc.txt" 2>&1
lspci -vvv -s $EP > "$OUT/lspci_ep.txt" 2>&1
lspci -xxxx -s $RC > "$OUT/cfg_rc.hex" 2>&1
lspci -xxxx -s $EP > "$OUT/cfg_ep.hex" 2>&1

# --- RTL8168 MMIO (BAR2, 256 B) via r8169 get_regs, plus PHY regs over MII ---
ethtool -d $IF raw on > "$OUT/rtl_mmio.bin" 2>/dev/null
python3 - "$IF" "$OUT/rtl_mmio.bin" > "$OUT/rtl_mmio.txt" <<'EOF'
import sys
names = {0x00:"MAC0",0x04:"MAC4",0x08:"MAR0",0x0C:"MAR4",0x20:"TxDescStartAddrLow",
 0x24:"TxDescStartAddrHigh",0x34:"ChipCmd_area",0x38:"TxPoll_area",0x3C:"IntrMask_IntrStatus",
 0x40:"TxConfig",0x44:"RxConfig",0x50:"Cfg9346_Config0_1_2",0x54:"Config3_4_5",
 0x58:"TimeInt0",0x60:"PHYAR",0x6C:"PHYstatus",0xD8:"RxMaxSize_area",0xE0:"CPlusCmd_IntrMitigate",
 0xE4:"RxDescAddrLow",0xE8:"RxDescAddrHigh",0xEC:"MaxTxPacketSize"}
b = open(sys.argv[2],"rb").read()
for o in range(0, min(len(b),256), 4):
    v = int.from_bytes(b[o:o+4],"little")
    print("%-36s 0x%08x 0x%08X" % ("RTL_"+names.get(o,"%02X"%o), o, v))
EOF
python3 - "$IF" > "$OUT/rtl_phy.txt" <<'EOF'
import fcntl, socket, struct, sys
SIOCGMIIPHY, SIOCGMIIREG = 0x8947, 0x8948
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
ifr = bytearray(struct.pack("16sHHHH", sys.argv[1].encode(), 0, 0, 0, 0) + b"\0"*8)
fcntl.ioctl(s, SIOCGMIIPHY, ifr)
phy = struct.unpack_from("H", ifr, 16)[0]
for reg in range(32):
    struct.pack_into("HHH", ifr, 16, phy, reg, 0)
    fcntl.ioctl(s, SIOCGMIIREG, ifr)
    print("PHY_REG%02d %d 0x%04X" % (reg, reg, struct.unpack_from("H", ifr, 22)[0]))
EOF

# --- Device tree supplies and regulator state ---
N=/proc/device-tree/bus@0/pcie@140a0000
{
for p in vddio-pex-ctl-supply vpcie3v3-supply vpcie12v-supply num-lanes max-link-speed linux,pci-domain; do
  printf '%s: ' $p; [ -e $N/$p ] && od -An -tx4 --endian=big $N/$p | tr -s ' ' || echo absent
done
for r in regulator-vdd-1v8-ao regulator-vdd-3v3-pcie; do
  D=/proc/device-tree/$r; echo "== $r"
  for p in compatible regulator-name regulator-min-microvolt regulator-max-microvolt gpio regulator-always-on regulator-boot-on enable-active-high startup-delay-us; do
    [ -e $D/$p ] || continue
    case $p in compatible|regulator-name) printf '%s: %s\n' $p "$(tr '\0' ' ' < $D/$p)";;
      *) printf '%s: %s\n' $p "$(od -An -tx4 --endian=big $D/$p | tr -s ' ')";; esac
  done
done
echo "== /sys/class/regulator"
for d in /sys/class/regulator/regulator.*; do
  n=$(cat $d/name 2>/dev/null)
  case "$n" in *PCIE*|*pcie*|*1V8_AO*|*1v8-ao*|*vdd-1v8-ao*) echo "$n state=$(cat $d/state 2>/dev/null) uV=$(cat $d/microvolts 2>/dev/null) users=$(cat $d/num_users 2>/dev/null)";; esac
done
grep -iE 'pcie|pex' /sys/kernel/debug/regulator/regulator_summary 2>/dev/null
grep -iE 'pcie|pex|3v3' /sys/kernel/debug/gpio 2>/dev/null
} > "$OUT/dt_supplies.txt"

# --- Link/driver state ---
{ ethtool $IF; echo; ethtool -i $IF; echo; ethtool -c $IF; echo; ethtool -g $IF; echo; ethtool -k $IF | grep -E ': on'; } > "$OUT/ethtool.txt" 2>&1
ip -s -s link show $IF > "$OUT/ip_link.txt"
dmesg | grep -iE 'r8169|140a0000|enP8p1s0' > "$OUT/dmesg_nic.txt"
grep -E 'enP8|r8169|140a0000|msi' /proc/interrupts > "$OUT/interrupts.txt"
echo "capture done: $OUT"
