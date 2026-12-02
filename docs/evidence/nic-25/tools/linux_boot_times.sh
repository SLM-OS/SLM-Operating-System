#!/bin/sh
# One cold-boot sample for the Linux reference (#25). Runs on jetson-nano-2
# after a labctl power cycle. Prints one JSON line with kernel-relative times
# (seconds since kernel start, from dmesg) for:
#   pcie_c8_link_up   - "140a0000.pcie: Link up" (PCIe L0)
#   eth_link_up       - "r8168: enP8p1s0: link up" (L4T ships Realtek r8168, not r8169)
#   dhcp_bound        - NetworkManager dhcp4 bound for enP8p1s0, converted to
#                       kernel-relative via the monotonic clock
IF=${IF:-enP8p1s0}
pcie=$(dmesg | grep -m1 '140a0000.pcie: Link up' | sed -E 's/^\[ *([0-9.]+)\].*/\1/')
eth=$(dmesg | grep -m1 -E "r816[89].*$IF: [Ll]ink (is )?[Uu]p" | sed -E 's/^\[ *([0-9.]+)\].*/\1/')
speed=$(ethtool "$IF" 2>/dev/null | sed -n "s/^\tSpeed: //p")
# journalctl -o short-monotonic gives kernel-relative seconds.
dhcp=$(journalctl -b -o short-monotonic -u NetworkManager 2>/dev/null \
       | grep -m1 -E "dhcp4 \($IF\): state changed (new lease|bound)" \
       | sed -E 's/^\[ *([0-9.]+)\].*/\1/')
printf '{"pcie_c8_link_up_s": %s, "eth_link_up_s": %s, "dhcp_bound_s": %s, "speed": "%s"}\n' \
  "${pcie:-null}" "${eth:-null}" "${dhcp:-null}" "${speed:-unknown}"
