# Host checks of the prefill matmuls (#1166)

2026-12-22. They replace `emu-cases.log`, `emu-test.log` and `sass-sha256.txt` of
`../prompt-matmul-host/`, which belong to the 16-row Q4_K kernel dropped since.

| File | Content |
|---|---|
| `emu-test.log` | `make test-mm-bs16-emu MM_BS16_EMU_ARGS=--full`: 457 of 457 checks pass, 28 of 28 mutants fail |
| `emu-cases.log` | each of those checks. `bs16` is the kernel of this branch for both types; S and R run the warps one after the other, forwards or backwards; E lets `cp.async` copies land at issue instead of at the wait |
| `real-weights.txt` | the Q4_K kernel on real weights, with real x for one Llama tensor |
| `sass-sha256.txt` | hashes of every kernel against main at `c62cbab3`: 31 the same, 2 new |
| `sass-sha256-merged.txt` | the same after merging #1710, #1711 and #1712: 34 the same, 2 new |
