#!/bin/bash
#
# test-check-nic25-wiring.sh - Host-only test for scripts/check-nic25-wiring.py.
set -euo pipefail

CHECK="$(cd "$(dirname "$0")/.." && pwd)/check-nic25-wiring.py"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
fails=0

run() {  # run <name> <exit> <pattern or "-">; uses $WORK/efi.c and $WORK/tcp.c
    local name="$1" want="$2" pattern="$3" got=0 output
    output="$(python3 "$CHECK" --efi "$WORK/efi.c" --tcp "$WORK/tcp.c" 2>&1)" || got=$?
    if [[ "$got" != "$want" ]]; then
        echo "FAIL: $name: exit $got, wanted $want"; echo "$output"
        fails=$((fails + 1))
    elif [[ "$pattern" != "-" ]] && ! grep -qE "$pattern" <<<"$output"; then
        echo "FAIL: $name: no match for '$pattern'"; echo "$output"
        fails=$((fails + 1))
    else
        echo "PASS: $name"
    fi
}

GOOD_EFI='
void *efi_stub_entry(efi_handle_t handle, efi_system_table_t *sys_table,
                     void *load_base)
{
    uint32_t prereloc = SLMOS_PRERELOC_DECISION_NONE;
    if (efi_prereloc_allowed(map, map_size, desc_size, link_base, image_size, sp, m)) {
        prereloc = SLMOS_PRERELOC_DECISION_STUB;
    }
    status = efi_exit_boot(handle, bs, map, buf_size, &final_map_size,
                           &final_desc_size);
    prereloc = efi_prereloc_final(prereloc, map, final_map_size,
                                  final_desc_size, link_base, image_size,
                                  sp, EFI_PRERELOC_SP_MARGIN);
    slmos_efi_prereloc_decision = prereloc;
    if (prereloc == SLMOS_PRERELOC_DECISION_STUB) {
        efi_prerelocate(dst, src, file_len, bss_off, bss_len);
    }
    return 0;
}
'

GOOD_TCP='
static err_t tcp_process(struct tcp_pcb *pcb);
static u8_t tcp_paws_drop;

static err_t
tcp_process(struct tcp_pcb *pcb)
{
  tcp_parseopt(pcb);

  if (tcp_paws_drop) {
    tcp_ack_now(pcb);
    return ERR_OK;
  }

  if (flags & TCP_SYN) {
    return ERR_OK;
  }
  return ERR_OK;
}

static void
tcp_parseopt(struct tcp_pcb *pcb)
{
  tcp_paws_drop = 0;
  if (flags & TCP_SYN) {
    pcb->ts_recent = lwip_ntohl(tsval);
  } else if ((pcb->flags & TF_TIMESTAMP) &&
             slm_tcp_paws_reject(lwip_ntohl(tsval), pcb->ts_recent,
                                 sys_now(), pcb->ts_recent_ms)) {
    tcp_paws_drop = 1;
  } else if (TCP_SEQ_BETWEEN(pcb->ts_lastacksent, seqno, seqno + tcplen)) {
    pcb->ts_recent = lwip_ntohl(tsval);
  }
}
'

setup() { printf '%s\n' "$1" > "$WORK/efi.c"; printf '%s\n' "$2" > "$WORK/tcp.c"; }

setup "$GOOD_EFI" "$GOOD_TCP"
run "good wiring passes" 0 -

setup "${GOOD_EFI/prereloc = efi_prereloc_final(/(void)efi_prereloc_final(}" "$GOOD_TCP"
run "re-check result dropped fails" 1 "no .prereloc = efi_prereloc_final"

setup "$GOOD_EFI" "$GOOD_TCP"
sed -i '/^    prereloc = efi_prereloc_final(/,/EFI_PRERELOC_SP_MARGIN);$/d' "$WORK/efi.c"
run "re-check removed fails" 1 "no .prereloc = efi_prereloc_final"

setup "$GOOD_EFI" "$GOOD_TCP"
sed -i 's|^    status = efi_exit_boot(handle|    prereloc = efi_prereloc_final(prereloc, map, s, d, l, i, sp, m);\n    status = efi_exit_boot(handle|' "$WORK/efi.c"
sed -i '/^    prereloc = efi_prereloc_final(prereloc, map, final_map_size,/,/EFI_PRERELOC_SP_MARGIN);$/d' "$WORK/efi.c"
run "re-check before EBS fails" 1 "after efi_exit_boot"

setup "$GOOD_EFI" "$GOOD_TCP"
sed -i 's|^    status = efi_exit_boot(handle|    slmos_efi_prereloc_decision = prereloc;\n    if (prereloc == SLMOS_PRERELOC_DECISION_STUB) {\n        efi_prerelocate(dst, src, file_len, bss_off, bss_len);\n    }\n    status = efi_exit_boot(handle|' "$WORK/efi.c"
sed -i '0,/^    slmos_efi_prereloc_decision = prereloc;$/!{/^    slmos_efi_prereloc_decision = prereloc;$/d}' "$WORK/efi.c"
run "copy before the re-check fails" 1 "after efi_exit_boot|before the efi_prereloc_final"

setup "$GOOD_EFI" "${GOOD_TCP/  if (tcp_paws_drop) \{/  if (0) \{}"
run "PAWS drop not tested in tcp_process fails" 1 "no .if \\(tcp_paws_drop\\)"

setup "$GOOD_EFI" "${GOOD_TCP/    tcp_ack_now(pcb);/}"
run "PAWS drop without the ACK fails" 1 "tcp_ack_now"

setup "$GOOD_EFI" "${GOOD_TCP/    tcp_paws_drop = 1;/    ;}"
run "PAWS reject branch not setting the flag fails" 1 "does not set"

setup "$GOOD_EFI" "${GOOD_TCP/  tcp_paws_drop = 0;/}"
run "flag never cleared fails" 1 "does not clear"

setup "$GOOD_EFI" "$GOOD_TCP"
sed -i '/^  if (tcp_paws_drop) {$/,/^  }$/d' "$WORK/tcp.c"
sed -i 's|^  if (flags \& TCP_SYN) {$|  if (flags \& TCP_SYN) {\n    if (tcp_paws_drop) {\n      tcp_ack_now(pcb);\n      return ERR_OK;\n    }|' "$WORK/tcp.c"
run "PAWS test inside the SYN branch fails" 1 "SYN handling"

setup "$GOOD_EFI" "$GOOD_TCP"
sed -i 's|^  if (flags \& TCP_SYN) {$|  if (pcb->flags \& TF_SYN_SEEN) {|' "$WORK/tcp.c"
run "missing SYN anchor fails" 1 "anchor this check orders"

if [[ "$fails" -ne 0 ]]; then
    echo "test-check-nic25-wiring: $fails failure(s)"
    exit 1
fi
echo "test-check-nic25-wiring: all passed"
