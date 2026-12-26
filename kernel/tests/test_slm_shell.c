/*
 * SLM Shell Verb Tests (Phase SLM, M7.1).
 *
 * Exercises the entry-point dispatch in cmd_slm — covering the
 * three main behaviors that don't require live model bytes:
 *
 *   1. `slm load <bad-path>` returns non-zero (file not found).
 *   2. `slm status` with an empty registry prints "models=0
 *      sessions=0".
 *   3. `slm <unknown-verb>` returns non-zero with help text.
 *
 * and the prompt path end to end through `shell_execute`: quoting,
 * --gpu / --threads, --raw / --max, EOS handling, streaming, UTF-8 and
 * stopping a running prompt. Those use a small fixture with scripted logits
 * (rust_slm_test_script), because a real forward pass needs real weights.
 *
 * Hardware-side acceptance (real GGUF load, coherent text) lives in the
 * integration / hardware-deploy path documented in
 * docs/design/slm-integration.md.
 */

#include "unity.h"
#include "../include/config.h"
#include "../include/cpu_par.h"
#include "../include/shell.h"
#include "../include/shell_internal.h"
#include "../include/slm_shell.h"
#include "../include/slm_ffi.h"
#include "../include/slm_prog.h"
#include "../include/string.h"
#include "../include/shell_io.h"
#include "../include/shell_session.h"
#include "../include/task.h"
#include "../include/sched.h"
#include "../include/uart.h"
#include "test_wait.h"
#include "test_boot_path.h"
#include "../include/lua_slm.h"

/* Defined in runtime/src/slm/golden.rs (tests only). */
extern int32_t rust_slm_golden_open_greedy(uint32_t model, uint32_t max_ctx);

/* ============================================================================
 * Tests
 * ========================================================================= */

/*
 * `slm load /<missing>` → non-zero. The file doesn't exist in the
 * test VFS, so vfs_stat_path returns -1 and the verb fails cleanly.
 * Confirms the verb dispatch and error path don't crash.
 */
static void test_slm_shell_load_invalid_path(void)
{
    /* Reset the SLM registry so the test starts from a known state. */
    rust_slm_test_reset();

    /* shell_execute parses the line into argv. The path is unlikely
     * to exist in the test VFS image. */
    int ret = shell_execute("slm load /no/such/slm/file.gguf");
    TEST_ASSERT_NOT_EQUAL(0, ret);
}

/*
 * `slm status` with no models loaded returns 0 and prints a one-line
 * summary. We can't easily snoop the UART output here, but we assert
 * the dispatch returns 0 (success) which proves both the verb table
 * lookup and the status handler ran to completion.
 */
static void test_slm_shell_status_with_no_models(void)
{
    rust_slm_test_reset();
    TEST_ASSERT_EQUAL_UINT32(0u, rust_slm_count());

    int ret = shell_execute("slm status");
    TEST_ASSERT_EQUAL_INT(0, ret);
}

/*
 * `slm <garbage-verb>` returns -1 and prints help. Confirms the
 * dispatcher's fall-through path fires for unknown verbs without
 * crashing the shell.
 */
static void test_slm_shell_dispatch_unknown_verb(void)
{
    rust_slm_test_reset();

    int ret = shell_execute("slm garbage");
    TEST_ASSERT_EQUAL_INT(-1, ret);
}

/*
 * `slm` with no verb prints usage and returns non-zero.
 */
static void test_slm_shell_no_verb_prints_usage(void)
{
    rust_slm_test_reset();

    int ret = shell_execute("slm");
    TEST_ASSERT_NOT_EQUAL(0, ret);
}

/*
 * `slm info <bad-handle>` returns non-zero (slot empty).
 */
static void test_slm_shell_info_empty_slot(void)
{
    rust_slm_test_reset();

    int ret = shell_execute("slm info 0");
    TEST_ASSERT_NOT_EQUAL(0, ret);
}

/*
 * `slm list` with empty registry returns 0 ("No SLMs loaded.").
 */
static void test_slm_shell_list_empty_registry(void)
{
    rust_slm_test_reset();

    int ret = shell_execute("slm list");
    TEST_ASSERT_EQUAL_INT(0, ret);
}

/* ============================================================================
 * `slm xload` argument-validation coverage
 * ----------------------------------------------------------------------------
 * The streaming body of `slm xload` requires a live telnet session in
 * binary mode and can't be exercised under Unity, but the verb's
 * argument-parse + cap-check guards run synchronously before any IO
 * begins. Cover each negative branch that returns before the read
 * loop so a future regression in dispatch / parse shows up in CI
 * instead of on hardware. Each case must NOT alter the registry; we
 * assert that with a `rust_slm_count()` check after.
 * ========================================================================= */

/* `slm xload` with no name/total → -1 (usage). */
static void test_slm_shell_xload_missing_args(void)
{
    rust_slm_test_reset();
    int ret = shell_execute("slm xload");
    TEST_ASSERT_EQUAL_INT(-1, ret);
    TEST_ASSERT_EQUAL_UINT32(0u, rust_slm_count());
}

/* `slm xload qwen` with no total → -1 (still missing args). */
static void test_slm_shell_xload_missing_total(void)
{
    rust_slm_test_reset();
    int ret = shell_execute("slm xload qwen");
    TEST_ASSERT_EQUAL_INT(-1, ret);
    TEST_ASSERT_EQUAL_UINT32(0u, rust_slm_count());
}

/* `slm xload qwen abc` → -1 (parse_uint rejects non-digits). */
static void test_slm_shell_xload_invalid_total(void)
{
    rust_slm_test_reset();
    int ret = shell_execute("slm xload qwen abc");
    TEST_ASSERT_EQUAL_INT(-1, ret);
    TEST_ASSERT_EQUAL_UINT32(0u, rust_slm_count());
}

/* `slm xload qwen 0` → -1 (total must be > 0; otherwise we'd
 * pmm_alloc_pages(0) and stream into a zero-size buffer). */
static void test_slm_shell_xload_zero_total(void)
{
    rust_slm_test_reset();
    int ret = shell_execute("slm xload qwen 0");
    TEST_ASSERT_EQUAL_INT(-1, ret);
    TEST_ASSERT_EQUAL_UINT32(0u, rust_slm_count());
}

/* `slm xload qwen <too-large>` → -1 (cap check via
 * rust_slm_max_gguf_bytes; declines BEFORE pmm_alloc_pages, so we
 * don't actually try to grab a 4 GB buddy block in the test.) */
static void test_slm_shell_xload_oversize_total(void)
{
    rust_slm_test_reset();
    /* uint32 max is 4294967295; the registry cap is 2 GiB, so this
     * is comfortably above and exercises the cap branch. */
    int ret = shell_execute("slm xload qwen 4000000000");
    TEST_ASSERT_EQUAL_INT(-1, ret);
    TEST_ASSERT_EQUAL_UINT32(0u, rust_slm_count());
}

/* ============================================================================
 * Prompt path: capturing session + scripted logits
 * ========================================================================= */

/* Ids in rust_slm_test_build_cli_fixture: bytes below 256, then these. */
#define CLI_EOS       300u  /* tokenizer.ggml.eos_token_id */
#define CLI_ENDOFTEXT 509u
#define CLI_IM_END    511u

#define SLM_CAP_SIZE 2048

static struct {
    char     buf[SLM_CAP_SIZE];
    size_t   len;
    uint32_t flushes;
    uint32_t bad_flushes;    /* flushed with a partial UTF-8 char at the end */
    uint32_t tries;          /* try_read_char calls */
    uint32_t ctrl_c_at_try;  /* deliver Ctrl-C on this call; 0 = never */
    const char *rx;          /* bytes for try_read_char */
    bool     saw_output;     /* any write since arming: the prompt is live */
    /* Hold the prompt (#1220): if set, the first input poll after output
     * waits, by wall clock, until *hold_until is true. The decode loop
     * polls before every forward step and checks the stop flag right
     * after the poll, so the prompt is still running when the flag is set
     * and its next check sees anything requested meanwhile. */
    volatile bool *hold_until;
    bool     held;           /* the hold has happened */
    long long hold_rc;       /* test_wait_flag's result; -1 = bound expired */
} cap;

static uint8_t cli_fixture_buf[16384];
static struct shell_io slm_io;
static struct shell_session *slm_sess;

static int cap_read_char(struct shell_io *io)
{
    (void)io;
    return -1;
}

static int cap_try_read_char(struct shell_io *io)
{
    (void)io;
    cap.tries++;
    if (cap.hold_until != NULL && cap.saw_output && !cap.held) {
        cap.held = true;
        cap.hold_rc = test_wait_flag("prompt held for the second session",
                                     cap.hold_until, TEST_WAIT_S(5));
    }
    if (cap.ctrl_c_at_try != 0 && cap.tries == cap.ctrl_c_at_try) {
        return 0x03;
    }
    if (cap.rx && *cap.rx) {
        return (uint8_t)*cap.rx++;
    }
    return -1;
}

static void cap_write(struct shell_io *io, const char *buf, size_t len)
{
    (void)io;
    for (size_t i = 0; i < len && cap.len + 1 < SLM_CAP_SIZE; i++) {
        cap.buf[cap.len++] = buf[i];
    }
    cap.buf[cap.len] = '\0';
    cap.saw_output = true;
}

static void cap_flush(struct shell_io *io)
{
    (void)io;
    /* A flush that ends in a UTF-8 lead or continuation byte would show the
     * user half a character; the fixture only ever splits U+4F60. */
    if (cap.len > 0) {
        uint8_t last = (uint8_t)cap.buf[cap.len - 1];
        if (last == 0xE4 || last == 0xBD) {
            cap.bad_flushes++;
        }
    }
    cap.flushes++;
}

static bool cap_is_open(struct shell_io *io)
{
    (void)io;
    return true;
}

static void cap_clear(void)
{
    cap.len = 0;
    cap.buf[0] = '\0';
    cap.flushes = 0;
    cap.bad_flushes = 0;
    cap.tries = 0;
    cap.ctrl_c_at_try = 0;
    cap.rx = NULL;
    cap.saw_output = false;
    cap.hold_until = NULL;
    cap.held = false;
    cap.hold_rc = -2;
}

/* Bind a capturing session and load the fixture. Macros because Unity's
 * asserts `return` from the enclosing function. */
#define SLM_RESET_SESSIONS() \
    do { \
        rust_slm_test_reset(); \
        for (uint32_t i_ = 0; i_ < 4u; i_++) { \
            rust_slm_session_close(i_); \
        } \
    } while (0)

#define SLM_PROMPT_SETUP() \
    do { \
        SLM_RESET_SESSIONS(); \
        size_t size_ = 0; \
        TEST_ASSERT_EQUAL_INT(0, rust_slm_test_build_cli_fixture( \
            cli_fixture_buf, sizeof(cli_fixture_buf), &size_)); \
        TEST_ASSERT_EQUAL_INT(0, rust_slm_load((const uint8_t *)"cli", \
            cli_fixture_buf, size_)); \
        SLM_BIND_CAPTURE(); \
    } while (0)

/*
 * The launch-path tests load the program fixture instead (#1327): the cli
 * fixture (hidden 16) is below the GPU program's 256-element blocks, so a
 * program was never built from it on any boot. Its size goes to the log
 * once per boot.
 */
static size_t program_fixture_bytes;

#define SLM_PROGRAM_SETUP() \
    do { \
        SLM_RESET_SESSIONS(); \
        size_t size_ = 0; \
        TEST_ASSERT_EQUAL_INT(0, rust_slm_test_load_program_fixture( \
            (const uint8_t *)"prog", &size_)); \
        if (program_fixture_bytes == 0u) { \
            uart_printf("[slm-launch-fixture] program fixture: %u bytes\n", \
                        (unsigned)size_); \
        } \
        program_fixture_bytes = size_; \
        SLM_BIND_CAPTURE(); \
    } while (0)

/* The same for the Llama-shaped program fixture (#1431). */
#define SLM_LLAMA_PROGRAM_SETUP() \
    do { \
        SLM_RESET_SESSIONS(); \
        size_t size_ = 0; \
        TEST_ASSERT_EQUAL_INT(0, rust_slm_test_load_llama_program_fixture( \
            (const uint8_t *)"prog", &size_)); \
        SLM_BIND_CAPTURE(); \
    } while (0)

#define SLM_BIND_CAPTURE() \
    do { \
        cap_clear(); \
        memset(&slm_io, 0, sizeof(slm_io)); \
        slm_io.read_char = cap_read_char; \
        slm_io.try_read_char = cap_try_read_char; \
        slm_io.write = cap_write; \
        slm_io.flush = cap_flush; \
        slm_io.is_open = cap_is_open; \
        slm_sess = shell_session_alloc(); \
        TEST_ASSERT_NOT_NULL(slm_sess); \
        slm_sess->io = &slm_io; \
        shell_session_bind(task_current(), slm_sess); \
    } while (0)

static void slm_prompt_teardown(void)
{
    rust_slm_test_script(NULL, 0, 0);
    shell_session_unbind(task_current());
    slm_sess->io = NULL;
    shell_session_free(slm_sess);
    for (uint32_t i = 0; i < 4u; i++) {
        rust_slm_session_close(i);
    }
    rust_slm_test_reset();
}

#define SCRIPT(looping, ...) \
    do { \
        static const uint32_t ids_[] = { __VA_ARGS__ }; \
        TEST_ASSERT_EQUAL_INT(0, rust_slm_test_script( \
            ids_, sizeof(ids_) / sizeof(ids_[0]), (looping))); \
    } while (0)

/* Session 0, greedy so the scripted peak wins, enough ctx for ChatML. */
#define LAUNCH_GREEDY() \
    TEST_ASSERT_EQUAL_INT(0, shell_execute("slm launch 0 --sampler greedy --ctx 256"))

/* ---- slm launch ---- */

static void test_slm_launch_gpu_cpu_is_stored_and_reported(void)
{
    SLM_PROMPT_SETUP();
    TEST_ASSERT_EQUAL_INT(0,
        shell_execute("slm launch 0 --ctx 8 --gpu cpu --threads 3"));

    SlmSessionInfoC info;
    TEST_ASSERT_EQUAL_INT(0, rust_slm_session_info(0, &info));
    TEST_ASSERT_EQUAL_UINT32(SLM_GPU_CPU, info.gpu_mode);
    TEST_ASSERT_EQUAL_UINT32(3u, info.threads);
    TEST_ASSERT_EQUAL_UINT32(0u, info.gpu_ops);

    TEST_ASSERT_NOT_NULL(strstr(cap.buf, "backend=CPU(--gpu cpu)"));
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, cpu_par_max_lanes() >= 3u ? "threads=3 sampler="
                                                                  : "threads=3("));
    TEST_ASSERT_NULL(strstr(cap.buf, "M5.3.2"));

    /* More than there are: the banner says how many a step can use. */
    TEST_ASSERT_EQUAL_INT(0, rust_slm_session_close(0));
    cap_clear();
    TEST_ASSERT_EQUAL_INT(0,
        shell_execute("slm launch 0 --ctx 8 --gpu cpu --threads 64"));
    char want[48];
    (void)uart_snprintf(want, sizeof(want), "threads=64(%u CPU%s available)",
                        cpu_par_max_lanes(), cpu_par_max_lanes() == 1u ? "" : "s");
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, want));
    slm_prompt_teardown();
}

/*
 * Print which launch path an `slm launch` test took (#1231). The shell
 * output goes only to the test's capture buffer, so without this line a
 * hardware suite log cannot show whether a Jetson UEFI-direct boot built a
 * GPU program or stayed on the CPU, and why.
 */
static void print_launch_path(const char *test, int rc, int gpu_rc,
                              const SlmSessionGpuC *g)
{
    char banner[96];
    size_t n = 0;
    const char *b = strstr(cap.buf, "backend=");
    if (b != NULL) {
        while (b[n] != '\0' && b[n] != '\n' && b[n] != '\r' &&
               n < sizeof(banner) - 1u) {
            banner[n] = b[n];
            n++;
        }
    }
    banner[n] = '\0';
    const char *path = "none";
    if (gpu_rc == 0) {
        path = g->path == SLM_PATH_PROGRAM ? "program"
             : g->path == SLM_PATH_PER_OP  ? "per-op"
             : g->path == SLM_PATH_CPU     ? "cpu" : "unknown";
    }
    uart_printf("[slm-launch-path] %s: rc=%d path=%s banner=\"%s\" note=\"%s\"\n",
                test, rc, path, n != 0u ? banner : "(none)",
                gpu_rc == 0 ? (const char *)g->note : "");
}

/*
 * --gpu auto is the default, and where the session lands depends on the
 * boot (#1231). With no SLM-OS-built channel (QEMU, Pi 5, x86-64) it is the
 * per-op tier table. On a Jetson UEFI-direct boot the cold channel is
 * there, so `slm launch` builds a GPU program from the program fixture
 * (#1327) and the session must be on the program path, with the banner
 * "backend=GPU program(...)". The session is closed before anything is
 * asserted, so a failing check leaves nothing open on the real channel.
 */
static void test_slm_launch_defaults_to_gpu_auto(void)
{
    SLM_PROGRAM_SETUP();
    int rc = shell_execute("slm launch 0 --ctx 8");
    SlmSessionInfoC info;
    SlmSessionGpuC g;
    memset(&info, 0, sizeof(info));
    memset(&g, 0, sizeof(g));
    int info_rc = rust_slm_session_info(0, &info);
    int gpu_rc = rust_slm_session_gpu_info(0, &g);
    g.note[sizeof(g.note) - 1] = '\0';
    slm_prompt_teardown();
    print_launch_path("test_slm_launch_defaults_to_gpu_auto", rc, gpu_rc, &g);

    TEST_ASSERT_EQUAL_INT(0, rc);
    TEST_ASSERT_EQUAL_INT(0, info_rc);
    TEST_ASSERT_EQUAL_INT(0, gpu_rc);
    TEST_ASSERT_EQUAL_UINT32(SLM_GPU_AUTO, info.gpu_mode);
    TEST_ASSERT_EQUAL_UINT32(SLM_DEFAULT_THREADS, info.threads);
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, "backend="));
    if (boot_expects_cold_channel()) {
        TEST_ASSERT_EQUAL_UINT32(0u, info.gpu_ops);
        TEST_ASSERT_EQUAL_UINT32(SLM_PATH_PROGRAM, g.path);
        TEST_ASSERT_NOT_NULL(strstr(cap.buf, "backend=GPU program("));
    } else {
        TEST_ASSERT_EQUAL_UINT32(SLM_PATH_PER_OP, g.path);
        TEST_ASSERT_EQUAL_UINT32(rust_slm_gpu_tier_ops(), info.gpu_ops);
    }
}

static void test_slm_launch_rejects_bad_gpu_and_threads(void)
{
    SLM_PROMPT_SETUP();
    TEST_ASSERT_EQUAL_INT(-1, shell_execute("slm launch 0 --ctx 8 --gpu maybe"));
    TEST_ASSERT_EQUAL_INT(-1, shell_execute("slm launch 0 --ctx 8 --threads 0"));
    TEST_ASSERT_EQUAL_INT(-1, shell_execute("slm launch 0 --ctx 8 --threads x"));
    TEST_ASSERT_EQUAL_INT(-1, shell_execute("slm launch 0 --ctx 8 --threads 65"));
    SlmStatsC st;
    TEST_ASSERT_EQUAL_INT(-1, rust_slm_stats(0, &st));
    slm_prompt_teardown();
}

/*
 * --gpu on needs a GPU program (#1231). With no channel (QEMU, Pi 5, x86-64)
 * there is nothing to run one on: the launch fails, names the
 * UEFI-direct requirement, and leaves no session. On a Jetson UEFI-direct
 * boot the cold channel is there and the program fixture (#1327) is
 * program-buildable, so the launch must succeed (rc 0) with a
 * program-path session. The state is read before teardown and asserted
 * after it, so a failing check leaves nothing open on the real channel.
 */
static void test_slm_launch_gpu_on_requires_a_program(void)
{
    SLM_PROGRAM_SETUP();
    int rc = shell_execute("slm launch 0 --ctx 8 --gpu on");
    SlmSessionInfoC info;
    SlmSessionGpuC g;
    memset(&g, 0, sizeof(g));
    int info_rc = rust_slm_session_info(0, &info);
    int gpu_rc = rust_slm_session_gpu_info(0, &g);
    g.note[sizeof(g.note) - 1] = '\0';
    slm_prompt_teardown();
    print_launch_path("test_slm_launch_gpu_on_requires_a_program", rc, gpu_rc, &g);

    if (boot_expects_cold_channel()) {
        TEST_ASSERT_EQUAL_INT(0, rc);
        TEST_ASSERT_EQUAL_INT(0, info_rc);
        TEST_ASSERT_EQUAL_INT(0, gpu_rc);
        TEST_ASSERT_EQUAL_UINT32(SLM_GPU_ON, info.gpu_mode);
        TEST_ASSERT_EQUAL_UINT32(SLM_PATH_PROGRAM, g.path);
        TEST_ASSERT_NOT_NULL(strstr(cap.buf, "backend=GPU program("));
        return;
    }
    TEST_ASSERT_EQUAL_INT(-1, rc);
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, "no GPU program"));
    TEST_ASSERT_EQUAL_INT(-1, info_rc);
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, SLM_PROG_WHY_NOT_UEFI));
}

/*
 * #1336: the program fixture's weights are seeded and non-zero, so the GPU
 * program can be checked for the right numbers, not just for being built.
 * rust_slm_fixture_check runs a fixed prompt and 8 greedy steps on:
 *   - the CPU path: the host-pinned tokens, and a top-2 gap of at least 0.2
 *     at every step (precondition: under it the fixture is degenerate and
 *     this test fails, it does not pass);
 *   - the naive FP32 reference (runtime/src/slm/naive_ref.rs: its own GGUF
 *     reader, dequantizers and forward, nothing of the GPU program's plan),
 *     which must agree with the CPU path within the Q8_K bound and pick the
 *     same tokens;
 *   - the GPU program: first-step logits within 0.1 of the naive reference
 *     and the same 8 picks as it, and as the CPU path;
 *   - the per-op path: within 0.1 of the CPU path, same picks.
 * On a Jetson UEFI-direct boot the GPU program must run, and the per-op arm
 * must have run RMSNorm and GQA on the GPU with no fallback. Elsewhere
 * there is no program backend (the no-channel state, test_boot_path.h) and
 * the per-op arm runs on the CPU. Asserted after teardown, like the launch
 * tests above.
 */
static void test_slm_launch_fixture_reference_output(void)
{
    SLM_PROGRAM_SETUP();
    SlmFixtureCheckReport r;
    memset(&r, 0, sizeof(r));
    int32_t rc = rust_slm_fixture_check(0u, SLM_FIXTURE_QWEN2, &r);
    slm_prompt_teardown();
    uart_printf("[fixture-check] rc=%ld failures=0x%lx program_rc=%ld cpu_min_gap=%ld milli "
                "per-op rmsnorm gpu=%lu/%lu gqa gpu=%lu/%lu\n",
                (long)rc, (unsigned long)r.failures, (long)r.program_rc, (long)r.cpu_min_gap_milli,
                (unsigned long)r.perop_rmsnorm_gpu, (unsigned long)r.perop_rmsnorm_calls,
                (unsigned long)r.perop_gqa_gpu, (unsigned long)r.perop_gqa_calls);

    TEST_ASSERT_EQUAL_INT(0, rc);
    TEST_ASSERT_TRUE_MESSAGE((r.failures & SLM_FIXTURE_FAIL_DEGENERATE) == 0u,
                             "fixture degenerate: a CPU top-2 gap is under 0.2");
    TEST_ASSERT_TRUE_MESSAGE((r.failures & SLM_FIXTURE_FAIL_CPU_REFERENCE) == 0u,
                             "CPU picks differ from the host-pinned reference");
    TEST_ASSERT_TRUE_MESSAGE((r.failures & SLM_FIXTURE_FAIL_NAIVE_RUN) == 0u,
                             "naive reference did not run");
    TEST_ASSERT_TRUE_MESSAGE((r.failures & SLM_FIXTURE_FAIL_NAIVE_VS_CPU) == 0u,
                             "naive reference outside the Q8_K bound of the CPU path, or other picks");
    TEST_ASSERT_TRUE_MESSAGE((r.failures & SLM_FIXTURE_FAIL_PEROP_LOGITS) == 0u,
                             "per-op first-step logits outside the tolerance");
    TEST_ASSERT_TRUE_MESSAGE((r.failures & SLM_FIXTURE_FAIL_PEROP_TOKENS) == 0u,
                             "per-op picks differ from the CPU");
    TEST_ASSERT_TRUE(r.perop_rmsnorm_calls > 0u);
    TEST_ASSERT_TRUE(r.perop_gqa_calls > 0u);
    if (boot_expects_cold_channel()) {
        TEST_ASSERT_EQUAL_INT(SLM_FIXTURE_PROG_RAN, r.program_rc);
        TEST_ASSERT_TRUE_MESSAGE((r.failures & SLM_FIXTURE_FAIL_PROG_LOGITS) == 0u,
                                 "GPU program first-step logits over 0.1 from the naive reference");
        TEST_ASSERT_TRUE_MESSAGE((r.failures & SLM_FIXTURE_FAIL_PROG_TOKENS) == 0u,
                                 "GPU program picks differ from the naive reference");
        TEST_ASSERT_TRUE_MESSAGE((r.failures & SLM_FIXTURE_FAIL_PROG_CPU_TOKENS) == 0u,
                                 "GPU program picks differ from the CPU");
        TEST_ASSERT_TRUE_MESSAGE(r.perop_rmsnorm_gpu == r.perop_rmsnorm_calls &&
                                     r.perop_gqa_gpu == r.perop_gqa_calls,
                                 "per-op arm fell back to the CPU");
    } else {
        TEST_ASSERT_EQUAL_INT(SLM_FIXTURE_PROG_NO_BACKEND, r.program_rc);
        TEST_ASSERT_EQUAL_INT(-1, r.program_max_abs_micro);
        TEST_ASSERT_TRUE(r.perop_rmsnorm_gpu == 0u && r.perop_gqa_gpu == 0u);
        TEST_ASSERT_EQUAL_INT(0, r.perop_max_abs_micro);
    }
    /* No failure bit of any arm may be set. */
    TEST_ASSERT_EQUAL_HEX32(0u, r.failures);
}

/*
 * #1431: the same check on the Llama-shaped program fixture (arch llama:
 * interleaved RoPE pairs; head dim 64 with four query heads per KV head; no
 * Q/K/V biases; tied Q6_K head; Llama 3 rope_freqs). Before the fix the GPU
 * program rotated every head half-split, which on this fixture puts its
 * first-step logits about 22 from the naive reference (host test
 * llama_fixture_catches_half_split_rope) against a tolerance of 0.1.
 * Same arms and comparator as above; on a Jetson UEFI-direct boot the GPU
 * program must run and agree. The per-op arm's GPU counts are printed, not
 * asserted: that path is not what #1431 is about, and the counters report
 * any CPU fallback themselves.
 */
static void test_slm_launch_llama_fixture_reference_output(void)
{
    SLM_LLAMA_PROGRAM_SETUP();
    SlmFixtureCheckReport r;
    memset(&r, 0, sizeof(r));
    int32_t rc = rust_slm_fixture_check(0u, SLM_FIXTURE_LLAMA, &r);
    slm_prompt_teardown();
    uart_printf("[fixture-check-llama] rc=%ld failures=0x%lx program_rc=%ld program_max_abs=%ld micro "
                "cpu_min_gap=%ld milli per-op rmsnorm gpu=%lu/%lu gqa gpu=%lu/%lu\n",
                (long)rc, (unsigned long)r.failures, (long)r.program_rc, (long)r.program_max_abs_micro,
                (long)r.cpu_min_gap_milli, (unsigned long)r.perop_rmsnorm_gpu,
                (unsigned long)r.perop_rmsnorm_calls, (unsigned long)r.perop_gqa_gpu,
                (unsigned long)r.perop_gqa_calls);

    TEST_ASSERT_EQUAL_INT(0, rc);
    TEST_ASSERT_TRUE_MESSAGE((r.failures & SLM_FIXTURE_FAIL_DEGENERATE) == 0u,
                             "llama fixture degenerate: a CPU top-2 gap is under 0.2");
    TEST_ASSERT_TRUE_MESSAGE((r.failures & SLM_FIXTURE_FAIL_CPU_REFERENCE) == 0u,
                             "llama fixture: CPU picks differ from the host-pinned reference");
    TEST_ASSERT_TRUE_MESSAGE((r.failures & SLM_FIXTURE_FAIL_NAIVE_RUN) == 0u,
                             "llama fixture: naive reference did not run");
    TEST_ASSERT_TRUE_MESSAGE((r.failures & SLM_FIXTURE_FAIL_NAIVE_VS_CPU) == 0u,
                             "llama fixture: naive reference outside the Q8_K bound of the CPU path");
    TEST_ASSERT_TRUE_MESSAGE((r.failures & SLM_FIXTURE_FAIL_PEROP_LOGITS) == 0u,
                             "llama fixture: per-op first-step logits outside the tolerance");
    TEST_ASSERT_TRUE_MESSAGE((r.failures & SLM_FIXTURE_FAIL_PEROP_TOKENS) == 0u,
                             "llama fixture: per-op picks differ from the CPU");
    if (boot_expects_cold_channel()) {
        TEST_ASSERT_EQUAL_INT(SLM_FIXTURE_PROG_RAN, r.program_rc);
        TEST_ASSERT_TRUE_MESSAGE((r.failures & SLM_FIXTURE_FAIL_PROG_LOGITS) == 0u,
                                 "llama fixture: GPU program first-step logits over 0.1 from the naive reference");
        TEST_ASSERT_TRUE_MESSAGE((r.failures & SLM_FIXTURE_FAIL_PROG_TOKENS) == 0u,
                                 "llama fixture: GPU program picks differ from the naive reference");
        TEST_ASSERT_TRUE_MESSAGE((r.failures & SLM_FIXTURE_FAIL_PROG_CPU_TOKENS) == 0u,
                                 "llama fixture: GPU program picks differ from the CPU");
    } else {
        TEST_ASSERT_EQUAL_INT(SLM_FIXTURE_PROG_NO_BACKEND, r.program_rc);
    }
    TEST_ASSERT_EQUAL_HEX32(0u, r.failures);
}

/* A fixture selector the runtime does not know is refused. */
static void test_slm_fixture_check_rejects_unknown_fixture(void)
{
    SlmFixtureCheckReport r;
    TEST_ASSERT_EQUAL_INT(-1, rust_slm_fixture_check(0u, 2u, &r));
}

/* ---- slm prompt: text and options ---- */

/* The old path split on spaces, cut at SHELL_MAX_ARGS and kept the opening
 * quote. With the fixture's one-token-per-byte vocab, tokens_in is the
 * exact length of what reached the tokenizer. */
static void test_slm_prompt_long_quoted_text_arrives_whole(void)
{
    SLM_PROMPT_SETUP();
    LAUNCH_GREEDY();
    SCRIPT(0, CLI_IM_END);
#define LONG_TEXT "one two three four five six seven eight nine ten " \
                  "eleven twelve thirteen fourteen fifteen sixteen seventeen"
    TEST_ASSERT_EQUAL_INT(0, shell_execute("slm prompt 0 --raw \"" LONG_TEXT "\""));

    SlmStatsC st;
    TEST_ASSERT_EQUAL_INT(0, rust_slm_stats(0, &st));
    TEST_ASSERT_EQUAL_UINT32(sizeof(LONG_TEXT) - 1u, st.tokens_in);
    slm_prompt_teardown();
}

static void test_slm_prompt_too_many_unquoted_words_is_an_error(void)
{
    SLM_PROMPT_SETUP();
    LAUNCH_GREEDY();
    SCRIPT(0, CLI_IM_END);
    TEST_ASSERT_EQUAL_INT(-1, shell_execute(
        "slm prompt 0 --raw a b c d e f g h i j k l m n o p"));
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, "Too many arguments"));
    SlmStatsC st;
    TEST_ASSERT_EQUAL_INT(0, rust_slm_stats(0, &st));
    TEST_ASSERT_EQUAL_UINT32(0u, st.prompts_completed);
    slm_prompt_teardown();
}

/* Default: the Qwen ChatML template. --raw: the text alone, with specials
 * parsed to single ids. */
static void test_slm_prompt_renders_chatml_by_default(void)
{
    SLM_PROMPT_SETUP();
    LAUNCH_GREEDY();
    SCRIPT(0, CLI_IM_END);
    TEST_ASSERT_EQUAL_INT(0, shell_execute("slm prompt 0 hi"));
    SlmStatsC st;
    TEST_ASSERT_EQUAL_INT(0, rust_slm_stats(0, &st));
    /* <|im_start|>system\n<68-byte Qwen system prompt><|im_end|>\n
     * <|im_start|>user\nhi<|im_end|>\n<|im_start|>assistant\n */
    uint32_t bytes = 7u + 68u + 1u + 5u + 2u + 1u + 10u;
    TEST_ASSERT_EQUAL_UINT32(bytes + 3u + 2u, st.tokens_in);
    slm_prompt_teardown();
}

static void test_slm_prompt_raw_parses_specials(void)
{
    SLM_PROMPT_SETUP();
    LAUNCH_GREEDY();
    SCRIPT(0, CLI_IM_END);
    TEST_ASSERT_EQUAL_INT(0,
        shell_execute("slm prompt 0 --raw \"<|im_start|>hi<|im_end|>\""));
    SlmStatsC st;
    TEST_ASSERT_EQUAL_INT(0, rust_slm_stats(0, &st));
    TEST_ASSERT_EQUAL_UINT32(4u, st.tokens_in);
    slm_prompt_teardown();
}

static void test_slm_prompt_unescapes_newlines(void)
{
    SLM_PROMPT_SETUP();
    LAUNCH_GREEDY();
    SCRIPT(0, CLI_IM_END);
    TEST_ASSERT_EQUAL_INT(0, shell_execute("slm prompt 0 --raw \"a\\nb\""));
    SlmStatsC st;
    TEST_ASSERT_EQUAL_INT(0, rust_slm_stats(0, &st));
    TEST_ASSERT_EQUAL_UINT32(3u, st.tokens_in);
    slm_prompt_teardown();
}

static void test_slm_prompt_max_option_both_positions(void)
{
    SLM_PROMPT_SETUP();
    LAUNCH_GREEDY();

    SCRIPT(0, 'a', 'b', 'c', 'd');
    TEST_ASSERT_EQUAL_INT(0, shell_execute("slm prompt 0 --raw --max 2 hi"));
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, "ab\r\n"));
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, "stop=max"));

    cap_clear();
    SCRIPT(0, 'x', 'y', 'z');
    TEST_ASSERT_EQUAL_INT(0, shell_execute("slm prompt 0 \"hi there\" --raw --max 1"));
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, "x\r\n"));
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, "tokens=1 "));

    /* `--` makes dashes text. */
    cap_clear();
    SCRIPT(0, CLI_IM_END);
    TEST_ASSERT_EQUAL_INT(0, shell_execute("slm prompt 0 --raw -- --max"));
    SlmStatsC st;
    TEST_ASSERT_EQUAL_INT(0, rust_slm_stats(0, &st));
    TEST_ASSERT_EQUAL_UINT32(2u + 8u + 5u, st.tokens_in); /* hi + "hi there" + --max */

    TEST_ASSERT_EQUAL_INT(-1, shell_execute("slm prompt 0 --bogus hi"));
    TEST_ASSERT_EQUAL_INT(-1, shell_execute("slm prompt 0 --max"));
    TEST_ASSERT_EQUAL_INT(-1, shell_execute("slm prompt 0 --raw"));
    slm_prompt_teardown();
}

/* ---- summary line ---- */

/* total is ttft plus decode. It printed decode alone, so a CPU prompt, whose
 * prefill is most of the time, showed ttft=73100 ms total=7331 ms. */
static void test_slm_prompt_summary_total_includes_ttft(void)
{
    SLM_PROMPT_SETUP();
    SlmStatsC st;
    memset(&st, 0, sizeof(st));
    st.last_ttft_ns = 73100ull * 1000000ull;
    st.last_decode_ns = 7331ull * 1000000ull;
    st.last_stop_reason = SLM_STOP_MAX_TOKENS;
    slm_prompt_print_summary(&st, 4, 12);
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, "[slm] ttft=73100 ms  decode="));
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, " total=80431 ms tokens=4 bytes=12 stop=max"));

    /* And end to end: never below ttft. */
    cap_clear();
    LAUNCH_GREEDY();
    SCRIPT(0, 'a', 'b', CLI_EOS);
    TEST_ASSERT_EQUAL_INT(0, shell_execute("slm prompt 0 --raw hi"));
    const char *t = strstr(cap.buf, "ttft=");
    const char *tot = strstr(cap.buf, "total=");
    TEST_ASSERT_NOT_NULL(t);
    TEST_ASSERT_NOT_NULL(tot);
    unsigned long ttft = 0, total = 0;
    for (t += 5; *t >= '0' && *t <= '9'; t++) {
        ttft = ttft * 10u + (unsigned long)(*t - '0');
    }
    for (tot += 6; *tot >= '0' && *tot <= '9'; tot++) {
        total = total * 10u + (unsigned long)(*tot - '0');
    }
    TEST_ASSERT_TRUE(total >= ttft);
    slm_prompt_teardown();
}

/* ---- RMSNorm epsilon at load (#1468) ---- */

/* The load banner's epsilon line: Llama's 1e-5 read from the Llama fixture's
 * key, and the default for the cli fixture, which has no key. Both load paths
 * (`slm load`/`xload` here, boot_models.c) print it through this helper. */
static void test_slm_load_prints_rms_norm_eps(void)
{
    SLM_LLAMA_PROGRAM_SETUP();
    SlmModelInfoC mi;
    TEST_ASSERT_EQUAL_INT(0, rust_slm_get_info(0, &mi));
    TEST_ASSERT_EQUAL_UINT32(1u, mi.rms_norm_eps_from_file);
    uint32_t eps_bits;
    memcpy(&eps_bits, &mi.rms_norm_eps, sizeof(eps_bits));
    TEST_ASSERT_EQUAL_HEX32(0x3727c5acu, eps_bits); /* 1e-5f */
    slm_print_norm_eps(&mi);
    TEST_ASSERT_NOT_NULL(strstr(cap.buf,
        "[slm] rms_norm_eps=1.00e-05 (from llama.attention.layer_norm_rms_epsilon)\r\n"));
    slm_prompt_teardown();

    SLM_PROMPT_SETUP();
    TEST_ASSERT_EQUAL_INT(0, rust_slm_get_info(0, &mi));
    TEST_ASSERT_EQUAL_UINT32(0u, mi.rms_norm_eps_from_file);
    slm_print_norm_eps(&mi);
    TEST_ASSERT_NOT_NULL(strstr(cap.buf,
        "[slm] rms_norm_eps=1.00e-06 (default: the GGUF has no layer_norm_rms_epsilon key)\r\n"));
    slm_prompt_teardown();
}

/* ---- EOS ---- */

/* Id 2 was the hard-coded EOS: it must generate on here, and the id the GGUF
 * names must stop generation. */
static void test_slm_prompt_stops_on_gguf_eos_not_two(void)
{
    SLM_PROMPT_SETUP();
    LAUNCH_GREEDY();
    SCRIPT(0, 'a', 2, 'b', CLI_EOS, 'c');
    TEST_ASSERT_EQUAL_INT(0, shell_execute("slm prompt 0 --raw hi"));
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, "a\x02" "b\r\n"));
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, "stop=eos"));
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, "tokens=3 "));
    slm_prompt_teardown();
}

static void test_slm_prompt_stops_on_named_end_tokens(void)
{
    SLM_PROMPT_SETUP();
    LAUNCH_GREEDY();
    SCRIPT(0, 'a', CLI_IM_END, 'b');
    TEST_ASSERT_EQUAL_INT(0, shell_execute("slm prompt 0 --raw hi"));
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, "stop=eos"));
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, "tokens=1 "));

    cap_clear();
    SCRIPT(0, 'c', CLI_ENDOFTEXT, 'd');
    TEST_ASSERT_EQUAL_INT(0, shell_execute("slm prompt 0 --raw hi"));
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, "stop=eos"));
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, "tokens=1 "));
    slm_prompt_teardown();
}

/* ---- Streaming ---- */

static void test_slm_prompt_flushes_per_token_and_keeps_utf8_whole(void)
{
    SLM_PROMPT_SETUP();
    LAUNCH_GREEDY();
    /* U+4F60 = E4 BD A0, one byte per token, between two ASCII tokens. */
    SCRIPT(0, 'a', 0xE4, 0xBD, 0xA0, 'b', CLI_IM_END);
    cap_clear();
    TEST_ASSERT_EQUAL_INT(0, shell_execute("slm prompt 0 --raw hi"));

    TEST_ASSERT_NOT_NULL(strstr(cap.buf, "a\xE4\xBD\xA0" "b\r\n"));
    TEST_ASSERT_NULL(strstr(cap.buf, "\xEF\xBF\xBD"));
    /* a, the completed character, b. */
    TEST_ASSERT_EQUAL_UINT32(3u, cap.flushes);
    TEST_ASSERT_EQUAL_UINT32(0u, cap.bad_flushes);
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, "tokens=5 "));
    slm_prompt_teardown();
}

static void test_slm_prompt_truncated_utf8_prints_replacement_char(void)
{
    SLM_PROMPT_SETUP();
    LAUNCH_GREEDY();
    SCRIPT(0, 'a', 0xE4, CLI_IM_END);
    cap_clear();
    TEST_ASSERT_EQUAL_INT(0, shell_execute("slm prompt 0 --raw hi"));
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, "a\xEF\xBF\xBD\r\n"));
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, "tokens=2 "));
    slm_prompt_teardown();
}

/* ---- Stopping ---- */

static void test_slm_prompt_ctrl_c_stops_and_session_takes_next_prompt(void)
{
    SLM_PROMPT_SETUP();
    LAUNCH_GREEDY();
    SCRIPT(1, 'a');
    cap.ctrl_c_at_try = 20u;
    TEST_ASSERT_EQUAL_INT(0, shell_execute("slm prompt 0 --raw --max 5000 hi"));
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, "^C\r\n"));
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, "stop=stopped"));
    TEST_ASSERT_NULL(strstr(cap.buf, "tokens=5000"));

    SlmSessionInfoC info;
    TEST_ASSERT_EQUAL_INT(0, rust_slm_session_info(0, &info));
    TEST_ASSERT_EQUAL_UINT32(1u, info.stopped);
    TEST_ASSERT_EQUAL_UINT32(0u, info.busy);

    /* No `slm reset` needed. */
    cap_clear();
    SCRIPT(0, 'z', CLI_IM_END);
    TEST_ASSERT_EQUAL_INT(0, shell_execute("slm prompt 0 --raw hi"));
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, "z\r\n"));
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, "stop=eos"));
    TEST_ASSERT_EQUAL_INT(0, rust_slm_session_info(0, &info));
    TEST_ASSERT_EQUAL_UINT32(0u, info.stopped);
    slm_prompt_teardown();
}

static void test_slm_prompt_ctrl_c_interrupts_prefill(void)
{
    SLM_PROMPT_SETUP();
    LAUNCH_GREEDY();
    SCRIPT(1, 'a');
    cap.ctrl_c_at_try = 2u;
    TEST_ASSERT_EQUAL_INT(0, shell_execute("slm prompt 0 --raw abcdefgh"));
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, "stop=stopped"));
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, "tokens=0 "));
    slm_prompt_teardown();
}

static void test_slm_prompt_keeps_typeahead_for_the_next_command(void)
{
    SLM_PROMPT_SETUP();
    LAUNCH_GREEDY();
    SCRIPT(0, 'a', CLI_IM_END);
    cap.rx = "ls\r";
    TEST_ASSERT_EQUAL_INT(0, shell_execute("slm prompt 0 --raw hi"));
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, "stop=eos"));
    TEST_ASSERT_EQUAL_UINT32(3u, slm_sess->read_prefetch_len);
    TEST_ASSERT_EQUAL_INT(0, memcmp(slm_sess->read_prefetch, "ls\r", 3));
    slm_prompt_teardown();
}

/* A second shell session, as a second task. While the first runs a prompt
 * that would otherwise produce 20000 tokens, each verb must answer. The old
 * code held the shell mutex and the session lock for the whole decode, so
 * every call here would have waited for the prompt to end by itself.
 *
 * The prompt outlasts the second session by construction (#1220): its
 * first input poll after output waits until the second task has run every
 * verb, `slm stop` last (cap.hold_until). A 20000-token prompt of the
 * scripted model takes about 27 ms, less than the second session's verbs
 * on a slow board, so without the hold the prompt could end with stop=max
 * before `slm stop` arrived. After the hold the prompt runs on; only a
 * working `slm stop` ends it with stop=stopped, so a `slm stop` that does
 * nothing still fails the test (stop=max). The hold's bound expiring
 * fails it too. */
static volatile int  second_stats_rc;
static volatile int  second_close_rc;
static volatile int  second_reset_rc;
static volatile int  second_unload_rc;
static volatile int  second_stop_rc;
static volatile bool second_saw_busy;
static volatile bool second_done;

static void second_session_entry(void *arg)
{
    (void)arg;
    while (!cap.saw_output) {
        yield();
    }
    SlmSessionInfoC info;
    if (rust_slm_session_info(0, &info) == 0) {
        second_saw_busy = info.busy != 0;
    }
    second_stats_rc  = shell_execute("slm stats 0");
    second_close_rc  = shell_execute("slm close 0");
    second_reset_rc  = shell_execute("slm reset 0");
    second_unload_rc = shell_execute("slm unload 0");
    second_stop_rc   = shell_execute("slm stop 0");
    second_done = true;
}

static void test_slm_stop_from_second_session_during_prompt(void)
{
    SLM_PROMPT_SETUP();
    LAUNCH_GREEDY();
    SCRIPT(1, 'a');
    cap_clear();
    second_stats_rc = second_close_rc = second_reset_rc = -99;
    second_unload_rc = second_stop_rc = -99;
    second_saw_busy = false;
    second_done = false;
    cap.hold_until = &second_done;

    struct task *t = task_create("slm_second", second_session_entry, NULL);
    TEST_ASSERT_NOT_NULL(t);
    uint32_t cpu = task_current()->assigned_cpu;
    task_set_affinity(t, cpu);      /* not stolen: runs while the prompt waits */
    scheduler_add_task_to_cpu(t, cpu);

    TEST_ASSERT_EQUAL_INT(0, shell_execute("slm prompt 0 --raw --max 20000 hi"));
    TEST_ASSERT_TRUE(cap.held);
    TEST_ASSERT_TRUE(cap.hold_rc >= 0);   /* every verb ran while it was live */
    TEST_ASSERT_NULL(strstr(cap.buf, "stop=max"));
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, "stop=stopped"));

    /* Wall-clock bound, not a yield count (#1202): 250 ms is what the old
     * 100,000-yield bound lasted on Pi 5 with the NC axis (2.3 us per
     * yield, 230 ms, C1 run 2), rounded up. */
    TEST_ASSERT_TRUE(test_wait_flag("slm_second", &second_done,
                                    TEST_WAIT_MS(250)) >= 0);
    TEST_ASSERT_TRUE(second_saw_busy);
    TEST_ASSERT_EQUAL_INT(0, second_stats_rc);
    TEST_ASSERT_EQUAL_INT(-1, second_close_rc);
    TEST_ASSERT_EQUAL_INT(-1, second_reset_rc);
    TEST_ASSERT_EQUAL_INT(-1, second_unload_rc);
    TEST_ASSERT_EQUAL_INT(0, second_stop_rc);

    /* Everything refused above still works now it's idle. */
    TEST_ASSERT_EQUAL_INT(0, shell_execute("slm reset 0"));
    TEST_ASSERT_EQUAL_INT(0, shell_execute("slm close 0"));
    TEST_ASSERT_EQUAL_INT(0, shell_execute("slm unload 0"));
    slm_prompt_teardown();
}

/* ---- slm stats ---- */

static void test_slm_stats_no_session(void)
{
    SLM_PROMPT_SETUP();
    TEST_ASSERT_EQUAL_INT(-1, shell_execute("slm stats"));
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, "Usage: slm stats"));
    TEST_ASSERT_EQUAL_INT(-1, shell_execute("slm stats x"));
    cap_clear();
    TEST_ASSERT_EQUAL_INT(-1, shell_execute("slm stats 0"));
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, "not open"));
    TEST_ASSERT_EQUAL_INT(-1, shell_execute("slm stats 0 --profile"));
    TEST_ASSERT_EQUAL_INT(-1, shell_execute("slm stats 0 --follow"));
    SlmTelemetryC t;
    TEST_ASSERT_EQUAL_INT(-1, rust_slm_telemetry(0, 0, &t));
    TEST_ASSERT_EQUAL_INT(-1, rust_slm_telemetry_profile(0, 1));
    slm_prompt_teardown();
}

/* A session with no prompt yet shows zeros and no invented rate. */
static void test_slm_stats_before_any_prompt(void)
{
    SLM_PROMPT_SETUP();
    LAUNCH_GREEDY();
    cap_clear();
    TEST_ASSERT_EQUAL_INT(0, shell_execute("slm stats 0 --verbose"));
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, "prompts=0  tokens_in=0  tokens_out=0"));
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, "ttft     : 0 ms"));
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, "decode   : 0 tokens, 0 ms total, 0.0 tok/s"));
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, "itl      : none yet"));
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, "stop     : "));
    TEST_ASSERT_EQUAL_INT(-1, shell_execute("slm stats 0 --bogus"));
    TEST_ASSERT_EQUAL_INT(-1, shell_execute("slm stats 0 --follow x"));
    cap_clear();
    TEST_ASSERT_EQUAL_INT(0, shell_execute("slm stats 0 --follow"));
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, "no prompt running"));
    slm_prompt_teardown();
}

static void test_slm_stats_formats_every_section(void)
{
    SLM_PROMPT_SETUP();
    LAUNCH_GREEDY();
    SCRIPT(0, 'a', 'b', 'c', CLI_IM_END);
    TEST_ASSERT_EQUAL_INT(0, shell_execute("slm prompt 0 --raw hi"));
    cap_clear();
    TEST_ASSERT_EQUAL_INT(0, shell_execute("slm stats 0 --verbose --profile --gpu --power"));
    static const char *const want[] = {
        "prompts=1  tokens_in=2  tokens_out=3",
        "ttft     : ", "prefill  : 2 tokens", "decode   : 3 tokens", "stop     : eos",
        "kv_used  : ", "peak mem : ", "ops/token: ", "oov      : 0 text pieces",
        "sampler retries: n/a",
        "itl      : min ", "tokens\r\n",
        "profile  : on, 0 tokens timed", "rolling  : last ",
        "clocks   : EMC", "op tiers :", "matmul-attn", "lm_head",
        "gpu busy : n/a (not on a GPU program)",
        "mma issue time / matmul wall (derived): n/a (no op at tier 1)",
        "tensor-core share of matmul+GQA MACs (derived): n/a (no op at tier 1)",
        "SM tensor-pipe counter: n/a",
        "power    : n/a", "temperatures only",
        "backend=", "threads  : ",
    };
    for (size_t i = 0; i < sizeof(want) / sizeof(want[0]); i++) {
        if (!strstr(cap.buf, want[i])) {
            TEST_FAIL_MESSAGE(want[i]);
        }
    }
    /* --profile stays armed until turned off, and the off form says so. */
    SlmTelemetryC t;
    TEST_ASSERT_EQUAL_INT(0, rust_slm_telemetry(0, 0, &t));
    TEST_ASSERT_EQUAL_UINT32(1u, t.profile);
    cap_clear();
    TEST_ASSERT_EQUAL_INT(0, shell_execute("slm stats 0 --profile off"));
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, "profile  : off"));
    TEST_ASSERT_EQUAL_INT(0, rust_slm_telemetry(0, 0, &t));
    TEST_ASSERT_EQUAL_UINT32(0u, t.profile);
    slm_prompt_teardown();
}

/* GPU time is split at the first token, so the decode figure can be read
 * against the decode wall (it once included the prefill step and exceeded it). */
static void test_slm_stats_gpu_busy_splits_prefill(void)
{
    SLM_PROMPT_SETUP();
    SlmTelemetryC t;
    memset(&t, 0, sizeof(t));
    t.decode_ns = 1210000000ull;
    t.gpu_decode_steps = 62;
    t.gpu_decode_ns = 1200010000ull;
    t.gpu_prefill_steps = 1;
    t.gpu_prefill_ns = 28680000ull;
    t.gpu_last_ns = 20290000ull;
    t.gpu_evict_us = 63u * 52u;
    cap_clear();
    slm_stats_print_gpu_busy(&t);
    TEST_ASSERT_NOT_NULL(strstr(cap.buf,
        "gpu busy : decode 1200.01 ms over 62 steps (decode wall 1210 ms), "
        "prefill 28.68 ms over 1 steps"));
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, "last step 20.29 ms; evict 52 us per step"));
    slm_prompt_teardown();
}

/* Decode DRAM bandwidth (ADR 0005): plan bytes per forward pass times decode
 * forward passes (itl_count, not emitted tokens), against 32 bytes per EMC
 * clock. 982 MB x 256 passes in 5.16 s at 3199 MHz is 48.7 GB/s, 47.59 % of
 * 102.3 GB/s; with 257 emitted tokens the figure must not change. */
static void test_slm_stats_dram_bw_against_peak(void)
{
    SLM_PROMPT_SETUP();
    SlmTelemetryC t;
    memset(&t, 0, sizeof(t));
    t.weight_bytes = 979000000ull;
    t.kv_read_bytes = 3000000ull;
    t.decode_tokens = 257u;
    t.itl_count = 256u;
    t.decode_ns = 5160000000ull;
    cap_clear();
    slm_stats_print_dram_bw(&t, 3199000000ull);
    TEST_ASSERT_NOT_NULL(strstr(cap.buf,
        "dram bw  : decode 48.7 GB/s = 47.59 % of 102.3 GB/s LPDDR5 peak"));
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, "target llama.cpp parity 41.27 %: met"));
    /* 30 GB/s is below llama.cpp's fraction. */
    t.decode_ns = 8380000000ull;
    cap_clear();
    slm_stats_print_dram_bw(&t, 3199000000ull);
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, "29.9 GB/s = 29.30 %"));
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, ": not met"));
    memset(&t, 0, sizeof(t));
    cap_clear();
    slm_stats_print_dram_bw(&t, 3199000000ull);
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, "dram bw  : decode n/a"));
    slm_prompt_teardown();
}

/* A figure read in a second session during a prompt is live: it advances
 * between two reads, and neither a plain read nor --follow stops the prompt. */
static volatile uint64_t live_first;
static volatile uint64_t live_second;
static volatile uint32_t live_running;
static volatile int      live_stats_rc;
static volatile int      live_follow_rc;
static volatile bool     live_saw_header;
static volatile bool     live_done;

static void live_session_entry(void *arg)
{
    (void)arg;
    while (!cap.saw_output) {
        yield();
    }
    SlmTelemetryC t;
    if (rust_slm_telemetry(0, 0, &t) == 0) {
        live_first = t.decode_tokens;
        live_running = t.running;
    }
    /* Same output sink as the prompt, whose stream fills the capture quickly,
     * so make room first. */
    shell_session_bind(task_current(), slm_sess);
    cap_clear();
    live_stats_rc = shell_execute("slm stats 0 --verbose --profile --gpu");
    live_saw_header = strstr(cap.buf, "[prompt running: live]") != NULL;
    for (int i = 0; i < 2000; i++) {
        yield();
    }
    if (rust_slm_telemetry(0, 0, &t) == 0) {
        live_second = t.decode_tokens;
    }
    (void)shell_execute("slm stop 0");
    live_follow_rc = shell_execute("slm stats 0 --follow 1");
    shell_session_unbind(task_current());
    live_done = true;
}

static void test_slm_stats_live_from_second_session(void)
{
    SLM_PROMPT_SETUP();
    LAUNCH_GREEDY();
    SCRIPT(1, 'a');
    cap_clear();
    live_first = live_second = 0;
    live_running = 0;
    live_stats_rc = live_follow_rc = -99;
    live_saw_header = false;
    live_done = false;

    struct task *t = task_create("slm_live", live_session_entry, NULL);
    TEST_ASSERT_NOT_NULL(t);
    scheduler_add_task_to_cpu(t, task_current()->assigned_cpu);
    /* The looping script fills the capture buffer, so the stop reason is
     * checked from the telemetry below, not the text. */
    TEST_ASSERT_EQUAL_INT(0, shell_execute("slm prompt 0 --raw --max 200000 hi"));
    /* Wall-clock bound, not a yield count (#1202). The helper's last step,
     * `slm stats 0 --follow 1`, can sleep until the next 10 ms tick; the old
     * 100,000-yield bound lasted about 9.3 ms without the NC axis and expired
     * first in 2 of 20 Pi 5 boots. 250 ms is what that bound lasted with the
     * NC axis (2.3 us per yield, 230 ms, C1 run 2), rounded up. */
    long long live_us = test_wait_flag("slm_live", &live_done,
                                       TEST_WAIT_MS(250));
    uart_printf("[test_wait] slm_live: flag after %lld us (bound 250000 us)\n",
                live_us);
    TEST_ASSERT_TRUE(live_us >= 0);
    TEST_ASSERT_EQUAL_UINT32(1u, live_running);
    TEST_ASSERT_EQUAL_INT(0, live_stats_rc);
    TEST_ASSERT_EQUAL_INT(0, live_follow_rc);
    TEST_ASSERT_TRUE(live_second > live_first);
    TEST_ASSERT_TRUE(live_saw_header);
    /* The prompt's own figures agree with what the second session saw. */
    SlmTelemetryC s;
    TEST_ASSERT_EQUAL_INT(0, rust_slm_telemetry(0, 0, &s));
    TEST_ASSERT_EQUAL_UINT32(0u, s.running);
    TEST_ASSERT_TRUE(s.decode_tokens >= live_second);
    TEST_ASSERT_EQUAL_UINT32(SLM_STOP_USER, s.stop_reason);
    slm_prompt_teardown();
}

/* The whole per-token cost with stats disabled, on this CPU under TCG, against
 * 0.1 percent of the 23 ms bar. rust_slm_telemetry_token_cost_ns uses a scratch
 * block; the same check on the host is in telemetry.rs, with the no-heap one. */
static void test_slm_stats_disabled_cost_is_not_measurable(void)
{
    uint64_t ns = rust_slm_telemetry_token_cost_ns();
    TEST_ASSERT_TRUE(ns < 23000u);
}

static void test_slm_stop_idle_session_says_so(void)
{
    SLM_PROMPT_SETUP();
    LAUNCH_GREEDY();
    TEST_ASSERT_EQUAL_INT(0, shell_execute("slm stop 0"));
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, "no prompt running"));

    /* That stop must not cancel the next prompt. */
    cap_clear();
    SCRIPT(0, 'a', CLI_IM_END);
    TEST_ASSERT_EQUAL_INT(0, shell_execute("slm prompt 0 --raw hi"));
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, "stop=eos"));

    TEST_ASSERT_EQUAL_INT(-1, shell_execute("slm stop 3"));
    slm_prompt_teardown();
}

/* ---- Context ---- */

static void test_slm_prompt_too_long_for_ctx_says_so(void)
{
    SLM_PROMPT_SETUP();
    TEST_ASSERT_EQUAL_INT(0, shell_execute("slm launch 0 --sampler greedy --ctx 4"));
    SCRIPT(0, 'a');
    cap_clear();
    TEST_ASSERT_EQUAL_INT(0, shell_execute("slm prompt 0 --raw abcdefgh"));
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, "stop=ctx-full"));
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, "context full"));
    slm_prompt_teardown();
}

/* ---- Out of memory (#1698) ---- */

/* Bytes a position of the qwen fixture's KV cache takes: 28 layers, K and V,
 * 2 KV heads of 128, FP16. */
#define QWEN_KV_BYTES_PER_POS (28u * 2u * 2u * 128u * 2u)
/* Its trained context, so the most a session on it gets. */
#define QWEN_CTX_MAX 32768u

static uint8_t qwen_fixture_buf[4096];

/* Load it beside the cli fixture (slot 0), into slot 1. */
#define SLM_LOAD_QWEN_FIXTURE() \
    do { \
        size_t qsize_ = 0; \
        TEST_ASSERT_EQUAL_INT(0, rust_slm_test_build_qwen_fixture( \
            8u, qwen_fixture_buf, sizeof(qwen_fixture_buf), &qsize_)); \
        TEST_ASSERT_EQUAL_INT(1, rust_slm_load((const uint8_t *)"qwen", \
            qwen_fixture_buf, qsize_)); \
    } while (0)

/*
 * A context whose KV cache doesn't fit the Rust heap: the documented error,
 * no session and no memory kept, and a smaller one opens. It used to end in
 * the allocation error handler, which halts the system. The same through
 * Lua's slm.shell_exec.
 */
static void test_slm_launch_without_room_for_the_kv_cache(void)
{
    if (rust_heap_size_bytes() / QWEN_KV_BYTES_PER_POS >= QWEN_CTX_MAX) {
        TEST_IGNORE_MESSAGE("the largest KV cache fits this heap");
    }
    SLM_PROMPT_SETUP();
    SLM_LOAD_QWEN_FIXTURE();
    const size_t used = rust_heap_used_bytes();
    TEST_ASSERT_EQUAL_INT(-1, shell_execute("slm launch 1 --ctx 32768"));
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, "slm launch: session_open failed"));
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, "KV cache OOM"));

    lua_State *L = lua_slm_newstate_admin();
    TEST_ASSERT_NOT_NULL(L);
    int lua_rc = lua_slm_dostring(L,
        "assert(slm.shell_exec('slm launch 1 --ctx 32768') == -1)\n");
    lua_slm_close(L);
    TEST_ASSERT_EQUAL_INT(0, lua_rc);

    SlmSessionInfoC info;
    TEST_ASSERT_EQUAL_INT(-1, rust_slm_session_info(0, &info));
    TEST_ASSERT_EQUAL_UINT32((uint32_t)used, (uint32_t)rust_heap_used_bytes());

    cap_clear();
    TEST_ASSERT_EQUAL_INT(0, shell_execute("slm launch 1 --ctx 8"));
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, "[slm] session=0 "));
    slm_prompt_teardown();
}

/*
 * The session is open and other sessions then take the rest of the heap:
 * its prompt fails with a message, and works once there is memory again.
 */
static void test_slm_prompt_without_room_for_its_buffers(void)
{
    if (rust_heap_size_bytes() / QWEN_KV_BYTES_PER_POS >= QWEN_CTX_MAX) {
        TEST_IGNORE_MESSAGE("three sessions can't fill this heap");
    }
    SLM_PROMPT_SETUP();
    SLM_LOAD_QWEN_FIXTURE();
    /* A long context, so that its RoPE table (256 KB) outgrows the gaps the
     * other sessions leave. */
    TEST_ASSERT_EQUAL_INT(0, shell_execute("slm launch 0 --sampler greedy --ctx 8192"));
    uint32_t fillers = 0;
    uint32_t ctx = (uint32_t)(rust_heap_free_bytes() / QWEN_KV_BYTES_PER_POS) + 1u;
    while (ctx > 0u && fillers < 3u) {
        if (rust_slm_golden_open_greedy(1u, ctx) >= 0) {
            fillers++;
        } else {
            ctx--;
        }
    }
    uart_printf("[slm-oom] %u sessions fill the heap, %u bytes left\n",
                (unsigned)fillers, (unsigned)rust_heap_free_bytes());

    SCRIPT(0, 'O', 'K', CLI_IM_END);
    const size_t used = rust_heap_used_bytes();
    cap_clear();
    TEST_ASSERT_EQUAL_INT(-1, shell_execute("slm prompt 0 --raw hi"));
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, "slm prompt: failed rc=-1"));
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, "out of memory"));
    TEST_ASSERT_EQUAL_UINT32((uint32_t)used, (uint32_t)rust_heap_used_bytes());

    for (uint32_t i = 1; i <= fillers; i++) {
        TEST_ASSERT_EQUAL_INT(0, rust_slm_session_close(i));
    }
    cap_clear();
    TEST_ASSERT_EQUAL_INT(0, shell_execute("slm prompt 0 --raw hi"));
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, "OK"));
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, "stop=eos"));
    slm_prompt_teardown();
}

/* ---- Unknown session ---- */

static void test_slm_prompt_unknown_session_fails_cleanly(void)
{
    SLM_PROMPT_SETUP();
    TEST_ASSERT_EQUAL_INT(-1, shell_execute("slm prompt 3 hi"));
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, "no such session"));
    slm_prompt_teardown();
}

/* ---- A session whose model was unloaded (#1159) ---- */

static void test_slm_prompt_after_a_model_swap_is_refused(void)
{
    SLM_PROMPT_SETUP();
    TEST_ASSERT_EQUAL_INT(0, shell_execute("slm launch 0 --sampler greedy --ctx 256 --gpu cpu"));
    SCRIPT(1, 'a');
    TEST_ASSERT_EQUAL_INT(0, shell_execute("slm prompt 0 --max 2 hi"));

    /* The session is idle: the unload goes through, and the next load takes
     * the same slot. */
    TEST_ASSERT_EQUAL_INT(0, shell_execute("slm unload 0"));
    size_t size = 0;
    TEST_ASSERT_EQUAL_INT(0, rust_slm_test_build_cli_fixture(
        cli_fixture_buf, sizeof(cli_fixture_buf), &size));
    TEST_ASSERT_EQUAL_INT(0, rust_slm_load((const uint8_t *)"other", cli_fixture_buf, size));

    cap_clear();
    TEST_ASSERT_EQUAL_INT(-1, shell_execute("slm prompt 0 --max 2 hi"));
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, "the model of session 0 was unloaded"));

    TEST_ASSERT_EQUAL_INT(0, shell_execute("slm close 0"));
    TEST_ASSERT_EQUAL_INT(0, shell_execute("slm launch 0 --sampler greedy --ctx 256 --gpu cpu"));
    TEST_ASSERT_EQUAL_INT(0, shell_execute("slm prompt 0 --max 2 hi"));
    slm_prompt_teardown();
}

/* ============================================================================
 * Suite Runner
 * ========================================================================= */

int test_suite_slm_shell(void)
{
    UnityBegin("SLM Shell Verb Tests");

    RUN_TEST(test_slm_shell_load_invalid_path);
    RUN_TEST(test_slm_shell_status_with_no_models);
    RUN_TEST(test_slm_shell_dispatch_unknown_verb);
    RUN_TEST(test_slm_shell_no_verb_prints_usage);
    RUN_TEST(test_slm_shell_info_empty_slot);
    RUN_TEST(test_slm_shell_list_empty_registry);
    RUN_TEST(test_slm_shell_xload_missing_args);
    RUN_TEST(test_slm_shell_xload_missing_total);
    RUN_TEST(test_slm_shell_xload_invalid_total);
    RUN_TEST(test_slm_shell_xload_zero_total);
    RUN_TEST(test_slm_shell_xload_oversize_total);
    RUN_TEST(test_slm_launch_gpu_cpu_is_stored_and_reported);
    RUN_TEST(test_slm_launch_defaults_to_gpu_auto);
    RUN_TEST(test_slm_launch_rejects_bad_gpu_and_threads);
    RUN_TEST(test_slm_launch_gpu_on_requires_a_program);
    RUN_TEST(test_slm_launch_fixture_reference_output);
    RUN_TEST(test_slm_launch_llama_fixture_reference_output);
    RUN_TEST(test_slm_fixture_check_rejects_unknown_fixture);
    RUN_TEST(test_slm_prompt_long_quoted_text_arrives_whole);
    RUN_TEST(test_slm_prompt_too_many_unquoted_words_is_an_error);
    RUN_TEST(test_slm_prompt_renders_chatml_by_default);
    RUN_TEST(test_slm_prompt_raw_parses_specials);
    RUN_TEST(test_slm_prompt_unescapes_newlines);
    RUN_TEST(test_slm_prompt_max_option_both_positions);
    RUN_TEST(test_slm_prompt_summary_total_includes_ttft);
    RUN_TEST(test_slm_load_prints_rms_norm_eps);
    RUN_TEST(test_slm_prompt_stops_on_gguf_eos_not_two);
    RUN_TEST(test_slm_prompt_stops_on_named_end_tokens);
    RUN_TEST(test_slm_prompt_flushes_per_token_and_keeps_utf8_whole);
    RUN_TEST(test_slm_prompt_truncated_utf8_prints_replacement_char);
    RUN_TEST(test_slm_prompt_ctrl_c_stops_and_session_takes_next_prompt);
    RUN_TEST(test_slm_prompt_ctrl_c_interrupts_prefill);
    RUN_TEST(test_slm_prompt_keeps_typeahead_for_the_next_command);
    RUN_TEST(test_slm_stop_from_second_session_during_prompt);
    RUN_TEST(test_slm_stats_no_session);
    RUN_TEST(test_slm_stats_before_any_prompt);
    RUN_TEST(test_slm_stats_formats_every_section);
    RUN_TEST(test_slm_stats_gpu_busy_splits_prefill);
    RUN_TEST(test_slm_stats_dram_bw_against_peak);
    RUN_TEST(test_slm_stats_live_from_second_session);
    RUN_TEST(test_slm_stats_disabled_cost_is_not_measurable);
    RUN_TEST(test_slm_stop_idle_session_says_so);
    RUN_TEST(test_slm_prompt_too_long_for_ctx_says_so);
    RUN_TEST(test_slm_launch_without_room_for_the_kv_cache);
    RUN_TEST(test_slm_prompt_without_room_for_its_buffers);
    RUN_TEST(test_slm_prompt_unknown_session_fails_cleanly);
    RUN_TEST(test_slm_prompt_after_a_model_swap_is_refused);

    return (int)UnityEnd();
}
