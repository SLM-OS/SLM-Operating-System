# #1431 evidence: Llama-3.2-1B wrong on the GPU program

Board: jetson-nano-2, UEFI-direct. Model: `llama-3.2-1b-instruct-q4_k_m.gguf` on
the NVMe ESP (`/boot/models/`), sha256 `6f85a640...`, the #1414 pin.

## Step 1: localization (fix not applied)

`step1-actdiff-unfixed.txt` holds the raw serial capture of `slm gpu actdiff 0 0` on
image 559403e6 (f9fb29b2 plus the verb, no fix) and the `slm outcheck` FAIL that
reproduces D1.

- Layer 0 at position 11 of the outcheck prompt matches through the embedding, the
  attention RMSNorm and the Q, K and V projections (cosine 0.999995 or better).
- `rope_q` is the first op that diverges (cosine 0.706), and `rope_k` diverges too
  (0.773). Every later op inherits the error.
- The GPU's `rope_q` output equals the CPU path's pre-RoPE Q rotated with half-split
  pairs (cosine 0.999997). Rotated with interleaved pairs it does not (0.706).
- Cause: the plan carried no pairing, and `slm_rope` always pairs `(i, i + hd/2)`
  (GGML NEOX). `llama` GGUFs are converted for `(2i, 2i + 1)` (GGML NORM), as
  `RopePairing::for_arch` already said for the CPU path (#1156).
- Trigger: architecture `llama` at any position above 0, since position 0 is the
  identity rotation. Head size, GQA ratio, biases, the tied head, the vocabulary
  and the quant mix all match through Q, K and V, so none of the other candidates
  is involved.

## Step 2: support, not refusal

Llama is supported. The fix is small and keeps Qwen's program unchanged:

- a second kernel, `slm_rope_norm`, with the same ABI as `slm_rope`;
- the plan passes the model's pairing in the RoPE op's `scal[0]`;
- `slm_prog_op_sass` selects the kernel from that flag and refuses unknown bits.

`slm_rope` is byte-identical: the regenerated `MANIFEST.json` gains one entry, and
no existing sha256 changes. Llama 3's `rope_freqs` factors are applied in the
shared RoPE table, on the CPU path and the GPU program alike, after being
validated at load.

## Step 3: the Llama-shaped fixture

See `fail-before-pass-after.txt`.
