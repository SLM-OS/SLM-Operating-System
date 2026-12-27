/*
 * SLM weight pager tests (#1534, WEIGHT_PAGER=ON).
 *
 * The rules of the pager are tested on the host (runtime/src/slm/
 * pager_tests.rs). Here: the same tokens as llama.cpp through this
 * architecture's kernels with the blocks taken away under the model, the
 * `slm pager` command, and the SD card source against a FAT volume in RAM.
 *
 * The model is the tiny Qwen2 fixture of test_slm_golden.c, smaller than one
 * 2 MB block. A metadata string of PAD_BYTES in front moves its weights
 * across the first block border.
 */

#include "unity.h"
#include "test_harness.h"
#include "../include/blkdev.h"
#include "../include/boot_media.h"
#include "../include/fat32.h"
#include "../include/littlefs_slm.h"
#include "../include/pmm.h"
#include "../include/ramdisk.h"
#include "../include/shell.h"
#include "../include/shell_session.h"
#include "../include/slm_ffi.h"
#include "../include/slm_pager_sd.h"
#include "../include/string.h"
#include "../include/task.h"
#include "../include/vfs.h"
#include "../lib/fatfs/ff.h"
#include <stddef.h>
#include <stdint.h>

extern const uint8_t slm_golden_tiny_start[], slm_golden_tiny_end[];
extern const uint8_t slm_golden_greedy_start[], slm_golden_greedy_end[];
extern int32_t rust_slm_golden_record(const uint8_t *rec, size_t rec_len,
                                      const char *name, uint8_t *out, size_t cap);
extern int32_t rust_slm_golden_open_greedy(uint32_t model, uint32_t max_ctx);

#define MODELS     2u
#define MAX_TOKENS 16u
/* A multiple of 32, GGUF's alignment, with the 24 bytes around the string. */
#define PAD_BYTES  (1600u * 1024u)
#define PAD_KEY    "test.pad"

static uint8_t *file; /* the padded model file */
static size_t file_len, file_pages;
static struct blkdev *card;

/* ---- output of the shell ---- */

static char out[1024];
static size_t out_len;

static int no_char(struct shell_io *io)
{
    (void)io;
    return -1;
}

static void keep(struct shell_io *io, const char *buf, size_t len)
{
    (void)io;
    for (size_t i = 0; i < len && out_len + 1 < sizeof(out); i++) {
        out[out_len++] = buf[i];
    }
    out[out_len] = '\0';
}

static void no_flush(struct shell_io *io)
{
    (void)io;
}

static bool always_open(struct shell_io *io)
{
    (void)io;
    return true;
}

static struct shell_io io;
static struct shell_session *sess;

static int run(const char *cmd)
{
    out_len = 0;
    out[0] = '\0';
    return shell_execute(cmd);
}

/* ---- set-up ---- */

static void put64(uint8_t *p, uint64_t v)
{
    memcpy(p, &v, sizeof(v));
}

/* The fixture with one more metadata entry in front: a string of PAD_BYTES. */
static void build_file(void)
{
    const size_t tiny = (size_t)(slm_golden_tiny_end - slm_golden_tiny_start);
    const size_t key = sizeof(PAD_KEY) - 1u;
    const size_t entry = 8u + key + 4u + 8u + PAD_BYTES;
    const size_t skip = (32u - entry % 32u) % 32u;
    file_len = tiny + entry + skip;
    file_pages = (file_len + PAGE_SIZE - 1u) / PAGE_SIZE;
    file = pmm_alloc_pages(file_pages);
    TEST_ASSERT_NOT_NULL(file);
    memset(file, 'x', file_len);

    uint8_t *p = file;
    uint64_t kvs = 0;
    memcpy(p, slm_golden_tiny_start, 24); /* magic, version, tensors, entries */
    memcpy(&kvs, p + 16, sizeof(kvs));
    put64(p + 16, kvs + 1u);
    p += 24;
    put64(p, key);
    memcpy(p + 8, PAD_KEY, key);
    p += 8u + key;
    const uint32_t type_string = 8;
    memcpy(p, &type_string, 4);
    put64(p + 4, PAD_BYTES + skip);
    p += 12u + PAD_BYTES + skip;
    memcpy(p, slm_golden_tiny_start + 24, tiny - 24u);
    TEST_ASSERT_EQUAL_PTR(file + file_len, p + tiny - 24u);
}

static void slm_pager_setup(void)
{
    rust_slm_test_reset();
    for (uint32_t i = 0; i < 4u; i++) {
        rust_slm_session_close(i);
    }
    memset(&io, 0, sizeof(io));
    io.read_char = no_char;
    io.try_read_char = no_char;
    io.write = keep;
    io.flush = no_flush;
    io.is_open = always_open;
    sess = shell_session_alloc();
    TEST_ASSERT_NOT_NULL(sess);
    sess->io = &io;
    shell_session_bind(task_current(), sess);

    build_file();
    static const char *const names[MODELS] = { "first", "second" };
    for (uint32_t i = 0; i < MODELS; i++) {
        TEST_ASSERT_EQUAL_INT((int)i, rust_slm_load((const uint8_t *)names[i], file, file_len));
    }
}

static void slm_pager_teardown(void)
{
    RustSlmPagerStats s;
    rust_slm_pager_stats(&s);
    if (s.on) {
        (void)shell_execute("slm pager off");
    }
    slm_pager_sd_close();
    rust_slm_trace_ctl(2, 0);
    if (sess) {
        shell_session_unbind(task_current());
        sess->io = NULL;
        shell_session_free(sess);
        sess = NULL;
    }
    for (uint32_t i = 0; i < 4u; i++) {
        rust_slm_session_close(i);
    }
    rust_slm_test_reset();
    if (card) {
        boot_media_test_clear_device();
        fatfs_disk_detach();
        ramdisk_destroy(card);
        card = NULL;
    }
    if (file) {
        pmm_free_pages(file, file_pages);
        file = NULL;
    }
}

/* ---- prompts ---- */

typedef struct {
    uint32_t ids[MAX_TOKENS];
    uint32_t count;
} tokens_t;

static int32_t take(void *user, uint32_t id, const uint8_t *bytes, size_t len)
{
    (void)bytes;
    (void)len;
    tokens_t *t = user;
    if (t->count < MAX_TOKENS) {
        t->ids[t->count] = id;
    }
    t->count++;
    return 1;
}

/* The prompt of the golden record on `model`: rust_slm_prompt_ex's result,
 * and the tokens. */
static int32_t prompt(uint32_t model, tokens_t *got)
{
    const size_t rec_len = (size_t)(slm_golden_greedy_end - slm_golden_greedy_start);
    uint8_t text[64];
    int32_t text_len = rust_slm_golden_record(slm_golden_greedy_start, rec_len,
                                              "prompt.text", text, sizeof(text));
    got->count = 0;
    int32_t session = rust_slm_golden_open_greedy(model, 64u);
    if (text_len <= 0 || session < 0) {
        return -100;
    }
    int32_t rc = rust_slm_prompt_ex((uint32_t)session, text, (size_t)text_len, SLM_PROMPT_RAW,
                                    8u, take, NULL, got);
    rust_slm_session_close((uint32_t)session);
    return rc;
}

/* Two rounds over both models give llama.cpp's tokens, and faults on the way. */
static void check_prompts(void)
{
    const size_t rec_len = (size_t)(slm_golden_greedy_end - slm_golden_greedy_start);
    tokens_t want = { 0 };
    int32_t bytes = rust_slm_golden_record(slm_golden_greedy_start, rec_len, "greedy.tokens",
                                           (uint8_t *)want.ids, sizeof(want.ids));
    TEST_ASSERT_GREATER_OR_EQUAL(8 * 4, bytes);
    for (uint32_t i = 0; i < 2u * MODELS; i++) {
        tokens_t got;
        TEST_ASSERT_EQUAL_INT(0, prompt(i % MODELS, &got));
        TEST_ASSERT_EQUAL_UINT32(8u, got.count);
        for (uint32_t t = 0; t < 8u; t++) {
            TEST_ASSERT_EQUAL_UINT32(want.ids[t], got.ids[t]);
        }
    }
    RustSlmPagerStats s;
    rust_slm_pager_stats(&s);
    TEST_ASSERT_EQUAL_UINT32(1u, s.on);
    TEST_ASSERT_EQUAL_UINT64(2u, s.pool_blocks);
    TEST_ASSERT_EQUAL_UINT64(2u, s.resident);
    TEST_ASSERT_GREATER_THAN(0, (int)s.straddle_rows);
    /* Two blocks a model, two blocks in all: each switch loads two. */
    TEST_ASSERT_EQUAL_UINT64(8u, s.faults);
    TEST_ASSERT_EQUAL_UINT64(6u, s.evictions);
    TEST_ASSERT_EQUAL_UINT64(4u, s.verified);
    TEST_ASSERT_EQUAL_UINT64(0u, s.verify_fail);
    TEST_ASSERT_EQUAL_UINT64(0u, s.errors);
    TEST_ASSERT_EQUAL_UINT64(4u * file_len, s.fill_bytes);
}

/* A failed assert returns from the function it is in: the body is one of its
 * own, so that the teardown always runs. */
#define PAGER_TEST(name) \
    static void name##_body(void); \
    static void name(void) \
    { \
        slm_pager_setup(); \
        name##_body(); \
        slm_pager_teardown(); \
    } \
    static void name##_body(void)

PAGER_TEST(test_slm_pager_same_tokens_from_ram)
{
    RustPoolStats before = rust_weight_pool_stats();
    TEST_ASSERT_EQUAL_INT(0, run("slm pager on 4"));
    check_prompts();

    TEST_ASSERT_EQUAL_INT(0, run("slm pager stats"));
    static const char start[] = "slm pager: state=on source=ram policy=LRU pool_blocks=2 "
                                "resident=2 accesses=";
    TEST_ASSERT_EQUAL_INT(0, strncmp(out, start, sizeof(start) - 1u));
    TEST_ASSERT_NOT_NULL(strstr(out, " faults=8 evictions=6 fill_bytes="));
    TEST_ASSERT_NOT_NULL(strstr(out, " verified=4 verify_fail=0 errors=0\r\n"));

    /* #1868: the replay would resize the pager's pool. The refusal reaches
     * the session that asked, and the pager keeps its blocks and policy. */
    TEST_ASSERT_EQUAL_INT(1, run("bench eviction-e2e --policy lfu"));
    TEST_ASSERT_NOT_NULL(strstr(out, "eviction-e2e: refused, the SLM weight pager"));
    TEST_ASSERT_EQUAL_UINT64(2u, rust_weight_pool_stats().allocated_blocks);
    TEST_ASSERT_EQUAL_INT(0, run("slm pager stats"));
    TEST_ASSERT_EQUAL_INT(0, strncmp(out, start, sizeof(start) - 1u));

    TEST_ASSERT_EQUAL_INT(0, run("slm pager reset"));
    TEST_ASSERT_NOT_NULL(strstr(out, " resident=0 accesses=0 hits=0 faults=0 evictions=0 "));
    TEST_ASSERT_EQUAL_INT(0, run("slm pager off"));
    TEST_ASSERT_NOT_NULL(strstr(out, "state=off "));
    RustPoolStats after = rust_weight_pool_stats();
    TEST_ASSERT_EQUAL_UINT64(before.total_blocks, after.total_blocks);
}

PAGER_TEST(test_slm_pager_bad_commands)
{
    static const char *const usage[] = {
        "slm pager", "slm pager on", "slm pager on x", "slm pager on 4 rom", "slm pager on 4 ram x",
        "slm pager on 4 sd", "slm pager on 4 sd /a /b", "slm pager on 4 sd 4=/a", "slm pager off now",
    };
    for (size_t i = 0; i < sizeof(usage) / sizeof(usage[0]); i++) {
        TEST_ASSERT_MESSAGE(run(usage[i]) == -1, usage[i]);
        TEST_ASSERT_MESSAGE(strstr(out, "Usage: slm pager") != NULL, usage[i]);
    }
    static const char *const refused[] = {
        "slm pager on 3", "slm pager on 2", "slm pager off", "slm pager reset", "slm pager on 4 sd 0=/a",
    };
    for (size_t i = 0; i < sizeof(refused) / sizeof(refused[0]); i++) {
        TEST_ASSERT_MESSAGE(run(refused[i]) == -1, refused[i]);
        TEST_ASSERT_MESSAGE(strncmp(out, "slm pager: error: ", 18) == 0, refused[i]);
    }
    RustSlmPagerStats s;
    rust_slm_pager_stats(&s);
    TEST_ASSERT_EQUAL_UINT32(0u, s.on);
}

/* ---- the SD card ---- */

static BYTE mkfs_work[4096];

/* A card with both models' files, written in turns so that neither is in one
 * piece, and one file of another size. */
static void make_card(void)
{
    static const char *const path[MODELS] = { "0:/models/first.gguf", "0:/models/second.gguf" };
    LBA_t plist[] = { 100, 0, 0, 0 };
    MKFS_PARM opt = { .fmt = FM_FAT32, .n_fat = 1 };
    static FATFS fs;
    static FIL fp[MODELS];
    UINT n = 0;

    card = ramdisk_create("pager_fat", 512u, 48u * 1024u * 1024u / 512u);
    TEST_ASSERT_NOT_NULL(card);
    fatfs_disk_attach(card);
    TEST_ASSERT_EQUAL_INT(FR_OK, f_fdisk(0, plist, mkfs_work));
    TEST_ASSERT_EQUAL_INT(FR_OK, f_mkfs("0:", &opt, mkfs_work, sizeof(mkfs_work)));
    TEST_ASSERT_EQUAL_INT(FR_OK, f_mount(&fs, "0:", 1));
    TEST_ASSERT_EQUAL_INT(FR_OK, f_mkdir("0:/models"));
    for (uint32_t i = 0; i < MODELS; i++) {
        TEST_ASSERT_EQUAL_INT(FR_OK, f_open(&fp[i], path[i], FA_WRITE | FA_CREATE_ALWAYS));
    }
    const size_t piece = 200u * 1024u;
    for (size_t at = 0; at < file_len; at += piece) {
        UINT len = (UINT)(file_len - at < piece ? file_len - at : piece);
        for (uint32_t i = 0; i < MODELS; i++) {
            TEST_ASSERT_EQUAL_INT(FR_OK, f_write(&fp[i], file + at, len, &n));
            TEST_ASSERT_EQUAL_UINT(len, n);
        }
    }
    for (uint32_t i = 0; i < MODELS; i++) {
        TEST_ASSERT_EQUAL_INT(FR_OK, f_close(&fp[i]));
    }
    TEST_ASSERT_EQUAL_INT(FR_OK, f_open(&fp[0], "0:/models/short.gguf", FA_WRITE | FA_CREATE_ALWAYS));
    TEST_ASSERT_EQUAL_INT(FR_OK, f_write(&fp[0], file, 1000u, &n));
    TEST_ASSERT_EQUAL_INT(FR_OK, f_close(&fp[0]));
    TEST_ASSERT_EQUAL_INT(FR_OK, f_mount(NULL, "0:", 0));
    fatfs_disk_detach();
    boot_media_test_set_device(card);
}

PAGER_TEST(test_slm_pager_same_tokens_from_sd)
{
    make_card();
    TEST_ASSERT_EQUAL_INT(0, run("slm pager on 4 sd 0:/models"));
    TEST_ASSERT_NOT_NULL(strstr(out, "state=on source=sd "));
    TEST_ASSERT_GREATER_THAN(5, (int)slm_pager_sd_extents(0));
    TEST_ASSERT_GREATER_THAN(5, (int)slm_pager_sd_extents(1));
    check_prompts();

    /* Any range, also across extents and from the middle of a sector. */
    static uint8_t buf[8192];
    static const uint32_t offs[] = { 0u, 1u, 511u, 200u * 1024u - 700u, 1234567u };
    for (size_t i = 0; i < sizeof(offs) / sizeof(offs[0]); i++) {
        memset(buf, 0, sizeof(buf));
        TEST_ASSERT_EQUAL_INT(0, slm_pager_sd_read(1, offs[i], buf, 5000u));
        TEST_ASSERT_EQUAL_MEMORY(file + offs[i], buf, 5000u);
    }
    TEST_ASSERT_EQUAL_INT(0, slm_pager_sd_read(0, file_len - 3u, buf, 3u));
    TEST_ASSERT_EQUAL_MEMORY(file + file_len - 3u, buf, 3u);
    TEST_ASSERT_EQUAL_INT(-1, slm_pager_sd_read(0, file_len - 3u, buf, 4u));
    TEST_ASSERT_EQUAL_INT(-1, slm_pager_sd_read(2, 0, buf, 1u));

    TEST_ASSERT_EQUAL_INT(0, run("slm pager off"));
    TEST_ASSERT_EQUAL_UINT32(0u, slm_pager_sd_extents(0));
}

/* A file that is not the model's is not used, a changed one is noticed. */
PAGER_TEST(test_slm_pager_wrong_sd_file)
{
    make_card();
    TEST_ASSERT_EQUAL_INT(-1, run("slm pager on 4 sd 0=0:/models/first.gguf 1=0:/models/short.gguf"));
    TEST_ASSERT_NOT_NULL(strstr(out, "slm pager: error: 0:/models/short.gguf (model 1): "));
    TEST_ASSERT_EQUAL_INT(-1, run("slm pager on 4 sd 0=0:/models/first.gguf 1=0:/models/none.gguf"));
    TEST_ASSERT_EQUAL_UINT32(0u, slm_pager_sd_extents(0));
    TEST_ASSERT_EQUAL_INT(-1, run("slm pager on 4 sd 0=0:/models/first.gguf"));
    TEST_ASSERT_NOT_NULL(strstr(out, "no file given for model 1"));

    /* Zero the card behind the pager's back: no tokens from wrong weights. */
    TEST_ASSERT_EQUAL_INT(0, run("slm pager on 4 sd 1=0:/models/first.gguf 0=0:/models/second.gguf"));
    static uint8_t zeros[4096];
    for (uint32_t block = 0; block < card->block_count; block += 8u) {
        TEST_ASSERT_EQUAL_INT(BLKDEV_OK, card->ops->prog(card, block, 0, zeros, sizeof(zeros)));
    }
    tokens_t got;
    (void)prompt(0, &got);
    TEST_ASSERT_EQUAL_UINT32(0u, got.count);
    RustSlmPagerStats s;
    rust_slm_pager_stats(&s);
    TEST_ASSERT_EQUAL_UINT64(1u, s.verify_fail);
    TEST_ASSERT_EQUAL_UINT64(0u, s.resident);
}

/* `slm trace save` writes version 2, with the models in the records. */
PAGER_TEST(test_slm_pager_trace_file)
{
#define TRACE_PATH "/mnt/files/pager_test.sat"
    const char *sub = NULL;
    struct lfs_mount *mnt = vfs_get_mount_ctx(TRACE_PATH, &sub);
    TEST_ASSERT_NOT_NULL(mnt);
    TEST_ASSERT_EQUAL_INT(0, run("slm pager on 4"));
    TEST_ASSERT_EQUAL_INT(0, run("slm trace start 20000"));
    tokens_t got;
    TEST_ASSERT_EQUAL_INT(0, prompt(1, &got));
    TEST_ASSERT_EQUAL_INT(0, prompt(0, &got));
    TEST_ASSERT_EQUAL_INT(0, run("slm trace stop"));
    TEST_ASSERT_EQUAL_INT(0, run("slm trace save " TRACE_PATH));

    uint32_t head[8];
    TEST_ASSERT_EQUAL_INT((int)sizeof(head), vfs_read_path(TRACE_PATH, (char *)head, sizeof(head), 0));
    uint64_t records = head[4] | (uint64_t)head[5] << 32;
    TEST_ASSERT_EQUAL_MEMORY("SAT1", head, 4);
    TEST_ASSERT_EQUAL_UINT32(2u, head[1]);
    TEST_ASSERT_EQUAL_UINT32(16u, head[2]);
    TEST_ASSERT_GREATER_THAN(100, (int)records);
    RustSlmAccessRecord first, last;
    TEST_ASSERT_EQUAL_INT(16, vfs_read_path(TRACE_PATH, (char *)&first, 16, 32));
    TEST_ASSERT_EQUAL_INT(16, vfs_read_path(TRACE_PATH, (char *)&last, 16,
                                            32 + 16 * ((size_t)records - 1u)));
    TEST_ASSERT_EQUAL_UINT(1u, first.model);
    TEST_ASSERT_EQUAL_UINT(0u, last.model);
    TEST_ASSERT_EQUAL_INT(0, littlefs_remove(mnt, sub));
}

int test_suite_slm_pager(void)
{
    UnityBegin("SLM Weight Pager Tests");

    RUN_TEST(test_slm_pager_same_tokens_from_ram);
    RUN_TEST(test_slm_pager_bad_commands);
    RUN_TEST(test_slm_pager_same_tokens_from_sd);
    RUN_TEST(test_slm_pager_wrong_sd_file);
    RUN_TEST(test_slm_pager_trace_file);

    return (int)UnityEnd();
}
