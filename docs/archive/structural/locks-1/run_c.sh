#!/bin/bash
# Re-run the C side of the L6 lock-section analysis.
#
# usage: run_c.sh <source tree> <work dir> <call-graph dir>
#
#   <source tree>     checkout at the audited revision (the tools are read
#                     from its docs/archive/structural/locks-1/)
#   <work dir>        holds export_locks.txt (rust_export_locks.py output)
#                     and receives every output file
#   <call-graph dir>  one subdirectory per build (jetson pi5 qemu x86
#                     qemu-sshd), each holding that build's -fcallgraph-info
#                     .ci files (a build directory or a copy of its .ci files)
set -u
if [ $# -ne 3 ]; then sed -n 2,13p "$0"; exit 2; fi
TREE=$(cd "$1" && pwd) || exit 1
W=$(cd "$2" && pwd) || exit 1
C=$(cd "$3" && pwd) || exit 1
T=$TREE/docs/archive/structural/locks-1
BUILDS="jetson pi5 qemu x86 qemu-sshd"
cd "$TREE" || exit 1
python3 $T/sections.py . '\bspin_lock_irqsave\(' 'spin_unlock_irqrestore\(' > $W/g1s2.txt || exit 1
python3 $T/sections.py . '\bspin_lock\(' 'spin_unlock\(' > $W/g2s2.txt || exit 1
cat $W/g1s2.txt $W/g2s2.txt > $W/c_sections2.txt
for b in $BUILDS; do
  python3 $T/c_analysis.py . $W/export_locks.txt sections $W/c_sections2.txt $C/$b > $W/sr2-$b.txt || echo "FAIL sections $b"
  python3 $T/c_analysis.py . $W/export_locks.txt isr - $C/$b > $W/isr2-$b.txt || echo "FAIL isr $b"
  python3 $T/dispatch_callers.py . $W/export_locks.txt $C/$b > $W/dispatch-$b.txt || echo "FAIL dispatch $b"
done
python3 $T/sec_summary.py $(for b in $BUILDS; do echo $W/sr2-$b.txt; done) > $W/secsum.txt
python3 $T/c_contexts.py . $W/export_locks.txt $W/c_sections2.txt $(for b in $BUILDS; do echo $C/$b; done) > $W/c_ctx2.txt || echo "FAIL ctx"
echo done
