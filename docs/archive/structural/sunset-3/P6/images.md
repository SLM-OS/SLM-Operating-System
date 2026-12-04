# P6 images (kexec sunset Phase 3, #1252)

Copies of every image P6 boots, with their hashes. Files are in
`~/slmos-ref/derivatives/sunset-3/images/<bench|integ>/` on the lab host,
each copied out of `build/` right after its own build (later builds in the
same tree overwrite `build/`). Build logs, the build script and
`summary.txt` sit beside them.

## Benchmark tree

- Tree: `/tmp/claude-1000/s/616464702231/scratchpad/bench`, detached at
  `2d6d4d0193b18db9e38deb6b1190cb0f30959ee2` (`git rev-parse HEAD`, checked
  before the builds); `git status --short` empty after the builds, and
  every banner reads `(2d6d4d01)` with no `-dirty` suffix.
- Built 2026-12-04 14:09-14:17Z, one build at a time, each under
  `nice -n 10` with `PATH=/opt/arm-gnu-toolchain/bin:$HOME/.cargo/bin:$PATH`,
  in this order, `make kernel-clean` / `make kernel-test-clean` before each
  (script `build-bench.sh`).
- Build stamp: read from the image (`strings <file> | grep 'build 2026'`,
  the banner string); `kernel status` on the first boot of each image is
  recorded in `tables.md`.

| Image | Command | File | sha256 | prefix | Build stamp |
|---|---|---|---|---|---|
| B-jetson-prod | `make kernel PLATFORM=JETSON_ORIN_NANO` | `bench-jetson-prod.bin` | `67a68faf4dfc0a0652f8c3b6d36a99fd123c4d3f4b15dc4238947d38ace0cb70` | `67a68faf4dfc0a06` | 20261204140944 |
| B-jetson-prod ELF | same build | `bench-jetson-prod.elf` | `4d573ff2609601afc539d736ff9bbd0f863a6b16eb0a9ed6dd7b9e892dcc0510` | `4d573ff2609601af` | 20261204140944 |
| B-jetson-netsshd | `make kernel PLATFORM=JETSON_ORIN_NANO NET_SSHD=ON` | `bench-jetson-netsshd.bin` | `d55483732bfd580a4130ab842df53f2278d447bac4ae4b40df5ce9b5b9c3e93d` | `d55483732bfd580a` | 20261204141108 |
| B-jetson-test | `make kernel-test PLATFORM=JETSON_ORIN_NANO` | `bench-jetson-test.bin` | `f56f140fa0fb0904d6fc488c46ca8d4c9561bf35c27ecf36d0766b09ac405e5e` | `f56f140fa0fb0904` | 20261204141247 |
| B-jetson-test ELF | same build | `bench-jetson-test.elf` | `86ecba3ff231839f9aea39793773d2fa527bb03c9e2f34fa65943b1ae4bfa0b1` | `86ecba3ff231839f` | 20261204141247 |
| B-pi5-test | `make kernel-test PLATFORM=RASPI5` | `bench-pi5-test.bin` | `08f6b249555c82d2d89b54f41bc6dac41186254dea085d62065a9598e70d5bf6` | `08f6b249555c82d2` | 20261204141418 |
| B-pi5-prod | `make kernel PLATFORM=RASPI5` | `bench-pi5-prod.bin` | `a5505e2f16e79910eba86c3881f48fdd3246bb0da03873b6303296b7fb7c5239` | `a5505e2f16e79910` | 20261204141539 |

The Jetson test kernel's `.bin` is `build/kernel-test/slmos.bin` (the PE
image the deploy script installs); the Pi 5 images are the raw `slmos.bin`
the firmware loads as `kernel_2712.img`.

### Operator-library SASS (benchmark Jetson images)

`scripts/cuda/operator_library/` held no SASS before the first build: the
B-jetson-prod build ran `ensure-oplib-shaders.sh` ("SASS missing, building
with /usr/bin/nvcc", CUDA 12.0, sm_87, 44 shaders) and wrote the `.built`
stamp; the two later Jetson builds found it current and rebuilt nothing.
The build log shows `Embedding operator library: auto-detected .../MANIFEST.json`
for each. The sha256 lists `bench-jetson-{prod,netsshd,test}.sass.sha256`
are identical (44 entries each). First 16 hex digits:

| Blob | sha256 prefix | Blob | sha256 prefix |
|---|---|---|---|
| `add_bias_relu_fp32_shader.sass` | `bdbbf59b2c64e5ae` | `slm_gqa_q8_shader.sass` | `c66f537cc62f56b6` |
| `conv2d_fp32_direct_shader.sass` | `da4e8019ce4b5acb` | `slm_gqa_shader.sass` | `566addc3513177b3` |
| `conv2d_hmma_fp16_shader.sass` | `53baf7bb4c41154e` | `slm_gqa_w8_shader.sass` | `93a4574d4089ab1f` |
| `embedding_q4k_f16_shader.sass` | `07edca9db8c06202` | `slm_kv_append_shader.sass` | `b233147fb3d588c8` |
| `gemm_fp32_shader.sass` | `1d5e7e137ee649aa` | `slm_mm_q4k_hmma_b1_shader.sass` | `430757fe7a5b3e3d` |
| `gemm_hmma_fp16_shader.sass` | `1210023f1655bfdb` | `slm_mm_q4k_hmma_b64_shader.sass` | `575854a0960125f5` |
| `gqa_attn_f16_shader.sass` | `95c2fa1835f55849` | `slm_mm_q4k_hmma_b8_shader.sass` | `bf96b35c875c6001` |
| `maxpool2d_fp32_shader.sass` | `ef962cab5427ea2a` | `slm_mm_q4k_hmma_bsq_shader.sass` | `c0f9d7f7cba9d93d` |
| `q4k_dequant_f16_shader.sass` | `dcc48a42fa37b96f` | `slm_mm_q4k_hmma_bs_shader.sass` | `2db0c9bd67232f8f` |
| `q4k_dot_f16_shader.sass` | `19221df9cc127f59` | `slm_mm_q4k_simt_shader.sass` | `aa11c390f0c043c3` |
| `rmsnorm_f16_shader.sass` | `c759ee6a23c4c256` | `slm_mm_q6k_hmma_b1_shader.sass` | `72d884f2b503de44` |
| `rope_f16_shader.sass` | `cd2f703533ba2373` | `slm_mm_q6k_hmma_b64_shader.sass` | `59d50678b1d8da4c` |
| `sigmoid_fp32_shader.sass` | `73afcad1a4ae16f3` | `slm_mm_q6k_hmma_b8_shader.sass` | `4b8c30a5e677b884` |
| `slm_add_bias_shader.sass` | `5372b08c57b5e152` | `slm_mm_q6k_hmma_bsq_shader.sass` | `b629bd928a3d568d` |
| `slm_add_shader.sass` | `310bbc872d84014f` | `slm_mm_q6k_hmma_bs_shader.sass` | `cf6d7839aa911c12` |
| `slm_add_w8_shader.sass` | `b8be78a43315e428` | `slm_mm_q6k_simt_shader.sass` | `62a83ca3fd3331d9` |
| `slm_embed_q4k_shader.sass` | `f2b5726330437bc5` | `slm_rmsnorm_q8_shader.sass` | `224a5cefcee0afe7` |
| `slm_embed_q6k_shader.sass` | `d54790d3eafc6431` | `slm_rmsnorm_shader.sass` | `fcaaea04950bbe79` |
| `slm_gqa_hmma_dec_shader.sass` | `eb6c35ca03eae022` | `slm_rmsnorm_w8_shader.sass` | `9517334dc2faacbe` |
| `slm_gqa_hmma_pf_shader.sass` | `3800fb386ddf12fb` | `slm_rope_shader.sass` | `debddc2ab8f45b28` |
| `slm_swiglu_q8_shader.sass` | `d6ad0c9b8038fed8` | `slm_swiglu_shader.sass` | `3ada05e37b00169f` |
| `slm_swiglu_w8_shader.sass` | `9824299eb3fc3689` | `swiglu_f16_shader.sass` | `1184be476c97112e` |

Full hashes: `~/slmos-ref/derivatives/sunset-3/images/bench/bench-jetson-prod.sass.sha256`.

## Integrated tree

- Tree: `/tmp/claude-1000/s/616464702231/scratchpad/integ-wt`, a fresh
  `git worktree add --detach` of `origin/kexec-sunset/phase-3` at
  `6ccbc328ce6329b3d7a38d593a87c0d44c2e12c7` (code head a8ebc124;
  6ccbc328 adds only the run log). `git rev-parse HEAD` checked;
  `git status --short` empty after the builds; no banner has `-dirty`.
- Built 2026-12-04 15:34-15:42Z the same way as the benchmark images
  (script `build-integ.sh`, the benchmark script with the tree and names
  changed).

| Image | Command | File | sha256 | prefix | Build stamp |
|---|---|---|---|---|---|
| I-jetson-prod | `make kernel PLATFORM=JETSON_ORIN_NANO` | `integ-jetson-prod.bin` | `cae637f7bfbfeb1b46452cff799fe7ffaaff5572de1860cd491bca48c0e8e5ab` | `cae637f7bfbfeb1b` | 20261204153502 |
| I-jetson-prod ELF | same build | `integ-jetson-prod.elf` | `a71004c95e0d9fb8bb8a2aaad7b9d942307456a4880ee7ae001cf6a4de64aafc` | `a71004c95e0d9fb8` | 20261204153502 |
| I-jetson-netsshd | `make kernel PLATFORM=JETSON_ORIN_NANO NET_SSHD=ON` | `integ-jetson-netsshd.bin` | `d08591e17543220b15c1c5b74609a193baf3cd4261104373edd5a7edcdea2c49` | `d08591e17543220b` | 20261204153628 |
| I-jetson-test | `make kernel-test PLATFORM=JETSON_ORIN_NANO` | `integ-jetson-test.bin` | `4a31e1754d23f294588c61972bd9ea808dc0c02410f82039e6f7c6e079fd87d3` | `4a31e1754d23f294` | 20261204153805 |
| I-jetson-test ELF | same build | `integ-jetson-test.elf` | `3860cc8685a4e734087d96609ee9a8f83c333a67ed18c96f6660b70ed38468e5` | `3860cc8685a4e734` | 20261204153805 |
| I-pi5-test | `make kernel-test PLATFORM=RASPI5` | `integ-pi5-test.bin` | `45e34d8372b2d5ddd43356783d80f3b985fb18d175625a9aa84f7c45d2258b74` | `45e34d8372b2d5dd` | 20261204153933 |
| I-pi5-prod | `make kernel PLATFORM=RASPI5` | `integ-pi5-prod.bin` | `48083d2f590214ff9a90b7707234ee69b5cff81688457c86d613f200ffbe4457` | `48083d2f590214ff` | 20261204154052 |

### Operator-library SASS (integrated Jetson images), compared with the benchmark

The integrated tree also started with no SASS: the I-jetson-prod build
ran `ensure-oplib-shaders.sh` ("SASS missing, building with
/usr/bin/nvcc", CUDA 12.0, sm_87, 44 shaders), and the later Jetson builds
reused it. `integ-jetson-{prod,netsshd,test}.sass.sha256` are identical to
each other and **byte-identical to the benchmark lists** (`diff` of
`bench-jetson-prod.sass.sha256` and `integ-jetson-prod.sass.sha256`
empty; md5 of every list `697a16e8d0cfe90a9ebc9b167f4ca846`). So every
blob in the table above is the same in both arms: no `.cu` change in the
integration branch changed a shader (P4 critic F5).

### Size (row g01)

| Image | `.bin` bytes | ELF text | ELF data | ELF bss |
|---|---|---|---|---|
| B-jetson-prod | 9,193,472 | 9,031,802 | 149,504 | 43,534,704 |
| I-jetson-prod | 9,127,936 | 8,962,610 | 149,504 | 43,534,704 |

`aarch64-none-elf-size` (Berkeley) on the copied ELFs; capture
`~/slmos-ref/derivatives/sunset-3/P6/g/g01-binary-size.txt`.
