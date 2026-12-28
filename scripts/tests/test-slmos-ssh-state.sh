#!/usr/bin/env bash
# test-slmos-ssh-state.sh - host test for scripts/slmos-ssh-state.py (#1400).
#
# The tool writes the two files a Jetson's EFI stub hands to sshd, so its
# output must be what the kernel accepts and its checks what the kernel
# refuses. The kernel side is kernel/tests/test_boot_ssh.c; the two tests
# share these known answers, so a format change on one side only fails:
#   - the envelope checksum of the RFC 8032 test-1 key pair;
#   - the passwd line for user "tester", password "golden-pw", salt
#     00..0f, scrypt N=2^4 r=8 p=1.
# Also checked: file and directory modes, that keygen does not replace a
# key unasked, that show and check print no key or hash material, and each
# refusal (damaged, truncated, oversized, wrong kind, bad line, duplicate
# name, cost above the kernel's bound).
set -uo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
TOOL="$HERE/../slmos-ssh-state.py"
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
fails=0
ok()   { echo "  ok   $*"; }
fail() { echo "  FAIL $*"; fails=$((fails + 1)); }
tool() { python3 -I "$TOOL" "$@"; }

GOLDEN_SUM=e8ba0daa52a2cdba72463f67b985b97878063ca1247f26f49f1c81958936a450
GOLDEN_FP='SHA256:bbXpuKG6zhzdmnxq256TlqzFBzRl2f6OOg722cYNbU8'
GOLDEN_LINE='tester:$scrypt$N=4,r=8,p=1$AAECAwQFBgcICQoLDA0ODw$ZLW1hQzWlFXgL+rP77Ye2f2vXvQ0igfD9NciQU65FSw:0:/'

echo "test-slmos-ssh-state:"

# 1. Known answers shared with the kernel test.
mkdir -m 700 "$T/g"
out=$(python3 -I - "$TOOL" "$T/g/host_ed25519_key" <<'PY'
import importlib.util, sys
from importlib.machinery import SourceFileLoader
loader = SourceFileLoader("state", sys.argv[1])
spec = importlib.util.spec_from_loader("state", loader)
m = importlib.util.module_from_spec(spec); loader.exec_module(m)
seed = bytes.fromhex("9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60")
pub = bytes.fromhex("d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a")
data = m.wrap(m.KIND_HOST_KEY, seed + pub)
open(sys.argv[2], "wb").write(data)
print(len(data), data[16:48].hex(), m.fingerprint(pub))
PY
)
if [ "$out" = "112 $GOLDEN_SUM $GOLDEN_FP" ]; then ok "RFC 8032 test-1 key: 112 bytes, the kernel test's checksum and fingerprint"
else fail "golden key envelope: $out"; fi
if tool check "$T/g/host_ed25519_key" | grep -qF "$GOLDEN_FP"; then ok "check accepts the golden key file"
else fail "check refused the golden key file"; fi

printf 'golden-pw\n' > "$T/pw"
if SLMOS_SSH_STATE_TEST_SALT=000102030405060708090a0b0c0d0e0f SLMOS_SSH_STATE_TEST_LOG2N=4 \
       tool adduser "$T/g" tester --password-file "$T/pw" > "$T/out" 2>&1 \
   && [ "$(tail -c +49 "$T/g/passwd")" = "$GOLDEN_LINE" ]; then
    ok "adduser with the test salt writes the kernel test's passwd line"
else fail "golden passwd line: $(tail -c +49 "$T/g/passwd" 2>/dev/null)"; cat "$T/out"; fi

# 2. A real directory: keygen, users, modes, no secrets in the output.
D="$T/d"
if tool keygen "$D" > "$T/keygen" 2>&1 && [ "$(stat -c %a "$D")" = 700 ] \
   && [ "$(stat -c '%a %s' "$D/host_ed25519_key")" = "600 112" ]; then ok "keygen: directory 0700, key file 0600 and 112 bytes"
else fail "keygen"; cat "$T/keygen"; fi
fp=$(sed -n 's/^fingerprint //p' "$T/keygen")
# The same fingerprint ssh-keygen gives for the public half.
pub_b64=$( { printf '\0\0\0\013ssh-ed25519\0\0\0\040'; tail -c 32 "$D/host_ed25519_key"; } | base64 -w0)
echo "ssh-ed25519 $pub_b64" > "$T/k.pub"
if [ -n "$fp" ] && [ "$(ssh-keygen -lf "$T/k.pub" | cut -d' ' -f2)" = "$fp" ]; then ok "the fingerprint is the one ssh-keygen -l prints"
else fail "fingerprint differs from ssh-keygen -l: $fp"; fi
before=$(sha256sum < "$D/host_ed25519_key")
if tool keygen "$D" > "$T/out" 2>&1; then fail "keygen replaced a key without --force"
elif [ "$(sha256sum < "$D/host_ed25519_key")" = "$before" ] && grep -q -- "--force" "$T/out"; then
    ok "keygen leaves an existing key alone without --force"
else fail "keygen without --force changed the key"; fi
if tool keygen "$D" --force > /dev/null 2>&1 && [ "$(sha256sum < "$D/host_ed25519_key")" != "$before" ]; then
    ok "keygen --force makes a new key"
else fail "keygen --force"; fi

export SLMOS_SSH_STATE_TEST_LOG2N=4     # quick hashes from here on
if tool adduser "$D" alice --password-file "$T/pw" > /dev/null 2>&1 \
   && tool adduser "$D" bob --password-file "$T/pw" > /dev/null 2>&1 \
   && [ "$(stat -c %a "$D/passwd")" = 600 ] && tool show "$D" > "$T/show" 2>&1 \
   && grep -q "2 user(s): alice, bob" "$T/show"; then ok "adduser twice: file 0600, show lists both names"
else fail "adduser"; cat "$T/show" 2>/dev/null; fi
# Two users with one password get different salts, so different lines.
if [ "$(tail -c +49 "$D/passwd" | cut -d: -f2 | sort -u | wc -l)" = 2 ]; then ok "each user gets a salt of its own"
else fail "two users share a salt and hash"; fi
if tool adduser "$D" alice --password-file "$T/pw" > "$T/out" 2>&1; then fail "a second alice was added"
else ok "adduser refuses a name that exists"; fi
if tool adduser "$D" 'bad:name' --password-file "$T/pw" > "$T/out" 2>&1; then fail "a name with ':' was added"
else ok "adduser refuses a name with ':'"; fi
old=$(tail -c +49 "$D/passwd" | grep '^alice:')
printf 'other-pw\n' > "$T/pw2"
if tool passwd "$D" alice --password-file "$T/pw2" > /dev/null 2>&1 \
   && [ "$(tail -c +49 "$D/passwd" | grep '^alice:')" != "$old" ] \
   && [ "$(tail -c +49 "$D/passwd" | grep -c .)" = 2 ]; then ok "passwd changes one line and keeps the other"
else fail "passwd"; fi
# show and check never print the seed or a hash.
tool check "$D/host_ed25519_key" "$D/passwd" >> "$T/show" 2>&1
seed_hex=$(tail -c 64 "$D/host_ed25519_key" | head -c 32 | od -An -tx1 | tr -d ' \n')
seed_b64=$(tail -c 64 "$D/host_ed25519_key" | head -c 32 | base64 | tr -d '=\n')
if grep -qF -e "$seed_hex" -e "$seed_b64" -e '$scrypt$' "$T/show"; then fail "show or check printed key or hash material"; cat "$T/show"
else ok "show and check print the fingerprint and names only"; fi
if tool deluser "$D" alice > /dev/null 2>&1 && tool deluser "$D" bob > "$T/out" 2>&1 && [ ! -e "$D/passwd" ]; then
    ok "deluser of the last user removes the file (an empty user file would be refused at boot)"
else fail "deluser"; cat "$T/out"; fi
# A directory that already exists and is open to others is refused by the
# commands that write key or hash material, and its mode is left as it is
# (review C13: makedirs does not tighten an existing directory).
O="$T/open"; mkdir -m 755 "$O"
if tool keygen "$O" > "$T/out" 2>&1; then fail "keygen wrote a private key into a 0755 directory"
elif grep -q "open to other users (mode 0755)" "$T/out" && [ ! -e "$O/host_ed25519_key" ] \
     && [ "$(stat -c %a "$O")" = 755 ]; then ok "keygen refuses an existing 0755 directory and leaves its mode"
else fail "keygen in a 0755 directory: wrong refusal"; cat "$T/out"; fi
if tool adduser "$O" carol --password-file "$T/pw" > "$T/out" 2>&1; then fail "adduser wrote hashes into a 0755 directory"
elif grep -q "open to other users" "$T/out" && [ ! -e "$O/passwd" ]; then ok "adduser refuses an existing 0755 directory"
else fail "adduser in a 0755 directory: wrong refusal"; cat "$T/out"; fi
chmod 700 "$O"
if tool keygen "$O" > "$T/out" 2>&1 && chmod 750 "$O" && ! tool adduser "$O" carol --password-file "$T/pw" > "$T/out" 2>&1 \
   && grep -q "mode 0750" "$T/out" && tool show "$O" > "$T/out" 2>&1; then
    ok "after chmod 700 keygen works; a 0750 directory is refused again, and show still reads it"
else fail "directory mode check after chmod"; cat "$T/out"; fi
unset SLMOS_SSH_STATE_TEST_LOG2N

# 2b. The test hooks are announced, and a weak line is flagged (#1400
# review round 4, S1). $T/pw holds a password of the test only.
W="$T/w"
if SLMOS_SSH_STATE_TEST_LOG2N=4 tool adduser "$W" weak1 --password-file "$T/pw" > "$T/out" 2> "$T/err" \
   && grep -q "WARNING: SLMOS_SSH_STATE_TEST_LOG2N is set: the hash of weak1 is made with scrypt N=4, not N=15" "$T/err" \
   && ! grep -q "TEST_SALT" "$T/err"; then ok "adduser warns when SLMOS_SSH_STATE_TEST_LOG2N takes effect"
else fail "no warning for SLMOS_SSH_STATE_TEST_LOG2N"; cat "$T/out" "$T/err"; fi
if SLMOS_SSH_STATE_TEST_LOG2N=4 tool passwd "$W" weak1 --password-file "$T/pw" > "$T/out" 2> "$T/err" \
   && grep -q "WARNING: SLMOS_SSH_STATE_TEST_LOG2N is set" "$T/err"; then ok "passwd warns when SLMOS_SSH_STATE_TEST_LOG2N takes effect"
else fail "passwd: no warning for SLMOS_SSH_STATE_TEST_LOG2N"; cat "$T/out" "$T/err"; fi
# The fixed salt alone (full cost, so this one adduser takes about a second).
if SLMOS_SSH_STATE_TEST_SALT=000102030405060708090a0b0c0d0e0f tool adduser "$W" salty --password-file "$T/pw" > "$T/out" 2> "$T/err" \
   && grep -q "WARNING: SLMOS_SSH_STATE_TEST_SALT is set: the hash of salty is made with that fixed salt" "$T/err" \
   && ! grep -q "TEST_LOG2N" "$T/err" \
   && tail -c +49 "$W/passwd" | grep -q '^salty:\$scrypt\$N=15,r=8,p=1\$AAECAwQFBgcICQoLDA0ODw\$'; then
    ok "adduser warns when SLMOS_SSH_STATE_TEST_SALT takes effect (and uses that salt at the full cost)"
else fail "no warning for SLMOS_SSH_STATE_TEST_SALT"; cat "$T/out" "$T/err"; fi
# Neither variable, or the cost variable at the real cost: no warning.
if tool adduser "$W" strong --password-file "$T/pw" > "$T/out" 2> "$T/err" && [ ! -s "$T/err" ] \
   && SLMOS_SSH_STATE_TEST_LOG2N=15 tool passwd "$W" strong --password-file "$T/pw" > "$T/out" 2> "$T/err" && [ ! -s "$T/err" ]; then
    ok "no warning without the test variables, nor with the cost variable at N=15"
else fail "a warning without a test hook in effect"; cat "$T/err"; fi
for v in SLMOS_SSH_STATE_TEST_LOG2N=x SLMOS_SSH_STATE_TEST_LOG2N=16 SLMOS_SSH_STATE_TEST_LOG2N=0 SLMOS_SSH_STATE_TEST_SALT=zz SLMOS_SSH_STATE_TEST_SALT=00; do
    before=$(sha256sum < "$W/passwd")
    if env "$v" python3 -I "$TOOL" adduser "$W" nobody --password-file "$T/pw" > "$T/out" 2>&1; then fail "$v: accepted"
    elif grep -q "bad test salt or cost" "$T/out" && ! grep -q Traceback "$T/out" && [ "$(sha256sum < "$W/passwd")" = "$before" ]; then
        ok "$v is refused (exit 1), the user file unchanged"
    else fail "$v: wrong refusal"; cat "$T/out"; fi
done
# check and show flag the user below N=15 and no other; exit 0 all the same
# (the boot accepts the line).
if tool check "$W/passwd" > "$T/out" 2>&1 && tool show "$W" > "$T/out2" 2>&1 \
   && grep -q "ok, user file, 3 user(s): weak1, salty, strong; WARNING: WEAK_HASH: 1 user(s) with a scrypt cost below N=15.*: weak1$" "$T/out" \
   && grep -q "^passwd .*WARNING: WEAK_HASH: 1 user(s) .*: weak1$" "$T/out2"; then
    ok "check and show flag the one user below N=15 (WEAK_HASH), exit 0"
else fail "check/show: weak user not flagged"; cat "$T/out" "$T/out2"; fi
tool deluser "$W" weak1 > /dev/null 2>&1
if tool check "$W/passwd" > "$T/out" 2>&1 && tool show "$W" > "$T/out2" 2>&1 && ! grep -q "WEAK_HASH" "$T/out" "$T/out2"; then
    ok "check and show print no WEAK_HASH for a file with N=15 users only"
else fail "WEAK_HASH on a file without a weak user"; cat "$T/out" "$T/out2"; fi

# 3. Refusals: each must exit 1 and name the reason.
refused() {  # <label> <reason regex> <file>
    if tool check "$3" > "$T/out" 2>&1; then fail "$1: accepted"; cat "$T/out"
    elif grep -qE "REFUSED: .*($2)" "$T/out"; then ok "check refuses $1"
    else fail "$1: refused for another reason"; cat "$T/out"; fi
}
K="$T/g/host_ed25519_key"; P="$T/g/passwd"
mk() { mkdir -p "$T/r/$1"; echo "$T/r/$1/$2"; }
# One bit of the byte that is there is flipped: a fixed byte written over
# a file that already holds it would change nothing (review C10).
flipbit() {  # <file> <offset>
    python3 -I -c '
import sys
b = bytearray(open(sys.argv[1], "rb").read()); b[int(sys.argv[2])] ^= 1
open(sys.argv[1], "wb").write(bytes(b))' "$1" "$2"
}
f=$(mk flip host_ed25519_key); cp "$K" "$f"; flipbit "$f" 60
refused "a key with one bit changed" "SHA-256 mismatch" "$f"
f=$(mk sum host_ed25519_key); cp "$K" "$f"; flipbit "$f" 20
refused "a key with its checksum changed" "SHA-256 mismatch" "$f"
f=$(mk short host_ed25519_key); head -c 111 "$K" > "$f"
refused "a key one byte short" "disagree" "$f"
f=$(mk hdr host_ed25519_key); head -c 20 "$K" > "$f"
refused "a key cut inside its header" "shorter than its 48-byte header" "$f"
f=$(mk empty host_ed25519_key); : > "$f"
refused "an empty key file" "shorter than its 48-byte header" "$f"
f=$(mk long host_ed25519_key); { cat "$K"; printf 'x'; } > "$f"
refused "a key one byte long" "larger than the bound" "$f"
f=$(mk magic host_ed25519_key); cp "$K" "$f"; flipbit "$f" 0
refused "a key with a bad magic" "bad magic" "$f"
f=$(mk kind host_ed25519_key); cp "$P" "$f"
refused "a user file under the key's name (the size bound comes first)" "larger than the bound" "$f"
f=$(mk kind2 passwd); cp "$K" "$f"
refused "a key under the user file's name" "other kind" "$f"
f=$(mk big passwd); { cat "$P"; head -c 4096 /dev/zero; } > "$f"
refused "an oversized user file" "larger than the bound" "$f"
f=$(mk name other); cp "$K" "$f"
refused "a file under another name" "its name is neither" "$f"
# Well-formed envelopes around text the kernel's parser refuses.
envelope() {  # <file> <text>
    python3 -I -c '
import hashlib, struct, sys
p = sys.argv[2].encode("latin-1").decode("unicode_escape").encode("latin-1")
h = b"SLMSSH1\0" + struct.pack("<II", 2, len(p))
open(sys.argv[1], "wb").write(h + hashlib.sha256(h + p).digest() + p)' "$1" "$2"
}
f=$(mk badline passwd); envelope "$f" 'tester:plaintext:0:/\n'
refused "a user line that is not scrypt" "line 1 is not a usable entry" "$f"
f=$(mk half passwd); envelope "$f" "$GOLDEN_LINE"'\nbroken\n'
refused "a good line followed by a broken one (no half use)" "line 2 is not a usable entry" "$f"
f=$(mk dup passwd); envelope "$f" "$GOLDEN_LINE"'\n'"$GOLDEN_LINE"'\n'
refused "a name that is there twice" "there twice" "$f"
f=$(mk cost passwd); envelope "$f" "${GOLDEN_LINE/N=4/N=16}"'\n'
refused "a cost above the kernel's bound (N=2^16)" "line 1 is not a usable entry" "$f"
f=$(mk costr passwd); envelope "$f" "${GOLDEN_LINE/r=8/r=16}"'\n'
refused "an r the kernel does not hash with (r=16)" "line 1 is not a usable entry" "$f"
f=$(mk costp passwd); envelope "$f" "${GOLDEN_LINE/p=1/p=2}"'\n'
refused "a p the kernel does not hash with (p=2)" "line 1 is not a usable entry" "$f"
f=$(mk costplus passwd); envelope "$f" "${GOLDEN_LINE/N=4/N=+4}"'\n'
refused "a cost that is not plain digits (N=+4)" "line 1 is not a usable entry" "$f"
# The cost part has one spelling, N=<n>,r=<n>,p=<n>, the same one
# parse_line() in passwd.c takes (review C5; the same cases are in
# test_users_cost_grammar_is_strict in kernel/tests/test_boot_ssh.c).
cost_case() {  # <dir name> <label> <cost text>
    f=$(mk "$1" passwd); envelope "$f" "${GOLDEN_LINE/N=4,r=8,p=1/$3}"'\n'
    refused "$2 ($3)" "line 1 is not a usable entry" "$f"
}
cost_case c-nosep  "a cost without separators"        'N=15r=8p=1'
cost_case c-wrap   "a cost that wraps to 15 in 32 bits" 'N=4294967311,r=8,p=1'
cost_case c-twice  "a cost field given twice"         'N=4,N=4,r=8,p=1'
cost_case c-extra  "an unknown cost field"            'N=4,r=8,p=1,x=1'
cost_case c-empty  "an empty cost field"              'N=4,,r=8,p=1'
cost_case c-order  "cost fields in another order"     'r=8,N=4,p=1'
cost_case c-trail  "a trailing comma"                 'N=4,r=8,p=1,'
cost_case c-miss   "a missing cost field"             'N=4,r=8'
cost_case c-nodig  "a cost field without digits"      'N=,r=8,p=1'
cost_case c-long   "a cost of more than 3 digits"     'N=0004,r=8,p=1'
cost_case c-pwrap  "a p that wraps to 1 in 32 bits"   'N=4,r=8,p=4294967297'
# Review round 3, C6: one spelling per value, no leading zero.
cost_case c-n04    "N with a leading zero"            'N=04,r=8,p=1'
cost_case c-n015   "N with a leading zero"            'N=015,r=8,p=1'
cost_case c-r08    "r with a leading zero"            'N=15,r=08,p=1'
cost_case c-r008   "r with leading zeroes"            'N=15,r=008,p=1'
cost_case c-p01    "p with a leading zero"            'N=15,r=8,p=01'
cost_case c-p001   "p with leading zeroes"            'N=15,r=8,p=001'
cost_case c-n00    "N spelled 00"                     'N=00,r=8,p=1'
# In the one spelling, but not a cost the kernel runs.
cost_case c-n0     "N=0"                              'N=0,r=8,p=1'
cost_case c-n16    "N above the kernel's bound"       'N=16,r=8,p=1'
cost_case c-r1     "r other than 8"                   'N=15,r=1,p=1'
cost_case c-p2     "p other than 1"                   'N=15,r=8,p=2'
f=$(mk c-ok passwd); envelope "$f" "${GOLDEN_LINE/N=4/N=15}"'\n'
if tool check "$f" > "$T/out" 2>&1 && grep -q "1 user(s): tester" "$T/out"; then ok "check accepts the one spelling at the highest cost (N=15,r=8,p=1)"
else fail "N=15,r=8,p=1 refused"; cat "$T/out"; fi
# A key file whose public half is not the seed's (review C7): the kernel's
# key_halves_match() refuses it at boot, so check must too.
f=$(mk halves host_ed25519_key)
python3 -I -c '
import hashlib, struct, sys
seed = bytes.fromhex("9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60")
pub = bytes.fromhex("3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c")
h = b"SLMSSH1\0" + struct.pack("<II", 1, 64)
open(sys.argv[1], "wb").write(h + hashlib.sha256(h + seed + pub).digest() + seed + pub)' "$f"
refused "a key whose public half is another key's (checksum correct)" "public half does not belong" "$f"
f=$(mk nul passwd); envelope "$f" "$GOLDEN_LINE"'\n\x00'
refused "a user file with a NUL byte" "NUL" "$f"
f=$(mk zero passwd); envelope "$f" ''
refused "a user file with no payload" "payload length" "$f"

# The user-name grammar, in bytes (review round 2, C6): 1 to 32 bytes, no
# ':', no control character, not starting with '#'; bytes 0x80 to 0xFF
# allowed. The same names, accepted and refused, are in
# test_users_name_grammar_matches_the_host_tool in
# kernel/tests/test_boot_ssh.c (boot_pw_name_ok() in passwd.c).
# \\x escapes are bytes (the envelope helper decodes them).
name_case() {  # <dir name> <label> <name> <ok|bad> [<name as the tool prints it>]
    f=$(mk "$1" passwd); envelope "$f" "$3${GOLDEN_LINE#tester}"'\n'
    if [ "$4" = ok ]; then
        if tool check "$f" > "$T/out" 2>&1 && grep -qF "1 user(s): ${5:-$3}" "$T/out"; then ok "check accepts a user named $2"
        else fail "a user named $2 was refused"; cat "$T/out"; fi
    else refused "a user named $2" "line 1 is not a usable entry" "$f"; fi
}
E16='\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9'
name_case n-one    "one letter"                       'a' ok
name_case n-plain  "letters, digits, . _ -"           'user.name_1-x' ok
name_case n-utf8   "UTF-8 (7 bytes)"                  'J\xc3\xbcrgen' ok 'J\xc3\xbcrgen'
name_case n-latin1 "Latin-1 bytes that are not UTF-8" 'caf\xe9' ok 'caf\xe9'
name_case n-space  "a space"                          'with space' ok
name_case n-hash   "a '#' after the first byte"       'x#y' ok
name_case n-32     "32 bytes"                         'abcdefghijklmnopqrstuvwxyz012345' ok
name_case n-32u    "16 two-byte characters (32 bytes)" "$E16" ok "$E16"
name_case n-empty  "no bytes"                         '' bad
name_case n-tab    "a tab"                            'tab\there' bad
name_case n-bell   "a control character (0x07)"       'bell\x07' bad
name_case n-cr     "a carriage return"                'cr\r' bad
name_case n-del    "DEL (0x7F)"                       'del\x7f' bad
name_case n-esc    "an escape sequence"               '\x1b[31mred' bad
name_case n-33     "33 bytes"                         'abcdefghijklmnopqrstuvwxyz0123456' bad
name_case n-33u    "16 two-byte characters and one more byte (33 bytes)" "${E16}x" bad
# A name the tool would not make can still be removed with it.
mkdir -m 700 "$T/del"; envelope "$T/del/passwd" 'J\xc3\xbcrgen'"${GOLDEN_LINE#tester}"'\n'"$GOLDEN_LINE"'\n'
if tool deluser "$T/del" "$(printf 'J\xc3\xbcrgen')" > "$T/out" 2>&1 && tool check "$T/del/passwd" | grep -q "1 user(s): tester"; then
    ok "deluser removes a user whose name has bytes outside ASCII"
else fail "deluser of a non-ASCII name"; cat "$T/out"; fi

[ "$fails" -eq 0 ] && echo "test-slmos-ssh-state: PASS" || { echo "test-slmos-ssh-state: $fails FAILED"; exit 1; }
