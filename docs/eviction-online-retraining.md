# AI Eviction: Online Learning, Status of the Plan

In April 2026 this document proposed closing the loop between eviction
decisions on the running OS and the learned models' weights, in four
phases (#119). This note records what exists and what does not.

## What exists

- **Runtime model replacement (the plan's Phase 3).** XGBoost, MLP and
  CACHEUS-configuration blobs are staged, activated atomically, rolled
  back and cleared at run time without a rebuild:
  `eviction model load|activate|rollback|clear <kind>`, with boot-time
  autoload (`eviction model autoload ...`). The store keeps staged,
  active and rollback slots per kind
  (`runtime/src/mm/eviction/store.rs`; parser `blob.rs`; #448). An
  active blob takes precedence over the compiled-in model and its
  activation is logged (#983, [`eviction.md`](eviction.md#deployment-notes)).
- **Online weighting in CACHEUS.** The ensemble re-weights its experts
  after every eviction-feedback event (the `EvictedContentTracker`
  reports whether an evicted block came back within 200 ms);
  `eviction trajectory [N]` prints the weight history. The experts'
  own decision boundaries stay fixed.
- **Real access traces.** `slm trace` (#1526) records the weight and
  KV-cache accesses of a forward pass, and the review's converter turns
  them into block-access traces (`docs/evidence/eviction-review-1/real/`).
  This is a capture tool, not the allocator-event ring the plan
  proposed.

## What does not exist

- **Phase 1, an allocator-event trace ring** flushed to the VFS
  (`eviction trace flush`). There is no `eviction trace` command.
- **Phase 2, a host converter and retraining from on-target traces.**
- **Phase 4, on-target training.** The eviction path already runs f32
  arithmetic in the Rust runtime on every context (`eviction.md`,
  Runtime Contracts), so the April note's floating-point concern does
  not apply; the open question is whether training in a 100 ms window
  helps at all.

## Where this stands

The eviction benchmark review
([`eviction-review-1`](archive/structural/eviction-review-1.md))
found that the shipped models lose to simple policies away from their
training scenarios, and that 8 of their 27 inputs are zero in the
kernel. Offline retraining would have to come before any online learning,
and it is not planned: in offline replay with a pool just under the
largest model, a simple rule passed the gate of
[#1534](https://github.com/SLM-OS/SLM-Operating-System/issues/1534)
([`eviction.md`](eviction.md#slm-weight-pager-1534)).
Online retraining is not scheduled.

*Created: 16 April 2026. Last updated: 25 December 2026.*
