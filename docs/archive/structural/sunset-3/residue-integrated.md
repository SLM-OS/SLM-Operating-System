# Residue over the integrated tree: kexec words left after the sunset (#1252)

This record replaces `P2/residue.md` (written at the P2 head, before the
P3, P5 and integration commits changed kernel comments). It is keyed by
`file:line` at the integration-fix head `072a0f9e`
(`072a0f9ee760ad8f43337f1865f4df9873672ff9`, branch
`kexec-sunset/integ-fix-p2`), and ADR 0018 section 7 points here.

## Scan

Run from the worktree root at that head:

```
grep -rniE 'kexec|inherit|handoff_v1|helper channel|slmos-kexec' \
    kernel/ runtime/src host-tools/ CMakeLists.txt Makefile
```

**Not in this scan:** `scripts/`, `tools/`, `.github/`, `.claude/skills/`, the
top-level `*.md` files (`README.md`, `CLAUDE.md`) and `docs/`. Those were
checked separately:
- `docs/` and the CLAUDE.md files by the P5 sweeps (`P5/touched.md`);
- `scripts/` and `tools/` by P4 (`P4/refs.md`, integ-fix-p4);
- the rest by the integration critic's round 2 widened grep.

That grep found one defect, `README.md:18` ("Boots via kexec"), which is
fixed in the commit that adds this note. A re-run of
`grep -rniE kexec scripts tools .github .claude/skills ./*.md` without the
x86 and history lines leaves:
- the x86 kexec harness (`scripts/tests/verify-kexec-build.sh`, the
  `KEXEC_*` deploy knobs in `scripts/ci/build_matrix.py`);
- the dated `#1079` note in `scripts/test-jetson-uefi-layout.sh:322`;
- the root `CLAUDE.md` "History (kexec, removed in ADR 0018)" bullets;
- the `kexec/` reference-cache folder name.

**499 hit lines, one row each below.** Counts:
x86 harness 136, QEMU DIRECT 1, comment history 220, other 142, local handoff 0, unjustified 0.

The scanned files are the same at the commit that adds this record (it
changes only `docs/`), so the keys hold there too.

Cross-check, run at that head from the worktree root:

```
grep -rniE 'kexec|inherit|handoff_v1|helper channel|slmos-kexec' kernel/ runtime/src host-tools/ CMakeLists.txt Makefile | cut -d: -f1,2 | sort > /tmp/grep-keys
grep -oE '^[|] [^ |]+:[0-9]+ [|]' docs/archive/structural/sunset-3/residue-integrated.md | cut -d' ' -f2 | sort > /tmp/row-keys
wc -l < /tmp/grep-keys; wc -l < /tmp/row-keys; comm -3 /tmp/grep-keys /tmp/row-keys | wc -l
```

Result: 499 grep keys, 499 row keys, 0 lines in only one
of the two (0 hit lines missing from the table, 0 rows that are not a hit
line, no duplicates). The table was generated from the same grep by a
scratch classifier (rules by path and wording, plus five hand-read
overrides), and the class of every row outside `kernel/lib/` and the x86
files was then checked by reading the row in its paragraph.

## Classes

- **x86 harness**: the x86-64 kexec and bzImage builds (`make
  kernel-kexec`, `kernel-bzimage`, `kexec-verify`, `kexec-deploy`,
  `KEXEC_BUILD`, `kernel/arch/x86_64/`, the x86 linker scripts,
  `test_x86_boot.c`, the x86 sections of `kernel/CLAUDE.md`). Kept by ADR
  0018; out of scope of the sunset.
- **local handoff**: the `ga10b_channel_handoff` records the cold path
  builds and installs through `ga10b_bringup_install_handoff`.
  No row falls in this class at this head: no hit line is about a local
  handoff (the words the pattern matches are not on those lines).
- **QEMU DIRECT**: the non-UEFI arm (`BOOT_SOURCE_DIRECT`, the
  `*_NOT_UEFI` refusals) kept for QEMU `-kernel` loads and their tests.
- **comment history**: a comment that records the removed Jetson kexec
  path, or a measurement or root cause found on it, labelled as history
  on the line or in its paragraph ("former kexec boot", "removed in
  #1252", "ADR 0018", past tense), or a provenance citation of the
  deleted Linux helpers at `2d6d4d01`.
- **other**: not the kexec path: vendored libraries (lwIP, wolfSSL /
  wolfSSH "key exchange", Lua), priority inheritance (`pi_mutex`, #1103),
  and generic uses of "inherit".
- **unjustified**: a present-tense statement about the removed path with
  no history label. None remain: every row was read in its paragraph, and
  the lines found unlabelled while building this record were reworded on
  this branch (`3537021b`, `072a0f9e`) instead of being classified.

No row is live Jetson kexec code.

## Rows

| file:line | text | class | why |
|-----------|------|-------|-----|
| kernel/net/lwip_slm.c:1935 | `* 40.8 Mbit/s (UEFI) / 292 (kexec), board->host 3.6 / 4.0, with 700-6500` | comment history | continuation of a comment paragraph that is labelled as history (measurement or root cause found on the kexec path) |
| kernel/net/sys_arch.c:111 | `* lwIP entrypoints (cmd_ping, cmd_telnetd, cmd_net) inherit the` | other | generic "inherit" (firmware, register layout, test state, Rust trait defaults) |
| kernel/ai_accel/hailo/hailo_control.c:113 | `* mutex's wait queue and get priority inheritance for free.` | other | generic "inherit" (firmware, register layout, test state, Rust trait defaults) |
| kernel/ai_accel/hailo/hailo_control.c:999 | `* RPC callers FIFO; priority inheritance is automatic.` | other | generic "inherit" (firmware, register layout, test state, Rust trait defaults) |
| kernel/sched/smp.c:708 | `* kexec entry, #1252, the cores Linux offlined sat at the 115.2 MHz` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/sched/ai/ai_inference.c:286 | `* in all; measured on the former kexec boot), then g_sched_bringup` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/sched/sched.c:769 | `* a fresh boot (found on the former Jetson kexec boot). Telnet` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/sched/sched.c:889 | `* placement after the inheritance ends. A floor at or below the task's` | other | priority inheritance (pi_mutex, #1103) or generic "inherit" |
| kernel/sched/sched.c:915 | `* inherited through a pi_mutex (#1103).` | other | priority inheritance (pi_mutex, #1103) or generic "inherit" |
| kernel/sched/sched.c:928 | `* inherited through a pi_mutex is a floor on the result (#1103).` | other | priority inheritance (pi_mutex, #1103) or generic "inherit" |
| kernel/sched/sched.c:939 | `/* No deadline: the base priority, or the inherited floor if higher */` | other | priority inheritance (pi_mutex, #1103) or generic "inherit" |
| kernel/sched/preempt.c:170 | `* delivered in that window (found on the former Jetson kexec boot` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/sched/preempt.c:181 | `* enabled across the former kexec boot; Pi 5 boots via VC firmware` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/lib/lua/doc/manual.css:2 | `font-family: inherit ;` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua): generic "inherit" or SSH key exchange, not SLM-OS kexec |
| kernel/lib/lua/doc/manual.css:3 | `font-size: inherit ;` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua): generic "inherit" or SSH key exchange, not SLM-OS kexec |
| kernel/lib/lua/doc/manual.css:13 | `font-family: inherit ;` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua): generic "inherit" or SSH key exchange, not SLM-OS kexec |
| kernel/lib/lua/doc/lua.css:157 | `background-color: inherit ;` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua): generic "inherit" or SSH key exchange, not SLM-OS kexec |
| kernel/lib/lwip/doc/doxygen/lwip.Doxyfile:140 | `# If the INLINE_INHERITED_MEMB tag is set to YES, doxygen will show all` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua): generic "inherit" or SSH key exchange, not SLM-OS kexec |
| kernel/lib/lwip/doc/doxygen/lwip.Doxyfile:141 | `# inherited members of a class in the documentation of that class as if those` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua): generic "inherit" or SSH key exchange, not SLM-OS kexec |
| kernel/lib/lwip/doc/doxygen/lwip.Doxyfile:146 | `INLINE_INHERITED_MEMB  = NO` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua): generic "inherit" or SSH key exchange, not SLM-OS kexec |
| kernel/lib/lwip/doc/doxygen/lwip.Doxyfile:212 | `# If the INHERIT_DOCS tag is set to YES then an undocumented member inherits the` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua): generic "inherit" or SSH key exchange, not SLM-OS kexec |
| kernel/lib/lwip/doc/doxygen/lwip.Doxyfile:216 | `INHERIT_DOCS           = YES` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua): generic "inherit" or SSH key exchange, not SLM-OS kexec |
| kernel/lib/lwip/doc/doxygen/lwip.Doxyfile:327 | `# versus func(std::string) {}). This also make the inheritance and collaboration` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua): generic "inherit" or SSH key exchange, not SLM-OS kexec |
| kernel/lib/lwip/doc/doxygen/lwip.Doxyfile:342 | `# of private inheritance when no explicit protection keyword is present.` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua): generic "inherit" or SSH key exchange, not SLM-OS kexec |
| kernel/lib/lwip/doc/doxygen/lwip.Doxyfile:2188 | `# the class index. If set to NO, only the inherited external classes will be` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua): generic "inherit" or SSH key exchange, not SLM-OS kexec |
| kernel/lib/lwip/doc/doxygen/lwip.Doxyfile:2228 | `# If set to YES the inheritance and collaboration graphs will hide inheritance` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua): generic "inherit" or SSH key exchange, not SLM-OS kexec |
| kernel/lib/lwip/doc/doxygen/lwip.Doxyfile:2278 | `# each documented class showing the direct and indirect inheritance relations.` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua): generic "inherit" or SSH key exchange, not SLM-OS kexec |
| kernel/lib/lwip/doc/doxygen/lwip.Doxyfile:2287 | `# dependencies (inheritance, containment, and class references variables) of the` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua): generic "inherit" or SSH key exchange, not SLM-OS kexec |
| kernel/lib/lwip/doc/doxygen/lwip.Doxyfile:2301 | `# If the UML_LOOK tag is set to YES, doxygen will generate inheritance and` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua): generic "inherit" or SSH key exchange, not SLM-OS kexec |
| kernel/lib/lwip/doc/doxygen/lwip.Doxyfile:2322 | `# If the TEMPLATE_RELATIONS tag is set to YES then the inheritance and` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua): generic "inherit" or SSH key exchange, not SLM-OS kexec |
| kernel/lib/lwip/doc/doxygen/lwip.Doxyfile.cmake.in:140 | `# If the INLINE_INHERITED_MEMB tag is set to YES, doxygen will show all` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua): generic "inherit" or SSH key exchange, not SLM-OS kexec |
| kernel/lib/lwip/doc/doxygen/lwip.Doxyfile.cmake.in:141 | `# inherited members of a class in the documentation of that class as if those` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua): generic "inherit" or SSH key exchange, not SLM-OS kexec |
| kernel/lib/lwip/doc/doxygen/lwip.Doxyfile.cmake.in:146 | `INLINE_INHERITED_MEMB  = NO` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua): generic "inherit" or SSH key exchange, not SLM-OS kexec |
| kernel/lib/lwip/doc/doxygen/lwip.Doxyfile.cmake.in:212 | `# If the INHERIT_DOCS tag is set to YES then an undocumented member inherits the` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua): generic "inherit" or SSH key exchange, not SLM-OS kexec |
| kernel/lib/lwip/doc/doxygen/lwip.Doxyfile.cmake.in:216 | `INHERIT_DOCS           = YES` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua): generic "inherit" or SSH key exchange, not SLM-OS kexec |
| kernel/lib/lwip/doc/doxygen/lwip.Doxyfile.cmake.in:327 | `# versus func(std::string) {}). This also make the inheritance and collaboration` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua): generic "inherit" or SSH key exchange, not SLM-OS kexec |
| kernel/lib/lwip/doc/doxygen/lwip.Doxyfile.cmake.in:342 | `# of private inheritance when no explicit protection keyword is present.` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua): generic "inherit" or SSH key exchange, not SLM-OS kexec |
| kernel/lib/lwip/doc/doxygen/lwip.Doxyfile.cmake.in:2188 | `# the class index. If set to NO, only the inherited external classes will be` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua): generic "inherit" or SSH key exchange, not SLM-OS kexec |
| kernel/lib/lwip/doc/doxygen/lwip.Doxyfile.cmake.in:2228 | `# If set to YES the inheritance and collaboration graphs will hide inheritance` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua): generic "inherit" or SSH key exchange, not SLM-OS kexec |
| kernel/lib/lwip/doc/doxygen/lwip.Doxyfile.cmake.in:2278 | `# each documented class showing the direct and indirect inheritance relations.` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua): generic "inherit" or SSH key exchange, not SLM-OS kexec |
| kernel/lib/lwip/doc/doxygen/lwip.Doxyfile.cmake.in:2287 | `# dependencies (inheritance, containment, and class references variables) of the` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua): generic "inherit" or SSH key exchange, not SLM-OS kexec |
| kernel/lib/lwip/doc/doxygen/lwip.Doxyfile.cmake.in:2301 | `# If the UML_LOOK tag is set to YES, doxygen will generate inheritance and` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua): generic "inherit" or SSH key exchange, not SLM-OS kexec |
| kernel/lib/lwip/doc/doxygen/lwip.Doxyfile.cmake.in:2322 | `# If the TEMPLATE_RELATIONS tag is set to YES then the inheritance and` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua): generic "inherit" or SSH key exchange, not SLM-OS kexec |
| kernel/lib/lwip/test/unit/api/test_sockets.c:331 | `/* set s2 to non-blocking, not inherited from listener */` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua): generic "inherit" or SSH key exchange, not SLM-OS kexec |
| kernel/lib/lwip/src/core/tcp_in.c:703 | `/* inherit socket options */` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua): generic "inherit" or SSH key exchange, not SLM-OS kexec |
| kernel/lib/lwip/src/core/tcp_in.c:704 | `npcb->so_options = pcb->so_options & SOF_INHERITED;` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua): generic "inherit" or SSH key exchange, not SLM-OS kexec |
| kernel/lib/lwip/src/include/lwip/apps/snmp_scalar.h:53 | `/** inherited "base class" members */` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua): generic "inherit" or SSH key exchange, not SLM-OS kexec |
| kernel/lib/lwip/src/include/lwip/apps/snmp_scalar.h:89 | `/** inherited "base class" members */` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua): generic "inherit" or SSH key exchange, not SLM-OS kexec |
| kernel/lib/lwip/src/include/lwip/apps/snmp_core.h:228 | `/** inherited "base class" members */` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua): generic "inherit" or SSH key exchange, not SLM-OS kexec |
| kernel/lib/lwip/src/include/lwip/apps/snmp_core.h:245 | `/** inherited "base class" members */` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua): generic "inherit" or SSH key exchange, not SLM-OS kexec |
| kernel/lib/lwip/src/include/lwip/apps/snmp_table.h:61 | `/** inherited "base class" members */` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua): generic "inherit" or SSH key exchange, not SLM-OS kexec |
| kernel/lib/lwip/src/include/lwip/apps/snmp_table.h:107 | `/* inherited "base class" members */` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua): generic "inherit" or SSH key exchange, not SLM-OS kexec |
| kernel/lib/lwip/src/include/lwip/apps/snmp_threadsync.h:87 | `/* inherited "base class" members */` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua): generic "inherit" or SSH key exchange, not SLM-OS kexec |
| kernel/lib/lwip/src/include/lwip/ip.h:114 | `/* These flags are inherited (e.g. from a listen-pcb to a connection-pcb): */` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua): generic "inherit" or SSH key exchange, not SLM-OS kexec |
| kernel/lib/lwip/src/include/lwip/ip.h:115 | `#define SOF_INHERITED   (SOF_REUSEADDR\|SOF_KEEPALIVE)` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua): generic "inherit" or SSH key exchange, not SLM-OS kexec |
| kernel/lib/lwip/CHANGELOG:564 | `* snmp_structs.h, mib_structs.c, mib2.c: snmp: fixed ugly inheritance` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua): generic "inherit" or SSH key exchange, not SLM-OS kexec |
| kernel/lib/wolfssh/VENDOR.md:51 | `wolfcrypt/ directory (wolfSSH inherits the same user_settings` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua): generic "inherit" or SSH key exchange, not SLM-OS kexec |
| kernel/lib/wolfssh/include/wolfssh/internal.h:1108 | `MSGID_KEXECDH_INIT = 30,` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua): generic "inherit" or SSH key exchange, not SLM-OS kexec |
| kernel/lib/wolfssh/include/wolfssh/internal.h:1114 | `MSGID_KEXECDH_REPLY = 31,` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua): generic "inherit" or SSH key exchange, not SLM-OS kexec |
| kernel/lib/wolfssh/src/internal.c:4288 | `* This function also works as MSGID_KEXECDH_INIT (30). That message` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua): generic "inherit" or SSH key exchange, not SLM-OS kexec |
| kernel/lib/wolfssh/src/internal.c:11286 | `* It is also the funciton used for MSGID_KEXECDH_REPLY. The parameters` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua): generic "inherit" or SSH key exchange, not SLM-OS kexec |
| kernel/lib/wolfssh/src/internal.c:11289 | `* MSGID_KEXECDH_REPLY has K_S, the server'e ephemeral public key (Q_S),` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua): generic "inherit" or SSH key exchange, not SLM-OS kexec |
| kernel/lib/wolfssh/src/internal.c:11291 | `* H is calculated the same for KEXDH and KEXECDH, and has some exceptions` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua): generic "inherit" or SSH key exchange, not SLM-OS kexec |
| kernel/lib/wolfssh/src/internal.c:11955 | `msgId = MSGID_KEXECDH_INIT;` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua): generic "inherit" or SSH key exchange, not SLM-OS kexec |
| kernel/lib/wolfssh/src/internal.c:11961 | `msgId = MSGID_KEXECDH_INIT;` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua): generic "inherit" or SSH key exchange, not SLM-OS kexec |
| kernel/lib/wolfssh/src/internal.c:11967 | `msgId = MSGID_KEXECDH_INIT;` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua): generic "inherit" or SSH key exchange, not SLM-OS kexec |
| kernel/lib/wolfssh/src/internal.c:11973 | `msgId = MSGID_KEXECDH_INIT;` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua): generic "inherit" or SSH key exchange, not SLM-OS kexec |
| kernel/lib/wolfcrypt/include/wolfssl/ssl.h:635 | `unsigned int   inherit_flags;` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua): generic "inherit" or SSH key exchange, not SLM-OS kexec |
| kernel/lib/wolfcrypt/include/wolfssl/ssl.h:2173 | `WOLFSSL_API int wolfSSL_X509_VERIFY_PARAM_inherit(WOLFSSL_X509_VERIFY_PARAM *to,` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua): generic "inherit" or SSH key exchange, not SLM-OS kexec |
| kernel/lib/wolfcrypt/include/wolfssl/quic.h:86 | `* SSL instances derived from it will inherit this. Provides all callbacks` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua): generic "inherit" or SSH key exchange, not SLM-OS kexec |
| kernel/lib/wolfcrypt/src/wc_port.c:2145 | `if (tx_mutex_create(m, "wolfSSL Mutex", TX_NO_INHERIT) == 0)` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua): generic "inherit" or SSH key exchange, not SLM-OS kexec |
| kernel/lib/wolfcrypt/src/wc_port.c:2968 | `UINT32                  inheritVal = 1;` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua): generic "inherit" or SSH key exchange, not SLM-OS kexec |
| kernel/lib/wolfcrypt/src/wc_port.c:2974 | `M2MB_OS_MTX_SEL_CMD_INHERIT, inheritVal` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua): generic "inherit" or SSH key exchange, not SLM-OS kexec |
| kernel/lib/wolfcrypt/src/wc_port.c:3071 | `if (tx_mutex_create(&ready->mutex, "wolfSSL Lock", TX_INHERIT)` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua): generic "inherit" or SSH key exchange, not SLM-OS kexec |
| kernel/lib/wolfcrypt/src/hmac.c:304 | `* generated from that password can claim to inherit the needed security` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua): generic "inherit" or SSH key exchange, not SLM-OS kexec |
| kernel/lib/wolfcrypt/src/hmac.c:312 | `* passwords shall inherit a security strength of zero` | other | vendored third-party library (lwIP, wolfSSL/wolfSSH, Lua): generic "inherit" or SSH key exchange, not SLM-OS kexec |
| kernel/usb/class/cdc_ecm.c:790 | `* kexec boot, #309) gets` | comment history | continuation of a comment paragraph that is labelled as history (measurement or root cause found on the kexec path) |
| kernel/usb/core/usb_core.c:893 | `* on the former Jetson kexec path, #1252). Mirror Linux's more` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/CLAUDE.md:151 | `**Context-switch cost ledger:** a change to kernel/sched/, the context switch or the task lifecycle adds a row to docs/perf/context-switch.md (benc...` | comment history | labelled history of the removed Jetson kexec boot (ADR 0018) |
| kernel/CLAUDE.md:492 | `## x86-64 LAPIC post-kexec gotcha (April 2026)` | x86 harness | x86-64 section of kernel/CLAUDE.md (x86-64 LAPIC post-kexec gotcha (April 2026)) |
| kernel/CLAUDE.md:501 | `- **Kexec from Linux with x2APIC enabled:** Linux's` | x86 harness | x86-64 section of kernel/CLAUDE.md (x86-64 LAPIC post-kexec gotcha (April 2026)) |
| kernel/CLAUDE.md:520 | `PCH on recent Intel boards disables PIT channel 2 post-kexec and` | x86 harness | x86-64 section of kernel/CLAUDE.md (x86-64 LAPIC post-kexec gotcha (April 2026)) |
| kernel/CLAUDE.md:570 | `and SLM-OS post-kexec. That conclusion was based on **reading the` | x86 harness | x86-64 section of kernel/CLAUDE.md (x86-64 GA10x — SEC2 BROM aperture state (corrected April 2026)) |
| kernel/CLAUDE.md:610 | `the next post-kexec attempt — CPUCTL drops from 0x20 to 0x00. The` | x86 harness | x86-64 section of kernel/CLAUDE.md (x86-64 GA10x — SEC2 BROM aperture state (corrected April 2026)) |
| kernel/CLAUDE.md:822 | `the halt persisted with it fixed (3 of 20 Jetson kexec suite boots, before` | comment history | labelled history of the removed Jetson kexec boot (ADR 0018) |
| kernel/CLAUDE.md:832 | `tick. **#1207 on Jetson kexec (history, path removed in ADR 0018).** On` | comment history | labelled history of the removed Jetson kexec boot (ADR 0018) |
| kernel/CLAUDE.md:833 | `jetson-nano-2 kexec suite boots, listed free heads were zeroed 0x100000` | comment history | labelled history of the removed Jetson kexec boot (ADR 0018) |
| kernel/CLAUDE.md:835 | `where the inherited channel's first L2 flush ran. The inference (not` | comment history | labelled history of the removed Jetson kexec boot (ADR 0018) |
| kernel/CLAUDE.md:837 | `Linux's nvgpu freed before the kexec; ga10b_kexec_l2_flush_early() ran` | comment history | labelled history of the removed Jetson kexec boot (ADR 0018) |
| kernel/CLAUDE.md:838 | `that flush before pmm_init until the kexec path was removed. A` | comment history | labelled history of the removed Jetson kexec boot (ADR 0018) |
| kernel/CLAUDE.md:879 | `heap (kexec-tools placed it in the first free pages after the image on` | comment history | labelled history of the removed Jetson kexec boot (ADR 0018) |
| kernel/CLAUDE.md:880 | `the Jetson kexec path that ADR 0018 removed; UEFI leaves the Jetson DTB` | comment history | labelled history of the removed Jetson kexec boot (ADR 0018) |
| kernel/CLAUDE.md:913 | `- Coalescing enables larger allocations (run with the order-0 list drained; a Jetson kexec boot, removed in ADR 0018, had ~100 free single pages, w...` | comment history | labelled history of the removed Jetson kexec boot (ADR 0018) |
| kernel/drivers/bpmp/mrq.c:31 | `* transaction with its previous peer (on the former kexec boot, Linux). */` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/drivers/bpmp/bpmp.c:7 | `* MRQ round-trip on the former kexec boot (root causes: wrong IVC struct` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/drivers/bpmp/ivc.c:100 | `* from the boot firmware; written for the removed kexec entry, #1252):` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/drivers/bpmp/ivc.c:117 | `* removed kexec entry, Linux).` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/drivers/bpmp/hsp.c:56 | `* reliable on Jetson (found on the former kexec boot, #1252).` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/drivers/uart_tegra.c:110 | `* The firmware that ran before SLM-OS (UEFI; on the removed kexec` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/drivers/uart_tegra.c:193 | `* removed kexec entry, #1252).` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/drivers/uart_tegra.c:294 | `* returned stale data (measured on the removed kexec entry, #1252),` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/drivers/usb/xhci/xhci_attach.h:19 | `* kexec until it was re-plugged. It was removed with Jetson kexec boot` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/drivers/usb/xhci/xhci_device.c:48 | `* the former kexec path, #1252).` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/drivers/usb/xhci/xhci_device.c:878 | `* On the former kexec path (#1252) the first read` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/drivers/usb/xhci/xhci_device.c:1111 | `* On the former kexec path (#1252), after a Linux authorized=0,` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/drivers/usb/xhci/xhci_device.c:1112 | `* Tegra sometimes inherited the USB2 root port still enabled but` | comment history | paragraph opens "On the former kexec path (#1252)" |
| kernel/drivers/usb/xhci/xhci_device.c:1154 | `* On Tegra234 (measured on the former kexec path, #1252), the` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/drivers/usb/xhci/xhci_device.c:1215 | `* Linux had enumerated before a kexec; it was removed with Jetson` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/drivers/usb/xhci/xhci_device.c:1216 | `* kexec boot (#1252).` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/drivers/usb/xhci/xhci.c:277 | `* domains are up. First-hardware testing on the former kexec boot` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/drivers/usb/xhci/xhci.c:460 | `* DANGEROUS ON SLM-OS AT NS EL2 (found on the former kexec boot,` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/drivers/usb/xhci/xhci.c:530 | `* (That result was measured on the former kexec path, #1252.) It is` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/drivers/usb/xhci/xhci.c:723 | `* (On the former kexec path these were Linux's leftover pointers,` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/drivers/usb/xhci/xhci.c:1343 | `* kexec path (#1252, not retested after UEFI-direct boot):` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/drivers/usb/xhci/xhci.c:1357 | `*   kexec boot's Linux helper worked around with` | comment history | continuation of a comment paragraph that is labelled as history (measurement or root cause found on the kexec path) |
| kernel/drivers/usb/xhci/xhci.c:1363 | `*   kexec boot, from NS EL2, the aperture appeared readable at` | comment history | continuation of a comment paragraph that is labelled as history (measurement or root cause found on the kexec path) |
| kernel/drivers/usb/xhci/xhci.c:1496 | `* xhci_hcd_port_status call. (On the former kexec path, #1252, the` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/drivers/usb/xhci/xhci.c:1546 | `* jetson-nano-1 (former kexec boot) confirmed these reads are` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/drivers/camrtc/camrtc.c:274 | `* Found on the former kexec boot (#438; removed, #1252): Linux's` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/drivers/sdhci.c:1125 | `* sdhci driver inherits a powered card. For SLM-OS bare-metal handoff` | comment history | continuation of a comment paragraph that is labelled as history (measurement or root cause found on the kexec path) |
| kernel/kernel.ld:93 | `* orphan, ld put it after __data_end: the former kexec boot loaded` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/kernel.ld:119 | `* once just symbols outside any section, and the former kexec boot's` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/mm/pmm.c:638 | `* History: on jetson-nano-2 after a kexec (a boot path removed in #1252),` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/mm/pmm.c:645 | `* SLM-OS's first L2 flush; the kexec-only early flush that fixed it went` | comment history | continuation of a comment paragraph that is labelled as history (measurement or root cause found on the kexec path) |
| kernel/mm/pmm.c:646 | `* with the kexec boot. A header write lost to DC IVAC is ruled out on` | comment history | continuation of a comment paragraph that is labelled as history (measurement or root cause found on the kexec path) |
| kernel/mm/pmm.c:1039 | `* boots on the former kexec boot path). The head value is written only` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/mm/pmm.c:1265 | `* state the former kexec boot kept from Linux, went with that boot,` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/mm/pmm.c:1277 | `* published by the Linux-side helper of the former kexec boot, whose` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/mm/pmm.c:1280 | `* GMMU rebuild that consumed the list went with the kexec boot,` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/mm/pmm.c:1428 | `* RAM; UEFI leaves it above the heap; kexec-tools (the former Jetson` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/mm/pmm.c:1429 | `* kexec boot) put it in the first free pages after the kernel image,` | comment history | continuation of a comment paragraph that is labelled as history (measurement or root cause found on the kexec path) |
| kernel/mm/pmm.c:1676 | `* on the former Jetson kexec boot from Linux, issue #608).` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/mm/ncmem.c:146 | `* there now: it held the Linux -> SLM-OS kexec handoff blocks, and` | comment history | continuation of a comment paragraph that is labelled as history (measurement or root cause found on the kexec path) |
| kernel/mm/ncmem.c:148 | `* (devctx, input ctx, EP0 ring), all removed with Jetson kexec boot` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/mm/ncmem.c:167 | `* block from UEFI's identity map (on the former kexec boot, from` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/mm/ncmem.c:181 | `* former kexec path, #1252, it was the only pass).` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/mm/ncmem.c:186 | `* kexec handoff, Linux wrote it only through ioremap_wc, which arm64` | comment history | continuation of a comment paragraph that is labelled as history (measurement or root cause found on the kexec path) |
| kernel/kernel-jetson.ld:80 | `* orphan, ld put it after __data_end: the former kexec boot loaded` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/kernel-jetson.ld:106 | `* once just symbols outside any section, and the former kexec boot's` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/ipc/pi_mutex.c:2 | `* pi_mutex.c - Priority-Inheriting Mutex Implementation` | other | priority inheritance (pi_mutex, #1103) or generic "inherit" |
| kernel/ipc/pi_mutex.c:4 | `* Implements priority inheritance to prevent unbounded priority inversion.` | other | priority inheritance (pi_mutex, #1103) or generic "inherit" |
| kernel/ipc/pi_mutex.c:30 | `* Initialize a priority-inheriting mutex.` | other | priority inheritance (pi_mutex, #1103) or generic "inherit" |
| kernel/ipc/pi_mutex.c:48 | `* Raise task's inherited priority to at least priority. Guard held.` | other | priority inheritance (pi_mutex, #1103) or generic "inherit" |
| kernel/ipc/pi_mutex.c:57 | `static bool raise_inherited_priority(struct task *task, uint8_t priority)` | other | priority inheritance (pi_mutex, #1103) or generic "inherit" |
| kernel/ipc/pi_mutex.c:87 | `bool changed = raise_inherited_priority(owner, caller->effective_priority);` | other | priority inheritance (pi_mutex, #1103) or generic "inherit" |
| kernel/ipc/pi_mutex.c:106 | `* Acquire a priority-inheriting mutex.` | other | priority inheritance (pi_mutex, #1103) or generic "inherit" |
| kernel/ipc/pi_mutex.c:199 | `* Release the mutex. The inherited priority is dropped only when this was` | other | priority inheritance (pi_mutex, #1103) or generic "inherit" |
| kernel/ipc/pi_mutex.c:216 | `/* Drop the inherited priority with the last mutex held: what an` | other | priority inheritance (pi_mutex, #1103) or generic "inherit" |
| kernel/ipc/pi_mutex.c:271 | `raise_inherited_priority(best, t->effective_priority);` | other | priority inheritance (pi_mutex, #1103) or generic "inherit" |
| kernel/include/pmm_internal.h:21 | `* extents list of the former kexec boot's helper weights pool (removed with` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/include/pmm_internal.h:22 | `* Jetson kexec boot, #1252), not for the cold path's weights pool, which` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/include/pmm.h:82 | `* Linux's nvgpu left in DRAM across a Jetson kexec; that caller went` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/include/pmm.h:83 | `* with Jetson kexec boot, #1252.)` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/include/pmm.h:108 | `* former kexec boot's Linux helper published; that caller went` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/include/pmm.h:109 | `* with the kexec boot, #1252.) Calling` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/include/oplib_weights_pool.h:19 | `* a v8 channel handoff before kexec, staged through a Copy Engine` | comment history | continuation of a comment paragraph that is labelled as history (measurement or root cause found on the kexec path) |
| kernel/include/oplib_weights_pool.h:20 | `* bounce; that path was removed with Jetson kexec boot.` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/include/tegra234_clocks.h:113 | `* former kexec boot, where Linux's .shutdown() callback for` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/include/kbuf.h:9 | `* former Jetson kexec boot, with a multi-GB nvmap reservation) the` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/include/pcie.h:179 | `* Optional — backends that inherit programmed BARs from firmware` | other | generic "inherit" (firmware, register layout, test state, Rust trait defaults) |
| kernel/include/sched.h:68 | `* data after a Jetson kexec). Exposed only so tests can run it on a` | comment history | continuation of a comment paragraph that is labelled as history (measurement or root cause found on the kexec path) |
| kernel/include/sched.h:117 | `* Recompute task->effective_priority from its base, deadline and inherited` | other | priority inheritance (pi_mutex, #1103) or generic "inherit" |
| kernel/include/boot_entropy.h:5 | `* /chosen/kaslr-seed (kexec-tools did on the former Jetson kexec boot);` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/include/platform.h:227 | `* removed kexec entry Linux's 120 s watchdog kept running, #1252.)` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/include/platform.h:281 | `* on the removed kexec path, #1252.)` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/include/oplib_gpu_as.h:11 | `* Linux helper built before kexec, with mappings added to Linux's page` | comment history | continuation of a comment paragraph that is labelled as history (measurement or root cause found on the kexec path) |
| kernel/include/oplib_gpu_as.h:12 | `* tables, went with Jetson kexec boot, #1252.)` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/include/oplib_gpu_as.h:148 | `* clean. (The removed kexec pool was IOVMM-stitched and filled by the` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/include/pi_mutex.h:2 | `* pi_mutex.h - Priority-Inheriting Mutex for SLM-OS` | other | priority inheritance (pi_mutex, #1103) or generic "inherit" |
| kernel/include/pi_mutex.h:4 | `* Implements priority inheritance to prevent priority inversion.` | other | priority inheritance (pi_mutex, #1103) or generic "inherit" |
| kernel/include/pi_mutex.h:9 | `* while waiting, making priority inheritance meaningful.` | other | priority inheritance (pi_mutex, #1103) or generic "inherit" |
| kernel/include/pi_mutex.h:23 | `* Priority-inheriting mutex.` | other | priority inheritance (pi_mutex, #1103) or generic "inherit" |
| kernel/include/pi_mutex.h:26 | `* locker blocks on the mutex's wait queue (#93). The inherited priority` | other | priority inheritance (pi_mutex, #1103) or generic "inherit" |
| kernel/include/pi_mutex.h:29 | `* little longer than strictly needed, but never less. Inheritance is one` | other | priority inheritance (pi_mutex, #1103) or generic "inherit" |
| kernel/include/pi_mutex.h:49 | `* Initialize a priority-inheriting mutex.` | other | priority inheritance (pi_mutex, #1103) or generic "inherit" |
| kernel/include/pi_mutex.h:54 | `* Acquire a priority-inheriting mutex.` | other | priority inheritance (pi_mutex, #1103) or generic "inherit" |
| kernel/include/pi_mutex.h:64 | `* Try to acquire a priority-inheriting mutex without blocking.` | other | priority inheritance (pi_mutex, #1103) or generic "inherit" |
| kernel/include/pi_mutex.h:71 | `* Release a priority-inheriting mutex.` | other | priority inheritance (pi_mutex, #1103) or generic "inherit" |
| kernel/include/pi_mutex.h:73 | `* If this was the last PI mutex the owner holds, drops its inherited priority` | other | priority inheritance (pi_mutex, #1103) or generic "inherit" |
| kernel/include/pi_mutex.h:76 | `* inherited priority.` | other | priority inheritance (pi_mutex, #1103) or generic "inherit" |
| kernel/include/pi_mutex.h:93 | `* Returns: 1 if priority inheritance was applied, 0 otherwise.` | other | priority inheritance (pi_mutex, #1103) or generic "inherit" |
| kernel/include/camrtc.h:29 | `* RCE state found on the former kexec boot (verified live on` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/include/camrtc.h:37 | `* Linux's kexec .shutdown callback for tegra-camera-rtcpu` | comment history | continuation of a comment paragraph that is labelled as history (measurement or root cause found on the kexec path) |
| kernel/include/camrtc.h:184 | `* on the former kexec boot, where Linux disabled translation, and` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/include/ncmem.h:38 | `* ncmem_init). It once held the Linux -> SLM-OS kexec handoff blocks,` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/include/ncmem.h:40 | `* those went with Jetson kexec boot (#1252). One page stays reserved on` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/include/imx219_session.h:25 | `* inheriting mutex (pi_mutex). Every caller that reads or changes the` | other | generic "inherit" (firmware, register layout, test state, Rust trait defaults) |
| kernel/include/boot_source.h:9 | `* GPU via ga10b_cold.c #1088). Until the kexec sunset (#1252, ADR 0018)` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/include/boot_source.h:10 | `* Jetson could also be entered by kexec from Linux, with peripherals` | comment history | continuation of a comment paragraph that is labelled as history (measurement or root cause found on the kexec path) |
| kernel/include/boot_source.h:24 | `* firmware, x86-64 Multiboot2 and the x86 kexec lab harness) or UEFI` | comment history | continuation of a comment paragraph that is labelled as history (measurement or root cause found on the kexec path) |
| kernel/include/boot_source.h:40 | `* firmware, x86-64 multiboot2 (and the x86 kexec lab harness).` | comment history | continuation of a comment paragraph that is labelled as history (measurement or root cause found on the kexec path) |
| kernel/include/boot_source.h:56 | `* Supported entries (kexec sunset, #1252, ADR 0018). Jetson boots` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/include/boot_source.h:58 | `* the former kexec from Linux, or a value that is neither) is refused.` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/include/boot_source.h:60 | `* Pi 5 firmware and x86-64 Multiboot2 (including the x86 kexec lab` | comment history | continuation of a comment paragraph that is labelled as history (measurement or root cause found on the kexec path) |
| kernel/include/oplib_pool.h:27 | `* kexec path, #1252). Slot 0 holds the staged SASS bytes (more than` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/include/gpio_tegra.h:19 | `* earlier boot software leaves (written for the former kexec boot).` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/include/gpu_handoff.h:12 | `* slm_gpu_handoff_v1_t, a descriptor a pre-kexec L4T loader was to` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/include/gpu_handoff.h:13 | `* stage across the Linux -> SLM-OS kexec. That loader was never` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/include/gpu_handoff.h:14 | `* written, and the struct went with the Jetson kexec path (#1252).` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/include/task.h:185 | `/* Priority inherited through a pi_mutex (#1103), 0 when none. Kept` | other | priority inheritance (pi_mutex, #1103) or generic "inherit" |
| kernel/include/task.h:189 | `/* PI mutexes this task holds. The inherited priority is dropped only` | other | priority inheritance (pi_mutex, #1103) or generic "inherit" |
| kernel/include/oplib_cold.h:21 | `* (On the removed kexec path the library was mapped into the channel a` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/include/vmm.h:391 | `* so it inherits that contract — torn reads if a concurrent writer` | other | generic "inherit" (firmware, register layout, test state, Rust trait defaults) |
| kernel/include/tegra_cpufreq.h:16 | `* the removed kexec entry, #1252, Linux had offlined every CPU but the` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/include/tegra_cpufreq.h:61 | `* it at (on the removed kexec path, the cpufreq policy max that the` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/include/tegra_cpufreq.h:78 | `* NDIV for cpu ndiv <n> (#1204 diagnostic, kexec-sunset Phase 3 entry):` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/include/tegra_cpufreq.h:91 | `* after UEFI-direct boot; #1053 raised it on the removed kexec entry). Call` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/include/tegra_cpufreq.h:100 | `* UEFI-direct boots at the clock the removed kexec entry ran at` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/kernel-x86_64-kexec.ld:2 | `* kernel-x86_64-kexec.ld — SLM-OS x86-64 linker script, kexec variant.` | x86 harness | x86-64 kexec / bzImage entry, link layout or test, kept by ADR 0018 |
| kernel/kernel-x86_64-kexec.ld:7 | `* a kexec target — kexec-tools refuses to stage an ELF whose load` | x86 harness | x86-64 kexec / bzImage entry, link layout or test, kept by ADR 0018 |
| kernel/kernel-x86_64-kexec.ld:12 | `* KEXEC_BUILD=1 is passed to CMake.` | x86 harness | x86-64 kexec / bzImage entry, link layout or test, kept by ADR 0018 |
| kernel/kernel-x86_64-kexec.ld:24 | `/* Kernel loads at 512 MB (kexec destination well above running Linux). */` | x86 harness | x86-64 kexec / bzImage entry, link layout or test, kept by ADR 0018 |
| kernel/tests/test_pi_mutex.c:2 | `* test_pi_mutex.c - Priority Inheritance Mutex Tests` | other | priority inheritance (pi_mutex, #1103) or generic "inherit" |
| kernel/tests/test_pi_mutex.c:4 | `* Tests for priority inversion prevention via priority inheritance.` | other | priority inheritance (pi_mutex, #1103) or generic "inherit" |
| kernel/tests/test_pi_mutex.c:112 | `* Integration Tests: Priority Inheritance` | other | priority inheritance (pi_mutex, #1103) or generic "inherit" |
| kernel/tests/test_pi_mutex.c:123 | `* mutex's guard spinlock. Contended waiters and the inherited priority` | other | priority inheritance (pi_mutex, #1103) or generic "inherit" |
| kernel/tests/test_pi_mutex.c:147 | `* Regression tests: the inherited priority survives a re-queue (#1103)` | other | priority inheritance (pi_mutex, #1103) or generic "inherit" |
| kernel/tests/test_pi_mutex.c:270 | `* The holder's inherited priority must still be in effect after it has been` | other | priority inheritance (pi_mutex, #1103) or generic "inherit" |
| kernel/tests/test_pi_mutex.c:301 | `"inherited priority not dropped on unlock");` | other | priority inheritance (pi_mutex, #1103) or generic "inherit" |
| kernel/tests/test_pi_mutex.c:345 | `* A holder of two mutexes keeps the priority it inherited through the outer` | other | priority inheritance (pi_mutex, #1103) or generic "inherit" |
| kernel/tests/test_pi_mutex.c:400 | `"inherited priority not dropped on the last release");` | other | priority inheritance (pi_mutex, #1103) or generic "inherit" |
| kernel/tests/test_pi_mutex.c:470 | `"inherited priority not dropped on unlock");` | other | priority inheritance (pi_mutex, #1103) or generic "inherit" |
| kernel/tests/test_pi_mutex.c:474 | `* A new owner taking the mutex by hand-off inherits from the waiters still` | other | priority inheritance (pi_mutex, #1103) or generic "inherit" |
| kernel/tests/test_pi_mutex.c:545 | `"inherited priority not dropped on unlock");` | other | priority inheritance (pi_mutex, #1103) or generic "inherit" |
| kernel/tests/test_pi_mutex.c:634 | `UnityBegin("Priority Inheritance Mutex Tests");` | other | priority inheritance (pi_mutex, #1103) or generic "inherit" |
| kernel/tests/test_x86_boot.c:1060 | `* Before the fix, a new task inherited preempt_disabled=1 from the` | x86 harness | x86-64 kexec / bzImage entry, link layout or test, kept by ADR 0018 |
| kernel/tests/test_x86_boot.c:2087 | `* LAPIC x2APIC-inheritance + CPUID-based calibration tests` | x86 harness | x86-64 kexec / bzImage entry, link layout or test, kept by ADR 0018 |
| kernel/tests/test_x86_boot.c:2089 | `* Regression tests for the kexec post-handoff fixes:` | x86 harness | x86-64 kexec / bzImage entry, link layout or test, kept by ADR 0018 |
| kernel/tests/test_x86_boot.c:2092 | `*     state (fresh boot in xAPIC, kexec-inherited x2APIC, or fully` | x86 harness | x86-64 kexec / bzImage entry, link layout or test, kept by ADR 0018 |
| kernel/tests/test_x86_boot.c:2096 | `*     post-kexec can't hang the boot.` | x86 harness | x86-64 kexec / bzImage entry, link layout or test, kept by ADR 0018 |
| kernel/tests/test_x86_boot.c:2334 | `* after a synthetic x2APIC enable, exercising the kexec-recovery` | x86 harness | x86-64 kexec / bzImage entry, link layout or test, kept by ADR 0018 |
| kernel/tests/test_x86_boot.c:2354 | `* happen in real kexec. The idempotency case is the meaningful` | x86 harness | x86-64 kexec / bzImage entry, link layout or test, kept by ADR 0018 |
| kernel/tests/test_x86_boot.c:2403 | `* the exact "ID=255, version=0xff" symptom Linux's kexec-shutdown` | x86 harness | x86-64 kexec / bzImage entry, link layout or test, kept by ADR 0018 |
| kernel/tests/test_x86_boot.c:3108 | `* PR #268's post-kexec hardware experiment when gpu init returned` | x86 harness | x86-64 kexec / bzImage entry, link layout or test, kept by ADR 0018 |
| kernel/tests/test_x86_boot.c:3126 | `* shell has no way to drive gpu init and the kexec experiment` | x86 harness | x86-64 kexec / bzImage entry, link layout or test, kept by ADR 0018 |
| kernel/tests/test_x86_boot.c:3964 | `/* kexec x2APIC / CPUID calibration regression tests (PR #268) */` | x86 harness | x86-64 kexec / bzImage entry, link layout or test, kept by ADR 0018 |
| kernel/tests/test_passwd.c:51 | `* inheriting prior-test state. */` | other | generic "inherit" (firmware, register layout, test state, Rust trait defaults) |
| kernel/tests/test_harness.h:70 | `/* Priority inheritance mutex tests */` | other | generic "inherit" (firmware, register layout, test state, Rust trait defaults) |
| kernel/tests/test_ga10b_cold_pipelines.c:8 | `* removed with the kexec boot path in #1252: buffer sizes, cbuf layouts,` | comment history | test or harness comment recording the removed path or a test's provenance |
| kernel/tests/test_mpidr_lookup.c:141 | `* IRQs to NS-EL2, an inherited xudc IRQ delivered between the boot IRQ` | comment history | xudc IRQ Linux left pending on the former kexec boot (#750); test provenance |
| kernel/tests/test_syscall.c:704 | `* The #1079 failure came from state a kexec from Linux left on Jetson` | comment history | test or harness comment recording the removed path or a test's provenance |
| kernel/tests/test_ga10b_mnist_pipeline.c:7 | `* kexec boot path in #1252: cbuf layouts, buffer sizes, v7 ops and the` | comment history | test or harness comment recording the removed path or a test's provenance |
| kernel/tests/test_vmm.c:1160 | `* (0x5000) while the xHCI slot-3 kexec handoff lived at +0x1000..+0x5000;` | comment history | test or harness comment recording the removed path or a test's provenance |
| kernel/tests/test_vmm.c:1161 | `* that handoff was removed with Jetson kexec boot (#1252), so a value` | comment history | test or harness comment recording the removed path or a test's provenance |
| kernel/tests/test_scheduler.c:2363 | `*     kexec boot, QEMU; about 25,000 wake-ups of pdm_a and pdm_b) no` | comment history | test or harness comment recording the removed path or a test's provenance |
| kernel/tests/test_scheduler.c:4499 | `* Test (#1103): an AI decision taken while a task inherits a priority sets no` | other | priority inheritance (pi_mutex, #1103) or generic "inherit" |
| kernel/tests/test_scheduler.c:4503 | `static void test_ai_priority_action_skipped_while_inheriting(void)` | other | priority inheritance (pi_mutex, #1103) or generic "inherit" |
| kernel/tests/test_scheduler.c:4555 | `* Test (#1103): an inherited priority is a floor on every recompute, and only` | other | priority inheritance (pi_mutex, #1103) or generic "inherit" |
| kernel/tests/test_scheduler.c:4558 | `static void test_inherited_priority_is_floor_on_recompute(void)` | other | priority inheritance (pi_mutex, #1103) or generic "inherit" |
| kernel/tests/test_scheduler.c:4578 | `/* Missed deadline: CRITICAL beats the inherited HIGH. */` | other | priority inheritance (pi_mutex, #1103) or generic "inherit" |
| kernel/tests/test_scheduler.c:4584 | `/* Inheritance over: back to the base. */` | other | priority inheritance (pi_mutex, #1103) or generic "inherit" |
| kernel/tests/test_scheduler.c:4588 | `uint8_t after_inheritance = t->effective_priority;` | other | priority inheritance (pi_mutex, #1103) or generic "inherit" |
| kernel/tests/test_scheduler.c:4596 | `TEST_ASSERT_EQUAL_UINT8(TASK_PRIORITY_LOW, after_inheritance);` | other | priority inheritance (pi_mutex, #1103) or generic "inherit" |
| kernel/tests/test_scheduler.c:6600 | `* counters, which then held leftover data after kexec (the queues lived` | comment history | test or harness comment recording the removed path or a test's provenance |
| kernel/tests/test_scheduler.c:7257 | `RUN_TEST(test_inherited_priority_is_floor_on_recompute);` | other | priority inheritance (pi_mutex, #1103) or generic "inherit" |
| kernel/tests/test_scheduler.c:7326 | `RUN_TEST(test_ai_priority_action_skipped_while_inheriting);` | other | priority inheritance (pi_mutex, #1103) or generic "inherit" |
| kernel/tests/test_gpu.c:667 | `* on the former kexec boot path.` | comment history | test or harness comment recording the removed path or a test's provenance |
| kernel/tests/test_gpu.c:689 | `* Regression for: the Phase 5 Jetson crash found on the former kexec boot` | comment history | test or harness comment recording the removed path or a test's provenance |
| kernel/tests/test_gpu.c:706 | `* Three issues were found in April 2026 when SLM-OS was booted via kexec` | comment history | test or harness comment recording the removed path or a test's provenance |
| kernel/tests/test_gpu.c:713 | `*    kexec, gone with that path, never testable here)` | comment history | test or harness comment recording the removed path or a test's provenance |
| kernel/tests/test_gpu.c:720 | `* after a kexec from Linux, which left its timer and peripheral interrupts` | comment history | test or harness comment recording the removed path or a test's provenance |
| kernel/tests/test_gpu.c:750 | `* Regression for: UARTC LSR reads returning stale data, found after a kexec` | comment history | test or harness comment recording the removed path or a test's provenance |
| kernel/tests/test_pmm.c:245 | `* kexec boot (a path removed in #1252) had about a hundred such pages,` | comment history | test or harness comment recording the removed path or a test's provenance |
| kernel/tests/test_pmm.c:246 | `* left by the carve-outs for the GPU state it inherited, so both proofs` | comment history | paragraph labels the Jetson kexec boot as removed in #1252 |
| kernel/tests/test_pmm.c:247 | `* failed on every Jetson kexec` | comment history | test or harness comment recording the removed path or a test's provenance |
| kernel/tests/test_pmm.c:406 | `* The state the two tests above met after a Jetson kexec boot (#1109,` | comment history | test or harness comment recording the removed path or a test's provenance |
| kernel/tests/test_pmm.c:437 | `* list (the former Jetson kexec state; regression test for the #1109 failures` | comment history | test or harness comment recording the removed path or a test's provenance |
| kernel/tests/test_pmm.c:1324 | `* init that no free block overlaps it. Under the former Jetson kexec loader` | comment history | test or harness comment recording the removed path or a test's provenance |
| kernel/tests/test_pmm.c:1359 | `/* The layout the former Jetson kexec loader produced (#1244): blob starts below the (64 KB aligned) end of` | comment history | test or harness comment recording the removed path or a test's provenance |
| kernel/tests/test_pmm.c:1398 | `* firmware does and the former Jetson kexec loader did). */` | comment history | test or harness comment recording the removed path or a test's provenance |
| kernel/tests/test_pmm.c:1643 | `/* Clean up so a later test doesn't inherit a full table — defensive` | other | generic "inherit" (firmware, register layout, test state, Rust trait defaults) |
| kernel/tests/test_tegra_cpufreq.c:13 | `*     87 = 1113.6, 105 = 1344; after the former kexec boot (#1252) CPUs` | comment history | test or harness comment recording the removed path or a test's provenance |
| kernel/tests/test_tegra_cpufreq.c:79 | `/* Former kexec path (#1053): offlined core at the floor is raised to CPU 0.` | comment history | test or harness comment recording the removed path or a test's provenance |
| kernel/tests/test_tegra_cpufreq.c:92 | `* kexec clock (1344 MHz). Above the table (157, the PSCI request) and the` | comment history | test or harness comment recording the removed path or a test's provenance |
| kernel/tests/test_xhci_tegra.c:137 | `* since Linux often left the state workable on the former kexec` | comment history | test or harness comment recording the removed path or a test's provenance |
| kernel/tests/test_boot_entry.c:57 | `* kexec from Linux can produce it) and any unknown value are refused. */` | QEMU DIRECT | test of the non-UEFI (QEMU direct-load) arm |
| kernel/tests/test_blob_autoload.c:1814 | `* runs later inherited it: test_proactive_load_balance_redirect saw S5` | other | generic "inherit" (firmware, register layout, test state, Rust trait defaults) |
| kernel/tests/test_kernel_cmd.c:130 | `* test gets a fresh acquire path rather than inheriting a cached` | other | generic "inherit" (firmware, register layout, test state, Rust trait defaults) |
| kernel/tests/test_net.c:2581 | `* netif and reset state. A wedge required a full kexec.` | comment history | test or harness comment recording the removed path or a test's provenance |
| kernel/gpu/oplib_weights_pool.c:10 | `* + clean into the chunks. The kexec path's helper-published pool and` | comment history | continuation of a comment paragraph that is labelled as history (measurement or root cause found on the kexec path) |
| kernel/gpu/oplib_weights_pool.c:11 | `* its Copy Engine bounce staging were removed with Jetson kexec boot` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/gpu/oplib_dispatch.c:35 | `* kexec boot, #1252):` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/gpu/oplib_pool.c:12 | `* ga10b_vm). The kexec backend (Linux's page tables via ga10b_gmmu.c)` | comment history | continuation of a comment paragraph that is labelled as history (measurement or root cause found on the kexec path) |
| kernel/gpu/oplib_pool.c:13 | `* was removed with Jetson kexec boot (#1252).` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_cold_pipelines.h:10 | `* built on Linux (the Linux GPU helpers, removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01) kernel-side, in the VM` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_chan.h:6 | `* helper, removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01) made nvgpu` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_mnist_pipeline.h:6 | `* helper, removed with Jetson kexec boot (#1252); line references are` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_mnist_pipeline.h:7 | `* to it at 2d6d4d01) built before kexec when run with --preserve-for-kexec --qmd-pool (the v7` | comment history | continuation of a comment paragraph that is labelled as history (measurement or root cause found on the kexec path) |
| kernel/gpu/nvidia/ga10b_cold.c:1177 | `* Jetson kexec boot, #1252): shaders from the embedded operator library, weights from` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_mnist_pipeline.c:6 | `* is named: the Linux GPU helpers, removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01.` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_cold_pipelines.c:8 | `* scripts/gpu-launch-common.c: the Linux GPU helpers, removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01.` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_bringup.c:307 | `* GA10B inherits the TU104 usermode register layout, so the doorbell` | other | generic "inherit" (firmware, register layout, test state, Rust trait defaults) |
| kernel/gpu/nvidia/ga10b_bringup.c:514 | `* (On the removed kexec path a GMMU page-table walker scanned for` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_bringup.c:979 | `* the former kexec boot, went with that boot (#1252).` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_bringup.c:1125 | `* the DRAM scan that found it after a kexec were removed with Jetson` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_bringup.c:1126 | `* kexec boot (#1252).` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_bringup.c:1188 | `*      kexec boot until 2026-05-07.)` | comment history | continuation of a comment paragraph that is labelled as history (measurement or root cause found on the kexec path) |
| kernel/gpu/nvidia/ga10b_bringup.c:1192 | `*      of the former kexec boot).` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_bringup.c:1200 | `* producers went with Jetson kexec boot (#1252). */` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_bringup.c:1211 | `* DRAM before kexec, found by a DRAM scan removed with Jetson kexec` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_bringup.c:1390 | `* on the former kexec boot, where the channel outlived Linux);` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_bringup.c:1466 | `* launch passed a per-kernel value (removed with Jetson kexec boot,` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_bringup.c:1516 | `* inherits the trail.` | other | generic "inherit" (firmware, register layout, test state, Rust trait defaults) |
| kernel/gpu/nvidia/ga10b_bringup.c:1657 | `* former kexec boot) or a value from a non-channel fault. Without the` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_bringup.c:1681 | `* MMIO apertures or unmapped regions (seen on the former kexec` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_bringup.c:2435 | `* kexec boot). The bisect-E SM fault at PC =` | comment history | continuation of a comment paragraph that is labelled as history (measurement or root cause found on the kexec path) |
| kernel/gpu/nvidia/ga10b_bringup.c:2968 | `* kexec; they went with Jetson kexec boot, #1252.) */` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_channel_handoff.h:9 | `* find after a kexec; that path was removed with Jetson kexec boot` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_channel_handoff.h:69 | `* helpers of the former kexec boot` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_channel_handoff.h:126 | `* Zero on v2. Written by the former kexec boot's Linux helper` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_channel_handoff.h:145 | `* single-shot launch (removed with Jetson kexec boot, #1252). */` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_channel_handoff.h:164 | `* without re-running the former Linux launcher before a kexec);` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_channel_handoff.h:204 | `* kexec boot wrote only the first 232 bytes and left these` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_channel_handoff.h:206 | `* pages, but that was not guaranteed across kexec). The` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_channel_handoff.h:229 | `* Jetson kexec boot, #1252); no in-tree handoff writer sets it,` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_channel_handoff.h:276 | `* (removed with Jetson kexec boot, #1252; no in-tree writer).` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_channel_handoff.h:282 | `* PTEs covering the entire pool after a kexec (#788 Stage 4),` | comment history | continuation of a comment paragraph that is labelled as history (measurement or root cause found on the kexec path) |
| kernel/gpu/nvidia/ga10b_channel_handoff.h:302 | `* The kexec boot also reserved every extent's pages via the` | comment history | continuation of a comment paragraph that is labelled as history (measurement or root cause found on the kexec path) |
| kernel/gpu/nvidia/ga10b_channel_handoff.h:337 | `* Jetson kexec boot, #1252).` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_channel_handoff.h:341 | `* ctx state in DRAM that FECS could try to load after a kexec` | comment history | continuation of a comment paragraph that is labelled as history (measurement or root cause found on the kexec path) |
| kernel/gpu/nvidia/ga10b_channel_handoff.h:364 | `/* Cap on extents the former Linux helper published (kexec boot,` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_channel_handoff.h:380 | `* the former kexec boot's v6 helpers did) reads as MNIST. */` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_channel_handoff.h:393 | `/* One entry per op in a v5/v6 pipeline (the layout the former kexec` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_channel_handoff.h:639 | `*     single-shot dispatches, removed with Jetson kexec boot, #1252).` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_channel_handoff.h:710 | `* with Jetson kexec boot, #1252.)` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_qmd.h:9 | `* removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01.)` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_bringup.h:411 | `* Jetson kexec boot, #1252). */` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_bringup.h:482 | `* (The offset was chosen when the former kexec boot's Linux launcher` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_bringup.h:527 | `* handoffs a Linux helper wrote went with Jetson kexec boot, #1252.) */` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/gpu/nvidia/ga10b_qmd.c:5 | `* GPU helper, removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01), ported` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/arch/x86_64/cpuid.h:4 | `* Both lapic.c and timer_x86.c need CPUID for their post-kexec` | x86 harness | x86-64 kexec / bzImage entry, link layout or test, kept by ADR 0018 |
| kernel/arch/x86_64/x86_lapic_consts.h:23 | `* but short enough that a kexec-disabled PIT can't hang boot. Used` | x86 harness | x86-64 kexec / bzImage entry, link layout or test, kept by ADR 0018 |
| kernel/arch/x86_64/trampoline32.S:18 | `/* Multiboot v1 (the older format) — added for kexec-tools which has` | x86 harness | x86-64 kexec / bzImage entry, link layout or test, kept by ADR 0018 |
| kernel/arch/x86_64/trampoline32.S:40 | `* Explicit MULTIBOOT_HEADER_TAG_ENTRY_ADDRESS (type=3) points kexec` | x86 harness | x86-64 kexec / bzImage entry, link layout or test, kept by ADR 0018 |
| kernel/arch/x86_64/trampoline32.S:41 | `* at _start. Without it, kexec-tools' multiboot2-x86 loader falls` | x86 harness | x86-64 kexec / bzImage entry, link layout or test, kept by ADR 0018 |
| kernel/arch/x86_64/trampoline32.S:43 | `* paths (purgatory, older kexec-tools builds) reportedly ignore` | x86 harness | x86-64 kexec / bzImage entry, link layout or test, kept by ADR 0018 |
| kernel/arch/x86_64/trampoline32.S:48 | `/* Multiboot v1 header comes first so kexec's multiboot-x86 loader` | x86 harness | x86-64 kexec / bzImage entry, link layout or test, kept by ADR 0018 |
| kernel/arch/x86_64/trampoline32.S:50 | `* KiB). GRUB and kexec --type=multiboot2-x86 continue to find the` | x86 harness | x86-64 kexec / bzImage entry, link layout or test, kept by ADR 0018 |
| kernel/arch/x86_64/trampoline32.S:95 | `* left in a usable state by the previous bootloader (kexec may` | x86 harness | x86-64 kexec / bzImage entry, link layout or test, kept by ADR 0018 |
| kernel/arch/x86_64/rng.c:12 | `* is QEMU + test-pc for SEC2 inheritance experiments. RDRAND is wired` | x86 harness | x86-64 kexec / bzImage entry, link layout or test, kept by ADR 0018 |
| kernel/arch/x86_64/bzimage_entry.S:6 | `* at phys KERNEL_PHYS + 0x200 = 0x20000200 — kexec-tools'` | x86 harness | x86-64 kexec / bzImage entry, link layout or test, kept by ADR 0018 |
| kernel/arch/x86_64/bzimage_entry.S:12 | `*   CS     : 0x10 — flat 4 GB exec/read, L=1 (kexec boot GDT)` | x86 harness | x86-64 kexec / bzImage entry, link layout or test, kept by ADR 0018 |
| kernel/arch/x86_64/bzimage_entry.S:13 | `*   DS/ES/SS: 0x18 — flat 4 GB r/w (kexec boot GDT)` | x86 harness | x86-64 kexec / bzImage entry, link layout or test, kept by ADR 0018 |
| kernel/arch/x86_64/bzimage_entry.S:19 | `* uses trampoline32.S to transition to long mode), kexec hands us a` | x86 harness | x86-64 kexec / bzImage entry, link layout or test, kept by ADR 0018 |
| kernel/arch/x86_64/bzimage_entry.S:33 | `* entry64 keeps the kexec and GRUB paths converged at the earliest` | x86 harness | x86-64 kexec / bzImage entry, link layout or test, kept by ADR 0018 |
| kernel/arch/x86_64/bzimage_entry.S:77 | `/* Clear multiboot_ptr — no Multiboot info in kexec handoff. */` | x86 harness | x86-64 kexec / bzImage entry, link layout or test, kept by ADR 0018 |
| kernel/arch/x86_64/platform_x86.c:139 | `* The bzImage kexec entry (bzimage_entry.S) is the first such` | x86 harness | x86-64 kexec / bzImage entry, link layout or test, kept by ADR 0018 |
| kernel/arch/x86_64/timer_x86.c:111 | `* kexec handoffs); fall back to PIT with a bounded timeout` | x86 harness | x86-64 kexec / bzImage entry, link layout or test, kept by ADR 0018 |
| kernel/arch/x86_64/timer_x86.c:131 | `* ch2 never fires (kexec-inherited disabled PIT). */` | x86 harness | x86-64 kexec / bzImage entry, link layout or test, kept by ADR 0018 |
| kernel/arch/x86_64/lapic.c:117 | `* kexec'd from a Linux that had x2APIC enabled — Linux's` | x86 harness | x86-64 kexec / bzImage entry, link layout or test, kept by ADR 0018 |
| kernel/arch/x86_64/lapic.c:174 | `* Mask every LVT entry that could carry a stale vector inherited from` | x86 harness | x86-64 kexec / bzImage entry, link layout or test, kept by ADR 0018 |
| kernel/arch/x86_64/lapic.c:252 | `* kexec time (Linux enables x2APIC on all CPUs) stays there` | x86 harness | x86-64 kexec / bzImage entry, link layout or test, kept by ADR 0018 |
| kernel/arch/x86_64/lapic.c:386 | `* works across kexec handoffs); falls back to a PIT-based busy-wait` | x86 harness | x86-64 kexec / bzImage entry, link layout or test, kept by ADR 0018 |
| kernel/arch/x86_64/lapic.c:389 | `* channel 2 (seen on recent Intel PCHs post-kexec) can't hang the` | x86 harness | x86-64 kexec / bzImage entry, link layout or test, kept by ADR 0018 |
| kernel/arch/x86_64/lapic.c:426 | `* Without this cap, a kexec-inherited disabled PIT hangs the` | x86 harness | x86-64 kexec / bzImage entry, link layout or test, kept by ADR 0018 |
| kernel/arch/x86_64/lapic.c:439 | `"(likely disabled by chipset post-kexec)\n");` | x86 harness | x86-64 kexec / bzImage entry, link layout or test, kept by ADR 0018 |
| kernel/arch/arm64/exceptions.c:392 | `* cannot storm us (found on the former kexec boot: a stale` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/arch/arm64/rng.c:10 | `* QEMU TCG does not implement FEAT_RNG either; QEMU KVM inherits the` | other | generic "inherit" (firmware, register layout, test state, Rust trait defaults) |
| kernel/arch/arm64/boot.S:54 | `* kexec-tools, which the former Jetson kexec` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/arch/arm64/boot.S:420 | `* kexec entry because peripheral clocks/power were not configured` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/arch/arm64/boot.S:501 | `* inheriting the firmware default.` | other | generic "inherit" (firmware, register layout, test state, Rust trait defaults) |
| kernel/arch/arm64/boot.S:777 | `* Previous tests (on the removed kexec entry, #1252) confirmed:` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/arch/arm64/boot.S:856 | `* vectors. (Added for stale Linux timer IRQs on the removed kexec` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/arch/arm64/boot.S:892 | `* History (#1079): the removed Linux kexec entry (#1252) reached here` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/arch/arm64/boot.S:943 | `* kexec entry, stale Linux timers and peripherals, #1252) must not be` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/src/shell.c:179 | `* gpu init from PR #268's kexec-inheritance experiment until` | comment history | continuation of a comment paragraph that is labelled as history (measurement or root cause found on the kexec path) |
| kernel/src/shell.c:246 | `* priority-inheriting mutex is correct here because (a) a slow mutating` | other | generic "inherit" (firmware, register layout, test state, Rust trait defaults) |
| kernel/src/coherency.c:1102 | `* docs/archive/coherency-gauntlet/c2-hw/jetson-kexec-neg-run1-contaminated.txt).` | comment history | continuation of a comment paragraph that is labelled as history (measurement or root cause found on the kexec path) |
| kernel/src/shell_sys.c:302 | `* cpu ndiv 105 for the old kexec-boot clock (1344 MHz).` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/src/shell_sys.c:7359 | `* through Linux's page tables after a kexec, was removed` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/src/shell_sys.c:11094 | `*                   for Linux's link on the former kexec boot.)` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/src/shell_sys.c:11429 | `*      kexec boot instead needed Linux's IMX219-A DT overlay to have` | comment history | continuation of a comment paragraph that is labelled as history (measurement or root cause found on the kexec path) |
| kernel/src/shell_sys.c:11685 | `* Expected output on a working setup (captured on the former kexec` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/src/main.c:197 | `* kexec boot, where Linux left them in use):` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/src/main.c:216 | `* a kexec from Linux) stays halted instead of being reset.` | comment history | continuation of a comment paragraph that is labelled as history (measurement or root cause found on the kexec path) |
| kernel/src/main.c:443 | `* free-list block heads (seen on the former Jetson kexec boot, #608).` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/src/main.c:510 | `* owner (#750 was Linux's xudc IRQ 198 on the old Jetson kexec path) is taken` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/src/slm_ffi.c:697 | `*   ~300 ms one-time on first call (measured on the old kexec` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/src/slm_ffi.c:698 | `*           inherit path: inherit + channel scan + uart_printf).` | comment history | continuation of a comment paragraph that is labelled as history (measurement or root cause found on the kexec path) |
| kernel/src/slm_ffi.c:797 | `* inherited from Linux (where #644's L2 evict also went); it was` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/src/slm_ffi.c:1010 | `* inherited from Linux; kept on the cold channel (#1252, D1). Cost:` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/src/slm_ffi.c:1987 | `* kexec handoff was the other source; it went with Jetson kexec boot,` | comment history | labels the removed Jetson kexec path as history (#1252) |
| kernel/src/tcp_telemetry_server.c:863 | `* known baseline rather than inheriting drift from earlier tests` | other | generic "inherit" (firmware, register layout, test state, Rust trait defaults) |
| kernel/src/dtb_x86_stub.c:5 | `* via Multiboot2 / Linux kexec and gets memory + boot info from the GRUB` | x86 harness | x86-64 kexec / bzImage entry, link layout or test, kept by ADR 0018 |
| kernel/kernel-x86_64-bzimage.ld:4 | `* Same memory layout as kernel-x86_64-kexec.ld (load at 0x20000000 —` | x86 harness | x86-64 kexec / bzImage entry, link layout or test, kept by ADR 0018 |
| kernel/kernel-x86_64-bzimage.ld:5 | `* clear of the running Ubuntu kernel at kexec time) but places a` | x86 harness | x86-64 kexec / bzImage entry, link layout or test, kept by ADR 0018 |
| kernel/kernel-x86_64-bzimage.ld:7 | `* base. kexec-tools' bzImage64 loader jumps to load_addr + 0x200` | x86 harness | x86-64 kexec / bzImage entry, link layout or test, kept by ADR 0018 |
| kernel/kernel-x86_64-bzimage.ld:13 | `* implication, KEXEC_BUILD=1 or compatible load address). Neither the` | x86 harness | x86-64 kexec / bzImage entry, link layout or test, kept by ADR 0018 |
| kernel/kernel-x86_64-bzimage.ld:14 | `* bare-metal UEFI path (kernel-x86_64.ld) nor the Multiboot2 kexec` | x86 harness | x86-64 kexec / bzImage entry, link layout or test, kept by ADR 0018 |
| kernel/kernel-x86_64-bzimage.ld:15 | `* path (kernel-x86_64-kexec.ld) is affected.` | x86 harness | x86-64 kexec / bzImage entry, link layout or test, kept by ADR 0018 |
| kernel/kernel-x86_64-bzimage.ld:22 | `/* Same as kexec: load high to clear running-Linux memory. */` | x86 harness | x86-64 kexec / bzImage entry, link layout or test, kept by ADR 0018 |
| kernel/kernel-x86_64-bzimage.ld:29 | `/* Multiboot header — unused by kexec (it reads the bzImage` | x86 harness | x86-64 kexec / bzImage entry, link layout or test, kept by ADR 0018 |
| kernel/kernel-x86_64-bzimage.ld:50 | `* the kexec / bare-metal builds. */` | x86 harness | x86-64 kexec / bzImage entry, link layout or test, kept by ADR 0018 |
| kernel/kernel-x86_64-bzimage.ld:102 | `* the first 0x200 bytes of the image, because kexec-tools'` | x86 harness | x86-64 kexec / bzImage entry, link layout or test, kept by ADR 0018 |
| runtime/src/ml/xgb_tree.rs:637 | `/// graphs (e.g. the cyclic-tree fallback test inherited from` | other | generic "inherit" (firmware, register layout, test state, Rust trait defaults) |
| runtime/src/ml/xgb_tree.rs:690 | `/// Inherited from runtime_xgboost.rs (PR #465). A` | other | generic "inherit" (firmware, register layout, test state, Rust trait defaults) |
| runtime/src/lib.rs:3086 | `// FirstCandidatePolicy — it inherits the default impl.` | other | generic "inherit" (firmware, register layout, test state, Rust trait defaults) |
| runtime/src/mm/eviction/tracker.rs:23 | `//! visibility inherits from that lock, which uses Acquire/Release` | other | generic "inherit" (firmware, register layout, test state, Rust trait defaults) |
| runtime/src/inference/gpu_slm.rs:5 | `//! first read a channel handoff staged by a Linux helper before kexec;` | comment history | continuation of a comment paragraph that is labelled as history (measurement or root cause found on the kexec path) |
| runtime/src/inference/gpu_slm.rs:6 | `//! that parser went with Jetson kexec boot, #1252.)` | comment history | labels the removed Jetson kexec path as history (#1252) |
| runtime/src/inference/gpu_slm.rs:74 | `/// staged handoff page of the removed kexec path, #1252.)` | comment history | labels the removed Jetson kexec path as history (#1252) |
| runtime/src/slm/registry.rs:1140 | `/// "staged in the weights pool" messages were for the kexec per-op weights` | comment history | labels the removed Jetson kexec path as history (#1252) |
| runtime/src/slm/registry.rs:1141 | `/// pool, removed with Jetson kexec boot, #1252.)` | comment history | labels the removed Jetson kexec path as history (#1252) |
| runtime/src/slm/registry.rs:1566 | `/// messages went with the kexec weights pool (#1252).` | comment history | labels the removed Jetson kexec path as history (#1252) |
| runtime/src/slm/registry.rs:1575 | `/// The assertions kept from the deleted kexec_reports_per_op_staging.` | comment history | continuation of a comment paragraph that is labelled as history (measurement or root cause found on the kexec path) |
| runtime/src/slm/output_check.rs:4 | `//! Phase 2 of the kexec sunset (#1252) measured the GPU program's speed` | comment history | labels the removed Jetson kexec path as history (#1252) |
| host-tools/hailort-vm/guest-scripts/00-determinism.sh:46 | `# Pin every default IRQ to CPU 0. New IRQs created post-boot also inherit this.` | other | generic "inherit" (firmware, register layout, test state, Rust trait defaults) |
| host-tools/gsp-harness/test_ga10b_bringup.c:814 | `* the kexec inherit step, removed with Jetson kexec boot, #1252;` | comment history | test or harness comment recording the removed path or a test's provenance |
| host-tools/gsp-harness/test_ga10b_bringup.c:979 | `* kexec hand-off scan removed in #1252 was its caller). */` | comment history | test or harness comment recording the removed path or a test's provenance |
| host-tools/gsp-harness/test_ga10b_bringup.c:1013 | `* errors) have a zero inst_block_phys. The kexec hand-off scanner` | comment history | test or harness comment recording the removed path or a test's provenance |
| host-tools/gsp-harness/test_ga10b_bringup.c:2116 | `* helper, removed with the kexec boot path (#1252); this harness is now` | comment history | test or harness comment recording the removed path or a test's provenance |
| host-tools/gsp-harness/test_ga10b_bringup.c:2760 | `* the redundant set_input + pre-launch evicts; the inherit call` | comment history | the inherit call, which the next line says went with Jetson kexec boot |
| host-tools/gsp-harness/test_ga10b_bringup.c:2761 | `* (ga10b_bringup_inherit, #596 race) went with Jetson kexec boot` | comment history | test or harness comment recording the removed path or a test's provenance |
| host-tools/gsp-harness/test_ga10b_bringup.c:2827 | `* went with Jetson kexec boot, #1252.) */` | comment history | test or harness comment recording the removed path or a test's provenance |
| CMakeLists.txt:577 | `# Three x86-64 layouts — KEXEC_BUILD and BZIMAGE_BUILD are mutually` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| CMakeLists.txt:578 | `# exclusive (the Makefile's kernel-kexec and kernel-bzimage targets` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| CMakeLists.txt:583 | `#   entry stub at file offset 0x200 (where kexec's bzImage64` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| CMakeLists.txt:586 | `# * KEXEC_BUILD=1 — link at 0x20000000 for Multiboot2 kexec` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| CMakeLists.txt:587 | `#   handoff (old kexec_load syscall). No bzImage stub.` | comment history | build comment labelling the removed Jetson kexec boot (#1252) |
| CMakeLists.txt:590 | `if(KEXEC_BUILD AND BZIMAGE_BUILD)` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| CMakeLists.txt:592 | `"KEXEC_BUILD and BZIMAGE_BUILD are mutually exclusive. "` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| CMakeLists.txt:593 | `"BZIMAGE_BUILD already implies the kexec load address; "` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| CMakeLists.txt:600 | `elseif(KEXEC_BUILD)` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| CMakeLists.txt:601 | `set(LINKER_SCRIPT ${CMAKE_SOURCE_DIR}/kernel/kernel-x86_64-kexec.ld)` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| CMakeLists.txt:602 | `message(STATUS "X86_64 KEXEC_BUILD=1: linking at 0x20000000 for kexec")` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| CMakeLists.txt:1474 | `# section at exactly KERNEL_PHYS + 0x200 — where kexec's bzImage64` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| CMakeLists.txt:1492 | `# On the former Jetson kexec boot (removed in #1252), PIE's` | comment history | build comment labelling the removed Jetson kexec boot (#1252) |
| CMakeLists.txt:2120 | `# Inherit CMAKE_C_STANDARD (set to 23 above) via CMake's per-target` | other | generic "inherit" (build settings, CMake target properties) |
| CMakeLists.txt:2145 | `# Optimization level inherits from CMAKE_BUILD_TYPE (Debug → -O0,` | other | generic "inherit" (build settings, CMake target properties) |
| CMakeLists.txt:2148 | `# / nanopb sibling libraries already inherit, so match that pattern.` | other | generic "inherit" (build settings, CMake target properties) |
| Makefile:120 | `# (kernel, kexec, bzImage, test) passes this one variable, and` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:216 | `KERNEL_KEXEC_BUILD_LOCK   := $(BUILD_DIR)/.kernel-kexec.lock` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:325 | `KERNEL_KEXEC_CMAKE_ARGS   = $(KERNEL_COMMON_CMAKE_ARGS) -DKEXEC_BUILD=1 $(EXTRA_KERNEL_CMAKE_ARGS)` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:332 | `# inherits a cached filter.` | other | generic "inherit" (build settings, CMake target properties) |
| Makefile:340 | `KERNEL_KEXEC_BUILD_SIGNATURE   = $(strip $(KERNEL_KEXEC_CMAKE_ARGS))` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:655 | `# kernel-kexec: X86_64-only parallel build of slmos.elf linked at` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:656 | `# 0x20000000 (for Linux→SLM-OS kexec). Uses a separate build directory` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:658 | `KERNEL_KEXEC_BUILD_DIR := $(BUILD_DIR)/kernel-kexec` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:659 | `KERNEL_KEXEC_ELF := $(KERNEL_KEXEC_BUILD_DIR)/slmos.elf` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:661 | `.PHONY: kernel-kexec` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:662 | `kernel-kexec:` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:664 | `@echo "kernel-kexec requires PLATFORM=X86_64 (got $(PLATFORM))"; exit 1` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:667 | `@flock --verbose $(KERNEL_KEXEC_BUILD_LOCK) \` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:668 | `$(MAKE) --no-print-directory _kernel-kexec-build` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:670 | `.PHONY: _kernel-kexec-build` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:671 | `_kernel-kexec-build: runtime kernel-kexec-config-check` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:672 | `@test -f $(KERNEL_KEXEC_BUILD_DIR)/Makefile \|\| $(MAKE) --no-print-directory $(KERNEL_KEXEC_BUILD_DIR)/Makefile` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:673 | `@echo "Building kernel (kexec variant, link address 0x20000000)..."` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:674 | `$(CMAKE) --build $(KERNEL_KEXEC_BUILD_DIR)` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:675 | `@echo "kexec ELF: $(KERNEL_KEXEC_ELF)"` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:677 | `.PHONY: kernel-kexec-config-check` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:678 | `kernel-kexec-config-check:` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:679 | `$(call kernel_config_check,Kernel kexec,$(KERNEL_KEXEC_BUILD_DIR),$(KERNEL_KEXEC_BUILD_SIGNATURE))` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:681 | `$(KERNEL_KEXEC_BUILD_DIR)/Makefile:` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:682 | `@echo "Configuring kexec kernel build..."` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:683 | `$(CMAKE) -G "Unix Makefiles" -B $(KERNEL_KEXEC_BUILD_DIR) \` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:684 | `$(KERNEL_KEXEC_CMAKE_ARGS) \` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:687 | `.PHONY: kernel-kexec-clean` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:688 | `kernel-kexec-clean:` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:689 | `@echo "Cleaning kexec kernel build..."` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:690 | `rm -rf $(KERNEL_KEXEC_BUILD_DIR)` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:720 | `# Verify the kexec-build scaffolding is structurally intact. Checks the` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:721 | `# kexec ELF is linked at 0x20000000, both MB1 and MB2 headers are` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:724 | `# validates the bzImage wrapper (setup_header fields kexec-tools'` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:727 | `.PHONY: kexec-verify` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:728 | `kexec-verify:` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:730 | `@echo "kexec-verify requires PLATFORM=X86_64 (got $(PLATFORM))"; exit 1` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:732 | `@scripts/tests/verify-kexec-build.sh` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:759 | `# around the kernel. Used as the third kexec loader path alongside` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:762 | `# kexec-tools' most thoroughly-tested x86 loader; this target is the` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:802 | `# Deploy + kexec SLM-OS onto a running Linux on test-pc. Alternative` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:804 | `# → power_cycle), used when SEC2 needs to inherit its nouveau-unlocked` | x86 harness | x86-64 kexec-deploy target (SEC2 unlock on test-pc), kept by ADR 0018 |
| Makefile:808 | `#   KEXEC_MODE=mb2\|bzimage  — loader flavour (default mb2 = multiboot2).` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:810 | `#                             kexec-linked ELF into a Linux bzImage so` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:811 | `#                             kexec-tools' --type=bzImage loader accepts` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:813 | `#   KEXEC_HOST=user@ip      — override default test-pc SSH target.` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:814 | `#   KEXEC_NO_EXEC=1         — scp the artefact but don't fire kexec.` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:816 | `# kexec-deploy depends on the kernel target matching KEXEC_MODE so the` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:819 | `# KEXEC_MODE in the environment shouldn't break unrelated targets` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:821 | `KEXEC_MODE ?= mb2` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:823 | `ifneq (,$(filter kexec-deploy,$(MAKECMDGOALS)))` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:824 | `ifeq ($(KEXEC_MODE),bzimage)` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:825 | `KEXEC_DEPLOY_DEP := kernel-bzimage` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:826 | `KEXEC_DEPLOY_ARGS := --mode bzimage --bzimage $(KERNEL_BZIMAGE)` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:827 | `KEXEC_DEPLOY_BUILD_DIR := $(KERNEL_BZIMAGE_BUILD_DIR)` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:828 | `else ifeq ($(KEXEC_MODE),mb2)` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:829 | `KEXEC_DEPLOY_DEP := kernel-kexec` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:830 | `KEXEC_DEPLOY_ARGS := --mode mb2 --elf $(KERNEL_KEXEC_ELF)` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:831 | `KEXEC_DEPLOY_BUILD_DIR := $(KERNEL_KEXEC_BUILD_DIR)` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:833 | `$(error KEXEC_MODE must be 'mb2' or 'bzimage' (got '$(KEXEC_MODE)'))` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:837 | `.PHONY: kexec-deploy` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:838 | `kexec-deploy: $(KEXEC_DEPLOY_DEP)` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:840 | `@echo "kexec-deploy requires PLATFORM=X86_64 (got $(PLATFORM))"; exit 1` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:842 | `@KERNEL_BUILD_DIR=$(KEXEC_DEPLOY_BUILD_DIR) \` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:843 | `scripts/x86-kexec-deploy.sh \` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:844 | `$(KEXEC_DEPLOY_ARGS) \` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:845 | `$(if $(KEXEC_HOST),--host $(KEXEC_HOST),) \` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:846 | `$(if $(KEXEC_NO_EXEC),--no-exec,)` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
| Makefile:1601 | `@printf 'kernel-kexec=%s\n'   '$(KERNEL_KEXEC_BUILD_SIGNATURE)'` | x86 harness | x86-64 kexec / bzImage build targets and KEXEC_BUILD layout, kept by ADR 0018 |
