/*
 * test_boot_fat.c - sessions on the boot FAT volume (#802)
 *
 * The card is a RAM disk behind operations that can fail, count, and hold a
 * caller inside a read of file data, so that a second user can be started in
 * the middle of the first one's work.
 */

#include "unity.h"
#include "test_harness.h"
#include "../include/arch.h"
#include "../include/blkdev.h"
#include "../include/blob_autoload.h"
#include "../include/boot_fat.h"
#include "../include/boot_media.h"
#include "../include/fat32.h"
#include "../include/fs_lock.h"
#include "../include/kernel_cmd.h"
#include "../include/littlefs_slm.h"
#include "../include/persistent_lfs_store.h"
#include "../include/pmm.h"
#include "../include/ramdisk.h"
#include "../include/runtime_blob_file.h"
#include "../include/sched.h"
#include "../include/shell.h"
#include "../include/shell_session.h"
#include "../include/smp.h"
#include "../include/string.h"
#include "../include/task.h"
#include "../include/timer.h"
#include "../include/vfs.h"
#if defined(CONFIG_WEIGHT_PAGER)
#include "../include/slm_ffi.h"
#include "../include/slm_pager_sd.h"
#endif

#define SEC          512u
#define CARD_SECTORS (4u * 1024u * 1024u / SEC)
#define VOL          "0:"
#define FILE_BYTES   (32u * 1024u)
#define PATH_A       "0:/a.bin"
#define PATH_B       "0:/b.bin"
#define FILL_A       0xAAu      /* every byte of a.bin */
#define FILL_B       0xBBu
#define AUTOLOAD_BLOB "0:/slmstore/autoload/eviction-xgboost.blob"

static struct {
    struct blkdev  dev;
    struct blkdev *disk;
    bool           fail_reads;
    bool           hold;            /* keep the next reader of a.bin ... */
    bool           holding;         /* ... and say that it is there (both atomic) */
    uint32_t       writes, unsynced, max_unsynced;
} card;

static uint8_t g_work[4096];

/* A second task that uses the volume. */
struct user {
    const char  *name;
    bool       (*work)(void);       /* true: it got the right result */
    bool         ok;
    bool         done;              /* atomic; the last thing the task writes */
    struct task *task;
    uint32_t     gen;
};

/* The users of this test that have not been killed. */
static struct user *g_users[8];
static uint32_t g_user_count;

static void flag_set(bool *flag, bool value)
{
    __atomic_store_n(flag, value, __ATOMIC_RELEASE);
}

static bool flag_get(const bool *flag)
{
    return __atomic_load_n(flag, __ATOMIC_ACQUIRE);
}

static bool wait_flag(const bool *flag)
{
    for (int i = 0; i < 5000 && !flag_get(flag); i++) {
        sleep_ms(1);
    }
    return flag_get(flag);
}

/* A failed assert returns from its own function only. */
#define STEP(call) do { call; if (Unity.current_test_failed) { return; } } while (0)

/* ---- Card ---- */

static int card_read_op(struct blkdev *dev, uint32_t lba, uint32_t off, void *buf, uint32_t size)
{
    (void)dev;
    if (card.fail_reads) {
        return BLKDEV_ERR_IO;
    }
    const int rc = card.disk->ops->read(card.disk, lba, off, buf, size);
    const uint8_t *b = buf;
    if (flag_get(&card.hold) && b[0] == FILL_A && b[size - 1] == FILL_A) {  /* a.bin's data */
        flag_set(&card.holding, true);
        for (int i = 0; i < 20000 && flag_get(&card.hold); i++) {
            sleep_ms(1);
        }
    }
    return rc;
}

static int card_prog_op(struct blkdev *dev, uint32_t lba, uint32_t off, const void *buf,
                        uint32_t size)
{
    (void)dev;
    card.writes++;
    card.unsynced++;
    if (card.unsynced > card.max_unsynced) {
        card.max_unsynced = card.unsynced;
    }
    return card.disk->ops->prog(card.disk, lba, off, buf, size);
}

static int card_sync_op(struct blkdev *dev)
{
    (void)dev;
    card.unsynced = 0;
    return BLKDEV_OK;
}

static const struct blkdev_ops card_ops = {
    .read = card_read_op,
    .prog = card_prog_op,
    .sync = card_sync_op,
};

static void put_file(const char *path, uint8_t fill)
{
    FIL fp;
    UINT n = 0;

    memset(g_work, fill, sizeof(g_work));
    TEST_ASSERT_EQUAL_INT(FR_OK, f_open(&fp, path, FA_WRITE | FA_CREATE_ALWAYS));
    for (uint32_t at = 0; at < FILE_BYTES; at += sizeof(g_work)) {
        TEST_ASSERT_EQUAL_INT(FR_OK, f_write(&fp, g_work, sizeof(g_work), &n));
        TEST_ASSERT_EQUAL_UINT(sizeof(g_work), n);
    }
    TEST_ASSERT_EQUAL_INT(FR_OK, f_close(&fp));
}

static void put_text(const char *path, const char *text)
{
    FIL fp;
    UINT n = 0;

    TEST_ASSERT_EQUAL_INT(FR_OK, f_open(&fp, path, FA_WRITE | FA_CREATE_ALWAYS));
    TEST_ASSERT_EQUAL_INT(FR_OK, f_write(&fp, text, (UINT)strlen(text), &n));
    TEST_ASSERT_EQUAL_UINT(strlen(text), n);
    TEST_ASSERT_EQUAL_INT(FR_OK, f_close(&fp));
}

static void card_blank(void)
{
    TEST_ASSERT_NULL(card.disk);
    memset(&card, 0, sizeof(card));
    card.disk = ramdisk_create("boot_fat", SEC, CARD_SECTORS);
    TEST_ASSERT_NOT_NULL(card.disk);
    for (uint32_t lba = 0; lba < 64; lba++) {
        memset(g_work, 0, SEC);
        TEST_ASSERT_EQUAL_INT(BLKDEV_OK, card.disk->ops->prog(card.disk, lba, 0, g_work, SEC));
    }
    card.dev = *card.disk;
    card.dev.ops = &card_ops;
    boot_media_test_set_device(&card.dev);
}

static void card_format(FATFS *fs)
{
    LBA_t plist[] = { 100, 0, 0, 0 };
    MKFS_PARM opt = { .fmt = FM_FAT, .n_fat = 2, .align = 1, .n_root = 0, .au_size = 4096 };

    TEST_ASSERT_EQUAL_INT(FR_OK, f_fdisk(0, plist, g_work));
    TEST_ASSERT_EQUAL_INT(FR_OK, f_mkfs(VOL, &opt, g_work, sizeof(g_work)));
    TEST_ASSERT_EQUAL_INT(FR_OK, f_mount(fs, VOL, 1));
    STEP(put_file(PATH_A, FILL_A));
    STEP(put_file(PATH_B, FILL_B));
    /* What the autoload and `kernel status` users look for. */
    STEP(put_text("0:/kernel_2712.img", "kernel"));
    TEST_ASSERT_EQUAL_INT(FR_OK, f_mkdir("0:/slmstore"));
    put_text("0:/slmstore/blob_autoload.conf", "eviction xgboost " AUTOLOAD_BLOB " 123 89abcdef\n");
}

/* A FAT partition with a.bin and b.bin on it. */
static void card_create(void)
{
    FATFS fs;

    STEP(card_blank());
    fatfs_disk_attach(&card.dev);
    card_format(&fs);
    (void)f_mount(NULL, VOL, 0);
    fatfs_disk_detach();
}

/* Also runs after a failed assert (RUN_FAT_TEST below). Does not return while a
 * user is still at work: the next test's setUp() takes the test card away, and
 * a late user would go on with freed memory or with the board's own card. A
 * user that never finishes ends the run at its time limit. */
static void card_destroy(void)
{
    flag_set(&card.hold, false);
    if (boot_fat_session_held()) {
        (void)boot_fat_session_end();
    }
    for (uint32_t i = 0; i < g_user_count; i++) {
        if (!wait_flag(&g_users[i]->done)) {
            unity_fail(__FILE__, __LINE__, "a user of the volume does not finish; waiting for it");
            while (!wait_flag(&g_users[i]->done)) {
            }
        }
    }
    g_user_count = 0;
    boot_media_test_clear_device();
    if (card.disk) {
        ramdisk_destroy(card.disk);
    }
    card.disk = NULL;
}

static enum boot_fat_status begin(struct boot_fat_volume *vol)
{
    return boot_fat_session_begin(BOOT_FAT_NORMAL, vol);
}

static bool volume_is_free(void)
{
    FILINFO fno;
    return !boot_fat_session_held() && fatfs_disk_current() == NULL &&
           f_stat(PATH_A, &fno) == FR_NOT_ENABLED;
}

/* ---- One task ---- */

static void test_boot_fat_begin_and_end(void)
{
    struct boot_fat_volume vol;
    FILINFO fno;

    STEP(card_create());
    for (int i = 0; i < 2; i++) {
        TEST_ASSERT_EQUAL_INT(BOOT_FAT_OK, begin(&vol));
        TEST_ASSERT_TRUE(boot_fat_session_held());
        TEST_ASSERT_EQUAL_PTR(&card.dev, vol.card);
        TEST_ASSERT_NOT_NULL(vol.fs);
        TEST_ASSERT_EQUAL_INT(FR_OK, f_stat(PATH_A, &fno));
        TEST_ASSERT_TRUE(boot_fat_session_end());
        TEST_ASSERT_TRUE(volume_is_free());
    }
}

/* A begin that fails holds nothing and leaves FatFs without a volume: the old
 * callers left a FATFS on their stack registered. */
static void test_boot_fat_failed_begin_leaves_the_volume_free(void)
{
    struct boot_fat_volume vol;

    boot_media_test_set_no_device(true);
    const enum boot_fat_status none = begin(&vol);
    boot_media_test_set_no_device(false);
    TEST_ASSERT_EQUAL_INT(BOOT_FAT_NO_MEDIA, none);
    TEST_ASSERT_TRUE(volume_is_free());

    STEP(card_blank());
    TEST_ASSERT_EQUAL_INT(BOOT_FAT_NO_VOLUME, begin(&vol));
    TEST_ASSERT_NULL(vol.fs);
    TEST_ASSERT_TRUE(volume_is_free());
    card_destroy();

    STEP(card_create());
    card.fail_reads = true;
    TEST_ASSERT_EQUAL_INT(BOOT_FAT_CARD_ERROR, begin(&vol));
    TEST_ASSERT_TRUE(volume_is_free());
    card.fail_reads = false;
    TEST_ASSERT_EQUAL_INT(BOOT_FAT_OK, begin(&vol));
    TEST_ASSERT_TRUE(boot_fat_session_end());
}

static void test_boot_fat_nested_and_unowned_use_is_refused(void)
{
    struct boot_fat_volume vol, inner;
    FILINFO fno;

    STEP(card_create());
    TEST_ASSERT_FALSE(boot_fat_session_end());
    TEST_ASSERT_EQUAL_INT(BOOT_FAT_OK, begin(&vol));
    TEST_ASSERT_EQUAL_INT(BOOT_FAT_NESTED, begin(&inner));
    TEST_ASSERT_NULL(inner.fs);
    TEST_ASSERT_EQUAL_INT(FR_OK, f_stat(PATH_A, &fno));
    TEST_ASSERT_TRUE(boot_fat_session_end());
    TEST_ASSERT_FALSE(boot_fat_session_end());
    TEST_ASSERT_TRUE(volume_is_free());
}

static void test_boot_fat_ordered_syncs_after_every_write(void)
{
    struct boot_fat_volume vol;

    STEP(card_create());
    TEST_ASSERT_EQUAL_INT(BOOT_FAT_OK, boot_fat_session_begin(BOOT_FAT_ORDERED, &vol));
    TEST_ASSERT_EQUAL_PTR(&card.dev, vol.card);
    card.writes = card.unsynced = card.max_unsynced = 0;
    TEST_ASSERT_EQUAL_INT(FR_OK, f_mkdir("0:/ordered"));
    TEST_ASSERT_TRUE(boot_fat_session_end());
    TEST_ASSERT_TRUE(card.writes > 1);
    TEST_ASSERT_EQUAL_UINT(1, card.max_unsynced);

    TEST_ASSERT_EQUAL_INT(BOOT_FAT_OK, begin(&vol));
    card.unsynced = card.max_unsynced = 0;
    TEST_ASSERT_EQUAL_INT(FR_OK, f_mkdir("0:/normal"));
    TEST_ASSERT_TRUE(boot_fat_session_end());
    TEST_ASSERT_TRUE(card.max_unsynced > 1);
}

/* ---- Two tasks ---- */

static bool read_file(const char *path, uint8_t fill)
{
    uint8_t *buf = NULL;
    size_t len = 0, pages = 0;

    if (runtime_blob_read_fat_buf(path, &buf, &len, &pages) != RUNTIME_BLOB_FILE_OK) {
        return false;
    }
    bool ok = len == FILE_BYTES;
    for (size_t i = 0; ok && i < len; i++) {
        ok = buf[i] == fill;
    }
    pmm_free_pages(buf, pages);
    return ok;
}

static bool read_a(void)
{
    return read_file(PATH_A, FILL_A);
}

static bool read_b(void)
{
    return read_file(PATH_B, FILL_B);
}

static void user_task(void *arg)
{
    struct user *u = arg;
    const bool irqs_on = arch_irqs_enabled();   /* what a session needs */
    u->ok = u->work() && irqs_on;
    flag_set(&u->done, true);
    task_exit();
}

/* `cpu` if a task there runs with interrupts on, else CPU 0: the cooperative
 * Pi 5 and Jetson builds keep them off on the other CPUs. */
static uint32_t user_cpu(uint32_t cpu)
{
#if !defined(PLATFORM_X86_64)
    if (!task_entry_unmasks_irq(cpu)) {
        return 0;
    }
#endif
    return cpu < cpus_online ? cpu : 0;
}

static bool user_start(struct user *u, uint32_t cpu)
{
    if (g_user_count == sizeof(g_users) / sizeof(g_users[0])) {
        return false;
    }
    flag_set(&u->done, false);
    u->ok = false;
    u->task = task_create(u->name, user_task, u);
    if (!u->task) {
        return false;
    }
    u->task->cpu_affinity = user_cpu(cpu);
    u->gen = u->task->generation;
    g_users[g_user_count++] = u;
    scheduler_add_task(u->task);
    return true;
}

/* A killed task has nothing left to wait for. */
static int user_kill(struct user *u)
{
    const int rc = task_kill(u->task, u->gen);
    for (uint32_t i = 0; rc == TASK_KILL_OK && i < g_user_count; i++) {
        if (g_users[i] == u) {
            g_users[i] = g_users[--g_user_count];
            break;
        }
    }
    return rc;
}

/* Whether the user sleeps on a lock that `holder`, who has the volume, owns.
 * No other lock of `holder` is one that the users take. */
static bool user_waits_now(const struct user *u, const struct task *holder)
{
    struct task *t = u->task;
    const irq_flags_t flags = task_wait_lock_inspect(t);
    bool waits = false;
    if (t->generation == u->gen &&
        __atomic_load_n(&t->state, __ATOMIC_ACQUIRE) == TASK_BLOCKED &&
        t->wait_kind == TASK_WAIT_PI_MUTEX) {
        const pi_mutex_t *lock = t->wait_obj;   /* stays valid under wait_lock */
        waits = __atomic_load_n(&lock->owner, __ATOMIC_ACQUIRE) == holder;
    }
    task_wait_unlock(t, flags);
    return waits;
}

/* False when the user got through instead. */
static bool user_waits(const struct user *u, const struct task *holder)
{
    for (int i = 0; i < 5000 && !flag_get(&u->done); i++) {
        if (user_waits_now(u, holder)) {
            return true;
        }
        sleep_ms(1);
    }
    return false;
}

/* The defect of #802: the second user mounted over the first one's volume and
 * detached the card, and the first one's next read failed. */
static void test_boot_fat_second_user_waits_for_the_first(void)
{
    static struct user a = { .name = "fat_a", .work = read_a };
    static struct user b = { .name = "fat_b", .work = read_b };

    STEP(card_create());
    flag_set(&card.hold, true);
    TEST_ASSERT_TRUE(user_start(&a, 1));
    const bool held = wait_flag(&card.holding);
    const bool b_started = user_start(&b, 0);
    const bool b_waits = b_started && user_waits(&b, a.task);
    flag_set(&card.hold, false);
    const bool a_done = wait_flag(&a.done);
    const bool b_done = b_started && wait_flag(&b.done);
    TEST_ASSERT_TRUE(held);
    TEST_ASSERT_TRUE(a_done);
    TEST_ASSERT_TRUE(b_done);
    TEST_ASSERT_TRUE(a.ok);
    TEST_ASSERT_TRUE(b.ok);
    TEST_ASSERT_TRUE(b_waits);
    TEST_ASSERT_TRUE(volume_is_free());
}

/* A kill cannot leave the volume taken: the holder is refused, and a waiter
 * leaves the queue. */
static void test_boot_fat_kill_does_not_lock_the_volume(void)
{
    static struct user a = { .name = "fat_a", .work = read_a };
    static struct user b = { .name = "fat_b", .work = read_b };

    STEP(card_create());
    flag_set(&card.hold, true);
    TEST_ASSERT_TRUE(user_start(&a, 1));
    const bool held = wait_flag(&card.holding);
    const int kill_holder = held ? user_kill(&a) : TASK_KILL_GONE;
    const bool b_waits = user_start(&b, 0) && user_waits(&b, a.task);
    const int kill_waiter = b_waits ? user_kill(&b) : TASK_KILL_GONE;
    flag_set(&card.hold, false);
    const bool a_done = wait_flag(&a.done);
    TEST_ASSERT_TRUE(held);
    TEST_ASSERT_TRUE(b_waits);
    TEST_ASSERT_EQUAL_INT(TASK_KILL_HOLDS_LOCK, kill_holder);
    TEST_ASSERT_EQUAL_INT(TASK_KILL_OK, kill_waiter);
    TEST_ASSERT_TRUE(a_done);
    TEST_ASSERT_TRUE(a.ok);
    TEST_ASSERT_FALSE(flag_get(&b.done));
    TEST_ASSERT_TRUE(read_b());
}

/* With this marker the autoload config comes from the card, whatever
 * /mnt/files has. test_blob_autoload.c's setUp() removes it before every test. */
static bool config_from_card(bool on)
{
    const char *sub = NULL;
    struct lfs_mount *mnt = vfs_get_mount_ctx(BLOB_AUTOLOAD_STORE_DIR, &sub);
    if (!mnt) {
        return false;
    }
    if (!on) {
        return littlefs_remove(mnt, "/autoload/.fat-authoritative") == 0;
    }
    (void)littlefs_mkdir(mnt, "/autoload");     /* it may exist */
    const int fd = littlefs_file_open(mnt, "/autoload/.fat-authoritative",
                                      LFS_O_WRONLY | LFS_O_CREAT | LFS_O_TRUNC);
    return fd >= 0 && littlefs_file_close(mnt, fd) == 0;
}

static bool use_autoload(void)
{
    char path[64];
    return blob_autoload_get("eviction", "xgboost", path, sizeof(path)) == 0 &&
           strcmp(path, AUTOLOAD_BLOB) == 0;
}

static bool use_files_store(void)
{
    struct blkdev *dev = NULL;
    return persistent_lfs_store_open("boot_fat", &dev) == PLFS_NOT_FOUND && dev == NULL;
}

static char g_out[1024];
static size_t g_out_len;

static void out_write(struct shell_io *io, const char *buf, size_t len)
{
    (void)io;
    for (size_t i = 0; i < len && g_out_len < sizeof(g_out) - 1u; i++) {
        g_out[g_out_len++] = buf[i];
    }
    g_out[g_out_len] = '\0';
}

static void out_flush(struct shell_io *io)
{
    (void)io;
}

static int out_read(struct shell_io *io)
{
    (void)io;
    return -1;      /* no input: end of file */
}

/* The `kernel` command. In a full run the shell has registered it already. */
static const shell_cmd_t *kernel_command(void)
{
    extern shell_cmd_t external_commands[];
    extern int num_external_commands;
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < num_external_commands; i++) {
            if (strcmp(external_commands[i].name, "kernel") == 0) {
                return &external_commands[i];
            }
        }
        if (pass == 0) {
            kernel_cmd_register_shell();
        }
    }
    return NULL;
}

/* In a session of its own, to see what the command says about the card. The
 * handler is called directly: shell_execute() takes the shell mutation lock,
 * which `ktest` holds, and `ktest` must not give it up while the test card is
 * in the place of the board's (another session could change the board's saved
 * settings by it). */
static bool use_kernel_cmd(void)
{
    static char *argv[] = { "kernel", "status", NULL };
    const shell_cmd_t *cmd = kernel_command();
    static struct shell_io io = {
        .read_char = out_read,
        .try_read_char = out_read,
        .write = out_write,
        .flush = out_flush,
    };
    struct shell_session *sess = cmd ? shell_session_alloc() : NULL;
    if (!sess) {
        return false;
    }
    g_out_len = 0;
    g_out[0] = '\0';
    sess->io = &io;
    shell_session_bind(task_current(), sess);
    const int rc = cmd->handler(2, argv);
    shell_session_unbind(task_current());
    shell_session_free(sess);
    return rc == 0 && strstr(g_out, "kernel_2712.img (6 bytes)") != NULL;
}

#if defined(CONFIG_WEIGHT_PAGER)
static bool use_pager(void)
{
    const char *path[SLM_PAGER_SLOTS] = { 0 };
    uint64_t seq[SLM_PAGER_SLOTS];
    char why[96];
    const int rc = slm_pager_sd_open(path, seq, why, sizeof(why));
    slm_pager_sd_close();
    return rc == 0;
}

/* use_pager() would close the files of a pager that is on. */
static bool pager_is_on(void)
{
    RustSlmPagerStats s;
    rust_slm_pager_stats(&s);
    return s.on != 0;
}
#endif

static bool user_waits_and_works(struct user *u)
{
    struct boot_fat_volume vol;
    FILINFO fno;

    const bool begun = begin(&vol) == BOOT_FAT_OK;
    const bool started = begun && user_start(u, 1);
    const bool waits = started && user_waits(u, task_current());
    const bool intact = begun && f_stat(PATH_A, &fno) == FR_OK;
    const bool ended = begun && boot_fat_session_end();
    const bool done = started && wait_flag(&u->done);
    return waits && intact && ended && done && u->ok;
}

static void every_user_waits(void)
{
    static struct user users[] = {
        { .name = "fat_blob", .work = read_a },
        { .name = "fat_autoload", .work = use_autoload },
        { .name = "fat_store", .work = use_files_store },
        { .name = "fat_kernel", .work = use_kernel_cmd },
#if defined(CONFIG_WEIGHT_PAGER)
        { .name = "fat_pager", .work = use_pager },
#endif
    };
    const uint32_t bad_callers = fs_lock_bad_callers();

    STEP(card_create());
    for (size_t i = 0; i < sizeof(users) / sizeof(users[0]); i++) {
        struct user *u = &users[i];
#if defined(CONFIG_WEIGHT_PAGER)
        if (u->work == use_pager && pager_is_on()) {
            continue;
        }
#endif
        if (!user_waits_and_works(u)) {
            TEST_FAIL_MESSAGE(u->name);
            return;
        }
    }
    TEST_ASSERT_EQUAL_UINT(bad_callers, fs_lock_bad_callers());
    TEST_ASSERT_TRUE(volume_is_free());
}

/* Every user of the volume waits while another task has it, and works after.
 * The Hailo replay is not in QEMU builds; make check-boot-fat covers it. */
static void test_boot_fat_every_user_waits(void)
{
    /* On a board a change of /mnt/files goes to the board's card, so not while
     * the test card is in its place. */
    TEST_ASSERT_TRUE(config_from_card(true));
    every_user_waits();
    card_destroy();
    TEST_ASSERT_TRUE(config_from_card(false));
}

/* Named RUN_*_TEST for scripts/gen-test-index.py. */
#define RUN_FAT_TEST(test) do { RUN_TEST(test); card_destroy(); } while (0)

int test_suite_boot_fat(void)
{
    UNITY_BEGIN();
    RUN_FAT_TEST(test_boot_fat_begin_and_end);
    RUN_FAT_TEST(test_boot_fat_failed_begin_leaves_the_volume_free);
    RUN_FAT_TEST(test_boot_fat_nested_and_unowned_use_is_refused);
    RUN_FAT_TEST(test_boot_fat_ordered_syncs_after_every_write);
    RUN_FAT_TEST(test_boot_fat_second_user_waits_for_the_first);
    RUN_FAT_TEST(test_boot_fat_kill_does_not_lock_the_volume);
    RUN_FAT_TEST(test_boot_fat_every_user_waits);
    return UNITY_END();
}
