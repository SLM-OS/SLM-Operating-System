#include "unity.h"
#include "../include/blob_autoload.h"
#include "../include/blkdev.h"
#include "../include/boot_media.h"
#include "../include/fat32.h"
#include "../include/ramdisk.h"
#include "runtime_model.h"
#include "../include/shell.h"
#include "../include/slm_ffi.h"
#include "../include/uart.h"
#include "../include/vfs.h"
#include "../include/littlefs_slm.h"
#include "../include/pmm.h"
#include "../include/string.h"
#include "test_blob_helpers.h"
#include "../lib/fatfs/ff.h"

#include <stddef.h>
#include <stdint.h>

extern int32_t rust_eviction_blob_clear(uint16_t kind_id);
extern int32_t rust_eviction_blob_status(uint16_t kind_id, RustEvictionBlobStatus *out);

#define TEST_FAT32_BLOCK_SIZE   512u
#define TEST_FAT32_BLOCK_COUNT  (48u * 1024u * 1024u / 512u)
#define TEST_FAT32_VOL          "0:"

static BYTE g_test_fat_mkfs_work[4096];

static const char *find_substr(const char *haystack, const char *needle)
{
    size_t needle_len = strlen(needle);
    size_t haystack_len = strlen(haystack);

    if (needle_len == 0) return haystack;
    if (needle_len > haystack_len) return NULL;

    for (size_t i = 0; i + needle_len <= haystack_len; i++) {
        if (memcmp(haystack + i, needle, needle_len) == 0) {
            return haystack + i;
        }
    }
    return NULL;
}

static size_t build_eviction_xgb_payload(uint8_t *out, size_t out_cap)
{
    uint8_t tmp[66];
    size_t cursor = 0;
    if (out_cap < sizeof(tmp)) return 0;

    tmp[cursor++] = 'X'; tmp[cursor++] = 'G'; tmp[cursor++] = 'B'; tmp[cursor++] = '1';
    tmp[cursor++] = 1; tmp[cursor++] = 0;
    tmp[cursor++] = 0; tmp[cursor++] = 0;
    tmp[cursor++] = 1; tmp[cursor++] = 0;
    tmp[cursor++] = 3; tmp[cursor++] = 0;
    tmp[cursor++] = 0; tmp[cursor++] = 0; tmp[cursor++] = 0; tmp[cursor++] = 0;
    tmp[cursor++] = 0; tmp[cursor++] = 0;

    /* root node */
    tmp[cursor++] = 0; tmp[cursor++] = 0;
    tmp[cursor++] = 0; tmp[cursor++] = 0;
    tmp[cursor++] = 1; tmp[cursor++] = 0;
    tmp[cursor++] = 2; tmp[cursor++] = 0;
    { uint32_t bits = 0x3f000000u; memcpy(tmp + cursor, &bits, 4); cursor += 4; }
    { uint32_t bits = 0u; memcpy(tmp + cursor, &bits, 4); cursor += 4; }

    /* left leaf */
    tmp[cursor++] = 0; tmp[cursor++] = 0;
    tmp[cursor++] = 1; tmp[cursor++] = 0;
    tmp[cursor++] = 0; tmp[cursor++] = 0;
    tmp[cursor++] = 0; tmp[cursor++] = 0;
    { uint32_t bits = 0u; memcpy(tmp + cursor, &bits, 4); cursor += 4; }
    { uint32_t bits = 0x3dcccccd; memcpy(tmp + cursor, &bits, 4); cursor += 4; }

    /* right leaf */
    tmp[cursor++] = 0; tmp[cursor++] = 0;
    tmp[cursor++] = 1; tmp[cursor++] = 0;
    tmp[cursor++] = 0; tmp[cursor++] = 0;
    tmp[cursor++] = 0; tmp[cursor++] = 0;
    { uint32_t bits = 0u; memcpy(tmp + cursor, &bits, 4); cursor += 4; }
    { uint32_t bits = 0x3f4ccccd; memcpy(tmp + cursor, &bits, 4); cursor += 4; }

    memcpy(out, tmp, cursor);
    return cursor;
}

static size_t build_eviction_cacheus_config_payload(uint8_t *out, size_t out_cap)
{
    size_t cursor = 0;
    if (out_cap < 24u) return 0;
    memset(out, 0, 24u);
    /* Magic must match runtime/src/mm/eviction/runtime_cacheus.rs
     * PAYLOAD_MAGIC = b"CCFG". The previous "CCF1" value drifted from
     * the Rust validator, which rejects it with BadMagic and propagates
     * STAGE_FAILED back to blob_autoload_set. */
    out[0] = 'C'; out[1] = 'C'; out[2] = 'F'; out[3] = 'G';
    out[4] = 1; out[5] = 0;
    out[6] = 0; out[7] = 0;
    out[8] = 1; out[9] = 0;
    out[10] = 0; out[11] = 0;
    cursor = 12;
#define WRITE_CACHEUS_U32_LE(v) do {                  \
    uint32_t value_ = (v);                            \
    out[cursor + 0] = (uint8_t)(value_ & 0xFF);       \
    out[cursor + 1] = (uint8_t)((value_ >> 8) & 0xFF);\
    out[cursor + 2] = (uint8_t)((value_ >> 16) & 0xFF);\
    out[cursor + 3] = (uint8_t)((value_ >> 24) & 0xFF);\
    cursor += 4;                                      \
} while (0)
    WRITE_CACHEUS_U32_LE(0x3e4ccccdu);
    WRITE_CACHEUS_U32_LE(200u);
    WRITE_CACHEUS_U32_LE(0x3dcccccdu);
#undef WRITE_CACHEUS_U32_LE
    return cursor;
}

#ifdef CONFIG_AI_SCHEDULER
/* Byte size of a sched MLP/PPO dense payload, from the live network
 * dimensions (~528 KB today). The max-length-paths test used a fixed
 * 4 KB buffer from when the network was tiny, so the builder returned 0
 * and the test failed at "payload_len > 0" (#1044). Size buffers with
 * this instead of a literal so they track the model; at this size they
 * come from the PMM (see write_sched_dense_blob_files), since a static
 * buffer would push the test kernel past the image-size limit. */
#define SCHED_MLP_PAYLOAD_BYTES                                              \
    (12u + 4u * (AI_MLP_LAYER0_OUT * AI_MLP_LAYER0_IN + AI_MLP_LAYER0_OUT +  \
                 AI_MLP_LAYER1_OUT * AI_MLP_LAYER1_IN + AI_MLP_LAYER1_OUT +  \
                 AI_MLP_LAYER2_OUT * AI_MLP_LAYER2_IN + AI_MLP_LAYER2_OUT +  \
                 AI_SCHED_N_ACTIONS * AI_MLP_LAYER3_IN + AI_SCHED_N_ACTIONS))

static size_t build_sched_mlp_payload(uint32_t out_weight_bits,
                                      uint8_t *out,
                                      size_t out_cap)
{
    enum {
        PAYLOAD_HEADER_LEN = 12,
        W0 = AI_MLP_LAYER0_OUT * AI_MLP_LAYER0_IN,
        B0 = AI_MLP_LAYER0_OUT,
        W1 = AI_MLP_LAYER1_OUT * AI_MLP_LAYER1_IN,
        B1 = AI_MLP_LAYER1_OUT,
        W2 = AI_MLP_LAYER2_OUT * AI_MLP_LAYER2_IN,
        B2 = AI_MLP_LAYER2_OUT,
        W3 = AI_SCHED_N_ACTIONS * AI_MLP_LAYER3_IN,
        B3 = AI_SCHED_N_ACTIONS,
        FLOATS = W0 + B0 + W1 + B1 + W2 + B2 + W3 + B3,
        TOTAL = PAYLOAD_HEADER_LEN + FLOATS * 4
    };
    size_t cursor = 0;
    size_t idx = 0;

    if (out_cap < TOTAL) return 0;
    memset(out, 0, TOTAL);
    out[0] = 'S'; out[1] = 'M'; out[2] = 'L'; out[3] = '1';
    out[4] = 1; out[5] = 0;
    out[6] = 1; out[7] = 0;
    out[8] = 1; out[9] = 0;
    out[10] = (uint8_t)(AI_SCHED_N_ACTIONS & 0xFF);
    out[11] = (uint8_t)(AI_SCHED_N_ACTIONS >> 8);

    cursor = PAYLOAD_HEADER_LEN;
#define WRITE_U32_LE(bits)                                                   \
    do {                                                                     \
        uint32_t bits_ = (bits);                                             \
        out[cursor + 0] = (uint8_t)(bits_ & 0xFF);                           \
        out[cursor + 1] = (uint8_t)((bits_ >> 8) & 0xFF);                    \
        out[cursor + 2] = (uint8_t)((bits_ >> 16) & 0xFF);                   \
        out[cursor + 3] = (uint8_t)((bits_ >> 24) & 0xFF);                   \
        cursor += 4;                                                         \
    } while (0)

    for (idx = 0; idx < FLOATS; idx++) {
        uint32_t bits = 0u;
        if (idx == 0) bits = 0x3F800000u;
        if (idx == W0 + B0) bits = 0x3F800000u;
        if (idx == W0 + B0 + W1 + B1) bits = 0x3F800000u;
        if (idx == W0 + B0 + W1 + B1 + W2 + B2) bits = out_weight_bits;
        WRITE_U32_LE(bits);
    }
#undef WRITE_U32_LE

    return cursor;
}

static size_t build_sched_config_payload(uint8_t *out, size_t out_cap)
{
    size_t cursor = 0;
    if (out_cap < 32u) return 0;
    memset(out, 0, 32u);
    out[0] = 'S'; out[1] = 'C'; out[2] = 'F'; out[3] = '1';
    out[4] = 1; out[5] = 0;
    out[6] = 1; out[7] = 0;
    out[8] = 1; out[9] = 0;
    out[10] = 0; out[11] = 0;
    cursor = 12;
#define WRITE_U32_LE(v) do {                         \
    uint32_t bits_ = (v);                            \
    out[cursor + 0] = (uint8_t)(bits_ & 0xFF);       \
    out[cursor + 1] = (uint8_t)((bits_ >> 8) & 0xFF);\
    out[cursor + 2] = (uint8_t)((bits_ >> 16) & 0xFF);\
    out[cursor + 3] = (uint8_t)((bits_ >> 24) & 0xFF);\
    cursor += 4;                                     \
} while (0)
    WRITE_U32_LE(0u);
    WRITE_U32_LE(1u);
    WRITE_U32_LE(1u);
    WRITE_U32_LE(1u);
    WRITE_U32_LE(4u);
#undef WRITE_U32_LE
    return cursor;
}
static size_t build_sched_thresholds_payload(uint64_t critical_ns,
                                             uint64_t high_ns,
                                             uint64_t boost_ns,
                                             uint8_t *out,
                                             size_t out_cap)
{
    size_t cursor = 0;
    if (out_cap < 36u) return 0;
    memset(out, 0, 36u);
    out[0] = 'S'; out[1] = 'T'; out[2] = 'H'; out[3] = '1';
    out[4] = 1; out[5] = 0;
    out[6] = 1; out[7] = 0;
    out[8] = 1; out[9] = 0;
    /* action_count must be 0 for thresholds (parse_sched_thresholds_payload
     * rejects anything else); this builder used AI_SCHED_N_ACTIONS, so
     * every thresholds blob it made failed to stage (#1044). */
    out[10] = 0; out[11] = 0;
    cursor = 12;
#define WRITE_U64_LE(v) do {                               \
    uint64_t value_ = (v);                                 \
    out[cursor + 0] = (uint8_t)(value_ & 0xFF);            \
    out[cursor + 1] = (uint8_t)((value_ >> 8) & 0xFF);     \
    out[cursor + 2] = (uint8_t)((value_ >> 16) & 0xFF);    \
    out[cursor + 3] = (uint8_t)((value_ >> 24) & 0xFF);    \
    out[cursor + 4] = (uint8_t)((value_ >> 32) & 0xFF);    \
    out[cursor + 5] = (uint8_t)((value_ >> 40) & 0xFF);    \
    out[cursor + 6] = (uint8_t)((value_ >> 48) & 0xFF);    \
    out[cursor + 7] = (uint8_t)((value_ >> 56) & 0xFF);    \
    cursor += 8;                                           \
} while (0)
    WRITE_U64_LE(critical_ns);
    WRITE_U64_LE(high_ns);
    WRITE_U64_LE(boost_ns);
#undef WRITE_U64_LE
    return cursor;
}
static size_t build_sched_rebalance_payload(uint32_t enabled,
                                            uint32_t interval_ticks,
                                            uint32_t imbalance_min,
                                            uint8_t *out,
                                            size_t out_cap)
{
    size_t cursor = 0;
    if (out_cap < 24u) return 0;
    memset(out, 0, 24u);
    out[0] = 'S'; out[1] = 'R'; out[2] = 'B'; out[3] = '1';
    out[4] = 1; out[5] = 0;
    out[6] = 1; out[7] = 0;
    out[8] = 1; out[9] = 0;
    out[10] = 0; out[11] = 0;
    cursor = 12;
#define WRITE_REBAL_U32_LE(v) do {                      \
    uint32_t value_ = (v);                              \
    out[cursor + 0] = (uint8_t)(value_ & 0xFF);         \
    out[cursor + 1] = (uint8_t)((value_ >> 8) & 0xFF);  \
    out[cursor + 2] = (uint8_t)((value_ >> 16) & 0xFF); \
    out[cursor + 3] = (uint8_t)((value_ >> 24) & 0xFF); \
    cursor += 4;                                        \
} while (0)
    WRITE_REBAL_U32_LE(enabled);
    WRITE_REBAL_U32_LE(interval_ticks);
    WRITE_REBAL_U32_LE(imbalance_min);
#undef WRITE_REBAL_U32_LE
    return cursor;
}
#endif /* CONFIG_AI_SCHEDULER for sched helpers */

static int write_binary_file(const char *path, const uint8_t *data, size_t len)
{
    const char *subpath = NULL;
    struct lfs_mount *mnt = (struct lfs_mount *)vfs_get_mount_ctx(path, &subpath);
    int fd;
    if (!mnt || !subpath) return -1;
    fd = littlefs_file_open(mnt, subpath, LFS_O_WRONLY | LFS_O_CREAT | LFS_O_TRUNC);
    if (fd < 0) return -1;
    if (littlefs_file_write(mnt, fd, data, len) != (int)len) {
        littlefs_file_close(mnt, fd);
        return -1;
    }
    littlefs_file_close(mnt, fd);
    return 0;
}

static int read_text_file(const char *path, char *buf, size_t cap)
{
    int n = vfs_read_path(path, buf, cap - 1, 0);
    if (n < 0) return n;
    buf[n] = '\0';
    return n;
}

static void build_managed_path(char *out, size_t cap,
                               const char *domain, const char *kind)
{
    size_t pos = 0;
    size_t dir_len = strlen(BLOB_AUTOLOAD_STORE_DIR);
    size_t domain_len = strlen(domain);
    size_t kind_len = strlen(kind);

    TEST_ASSERT_TRUE(dir_len + 1 + domain_len + 1 + kind_len + 5 < cap);
    memcpy(out + pos, BLOB_AUTOLOAD_STORE_DIR, dir_len);
    pos += dir_len;
    out[pos++] = '/';
    memcpy(out + pos, domain, domain_len);
    pos += domain_len;
    out[pos++] = '-';
    memcpy(out + pos, kind, kind_len);
    pos += kind_len;
    memcpy(out + pos, ".blob", 5);
    pos += 5;
    out[pos] = '\0';
}

static int remove_file(const char *path)
{
    const char *subpath = NULL;
    struct lfs_mount *mnt = (struct lfs_mount *)vfs_get_mount_ctx(path, &subpath);
    if (!mnt || !subpath) return -1;
    return littlefs_remove(mnt, subpath);
}

static void make_boot_media_fat_volume(struct blkdev **out_dev)
{
    struct blkdev *dev;
    LBA_t plist[] = { 100, 0, 0, 0 };
    MKFS_PARM opt = {
        .fmt     = FM_FAT32,
        .n_fat   = 1,
        .align   = 0,
        .n_root  = 0,
        .au_size = 0,
    };
    FATFS fs;

    TEST_ASSERT_NOT_NULL(out_dev);
    dev = ramdisk_create("autoload_fat",
                         TEST_FAT32_BLOCK_SIZE,
                         TEST_FAT32_BLOCK_COUNT);
    TEST_ASSERT_NOT_NULL(dev);
    fatfs_disk_attach(dev);
    TEST_ASSERT_EQUAL_INT(FR_OK, f_fdisk(0, plist, g_test_fat_mkfs_work));
    TEST_ASSERT_EQUAL_INT(FR_OK, f_mkfs(TEST_FAT32_VOL, &opt,
                                        g_test_fat_mkfs_work,
                                        sizeof(g_test_fat_mkfs_work)));
    TEST_ASSERT_EQUAL_INT(FR_OK, f_mount(&fs, TEST_FAT32_VOL, 1));
    TEST_ASSERT_EQUAL_INT(FR_OK, f_mount(NULL, TEST_FAT32_VOL, 0));
    fatfs_disk_detach();
    *out_dev = dev;
}

static void destroy_boot_media_fat_volume(struct blkdev *dev)
{
    boot_media_test_clear_device();
    fatfs_disk_detach();
    if (dev) {
        ramdisk_destroy(dev);
    }
}

/*
 * `f_open(FA_CREATE_ALWAYS)` creates the file but NOT missing
 * parent directories — passing a path whose parent doesn't exist
 * returns FR_NO_PATH (#486). Walk the path's intermediate "/"
 * separators and `f_mkdir` each ancestor under the volume root.
 *
 * Idempotent (FR_EXIST is treated as success). Skips the volume
 * prefix (e.g. "0:") and the final filename. The caller must
 * already have a FAT volume mounted.
 *
 * For "0:/slmstore/autoload/foo.bin" this `f_mkdir`s
 * "0:/slmstore" then "0:/slmstore/autoload"; for "0:/foo.bin"
 * (top-level), it's a no-op.
 */
static void ensure_fat_parent_dirs(const char *path)
{
    char buf[VFS_MAX_PATH];
    size_t len = strlen(path);
    TEST_ASSERT_MESSAGE(len > 0 && len < sizeof(buf),
                        "ensure_fat_parent_dirs: path too long or empty");
    memcpy(buf, path, len + 1);

    /* Skip the "0:" volume prefix when looking for dir separators. */
    char *cursor = buf;
    if (buf[0] && buf[1] == ':') {
        cursor = buf + 2;
    }

    /* mkdir each "/"-terminated prefix EXCEPT the final filename
     * (which is everything after the last slash). */
    char *last_slash = NULL;
    for (char *p = cursor; *p; p++) {
        if (*p == '/') last_slash = p;
    }
    if (!last_slash || last_slash == cursor) {
        return;  /* "0:/foo.bin" or similar — no parent dirs to create. */
    }

    for (char *p = cursor + 1; p < last_slash; p++) {
        if (*p == '/') {
            *p = '\0';
            FRESULT r = f_mkdir(buf);
            TEST_ASSERT_MESSAGE(r == FR_OK || r == FR_EXIST,
                                "ensure_fat_parent_dirs: f_mkdir of intermediate dir failed");
            *p = '/';
        }
    }
    /* The deepest parent — between the last interior slash and the
     * final slash. */
    *last_slash = '\0';
    FRESULT r = f_mkdir(buf);
    TEST_ASSERT_MESSAGE(r == FR_OK || r == FR_EXIST,
                        "ensure_fat_parent_dirs: f_mkdir of leaf parent dir failed");
    *last_slash = '/';
}

static void write_boot_media_fat_file(const char *path, const void *data, UINT len)
{
    struct blkdev *dev = boot_media_acquire();
    FATFS fs;
    FIL fp;
    UINT written = 0;

    TEST_ASSERT_NOT_NULL(dev);
    fatfs_disk_attach(dev);
    TEST_ASSERT_EQUAL_INT(FR_OK, f_mount(&fs, TEST_FAT32_VOL, 1));
    ensure_fat_parent_dirs(path);
    TEST_ASSERT_EQUAL_INT(FR_OK, f_open(&fp, path, FA_WRITE | FA_CREATE_ALWAYS));
    TEST_ASSERT_EQUAL_INT(FR_OK, f_write(&fp, data, len, &written));
    TEST_ASSERT_EQUAL_UINT(len, written);
    TEST_ASSERT_EQUAL_INT(FR_OK, f_close(&fp));
    TEST_ASSERT_EQUAL_INT(FR_OK, f_mount(NULL, TEST_FAT32_VOL, 0));
    fatfs_disk_detach();
    boot_media_release(dev);
}

static void write_boot_media_fat_autoload_conf(const char *text)
{
    struct blkdev *dev = boot_media_acquire();
    FATFS fs;
    FIL fp;
    UINT written = 0;
    UINT len = (UINT)strlen(text);

    TEST_ASSERT_NOT_NULL(dev);
    fatfs_disk_attach(dev);
    TEST_ASSERT_EQUAL_INT(FR_OK, f_mount(&fs, TEST_FAT32_VOL, 1));
    /* Sentinel path: the conf file itself only needs `0:/slmstore`,
     * but the larger fixture also pre-creates `0:/slmstore/autoload`
     * so subsequent `write_boot_media_fat_file` calls in the same
     * test (which write blobs into autoload/) don't have to
     * re-mkdir. The trailing `.placeholder` component is dropped
     * by ensure_fat_parent_dirs's "skip the final filename" rule;
     * only the two ancestors are created. */
    ensure_fat_parent_dirs("0:/slmstore/autoload/.placeholder");
    TEST_ASSERT_EQUAL_INT(FR_OK, f_open(&fp, "0:/slmstore/blob_autoload.conf", FA_WRITE | FA_CREATE_ALWAYS));
    TEST_ASSERT_EQUAL_INT(FR_OK, f_write(&fp, text, len, &written));
    TEST_ASSERT_EQUAL_UINT(len, written);
    TEST_ASSERT_EQUAL_INT(FR_OK, f_close(&fp));
    TEST_ASSERT_EQUAL_INT(FR_OK, f_mount(NULL, TEST_FAT32_VOL, 0));
    fatfs_disk_detach();
    boot_media_release(dev);
}

/* Only used by the CONFIG_AI_SCHEDULER tests below; gate to silence
 * `-Werror=unused-function` on default builds (issue #399). */
#ifdef CONFIG_AI_SCHEDULER
static void build_long_path(char *out, size_t cap,
                            const char *stem, char fill,
                            const char *suffix)
{
    static const char prefix[] = "/mnt/files/";
    size_t prefix_len = sizeof(prefix) - 1;
    size_t stem_len = strlen(stem);
    size_t suffix_len = strlen(suffix);
    size_t target_len = VFS_MAX_PATH - 1;
    size_t fill_len;

    TEST_ASSERT_TRUE(cap >= VFS_MAX_PATH);
    TEST_ASSERT_TRUE(target_len > prefix_len + stem_len + suffix_len);
    fill_len = target_len - prefix_len - stem_len - suffix_len;

    memcpy(out, prefix, prefix_len);
    memcpy(out + prefix_len, stem, stem_len);
    memset(out + prefix_len + stem_len, fill, fill_len);
    memcpy(out + prefix_len + stem_len + fill_len, suffix, suffix_len);
    out[target_len] = '\0';
}
#endif /* CONFIG_AI_SCHEDULER for build_long_path */

/*
 * Per-test reset (#486). Without this, state leaks between tests:
 *
 *   - Tests #2/#3/#4/#5 explicitly remove `.fat-authoritative` at end
 *     but tests #8 onward leave it dirty. A subsequent test that
 *     calls `blob_autoload_set` *without* injecting a test FAT device
 *     hits `if (fat_authoritative) return -1` in
 *     `blob_autoload_mutate_entry` once the production-cache f_mount
 *     fails — the test fails at the set line with -1.
 *
 *   - The `boot_media` test-device pointer and the FatFs disk shim
 *     are also left attached on assertion failure. Clearing them in
 *     setUp() means a leak in test N doesn't cascade to test N+1.
 *
 * Unity defines setUp() as a weak symbol; this strong override fires
 * before every RUN_TEST in the whole test binary. The reset is safe
 * for non-blob_autoload suites: clearing a NULL test_dev is a no-op,
 * detaching an already-detached FatFs disk is a no-op, and removing
 * a missing `.fat-authoritative` returns an error we deliberately
 * ignore.
 *
 * Future suite-specific setup should NOT redefine setUp() — that
 * would silently displace this reset for every other suite in the
 * binary. Add an explicit reset helper called from each affected
 * test instead (e.g. `my_suite_test_reset()`).
 */
void setUp(void)
{
    boot_media_test_clear_device();
    fatfs_disk_detach();
    (void)remove_file(BLOB_AUTOLOAD_STORE_DIR "/.fat-authoritative");
}

static void test_blob_autoload_init_files_creates_conf(void)
{
    char buf[256];
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_init_files());
    TEST_ASSERT_TRUE(read_text_file(BLOB_AUTOLOAD_CONF_PATH, buf, sizeof(buf)) > 0);
    TEST_ASSERT_NOT_NULL(find_substr(buf, "Runtime blob autoload config"));
}

static void test_blob_autoload_uses_fat_backup_when_primary_empty(void)
{
    struct blkdev *fat_dev = NULL;
    char path[VFS_MAX_PATH];
    struct blob_autoload_info info;
    char fat_conf[256];
    uint8_t ev_payload[80];
    uint8_t ev_blob[128];
    size_t ev_payload_len = build_eviction_xgb_payload(ev_payload, sizeof(ev_payload));
    size_t ev_blob_len = build_outer_blob(1, ev_payload, ev_payload_len, ev_blob, sizeof(ev_blob));
    uint32_t checksum = fnv1a32(ev_blob, ev_blob_len);

    TEST_ASSERT_TRUE(ev_payload_len > 0);
    TEST_ASSERT_TRUE(ev_blob_len > 0);

    make_boot_media_fat_volume(&fat_dev);
    boot_media_test_set_device(fat_dev);
    write_boot_media_fat_file("0:/slmstore/autoload/eviction-xgboost.blob",
                              ev_blob, (UINT)ev_blob_len);
    uart_snprintf(fat_conf, sizeof(fat_conf),
                  "# Runtime blob autoload config\n"
                  "eviction xgboost 0:/slmstore/autoload/eviction-xgboost.blob %u %08x\n",
                  (unsigned)ev_blob_len, (unsigned)checksum);
    write_boot_media_fat_file("0:/slmstore/blob_autoload.conf", "", 0);
    write_boot_media_fat_file("0:/slmstore/blob_autoload.conf.bak",
                              fat_conf, (UINT)strlen(fat_conf));

    TEST_ASSERT_EQUAL_INT(0, blob_autoload_get("eviction", "xgboost", path, sizeof(path)));
    TEST_ASSERT_EQUAL_STRING("0:/slmstore/autoload/eviction-xgboost.blob", path);
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_info_get("eviction", "xgboost", &info));
    TEST_ASSERT_EQUAL_UINT32(ev_blob_len, info.size_bytes);
    TEST_ASSERT_EQUAL_UINT32(checksum, info.checksum);

    destroy_boot_media_fat_volume(fat_dev);
}

/* A blob that is really gone is not a read error: its entry is dropped, and
 * the other policies can still be set. */
static void test_blob_autoload_set_drops_entry_whose_blob_is_gone(void)
{
    struct blkdev *fat_dev = NULL;
    char path[VFS_MAX_PATH];
    uint8_t payload[80];
    uint8_t blob[128];
    size_t payload_len = build_eviction_cacheus_config_payload(payload, sizeof(payload));
    size_t blob_len = build_outer_blob(3, payload, payload_len, blob, sizeof(blob));

    TEST_ASSERT_TRUE(blob_len > 0);
    make_boot_media_fat_volume(&fat_dev);
    boot_media_test_set_device(fat_dev);
    write_boot_media_fat_autoload_conf(
        "# Runtime blob autoload config\n"
        "eviction xgboost 0:/slmstore/autoload/eviction-xgboost.blob 123 89abcdef\n"
        "eviction mlp 0:/no*such.blob 123 89abcdef\n"
        "sched config /nosuch/config.blob 123 89abcdef\n"
        "sched ppo /mnt/files/nosuch/ppo.blob 123 89abcdef\n");
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_get("eviction", "xgboost", path, sizeof(path)));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_get("sched", "ppo", path, sizeof(path)));

    TEST_ASSERT_EQUAL_INT(0, write_binary_file("/mnt/files/gone.blob", blob, blob_len));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_set("eviction", "cacheus_config", "/mnt/files/gone.blob"));
    TEST_ASSERT_EQUAL_INT(1, blob_autoload_get("eviction", "xgboost", path, sizeof(path)));
    TEST_ASSERT_EQUAL_INT(1, blob_autoload_get("eviction", "mlp", path, sizeof(path)));
    TEST_ASSERT_EQUAL_INT(1, blob_autoload_get("sched", "config", path, sizeof(path)));
    TEST_ASSERT_EQUAL_INT(1, blob_autoload_get("sched", "ppo", path, sizeof(path)));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_get("eviction", "cacheus_config", path, sizeof(path)));

    TEST_ASSERT_EQUAL_INT(0, blob_autoload_clear("eviction", "cacheus_config"));
    destroy_boot_media_fat_volume(fat_dev);
}

static void test_blob_autoload_set_get_clear_round_trip(void)
{
    char path[VFS_MAX_PATH];
    char managed_path[VFS_MAX_PATH];
    struct blob_autoload_info info;
    uint8_t ev_payload[80];
    uint8_t ev_blob[128];
    size_t ev_payload_len = build_eviction_xgb_payload(ev_payload, sizeof(ev_payload));
    size_t ev_blob_len = build_outer_blob(1, ev_payload, ev_payload_len, ev_blob, sizeof(ev_blob));

    TEST_ASSERT_TRUE(ev_payload_len > 0);
    TEST_ASSERT_TRUE(ev_blob_len > 0);
    build_managed_path(managed_path, sizeof(managed_path), "eviction", "xgboost");
    TEST_ASSERT_EQUAL_INT(0, write_binary_file("/mnt/files/xgb.blob", ev_blob, ev_blob_len));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_set("eviction", "xgboost", "/mnt/files/xgb.blob"));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_get("eviction", "xgboost", path, sizeof(path)));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_info_get("eviction", "xgboost", &info));
    TEST_ASSERT_EQUAL_STRING(managed_path, path);
    TEST_ASSERT_EQUAL_STRING(managed_path, info.path);
    TEST_ASSERT_EQUAL_UINT32(ev_blob_len, info.size_bytes);
    TEST_ASSERT_EQUAL_UINT32(fnv1a32(ev_blob, ev_blob_len), info.checksum);

#ifdef CONFIG_AI_SCHEDULER
    {
        uint8_t sched_payload[40];
        uint8_t sched_blob[128];
        size_t sched_payload_len = build_sched_config_payload(sched_payload, sizeof(sched_payload));
        size_t sched_blob_len = build_outer_blob(SCHED_MODEL_KIND_CONFIG, sched_payload, sched_payload_len,
                                                 sched_blob, sizeof(sched_blob));

        TEST_ASSERT_TRUE(sched_payload_len > 0);
        TEST_ASSERT_TRUE(sched_blob_len > 0);
        TEST_ASSERT_EQUAL_INT(0, write_binary_file("/mnt/files/sched.cfg", sched_blob, sched_blob_len));
    }
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_set("sched", "config", "/mnt/files/sched.cfg"));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_get("sched", "config", path, sizeof(path)));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_info_get("sched", "config", &info));
    build_managed_path(managed_path, sizeof(managed_path), "sched", "config");
    TEST_ASSERT_EQUAL_STRING(managed_path, path);
    TEST_ASSERT_EQUAL_STRING(managed_path, info.path);
    TEST_ASSERT_TRUE(info.size_bytes > 0);
    TEST_ASSERT_TRUE(info.checksum != 0);

    {
        uint8_t thresholds_payload[48];
        uint8_t thresholds_blob[128];
        size_t thresholds_payload_len =
            build_sched_thresholds_payload(10u * 1000000u,
                                          50u * 1000000u,
                                          100u * 1000000u,
                                          thresholds_payload,
                                          sizeof(thresholds_payload));
        size_t thresholds_blob_len =
            build_outer_blob(SCHED_MODEL_KIND_THRESHOLDS,
                             thresholds_payload,
                             thresholds_payload_len,
                             thresholds_blob,
                             sizeof(thresholds_blob));

        TEST_ASSERT_TRUE(thresholds_payload_len > 0);
        TEST_ASSERT_TRUE(thresholds_blob_len > 0);
        TEST_ASSERT_EQUAL_INT(0, write_binary_file("/mnt/files/sched.thresholds",
                                                   thresholds_blob, thresholds_blob_len));
    }
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_set("sched", "thresholds", "/mnt/files/sched.thresholds"));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_get("sched", "thresholds", path, sizeof(path)));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_info_get("sched", "thresholds", &info));
    build_managed_path(managed_path, sizeof(managed_path), "sched", "thresholds");
    TEST_ASSERT_EQUAL_STRING(managed_path, path);
    TEST_ASSERT_EQUAL_STRING(managed_path, info.path);
    TEST_ASSERT_TRUE(info.size_bytes > 0);
    TEST_ASSERT_TRUE(info.checksum != 0);

    {
        uint8_t rebalance_payload[32];
        uint8_t rebalance_blob[128];
        size_t rebalance_payload_len =
            build_sched_rebalance_payload(1u, 7u, 2u,
                                          rebalance_payload,
                                          sizeof(rebalance_payload));
        size_t rebalance_blob_len =
            build_outer_blob(SCHED_MODEL_KIND_REBALANCE,
                             rebalance_payload,
                             rebalance_payload_len,
                             rebalance_blob,
                             sizeof(rebalance_blob));

        TEST_ASSERT_TRUE(rebalance_payload_len > 0);
        TEST_ASSERT_TRUE(rebalance_blob_len > 0);
        TEST_ASSERT_EQUAL_INT(0, write_binary_file("/mnt/files/sched.rebalance",
                                                   rebalance_blob, rebalance_blob_len));
    }
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_set("sched", "rebalance", "/mnt/files/sched.rebalance"));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_get("sched", "rebalance", path, sizeof(path)));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_info_get("sched", "rebalance", &info));
    build_managed_path(managed_path, sizeof(managed_path), "sched", "rebalance");
    TEST_ASSERT_EQUAL_STRING(managed_path, path);
    TEST_ASSERT_EQUAL_STRING(managed_path, info.path);
    TEST_ASSERT_TRUE(info.size_bytes > 0);
    TEST_ASSERT_TRUE(info.checksum != 0);
#else
    TEST_ASSERT_NOT_EQUAL(0, blob_autoload_set("sched", "config", "/mnt/files/sched.cfg"));
#endif

    TEST_ASSERT_EQUAL_INT(0, blob_autoload_clear("eviction", "xgboost"));
    TEST_ASSERT_EQUAL_INT(1, blob_autoload_get("eviction", "xgboost", path, sizeof(path)));
}

static void test_blob_boot_autoload_activates_runtime_blobs(void)
{
    uint8_t ev_payload[80];
#ifdef CONFIG_AI_SCHEDULER
    uint8_t sched_payload[40];
    uint8_t thresholds_payload[48];
    uint8_t rebalance_payload[32];
#endif
    uint8_t ev_blob[128];
#ifdef CONFIG_AI_SCHEDULER
    uint8_t sched_blob[128];
    uint8_t thresholds_blob[128];
    uint8_t rebalance_blob[128];
#endif
    size_t ev_payload_len = build_eviction_xgb_payload(ev_payload, sizeof(ev_payload));
    size_t ev_blob_len = build_outer_blob(1, ev_payload, ev_payload_len, ev_blob, sizeof(ev_blob));
    RustEvictionBlobStatus ev_status = {0};
#ifdef CONFIG_AI_SCHEDULER
    size_t sched_payload_len = build_sched_config_payload(sched_payload, sizeof(sched_payload));
    size_t sched_blob_len = build_outer_blob(SCHED_MODEL_KIND_CONFIG, sched_payload, sched_payload_len,
                                             sched_blob, sizeof(sched_blob));
    size_t thresholds_payload_len =
        build_sched_thresholds_payload(10u * 1000000u,
                                      50u * 1000000u,
                                      100u * 1000000u,
                                      thresholds_payload,
                                      sizeof(thresholds_payload));
    size_t thresholds_blob_len =
        build_outer_blob(SCHED_MODEL_KIND_THRESHOLDS, thresholds_payload, thresholds_payload_len,
                         thresholds_blob, sizeof(thresholds_blob));
    size_t rebalance_payload_len =
        build_sched_rebalance_payload(1u, 7u, 2u,
                                      rebalance_payload,
                                      sizeof(rebalance_payload));
    size_t rebalance_blob_len =
        build_outer_blob(SCHED_MODEL_KIND_REBALANCE, rebalance_payload, rebalance_payload_len,
                         rebalance_blob, sizeof(rebalance_blob));
    struct sched_model_status sched_status = {0};
    struct sched_model_status thresholds_status = {0};
    struct sched_model_status rebalance_status = {0};
#endif

    TEST_ASSERT_TRUE(ev_payload_len > 0);
    TEST_ASSERT_TRUE(ev_blob_len > 0);
#ifdef CONFIG_AI_SCHEDULER
    TEST_ASSERT_TRUE(sched_payload_len > 0);
    TEST_ASSERT_TRUE(sched_blob_len > 0);
    TEST_ASSERT_TRUE(thresholds_payload_len > 0);
    TEST_ASSERT_TRUE(thresholds_blob_len > 0);
    TEST_ASSERT_TRUE(rebalance_payload_len > 0);
    TEST_ASSERT_TRUE(rebalance_blob_len > 0);
#endif
    TEST_ASSERT_EQUAL_INT(0, write_binary_file("/mnt/files/autoload_xgb.blob", ev_blob, ev_blob_len));
#ifdef CONFIG_AI_SCHEDULER
    TEST_ASSERT_EQUAL_INT(0, write_binary_file("/mnt/files/autoload_sched_cfg.blob", sched_blob, sched_blob_len));
    TEST_ASSERT_EQUAL_INT(0, write_binary_file("/mnt/files/autoload_sched_thresholds.blob",
                                               thresholds_blob, thresholds_blob_len));
    TEST_ASSERT_EQUAL_INT(0, write_binary_file("/mnt/files/autoload_sched_rebalance.blob",
                                               rebalance_blob, rebalance_blob_len));
#endif

    rust_eviction_blob_clear(1);
#ifdef CONFIG_AI_SCHEDULER
    sched_model_clear(SCHED_MODEL_KIND_CONFIG);
    sched_model_clear(SCHED_MODEL_KIND_THRESHOLDS);
    sched_model_clear(SCHED_MODEL_KIND_REBALANCE);
#endif
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_set("eviction", "xgboost", "/mnt/files/autoload_xgb.blob"));
#ifdef CONFIG_AI_SCHEDULER
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_set("sched", "config", "/mnt/files/autoload_sched_cfg.blob"));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_set("sched", "thresholds",
                                               "/mnt/files/autoload_sched_thresholds.blob"));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_set("sched", "rebalance",
                                               "/mnt/files/autoload_sched_rebalance.blob"));
#else
    TEST_ASSERT_NOT_EQUAL(0, blob_autoload_set("sched", "config", "/mnt/files/autoload_sched_cfg.blob"));
#endif

    TEST_ASSERT_EQUAL_INT(0, remove_file("/mnt/files/autoload_xgb.blob"));
#ifdef CONFIG_AI_SCHEDULER
    TEST_ASSERT_EQUAL_INT(0, remove_file("/mnt/files/autoload_sched_cfg.blob"));
    TEST_ASSERT_EQUAL_INT(0, remove_file("/mnt/files/autoload_sched_thresholds.blob"));
    TEST_ASSERT_EQUAL_INT(0, remove_file("/mnt/files/autoload_sched_rebalance.blob"));
#endif

    blob_boot_autoload();

    TEST_ASSERT_EQUAL_INT(0, rust_eviction_blob_status(1, &ev_status));
    TEST_ASSERT_EQUAL_UINT32(1, ev_status.has_active);
#ifdef CONFIG_AI_SCHEDULER
    TEST_ASSERT_EQUAL_INT(0, sched_model_status(SCHED_MODEL_KIND_CONFIG, &sched_status));
    TEST_ASSERT_EQUAL_UINT16(SCHED_MODEL_ACTIVE, sched_status.state);
    TEST_ASSERT_EQUAL_INT(0, sched_model_status(SCHED_MODEL_KIND_THRESHOLDS, &thresholds_status));
    TEST_ASSERT_EQUAL_UINT16(SCHED_MODEL_ACTIVE, thresholds_status.state);
    TEST_ASSERT_EQUAL_INT(0, sched_model_status(SCHED_MODEL_KIND_REBALANCE, &rebalance_status));
    TEST_ASSERT_EQUAL_UINT16(SCHED_MODEL_ACTIVE, rebalance_status.state);
#endif
}

static void test_blob_autoload_persists_authoritative_copy_on_boot_fat(void)
{
    struct blkdev *fat_dev = NULL;
    RustEvictionBlobStatus ev_status = {0};
    struct blob_autoload_info info;
    char path[VFS_MAX_PATH];
    uint8_t ev_payload[80];
    uint8_t ev_blob[128];
    size_t ev_payload_len = build_eviction_xgb_payload(ev_payload, sizeof(ev_payload));
    size_t ev_blob_len = build_outer_blob(1, ev_payload, ev_payload_len, ev_blob, sizeof(ev_blob));

    TEST_ASSERT_TRUE(ev_payload_len > 0);
    TEST_ASSERT_TRUE(ev_blob_len > 0);

    make_boot_media_fat_volume(&fat_dev);
    boot_media_test_set_device(fat_dev);
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_init_files());
    TEST_ASSERT_EQUAL_INT(0, write_binary_file("/mnt/files/persistent_xgb.blob", ev_blob, ev_blob_len));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_set("eviction", "xgboost",
                                               "/mnt/files/persistent_xgb.blob"));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_get("eviction", "xgboost", path, sizeof(path)));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_info_get("eviction", "xgboost", &info));
    TEST_ASSERT_EQUAL_STRING("0:/slmstore/autoload/eviction-xgboost.blob", path);
    TEST_ASSERT_EQUAL_STRING("0:/slmstore/autoload/eviction-xgboost.blob", info.path);
    TEST_ASSERT_EQUAL_UINT32(ev_blob_len, info.size_bytes);
    TEST_ASSERT_EQUAL_UINT32(fnv1a32(ev_blob, ev_blob_len), info.checksum);

    rust_eviction_blob_clear(1);
    TEST_ASSERT_EQUAL_INT(0, remove_file("/mnt/files/persistent_xgb.blob"));
    blob_boot_autoload();
    TEST_ASSERT_EQUAL_INT(0, rust_eviction_blob_status(1, &ev_status));
    TEST_ASSERT_EQUAL_UINT32(1, ev_status.has_active);

    TEST_ASSERT_EQUAL_INT(0, blob_autoload_clear("eviction", "xgboost"));
    destroy_boot_media_fat_volume(fat_dev);
}

static void test_blob_autoload_rejects_fat_source_paths(void)
{
    struct blkdev *fat_dev = NULL;
    uint8_t ev_payload[80];
    uint8_t ev_blob[128];
    size_t ev_payload_len = build_eviction_xgb_payload(ev_payload, sizeof(ev_payload));
    size_t ev_blob_len = build_outer_blob(1, ev_payload, ev_payload_len, ev_blob, sizeof(ev_blob));

    TEST_ASSERT_TRUE(ev_payload_len > 0);
    TEST_ASSERT_TRUE(ev_blob_len > 0);

    make_boot_media_fat_volume(&fat_dev);
    boot_media_test_set_device(fat_dev);
    write_boot_media_fat_file("0:/fat-src.blob", ev_blob, (UINT)ev_blob_len);

    TEST_ASSERT_NOT_EQUAL(0, blob_autoload_set("eviction", "xgboost", "0:/fat-src.blob"));
    destroy_boot_media_fat_volume(fat_dev);
}

static void test_blob_autoload_fat_update_invalidates_lfs_fallback(void)
{
    struct blkdev *fat_dev = NULL;
    char path[VFS_MAX_PATH];
    uint8_t ev_payload[80];
    uint8_t ev_blob[128];
    size_t ev_payload_len = build_eviction_xgb_payload(ev_payload, sizeof(ev_payload));
    size_t ev_blob_len = build_outer_blob(1, ev_payload, ev_payload_len, ev_blob, sizeof(ev_blob));

    TEST_ASSERT_TRUE(ev_payload_len > 0);
    TEST_ASSERT_TRUE(ev_blob_len > 0);

    TEST_ASSERT_EQUAL_INT(0, write_binary_file("/mnt/files/fallback-old.blob", ev_blob, ev_blob_len));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_set("eviction", "xgboost", "/mnt/files/fallback-old.blob"));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_get("eviction", "xgboost", path, sizeof(path)));
    TEST_ASSERT_EQUAL_STRING("/mnt/files/autoload/eviction-xgboost.blob", path);

    make_boot_media_fat_volume(&fat_dev);
    boot_media_test_set_device(fat_dev);
    TEST_ASSERT_EQUAL_INT(0, write_binary_file("/mnt/files/fallback-new.blob", ev_blob, ev_blob_len));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_set("eviction", "xgboost", "/mnt/files/fallback-new.blob"));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_get("eviction", "xgboost", path, sizeof(path)));
    TEST_ASSERT_EQUAL_STRING("0:/slmstore/autoload/eviction-xgboost.blob", path);

    boot_media_test_clear_device();
    TEST_ASSERT_EQUAL_INT(BLOB_AUTOLOAD_READ_FAILED, blob_autoload_get("eviction", "xgboost", path, sizeof(path)));
    destroy_boot_media_fat_volume(fat_dev);
}

static void test_blob_autoload_fat_authority_mount_failure_preserves_config(void)
{
    struct blkdev *fat_dev = NULL;
    RustEvictionBlobStatus ev_status = {0};
    char path[VFS_MAX_PATH];
    uint8_t ev_payload[80];
    uint8_t ev_blob[128];
    size_t ev_payload_len = build_eviction_xgb_payload(ev_payload, sizeof(ev_payload));
    size_t ev_blob_len = build_outer_blob(1, ev_payload, ev_payload_len, ev_blob, sizeof(ev_blob));

    TEST_ASSERT_TRUE(ev_payload_len > 0);
    TEST_ASSERT_TRUE(ev_blob_len > 0);

    make_boot_media_fat_volume(&fat_dev);
    boot_media_test_set_device(fat_dev);
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_init_files());
    TEST_ASSERT_EQUAL_INT(0, write_binary_file("/mnt/files/fat-authority-old.blob", ev_blob, ev_blob_len));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_set("eviction", "xgboost", "/mnt/files/fat-authority-old.blob"));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_get("eviction", "xgboost", path, sizeof(path)));
    TEST_ASSERT_EQUAL_STRING("0:/slmstore/autoload/eviction-xgboost.blob", path);

    TEST_ASSERT_EQUAL_INT(0, write_binary_file("/mnt/files/fat-authority-new.blob", ev_blob, ev_blob_len));
    blob_autoload_test_fail_next_fat_mount();
    TEST_ASSERT_NOT_EQUAL(0, blob_autoload_set("eviction", "xgboost", "/mnt/files/fat-authority-new.blob"));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_get("eviction", "xgboost", path, sizeof(path)));
    TEST_ASSERT_EQUAL_STRING("0:/slmstore/autoload/eviction-xgboost.blob", path);

    rust_eviction_blob_clear(1);
    TEST_ASSERT_EQUAL_INT(0, remove_file("/mnt/files/fat-authority-old.blob"));
    TEST_ASSERT_EQUAL_INT(0, remove_file("/mnt/files/fat-authority-new.blob"));
    blob_boot_autoload();
    TEST_ASSERT_EQUAL_INT(0, rust_eviction_blob_status(1, &ev_status));
    TEST_ASSERT_EQUAL_UINT32(1, ev_status.has_active);

    TEST_ASSERT_EQUAL_INT(0, blob_autoload_clear("eviction", "xgboost"));
    destroy_boot_media_fat_volume(fat_dev);
}

static void test_blob_autoload_set_ignores_unrelated_stale_lfs_entry(void)
{
    struct blkdev *fat_dev = NULL;
    char path[VFS_MAX_PATH];
    uint8_t xgb_payload[80];
    uint8_t xgb_blob[128];
    uint8_t cacheus_payload[24];
    uint8_t cacheus_blob[128];
    size_t xgb_payload_len = build_eviction_xgb_payload(xgb_payload, sizeof(xgb_payload));
    size_t xgb_blob_len = build_outer_blob(1, xgb_payload, xgb_payload_len, xgb_blob, sizeof(xgb_blob));
    size_t cacheus_payload_len =
        build_eviction_cacheus_config_payload(cacheus_payload, sizeof(cacheus_payload));
    size_t cacheus_blob_len =
        build_outer_blob(3, cacheus_payload, cacheus_payload_len,
                         cacheus_blob, sizeof(cacheus_blob));

    TEST_ASSERT_TRUE(xgb_payload_len > 0);
    TEST_ASSERT_TRUE(xgb_blob_len > 0);
    TEST_ASSERT_TRUE(cacheus_payload_len > 0);
    TEST_ASSERT_TRUE(cacheus_blob_len > 0);

    TEST_ASSERT_EQUAL_INT(0, write_binary_file("/mnt/files/stale-cacheus.blob",
                                               cacheus_blob, cacheus_blob_len));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_set("eviction", "cacheus_config",
                                               "/mnt/files/stale-cacheus.blob"));
    TEST_ASSERT_EQUAL_INT(0, remove_file("/mnt/files/stale-cacheus.blob"));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_get("eviction", "cacheus_config", path, sizeof(path)));
    TEST_ASSERT_EQUAL_STRING("/mnt/files/autoload/eviction-cacheus_config.blob", path);

    make_boot_media_fat_volume(&fat_dev);
    boot_media_test_set_device(fat_dev);
    TEST_ASSERT_EQUAL_INT(0, write_binary_file("/mnt/files/update-xgb.blob", xgb_blob, xgb_blob_len));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_set("eviction", "xgboost", "/mnt/files/update-xgb.blob"));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_get("eviction", "xgboost", path, sizeof(path)));
    TEST_ASSERT_EQUAL_STRING("0:/slmstore/autoload/eviction-xgboost.blob", path);
    /* cacheus_config gets migrated alongside xgboost: its original SOURCE
     * was removed at line 1027, but the LFS-managed copy created by the
     * earlier set is intact and that's what the autoload contract uses
     * at boot. Migration copies the managed LFS file to FAT — same as
     * test_blob_autoload_set_migrates_all_lfs_entries_to_fat asserts.
     * Tracking original source paths to drop "stale" entries would
     * require an entry-schema change and is intentionally out of scope. */
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_get("eviction", "cacheus_config", path, sizeof(path)));
    TEST_ASSERT_EQUAL_STRING("0:/slmstore/autoload/eviction-cacheus_config.blob", path);

    TEST_ASSERT_EQUAL_INT(0, blob_autoload_clear("eviction", "xgboost"));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_clear("eviction", "cacheus_config"));
    destroy_boot_media_fat_volume(fat_dev);
}

static void test_blob_autoload_set_succeeds_with_existing_fat_backed_entry(void)
{
    struct blkdev *fat_dev = NULL;
    char path[VFS_MAX_PATH];
    uint8_t xgb_payload[80];
    uint8_t xgb_blob[128];
    uint8_t cacheus_payload[24];
    uint8_t cacheus_blob[128];
    size_t xgb_payload_len = build_eviction_xgb_payload(xgb_payload, sizeof(xgb_payload));
    size_t xgb_blob_len = build_outer_blob(1, xgb_payload, xgb_payload_len, xgb_blob, sizeof(xgb_blob));
    size_t cacheus_payload_len =
        build_eviction_cacheus_config_payload(cacheus_payload, sizeof(cacheus_payload));
    size_t cacheus_blob_len =
        build_outer_blob(3, cacheus_payload, cacheus_payload_len,
                         cacheus_blob, sizeof(cacheus_blob));

    TEST_ASSERT_TRUE(xgb_payload_len > 0);
    TEST_ASSERT_TRUE(xgb_blob_len > 0);
    TEST_ASSERT_TRUE(cacheus_payload_len > 0);
    TEST_ASSERT_TRUE(cacheus_blob_len > 0);

    make_boot_media_fat_volume(&fat_dev);
    boot_media_test_set_device(fat_dev);

    TEST_ASSERT_EQUAL_INT(0, write_binary_file("/mnt/files/existing-fat-xgb.blob",
                                               xgb_blob, xgb_blob_len));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_set("eviction", "xgboost",
                                               "/mnt/files/existing-fat-xgb.blob"));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_get("eviction", "xgboost", path, sizeof(path)));
    TEST_ASSERT_EQUAL_STRING("0:/slmstore/autoload/eviction-xgboost.blob", path);

    TEST_ASSERT_EQUAL_INT(0, write_binary_file("/mnt/files/new-fat-cacheus.blob",
                                               cacheus_blob, cacheus_blob_len));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_set("eviction", "cacheus_config",
                                               "/mnt/files/new-fat-cacheus.blob"));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_get("eviction", "cacheus_config", path, sizeof(path)));
    TEST_ASSERT_EQUAL_STRING("0:/slmstore/autoload/eviction-cacheus_config.blob", path);

    TEST_ASSERT_EQUAL_INT(0, blob_autoload_clear("eviction", "xgboost"));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_clear("eviction", "cacheus_config"));
    destroy_boot_media_fat_volume(fat_dev);
}

static void test_blob_autoload_set_migrates_all_lfs_entries_to_fat(void)
{
    struct blkdev *fat_dev = NULL;
    RustEvictionBlobStatus xgb_status = {0};
    RustEvictionBlobStatus cacheus_status = {0};
    char path[VFS_MAX_PATH];
    uint8_t xgb_payload_old[128];
    uint8_t xgb_payload_new[128];
    uint8_t xgb_blob_old[128];
    uint8_t xgb_blob_new[128];
    uint8_t cacheus_payload[24];
    uint8_t cacheus_blob[128];
    size_t xgb_payload_len = build_eviction_xgb_payload(xgb_payload_old, sizeof(xgb_payload_old));
    size_t xgb_blob_old_len = build_outer_blob(1, xgb_payload_old, xgb_payload_len,
                                               xgb_blob_old, sizeof(xgb_blob_old));
    memcpy(xgb_payload_new, xgb_payload_old, xgb_payload_len);
    xgb_payload_new[xgb_payload_len - 1] ^= 0x01u;
    size_t xgb_blob_new_len = build_outer_blob(1, xgb_payload_new, xgb_payload_len,
                                               xgb_blob_new, sizeof(xgb_blob_new));
    size_t cacheus_payload_len =
        build_eviction_cacheus_config_payload(cacheus_payload, sizeof(cacheus_payload));
    size_t cacheus_blob_len =
        build_outer_blob(3, cacheus_payload, cacheus_payload_len,
                         cacheus_blob, sizeof(cacheus_blob));

    TEST_ASSERT_TRUE(xgb_payload_len > 0);
    TEST_ASSERT_TRUE(xgb_blob_old_len > 0);
    TEST_ASSERT_TRUE(xgb_blob_new_len > 0);
    TEST_ASSERT_TRUE(cacheus_payload_len > 0);
    TEST_ASSERT_TRUE(cacheus_blob_len > 0);

    TEST_ASSERT_EQUAL_INT(0, write_binary_file("/mnt/files/migrate-old-xgb.blob",
                                               xgb_blob_old, xgb_blob_old_len));
    TEST_ASSERT_EQUAL_INT(0, write_binary_file("/mnt/files/migrate-cacheus.blob",
                                               cacheus_blob, cacheus_blob_len));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_set("eviction", "xgboost", "/mnt/files/migrate-old-xgb.blob"));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_set("eviction", "cacheus_config",
                                               "/mnt/files/migrate-cacheus.blob"));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_get("eviction", "cacheus_config", path, sizeof(path)));
    TEST_ASSERT_EQUAL_STRING("/mnt/files/autoload/eviction-cacheus_config.blob", path);

    make_boot_media_fat_volume(&fat_dev);
    boot_media_test_set_device(fat_dev);
    TEST_ASSERT_EQUAL_INT(0, write_binary_file("/mnt/files/migrate-new-xgb.blob",
                                               xgb_blob_new, xgb_blob_new_len));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_set("eviction", "xgboost", "/mnt/files/migrate-new-xgb.blob"));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_get("eviction", "xgboost", path, sizeof(path)));
    TEST_ASSERT_EQUAL_STRING("0:/slmstore/autoload/eviction-xgboost.blob", path);
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_get("eviction", "cacheus_config", path, sizeof(path)));
    TEST_ASSERT_EQUAL_STRING("0:/slmstore/autoload/eviction-cacheus_config.blob", path);

    rust_eviction_blob_clear(1);
    rust_eviction_blob_clear(3);
    TEST_ASSERT_EQUAL_INT(0, remove_file("/mnt/files/migrate-old-xgb.blob"));
    TEST_ASSERT_EQUAL_INT(0, remove_file("/mnt/files/migrate-new-xgb.blob"));
    TEST_ASSERT_EQUAL_INT(0, remove_file("/mnt/files/migrate-cacheus.blob"));
    TEST_ASSERT_EQUAL_INT(0, remove_file("/mnt/files/autoload/eviction-xgboost.blob"));
    TEST_ASSERT_EQUAL_INT(0, remove_file("/mnt/files/autoload/eviction-cacheus_config.blob"));
    blob_boot_autoload();
    TEST_ASSERT_EQUAL_INT(0, rust_eviction_blob_status(1, &xgb_status));
    TEST_ASSERT_EQUAL_UINT32(1, xgb_status.has_active);
    TEST_ASSERT_EQUAL_INT(0, rust_eviction_blob_status(3, &cacheus_status));
    TEST_ASSERT_EQUAL_UINT32(1, cacheus_status.has_active);

    TEST_ASSERT_EQUAL_INT(0, blob_autoload_clear("eviction", "xgboost"));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_clear("eviction", "cacheus_config"));
    destroy_boot_media_fat_volume(fat_dev);
}

static void test_blob_autoload_shell_commands(void)
{
    char path[VFS_MAX_PATH];
    char managed_path[VFS_MAX_PATH];
    uint8_t ev_payload[80];
    uint8_t ev_blob[128];
    size_t ev_payload_len = build_eviction_xgb_payload(ev_payload, sizeof(ev_payload));
    size_t ev_blob_len = build_outer_blob(1, ev_payload, ev_payload_len, ev_blob, sizeof(ev_blob));

    TEST_ASSERT_TRUE(ev_payload_len > 0);
    TEST_ASSERT_TRUE(ev_blob_len > 0);
    TEST_ASSERT_EQUAL_INT(0, write_binary_file("/mnt/files/cmd_xgb.blob", ev_blob, ev_blob_len));
    TEST_ASSERT_EQUAL_INT(0,
        shell_execute("eviction model autoload set xgboost /mnt/files/cmd_xgb.blob"));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_get("eviction", "xgboost", path, sizeof(path)));
    build_managed_path(managed_path, sizeof(managed_path), "eviction", "xgboost");
    TEST_ASSERT_EQUAL_STRING(managed_path, path);

#ifdef CONFIG_AI_SCHEDULER
    {
        uint8_t sched_payload[40];
        uint8_t sched_blob[128];
        size_t sched_payload_len = build_sched_config_payload(sched_payload, sizeof(sched_payload));
        size_t sched_blob_len = build_outer_blob(SCHED_MODEL_KIND_CONFIG, sched_payload, sched_payload_len,
                                                 sched_blob, sizeof(sched_blob));

        TEST_ASSERT_TRUE(sched_payload_len > 0);
        TEST_ASSERT_TRUE(sched_blob_len > 0);
        TEST_ASSERT_EQUAL_INT(0, write_binary_file("/mnt/files/cmd_sched_cfg.blob",
                                                   sched_blob, sched_blob_len));
    }
    TEST_ASSERT_EQUAL_INT(0,
        shell_execute("sched model autoload set config /mnt/files/cmd_sched_cfg.blob"));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_get("sched", "config", path, sizeof(path)));
    build_managed_path(managed_path, sizeof(managed_path), "sched", "config");
    TEST_ASSERT_EQUAL_STRING(managed_path, path);

    {
        uint8_t thresholds_payload[48];
        uint8_t thresholds_blob[128];
        size_t thresholds_payload_len =
            build_sched_thresholds_payload(10u * 1000000u,
                                          50u * 1000000u,
                                          100u * 1000000u,
                                          thresholds_payload,
                                          sizeof(thresholds_payload));
        size_t thresholds_blob_len =
            build_outer_blob(SCHED_MODEL_KIND_THRESHOLDS,
                             thresholds_payload,
                             thresholds_payload_len,
                             thresholds_blob,
                             sizeof(thresholds_blob));

        TEST_ASSERT_TRUE(thresholds_payload_len > 0);
        TEST_ASSERT_TRUE(thresholds_blob_len > 0);
        TEST_ASSERT_EQUAL_INT(0, write_binary_file("/mnt/files/cmd_sched_thresholds.blob",
                                                   thresholds_blob, thresholds_blob_len));
    }
    TEST_ASSERT_EQUAL_INT(0,
        shell_execute("sched model autoload set thresholds /mnt/files/cmd_sched_thresholds.blob"));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_get("sched", "thresholds", path, sizeof(path)));
    build_managed_path(managed_path, sizeof(managed_path), "sched", "thresholds");
    TEST_ASSERT_EQUAL_STRING(managed_path, path);

    {
        uint8_t rebalance_payload[32];
        uint8_t rebalance_blob[128];
        size_t rebalance_payload_len =
            build_sched_rebalance_payload(1u, 7u, 2u,
                                          rebalance_payload,
                                          sizeof(rebalance_payload));
        size_t rebalance_blob_len =
            build_outer_blob(SCHED_MODEL_KIND_REBALANCE,
                             rebalance_payload,
                             rebalance_payload_len,
                             rebalance_blob,
                             sizeof(rebalance_blob));

        TEST_ASSERT_TRUE(rebalance_payload_len > 0);
        TEST_ASSERT_TRUE(rebalance_blob_len > 0);
        TEST_ASSERT_EQUAL_INT(0, write_binary_file("/mnt/files/cmd_sched_rebalance.blob",
                                                   rebalance_blob, rebalance_blob_len));
    }
    TEST_ASSERT_EQUAL_INT(0,
        shell_execute("sched model autoload set rebalance /mnt/files/cmd_sched_rebalance.blob"));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_get("sched", "rebalance", path, sizeof(path)));
    build_managed_path(managed_path, sizeof(managed_path), "sched", "rebalance");
    TEST_ASSERT_EQUAL_STRING(managed_path, path);
#else
    TEST_ASSERT_EQUAL_INT(1,
        shell_execute("sched model autoload set config /mnt/files/cmd_sched_cfg.blob"));
#endif

    TEST_ASSERT_EQUAL_INT(0, shell_execute("eviction model autoload clear xgboost"));
    TEST_ASSERT_EQUAL_INT(1, blob_autoload_get("eviction", "xgboost", path, sizeof(path)));
}

static void test_blob_autoload_rejects_invalid_paths(void)
{
    char path[VFS_MAX_PATH];
    uint8_t bad_blob[32];

    memset(bad_blob, 0xA5, sizeof(bad_blob));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_clear("eviction", "xgboost"));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_clear("sched", "config"));

    TEST_ASSERT_EQUAL_INT(1, shell_execute(
        "eviction model autoload set xgboost /mnt/files/missing-xgb.blob"));
    TEST_ASSERT_EQUAL_INT(1, blob_autoload_get("eviction", "xgboost", path, sizeof(path)));

    TEST_ASSERT_EQUAL_INT(0, write_binary_file("/mnt/files/invalid-sched.blob",
                                               bad_blob, sizeof(bad_blob)));
    TEST_ASSERT_EQUAL_INT(1, shell_execute(
        "sched model autoload set config /mnt/files/invalid-sched.blob"));
    TEST_ASSERT_EQUAL_INT(1, blob_autoload_get("sched", "config", path, sizeof(path)));
}

static void test_blob_autoload_overwrites_existing_conf(void)
{
    char path[VFS_MAX_PATH];
    char conf_buf[512];
    char managed_path[VFS_MAX_PATH];
    uint8_t ev_payload[80];
    uint8_t ev_blob[128];
    size_t ev_payload_len = build_eviction_xgb_payload(ev_payload, sizeof(ev_payload));
    size_t ev_blob_len = build_outer_blob(1, ev_payload, ev_payload_len, ev_blob, sizeof(ev_blob));

    TEST_ASSERT_TRUE(ev_payload_len > 0);
    TEST_ASSERT_TRUE(ev_blob_len > 0);
    TEST_ASSERT_EQUAL_INT(0, write_binary_file("/mnt/files/first-xgb.blob", ev_blob, ev_blob_len));
    TEST_ASSERT_EQUAL_INT(0, write_binary_file("/mnt/files/second-xgb.blob", ev_blob, ev_blob_len));

    TEST_ASSERT_EQUAL_INT(0, blob_autoload_set("eviction", "xgboost", "/mnt/files/first-xgb.blob"));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_set("eviction", "xgboost", "/mnt/files/second-xgb.blob"));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_get("eviction", "xgboost", path, sizeof(path)));
    build_managed_path(managed_path, sizeof(managed_path), "eviction", "xgboost");
    TEST_ASSERT_EQUAL_STRING(managed_path, path);

    TEST_ASSERT_TRUE(read_text_file(BLOB_AUTOLOAD_CONF_PATH, conf_buf, sizeof(conf_buf)) > 0);
    TEST_ASSERT_NULL(find_substr(conf_buf, "/mnt/files/first-xgb.blob"));
    TEST_ASSERT_NOT_NULL(find_substr(conf_buf, managed_path));
    TEST_ASSERT_NOT_NULL(find_substr(conf_buf, " 90 "));
}

static void test_blob_autoload_set_preserves_existing_entry_on_write_failure(void)
{
    struct blob_autoload_info info_before;
    struct blob_autoload_info info_after;
    RustEvictionBlobStatus ev_status = {0};
    uint8_t payload_a[80];
    uint8_t payload_b[80];
    uint8_t blob_a[128];
    uint8_t blob_b[128];
    size_t payload_len_a = build_eviction_xgb_payload(payload_a, sizeof(payload_a));
    size_t payload_len_b = build_eviction_xgb_payload(payload_b, sizeof(payload_b));
    size_t blob_len_a;
    size_t blob_len_b;
    uint32_t alt_leaf_bits = 0x3f19999au;

    TEST_ASSERT_TRUE(payload_len_a > 0);
    TEST_ASSERT_TRUE(payload_len_b > 0);
    memcpy(payload_b + payload_len_b - 4, &alt_leaf_bits, sizeof(alt_leaf_bits));
    blob_len_a = build_outer_blob(1, payload_a, payload_len_a, blob_a, sizeof(blob_a));
    blob_len_b = build_outer_blob(1, payload_b, payload_len_b, blob_b, sizeof(blob_b));
    TEST_ASSERT_TRUE(blob_len_a > 0);
    TEST_ASSERT_TRUE(blob_len_b > 0);

    TEST_ASSERT_EQUAL_INT(0, write_binary_file("/mnt/files/preserve-a.blob", blob_a, blob_len_a));
    TEST_ASSERT_EQUAL_INT(0, write_binary_file("/mnt/files/preserve-b.blob", blob_b, blob_len_b));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_set("eviction", "xgboost", "/mnt/files/preserve-a.blob"));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_info_get("eviction", "xgboost", &info_before));

    blob_autoload_test_fail_next_write();
    TEST_ASSERT_NOT_EQUAL(0, blob_autoload_set("eviction", "xgboost", "/mnt/files/preserve-b.blob"));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_info_get("eviction", "xgboost", &info_after));
    TEST_ASSERT_EQUAL_STRING(info_before.path, info_after.path);
    TEST_ASSERT_EQUAL_UINT32(info_before.size_bytes, info_after.size_bytes);
    TEST_ASSERT_EQUAL_UINT32(info_before.checksum, info_after.checksum);

    rust_eviction_blob_clear(1);
    blob_boot_autoload();
    TEST_ASSERT_EQUAL_INT(0, rust_eviction_blob_status(1, &ev_status));
    TEST_ASSERT_EQUAL_UINT32(1, ev_status.has_active);
}

static void test_blob_autoload_clear_preserves_existing_entry_on_write_failure(void)
{
    struct blob_autoload_info info_before;
    struct blob_autoload_info info_after;
    RustEvictionBlobStatus ev_status = {0};
    uint8_t payload[80];
    uint8_t blob[128];
    size_t payload_len = build_eviction_xgb_payload(payload, sizeof(payload));
    size_t blob_len = build_outer_blob(1, payload, payload_len, blob, sizeof(blob));

    TEST_ASSERT_TRUE(payload_len > 0);
    TEST_ASSERT_TRUE(blob_len > 0);
    TEST_ASSERT_EQUAL_INT(0, write_binary_file("/mnt/files/clear-preserve.blob", blob, blob_len));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_set("eviction", "xgboost", "/mnt/files/clear-preserve.blob"));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_info_get("eviction", "xgboost", &info_before));

    blob_autoload_test_fail_next_write();
    TEST_ASSERT_NOT_EQUAL(0, blob_autoload_clear("eviction", "xgboost"));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_info_get("eviction", "xgboost", &info_after));
    TEST_ASSERT_EQUAL_STRING(info_before.path, info_after.path);
    TEST_ASSERT_EQUAL_UINT32(info_before.size_bytes, info_after.size_bytes);
    TEST_ASSERT_EQUAL_UINT32(info_before.checksum, info_after.checksum);

    rust_eviction_blob_clear(1);
    blob_boot_autoload();
    TEST_ASSERT_EQUAL_INT(0, rust_eviction_blob_status(1, &ev_status));
    TEST_ASSERT_EQUAL_UINT32(1, ev_status.has_active);
}

static void test_blob_autoload_recovers_from_backup_conf(void)
{
    char path[VFS_MAX_PATH];
    char managed_path[VFS_MAX_PATH];
    const char *subpath = NULL;
    struct lfs_mount *mnt;
    uint8_t ev_payload[80];
    uint8_t ev_blob[128];
    size_t ev_payload_len = build_eviction_xgb_payload(ev_payload, sizeof(ev_payload));
    size_t ev_blob_len = build_outer_blob(1, ev_payload, ev_payload_len, ev_blob, sizeof(ev_blob));

    TEST_ASSERT_TRUE(ev_payload_len > 0);
    TEST_ASSERT_TRUE(ev_blob_len > 0);
    TEST_ASSERT_EQUAL_INT(0, write_binary_file("/mnt/files/recover-xgb.blob", ev_blob, ev_blob_len));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_set("eviction", "xgboost", "/mnt/files/recover-xgb.blob"));

    mnt = (struct lfs_mount *)vfs_get_mount_ctx("/mnt/files", &subpath);
    TEST_ASSERT_NOT_NULL(mnt);
    (void)littlefs_remove(mnt, "/blob_autoload.conf.bak");
    TEST_ASSERT_EQUAL_INT(0, littlefs_rename(mnt, "/blob_autoload.conf", "/blob_autoload.conf.bak"));

    TEST_ASSERT_EQUAL_INT(0, blob_autoload_init_files());
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_get("eviction", "xgboost", path, sizeof(path)));
    build_managed_path(managed_path, sizeof(managed_path), "eviction", "xgboost");
    TEST_ASSERT_EQUAL_STRING(managed_path, path);
}

static void test_blob_boot_autoload_skips_tampered_managed_blob(void)
{
    char managed_path[VFS_MAX_PATH];
    uint8_t ev_payload[80];
    uint8_t ev_blob[128];
    uint8_t bad_blob[32];
    size_t ev_payload_len = build_eviction_xgb_payload(ev_payload, sizeof(ev_payload));
    size_t ev_blob_len = build_outer_blob(1, ev_payload, ev_payload_len, ev_blob, sizeof(ev_blob));
    RustEvictionBlobStatus ev_status = {0};

    TEST_ASSERT_TRUE(ev_payload_len > 0);
    TEST_ASSERT_TRUE(ev_blob_len > 0);
    TEST_ASSERT_EQUAL_INT(0, write_binary_file("/mnt/files/tamper-xgb.blob", ev_blob, ev_blob_len));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_set("eviction", "xgboost", "/mnt/files/tamper-xgb.blob"));

    build_managed_path(managed_path, sizeof(managed_path), "eviction", "xgboost");
    memset(bad_blob, 0xA5, sizeof(bad_blob));
    TEST_ASSERT_EQUAL_INT(0, write_binary_file(managed_path, bad_blob, sizeof(bad_blob)));

    rust_eviction_blob_clear(1);
    blob_boot_autoload();

    TEST_ASSERT_EQUAL_INT(0, rust_eviction_blob_status(1, &ev_status));
    TEST_ASSERT_EQUAL_UINT32(0, ev_status.has_active);
}

static void test_blob_autoload_accepts_legacy_entry_without_metadata(void)
{
    char managed_path[VFS_MAX_PATH];
    char path[VFS_MAX_PATH];
    char conf_buf[512];
    RustEvictionBlobStatus ev_status = {0};
    uint8_t ev_payload[80];
    uint8_t ev_blob[128];
    size_t ev_payload_len = build_eviction_xgb_payload(ev_payload, sizeof(ev_payload));
    size_t ev_blob_len = build_outer_blob(1, ev_payload, ev_payload_len, ev_blob, sizeof(ev_blob));
    int conf_len;

    TEST_ASSERT_TRUE(ev_payload_len > 0);
    TEST_ASSERT_TRUE(ev_blob_len > 0);
    build_managed_path(managed_path, sizeof(managed_path), "eviction", "xgboost");
    TEST_ASSERT_EQUAL_INT(0, write_binary_file(managed_path, ev_blob, ev_blob_len));

    conf_len = snprintf(conf_buf, sizeof(conf_buf),
                        "# Runtime blob autoload config\n"
                        "# Format: <domain> <kind> <absolute-path> <size-bytes> <checksum-hex>\n"
                        "# Entries listed here are staged and activated at boot.\n"
                        "eviction xgboost %s\n",
                        managed_path);
    TEST_ASSERT_TRUE(conf_len > 0);
    TEST_ASSERT_EQUAL_INT(0, write_binary_file(BLOB_AUTOLOAD_CONF_PATH,
                                               (const uint8_t *)conf_buf,
                                               (size_t)conf_len));

    TEST_ASSERT_EQUAL_INT(0, blob_autoload_get("eviction", "xgboost", path, sizeof(path)));
    TEST_ASSERT_EQUAL_STRING(managed_path, path);
    rust_eviction_blob_clear(1);
    blob_boot_autoload();
    TEST_ASSERT_EQUAL_INT(0, rust_eviction_blob_status(1, &ev_status));
    TEST_ASSERT_EQUAL_UINT32(1, ev_status.has_active);
}

static void test_blob_autoload_rejects_malformed_metadata_suffix(void)
{
    char managed_path[VFS_MAX_PATH];
    char path[VFS_MAX_PATH];
    char conf_buf[512];
    RustEvictionBlobStatus ev_status = {0};
    uint8_t ev_payload[80];
    uint8_t ev_blob[128];
    size_t ev_payload_len = build_eviction_xgb_payload(ev_payload, sizeof(ev_payload));
    size_t ev_blob_len = build_outer_blob(1, ev_payload, ev_payload_len, ev_blob, sizeof(ev_blob));
    int conf_len;

    TEST_ASSERT_TRUE(ev_payload_len > 0);
    TEST_ASSERT_TRUE(ev_blob_len > 0);
    build_managed_path(managed_path, sizeof(managed_path), "eviction", "xgboost");
    TEST_ASSERT_EQUAL_INT(0, write_binary_file(managed_path, ev_blob, ev_blob_len));

    conf_len = snprintf(conf_buf, sizeof(conf_buf),
                        "# Runtime blob autoload config\n"
                        "# Format: <domain> <kind> <absolute-path> <size-bytes> <checksum-hex>\n"
                        "# Entries listed here are staged and activated at boot.\n"
                        "eviction xgboost %s 90 nothex\n",
                        managed_path);
    TEST_ASSERT_TRUE(conf_len > 0);
    TEST_ASSERT_EQUAL_INT(0, write_binary_file(BLOB_AUTOLOAD_CONF_PATH,
                                               (const uint8_t *)conf_buf,
                                               (size_t)conf_len));

    TEST_ASSERT_EQUAL_INT(1, blob_autoload_get("eviction", "xgboost", path, sizeof(path)));
    rust_eviction_blob_clear(1);
    blob_boot_autoload();
    TEST_ASSERT_EQUAL_INT(0, rust_eviction_blob_status(1, &ev_status));
    TEST_ASSERT_EQUAL_UINT32(0, ev_status.has_active);
}

#ifdef CONFIG_AI_SCHEDULER
/*
 * Build one sched dense payload and write it as both an MLP and a PPO
 * blob. The ~528 KB payload and blob come from the PMM and are freed
 * before returning, so a failing assertion in the caller can't leak
 * them. Returns 0 on success, -1 on any failure.
 */
static int write_sched_dense_blob_files(const char *path_mlp, const char *path_ppo)
{
    const size_t payload_pages = (SCHED_MLP_PAYLOAD_BYTES + 4095u) / 4096u;
    const size_t blob_cap = SCHED_MLP_PAYLOAD_BYTES + BLOB_OUTER_HEADER_BYTES;
    const size_t blob_pages = (blob_cap + 4095u) / 4096u;
    uint8_t *payload = (uint8_t *)pmm_alloc_pages(payload_pages);
    uint8_t *blob = (uint8_t *)pmm_alloc_pages(blob_pages);
    int rc = -1;

    if (payload && blob) {
        size_t payload_len = build_sched_mlp_payload(0x3F800000u, payload,
                                                     payload_pages * 4096u);
        size_t mlp_len = payload_len
            ? build_outer_blob(SCHED_MODEL_KIND_MLP, payload, payload_len, blob, blob_cap)
            : 0;
        if (mlp_len > 0 && write_binary_file(path_mlp, blob, mlp_len) == 0) {
            size_t ppo_len = build_outer_blob(SCHED_MODEL_KIND_PPO, payload, payload_len,
                                              blob, blob_cap);
            if (ppo_len > 0 && write_binary_file(path_ppo, blob, ppo_len) == 0) {
                rc = 0;
            }
        }
    }
    if (blob) pmm_free_pages(blob, blob_pages);
    if (payload) pmm_free_pages(payload, payload_pages);
    return rc;
}

static void test_blob_autoload_accepts_max_length_paths_across_all_slots(void)
{
    char path_xgb[VFS_MAX_PATH];
    char path_mlp[VFS_MAX_PATH];
    char path_cacheus[VFS_MAX_PATH];
    char path_sched_mlp[VFS_MAX_PATH];
    char path_sched_ppo[VFS_MAX_PATH];
    char path_sched_cfg[VFS_MAX_PATH];
    char path_sched_thresholds[VFS_MAX_PATH];
    char path_sched_rebalance[VFS_MAX_PATH];
    char conf_buf[1400];
    uint8_t ev_xgb_payload[80];
    /* `static` so the ~17 KB buffer lives in BSS — kernel stacks are
     * 16 KB fixed and would not survive an automatic-storage version. */
    static uint8_t ev_mlp_payload[EVICTION_MLP_PAYLOAD_BYTES];
    uint8_t ev_cacheus_payload[24];
    uint8_t sched_cfg_payload[40];
    uint8_t sched_thresholds_payload[48];
    uint8_t sched_rebalance_payload[32];
    /* Sized for the MLP (worst-case payload) plus the outer header. */
    static uint8_t blob[EVICTION_MLP_PAYLOAD_BYTES + BLOB_OUTER_HEADER_BYTES];
    char managed_path[VFS_MAX_PATH];
    size_t payload_len;
    size_t blob_len;
    int conf_len;

    build_long_path(path_xgb, sizeof(path_xgb), "xgb-", 'a', ".blob");
    build_long_path(path_mlp, sizeof(path_mlp), "mlp-", 'b', ".blob");
    build_long_path(path_cacheus, sizeof(path_cacheus), "cacheus-", 'c', ".blob");
    build_long_path(path_sched_mlp, sizeof(path_sched_mlp), "sched-mlp-", 'd', ".blob");
    build_long_path(path_sched_ppo, sizeof(path_sched_ppo), "sched-ppo-", 'e', ".blob");
    build_long_path(path_sched_cfg, sizeof(path_sched_cfg), "sched-cfg-", 'f', ".blob");
    build_long_path(path_sched_thresholds, sizeof(path_sched_thresholds), "sched-thr-", 'g', ".blob");
    build_long_path(path_sched_rebalance, sizeof(path_sched_rebalance), "sched-rebal-", 'h', ".blob");

    payload_len = build_eviction_xgb_payload(ev_xgb_payload, sizeof(ev_xgb_payload));
    TEST_ASSERT_TRUE(payload_len > 0);
    blob_len = build_outer_blob(1, ev_xgb_payload, payload_len, blob, sizeof(blob));
    TEST_ASSERT_TRUE(blob_len > 0);
    TEST_ASSERT_EQUAL_INT(0, write_binary_file(path_xgb, blob, blob_len));

    payload_len = build_eviction_mlp_payload(0x3F800000u, ev_mlp_payload, sizeof(ev_mlp_payload));
    TEST_ASSERT_TRUE(payload_len > 0);
    blob_len = build_outer_blob(2, ev_mlp_payload, payload_len, blob, sizeof(blob));
    TEST_ASSERT_TRUE(blob_len > 0);
    TEST_ASSERT_EQUAL_INT(0, write_binary_file(path_mlp, blob, blob_len));

    memset(ev_cacheus_payload, 0, sizeof(ev_cacheus_payload));
    ev_cacheus_payload[0] = 'C'; ev_cacheus_payload[1] = 'C';
    ev_cacheus_payload[2] = 'F'; ev_cacheus_payload[3] = 'G';
    ev_cacheus_payload[4] = 1; ev_cacheus_payload[5] = 0;
    ev_cacheus_payload[8] = 1; /* all5 */
    { uint32_t lr_bits = 0x3e4ccccdu; memcpy(ev_cacheus_payload + 12, &lr_bits, 4); }
    { uint32_t window = 200u; memcpy(ev_cacheus_payload + 16, &window, 4); }
    { uint32_t min_weight_bits = 0x3dcccccdu; memcpy(ev_cacheus_payload + 20, &min_weight_bits, 4); }
    blob_len = build_outer_blob(3, ev_cacheus_payload, sizeof(ev_cacheus_payload), blob, sizeof(blob));
    TEST_ASSERT_TRUE(blob_len > 0);
    TEST_ASSERT_EQUAL_INT(0, write_binary_file(path_cacheus, blob, blob_len));

    TEST_ASSERT_EQUAL_INT(0, write_sched_dense_blob_files(path_sched_mlp, path_sched_ppo));

    payload_len = build_sched_config_payload(sched_cfg_payload, sizeof(sched_cfg_payload));
    TEST_ASSERT_TRUE(payload_len > 0);
    blob_len = build_outer_blob(SCHED_MODEL_KIND_CONFIG, sched_cfg_payload, payload_len, blob, sizeof(blob));
    TEST_ASSERT_TRUE(blob_len > 0);
    TEST_ASSERT_EQUAL_INT(0, write_binary_file(path_sched_cfg, blob, blob_len));

    payload_len = build_sched_thresholds_payload(10u * 1000000u,
                                                 50u * 1000000u,
                                                 100u * 1000000u,
                                                 sched_thresholds_payload,
                                                 sizeof(sched_thresholds_payload));
    TEST_ASSERT_TRUE(payload_len > 0);
    blob_len = build_outer_blob(SCHED_MODEL_KIND_THRESHOLDS, sched_thresholds_payload,
                                payload_len, blob, sizeof(blob));
    TEST_ASSERT_TRUE(blob_len > 0);
    TEST_ASSERT_EQUAL_INT(0, write_binary_file(path_sched_thresholds, blob, blob_len));

    payload_len = build_sched_rebalance_payload(1u, 7u, 2u,
                                                sched_rebalance_payload,
                                                sizeof(sched_rebalance_payload));
    TEST_ASSERT_TRUE(payload_len > 0);
    blob_len = build_outer_blob(SCHED_MODEL_KIND_REBALANCE, sched_rebalance_payload,
                                payload_len, blob, sizeof(blob));
    TEST_ASSERT_TRUE(blob_len > 0);
    TEST_ASSERT_EQUAL_INT(0, write_binary_file(path_sched_rebalance, blob, blob_len));

    TEST_ASSERT_EQUAL_INT(0, blob_autoload_set("eviction", "xgboost", path_xgb));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_set("eviction", "mlp", path_mlp));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_set("eviction", "cacheus_config", path_cacheus));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_set("sched", "mlp", path_sched_mlp));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_set("sched", "ppo", path_sched_ppo));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_set("sched", "config", path_sched_cfg));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_set("sched", "thresholds", path_sched_thresholds));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_set("sched", "rebalance", path_sched_rebalance));

    conf_len = read_text_file(BLOB_AUTOLOAD_CONF_PATH, conf_buf, sizeof(conf_buf));
    TEST_ASSERT_TRUE(conf_len > 0);
    TEST_ASSERT_NULL(find_substr(conf_buf, path_sched_cfg));
    build_managed_path(managed_path, sizeof(managed_path), "sched", "rebalance");
    TEST_ASSERT_NOT_NULL(find_substr(conf_buf, managed_path));

    TEST_ASSERT_EQUAL_INT(0, blob_autoload_clear("sched", "config"));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_set("sched", "config", path_sched_cfg));
}
#endif

/*
 * Regression (#1044): every autoload entry keeps its size + checksum.
 *
 * The conf parser split "<path> <size> <checksum>" inside its loop over
 * table entries, NUL-terminating the line in place on the first pass.
 * Only table entry 0 (eviction xgboost) ever saw the metadata; every
 * later entry was read back with size 0 / checksum 0, which also turned
 * off blob_boot_autoload's tamper check for it. cacheus_config is a
 * later entry and runs in every build.
 */
static void test_blob_autoload_metadata_persists_for_every_entry(void)
{
    struct blob_autoload_info info;
    uint8_t xgb_payload[80];
    uint8_t cacheus_payload[24];
    uint8_t xgb_blob[128];
    uint8_t cacheus_blob[128];
    size_t xgb_payload_len = build_eviction_xgb_payload(xgb_payload, sizeof(xgb_payload));
    size_t xgb_len = build_outer_blob(1, xgb_payload, xgb_payload_len, xgb_blob, sizeof(xgb_blob));
    size_t cacheus_len;

    memset(cacheus_payload, 0, sizeof(cacheus_payload));
    cacheus_payload[0] = 'C'; cacheus_payload[1] = 'C';
    cacheus_payload[2] = 'F'; cacheus_payload[3] = 'G';
    cacheus_payload[4] = 1; cacheus_payload[5] = 0;
    cacheus_payload[8] = 1; /* all5 */
    { uint32_t lr_bits = 0x3e4ccccdu; memcpy(cacheus_payload + 12, &lr_bits, 4); }
    { uint32_t window = 200u; memcpy(cacheus_payload + 16, &window, 4); }
    { uint32_t min_weight_bits = 0x3dcccccdu; memcpy(cacheus_payload + 20, &min_weight_bits, 4); }
    cacheus_len = build_outer_blob(3, cacheus_payload, sizeof(cacheus_payload),
                                   cacheus_blob, sizeof(cacheus_blob));

    TEST_ASSERT_TRUE(xgb_len > 0);
    TEST_ASSERT_TRUE(cacheus_len > 0);
    TEST_ASSERT_EQUAL_INT(0, write_binary_file("/mnt/files/meta_xgb.blob", xgb_blob, xgb_len));
    TEST_ASSERT_EQUAL_INT(0, write_binary_file("/mnt/files/meta_cacheus.blob",
                                               cacheus_blob, cacheus_len));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_set("eviction", "xgboost", "/mnt/files/meta_xgb.blob"));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_set("eviction", "cacheus_config",
                                               "/mnt/files/meta_cacheus.blob"));

    TEST_ASSERT_EQUAL_INT(0, blob_autoload_info_get("eviction", "xgboost", &info));
    TEST_ASSERT_EQUAL_UINT32(xgb_len, info.size_bytes);
    TEST_ASSERT_EQUAL_UINT32(fnv1a32(xgb_blob, xgb_len), info.checksum);
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_info_get("eviction", "cacheus_config", &info));
    TEST_ASSERT_EQUAL_UINT32(cacheus_len, info.size_bytes);
    TEST_ASSERT_EQUAL_UINT32(fnv1a32(cacheus_blob, cacheus_len), info.checksum);

    TEST_ASSERT_EQUAL_INT(0, blob_autoload_clear("eviction", "xgboost"));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_clear("eviction", "cacheus_config"));
    TEST_ASSERT_EQUAL_INT(0, remove_file("/mnt/files/meta_xgb.blob"));
    TEST_ASSERT_EQUAL_INT(0, remove_file("/mnt/files/meta_cacheus.blob"));
}

/*
 * #1274: tests that do not install a RAM disk must never reach the
 * board's boot media. On Pi 5 that is the real SD card: before the fix
 * these tests wrote 0:/slmstore/ on it and read whatever autoload
 * config the card already held, so 14 of them failed whenever the card
 * probed and passed when it did not. test_suite_blob_autoload() sets
 * boot_media_test_set_no_device() around its tests; this test checks
 * that, with that in force, the init and set paths neither create a
 * device (the create hook would stand in for sdhci_create_bcm2712())
 * nor get one back.
 */
static unsigned g_no_device_create_calls;

static struct blkdev *no_device_counting_create_hook(void)
{
    g_no_device_create_calls++;
    return NULL;
}

static void test_blob_autoload_never_reaches_boot_media(void)
{
    uint8_t ev_payload[80];
    uint8_t ev_blob[128];
    size_t ev_payload_len = build_eviction_xgb_payload(ev_payload, sizeof(ev_payload));
    size_t ev_blob_len = build_outer_blob(1, ev_payload, ev_payload_len, ev_blob, sizeof(ev_blob));

    g_no_device_create_calls = 0;
    boot_media_test_set_create_hook(no_device_counting_create_hook);

    int init_rc = blob_autoload_init_files();
    int write_rc = write_binary_file("/mnt/files/nodev.blob", ev_blob, ev_blob_len);
    int set_rc = blob_autoload_set("eviction", "xgboost", "/mnt/files/nodev.blob");
    struct blkdev *dev = boot_media_acquire();
    if (dev != NULL) {
        boot_media_release(dev);
    }
    boot_media_test_set_create_hook(NULL);
    (void)blob_autoload_clear("eviction", "xgboost");
    (void)remove_file("/mnt/files/nodev.blob");

    TEST_ASSERT_TRUE(ev_blob_len > 0);
    TEST_ASSERT_EQUAL_INT(0, init_rc);
    TEST_ASSERT_EQUAL_INT(0, write_rc);
    TEST_ASSERT_EQUAL_INT(0, set_rc);
    if (g_no_device_create_calls != 0 || dev != NULL) {
        uart_printf("  blob_autoload no-device: create calls=%u acquire=%p\n",
                    g_no_device_create_calls, (void *)dev);
    }
    TEST_ASSERT_MESSAGE(g_no_device_create_calls == 0,
                        "boot media create was called");
    TEST_ASSERT_MESSAGE(dev == NULL, "boot_media_acquire returned a device");
}

/* ---- Card read errors (#1582) ----
 *
 * A block device whose reads can be made to fail: read number `first` after
 * fault_arm(), and either only that one or all later ones too. It swaps the
 * device's ops table, so it works for the FAT RAM disk and for the one under
 * /mnt/files. */
static struct {
    struct blkdev *dev;
    const struct blkdev_ops *real;
    struct blkdev_ops ops;
    unsigned reads;
    unsigned first;
    int sticky;
} g_fault;

static int fault_read(struct blkdev *dev, uint32_t block, uint32_t off,
                      void *buffer, uint32_t size)
{
    unsigned nth = g_fault.reads++;

    if (nth == g_fault.first || (g_fault.sticky && nth > g_fault.first)) {
        return BLKDEV_ERR_IO;
    }
    return g_fault.real->read(dev, block, off, buffer, size);
}

static void fault_arm(struct blkdev *dev, unsigned first, int sticky)
{
    g_fault.dev = dev;
    g_fault.real = dev->ops;
    g_fault.ops = *dev->ops;
    g_fault.ops.read = fault_read;
    g_fault.reads = 0;
    g_fault.first = first;
    g_fault.sticky = sticky;
    dev->ops = &g_fault.ops;
}

/* Returns whether the armed error was reached. */
static int fault_disarm(void)
{
    g_fault.dev->ops = g_fault.real;
    return g_fault.reads > g_fault.first;
}

/* Two policies set to load at boot: "xgboost", which the tests change, and
 * "cacheus_config", which they must never lose. */
static struct {
    uint8_t xgb[128], xgb_new[128], cacheus[128];
    size_t xgb_len, cacheus_len;
    uint32_t xgb_sum, xgb_new_sum, cacheus_sum;
} g_two;

#define TWO_NEW_XGB "/mnt/files/two-new-xgb.blob"

enum two_place {
    TWO_FILES,      /* config and blobs in /mnt/files, no card */
    TWO_MIGRATE,    /* the same, with an empty card that set and clear move to */
    TWO_CARD,       /* on the card */
    TWO_CARD_STALE, /* on the card; /mnt/files has an old config with xgboost only */
};

static const char *const two_place_names[] = {
    "/mnt/files", "/mnt/files to card", "card", "card, old config in /mnt/files",
};

/* Leave nothing for the suites that follow. */
static void two_cleanup(void)
{
    (void)blob_autoload_clear("eviction", "xgboost");
    (void)blob_autoload_clear("eviction", "cacheus_config");
    rust_eviction_blob_clear(1);
    rust_eviction_blob_clear(3);
    (void)remove_file(TWO_NEW_XGB);
}

/* Take the config off the card. */
static void two_empty_card(void)
{
    struct blkdev *dev = boot_media_acquire();
    FATFS fs;

    fatfs_disk_attach(dev);
    TEST_ASSERT_EQUAL_INT(FR_OK, f_mount(&fs, TEST_FAT32_VOL, 1));
    (void)f_unlink("0:/slmstore/blob_autoload.conf");
    (void)f_unlink("0:/slmstore/blob_autoload.conf.bak");
    (void)f_unlink("0:/slmstore/autoload/eviction-xgboost.blob");
    (void)f_unlink("0:/slmstore/autoload/eviction-cacheus_config.blob");
    TEST_ASSERT_EQUAL_INT(FR_OK, f_mount(NULL, TEST_FAT32_VOL, 0));
    fatfs_disk_detach();
    boot_media_release(dev);
}

static int two_build(void)
{
    uint8_t payload[80];
    size_t len = build_eviction_xgb_payload(payload, sizeof(payload));

    g_two.xgb_len = build_outer_blob(1, payload, len, g_two.xgb, sizeof(g_two.xgb));
    if (len == 0 || g_two.xgb_len == 0) {
        return -1;
    }
    payload[len - 1] ^= 0x01u;
    (void)build_outer_blob(1, payload, len, g_two.xgb_new, sizeof(g_two.xgb_new));
    len = build_eviction_cacheus_config_payload(payload, sizeof(payload));
    g_two.cacheus_len = build_outer_blob(3, payload, len, g_two.cacheus, sizeof(g_two.cacheus));
    g_two.xgb_sum = fnv1a32(g_two.xgb, g_two.xgb_len);
    g_two.xgb_new_sum = fnv1a32(g_two.xgb_new, g_two.xgb_len);
    g_two.cacheus_sum = fnv1a32(g_two.cacheus, g_two.cacheus_len);
    return write_binary_file(TWO_NEW_XGB, g_two.xgb_new, g_two.xgb_len);
}

/* Put the config and both blobs where `place` says. */
static void two_reset(enum two_place place, int marker)
{
    int on_card = place >= TWO_CARD;
    char conf[320];
    const char *dir = on_card ? "0:/slmstore/autoload" : BLOB_AUTOLOAD_STORE_DIR;

    uart_snprintf(conf, sizeof(conf),
                  "eviction xgboost %s/eviction-xgboost.blob %u %08x\n"
                  "eviction cacheus_config %s/eviction-cacheus_config.blob %u %08x\n",
                  dir, (unsigned)g_two.xgb_len, (unsigned)g_two.xgb_sum,
                  dir, (unsigned)g_two.cacheus_len, (unsigned)g_two.cacheus_sum);
    (void)remove_file(BLOB_AUTOLOAD_CONF_PATH);
    (void)remove_file(BLOB_AUTOLOAD_CONF_PATH ".bak");
    (void)remove_file(BLOB_AUTOLOAD_STORE_DIR "/.fat-authoritative");
    if (on_card) {
        write_boot_media_fat_file("0:/slmstore/autoload/eviction-xgboost.blob",
                                  g_two.xgb, (UINT)g_two.xgb_len);
        write_boot_media_fat_file("0:/slmstore/autoload/eviction-cacheus_config.blob",
                                  g_two.cacheus, (UINT)g_two.cacheus_len);
        write_boot_media_fat_autoload_conf(conf);
        (void)blob_autoload_init_files();
        if (marker) {
            (void)write_binary_file(BLOB_AUTOLOAD_STORE_DIR "/.fat-authoritative",
                                    (const uint8_t *)"", 0);
        }
        if (place == TWO_CARD_STALE) {
            (void)write_binary_file(BLOB_AUTOLOAD_STORE_DIR "/eviction-xgboost.blob",
                                    g_two.xgb, g_two.xgb_len);
            uart_snprintf(conf, sizeof(conf),
                          "eviction xgboost " BLOB_AUTOLOAD_STORE_DIR "/eviction-xgboost.blob %u %08x\n",
                          (unsigned)g_two.xgb_len, (unsigned)g_two.xgb_sum);
            (void)write_binary_file(BLOB_AUTOLOAD_CONF_PATH, (const uint8_t *)conf, strlen(conf));
        }
    } else {
        (void)write_binary_file(BLOB_AUTOLOAD_STORE_DIR "/eviction-xgboost.blob",
                                g_two.xgb, g_two.xgb_len);
        (void)write_binary_file(BLOB_AUTOLOAD_STORE_DIR "/eviction-cacheus_config.blob",
                                g_two.cacheus, g_two.cacheus_len);
        (void)write_binary_file(BLOB_AUTOLOAD_CONF_PATH, (const uint8_t *)conf, strlen(conf));
        if (place == TWO_MIGRATE) {
            two_empty_card();
        }
    }
}

/* The entry is in the config with this checksum, and its blob still has it:
 * the boot replay checks the blob and activates it. */
static int two_entry_ok(const char *kind, uint16_t kind_id, uint32_t sum)
{
    struct blob_autoload_info info;
    RustEvictionBlobStatus st = {0};

    if (blob_autoload_info_get("eviction", kind, &info) != 0 || info.checksum != sum) {
        return 0;
    }
    rust_eviction_blob_clear(kind_id);
    blob_boot_autoload();
    return rust_eviction_blob_status(kind_id, &st) == 0 && st.has_active;
}

enum two_op { TWO_INIT_FILES, TWO_SET, TWO_CLEAR };

static const char *const two_op_names[] = { "init_files", "set", "clear" };

/* Run `op` once for every read of `dev` it does, with that read failing
 * (sticky: and all later ones). "cacheus_config" must survive every time. If
 * the call reports failure after a single error, "xgboost" must be unchanged;
 * if it reports success, it must be done. The last two are only printed for a
 * config in /mnt/files: there LittleFS can report an error for a rename that it
 * did, and set and clear don't look. The config is in /mnt/files only when that
 * is a RAM disk, which has no read errors. */
static void two_sweep(enum two_op op, struct blkdev *dev, enum two_place place, int marker, int sticky)
{
    unsigned lost = 0, wrong = 0, refused = 0, k;
    int first_lost = -1, first_wrong = -1, reached = 1;
    int files_fail = dev == blkdev_find("ramdisk0");

    for (k = 0; reached && k < 2000u; k++) {
        struct blob_autoload_info info;
        int rc;

        two_reset(place, marker);
        fault_arm(dev, k, sticky);
        rc = op == TWO_INIT_FILES ? blob_autoload_init_files()
           : op == TWO_SET  ? blob_autoload_set("eviction", "xgboost", TWO_NEW_XGB)
                            : blob_autoload_clear("eviction", "xgboost");
        reached = fault_disarm();
        if (rc != 0) {
            refused++;
        }
        if (!two_entry_ok("cacheus_config", 3, g_two.cacheus_sum)) {
            if (lost++ == 0) {
                first_lost = (int)k;
            }
        }
        int ok = (op == TWO_INIT_FILES || rc != 0) ? two_entry_ok("xgboost", 1, g_two.xgb_sum)
               : op == TWO_SET               ? two_entry_ok("xgboost", 1, g_two.xgb_new_sum)
                                             : blob_autoload_info_get("eviction", "xgboost", &info) == 1;
        if (!ok) {
            if (wrong++ == 0) {
                first_wrong = (int)k;
            }
        }
    }
    uart_printf("  [#1582] %s, %s, marker=%d, %s %s: %u reads, %u refused, "
                "other entry lost %u (first at read %d), own entry wrong %u (first %d)\n",
                two_op_names[op], two_place_names[place], marker,
                files_fail ? "/mnt/files:" : "card:",
                sticky ? "all later reads fail" : "one read fails",
                k - 1, refused, lost, first_lost, wrong, first_wrong);
    if (files_fail) {
        /* /mnt/files remembers a failed write until the next sync reports it.
         * Take that report here, not in a later suite's `sync`. */
        const char *subpath = NULL;
        (void)littlefs_sync(vfs_get_mount_ctx("/mnt/files", &subpath), false, 1000);
    }
    TEST_ASSERT_FALSE(reached);
    TEST_ASSERT_TRUE(k > 1);
    TEST_ASSERT_EQUAL_UINT(0, lost);
    if (place != TWO_FILES && !sticky) {
        TEST_ASSERT_EQUAL_UINT(0, wrong);
    }
}

static void two_sweep_card(enum two_op op, enum two_place place, int marker, int sticky)
{
    struct blkdev *fat_dev = NULL;

    TEST_ASSERT_EQUAL_INT(0, two_build());
    make_boot_media_fat_volume(&fat_dev);
    TEST_ASSERT_NOT_NULL(fat_dev);
    boot_media_test_set_device(fat_dev);
    two_sweep(op, fat_dev, place, marker, sticky);
    destroy_boot_media_fat_volume(fat_dev);
    two_reset(TWO_FILES, 0);
    two_cleanup();
}

/* The same with the config in /mnt/files, whose reads fail. */
static void two_sweep_files(enum two_op op, int sticky)
{
    struct blkdev *dev = blkdev_find("ramdisk0");

    TEST_ASSERT_NOT_NULL(dev);
    TEST_ASSERT_EQUAL_INT(0, two_build());
    two_sweep(op, dev, TWO_FILES, 0, sticky);
    two_cleanup();
}

/* The boot calls blob_autoload_init_files(): it must not write an empty config
 * over one it could not read. */
static void test_blob_autoload_init_files_read_error_keeps_conf(void)
{
    two_sweep_files(TWO_INIT_FILES, 0);
    two_sweep_files(TWO_INIT_FILES, 1);
}

static void test_blob_autoload_files_read_error_keeps_conf(void)
{
    two_sweep_files(TWO_SET, 0);
    two_sweep_files(TWO_CLEAR, 0);
}

/* Config on the card, and /mnt/files, which says so, fails its reads: the old
 * config there must not be taken for the one in force. */
static void two_sweep_files_with_card(enum two_place place, int marker)
{
    struct blkdev *files = blkdev_find("ramdisk0");
    struct blkdev *fat_dev = NULL;

    TEST_ASSERT_NOT_NULL(files);
    TEST_ASSERT_EQUAL_INT(0, two_build());
    make_boot_media_fat_volume(&fat_dev);
    boot_media_test_set_device(fat_dev);
    two_sweep(TWO_SET, files, place, marker, 0);
    two_sweep(TWO_CLEAR, files, place, marker, 0);
    destroy_boot_media_fat_volume(fat_dev);
    two_reset(TWO_FILES, 0);
    two_cleanup();
}

static void test_blob_autoload_files_read_error_keeps_card_conf(void)
{
    two_sweep_files_with_card(TWO_CARD_STALE, 1);
}

/* The first set or clear with a card moves the other entry from /mnt/files. */
static void test_blob_autoload_read_error_in_migration_keeps_conf(void)
{
    two_sweep_files_with_card(TWO_MIGRATE, 0);
    two_sweep_card(TWO_SET, TWO_MIGRATE, 0, 0);
    two_sweep_card(TWO_CLEAR, TWO_MIGRATE, 0, 0);
}

/* One failed mount, then a working card: "read failed", never "absent", and
 * nothing is written. */
static void test_blob_autoload_mount_error_is_not_absent(void)
{
    struct blkdev *fat_dev = NULL;
    char path[VFS_MAX_PATH];

    TEST_ASSERT_EQUAL_INT(0, two_build());
    make_boot_media_fat_volume(&fat_dev);
    boot_media_test_set_device(fat_dev);
    for (int marker = 0; marker < 2; marker++) {
        two_reset(TWO_CARD, marker);
        blob_autoload_test_fail_next_fat_mount();
        TEST_ASSERT_EQUAL_INT(BLOB_AUTOLOAD_READ_FAILED,
                              blob_autoload_get("eviction", "xgboost", path, sizeof(path)));
        blob_autoload_test_fail_next_fat_mount();
        TEST_ASSERT_EQUAL_INT(BLOB_AUTOLOAD_READ_FAILED,
                              blob_autoload_set("eviction", "xgboost", TWO_NEW_XGB));
        blob_autoload_test_fail_next_fat_mount();
        TEST_ASSERT_EQUAL_INT(BLOB_AUTOLOAD_READ_FAILED,
                              blob_autoload_clear("eviction", "xgboost"));
        blob_autoload_test_fail_next_fat_mount();
        TEST_ASSERT_EQUAL_INT(1, shell_execute("eviction model autoload clear xgboost"));
        TEST_ASSERT_TRUE(two_entry_ok("xgboost", 1, g_two.xgb_sum));
        TEST_ASSERT_TRUE(two_entry_ok("cacheus_config", 3, g_two.cacheus_sum));
    }
    destroy_boot_media_fat_volume(fat_dev);
    two_reset(TWO_FILES, 0);
    two_cleanup();
}

/* A card without a FAT volume is "no card", not a read error: the settings go
 * to /mnt/files. */
static void test_blob_autoload_card_without_fat_uses_files(void)
{
    struct blkdev *dev = ramdisk_create("autoload_raw", TEST_FAT32_BLOCK_SIZE, 64u);

    TEST_ASSERT_NOT_NULL(dev);
    TEST_ASSERT_EQUAL_INT(0, two_build());
    two_reset(TWO_FILES, 0);
    boot_media_test_set_device(dev);
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_set("eviction", "xgboost", TWO_NEW_XGB));
    TEST_ASSERT_TRUE(two_entry_ok("xgboost", 1, g_two.xgb_new_sum));
    TEST_ASSERT_TRUE(two_entry_ok("cacheus_config", 3, g_two.cacheus_sum));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_clear("eviction", "xgboost"));
    TEST_ASSERT_EQUAL_INT(0, blob_autoload_clear("eviction", "cacheus_config"));
    two_cleanup();
    boot_media_test_clear_device();
    ramdisk_destroy(dev);
}

static void test_blob_autoload_set_read_error_keeps_card_conf(void)
{
    two_sweep_card(TWO_SET, TWO_CARD, 1, 0);
}

static void test_blob_autoload_set_read_error_keeps_card_conf_unmarked(void)
{
    two_sweep_card(TWO_SET, TWO_CARD, 0, 0);
}

static void test_blob_autoload_clear_read_error_keeps_card_conf(void)
{
    two_sweep_card(TWO_CLEAR, TWO_CARD, 1, 0);
}

static void test_blob_autoload_set_dead_card_keeps_card_conf(void)
{
    two_sweep_card(TWO_SET, TWO_CARD, 1, 1);
}

static void test_blob_autoload_clear_dead_card_keeps_card_conf(void)
{
    two_sweep_card(TWO_CLEAR, TWO_CARD, 1, 1);
}

/*
 * Leave the scheduler's runtime models at their defaults (#1044).
 *
 * Several tests here stage and activate sched config / thresholds /
 * rebalance / MLP / PPO blobs (directly or through blob_boot_autoload),
 * and the config they activate has the S5 load-balance override
 * disabled. Nothing reset that afterwards, so the scheduler suite that
 * runs later inherited it: test_proactive_load_balance_redirect saw S5
 * never fire, left its six tasks on CPU 0, and the next balance /
 * rebalance tests failed on that backlog. Run once at the end of the
 * suite so a test that aborts midway can't leak state either. Also
 * drops the sched autoload entries so a later blob_boot_autoload()
 * doesn't re-activate them.
 */
static void blob_autoload_suite_reset_runtime_state(void)
{
#ifdef CONFIG_AI_SCHEDULER
    static const uint16_t kinds[] = {
        SCHED_MODEL_KIND_MLP, SCHED_MODEL_KIND_PPO, SCHED_MODEL_KIND_CONFIG,
        SCHED_MODEL_KIND_THRESHOLDS, SCHED_MODEL_KIND_REBALANCE,
    };
    static const char *const kind_names[] = {
        "mlp", "ppo", "config", "thresholds", "rebalance",
    };
    for (size_t i = 0; i < sizeof(kinds) / sizeof(kinds[0]); i++) {
        (void)blob_autoload_clear("sched", kind_names[i]);
        (void)sched_model_clear(kinds[i]);
    }
#endif
}

int test_suite_blob_autoload(void)
{
    UNITY_BEGIN();
    /* #1274: no test in this suite may reach the board's boot media. Tests
     * that need a FAT volume install a RAM disk with
     * boot_media_test_set_device(), which still takes precedence. */
    boot_media_test_set_no_device(true);
    RUN_TEST(test_blob_autoload_never_reaches_boot_media);   /* #1274 */
    RUN_TEST(test_blob_autoload_init_files_creates_conf);
    RUN_TEST(test_blob_autoload_uses_fat_backup_when_primary_empty);
    RUN_TEST(test_blob_autoload_set_drops_entry_whose_blob_is_gone);
    RUN_TEST(test_blob_autoload_set_get_clear_round_trip);
    RUN_TEST(test_blob_boot_autoload_activates_runtime_blobs);
    RUN_TEST(test_blob_autoload_persists_authoritative_copy_on_boot_fat);
    RUN_TEST(test_blob_autoload_rejects_fat_source_paths);
    RUN_TEST(test_blob_autoload_fat_update_invalidates_lfs_fallback);
    RUN_TEST(test_blob_autoload_fat_authority_mount_failure_preserves_config);
    RUN_TEST(test_blob_autoload_set_ignores_unrelated_stale_lfs_entry);
    RUN_TEST(test_blob_autoload_set_succeeds_with_existing_fat_backed_entry);
    RUN_TEST(test_blob_autoload_set_migrates_all_lfs_entries_to_fat);
    RUN_TEST(test_blob_autoload_shell_commands);
    RUN_TEST(test_blob_autoload_rejects_invalid_paths);
    RUN_TEST(test_blob_autoload_overwrites_existing_conf);
    RUN_TEST(test_blob_autoload_set_preserves_existing_entry_on_write_failure);
    RUN_TEST(test_blob_autoload_clear_preserves_existing_entry_on_write_failure);
    RUN_TEST(test_blob_autoload_recovers_from_backup_conf);
    RUN_TEST(test_blob_boot_autoload_skips_tampered_managed_blob);
    RUN_TEST(test_blob_autoload_accepts_legacy_entry_without_metadata);
    RUN_TEST(test_blob_autoload_rejects_malformed_metadata_suffix);
    RUN_TEST(test_blob_autoload_metadata_persists_for_every_entry);
    RUN_TEST(test_blob_autoload_mount_error_is_not_absent);   /* #1582 */
    RUN_TEST(test_blob_autoload_card_without_fat_uses_files);   /* #1582 */
    RUN_TEST(test_blob_autoload_init_files_read_error_keeps_conf);   /* #1582 */
    RUN_TEST(test_blob_autoload_files_read_error_keeps_conf);   /* #1582 */
    RUN_TEST(test_blob_autoload_files_read_error_keeps_card_conf);   /* #1582 */
    RUN_TEST(test_blob_autoload_read_error_in_migration_keeps_conf);   /* #1582 */
    RUN_TEST(test_blob_autoload_set_read_error_keeps_card_conf);   /* #1582 */
    RUN_TEST(test_blob_autoload_set_read_error_keeps_card_conf_unmarked);   /* #1582 */
    RUN_TEST(test_blob_autoload_clear_read_error_keeps_card_conf);   /* #1582 */
    RUN_TEST(test_blob_autoload_set_dead_card_keeps_card_conf);   /* #1582 */
    RUN_TEST(test_blob_autoload_clear_dead_card_keeps_card_conf);   /* #1582 */
#ifdef CONFIG_AI_SCHEDULER
    RUN_TEST(test_blob_autoload_accepts_max_length_paths_across_all_slots);
#endif
    blob_autoload_suite_reset_runtime_state();
    boot_media_test_set_no_device(false);
    return UNITY_END();
}
