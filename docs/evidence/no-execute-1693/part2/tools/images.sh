#!/bin/bash
# images of SERIES-PART2.md: O (main), N, T1, T2 (head) per board
S=<scratch>; O=$S/ev/1693/p2; LIB=scripts/cuda/operator_library; SRC=$S/wt/series3-o/$LIB
HEAD=483afc296e1e5ef37b1a5e728c4ceb441cf5858c; MAIN=a595a9832
die() { echo "STOP: $*" | tee -a $O/state; exit 1; }
rm -f $O/state $O/IMAGES.txt
for x in "p2-main $MAIN" "p2-head $HEAD"; do set -- $x; W=$S/wt/$1; [ -e $W ] && die "$W exists"
  git -C $S/wt/1693b worktree add -q --detach $W $2 || die worktree
  for f in $(git -C $W ls-files $LIB); do cmp -s $W/$f $S/wt/series3-o/$f || die "$1: $f differs from the sources of the .sass files"; done
  cp $SRC/*.sass $W/$LIB/ && touch $W/$LIB/.built; done
T1=test_code_and_constants_are_mapped_read_only,test_code_and_constants_range_check,test_memory_permissions_on_every_cpu,test_shell_cmd_poke_refuses_code_and_constants,test_shell_cmd_poke_writes_data_in_every_view,test_image_edge_pages_translate,test_l1_block_mapping_detection,test_kernel_pte_global,test_user_pages_not_executable_by_kernel,test_el0_fault_ends_only_the_program,test_remap_requires_invalidation,test_remap_with_full_flush,test_remap_with_range_invalidation,test_sequential_remaps,test_rapid_remap_stress,test_public_remap_invalidates_tlb
T2=test_shell_run_starts_program_in_user_mode,test_el0_loop_shares_its_cpu,test_el0_loop_can_be_killed,test_el0_loop_killed_while_queued,test_el0_registers_kept_when_preempted
for x in "JETSON_ORIN_NANO jet" "RASPI5 pi5"; do set -- $x
  for k in O N T1 T2; do while [ -e $S/PAUSE ]; do sleep 10; done
    W=$S/wt/p2-head; [ $k = O ] && W=$S/wt/p2-main
    case $k in O|N) d=build/N-$2; t="kernel KERNEL_BUILD_DIR=$d";; T1) d=build/T1-$2; t="kernel-test KERNEL_TEST_BUILD_DIR=$d TEST_FILTER=$T1 TEST_REPEAT=10";; T2) d=build/T2-$2; t="kernel-test KERNEL_TEST_BUILD_DIR=$d TEST_FILTER=$T2 TEST_REPEAT=10";; esac
    (cd $W && bash -lc "make -j3 PLATFORM=$1 $t") > $O/build-$k-$2.log 2>&1 || die "$k $2 build"
    l=$(stat -c %s $W/$d/operator_library.bin); [ "$l" = 529920 ] || die "$k $2: operator library $l"
    (cd $W && bash -lc "python3 scripts/check-el0-preempt-hook.py --require $d/slmos.elf") > $O/hook-$k-$2.log 2>&1 || die "$k $2 hook"
    echo "$k $2 $(git -C $W rev-parse --short=9 HEAD) $(sha256sum $W/$d/slmos.bin | cut -c1-64) $(stat -c %s $W/$d/slmos.bin) $W/$d" | tee -a $O/IMAGES.txt
  done; done; echo done >> $O/state
