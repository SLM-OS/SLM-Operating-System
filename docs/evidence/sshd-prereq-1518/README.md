# Evidence: user management on the console only (#1518), bad names, host-key read retry (#1719 item 1)

Recorded 2026-12-26 and 2026-12-27 for the pull request of branch
`fix/1518-console-only-users` (#1886). Home paths are replaced by `~` and MAC
addresses by `<mac>` (`scripts/check-evidence-scrub.py --fix`; the bare
12-digit MACs of the UEFI boot menu were replaced before the copy).

## Round 4: tests on a live system (`fix-proofs/round-4-merged/`, `gates/round-4-merged/`, `gates/round-4-final/`, `round-4/`), 2026-12-27

Review round 3 found six defects (C1 to C6), all in test code that `ktest`
can run on a board in use. Round 4 does not fix them one by one: it makes
two rules hold for every test of `kernel/tests/test_passwd.c`,
`test_sshd.c` and `test_sshd_hostkey_retry.c`, with a test for each rule
(`docs/testing.md`, "Tests on a live system").

- **Invariant A: a test never touches the operator's state.** No test of
  the three files reads, replaces or removes `/etc/passwd`, the host-key
  files or `sshd.conf`, and none uses or frees an SSH connection slot, a
  listener or a network stack it did not create.
- **Invariant B: an interrupted run leaves nothing behind.** The single-run
  guard knows its owner (task and generation); a run whose task is gone is
  taken over and its fixtures are reset before the next run starts.

**How it is done.** One SSH test fixture (`sshd_test.h`,
`sshd_test_fixture_begin/end`), owned by a task and its generation. While
it lives, `passwd.c`, `host_key.c` and `sshd_autostart.c` give the
fixture's tasks, and only them, files of the fixture's own
(`/etc/passwd.ktest`, `/etc/ssh/host_ed25519_key.ktest` with its `.pub`,
`/etc/sshd.conf.ktest`, and their `.tmp` files); every other task keeps the
real files. `sshd_start()` and `sshd_stop()` from a task outside the
fixture return `SSHD_E_TEST_FIXTURE`, and the shell's `sshd start`,
`sshd stop` and `sshd regenerate-host-key` print a `busy` line; a
`sshd_invalidate_hostkey()` from such a task changes nothing.
`sshd_stop()` leaves a slot a test took and gave no session task. A test
that takes a slot or starts the daemon is skipped by name, with the reason,
while sshd runs or an SSH connection is open.

**The fixture is test-kernel only.** Every line the fixture adds under
`kernel/net/ssh/` is inside `#if defined(ENABLE_BOOT_TESTS)`; in a
production build the selectors are macros that expand to the old string
constants. The reading taken of the brief's "test code and docs only" is
that such hooks are what "Any hook this adds must be test-kernel only"
allows. "Production images" below compares the production objects of the
merged head with those of the same sources without these blocks: they are
the same.

### The merge of `main` (#1918, #1902, #1897)

`origin/main` moved to `7d639d1b8` while round 4 was in work. #1918 rewrote
the connection slots of `kernel/net/ssh/sshd.c` (a state per slot in place
of `in_use`, `sshd_stop()` that leaves a session to its task, a host-key
cache with a generation) and added `test_session_end.c` and
`test_kill_latch.c`. The merge (`797948048`, a merge commit) conflicted
with this branch in nine places of `sshd.c` and one of `sshd_test.h`, and
nowhere else. The branch stopped there and asked; the resolution below is
the one the orchestrator ruled: main's design, with this branch's parts
laid on it. `ad1b7c7cf` is the review of the merged diff (`slmos-review`:
no critical finding, one warning and three suggestions taken, all in tests,
comments and one shell message).

| Conflict group | Side kept | Why |
|----------------|-----------|-----|
| `struct sshd_conn`, `conn_close_locked()`, `on_accept()` | main's: `state`, `has_task`, the slot set up by `conn_open_locked()`. This branch's `test_owned` flag stays as a field that exists only under `ENABLE_BOOT_TESTS`, cleared where main opens or frees a slot | #1918's slot life cycle is the design of record; the flag is what lets a fixture tell a test's slot from a client's |
| The host-key load of `sshd_start()` | main's `hostkey_load(gen)`. This branch's code for a failed read of an existing key, `SSHD_E_HOSTKEY_READ`, moved into it | the key is read in main's function now. **The one production behaviour change of the resolution:** main returned `SSHD_E_NO_HOSTKEY` for every failed load; here a failed read of a stored key returns `SSHD_E_HOSTKEY_READ`, which autostart tries again (#1719). A key invalidated during the load (main's generation check) still returns `SSHD_E_NO_HOSTKEY` and is not retried |
| The head of `sshd_stop()` | both: this branch's fixture refusal (test kernels) and lifecycle counter, then main's body | this branch's early return when nothing listens is gone: main ends open sessions without a listener too |
| The session loop of `sshd_stop()` | main's: mark `ENDING`, `conn_abort()`, count. This branch's "leave a test's slot" rule is narrowed to a test slot without a session task, in test kernels | a test session that has a task (`sshd_test_session_start()`, #1918) must end like a client's, which `test_session_end.c` checks; a slot a test works on from its own task has nobody to end it |
| `sshd_test_take_slot()`, `sshd_test_release_slot()`, `sshd_test_release_all_slots()` | main's bodies (`conn_open_locked(NULL)`, `test_slot_free_locked()`). In test kernels the slot is marked test-owned, and `sshd_test_release_all_slots()` leaves a slot that is not | main's helpers keep the slot accounting in one place; the mark keeps a client's slot from being freed under `ktest` (C4) |
| This branch's hooks `sshd_test_slot_in_use()`, `sshd_test_busy()`, `sshd_test_slots_taken()`, `sshd_test_take_client_slot()` | this branch's, rewritten on `state` | `in_use` no longer exists |
| `sshd_test.h` | both sides' declarations; one comment merged | - |

Not conflicts, added on the merged code: `sshd_invalidate_hostkey()` (which
closes the listener since #1918) is kept out for tasks outside a fixture,
in test kernels only, with
`test_fixture_keeps_other_tasks_out_of_hostkey_invalidation`;
`test_autostart_key_invalidated_during_load_is_not_retried` for the second
half of the row above; and `sshd_test_session_start()` marks its slot
test-owned. No test of #1918 is changed: `git diff origin/main ad1b7c7cf`
is empty for `test_session_end.c`, `test_kill_latch.c` and `test_net.c`.
`test_sshd.c` now has 38 tests and `test_sshd_hostkey_retry.c` 27.

### Invariant A, test by test

"Fixture files" are the `.ktest` files above; they are absent before a test
and removed when it ends. "Own slot" is a slot of sshd's pool that the test
took through a test hook and released itself. Columns: the files a test
opens on `/mnt/files`; the connection slots it takes; what it does to the
daemon and its listener; what it does to the network stack.

`test_passwd.c` (16 tests; none takes a slot, starts the daemon or touches
the network; in a kernel without the fixture every test is skipped):

| Tests | Files | Proof |
|-------|-------|-------|
| `test_passwd_fixture_uses_its_own_file` | fixture password file; checks that `passwd.c` gives the task the real file's name before and after the fixture and the fixture's file during it, that `adduser` writes the fixture's file, and that the file is gone at the end. The real file is not looked at | `n04` |
| `test_set_rejects_overlong_username`, `test_set_rejects_overlong_password`, `test_adduser_rejects_overlong_username`, `test_null_inputs_return_BAD_ARG` | none reached (refused before any file is read); run inside the fixture all the same | - |
| `test_any_users_false_when_file_missing`, `test_adduser_verify_roundtrip`, `test_verify_wrong_password_returns_E_WRONG`, `test_verify_unknown_user_returns_E_NOT_FOUND`, `test_adduser_refuses_duplicate`, `test_deluser_refuses_last_user` | fixture password file | `n04` (selector) |
| `test_bad_name_empty_is_refused`, `test_bad_name_leading_hash_is_refused`, `test_bad_name_with_colon_is_refused`, `test_bad_name_with_control_char_is_refused`, `test_bad_names_are_refused_and_not_written` | fixture password file (checked unchanged after each refusal) | `n31` to `n34`, `m04` |

`test_sshd.c` (38 tests; none touches the network except
`test_sshd_stop_leaves_test_slot` and
`test_fixture_keeps_other_tasks_out_of_hostkey_invalidation`):

| Tests | Files | Slots | Daemon and listener | Network |
|-------|-------|-------|---------------------|---------|
| `test_initial_stats_are_stopped` | none | none | reads the statistics; skipped while sshd runs (a running sshd is the operator's) | - |
| `test_get_stats_tolerates_null`, `test_preauth_deadline` | none | none | none (pure functions) | - |
| `test_ring_push_pop_roundtrip`, `test_ring_push_to_full_caps_at_capacity`, `test_ring_partial_push_returns_pushed_count`, `test_ring_wraps_around` | none | one own slot, released before the first assertion | none; skipped while sshd runs or a connection is open | - |
| `test_session_io_closed_when_peer_gone`, `test_session_write_ends_when_send_fails`, `test_session_write_ends_when_peer_gone`, `test_session_write_waits_for_live_client`, `test_session_write_limit_frees_lock`, `test_session_write_limit_needs_waiter`, `test_session_without_lock_outlives_limit`, `test_session_outlives_wait_for_other_holder`, `test_session_write_limit_counts_from_progress`, `test_session_prompt_ends_when_client_stalls`, `test_session_prompt_goes_on_while_client_reads`, `test_session_prompt_goes_on_for_slow_client`, `test_session_prompt_silence_does_not_count`, `test_session_prompt_refused_outlives_limit` | none | one own slot with a wolfSSH object of the test's, released by the test | none; skipped while sshd runs or a connection is open | - |
| `test_slot_pool_respects_max_sessions` | none | every slot of the pool, which the skip rule has shown to be idle; all released | none; skipped while sshd runs or a connection is open | - |
| `test_sshd_status_writes_to_session`, `test_sshd_fingerprint_writes_to_session` | none (the fingerprint is computed from the public key sshd holds in memory) | none | read only | - |
| `test_adduser_writes_to_session` | none (an over-long name is refused before the password file is read) | none | none | - |
| `test_user_mgmt_refused_in_network_session`, `test_user_mgmt_refused_for_task_without_session`, `test_user_mgmt_runs_on_console`, `test_user_mgmt_runs_on_live_console_binding`, `test_user_mgmt_bad_names_refused` | fixture password file | none | none | - |
| `test_user_mgmt_refused_in_ssh_session`, `test_user_mgmt_refused_in_ssh_session_under_shell_lock` | fixture password file | one own slot (the session the command runs in) | none; skipped while sshd runs or a connection is open; while the test waits with the shell lock given up, another session's `sshd start`/`stop`/`regenerate-host-key` is refused | - |
| `test_user_mgmt_fixture_uses_its_own_file` | fixture password file; the same checks as `test_passwd_fixture_uses_its_own_file`, through the console `adduser`, and that other tasks keep the full hash cost meanwhile | none | none | - |
| `test_fixture_keeps_other_tasks_out_of_sshd` | fixture password file | none | a second task's `sshd_start()`, `sshd_stop()` and shell `sshd` verbs are refused; nothing listens afterwards | - |
| `test_session_fixture_leaves_client_slot` | none | one slot taken the way `on_accept()` takes a client's (the stand-in for a client), released by the test; the fixtures must leave it | none | - |
| `test_sshd_stop_leaves_test_slot` | fixture key files (the daemon it starts generates the fixture's key) | one own slot, without a session task; checked still open, with its byte, after the stop | starts sshd on port 2396 inside the fixture and stops it; drops sshd's cached key afterwards, so the next start reads the stored key | brings the stack up only if it is not initialised, and shuts down only that |
| `test_fixture_keeps_other_tasks_out_of_hostkey_invalidation` | fixture key files | none | starts sshd on port 2395 inside the fixture; a second task's `sshd_invalidate_hostkey()` (made only once that task has seen it is kept out) leaves the listener open and the cached key as it was; the fixture's own task can drop the key; stopped and the cached key dropped afterwards | as the row above |
| `test_killed_run_fixture_is_reset` | fixture password file (made by the task that is killed, removed by the reset) | one own slot, taken by the task that is killed and freed by the reset | none | - |

`test_sshd_hostkey_retry.c` (27 tests). For every test but the first row:
the files are the fixture's key, `.pub` and conf files; no slot is taken;
the daemon is started only inside the fixture (port 2397, and 2398 where
a test plays the operator; never the operator's listener, since the test
is skipped while one exists) and stopped when the test ends; every test is skipped while sshd runs, an SSH connection is open or
`net_init()` brought back a listener `net stop` had stopped; the device
fault and the three hooks act on the fixture's tasks only; the fixture
brings the network up only when it is not initialised and the suite's end
shuts down only that stack.

| Tests | Beyond the common part |
|-------|------------------------|
| `test_retry_fixture_skips_only_without_nic_or_carrier`, `test_retry_net_cycle_under_ktest_only_on_own_stack` | nothing at all (pure functions; the second is the rule of the row with the three network tests below, `n41`) |
| `test_retry_fixture_uses_its_own_files` | checks that `host_key.c` gives the task the real key file's name before and after the fixture and the fixture's during it, that a regenerated key and its `.pub` land in the fixture's files, and that the fixture's files are gone at the end; the stored key is not looked at (`n05`) |
| `test_retry_fixture_failed_setup_changes_nothing` | a second task holds the fixture; the refused setup leaves no file, no device fault, no hook and no listener (`n08`) |
| `test_retry_suite_end_keeps_network_it_did_not_start` | calls the suite's end with the stack marked as not the suite's: it must stay up (`n22`) |
| `test_retry_fixture_leaves_listener_net_init_restores`, `test_autostart_stops_when_network_goes_down_during_wait`, `test_autostart_keeps_trying_after_net_restart_during_wait` | take the stack down and up again: under `ktest` only a stack the fixture brought up, never with a telnet session open; in the boot run the stack the earlier suites left up (`m23`, `m26`, `n26`) |
| `test_host_key_damaged_and_unreadable_have_own_codes`, `test_host_key_short_read_is_a_read_failure`, `test_host_key_wrong_size_is_damaged_without_a_read`, `test_autostart_one_failed_key_read_still_starts`, `test_autostart_two_failed_key_reads_still_start`, `test_autostart_three_failed_key_reads_refuse`, `test_autostart_short_key_read_is_retried`, `test_autostart_missing_key_is_generated_not_retried`, `test_autostart_damaged_key_is_not_retried`, `test_autostart_attempt_holds_shell_lock_wait_does_not`, `test_autostart_entry_retries_key_read_then_listens`, `test_autostart_entry_reads_stored_key_without_waiting`, `test_autostart_gives_way_to_stop_during_first_wait`, `test_autostart_gives_way_to_stop_during_second_wait`, `test_autostart_gives_way_to_regenerate_host_key_during_wait`, `test_autostart_gives_way_to_start_on_another_port` | nothing |
| `test_autostart_key_invalidated_during_load_is_not_retried` | its read hook calls `sshd_invalidate_hostkey()` from the fixture's own task while the key is being loaded (the listener that call would close is the fixture's, and none is open yet); the start is refused once, nothing is cached and the fixture's key file is kept |
| `test_autostart_jitter_only_refusal_is_not_retried`, `test_autostart_entropy_refusal_from_key_load_is_not_retried` | force the RNG's jitter-only class for the length of the test and put it back; every task sees it meanwhile (the one shared state these tests change, stated in the file's header) |

**Outside the invariant's list, in one of the three files.** The five
`test_session_prompt_*` tests of `test_sshd.c` (#1695, #1814; this pull
request changes only their skip rule for the slot pool) load a test model,
close every SLM session and reset the SLM test state. SLM sessions and a
loaded model are not among the things Invariant A names (user file, host
key files, `sshd.conf`, connection slots, listener, network stack), and
they are left as they were: under `ktest` on a board they end an
operator's SLM session. #1916 records it with the other suites.

State that is shared and that a test changes for its own length, in full:
sshd's cached host key (dropped at the end, so the next `sshd start` reads
the stored key from its file) and, in the two tests of the last row, the
forced jitter-only class. Directories the fixtures had to make (`/etc`,
`/etc/ssh`) stay.

Other suites are outside this pull request and are not made to follow the
two invariants here: #1916 lists the ones seen to touch the operator's
state under `ktest` (`test_host_key.c`, `test_sshd_autostart.c`,
`test_fs_write_errors.c`, whose `test_host_key_read_error_keeps_key` also
writes and regenerates the stored key, `test_net.c`, and the SLM-prompt
session tests of `test_sshd.c`, which reset SLM sessions).

### Invariant B

| Part | Test | Proof |
|------|------|-------|
| The guard refuses a second run while its owner lives | `test_ktest_refuses_second_run` | `n01` |
| The guard is taken over from an owner whose task is gone, and the reset function runs before the new run | `test_ktest_guard_reclaimed_from_killed_run` (a helper task takes a guard of the test's own and is killed) | `n01`, `n02` |
| The reset clears what a killed run left: the fixture, its password file, its slot | `test_killed_run_fixture_is_reset` | `n03` |
| A setup that is refused leaves nothing | `test_retry_fixture_failed_setup_changes_nothing` | `n08` |
| Key copies are wiped on every path (C6) | no test can read a stack buffer after its function returned; by reading: every buffer of the three files that holds a private key is passed to `secure_zero()` before each return, and no copy of the board's own private key is ever made (the fixtures never open that file) | - |

`ktest` prints `[FILTER] the last test run did not end (its task is gone);
resetting its fixtures` when it takes a guard over.

### Fix-proofs on the merged head (`fix-proofs/round-4-merged/`)

These are the proofs for the final code. Every round-4 proof of the next
section was made again on `ad1b7c7cf`, in two scratch worktrees (detached
checkouts of that commit), one mutation at a time, made through the Edit
tool and taken back through it; `git status --porcelain` of the worktree
was empty between two mutations. The files are as in the next section
(`.diff`, and `.out.log` with the header and `build/test-output.log`; the
scratch path is written `<scratch>`).

Of the 41 round-4 diffs, 37 apply to `ad1b7c7cf` as they are
(`git apply --check`) and were made again by hand with the same change.
Four did not apply, all in `kernel/net/ssh/sshd.c`, and were **rewritten**
for the merged code, not dropped:

| Round-4 proof | On the merged head | What changed |
|---------------|--------------------|--------------|
| `m09` | `m09`, rewritten | `sshd_test_release_all_slots()` is main's loop now; the mutation turns the "leave a slot that is not test-owned" line into `if (false) continue;` |
| `n07`, `n07r` | `n07-stop-ends-test-slots`, one proof | `sshd_stop()` has main's loop; the mutation makes `tests_own` always false, so a test's slot without a session task is marked `ENDING` and aborted like a client's |
| `n09` | `n09`, rewritten | `sshd_test_busy()` tests `state != CONN_FREE` in place of `in_use`; the mutation is the same `false &&` |

`n08` and `n08r` were the same diff on two commits and are one proof here.

**Result: every proof made again fails as in round 4** (`make` exit 2, the
same tests failing and the others of its set passing), with one addition:
under `n08` the new `test_fixture_keeps_other_tasks_out_of_hostkey_invalidation`,
added to its filter, fails too. The tables of the next section therefore
describe these runs as well. Unmutated, all pass with none ignored:
`fixed-P` 16 of 16, `fixed-Q` 16 of 16, `fixed-T` 8 of 8, `fixed-A` 16 of
16, and `fixed-M` 11 of 11 (the two tests added with the merge, the eight
`test_ssh_*` tests of #1918's `test_session_end.c`, and
`test_net_init_live`: four of the eight skip themselves when the network
is not up, so a filter that holds them needs that test before them. The
first runs of `fixed-M`, `n42` and `n44` lacked it and counted those four
as passed with `ignored=1`; the three were run again with it, and the logs
here are the second runs).

New proofs, for what the merge resolution added or changed:

| Proof | Mutation | Tests run: result |
|-------|----------|-------------------|
| `n42` | `sshd_stop()` leaves every test-owned slot, also one that has a session task (this branch's rule before the merge) | #1918's `test_ssh_stop_leaves_session_to_its_task`, `test_ssh_stop_cuts_killed_session` and `test_ssh_hostkey_change_keeps_live_ctx` fail; `test_sshd_stop_leaves_test_slot` and `test_ssh_connection_ends` pass. With `n07` this pins the narrowed rule from both sides |
| `n43` | `sshd_invalidate_hostkey()` does not ask the fixture (ruling 2) | `test_fixture_keeps_other_tasks_out_of_hostkey_invalidation` fails: the outsider's call closes the fixture's listener; the other three run pass |
| `n44` | a key invalidated during the load is reported as `SSHD_E_HOSTKEY_READ` | `test_autostart_key_invalidated_during_load_is_not_retried` fails (it is retried); the six others run pass, #1918's `test_ssh_start_drops_a_changed_key` and `test_ssh_hostkey_change_closes_listener` among them |
| `n45` | a failed read of a stored key is reported as `SSHD_E_NO_HOSTKEY`, as on `main` | no retry: `test_autostart_one_failed_key_read_still_starts`, `..._two_failed_key_reads_still_start`, `..._three_failed_key_reads_refuse`, `test_autostart_short_key_read_is_retried`, `test_autostart_entry_retries_key_read_then_listens` fail; the four others run pass |

`n44` and `n45` are the two directions of the one production behaviour
change of the merge (a read failure is retried, a deliberate invalidation
is not). The retry's cancellation and readiness tests pass on the merged
head: they are in `fixed-Q` and `fixed-T`, and `n25`, `n26`, `m24` and
`m26` still fail them when their rule is taken out.

### Round 4 fix-proofs before the merge (`fix-proofs/round-4/`)

These runs were made before `main` was merged in and are kept as they
were; the section above has the runs on the merged head. The
runs are on commit `e34ff08ff`, and four (`n07r`, `n08r`, `n40`, `n41`) on
`67cfd0897`, the review fixes that followed: each in a scratch worktree (a
detached checkout of the commit) with one mutation made through the Edit
tool and reverted afterwards. `67cfd0897` changed the three tests that
`n07` and `n08` are about and added the two tests of `n40` and `n41`; the
other tests it left as they were, and their proofs were not run again. Each `.out.log` starts with a header that names the commit, the
diff applied (with its sha256), `git status --porcelain` of the mutated
tree, the `make` command and its exit code; the rest is
`build/test-output.log` of that run. In the copies the scratch worktree's
path is written `<scratch>`. Each `.diff` is the `git diff` of the mutated
tree.

`git apply --check` passes for all 41 diffs on `78757e2a6`. The full
suites on that head are under "Round 4 gate runs before the merge" below.

Unmutated, all pass with none ignored: `fixed-P.out.log` 16 of 16
(`P.filter`), `fixed-Q.out.log` 16 of 16 (`Q.filter`), `fixed-T.out.log`
8 of 8 (`T.filter`), `fixed-A.out.log` 16 of 16 (the tests of the two
invariants). `TEST_FILTER` takes at most 16 names, hence the sets.

The `m` proofs are the round-3 mutations made again on this code with the
round-3 sets (two test names replaced by their successors); every mutated
run failed (`make` exit code 2) with these tests failing and the others of
its set passing:

| Proof | Set | Mutation | Tests that fail |
|-------|-----|----------|-----------------|
| `m01` | P | the console check is `shell_session_current()->id == 0` | `test_user_mgmt_refused_for_task_without_session`, `test_user_mgmt_runs_on_console`, `test_user_mgmt_runs_on_live_console_binding`, `test_user_mgmt_bad_names_refused`, `test_user_mgmt_fixture_uses_its_own_file`, `test_adduser_writes_to_session` |
| `m02` | P | the three commands never refuse | `test_user_mgmt_refused_in_network_session`, `..._in_ssh_session`, `..._in_ssh_session_under_shell_lock`, `..._for_task_without_session`, `test_user_mgmt_runs_on_live_console_binding`, `test_adduser_writes_to_session` |
| `m03` | P | the three commands always refuse | `test_user_mgmt_runs_on_console`, `test_user_mgmt_runs_on_live_console_binding`, `test_user_mgmt_bad_names_refused`, `test_user_mgmt_fixture_uses_its_own_file`, `test_adduser_writes_to_session` |
| `m04` | P | every name is accepted | `test_bad_names_are_refused_and_not_written`, `test_user_mgmt_bad_names_refused` |
| `m05` | P | `ktest` puts back only a console binding | `test_ktest_keeps_network_session_binding`, `test_ktest_keeps_unbound_task_unbound` |
| `m06` | P | `ktest` puts no binding back | the three `test_ktest_keeps_*` tests |
| `m09` | P | `sshd_test_release_all_slots()` frees every slot, not only test-owned ones | `test_session_fixture_leaves_client_slot` |
| `m11` | Q | every failed start is retried, not only `SSHD_E_HOSTKEY_READ` | `test_host_key_wrong_size_is_damaged_without_a_read`, `test_autostart_damaged_key_is_not_retried`, `test_autostart_jitter_only_refusal_is_not_retried`, `test_autostart_entropy_refusal_from_key_load_is_not_retried` |
| `m12` | Q | two attempts instead of three | `test_autostart_two_failed_key_reads_still_start`, `test_autostart_three_failed_key_reads_refuse`, `test_autostart_attempt_holds_shell_lock_wait_does_not` |
| `m15` | Q | a wrong-size key is reported as a read failure | `test_host_key_damaged_and_unreadable_have_own_codes`, `test_host_key_wrong_size_is_damaged_without_a_read`, `test_autostart_damaged_key_is_not_retried` |
| `m16` | Q | a short read is reported as a wrong-size key, the size is not checked before the read | `test_host_key_short_read_is_a_read_failure`, `test_host_key_wrong_size_is_damaged_without_a_read`, `test_autostart_short_key_read_is_retried` |
| `m17` | Q | an attempt does not take the shell mutation lock | `test_autostart_attempt_holds_shell_lock_wait_does_not` |
| `m18` | Q | the lock is held over all attempts, the waits included | `test_autostart_attempt_holds_shell_lock_wait_does_not` |
| `m21` | Q | a missing NIC counts as a failure, not as a skip | `test_retry_fixture_skips_only_without_nic_or_carrier` |
| `m23` | Q | the fixture ignores the listener that `net_init()` restores | `test_retry_fixture_leaves_listener_net_init_restores` |
| `m24` | T | `sshd_autostart()` starts once, without the retry | `test_autostart_entry_retries_key_read_then_listens`, `test_autostart_entry_reads_stored_key_without_waiting` |
| `m26` | T | the retry ignores the network going down during a wait | `test_autostart_stops_when_network_goes_down_during_wait` |

The `n` proofs are new or redone by hand, each run with the tests named
(the `make` line in the log has the filter):

| Proof | Mutation | Tests run: result |
|-------|----------|-------------------|
| `n01` | the single-run guard always grants (replaces `m07`) | `test_ktest_refuses_second_run` and `test_ktest_guard_reclaimed_from_killed_run` fail; the second run the first test then starts is unfiltered, so the log holds a whole suite run (1.7 MB) |
| `n02` | the guard is never taken over from a dead owner (C5) | `test_ktest_guard_reclaimed_from_killed_run` fails; `test_ktest_refuses_second_run` passes |
| `n03` | the harness reset does not call `test_sshd_reset()` (C5) | `test_killed_run_fixture_is_reset` fails |
| `n04` | `passwd.c` gives every task the real password file (C1, C3; replaces `m08`) | `test_passwd_fixture_uses_its_own_file`, `test_user_mgmt_fixture_uses_its_own_file` fail |
| `n05` | `host_key.c` gives every task the real key files (replaces `m19`, `m20`) | `test_retry_fixture_uses_its_own_files` fails |
| `n06` | `sshd_autostart.c` gives every task the real `sshd.conf` | `test_autostart_entry_retries_key_read_then_listens`, `test_autostart_entry_reads_stored_key_without_waiting` fail |
| `n07`, `n07r` | `sshd_stop()` closes test-owned slots too (C2); `n07r` is the same mutation on `67cfd0897` | `test_sshd_stop_leaves_test_slot` fails |
| `n08`, `n08r` | the fixture keeps no task out of `sshd_start()`/`sshd_stop()` (C2, C6); `n08r` is the same mutation on `67cfd0897`, where the helper task no longer acts once it finds itself not kept out | `test_fixture_keeps_other_tasks_out_of_sshd`, `test_retry_fixture_failed_setup_changes_nothing` fail |
| `n09` | `sshd_test_busy()` does not see a client's connection (C4) | `test_session_fixture_leaves_client_slot` fails; `test_slot_pool_respects_max_sessions` passes (the pool is idle in QEMU) |
| `n10` | the SSH-session test does not give up the caller's shell lock (`m10` redone) | `test_user_mgmt_refused_in_ssh_session_under_shell_lock` fails |
| `n13` | a missing key is reported as a read failure (`m13` redone) | `test_autostart_missing_key_is_generated_not_retried`, `test_autostart_entropy_refusal_from_key_load_is_not_retried` fail |
| `n14` | a failed read is treated as a missing key (`m14` redone; E12) | all seven run fail: `test_host_key_read_error_keeps_key`, `test_host_key_damaged_and_unreadable_have_own_codes`, `test_host_key_short_read_is_a_read_failure`, the three `test_autostart_*_failed_key_read*` tests, `test_autostart_short_key_read_is_retried` |
| `n22` | the suite's end shuts down any network (`m22` redone) | `test_retry_suite_end_keeps_network_it_did_not_start` fails |
| `n25` | the retry ignores a lifecycle change made during a wait (`m25` redone; E9) | `test_autostart_gives_way_to_regenerate_host_key_during_wait`, `..._to_stop_during_first_wait`, `..._to_stop_during_second_wait`, `..._to_start_on_another_port` fail |
| `n26` | releasing the listener (as `net stop` does) counts as a lifecycle change (E4) | `test_autostart_keeps_trying_after_net_restart_during_wait` fails (and `test_autostart_stops_when_network_goes_down_during_wait`, which then reports "superseded" in place of "network down") |
| `n27` | the wait is 100 ms instead of 200 ms (E9) | `test_autostart_one_failed_key_read_still_starts`, `..._two_failed_key_reads_still_start`, `..._three_failed_key_reads_refuse`, `test_autostart_entry_retries_key_read_then_listens` fail |
| `n31` | an empty name is accepted (E9) | of the four `test_bad_name_*` tests only `test_bad_name_empty_is_refused` fails |
| `n32` | a name that starts with `#` is accepted (E9) | only `test_bad_name_leading_hash_is_refused` fails |
| `n33` | a name with `:` is accepted (E9) | only `test_bad_name_with_colon_is_refused` fails |
| `n34` | a name with a control character is accepted (E9) | only `test_bad_name_with_control_char_is_refused` fails |
| `n40` | a `ktest` run is never recognised (`test_harness_filter_is_ktest()` always false), so every `ktest`-only rule is off | `test_ktest_run_is_told_from_boot_run` fails; `test_retry_net_cycle_under_ktest_only_on_own_stack` passes |
| `n41` | the network-cycling tests do not ask whose stack is up under `ktest` | `test_retry_net_cycle_under_ktest_only_on_own_stack` fails; `test_ktest_run_is_told_from_boot_run` passes |

Not covered by a test: that `cmd_ktest()` calls
`test_harness_filter_mark_ktest()` at all (a second `ktest` cannot be
started from inside a run, and `ktest` was not typed on a board in this
round), and the guard in the helper task of
`test_fixture_keeps_other_tasks_out_of_sshd` that makes it do nothing when
it finds no fixture (it matters only when the test has already failed).

Round-3 proofs with no successor, and why: `m07`, `m08`, `m19`, `m20`
mutated code that no longer exists (the old guard, and fixtures that saved
the operator's files and put them back; the fixtures now never open those
files), so `n01`, `n04` and `n05` take their place.

**E12** (`test_host_key_read_error_keeps_key` and `m14`). The round-3
`m14` run did not include that test: it is not in `Q.filter`, and the log
does not name it, so it was not run, not passed. Run under the same
mutation here (`n14`) it fails, as it did under round 1's mutation C. The
round-3 table is corrected by this paragraph; no test needed a change.

Where each round-3 finding is answered:

| Finding | Answer |
|---------|--------|
| C1 the bad-names test removed the real password file | Invariant A: `test_passwd.c` on the fixture's file; `n04` |
| C2 `sshd_stop()` from another session disposed of a test's session | `sshd_stop()` skips test-owned slots (`n07`); other tasks are kept out of the daemon while a fixture lives (`n08`) |
| C3 the fixture lost a console `adduser` at its restore | nothing is saved or restored any more: the operator's file is never opened (`n04`) |
| C4 the pool-capacity test on a pool in use | skipped while sshd runs or a connection is open (`n09` for the check itself) |
| C5 a killed run kept the guard | owner-aware guard, take-over and reset (`n01`, `n02`, `n03`) |
| C6 key copies, failed setup | `secure_zero()` on every path (by reading, see Invariant B); a refused setup changes nothing (`n08`) |
| C7, C8, S1, S2, S3, E11 | text: `docs/security.md`, `docs/ssh.md`; S3 is #1915 |
| E4 | `n26` |
| E9 | `n27` (200 ms), `n31` to `n34` (each name rule), `n25` (`sshd regenerate-host-key`) |
| E12 | `n14`, above |
| E13 `whoami` prints `ssh` in a telnet session | #1917, not changed here |

### Board procedure in earlier rounds (E2, E7, E10)

In rounds 1 to 3 the board runs went ahead on conditions for which the
deploy skill says "stop and ask", without an answer: jetson-nano-2's
BootOrder had ten entries where the skill's table listed fourteen,
`SLMOS.efi.prev` was on its ESP, and pi-5-2's card held
`kernel_2712.img.prev` and `kernel_2712.img.pre-stab`. Those runs should
have stopped. The owner accepted exactly these states on 2026-12-27. The
round-4 board runs read them again (`--check` on jetson-nano-2,
`sdwire_ls` on pi-5-2: the same values), and the deploy skill
(`.claude/skills/deploy-and-test/SKILL.md`: the jetson-nano-2 row of the
Step 0 table, Step 1b item 9, Step 2 item 3), `docs/lab-operations.md`,
`docs/deploy/jetson-uefi-direct.md` and `docs/pi5-dual-boot-setup.md` now
record them as accepted states, dated, with the rule for a run: leave them
as found, record them in the release fingerprint, anything else still
stops.
Round 3 also cut power to a running SLM-OS without `shutdown` where the cut
was not the test, captured the closing default-image boot only in part, and
left keys of the fingerprint out of a release statement. The round-4 board
runs (below) shut SLM-OS down with `shutdown` before every power-off,
captured the closing boot in full and gave every fingerprint key in the
release statement.

### Round 4 gate runs before the merge (`gates/round-4-premerge/`)

On `78757e2a6`, the head before `origin/main` (`7d639d1b8`) is merged in,
one after the other: each log starts with the
commit, the output of `git status --porcelain` (empty) and the command.

| Gate | Result | Files |
|---|---|---|
| `bash -lc 'make test'` | exit 0 | `make-test.log`, `make-test.test-output.log` |
| `bash -lc 'make test NET_SSHD=ON'` | exit 0 | `make-test-NET_SSHD.log`, `make-test-NET_SSHD.test-output.log` |
| `bash -lc 'make check-braces'` | exit 0 | `check-braces.log` |

These are not the gates of the final head; the next section has those.

### Gate runs on the merged head (`gates/round-4-merged/`)

On `ad1b7c7cf` (the merge of `7d639d1b8` and the review fixes that
followed; no file under `kernel/`, `runtime/` or `scripts/` changes after
it), from a clean tree, one after the other. Each log starts with the
commit, the output of `git status --porcelain` (empty) and the command.

| Gate | Result | Files |
|---|---|---|
| `bash -lc 'make test'` | exit 0, second try | `make-test.log`, `make-test.test-output.log`; first try `make-test.first-try-link-failure.log` |
| `bash -lc 'make test NET_SSHD=ON'` | exit 0 | `make-test-NET_SSHD.log`, `make-test-NET_SSHD.test-output.log` |
| `bash -lc 'make check-braces'` | exit 0, 0 violations | `check-braces.log` |
| `bash -lc 'make test-sshd-jitter-only'` | exit 0, `PASS` | `test-sshd-jitter-only.log` |

The first `make test` on that head stopped at the link of the test kernel
(exit 2, 64 undefined references to 20 `rust_*` test symbols) before any
test ran. What preceded it: an earlier gate run in the same worktree had
been stopped by hand in the middle of its work, to apply the review fixes
first, and this was the first build after that. The log shows cargo
reporting the runtime library as up to date and the link then missing the
runtime's test symbols, so the library on disk did not match the features
asked for; how the stopped run left it so was not looked into further.
Nothing in the sources changed between the two tries (same commit, clean
tree in both headers). The `NET_SSHD=ON` gate ran between them, and the
second try reconfigured the test build and passed. CI's
`qemu-test-default` and `qemu-test-NET_SSHD=ON` jobs passed on the same
commit.

### Production images (`gates/round-4-merged/objects-pi5.txt`, `objects-jetson.txt`)

Three plain copies of the sources (`git archive`), each built at the same
path for `RASPI5` and for `JETSON_ORIN_NANO` with `NET_SSHD=ON`: the merged
head `ad1b7c7cf`; the same sources with every
`#if defined(ENABLE_BOOT_TESTS)` block removed from the 21 `.c` and `.h`
files under `kernel/`, outside `kernel/tests/`, that differ from
`origin/main` (the lines are blanked, so line numbers stay; an `#else`
branch is kept); and `origin/main` (`7d639d1b8`). Each file gives its
command lines.

1. **Head against head without the blocks.** Of 461 objects (Pi 5) and 484
   (Jetson), four differ, by three bytes each: `lua_slm.c`, `kernel_cmd.c`,
   `main.c` and `vfs.c`, which hold the build time, and the differing bytes
   are its digits. `slmos.elf` and `slmos.bin` have the same size and differ
   in those 12 bytes; the lists of symbol names are the same. So nothing
   inside an `ENABLE_BOOT_TESTS` block of these files reaches a production
   image.
2. **Symbols that should exist only in a test kernel.** `nm | grep -E` for
   the fixture and the hooks of this change (`sshd_test_fixture*`,
   `fixture_keeps_out`, `sshd_test_busy`, `sshd_test_slots_taken`,
   `sshd_test_take_client_slot`, `sshd_test_slot_in_use`,
   `sshd_autostart_test_start`, `sshd_autostart_test_set*`,
   `host_key_test_*`, `passwd_test_*`, `shell_session_test_*`,
   `console_stand_in`, `g_read_result_hook`, `g_retry_sleep`,
   `g_attempt_hook`, `test_owned` and the rest of the pattern in the file):
   the only matches are five hooks that are in `origin/main`'s image too
   (`sshd_test_take_slot`, `sshd_test_release_all_slots`,
   `sshd_test_session_start`, `sshd_test_slot_state`,
   `sshd_test_load_hostkey`; main compiles them into every image). None is
   added by this change.
3. **Head against `origin/main`.** The objects that differ, and why:

   | Object | Why it differs |
   |--------|----------------|
   | `passwd_shell.c`, `shell_session.c` | #1518: the three commands ask `shell_session_on_console()`; new `shell_session_bound()`, `shell_session_rebind()` (used by `ktest`, see the last row) |
   | `passwd.c` | NET-7: name rules |
   | `host_key.c`, `sshd_autostart.c`, `sshd.c`, `lwip_slm.c`, `littlefs_slm.c` | #1719 item 1: a failed read has its own code, the size is checked before the read, autostart retries; the lifecycle counter (`sshd_lifecycle_generation()`), `net_is_initialized()`, `littlefs_mount_device()` |
   | `sshd_shell.c`, `help.c`, `net_shell.c` | messages and help text of the above |
   | `lua_slm.c`, `kernel_cmd.c`, `main.c`, `vfs.c` | the build time only (three bytes each) |
   | `kernel/tests/test_harness.c`, `test_passwd.c`, `test_shell_session.c`, `test_sshd.c`; `test_sshd_hostkey_retry.c` is new | the test sources are linked into production images (#1777) |

   The file lists every symbol name that is in the head's image and not in
   main's (125 on Pi 5, 123 on Jetson). Seven are defined outside
   `kernel/tests/`: `shell_session_on_console`, `shell_session_bound`,
   `shell_session_rebind`, `sshd_lifecycle_generation`, `g_lifecycle_gen`,
   `net_is_initialized`, `littlefs_mount_device`. The others are defined in
   objects of `kernel/tests/`.

4. **Who names the entry points of the test code** (`objdump -d` of the
   head's image, read by `refs.py`, which is saved beside the files with
   `strip_bt.py`). `test_harness_register_shell` (the only code that
   registers `ktest`), `test_harness_init`, `test_harness_run_all` and
   `test_harness_reset_fixtures` are named by no function: the call sites
   of the first three are compiled only under `ENABLE_BOOT_TESTS`, and the
   reset's one caller is a static function of `test_harness.c` that is
   handed to the run guard as a function pointer. `cmd_ktest`,
   `test_harness_ktest`, the run guard and the three suites of this change
   are named only by functions of `kernel/tests/`.

What this shows: the test functions linked into a production image
(#1777) have no entry there through a direct call or a direct address
load, since the only entry is the `ktest` command, which a production
image never registers. What it does not show: a pointer kept in a data
table (the disassembly lists instructions only). The one table concerned,
the shell's command table, gets `cmd_ktest` only through
`test_harness_register_shell`. `ktest` was not typed on a board in this
round.

### Round 4 board runs (`round-4/`)

One cold boot per board of a `NET_SSHD=ON` production image built from
`a00b457dd` in a clean tree. `a00b457dd` adds only evidence files and this
README to `ad1b7c7cf`, the head the fix-proofs and gates above ran on, so
the image code is that head's and the banner and `kernel status` print
`a00b457dd`. CI was green on `a00b457dd` before the runs, and
`origin/main` was fetched before each board (still `7d639d1b8`, the commit
already merged in). No 10-boot series was run in this round (the
orchestrator's ruling for the merge of `main`; the round-3 series below
stand for the earlier head).

Each board's directory holds: `<board>-labctl-calls.txt` (every labctl
call of the run in order, with the time issued and returned and the whole
result, the boot captures included; confirmation round trips left out),
`<board>-boots.txt` (one row per boot capture), `<board>-hostkey.txt` (the
key `sshd` served), `<board>-refusal-telnet.txt`, `-refusal-ssh.txt` with
`-refusal-ssh-v.txt` (the password login and the three commands), and
`-refusal-ssh-wrongpw.txt` with `-refusal-ssh-wrongpw-v.txt` (the login
with a wrong password). The test user's password and the wrong password
are random per board and masked (`<masked>`, `<masked-wrong>`).

| Check | jetson-nano-2 | pi-5-2 |
|---|---|---|
| Image | session image, sha256 `eedd34c98a101925...`, staged with `scripts/jetson-uefi-deploy.sh --session --no-reboot` (`-deploy.txt`) | `kernel_2712.img`, sha256 `3988ebe4fefe9181...`, `sdwire_hash` of the card equal to the build (`-staged-image-sha256.txt`) |
| Cold boot | SD Linux shut down by the script, `power_off`, 47 s off (`-waits.txt`), `power_on`; `Boot-mode : Coldboot` | card written with the board off, `power_on` |
| Prompt | `slmos>` after 1408 lines | `slmos>` after 221 lines |
| `[ERROR]` lines | 0 | 1, the known `pcie1: link training timeout` (#1622) |
| Image identity | `kernel status`: `sha a00b457dd`, build 20261227212743 | `kernel status`: `sha a00b457dd`, build 20261227212549, `active kernel: kernel_2712.img (9155856 bytes)` |
| sshd after autostart | `[SSHD] autostart: listening on port 2222` (host key generated; `/mnt/files` is a RAM disk on this board) | `[SSHD] autostart: listening on port 2222` (host key generated on the card's `/mnt/files`) |
| `adduser t1518` on the serial console | `adduser t1518: ok` | `adduser t1518: ok` |
| Password login over SSH | `Authenticated to ... using "password"` | `Authenticated to ... using "password"` |
| Login with a wrong password | `Permission denied (password)` | `Permission denied (password)` |
| `adduser`, `passwd`, `deluser` over SSH | each `refused: user management runs on the serial console only (#1518)`, error -13 | the same |
| The same over telnet (port 2323) | each refused, error -13 | the same |
| End of the test boot | `deluser t1518` on the console (refused: last user, -7; the user was on the RAM disk), `shutdown`, `power_off` | `rm` of `/mnt/files/etc/passwd` and of the generated host key pair on the console, `sshd stop`, `shutdown`, then the card rewritten |
| Board state put back | `--session-clear`; `--check` after equals `--check` before (`-check-before.txt`, `-check-after.txt`) | own kernel renamed back, `sdwire_hash` `26495c0bdb1f38ff...` as found, `config.txt` hash as found |
| Closing boot of the board's own image | cold (SD Linux `systemctl poweroff`, `power_off`, 47 s, `power_on`): `slmos>` after 1400 lines, 0 `[ERROR]`, `kernel status` `sha bfb238db`; `shutdown`, `power_off` | `slmos>` after 217 lines, the known `pcie1` `[ERROR]` only, `kernel status` `sha c145bd4d`; `shutdown`, `power_off` |
| Left | off, as found; BootOrder and `SLMOS.efi.prev` as found | off, as found; `kernel_2712.img.prev` and `.pre-stab` as found |

What the runs do not show: a boot series (one boot per board), the
host-key read retry (QEMU only, `docs/ssh.md`), and `ktest` on a board.
`whoami` prints `ssh` in the telnet session too, as in the round-3
captures: #1917, not part of this change.

Things that did not go to plan, all declared in the release statements
where they changed the board:

- **jetson-nano-2, one extra boot of its own image at the start.** The F11
  keys that select SD Linux were issued without labctl's confirmation
  tokens, so they were not sent and the board booted its default image
  (capture 1 of `-boots.txt`: prompt, 0 `[ERROR]`). It was shut down with
  `shutdown`, powered off for 47 s, and the entry to SD Linux repeated
  with the tokens in hand.
- **pi-5-2, `slmstore/files.lfs` is not byte-identical to what was found**
  (sha256 `dbe6e7fe...` before, `bf5e12ab...` after): the test boot wrote
  and removed a `passwd` file and a host key pair in `/mnt/files`. The
  directory listing afterwards is as before (`/mnt/files/etc/ssh/`, empty).
- **The first board's password was nearly reused on the second:** the
  `adduser` call for pi-5-2 was prepared with jetson-nano-2's value and
  dropped at labctl's confirmation step, before anything was sent; a new
  random value was made for pi-5-2.

### Gate runs on the final head (`gates/round-4-final/`)

On `c066d00c6` (the board evidence above and the lab documents; no file
under `kernel/`, `runtime/` or `scripts/` differs from `ad1b7c7cf`), from a
clean tree, one after the other. Each log starts with the commit, the
output of `git status --porcelain` (empty) and the command; the banners
read `c066d00c6`. The commit that adds these logs and this section adds
nothing else, and the gates were not run again on it.

| Gate | Result | Files |
|---|---|---|
| `bash -lc 'make test'` | exit 0 | `make-test.log`, `make-test.test-output.log` |
| `bash -lc 'make test NET_SSHD=ON'` | **exit 0 on the third try**; the first two tries failed, one test each | `make-test-NET_SSHD.log`, `.test-output.log` (third try); `make-test-NET_SSHD.first-try-failure.*`, `make-test-NET_SSHD.second-try-failure.*` |
| `bash -lc 'make check-braces'` | exit 0, 0 violations | `check-braces.log` |
| `bash -lc 'make test-sshd-jitter-only'` | exit 0, `PASS` | `test-sshd-jitter-only.log` |

In the passing `NET_SSHD=ON` run the three suites of this change report
`Tests: 16 Passed: 16` (`test_passwd`), `38 of 38` (`test_sshd`) and
`27 of 27` (`test_sshd_hostkey_retry`), none ignored.

**The two failed tries.** Same commit and clean tree in all three headers;
nothing was changed between them.

| Try | Failed test | Output | Issue |
|---|---|---|---|
| 1 | `test_kill_races_the_prompt_start` (`test_prompt_kill.c:1190`) | `the kill did not end the task`, in the second of 24 racing rounds; 22 of 23 tests of the suite pass | #1925 |
| 2 | `test_reposition_only_moves_queued_task` (`test_scheduler.c:6852`) | CPU 0's `ready_count` read 2 where the test expects 1 | #1926 |

Both are race tests of `main` in code this branch does not touch
(`git diff origin/main` is empty for `test_prompt_kill.c`,
`test_scheduler.c` and `kernel/sched/`). Each passed in the other two
tries, in the default `make test` of this run, in the `NET_SSHD=ON` gate on
`ad1b7c7cf` (the same kernel sources) and in CI's `qemu-test-NET_SSHD=ON`
on `ad1b7c7cf`, `a00b457dd` and `c066d00c6`. The development host was
loaded by other sessions' builds and QEMU runs during the tries (load
average 3 to 6). What is not shown: the cause of either failure. Neither
was forced or reproduced; "a flake under host load" is the reading the
facts above support, not a finding. A gate that passes on the third try
is a weaker result than one that passes at once, and is reported as such.

## Round 1 fix-proofs (`fix-proofs/`)

Each run is `make test RUNTIME_TEST=OFF NET_SSHD=ON TEST_FILTER=<16 tests>` on
QEMU ARM64; the `.out.log` file is `build/test-output.log` of that run. The
mutations were made on commit `d387eed71` and reverted afterwards; each
`mutation-X.diff` is the `git diff` of the mutated tree. The banner in each
log names the tree it ran on: the three mutation logs read
`d387eed71-dirty`, and `fixed.out.log` reads `997490378-dirty`, the commit
before `d387eed71` with the change not yet committed. No log of this round
ran on a clean commit. The round-3 proofs below repeat these mutations on a
committed tree and replace them as the proof for the final code.

| File | Tree | Result |
|------|------|--------|
| `fixed.out.log` | the change as committed | 16 of 16 pass |
| `mutation-A.out.log` | `mutation-A.diff`: the three commands never refuse, every name is accepted, one host-key attempt instead of three | 9 fail |
| `mutation-B.out.log` | `mutation-B.diff`: the console check is `shell_session_current()->id == 0`, and every failed start is retried | 4 fail |
| `mutation-C.out.log` | `mutation-C.diff`: the three commands always refuse, a wrong-size key reports a read failure, a missing key reports a read failure | 8 fail |

Which mutation makes each test fail (`-` = passes under that mutation):

| Test | A | B | C |
|------|---|---|---|
| `test_adduser_writes_to_session` (changed) | FAIL | - | FAIL |
| `test_user_mgmt_refused_in_network_session` | FAIL | - | - |
| `test_user_mgmt_refused_in_ssh_session` | FAIL | - | - |
| `test_user_mgmt_refused_for_task_without_session` | FAIL | FAIL | - |
| `test_user_mgmt_runs_on_console` | - | - | FAIL |
| `test_user_mgmt_bad_names_refused` | FAIL | - | FAIL |
| `test_bad_names_are_refused_and_not_written` | FAIL | - | - |
| `test_host_key_damaged_and_unreadable_have_own_codes` | - | - | FAIL |
| `test_autostart_one_failed_key_read_still_starts` | FAIL | - | - |
| `test_autostart_two_failed_key_reads_still_start` | FAIL | - | - |
| `test_autostart_three_failed_key_reads_refuse` | FAIL | - | - |
| `test_autostart_missing_key_is_generated_not_retried` | - | - | FAIL |
| `test_autostart_damaged_key_is_not_retried` | - | FAIL | FAIL |
| `test_autostart_jitter_only_refusal_is_not_retried` | - | FAIL | - |
| `test_autostart_entropy_refusal_from_key_load_is_not_retried` | - | FAIL | FAIL |
| `test_host_key_read_error_keeps_key` (existing, #1609) | - | - | FAIL |

Notes:

- `test_autostart_missing_key_is_generated_not_retried` passes with the retry
  simply removed (mutation A): a missing key never reached the retry before
  or after the change. It fails only when a missing key is reported as a read
  failure (mutation C), which is the regression it guards against.
- Under mutation C `test_user_mgmt_bad_names_refused` and
  `test_adduser_writes_to_session` fail because they run the commands on the
  console session, where the mutation refuses them.

## Round 2 fix-proofs (`fix-proofs/round-2/`)

Review round 2 added twelve tests. Each run is
`make test RUNTIME_TEST=OFF NET_SSHD=ON TEST_FILTER=<tests>` on QEMU ARM64.
The mutations were made on an uncommitted round-2 tree and reverted
afterwards: the banners of the mutation logs read `a2baa4af5-dirty`, those
of the two unmutated runs `53b9c9eee-dirty`. No log of this round ran on a
clean commit. The commit that followed, `8528c10ed`, was more than a
comment change: it added these proof files, made
`test_sshd_hostkey_retry.c` wipe its copies of the host key when a test
ends, corrected comments in the eight source files it touched (among them
the claim that the linker drops test hooks from production kernels) and
changed `docs/ssh.md`.
The mutation runs were not repeated on it. The round-3 proofs below repeat
mutations D to I on a committed tree (m16, m17, m18, m05, m06, m10, m24,
m19) and add one for the key-copy wipe (m20); they replace this round as
the proof for the final code.

| File | Tree | Tests that fail |
|------|------|-----------------|
| `fixed-new-tests.out.log` | as committed | none (12 of 12 pass) |
| `fixed-earlier-tests.out.log` | as committed | none (the 16 round-1 tests pass) |
| `mutation-D` | a short read of the host key file is reported as a wrong-size (damaged) key, and the size is not checked before the read | `test_host_key_short_read_is_a_read_failure`, `test_host_key_wrong_size_is_damaged_without_a_read`, `test_autostart_short_key_read_is_retried` |
| `mutation-E` | an autostart attempt does not take the shell mutation lock | `test_autostart_attempt_holds_shell_lock_wait_does_not` |
| `mutation-E2` | the lock is held over all attempts, the waits included | `test_autostart_attempt_holds_shell_lock_wait_does_not` |
| `mutation-F` | `ktest` puts back only a console binding (the round-1 code) | `test_ktest_keeps_network_session_binding`, `test_ktest_keeps_unbound_task_unbound` |
| `mutation-F2` | `ktest` does not put the binding back at all | the three `test_ktest_keeps_*` tests |
| `mutation-G` | the SSH-session test does not pause the caller's shell lock | `test_user_mgmt_refused_in_ssh_session_under_shell_lock` |
| `mutation-H` | `sshd_autostart()` calls `sshd_start()` once, without the retry | `test_autostart_entry_retries_key_read_then_listens`, `test_autostart_entry_reads_stored_key_without_waiting` |
| `mutation-I` | the retry fixture regenerates a key instead of putting the saved key and `.pub` back | `test_retry_fixture_puts_key_and_pub_back` |

## Round 3 fix-proofs (`fix-proofs/round-3/`), 2026-12-27, replaced

Replaced by the round-4 proofs above, which repeat these mutations on the
round-4 code. These were the proofs for the round-3 code. Every run is on commit
`74c29051f` (the round-2 review fixes), a clean committed tree with one
mutation applied through the Edit tool and reverted afterwards. Each
`mNN-*.out.log` starts with a header that names the commit, the diff
applied (with its sha256), the `make` command and its exit code; the rest
is `build/test-output.log` of that run. Each `mNN-*.diff` is the `git diff`
of the mutated tree, so `git apply -R` of it is the fix.

- **The final head.** `origin/main` was merged in after these runs
  (`8d41dc0d9`). Every diff still applies to that head (`git apply --check`
  passes for all 26). Of the eight files the diffs touch, the merge changed
  one, `kernel/tests/test_harness.c`, by one added line outside the lines
  the diffs touch. The mutation runs were not repeated on the merge; the
  full suites on the final head are in `gates/`.
- **Test sets.** `TEST_FILTER` takes at most 16 names, so the tests are in
  three sets: `P.filter` (16 tests: the commands, the names, `ktest`, the
  fixtures of `test_sshd.c`), `Q.filter` (16: host key codes, the retry,
  the retry fixtures) and `T.filter` (7: the autostart entry and giving
  way). Unmutated, all pass: `fixed-P.out.log` 16 of 16, `fixed-Q.out.log`
  16 of 16, `fixed-T.out.log` 7 of 7, none ignored.
- **Every mutated run failed** (`make` exit code 2), with these tests
  failing and the others of its set passing:

| Proof | Set | Mutation | Tests that fail |
|-------|-----|----------|-----------------|
| `m01` | P | the console check is `shell_session_current()->id == 0` instead of the session's console binding | `test_user_mgmt_refused_for_task_without_session`, `test_user_mgmt_runs_on_console`, `test_user_mgmt_runs_on_live_console_binding`, `test_user_mgmt_bad_names_refused`, `test_user_mgmt_fixture_puts_password_file_back`, `test_adduser_writes_to_session` |
| `m02` | P | the three commands never refuse | `test_user_mgmt_refused_in_network_session`, `..._in_ssh_session`, `..._in_ssh_session_under_shell_lock`, `..._for_task_without_session`, `test_user_mgmt_runs_on_live_console_binding`, `test_adduser_writes_to_session` |
| `m03` | P | the three commands always refuse | `test_user_mgmt_runs_on_console`, `test_user_mgmt_runs_on_live_console_binding`, `test_user_mgmt_bad_names_refused`, `test_user_mgmt_fixture_puts_password_file_back`, `test_adduser_writes_to_session` |
| `m04` | P | every name is accepted | `test_bad_names_are_refused_and_not_written`, `test_user_mgmt_bad_names_refused` |
| `m05` | P | `ktest` puts back only a console binding | `test_ktest_keeps_network_session_binding`, `test_ktest_keeps_unbound_task_unbound` |
| `m06` | P | `ktest` puts no binding back | the three `test_ktest_keeps_*` tests |
| `m07` | P | no single-run guard: a second `ktest` starts while one runs (C3) | `test_ktest_refuses_second_run`; the second run it then starts is unfiltered, so the log holds a whole suite run (1.7 MB) |
| `m08` | P | the user-management fixture removes the password file instead of putting the saved one back (C4) | `test_user_mgmt_fixture_puts_password_file_back` |
| `m09` | P | the session fixture frees every connection slot, not only its own (C1) | `test_session_fixture_leaves_client_slot` |
| `m10` | P | the SSH-session test does not pause the caller's shell lock | `test_user_mgmt_refused_in_ssh_session_under_shell_lock` |
| `m11` | Q | every failed start is retried, not only `SSHD_E_HOSTKEY_READ` | `test_host_key_wrong_size_is_damaged_without_a_read`, `test_autostart_damaged_key_is_not_retried`, `test_autostart_jitter_only_refusal_is_not_retried`, `test_autostart_entropy_refusal_from_key_load_is_not_retried` |
| `m12` | Q | two attempts instead of three | `test_autostart_two_failed_key_reads_still_start`, `test_autostart_three_failed_key_reads_refuse`, `test_autostart_attempt_holds_shell_lock_wait_does_not` |
| `m13` | Q | a missing key is reported as a read failure | `test_autostart_missing_key_is_generated_not_retried`, `test_autostart_entropy_refusal_from_key_load_is_not_retried` |
| `m14` | Q | a failed read is treated as a missing key (a new key would replace the stored one) | `test_host_key_damaged_and_unreadable_have_own_codes`, `test_host_key_short_read_is_a_read_failure`, the three `test_autostart_*_failed_key_read*` tests, `test_autostart_short_key_read_is_retried`, `test_autostart_attempt_holds_shell_lock_wait_does_not` |
| `m15` | Q | a wrong-size key is reported as a read failure | `test_host_key_damaged_and_unreadable_have_own_codes`, `test_host_key_wrong_size_is_damaged_without_a_read`, `test_autostart_damaged_key_is_not_retried` |
| `m16` | Q | a short read is reported as a wrong-size key | `test_host_key_short_read_is_a_read_failure`, `test_host_key_wrong_size_is_damaged_without_a_read`, `test_autostart_short_key_read_is_retried` |
| `m17` | Q | an attempt does not take the shell mutation lock | `test_autostart_attempt_holds_shell_lock_wait_does_not` |
| `m18` | Q | the lock is held across the waits | `test_autostart_attempt_holds_shell_lock_wait_does_not` |
| `m19` | Q | the retry fixture regenerates a key instead of putting the saved key, `.pub` and conf back (C6) | `test_retry_fixture_puts_key_pub_and_conf_back` |
| `m20` | Q | the retry fixture does not wipe its copy of the host key (the wipe of `8528c10ed`) | `test_retry_fixture_puts_key_pub_and_conf_back` |
| `m21` | Q | a missing NIC counts as a failure, not as a skip | `test_retry_fixture_skips_only_without_nic_or_carrier` |
| `m22` | Q | the suite end shuts down a network stack it did not start (C5) | `test_retry_suite_end_keeps_network_it_did_not_start` |
| `m23` | Q | the fixture ignores the listener that `net_init()` restores (C5) | `test_retry_fixture_leaves_listener_net_init_restores` |
| `m24` | T | `sshd_autostart()` starts once, without the retry | `test_autostart_entry_retries_key_read_then_listens`, `test_autostart_entry_reads_stored_key_without_waiting` |
| `m25` | T | the retry ignores an `sshd start` or `sshd stop` made during a wait (C2) | `test_autostart_gives_way_to_stop_during_first_wait`, `..._second_wait`, `test_autostart_gives_way_to_start_on_another_port` |
| `m26` | T | the retry ignores the network going down during a wait (C2) | `test_autostart_stops_when_network_goes_down_during_wait` |

Where each round-2 review finding is proved:

| Finding | Proof |
|---------|-------|
| C1 fixture freed live connections | `m09` |
| C2 retry undid `sshd stop`, ignored the network going down | `m25`, `m26`; `test_autostart_keeps_trying_after_net_restart_during_wait` is the positive case (passes in `fixed-T`) |
| C3 second `ktest` while the lock is paused | `m07` |
| C4 fixture removed the password file | `m08` |
| C5 fixture and the listener `net_init()` restores; which network the suite may stop | `m22`, `m23`, `m21` |
| C6 fixture test did not compare the conf or cover an absent `.pub` | `m19`, `m20` (the test is the fix; it fails when the fixture loses any of the three files or keeps the key copy) |
| C7 test code in production images | no mutation: `gates/symbols-*.txt` below |
| C8 comments and docs | no proof (text only) |
| Console check, names, always-refuse | `m01` to `m04` |
| Retry only for `SSHD_E_HOSTKEY_READ`, entropy never retried, three attempts, missing key against failed read | `m11` to `m16` |
| Round-2 mutations D, E, E2, F, F2, G, H, I, rerun | `m16`, `m17`, `m18`, `m05`, `m06`, `m10`, `m24`, `m19` |

Changes of round 3 that have no mutation proof, because they change only
test code or text and no behaviour of the image: the stack-cycling tests
skip while a telnet or SSH session is open (it would be cut off; the skip
shows as IGNORE in the log), the `secure_zero` of the tests' stack copies
other than the fixture's (m20 covers the fixture's), the comment and doc
corrections, and the removal of `sshd_autostart_test_start` from production
builds (shown by the symbol lists).

## Gate runs on the merged head (`gates/`), 2026-12-27

Run through a login shell on `8d41dc0d9`, the round-3 fixes with
`origin/main` merged in, one after the other. The banners read
`8d41dc0d9-dirty`: the build counts untracked files, and the round-3 proof
files were in the tree, not yet committed. No tracked file differed from
the commit when the runs started. The commits after `8d41dc0d9` on this
branch add files under `docs/evidence/` only.

| File | Command | Result |
|------|---------|--------|
| `make-test.log`, `make-test.test-output.log` | `bash -lc 'make test'` | exit 0, `[PASS] All test suites passed!` |
| `make-test-NET_SSHD.log`, `make-test-NET_SSHD.test-output.log` | `bash -lc 'make test NET_SSHD=ON'` | exit 0, `[PASS] All test suites passed!`; none of the tests of this change is ignored |
| `check-braces.log` | `bash -lc 'make check-braces'` | exit 0, 0 violations |

Each `.log` is the output of `make` with a last line `rc=<exit code>`; each
`.test-output.log` is `build/test-output.log` of that run.

### Test code in the production images (`gates/symbols-*.txt`), replaced

This section describes the images of `26e1d9cc5`, before round 4 and the
merge of `main`. "Production images" under round 4 replaces it for the
final head.

The test sources are linked into production images (#1777), so the test
hooks of this change cannot be shown absent as a whole. The two files are
taken from the production ELFs the boards ran (`26e1d9cc5`, `NET_SSHD=ON`;
the sha256 of each `slmos.bin` is in the file's header and equals the image
of the board section below). Each has three parts, with the command line of
each part in the file:

1. `nm | grep -E` for the hooks a production path would consult and the
   test-only entry points (`sshd_autostart_test_start`,
   `sshd_autostart_test_set*`, `sshd_test_take_client_slot`,
   `sshd_test_slot_in_use`, `host_key_test_*`, `g_retry_sleep`,
   `g_attempt_hook` and the others of the pattern in the file): no match,
   grep exit 1. `sshd_autostart_test_start` is compiled only under
   `ENABLE_BOOT_TESTS`; it is not in these images.
2. `nm | grep -E` for the test-named symbols that are in the image. The
   `sshd_test_*` hooks are listed there with the rest. A name marked `[new]`
   does not occur in the `kernel/` sources of `origin/main`: this change
   adds `g_run_busy`, `test_harness_ktest`, `test_harness_run_busy`
   and `test_harness_run_keeping_session`.
3. For each symbol of part 2, the functions whose instructions name it
   (`objdump -d`). `test_harness_register_shell` (the only code that
   registers `ktest`), `test_harness_run_all` and `test_harness_init` are
   referenced from nothing: their call sites are compiled only under
   `ENABLE_BOOT_TESTS`. `cmd_ktest` is referenced only from
   `test_harness_ktest`, and that and every other symbol of part 2 only from
   functions of `kernel/tests/`.

What this shows: nothing this change adds to a production image can be
called or written at run time through a direct call or a direct address
load, since the only entry to the test functions is the `ktest` command,
which a production image never registers. What it does not show: a pointer
kept in a data table (the disassembly lists instructions only). The one
table concerned, the shell's command table, gets `cmd_ktest` only through
`test_harness_register_shell`. `ktest` was not typed on a board in this
round.

## Round 3 board runs on the final head (`round-3/`), 2026-12-27

These are the runs the PR rests on. Both boards ran clean `NET_SSHD=ON`
production builds of `26e1d9cc5` (banner and `kernel status` read
`26e1d9cc5`, no `-dirty`), the head with the round-3 fixes, `origin/main`
merged in and the proof files committed. `git log HEAD..origin/main` was
empty when each series started (11:20 and 11:56 UTC) and when the last one
ended. Every boot is a cold power-on boot. A boot passes when it reaches
`slmos>`, prints no `[ERROR]` line outside the deploy skill's known-errors
list, and prints `[SSHD] autostart: listening on port 2222`. The files are
those of the `8528c10ed` section below, with these differences:

- **The `###` lines of `<board>-labctl-calls.txt`.** `returned` is the
  development host's clock when the result arrived. `issued` is the host's
  clock when the call was written into the agent's message, not when it
  started: the calls of one message run one after the other, so a call can
  start long after its `issued` time (a `power_on` written in the same
  message as a `power_off` shows an `issued` time before that `power_off`
  returned). Off times are therefore taken from the return of `power_off`
  to the return of `power_on`.
- `<board>-refusal-ssh.txt` starts with the client's command line and ends
  with the login lines of its `-v` output; `<board>-refusal-ssh-v.txt` is
  the whole `-v` output. The line `Authenticated to <address>
  ([<address>]:2222) using "password".` shows that the session in which the
  commands were refused was a logged-in SSH session of the test user.
- `jetson-nano-2-waits.txt`: the start and end of each wait, by the host's
  clock.
- `pi-5-2-staged-image-sha256.txt`: `sha256sum` on the host of the image
  built and of the copy staged for labctl.

**The retry was not provoked on a board.** No boot of either series needed a
second attempt, and no safe way to make a read of an existing key file fail
on a board was found (it would take a fault in the card or in the
filesystem). The retry is shown by the QEMU tests only (`fix-proofs/`).

### jetson-nano-2 (`round-3/jetson-nano-2/`)

Image sha256 `979d46e8c407f4e0...` (build 20261227111208), booted as a
session image: before each boot `scripts/jetson-uefi-deploy.sh --session
--no-reboot` from SD Linux (`jetson-nano-2-deploy.txt`), then `power_off`,
the wait, `power_on`.

- **Custody.** The claim reported `activity_since_your_release: true`.
  `get_custody` (in the calls file) shows four holders since the last
  release, none with a declared change left in place. The `--check` before
  the series (`jetson-nano-2-check-before.txt`) equals the fingerprint of
  that release: `SLMOS.efi` `96acf75bb19ad09e`, `SLMOS.efi.prev`
  `b56eb010c6ec4785`, BootOrder `0009,0001,...`, no session image,
  `nvpmodel` 25W.
- **Series: 10 of 10 boots passed.** Each capture is 1407 lines, starts with
  `Boot-mode : Coldboot`, has no `[ERROR]` line, prints `[SSHD] autostart:
  listening on port 2222` and `[TELNETD] autostart: listening on port 2323`,
  and `kernel status` reads `sha 26e1d9cc5` on all ten. On boot 4 the
  console's echo of the typed command reads `kurnel status` (one echoed
  byte damaged on the line); the command ran and printed the status.
- **Off time, and how the wait was made.** After `power_off` returned, a
  `sleep 47` ran on the development host in a message of its own
  (`jetson-nano-2-waits.txt`), and `power_on` was sent in the message after
  it. From the return of `power_off` to the return of `power_on` the outlet
  was off 57.7, 51.3, 53.9, 50.8, 51.5, 51.0, 50.8, 51.1, 51.3 and 50.7 s.
  A `power_read` follows each `power_off` (0 W, outlet off) and another
  precedes each `power_on`; their `server_time` values, labctl's clock, are
  48 to 57 s apart.
- **Host key.** A new key on every boot (`/mnt/files` is a RAM disk until
  #1400), so these boots do not show a stored key being read.
- **Refusals, on boot 1.** `adduser t1518` on the serial console: `ok`. Over
  telnet and over SSH (`Authenticated ... using "password"`) all three
  commands were refused with -13. The test user was gone at the next power
  cycle.
- **Board state.** `--session-clear` removed the session image and its boot
  entry; the `--check` in `jetson-nano-2-check-after.txt` equals the one
  before. The default image was then booted once from cold to `slmos>` and
  the board switched off, as found. labctl changes 695 (stage) and 699
  (revert).

### pi-5-2 (`round-3/pi-5-2/`)

Image sha256 `7737e0f78f6f82f6...` (9154168 bytes, build 20261227110958);
`pi-5-2-staged-image-sha256.txt` shows the same digest for the build and
the staged copy, and the `sdwire_hash` after the `sdwire_update` equals it.

- **Custody.** The claim reported `activity_since_your_release: true`.
  `get_custody` shows five holders since the last release (tasks #1838 and
  #1903), each with its changes reverted. Before the first write every file
  of the last fingerprint was hashed again and equalled it:
  `kernel_2712.img` `26495c0b...`, `config.txt` `b72050f2...`,
  `slmstore/files.lfs` `49de00e2...`; `sdwire_ls` showed no leftover file.
- **Series: 10 of 10 boots passed.** Each capture is 221 lines, has the one
  known `[ERROR]` line (`pcie1: link training timeout`, #1622), and prints
  `[SSHD] autostart: listening on port 2222` and `[TELNETD] autostart:
  listening on port 2323`. `kernel status` on boots 1 and 10: `sha
  26e1d9cc5`, `staged image: none`, `active kernel: kernel_2712.img
  (9154168 bytes)`. Between boots the power was cut without a shutdown and
  restored after labctl's 5 s cycle delay (6.4 to 7.4 s off).
- **Host key.** Boot 1 printed `host key: generated + persisted`; boots 2 to
  10 printed `host key: loaded from /mnt/files/etc/ssh/host_ed25519_key`,
  and `ssh-keyscan` returned the same key after all ten
  (`pi-5-2-hostkey-by-boot.txt`). Nine cold boots read the stored key at the
  first attempt.
- **Refusals, on boot 10.** `adduser t1518` on the serial console: `ok`.
  Over telnet and over SSH (`Authenticated ... using "password"`) all three
  commands were refused with -13.
- **Board state.** At the prompt the password file and the host key pair
  were removed and the board shut down; `sdwire_update` put the board's own
  kernel back and deleted the test kernel. `sdwire_hash` afterwards:
  `kernel_2712.img` `26495c0b...` and `config.txt` `b72050f2...` as found;
  `slmstore/files.lfs` changed, as LittleFS wrote to it (`3068f739...` at
  release; the empty directory `/mnt/files/etc/ssh` stays). The board's own
  kernel was then booted once from cold: capture 11 of `pi-5-2-boots.txt`,
  banner `c145bd4d`, `slmos>` reached, `kernel status` `sha c145bd4d`. The
  board was shut down and switched off, as found. labctl changes 700
  (stage) and 703 (revert).

## Board runs after the merge of #1894 (`round-2/merged-e8b1736e7/`), 2026-12-27, replaced

Replaced by the round-3 series above: `e8b1736e7` is not the final head.
After the `f56e3e1c9` series below had passed, `origin/main` moved a third
time (#1894, which changes the page allocator, the virtual memory code, the
system calls and the ELF loader, all in the image). It merged into the
branch without conflicts as `e8b1736e7`. Both series were run again on clean
`NET_SSHD=ON` production builds of that commit (banner and `kernel status`
read `e8b1736e7`). The pass rule and the file layout are those of the
`8528c10ed` section. The symbol check and the `ktest` run were not repeated.

### pi-5-2 (`round-2/merged-e8b1736e7/pi-5-2/`)

Image sha256 `6d9fd2d5da3519fc...`; the `sdwire_hash` after the
`sdwire_update` equals it. The card was checked against the last release
fingerprint before the first write.

- **Series: 10 of 10 boots passed.** Each capture is 221 or 222 lines (222
  on boots 1 and 4) and has one `[ERROR]` line, the known `pcie1: link
  training timeout` (#1622). Every boot printed `[SSHD] autostart: listening
  on port 2222` and `[TELNETD] autostart: listening on port 2323`.
- **Off time.** Each `power_on` result says it waited 4.4 to 4.7 s for
  labctl's 5.0 s cycle delay, so the outlet was off 5 s. No longer off time
  is claimed.
- **Host key (#1719 item 1).** Boot 1 printed `host key: generated +
  persisted`, boots 2 to 10 `host key: loaded from
  /mnt/files/etc/ssh/host_ed25519_key`, and `ssh-keyscan` returned the same
  key on all ten boots (`SHA256:3mCvDcc9...`). No boot needed a second read
  attempt.
- **Refusals, on boot 10.** `adduser t1518` on the serial console: `ok`.
  Over telnet and over SSH all three commands were refused with -13.
- **What was left on the card.** `kernel_2712.img` is again the kernel found
  at claim time (sha256 `26495c0bdb1f38ff...`), `config.txt` is unchanged,
  no extra kernel file remains. `/mnt/files/etc/passwd` and both host key
  files were removed with `rm`; `/mnt/files/etc/ssh/` remains, empty.

### jetson-nano-2 (`round-2/merged-e8b1736e7/jetson-nano-2/`)

Image sha256 `dda6c3d737ecf879...`, booted as a session image
(`jetson-nano-2-deploy.txt`).

- **Series: 10 of 10 boots passed.** Each capture is 1407 lines, starts with
  `Boot-mode : Coldboot`, has no `[ERROR]` line, prints `[SSHD] autostart:
  listening on port 2222` and `[TELNETD] autostart: listening on port 2323`,
  and `kernel status` reads `sha e8b1736e7`.
- **Off time.** Each `power_off` was followed by a wait of at least 45 s on
  the host and then `power_on`; from the return of `power_off` to the return
  of `power_on` the outlet was off 48.0 to 50.7 s (50.7 s on boot 1, which
  an earlier version of this page gave as within 48 to 50 s). A `power_read`
  follows each `power_off` (0 W, outlet off); none precedes the `power_on`.
- **Host key.** A new key on every boot (RAM disk until #1400).
- **Refusals, on boot 1.** `adduser t1518` on the serial console: `ok`. Over
  telnet and over SSH all three commands were refused with -13. The test
  user was gone at the next power cycle.
- **Board state.** `jetson-nano-2-check-before.txt` and the `--check` in
  `jetson-nano-2-check-after.txt` are equal: `SLMOS.efi`, `SLMOS.efi.prev`
  and BootOrder unchanged, no session image, no `Boot000A`, no BootNext,
  `nvpmodel` 25W. The release summary names the revert as change 628; its
  labctl id is 634.

## Board runs after the merge of #1896 (`round-2/merged-f56e3e1c9/`), 2026-12-27, replaced

Replaced by the `e8b1736e7` series above. After the `74e6b073e` series below had passed, `origin/main` moved again
(#1896, which changes the shell, the shell sessions and the SSH shell I/O,
all in the image). It was merged into the branch as `f56e3e1c9`; two
add/add conflicts in `shell_session.h` and `shell_session.c` were resolved
by keeping both sides. Both series were run again on clean `NET_SSHD=ON`
production builds of that commit (banner and `kernel status` read
`f56e3e1c9`). The pass rule and the file layout are those of the
`8528c10ed` section. The symbol check and the `ktest` run were not repeated.

### pi-5-2 (`round-2/merged-f56e3e1c9/pi-5-2/`)

Image sha256 `01c4c735015aa16a...`; the `sdwire_hash` after the
`sdwire_update` equals it. The card was checked against the last release
fingerprint before the first write.

- **Series: 10 of 10 boots passed.** Each capture is 221 lines and has one
  `[ERROR]` line, the known `pcie1: link training timeout` (#1622). Every
  boot printed `[SSHD] autostart: listening on port 2222` and `[TELNETD]
  autostart: listening on port 2323`.
- **Off time.** As in the `74e6b073e` series: each `power_on` result says it
  waited 4.3 to 4.6 s for labctl's 5.0 s cycle delay, so the outlet was off
  5 s. No longer off time is claimed.
- **Host key (#1719 item 1).** Boot 1 printed `host key: generated +
  persisted`, boots 2 to 10 `host key: loaded from
  /mnt/files/etc/ssh/host_ed25519_key`, and `ssh-keyscan` returned the same
  key on all ten boots (`SHA256:gMwc0PXK...`). No boot needed a second read
  attempt.
- **Refusals, on boot 10.** `adduser t1518` on the serial console: `ok`.
  Over telnet and over SSH all three commands were refused with -13.
- **What was left on the card.** `kernel_2712.img` is again the kernel found
  at claim time (sha256 `26495c0bdb1f38ff...`), `config.txt` is unchanged,
  no extra kernel file remains. `/mnt/files/etc/passwd` and both host key
  files were removed with `rm`; `/mnt/files/etc/ssh/` remains, empty.

### jetson-nano-2 (`round-2/merged-f56e3e1c9/jetson-nano-2/`)

Image sha256 `8e5cbdaf5871dd0c...`, booted as a session image
(`jetson-nano-2-deploy.txt`).

- **Series: 10 of 10 boots passed.** Each capture is 1406 or 1407 lines,
  starts with `Boot-mode : Coldboot`, has no `[ERROR]` line, prints `[SSHD]
  autostart: listening on port 2222` and `[TELNETD] autostart: listening on
  port 2323`, and `kernel status` reads `sha f56e3e1c9`.
- **Off time.** Each `power_off` was followed by a 47 s wait on the host
  and then `power_on`; from the return of `power_off` to the return of
  `power_on` the outlet was off 48.6 to 49.9 s. A `power_read` follows each
  `power_off` (0 W,
  outlet off). For boots 2 to 10 no second `power_read` precedes the
  `power_on` (on boot 2 it was sent in the same batch and ran at once, so
  it does not bracket the wait).
- **Host key.** A new key on every boot (RAM disk until #1400). The first
  `ssh-keyscan` of boot 2 ran before the network was up and returned
  nothing; the second, seconds later, returned the key.
- **Refusals, on boot 1.** `adduser t1518` on the serial console: `ok`. Over
  telnet and over SSH all three commands were refused with -13. The test
  user was gone at the next power cycle.
- **Board state.** `jetson-nano-2-check-before.txt` and the `--check` in
  `jetson-nano-2-check-after.txt` are equal: `SLMOS.efi`, `SLMOS.efi.prev`
  and BootOrder unchanged, no session image, no `Boot000A`, no BootNext,
  `nvpmodel` 25W.

## Board runs after the merge of #1863 (`round-2/merged-74e6b073e/`), 2026-12-27, replaced

Replaced by the `f56e3e1c9` series above, itself replaced by `e8b1736e7`.
After the `8528c10ed` series below had passed, `origin/main` moved (#1863,
which changes the scheduler, the idle loop, the PL011 driver and the shell,
all in the image). It was merged into the branch as `74e6b073e`, and both
series were run again on clean `NET_SSHD=ON` production builds of that
commit (banner and `kernel status` read `74e6b073e`). The pass rule and the file layout are those of the
next section. The symbol check and the `ktest` run were not repeated on the
merged commit: the merge changed none of the files of this change.

### pi-5-2 (`round-2/merged-74e6b073e/pi-5-2/`)

Image sha256 `07e6b641195ca60b...`; the `sdwire_hash` after the
`sdwire_update` equals it. The card was checked against the last release
fingerprint before the first write.

- **Series: 10 of 10 boots passed.** Each capture is 220 or 221 lines and
  has one `[ERROR]` line, the known `pcie1: link training timeout` (#1622).
  Every boot printed `[SSHD] autostart: listening on port 2222` and
  `[TELNETD] autostart: listening on port 2323`.
- **Off time.** Each cold boot is `power_off` then `power_on`. The two were
  sent together, and each `power_on` result says it waited 4.5 to 4.7 s for
  labctl's 5.0 s cycle delay: the outlet was off 5 s. No longer off time is
  claimed.
- **Host key (#1719 item 1).** Boot 1 printed `host key: generated +
  persisted`, boots 2 to 10 `host key: loaded from
  /mnt/files/etc/ssh/host_ed25519_key`, and `ssh-keyscan` returned the same
  key on all ten boots (`SHA256:lUH/7fCQ...`). No boot needed a second read
  attempt.
- **Refusals, on boot 10.** `adduser t1518` on the serial console: `ok`.
  Over telnet and over SSH all three commands were refused with -13.
- **What was left on the card.** `kernel_2712.img` is again the kernel found
  at claim time (sha256 `26495c0bdb1f38ff...`), `config.txt` is unchanged,
  no extra kernel file remains. `/mnt/files/etc/passwd` and both host key
  files were removed with `rm`; `/mnt/files/etc/ssh/` remains, empty.

### jetson-nano-2 (`round-2/merged-74e6b073e/jetson-nano-2/`)

Image sha256 `36394a84a6f7535e...`, booted as a session image as in the
`8528c10ed` series (`jetson-nano-2-deploy.txt`).

- **Series: 10 of 10 boots passed.** Each capture is 1407 lines, starts with
  `Boot-mode : Coldboot`, has no `[ERROR]` line, prints `[SSHD] autostart:
  listening on port 2222` and `[TELNETD] autostart: listening on port 2323`,
  and `kernel status` reads `sha 74e6b073e`.
- **Off time.** Between the return of each `power_off` and the sending of
  the next `power_on` 48.5 to 50.1 s passed by the host clock (the `###`
  lines; see the round-3 section for what `issued` means), and 50.6 to
  52.3 s to the return of that `power_on`. A `power_read` follows each `power_off` and another precedes each
  `power_on`; their `server_time` values are 48 to 50 s apart.
- **Host key.** A new key on every boot, as before (RAM disk until #1400).
- **Refusals, on boot 1.** `adduser t1518` on the serial console: `ok`. Over
  telnet and over SSH all three commands were refused with -13. The test
  user was gone at the next power cycle.
- **Board state.** `jetson-nano-2-check-before.txt` and
  `jetson-nano-2-check-after.txt` are equal: `SLMOS.efi`, `SLMOS.efi.prev`
  and BootOrder unchanged, no session image, no `Boot000A`, no BootNext,
  `nvpmodel` 25W. The `\slmos\ssh\` files of #1400 were not touched and not
  looked at.

## Round 2 board runs before the merge of `main` (`round-2/`)

The series of this section ran on `8528c10ed`, the head before #1863 was
merged in. They are kept as run; the section above replaces them as the
evidence for the final head.

Both boards ran clean `NET_SSHD=ON` production builds of commit `8528c10ed`
(no `-dirty` suffix: the banner and `kernel status` read `8528c10ed`).
Every boot is a cold power-on boot. A boot passes when it
reaches `slmos>`, prints no `[ERROR]` line outside the deploy skill's
known-errors list, and prints `[SSHD] autostart: listening on port 2222`.

Files, per board:

- `<board>-labctl-calls.txt`: every labctl MCP call that named the board and
  was performed, in order, with its raw result (boot captures in full). Each
  call starts with a line `### issued <time> returned <time> <tool> <args>`.
  Those two times are the development host's clock when the call was written
  into the agent's message (a call can start later than that: the round-3
  section explains) and when its result arrived; they are not labctl's
  clock. labctl's own
  clock appears only as `server_time` in the `power_read` results, one of
  which follows each `power_off`. The confirmation round trip of a
  destructive call (the first call that only returns a token) is left out.
  The test password is replaced by `<masked>`.
- `<board>-boots.txt`: per boot capture, the banner, the `[ERROR]` lines and
  the `[SSHD]` / `[TELNETD]` lines, extracted from the calls file.
- `<board>-hostkey-by-boot.txt`: `ssh-keyscan` of port 2222 after each boot
  and the fingerprint of the key it returned.
- `<board>-refusal-telnet.txt`, `<board>-refusal-ssh.txt`: a telnet and an
  SSH session (logged in as the test user `t1518`) in which `adduser`,
  `passwd` and `deluser` each print `refused: user management runs on the
  serial console only (#1518)` and return -13.
- `symbols-pi-5-2.txt`, `symbols-jetson.txt`: `nm` of the two production
  ELFs. The test hooks (`g_retry_sleep`, `g_attempt_hook`, their setters, the
  read-result hook, the console stand-in) are absent; the list shows the
  test-named symbols that remain.

### pi-5-2 (`round-2/pi-5-2/`), 2026-12-26

Image sha256 `7eb71b8fbc8ec49f...`. The calls file has `sdwire_info`,
`sdwire_hash` (kernel and `config.txt`) and `sdwire_ls` of the card before
the first write and after the last one, and the `sdwire_hash` after each
`sdwire_update`.

- **Series: 10 of 10 counted boots passed.** Eleven boots were run. Boot 2
  was captured with `tail=14`, so its `[ERROR]` lines cannot be checked; it
  is not counted, and the series is boots 1 and 3 to 11. Each counted boot
  has one `[ERROR]` line, the known `pcie1: link training timeout` (#1622).
- **Off time.** Each cold boot is `power_off` then `power_on`; between the
  return of one and the return of the other 13.6 to 20.0 s passed by the
  host clock (the `###` lines), and labctl's `power_on` waits out the rest of
  its own cycle delay. No longer off time is claimed.
- **Host key (#1719 item 1).** Boot 1 found no key and printed `host key:
  generated + persisted`. Boots 2 to 11 printed `host key: loaded from
  /mnt/files/etc/ssh/host_ed25519_key`, and `ssh-keyscan` returned the same
  key on all eleven boots (`SHA256:OyLvzvUH...`), equal to the console's
  `sshd fingerprint`. No boot needed a second read attempt, so these boots
  show the read path working, not the retry; the retry is shown by the QEMU
  tests above.
- **Refusals, on boot 11.** `adduser t1518` on the serial console: `ok`.
  Over telnet and over SSH all three commands were refused.
- **`ktest` run.** The card then held a `NET_SSHD=ON` boot-test kernel of the
  same commit (sha256 `aade2f2846a96c92...`). Its boot run passed, and
  `ktest` from the shell passed
  `test_user_mgmt_refused_in_ssh_session`,
  `test_user_mgmt_refused_in_ssh_session_under_shell_lock`, the three
  `test_ktest_keeps_*` tests, `test_user_mgmt_runs_on_live_console_binding`,
  `test_retry_fixture_puts_key_and_pub_back`,
  `test_autostart_short_key_read_is_retried` and
  `test_autostart_entry_retries_key_read_then_listens`.
  `test_autostart_attempt_holds_shell_lock_wait_does_not` is ignored under
  `ktest` by design (the caller holds the lock); the boot run checks it.
- **What was left on the card.** `kernel_2712.img` is again the kernel found
  at claim time (sha256 `26495c0bdb1f38ff...`), `config.txt` is unchanged,
  and no extra kernel file remains. On `/mnt/files` (the card's data
  partition) the test user's `/mnt/files/etc/passwd` and both host key files
  were removed with `rm`; the directory `/mnt/files/etc/ssh/` remains, empty.
  It existed before this round (round 1 created it), and SLM-OS has no
  command that removes a directory.

### jetson-nano-2 (`round-2/jetson-nano-2/`), 2026-12-27

Image sha256 `91a03eb807cf2461...`, booted as a session image: before each
boot `scripts/jetson-uefi-deploy.sh --session --no-reboot` from SD Linux
(`jetson-nano-2-deploy.txt`), then `power_off`, a wait, `power_on`.

- **Series: 10 of 10 boots passed.** Each capture is 1407 lines, starts with
  `Boot-mode : Coldboot`, has no `[ERROR]` line, and `kernel status` reads
  `sha 8528c10ed`.
- **Off time.** A `power_read` follows each `power_off` and another precedes
  each `power_on`; from boot 2 on their `server_time` values are 47 to 49 s
  apart. On boot 1 the second `power_read` was sent together with the wait
  and ran before it, so that boot's off time is given only by the host-clock
  `###` lines of its `power_off` and `power_on` (48.5 s between their
  returns). Over the ten boots that return-to-return time was 48.5 to
  50.9 s.
- **Host key.** `/mnt/files` is a RAM disk on the Jetson until #1400, so
  every boot printed `host key: generated + persisted` and `ssh-keyscan`
  returned a different key each time. These boots show that autostart
  listens on every boot. They cannot show a stored key being read back, and
  so say nothing about the read retry on this board.
- **Refusals, on boot 1.** As on pi-5-2. The test user lived on the RAM disk
  and was gone at the next power cycle.
- **One power cycle that is not a boot of the series.** After boot 5 the
  confirmation tokens of the boot-menu key presses expired, so that power
  cycle booted the board's default image instead of SD Linux. Nothing was
  changed; the next power cycle reached SD Linux.
- **Board state.** `jetson-nano-2-check-before.txt` shows what was found: a
  session image, the entry `Boot000A` and `BootNext=000A` left by another
  task's interrupted session (#1400), which also left test files under
  `\slmos\ssh\` on the ESP. **This series changed another task's board
  state without asking:** its session deploys overwrote that task's
  `SESSION.efi`, its first boot consumed that task's BootNext, and
  `--session-clear` then deleted that task's `Boot000A` together with the
  image (`jetson-nano-2-check-after.txt`). The other task's session could
  not be resumed after that. The right step was to message the orchestrator
  before the first deploy; later series did not meet another task's state. `SLMOS.efi`, `SLMOS.efi.prev` and
  BootOrder are the same before and after. `\slmos\ssh\` was not touched and
  is still there; the image of this series does not read it.

## Round 1 board runs (`pi-5-2/`, `jetson-nano-2/`), superseded

These files are the single boots of review round 1, kept as recorded. Round
2 changed code in the image, so they are not evidence for the final code.

One cold boot per board of a `NET_SSHD=ON` build of commit `d7457a7b5`
(`d387eed71` with `origin/main` merged in). The banner reads
`d7457a7b5-dirty` because this evidence directory was untracked in the
working tree at build time; no tracked file differed from the commit
(`git diff --quiet HEAD`). The user `t1518` existed for the run only. Every
password typed in the run, the hex echo of the console batches that carried
one, and the salt and hash of the stored scrypt line are replaced by `<pw>`,
`<salt>` and `<hash>` in these files.

### pi-5-2 (`pi-5-2/`)

Image sha256 `f7ca701f18f0cbc2...`, equal to the `sdwire_hash` of
`kernel_2712.img` on the card before power-on.

- `pi-5-2-console.txt`: every labctl serial call of the run, in order: the
  boot from power-on to `slmos>` (17.9 s; the only `[ERROR]` line is the known
  `pcie1: link training timeout`, #1622; `[SSHD] autostart: listening on port
  2222`), `kernel status`, `adduser t1518` on the console (`ok`), the three
  bad-name refusals (`adduser bad:name`, `adduser #bad`, `passwd bad:name`),
  the clean-up and `shutdown`.
- `pi-5-2-telnet.txt`, `pi-5-2-ssh.txt`: a telnet session (port 2323) and an
  SSH session (port 2222, logged in as `t1518`) from the development host.
  `adduser`, `passwd` and `deluser` each print `refused: user management runs
  on the serial console only (#1518)` and return -13.

Two console batches were sent as several commands at once; bytes typed while
a command was printing were dropped (`passwd b`, `cat /c/passwd`), and the
commands were sent again one at a time. `deluser t1518` on the console was
refused as the last user (`-7`), so the test's `/mnt/files/etc/passwd` and the
host key files it generated were removed with `rm`. The card's kernel was put
back afterwards (`sdwire_hash` equal to the hash before the run).

### jetson-nano-2 (`jetson-nano-2/`)

jetson-nano-1 was claimed by another session, so the run used jetson-nano-2.
Image sha256 `3460b78d5fc5a835...` as a session image
(`scripts/jetson-uefi-deploy.sh --session --no-reboot`), outlet off 55 s, then
power-on: `Boot-mode : Coldboot`.

- `jetson-nano-2-check-before.txt`, `jetson-nano-2-deploy.txt`,
  `jetson-nano-2-session-clear.txt`, `jetson-nano-2-check-after.txt`: the
  deploy script's output; the before and after checks are equal.
- `jetson-nano-2-console.txt`: every labctl serial call of the run, in order,
  the UEFI boot-menu steps included. The SLM-OS boot (1407 lines, 43.5 s from
  power-on to `slmos>`) has no `[ERROR]` line; `[SSHD] autostart: listening on
  port 2222`; `kernel status` shows `sha d7457a7b5-dirty`; `adduser t1518` on
  the console is `ok`; `adduser bad:name` is refused (-12).
- `jetson-nano-2-telnet.txt`, `jetson-nano-2-ssh.txt`: as for pi-5-2; all
  three commands are refused in both sessions.

`/mnt/files` is a RAM disk on the Jetson, so the test user and host key were
gone at `shutdown`.
