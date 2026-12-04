# R1 builder tables: eviction Q-net on the GPU (G5)

Image `eviction.bin` sha256 e382363d4b4a1976 (main 94f8d160, `make kernel
PLATFORM=JETSON_ORIN_NANO EVICTION_MODELS=ON`, cargo features
`ai_eviction_models`), installed as `\EFI\SLMOS\SLMOS.efi` (`esp-deploy.txt`).
Captures: `~/slmos-ref/derivatives/parity-2b/R1/boot-0N.txt` (power-on to
prompt), `boot-0N-cmds.txt` (shell replies).

| Cell | Boot 1 | Boot 2 |
|---|---|---|
| Cold power-on (`Boot-mode : Coldboot`) | yes (boot-01.txt:5, 424) | yes (boot-02.txt:5, 424) |
| Banner / `kernel status` | build 20261204034619, sha 94f8d160 (boot-01.txt:1067; cmds) | same (boot-02.txt:1067; cmds) |
| R1.0 eviction pipeline built | boot-01.txt:1298 | boot-02.txt:1298 |
| R1.1 `Models:` | `trained (xgb + mlp)` | `trained (xgb + mlp)` |
| R1.5 fastpath line | `eviction GPU fastpath dispatching (kind=EVICTION_QNET, 8 rows, first dispatch 620 us ...)` | same, 627 us |
| R1.6 `GPU dispatch:` | attempts 311, ok 1 (scores rejected 0), fallback 310 (rate-limited 310, oversize 0) | attempts 311, ok 1 (scores rejected 0), fallback 310 (rate-limited 310, oversize 0) |
| R1.3 note | `scaffold only` printed (policy still LRU when the toggle was set; `eviction policy mlp` came next, per the checklist order) | same |

Kexec-era reference (`docs/eviction.md:700-704`): 156 attempts, ok 1, 155
rate-limited. This run: 311 attempts, ok 1, 310 rate-limited on both
boots; the attempt count differs from the reference (not explained here).
R1.7 restore not sent (power cycle followed; not persistent).
