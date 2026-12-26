#!/bin/bash
#
# test-check-imx219-session.sh - Host-only test for scripts/check-imx219-session.py (#1235).
# Runs the check on the real driver, on copies with one rule broken, and
# on a fixture tree with an IMX219 write outside the driver.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
CHECK="$ROOT/scripts/check-imx219-session.py"
SRC="$ROOT/kernel/drivers/camera/imx219.c"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
fails=0

result() {  # result <name> <want> <got> <pattern> <output>
    local name="$1" want="$2" got="$3" pattern="$4" output="$5"
    if [[ "$got" != "$want" ]]; then
        echo "FAIL: $name: exit $got, wanted $want"; echo "$output"
        fails=$((fails + 1))
    elif [[ "$pattern" != "-" ]] && ! grep -qE -- "$pattern" <<<"$output"; then
        echo "FAIL: $name: no match for '$pattern'"; echo "$output"
        fails=$((fails + 1))
    else
        echo "PASS: $name"
    fi
}

# expect <name> <exit status> <grep pattern or "-"> <perl substitution or "-">
# The substitution runs over the whole driver (perl -0pe) and must change it.
expect() {
    local name="$1" want="$2" pattern="$3" edit="$4" got=0 output
    if [[ "$edit" == "-" ]]; then
        cp "$SRC" "$WORK/imx219.c"
    else
        perl -0pe "$edit" "$SRC" > "$WORK/imx219.c"
        if cmp -s "$SRC" "$WORK/imx219.c"; then
            echo "FAIL: $name: the edit changed nothing (driver drifted?)"
            fails=$((fails + 1))
            return
        fi
    fi
    output="$(python3 "$CHECK" "$WORK/imx219.c" 2>&1)" || got=$?
    result "$name" "$want" "$got" "$pattern" "$output"
}

expect "the driver passes" 0 - -
INJ='(static uint16_t imx219_get_runtime_exposure_locked\(void\)\n\{\n)'
LCK='    if \(imx219_session_lock\(&imx219_sess\) != 0\) \{\n        return [^;]*;\n    \}\n'

# --- every write passes the self-reporting funnel ---
expect "an I2C write outside the funnel's writer fails" 1 \
    "I2C write in imx219_get_runtime_exposure_locked" \
    "s/$INJ/\$1    (void)tegra_i2c_write_reg16(&tegra_i2c_cam_bus, IMX219_I2C_ADDR, 0x0157, 1);\n/"
expect "an I2C write by raw address outside the writer fails" 1 \
    "I2C write in imx219_get_runtime_exposure_locked" \
    "s/$INJ/\$1    (void)tegra_i2c_write_reg16(&tegra_i2c_cam_bus, 0x10u, 0x0100, 0);\n/"
expect "calling the writer around the funnel fails" 1 \
    "imx219_i2c_write_reg used in imx219_get_runtime_exposure_locked" \
    "s/$INJ/\$1    (void)imx219_i2c_write_reg(NULL, 0x0100u, 0u, 1u);\n/"
expect "a table writer bypassing the funnel fails" 1 \
    "imx219_write_table does not call imx219_session_write_table" \
    's/imx219_session_write_table\(&imx219_sess, seq, n,\n\s*imx219_i2c_write_reg, NULL, &at\);/imx219_other_table(\&imx219_sess, seq, n, imx219_i2c_write_reg, NULL, \&at);/'
expect "a direct fast path in the table writer fails" 1 \
    "imx219_write_table names imx219_i2c_write_reg 2 times" \
    's/(static int imx219_write_table\(const struct imx219_reg_seq \*seq, size_t n\)\n\{\n)/$1    if (n == 1u) {\n        return imx219_i2c_write_reg(NULL, seq[0].reg, seq[0].val, seq[0].width);\n    }\n/'
expect "calling the funnel from elsewhere fails" 1 \
    "imx219_session_write_table called in imx219_get_runtime_exposure_locked" \
    "s/$INJ/\$1    (void)imx219_session_write_table(\\&imx219_sess, NULL, 0u, NULL, NULL, NULL);\n/"
expect "a hand-written stream note fails" 1 \
    "imx219_get_runtime_exposure_locked reports stream state by hand" \
    "s/$INJ/\$1    imx219_session_note_stream_on(\\&imx219_sess, true);\n/"
expect "a sized MODE_SELECT table through the funnel passes" 0 - \
    "s/$INJ/\$1    static const struct imx219_reg_seq hold[2] = { R8 (0x0104, 1), R8 (0x0100, 0x00) };\n    (void)imx219_write_table(hold, 2u);\n/"

# --- power notes ---
expect "power-on note with a constant argument fails" 1 \
    "imx219_power_on_locked does not call imx219_session_note_power_on" \
    's/imx219_session_note_power_on\(&imx219_sess, rc == 0\);/imx219_session_note_power_on(&imx219_sess, true);/'
expect "power-off note removed fails" 1 \
    "imx219_power_off_locked does not call imx219_session_note_power_off" \
    's/    imx219_session_note_power_off\(&imx219_sess\);\n//'
expect "calling the raw power-on fails" 1 \
    "imx219_op_power_on calls imx219_power_on_hw directly" \
    's/int rc = imx219_power_on_locked\(\);\n    if \(rc != 0\) \{\n        WARN\("imx219_capture: power_on/int rc = imx219_power_on_hw();\n    if (rc != 0) {\n        WARN("imx219_capture: power_on/'

# --- wrapper shape, refusal, prelude, recursion ---
expect "a public function without the lock fails" 1 \
    "public imx219_streaming_enable is not a thin wrapper" \
    "s/(int imx219_streaming_enable\\(void\\)\\n\\{\\n)$LCK/\$1/"
expect "capture without the lock fails" 1 \
    "public imx219_capture_one_frame is not a thin wrapper" \
    "s/$LCK(    int rc = imx219_capture_locked\\(out\\);)/\$1/"
expect "an early return with the lock held fails" 1 \
    "public imx219_last_capture_status is not a thin wrapper" \
    "s/(int imx219_last_capture_status\\(struct camrtc_capture_status \\*out\\)\\n\\{\\n$LCK)/\$1    if (out == NULL) {\\n        return -1;\\n    }\\n/"
expect "a missing unlock fails" 1 \
    "public imx219_last_capture_status is not a thin wrapper" \
    's/(    int rc = imx219_last_capture_status_locked\(out\);\n)    imx219_session_unlock\(&imx219_sess\);\n/$1/'
expect "unlocking before the live I2C push fails" 1 \
    "public imx219_set_runtime_gain is not a thin wrapper" \
    's/    int rc = imx219_set_runtime_gain_locked\(analog, digital\);\n    imx219_session_unlock\(&imx219_sess\);\n/    imx219_session_unlock(&imx219_sess);\n    int rc = imx219_set_runtime_gain_locked(analog, digital);\n/'
expect "a lock call ignoring its result fails" 1 \
    "public imx219_streaming_disable is not a thin wrapper" \
    "s/(int imx219_streaming_disable\\(void\\)\\n\\{\\n)$LCK/\$1    (void)imx219_session_lock(\\&imx219_sess);\\n/"
expect "an int wrapper refusing with 0 fails" 1 \
    "public imx219_streaming_enable \\(int\\) must refuse with 'return IMX219_SESS_ERR_RECURSIVE;', not 'return 0;'" \
    's/(int imx219_streaming_enable\(void\)\n\{\n    if \(imx219_session_lock\(&imx219_sess\) != 0\) \{\n        return )IMX219_SESS_ERR_RECURSIVE;/${1}0;/'
expect "a bool wrapper refusing with true fails" 1 \
    "public imx219_session_is_open \\(bool\\) must refuse with 'return false;'" \
    's/(bool imx219_session_is_open\(void\)\n\{\n    if \(imx219_session_lock\(&imx219_sess\) != 0\) \{\n        return )false;/${1}true;/'
expect "a void wrapper refusing with a value fails" 1 \
    "public imx219_power_off \\(void\\) must refuse with 'return;'" \
    's/(void imx219_power_off\(void\)\n\{\n    if \(imx219_session_lock\(&imx219_sess\) != 0\) \{\n        return);/$1 0;/'
expect "a uint16_t wrapper refusing with 1 fails" 1 \
    "public imx219_get_runtime_exposure \\(uint16_t\\) must refuse with 'return 0u;'" \
    's/(uint16_t imx219_get_runtime_exposure\(void\)\n\{\n    if \(imx219_session_lock\(&imx219_sess\) != 0\) \{\n        return )0u;/${1}1u;/'
expect "a prelude reading driver state fails" 1 \
    "public imx219_capture_one_frame reads driver state \\(imx219_status_addr\\) before the lock" \
    's/(int imx219_capture_one_frame\(struct camera_frame \*out\)\n\{\n)/$1    if (imx219_status_addr != 0u) {\n        return -1;\n    }\n/'
expect "a prelude calling a public function fails" 1 \
    "public imx219_capture_one_frame calls public imx219_session_is_open before the lock" \
    's/(int imx219_capture_one_frame\(struct camera_frame \*out\)\n\{\n)/$1    if (imx219_session_is_open()) {\n        return -1;\n    }\n/'
expect "a wrapper returning something else fails" 1 \
    "public imx219_streaming_enable must return the helper's value" \
    's/(    int rc = imx219_mode_select_write\(IMX219_MODE_STREAMING\);\n    imx219_session_unlock\(&imx219_sess\);\n)    return rc;/$1    return 0;/'
expect "a static helper taking the lock fails" 1 \
    "static imx219_get_runtime_exposure_locked takes or drops imx219_sess.lock" \
    "s/$INJ/\$1    (void)imx219_session_lock(\\&imx219_sess);\\n/"
expect "M1: a capture op calling a public function fails" 1 \
    "static imx219_op_stream_on calls public imx219_streaming_disable" \
    's/(static int imx219_op_stream_on\(void \*ctx\)\n\{\n)/$1    (void)imx219_streaming_disable();\n/'
expect "M5: mode-init calling a public function fails" 1 \
    "static imx219_set_mode_locked calls public imx219_power_off" \
    's/(static int imx219_set_mode_locked\(void\)\n\{\n)/$1    imx219_power_off();\n/'
expect "a pointer-returning static helper taking the lock fails" 1 \
    "static imx219_name_locked takes or drops imx219_sess.lock" \
    "s/$INJ/static const char *imx219_name_locked(void)\\n{\\n    (void)imx219_session_lock(\\&imx219_sess);\\n    return \"x\";\\n}\\n\\n\$1/"
expect "a split-line public definition is checked" 1 \
    "public imx219_extra is not a thin wrapper" \
    "s/$INJ/int\\nimx219_extra(void)\\n{\\n    return imx219_get_runtime_exposure_locked();\\n}\\n\\n\$1/"
expect "a pointer-returning public function is checked" 1 \
    "public imx219_frame_ptr is not a thin wrapper" \
    "s/$INJ/const struct camera_frame *imx219_frame_ptr(void)\\n{\\n    return NULL;\\n}\\n\\n\$1/"
expect "capture bypassing the session runner fails" 1 \
    "imx219_capture_pipeline_locked does not call imx219_session_capture_locked" \
    's/imx219_session_capture_locked\(&imx219_sess, &imx219_capture_ops,/imx219_other_runner(&imx219_sess, \&imx219_capture_ops,/'
expect "a capture without the bus check fails" 1 \
    "imx219_capture_locked must be exactly" \
    's/    int rc = imx219_cam_bus_check\(\);\n    if \(rc != 0\) \{\n        return rc;\n    \}\n    return imx219_capture_pipeline_locked\(out\);/    return imx219_capture_pipeline_locked(out);/'
expect "a bus check after the pipeline fails" 1 \
    "imx219_capture_locked must be exactly" \
    's/    int rc = imx219_cam_bus_check\(\);\n    if \(rc != 0\) \{\n        return rc;\n    \}\n    return imx219_capture_pipeline_locked\(out\);/    int rc = imx219_capture_pipeline_locked(out);\n    if (rc != 0) {\n        return rc;\n    }\n    return imx219_cam_bus_check();/'
expect "a bus-level function touching the session fails" 1 \
    "bus-level imx219_cam_bus_note_boot_bring_up touches the sensor session" \
    's/(void imx219_cam_bus_note_boot_bring_up\(int hook_rc\)\n\{\n)/$1    imx219_session_note_close(\&imx219_sess);\n/'
expect "a bus-level function calling a sensor function fails" 1 \
    "bus-level imx219_cam_bus_is_wedged calls sensor function imx219_streaming_disable" \
    's/(bool imx219_cam_bus_is_wedged\(void\)\n\{\n)/$1    (void)imx219_streaming_disable();\n/'
expect "an unlocked ensure_powered fails" 1 \
    "public imx219_cam_bus_ensure_powered is not a thin wrapper" \
    's/(int imx219_cam_bus_ensure_powered\(void\)\n\{\n)    if \(imx219_session_lock\(&imx219_sess\) != 0\) \{\n        return IMX219_SESS_ERR_RECURSIVE;\n    \}\n    int rc = imx219_cam_bus_check\(\);\n    imx219_session_unlock\(&imx219_sess\);\n    return rc;/${1}    return imx219_cam_bus_check();/'
expect "a bus-level function running the bus check fails" 1 \
    "bus-level imx219_cam_bus_note_boot_bring_up calls static imx219_cam_bus_check without the session lock" \
    's/(void imx219_cam_bus_note_boot_bring_up\(int hook_rc\)\n\{\n)/${1}    (void)imx219_cam_bus_check();\n/'
expect "the bring-up reached from another helper fails" 1 \
    "tegra_i2c_cam_bring_up reached from imx219_get_runtime_exposure_locked" \
    "s/$INJ/\${1}    (void)tegra_i2c_cam_bring_up();\\n/"
expect "the bus check reached from another helper fails" 1 \
    "imx219_cam_bus_check reached from imx219_get_runtime_exposure_locked" \
    "s/$INJ/\${1}    (void)imx219_cam_bus_check();\\n/"
expect "power-on bringing the bus up past the bus check fails" 1 \
    "tegra_i2c_cam_bring_up reached from imx219_power_on_hw" \
    's/^    rc = imx219_cam_bus_check\(\);$/    rc = tegra_i2c_cam_bring_up();/m'
expect "a file-scope call to the bus check (not a prototype) fails" 1 \
    "imx219_cam_bus_check reached from file scope" \
    's/^static int imx219_cam_bus_check\(void\);$/static int imx219_probe_rc = sizeof(imx219_cam_bus_check());/m'
expect "a capture ignoring the bus check result fails" 1 \
    "imx219_capture_locked must be exactly" \
    's/    int rc = imx219_cam_bus_check\(\);\n    if \(rc != 0\) \{\n        return rc;\n    \}\n    return imx219_capture_pipeline_locked\(out\);/    (void)imx219_cam_bus_check();\n    return imx219_capture_pipeline_locked(out);/'
expect "a non-wrapper public function inside ENABLE_BOOT_TESTS is ignored" 0 - \
    's/(#if defined\(ENABLE_BOOT_TESTS\)\nvoid imx219_test_set_cam_bus_wedged\(void\)\n)/${1}{\n}\nint imx219_test_extra(void)\n/'
expect "a nested #if/#else before the stubs is not the hardware branch end" 0 - \
    's/(static uintptr_t imx219_status_addr = 0u;\n)/$1#if 0\n#else\n#endif\n/'

# --- writes outside the driver ---
mkdir -p "$WORK/tree/src" "$WORK/tree/tests"
cp "$SRC" "$WORK/imx219.c"
printf 'void f(void) { (void)tegra_i2c_write_reg16(&tegra_i2c_cam_bus, IMX219_I2C_ADDR, 0x0157, 0); }\n' \
    > "$WORK/tree/src/shell_cam.c"
printf 'void h(void) { (void)tegra_i2c_write_reg16(&tegra_i2c_cam_bus, 0x10, 0x0157, 0); }\n' \
    > "$WORK/tree/src/raw_cam.c"
printf 'void g(void) { (void)IMX219_REG_MODE_SELECT; }\n' > "$WORK/tree/src/lua_cam.c"
printf 'void k(void) { (void)imx219_session_write_table(0, 0, 0, 0, 0, 0); }\n' > "$WORK/tree/src/funnel_cam.c"
printf 'void t(void) { (void)IMX219_REG_MODE_SELECT; }\n' > "$WORK/tree/tests/test_x.c"
got=0
output="$(python3 "$CHECK" "$WORK/imx219.c" "$WORK/tree" 2>&1)" || got=$?
result "I2C write to the sensor outside the driver fails" 1 "$got" \
    "shell_cam.c:1: writes to the IMX219 over I2C outside the IMX219 driver" "$output"
result "a camera-bus write by raw address outside the driver fails" 1 "$got" \
    "raw_cam.c:1: writes on the camera I2C bus outside the IMX219 driver" "$output"
result "MODE_SELECT outside the driver fails" 1 "$got" \
    "lua_cam.c:1: names MODE_SELECT outside the IMX219 driver" "$output"
result "the funnel outside the driver fails" 1 "$got" \
    "funnel_cam.c:1: reports session state outside the IMX219 driver" "$output"
if grep -q "test_x.c" <<<"$output"; then
    echo "FAIL: tests/ is scanned"; fails=$((fails + 1))
else
    echo "PASS: tests/ is not scanned"
fi

if [[ "$fails" -ne 0 ]]; then
    echo "test-check-imx219-session: $fails failure(s)"
    exit 1
fi
echo "test-check-imx219-session: all passed"
