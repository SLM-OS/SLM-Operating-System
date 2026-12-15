#!/bin/bash
#
# test-check-deploy-skill.sh - Host-only test for scripts/check-deploy-skill.py.
#
# Cases: the real SKILL.md passes; labctl's generic skill text fails; the SLM-OS
# skill with the header removed fails; with one hard rule removed fails; a
# missing file fails.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
CHECK="$ROOT/scripts/check-deploy-skill.py"
SKILL="$ROOT/.claude/skills/deploy-and-test/SKILL.md"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
fails=0

expect() {  # expect <name> <exit status> <grep -E pattern> <file>
    local name="$1" want="$2" pattern="$3" file="$4" got=0 output
    output="$(python3 "$CHECK" --root "$WORK" "$file" 2>&1)" || got=$?
    if [[ "$got" != "$want" ]]; then
        echo "FAIL: $name: exit $got, wanted $want"; echo "$output"
        fails=$((fails + 1))
    elif ! grep -qE -- "$pattern" <<<"$output"; then
        echo "FAIL: $name: no match for '$pattern'"; echo "$output"
        fails=$((fails + 1))
    else
        echo "PASS: $name"
    fi
}

cp "$SKILL" "$WORK/real.md"
expect "real skill passes" 0 "OK \\(" real.md

# A cut-down copy of the generic skill labctl's installer wrote on 2026-12-08.
cat > "$WORK/generic.md" <<'MD'
---
name: deploy-and-test
description: Build, deploy to hardware via SDWire, boot, capture serial output, and analyze results.
---
# Deploy and Test Skill
To use this skill, install it with `labctl skill install deploy-and-test` in your project.
## Step 0: Resolve Configuration
2. **Deploy config file**: Read `.claude/deploy-config.json` if it exists.
Call `sdwire_update`, `power_cycle` and `boot_test`.
MD
expect "generic skill fails" 1 "contains labctl's generic skill's install line" generic.md
expect "generic skill lacks the Jetson path" 1 "missing Jetson UEFI-direct deploy script" generic.md

grep -v "SLM-OS's own deploy skill" "$SKILL" > "$WORK/noheader.md"
expect "header removed fails" 1 "missing header saying this is SLM-OS's own skill" noheader.md

sed 's/#976/#XXX/g' "$SKILL" > "$WORK/nobl31.md"
expect "BL31 rule removed fails" 1 "missing no BL31/TF-A flashing" nobl31.md

expect "missing file fails" 1 "cannot read" absent.md

if (( fails )); then echo "test-check-deploy-skill: $fails failed"; exit 1; fi
echo "test-check-deploy-skill: all passed"
