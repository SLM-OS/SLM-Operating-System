# #1262 closing check, jetson-nano-2: plan (written before boot 1)

Image: test kernel, main a778b4af0, PLATFORM=JETSON_ORIN_NANO SWO_DIAG=ON
TEST_FILTER=test_wake_during_switch_out TEST_REPEAT=200 (IMAGE.txt has the sha256).
Defaults otherwise (WORK_STEALING=ON, JETSON_HW_TICK=ON, LOCKDEP=ON for a test kernel).
Boots: 20 cold (power_off, at least 45 s, power_on), one at a time, one full console capture each.

A boot PASSES with all of:
- 200 of 200 iterations [PASS], 0 [FAIL], and 200 "swo wake:" lines
- 6 CPUs online ("cpus=6" on every "swo wake:" line)
- no NOT-FINISHED, no "swo: left", no [S4-slot] record, no "slot records="
- bad_gen=0 and two_cpus=0 on every line
- no panic, page fault, EL3 exception or LOCKDEP report
- no [ERROR] line that is not on the deploy skill's known list
- console sha a778b4af0

A boot FAILS on any NOT-FINISHED, failed iteration, hang or line above that is missing for a
kernel reason. Then: stop at that boot, keep the dump, leave the board on, report at once.
NOT VALID: the capture was lost or cut by our tooling. Not a pass; said so, and one boot added.

Near misses, recorded per boot, not failures: "slow finish" lines (unfinished 10 ms after the
stop), "swo-diag prelude" reports (a prelude or rq-lock wait over 1 ms), slowest iteration.
The original failing iteration took 2414432 us against 311 to 338 ms for the others.
