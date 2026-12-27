/*
 * littlefs_slm.c - LittleFS Wrapper for SLM-OS
 *
 * Bridges LittleFS to the block device abstraction layer.
 * Uses static allocation (no malloc) for embedded use.
 */

/* LittleFS configuration - must be before lfs.h is included */
#define LFS_NO_MALLOC 1
#define LFS_NO_DEBUG 1
#define LFS_NO_WARN 1
#define LFS_NO_ERROR 1
#define LFS_NO_ASSERT 1

/* Include LittleFS wrapper header (which includes lfs.h) */
#include "../include/littlefs_slm.h"
#include "../include/fs_lock.h"
#include "../include/pmm.h"
#include "../include/spinlock.h"
#include "../include/timer.h"
#include "../include/debug.h"
#include "../include/string.h"

/* Maximum simultaneous mounts. Production needs 1 (the boot
 * /mnt/files mount); persistent_lfs_store_create temporarily holds
 * a second when migrating between primary + backup images. The
 * test harness routinely cycles many persistent_lfs stores within
 * one boot, and any TEST_ASSERT failure mid-test returns from the
 * test function without unmounting — those slots leak until the
 * next boot. Pre-#486 this was 2, so a single such leak cascaded
 * into "no slot available" for every subsequent littlefs_mount in
 * the same run, making unrelated test_lfs_* / test_persistent_lfs
 * tests fail downstream of the first failure. Bumped to 8 so a
 * handful of leaked slots don't break later tests.
 *
 * Memory cost: `struct lfs_mount` carries ~4 KB of embedded LittleFS
 * state (`lfs_t` + `lfs_config` + 256 B read/prog buffers + 16 B
 * lookahead + 4 file_handle slots × ~600 B + 4 dir_handle slots).
 * Six extra mount slots ≈ ~30 KB extra BSS, negligible vs the 1 GB
 * QEMU test build / 4 GB Pi 5. */
#define LFS_MAX_MOUNTS 8

/*
 * File handle state
 */
struct file_handle {
    bool in_use;
    uint32_t generation;
    lfs_file_t file;
    uint8_t cache[LFS_SLM_CACHE_SIZE];      /* Per-file cache buffer */
    struct lfs_file_config cfg;
};

/*
 * Directory handle state
 */
struct dir_handle {
    bool in_use;
    uint32_t generation;
    lfs_dir_t dir;
};

/*
 * Mount context - contains all LittleFS state for one mounted filesystem
 */
struct lfs_mount {
    bool in_use;
    bool frozen;                         /* littlefs_sync(): no more changes */
    bool write_failed;                   /* note_file_error() since the last sync */
    struct blkdev *dev;                  /* Underlying block device */

    /* LittleFS core state */
    lfs_t lfs;
    struct lfs_config config;

    /* Static buffers (LFS_NO_MALLOC) */
    uint8_t read_buffer[LFS_SLM_CACHE_SIZE];
    uint8_t prog_buffer[LFS_SLM_CACHE_SIZE];
    uint8_t lookahead_buffer[LFS_SLM_LOOKAHEAD_SIZE];

    /* File/directory handles */
    struct file_handle files[LFS_SLM_MAX_FILES];
    struct dir_handle dirs[LFS_SLM_MAX_DIRS];

    /* Synchronization */
    pi_mutex_t lock;
    bool closed;                         /* unmounted; under lock */
    uint64_t locked_at;                  /* timer count, for max_hold */
    uint64_t max_hold;                   /* longest single operation */
};

/* Every operation holds the lock from start to end, the card I/O included.
 * Interrupts stay on and other callers sleep (#1594). max_hold keeps the
 * longest operation, so that it can be read on a board. */
static void mnt_unlock(struct lfs_mount *mnt)
{
    const uint64_t held = timer_get_count() - mnt->locked_at;
    if (held > mnt->max_hold) {
        mnt->max_hold = held;
    }
    fs_unlock(&mnt->lock);
}

/* False, without the lock, when the mount went away during the wait. */
static bool mnt_lock(struct lfs_mount *mnt)
{
    fs_lock(&mnt->lock);
    mnt->locked_at = timer_get_count();
    if (mnt->closed) {
        fs_unlock(&mnt->lock);
        return false;
    }
    return true;
}

/* As mnt_lock(), for at most wait_ms: 0 with the lock held, or an error. */
static int mnt_lock_timeout(struct lfs_mount *mnt, uint32_t wait_ms)
{
    if (!fs_lock_timeout(&mnt->lock, wait_ms)) {
        return LITTLEFS_ERR_BUSY;
    }
    mnt->locked_at = timer_get_count();
    if (mnt->closed) {
        fs_unlock(&mnt->lock);
        return LFS_ERR_INVAL;
    }
    return LFS_ERR_OK;
}

/* Static mount pool */
static struct lfs_mount mounts[LFS_MAX_MOUNTS];
static spinlock_t mounts_lock;
static bool initialized = false;

/* ---- Memory helpers (no libc) ---- */

static void lfs_memset(void *dst, int val, size_t n)
{
    uint8_t *d = dst;
    while (n--) {
        *d++ = (uint8_t)val;
    }
}

static void lfs_strcpy(char *dst, const char *src, size_t max)
{
    /* Guard against max == 0: `max - 1` would underflow to SIZE_MAX
     * and the loop would run for 4 GB iterations writing past the
     * (zero-byte) buffer. Today every caller passes
     * `sizeof(info->name)` which is non-zero, but the bug is latent. */
    if (max == 0) {
        return;
    }
    size_t i = 0;
    while (i < max - 1 && src[i]) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}

/* ---- LittleFS <-> Block Device Bridge ---- */

/*
 * Read callback for LittleFS
 */
static int lfs_blkdev_read(const struct lfs_config *c, lfs_block_t block,
                           lfs_off_t off, void *buffer, lfs_size_t size)
{
    struct lfs_mount *mnt = c->context;
    struct blkdev *dev = mnt->dev;

    int err = dev->ops->read(dev, block, off, buffer, size);
    if (err != BLKDEV_OK) {
        return LFS_ERR_IO;
    }
    return LFS_ERR_OK;
}

/*
 * Program (write) callback for LittleFS
 */
static int lfs_blkdev_prog(const struct lfs_config *c, lfs_block_t block,
                           lfs_off_t off, const void *buffer, lfs_size_t size)
{
    struct lfs_mount *mnt = c->context;
    struct blkdev *dev = mnt->dev;

    int err = dev->ops->prog(dev, block, off, buffer, size);
    if (err != BLKDEV_OK) {
        return LFS_ERR_IO;
    }
    return LFS_ERR_OK;
}

/*
 * Erase callback for LittleFS
 */
static int lfs_blkdev_erase(const struct lfs_config *c, lfs_block_t block)
{
    struct lfs_mount *mnt = c->context;
    struct blkdev *dev = mnt->dev;

    int err = dev->ops->erase(dev, block);
    if (err != BLKDEV_OK) {
        return LFS_ERR_IO;
    }
    return LFS_ERR_OK;
}

/*
 * Sync callback for LittleFS
 */
static int lfs_blkdev_sync(const struct lfs_config *c)
{
    struct lfs_mount *mnt = c->context;
    struct blkdev *dev = mnt->dev;

    int err = dev->ops->sync(dev);
    if (err != BLKDEV_OK) {
        return LFS_ERR_IO;
    }
    return LFS_ERR_OK;
}

/* ---- Mount Context Management ---- */

static struct lfs_mount *alloc_mount(void)
{
    irq_flags_t flags = spin_lock_irqsave(&mounts_lock);

    for (int i = 0; i < LFS_MAX_MOUNTS; i++) {
        /* Tasks that waited for an unmounted slot may still be on their way
         * through its lock. */
        if (!mounts[i].in_use && !mounts[i].lock.locked) {
            lfs_memset(&mounts[i], 0, sizeof(struct lfs_mount));
            mounts[i].in_use = true;
            pi_mutex_init(&mounts[i].lock);
            spin_unlock_irqrestore(&mounts_lock, flags);
            return &mounts[i];
        }
    }

    spin_unlock_irqrestore(&mounts_lock, flags);
    return NULL;
}

static void free_mount(struct lfs_mount *mnt)
{
    if (!mnt) return;

    irq_flags_t flags = spin_lock_irqsave(&mounts_lock);
    mnt->in_use = false;
    spin_unlock_irqrestore(&mounts_lock, flags);
}

/* ---- Handle Management ---- */

/* Encode/decode a handle as (index | generation << 16). The caller
 * sees a plain int; the generation component guards against stale
 * references after a close + reopen cycle that reuses the same pool
 * slot. Only 15 bits of the generation go in: bit 31 would make the
 * handle negative, which callers read as an error (#1707). A stale
 * handle matches again only after exactly 32768 reuses of its slot,
 * or a multiple of that. */
#define HANDLE_GEN_MASK 0x7FFFu

static int encode_file_handle(int idx, uint32_t gen)
{
    return (int)((gen & HANDLE_GEN_MASK) << 16 | (idx & 0xFFFF));
}

static int decode_file_index(int handle) { return handle & 0xFFFF; }
static uint32_t decode_file_gen(int handle) { return ((uint32_t)handle >> 16) & 0xFFFF; }

static int validate_file_handle(struct lfs_mount *mnt, int handle)
{
    int idx = decode_file_index(handle);
    if (idx < 0 || idx >= LFS_SLM_MAX_FILES) return -1;
    if (!mnt->files[idx].in_use) return -1;
    if ((mnt->files[idx].generation & HANDLE_GEN_MASK) != decode_file_gen(handle)) return -1;
    return idx;
}

static int encode_dir_handle(int idx, uint32_t gen)
{
    return (int)((gen & HANDLE_GEN_MASK) << 16 | (idx & 0xFFFF));
}

static int decode_dir_index(int handle) { return handle & 0xFFFF; }
static uint32_t decode_dir_gen(int handle) { return ((uint32_t)handle >> 16) & 0xFFFF; }

static int validate_dir_handle(struct lfs_mount *mnt, int handle)
{
    int idx = decode_dir_index(handle);
    if (idx < 0 || idx >= LFS_SLM_MAX_DIRS) return -1;
    if (!mnt->dirs[idx].in_use) return -1;
    if ((mnt->dirs[idx].generation & HANDLE_GEN_MASK) != decode_dir_gen(handle)) return -1;
    return idx;
}

static int alloc_file_handle(struct lfs_mount *mnt)
{
    for (int i = 0; i < LFS_SLM_MAX_FILES; i++) {
        if (!mnt->files[i].in_use) {
            uint32_t gen = mnt->files[i].generation;
            lfs_memset(&mnt->files[i], 0, sizeof(struct file_handle));
            mnt->files[i].generation = gen;
            mnt->files[i].in_use = true;
            mnt->files[i].cfg.buffer = mnt->files[i].cache;
            return encode_file_handle(i, gen);
        }
    }
    return LFS_ERR_NOMEM;
}

static void free_file_handle(struct lfs_mount *mnt, int handle)
{
    int idx = decode_file_index(handle);
    if (idx >= 0 && idx < LFS_SLM_MAX_FILES) {
        mnt->files[idx].in_use = false;
        mnt->files[idx].generation++;
    }
}

static int alloc_dir_handle(struct lfs_mount *mnt)
{
    for (int i = 0; i < LFS_SLM_MAX_DIRS; i++) {
        if (!mnt->dirs[i].in_use) {
            uint32_t gen = mnt->dirs[i].generation;
            lfs_memset(&mnt->dirs[i], 0, sizeof(struct dir_handle));
            mnt->dirs[i].generation = gen;
            mnt->dirs[i].in_use = true;
            return encode_dir_handle(i, gen);
        }
    }
    return LFS_ERR_NOMEM;
}

static void free_dir_handle(struct lfs_mount *mnt, int handle)
{
    int idx = decode_dir_index(handle);
    if (idx >= 0 && idx < LFS_SLM_MAX_DIRS) {
        mnt->dirs[idx].in_use = false;
        mnt->dirs[idx].generation++;
    }
}

/* ---- Public API ---- */

void littlefs_init(void)
{
    if (initialized) return;

    spin_init(&mounts_lock);
    lfs_memset(mounts, 0, sizeof(mounts));
    initialized = true;

    INFO("LittleFS subsystem initialized");
}

struct lfs_mount *littlefs_mount_err(struct blkdev *dev, bool format,
                                     int *err_out)
{
    *err_out = LFS_ERR_INVAL;
    if (!dev) {
        ERROR("littlefs_mount: NULL device");
        return NULL;
    }

    struct lfs_mount *mnt = alloc_mount();
    if (!mnt) {
        ERROR("littlefs_mount: no free mount slots");
        *err_out = LFS_ERR_NOMEM;
        return NULL;
    }

    mnt->dev = dev;

    /* Configure LittleFS */
    lfs_memset(&mnt->config, 0, sizeof(mnt->config));
    mnt->config.context = mnt;
    mnt->config.read = lfs_blkdev_read;
    mnt->config.prog = lfs_blkdev_prog;
    mnt->config.erase = lfs_blkdev_erase;
    mnt->config.sync = lfs_blkdev_sync;

    /* Device geometry */
    mnt->config.read_size = dev->read_size;
    mnt->config.prog_size = dev->prog_size;
    mnt->config.block_size = dev->block_size;
    mnt->config.block_count = dev->block_count;
    mnt->config.block_cycles = LFS_SLM_BLOCK_CYCLES;
    mnt->config.cache_size = LFS_SLM_CACHE_SIZE;
    mnt->config.lookahead_size = LFS_SLM_LOOKAHEAD_SIZE;

    /* Static buffers (no malloc) */
    mnt->config.read_buffer = mnt->read_buffer;
    mnt->config.prog_buffer = mnt->prog_buffer;
    mnt->config.lookahead_buffer = mnt->lookahead_buffer;

    /* Format if requested */
    if (format) {
        int err = lfs_format(&mnt->lfs, &mnt->config);
        if (err < 0) {
            ERROR("littlefs_mount: format failed (%d)", err);
            free_mount(mnt);
            *err_out = err;
            return NULL;
        }
        INFO("Formatted LittleFS on '%s'", dev->name);
    }

    /* Mount the filesystem */
    int err = lfs_mount(&mnt->lfs, &mnt->config);
    if (err < 0) {
        ERROR("littlefs_mount: mount failed (%d)", err);
        free_mount(mnt);
        *err_out = err;
        return NULL;
    }
    *err_out = LFS_ERR_OK;

    INFO("Mounted LittleFS on '%s' (%u blocks x %u bytes)",
         dev->name, dev->block_count, dev->block_size);

    return mnt;
}

struct lfs_mount *littlefs_mount(struct blkdev *dev, bool format)
{
    int err;
    return littlefs_mount_err(dev, format, &err);
}

struct blkdev *littlefs_mount_device(const struct lfs_mount *mnt)
{
    return (mnt != NULL) ? mnt->dev : NULL;
}

static int unmount_locked(struct lfs_mount *mnt);

int littlefs_unmount(struct lfs_mount *mnt)
{
    if (!mnt || !mnt->in_use || !mnt_lock(mnt)) {
        return LFS_ERR_INVAL;
    }
    return unmount_locked(mnt);
}

int littlefs_unmount_timeout(struct lfs_mount *mnt, uint32_t wait_ms)
{
    if (!mnt || !mnt->in_use) {
        return LFS_ERR_INVAL;
    }
    int rc = mnt_lock_timeout(mnt, wait_ms);
    return rc < 0 ? rc : unmount_locked(mnt);
}

/* Releases the lock. */
static int unmount_locked(struct lfs_mount *mnt)
{
    /* Close any open files */
    for (int i = 0; i < LFS_SLM_MAX_FILES; i++) {
        if (mnt->files[i].in_use) {
            lfs_file_close(&mnt->lfs, &mnt->files[i].file);
            mnt->files[i].in_use = false;
        }
    }

    /* Close any open directories */
    for (int i = 0; i < LFS_SLM_MAX_DIRS; i++) {
        if (mnt->dirs[i].in_use) {
            lfs_dir_close(&mnt->lfs, &mnt->dirs[i].dir);
            mnt->dirs[i].in_use = false;
        }
    }

    int err = lfs_unmount(&mnt->lfs);
    mnt->closed = (err == 0);

    mnt_unlock(mnt);

    if (err == 0) {
        INFO("Unmounted LittleFS from '%s'", mnt->dev->name);
        free_mount(mnt);
    }

    return err;
}

int littlefs_format(struct blkdev *dev)
{
    if (!dev) {
        return LFS_ERR_INVAL;
    }

    /* Create temporary config for formatting */
    struct lfs_config config;
    lfs_t lfs;

    /* Static buffers for format operation.
     *
     * INVARIANT: littlefs_format MUST be called single-threaded. The
     * static buffers are file-scope storage shared across every
     * invocation, so concurrent callers (or a call against a
     * different device while another mount is running) would race
     * on these buffers and corrupt either format. Today every caller
     * runs from boot media bring-up on CPU 0 before secondaries are
     * online, which satisfies the invariant. If a future hot-format
     * path is added (e.g. from a shell command, or a runtime device
     * insert), promote these to per-call stack/heap allocations or
     * gate the entire function with a single-caller spinlock. */
    static uint8_t read_buf[LFS_SLM_CACHE_SIZE];
    static uint8_t prog_buf[LFS_SLM_CACHE_SIZE];
    static uint8_t lookahead_buf[LFS_SLM_LOOKAHEAD_SIZE];

    /* We need a temporary mount context for the callbacks */
    struct lfs_mount temp_mnt;
    lfs_memset(&temp_mnt, 0, sizeof(temp_mnt));
    temp_mnt.dev = dev;

    lfs_memset(&config, 0, sizeof(config));
    config.context = &temp_mnt;
    config.read = lfs_blkdev_read;
    config.prog = lfs_blkdev_prog;
    config.erase = lfs_blkdev_erase;
    config.sync = lfs_blkdev_sync;

    config.read_size = dev->read_size;
    config.prog_size = dev->prog_size;
    config.block_size = dev->block_size;
    config.block_count = dev->block_count;
    config.block_cycles = LFS_SLM_BLOCK_CYCLES;
    config.cache_size = LFS_SLM_CACHE_SIZE;
    config.lookahead_size = LFS_SLM_LOOKAHEAD_SIZE;

    config.read_buffer = read_buf;
    config.prog_buffer = prog_buf;
    config.lookahead_buffer = lookahead_buf;

    return lfs_format(&lfs, &config);
}

int littlefs_stat(struct lfs_mount *mnt,
                  uint32_t *total_blocks,
                  uint32_t *used_blocks)
{
    if (!mnt || !mnt->in_use) {
        return LFS_ERR_INVAL;
    }

    if (!mnt_lock(mnt)) {
        return LFS_ERR_INVAL;
    }

    if (total_blocks) {
        *total_blocks = mnt->dev->block_count;
    }

    int used = 0;
    if (used_blocks) {
        used = lfs_fs_size(&mnt->lfs);
        if (used < 0) {
            mnt_unlock(mnt);
            return used;
        }
        *used_blocks = (uint32_t)used;
    }

    mnt_unlock(mnt);
    return LFS_ERR_OK;
}

int littlefs_sync(struct lfs_mount *mnt, bool freeze, uint32_t wait_ms)
{
    if (!mnt || !mnt->in_use) {
        return LFS_ERR_INVAL;
    }

    int rc = mnt_lock_timeout(mnt, wait_ms);
    if (rc < 0) {
        return rc;
    }
    int first = mnt->write_failed ? LFS_ERR_IO : LFS_ERR_OK;
    mnt->write_failed = false;
    for (int i = 0; i < LFS_SLM_MAX_FILES; i++) {
        lfs_file_t *file = &mnt->files[i].file;
        if (!mnt->files[i].in_use || !(file->flags & LFS_O_WRONLY)) {
            continue;
        }
        /* lfs_file_sync() returns 0 for a file that already failed. */
        int err = (file->flags & LFS_F_ERRED) ? LFS_ERR_IO
                                              : lfs_file_sync(&mnt->lfs, file);
        if (err < 0 && first == LFS_ERR_OK) {
            first = err;
        }
    }
    if (mnt->dev->ops->sync(mnt->dev) != BLKDEV_OK && first == LFS_ERR_OK) {
        first = LFS_ERR_IO;
    }
    if (freeze && first == LFS_ERR_OK) {
        mnt->frozen = true;
    }
    mnt_unlock(mnt);
    return first;
}

#if defined(ENABLE_BOOT_TESTS)
void littlefs_hold_for_test(struct lfs_mount *mnt, bool hold)
{
    if (hold) {
        (void)mnt_lock(mnt);
    } else {
        mnt_unlock(mnt);
    }
}

void littlefs_set_generation_for_test(struct lfs_mount *mnt, uint32_t generation)
{
    for (int i = 0; i < LFS_SLM_MAX_FILES; i++) {
        mnt->files[i].generation = generation;
    }
    for (int i = 0; i < LFS_SLM_MAX_DIRS; i++) {
        mnt->dirs[i].generation = generation;
    }
}
#endif

void littlefs_thaw(struct lfs_mount *mnt)
{
    /* No lock: it has to work while another operation hangs. */
    if (mnt) {
        __atomic_store_n(&mnt->frozen, false, __ATOMIC_RELEASE);
    }
}

/* ---- File Operations ---- */

int littlefs_file_open(struct lfs_mount *mnt, const char *path, int flags)
{
    int handle;
    return littlefs_file_open_recorded(mnt, path, flags, &handle);
}

int littlefs_file_open_recorded(struct lfs_mount *mnt, const char *path, int flags,
                                int *record)
{
    if (!mnt || !mnt->in_use || !path) {
        return LFS_ERR_INVAL;
    }

    if (!mnt_lock(mnt)) {
        return LFS_ERR_INVAL;
    }

    int handle = (mnt->frozen && (flags & LFS_O_WRONLY)) ? LITTLEFS_ERR_FROZEN
                                                         : alloc_file_handle(mnt);
    if (handle < 0) {
        mnt_unlock(mnt);
        return handle;
    }
    int idx = decode_file_index(handle);

    /* Use opencfg with static buffer (required for LFS_NO_MALLOC) */
    int err = lfs_file_opencfg(&mnt->lfs, &mnt->files[idx].file,
                                path, flags, &mnt->files[idx].cfg);
    if (err < 0) {
        free_file_handle(mnt, handle);
        mnt_unlock(mnt);
        return err;
    }

    *record = handle;       /* a kill is refused until the unlock */
    mnt_unlock(mnt);
    return handle;
}

/* Remember for the next littlefs_sync() that an operation on a file open for
 * writing failed. LittleFS itself forgets: closing such a file returns 0, and a
 * later write that works clears its error flag. Reads and seeks count because
 * they write cached data out first. Passes `result` on. */
static int note_file_error(struct lfs_mount *mnt, int idx, int result)
{
    if (result < 0 && result != LFS_ERR_INVAL && result != LITTLEFS_ERR_FROZEN &&
        (mnt->files[idx].file.flags & LFS_O_WRONLY)) {
        mnt->write_failed = true;
    }
    return result;
}

int littlefs_file_close(struct lfs_mount *mnt, int handle)
{
    if (!mnt || !mnt->in_use) return LFS_ERR_INVAL;
    if (!mnt_lock(mnt)) {
        return LFS_ERR_INVAL;
    }
    int idx = validate_file_handle(mnt, handle);
    if (idx < 0) {
        mnt_unlock(mnt);
        return LFS_ERR_BADF;
    }
    int err = note_file_error(mnt, idx, lfs_file_close(&mnt->lfs, &mnt->files[idx].file));
    free_file_handle(mnt, handle);
    mnt_unlock(mnt);
    return err;
}

/* Macro that validates a file handle, acquires the lock, and sets
 * `idx` to the decoded pool index. Jumps to a local `badf:` label on
 * validation failure. Used by every littlefs_file_* accessor below. */
#define VALIDATE_FILE(mnt, handle, idx)                    \
    if (!mnt || !mnt->in_use) return LFS_ERR_INVAL;       \
    if (!mnt_lock(mnt)) return LFS_ERR_INVAL;             \
    idx = validate_file_handle(mnt, handle);               \
    if (idx < 0) {                                         \
        mnt_unlock(mnt);                                   \
        return LFS_ERR_BADF;                               \
    }

int littlefs_file_read(struct lfs_mount *mnt, int handle,
                       void *buffer, size_t size)
{
    int idx;
    VALIDATE_FILE(mnt, handle, idx);
    int result = lfs_file_read(&mnt->lfs, &mnt->files[idx].file,
                                buffer, (lfs_size_t)size);
    note_file_error(mnt, idx, result);
    mnt_unlock(mnt);
    return result;
}

int littlefs_file_write(struct lfs_mount *mnt, int handle,
                        const void *buffer, size_t size)
{
    int idx;
    VALIDATE_FILE(mnt, handle, idx);
    int result = mnt->frozen ? LITTLEFS_ERR_FROZEN
                             : lfs_file_write(&mnt->lfs, &mnt->files[idx].file,
                                              buffer, (lfs_size_t)size);
    note_file_error(mnt, idx, result);
    mnt_unlock(mnt);
    return result;
}

int littlefs_file_seek(struct lfs_mount *mnt, int handle,
                       int32_t offset, int whence)
{
    int idx;
    VALIDATE_FILE(mnt, handle, idx);
    int result = lfs_file_seek(&mnt->lfs, &mnt->files[idx].file,
                                offset, whence);
    note_file_error(mnt, idx, result);
    mnt_unlock(mnt);
    return result;
}

int littlefs_file_size(struct lfs_mount *mnt, int handle)
{
    int idx;
    VALIDATE_FILE(mnt, handle, idx);
    int result = lfs_file_size(&mnt->lfs, &mnt->files[idx].file);
    mnt_unlock(mnt);
    return result;
}

int littlefs_file_sync(struct lfs_mount *mnt, int handle)
{
    int idx;
    VALIDATE_FILE(mnt, handle, idx);
    int result = note_file_error(mnt, idx,
                                 lfs_file_sync(&mnt->lfs, &mnt->files[idx].file));
    mnt_unlock(mnt);
    return result;
}

int littlefs_file_truncate(struct lfs_mount *mnt, int handle, uint32_t size)
{
    int idx;
    VALIDATE_FILE(mnt, handle, idx);
    int result = mnt->frozen ? LITTLEFS_ERR_FROZEN
               : lfs_file_truncate(&mnt->lfs, &mnt->files[idx].file, size);
    note_file_error(mnt, idx, result);
    mnt_unlock(mnt);
    return result;
}

#undef VALIDATE_FILE

static bool file_holds(struct lfs_mount *mnt, const char *path,
                       const uint8_t *data, size_t size)
{
    uint8_t chunk[256];
    size_t done = 0;
    int f = littlefs_file_open(mnt, path, LFS_O_RDONLY);

    if (f < 0) {
        return false;
    }
    bool same = littlefs_file_size(mnt, f) == (int)size;
    while (same && done < size) {
        size_t want = size - done < sizeof(chunk) ? size - done : sizeof(chunk);
        same = littlefs_file_read(mnt, f, chunk, want) == (int)want &&
               memcmp(chunk, data + done, want) == 0;
        done += want;
    }
    (void)littlefs_file_close(mnt, f);
    return same;
}

int littlefs_put_file(struct lfs_mount *mnt, const char *path,
                      const void *data, size_t size)
{
    if (file_holds(mnt, path, data, size)) {
        return 0;
    }
    int f = littlefs_file_open(mnt, path,
                               LFS_O_WRONLY | LFS_O_CREAT | LFS_O_TRUNC);
    if (f < 0) {
        return f;
    }
    int wrote = littlefs_file_write(mnt, f, data, size);
    int closed = littlefs_file_close(mnt, f);
    if (wrote < 0) {
        return wrote;
    }
    if ((size_t)wrote != size) {
        return LFS_ERR_NOSPC;
    }
    return closed;
}

/* ---- Directory Operations ---- */

int littlefs_dir_open(struct lfs_mount *mnt, const char *path)
{
    if (!mnt || !mnt->in_use) {
        return LFS_ERR_INVAL;
    }

    /* Empty path or "/" means root */
    const char *dir_path = (path && path[0]) ? path : "/";

    if (!mnt_lock(mnt)) {
        return LFS_ERR_INVAL;
    }

    int handle = alloc_dir_handle(mnt);
    if (handle < 0) {
        mnt_unlock(mnt);
        return handle;
    }

    int didx = decode_dir_index(handle);
    int err = lfs_dir_open(&mnt->lfs, &mnt->dirs[didx].dir, dir_path);
    if (err < 0) {
        free_dir_handle(mnt, handle);
        mnt_unlock(mnt);
        return err;
    }

    mnt_unlock(mnt);
    return handle;
}

int littlefs_dir_close(struct lfs_mount *mnt, int handle)
{
    if (!mnt || !mnt->in_use) return LFS_ERR_INVAL;
    if (!mnt_lock(mnt)) {
        return LFS_ERR_INVAL;
    }
    int idx = validate_dir_handle(mnt, handle);
    if (idx < 0) {
        mnt_unlock(mnt);
        return LFS_ERR_BADF;
    }
    int err = lfs_dir_close(&mnt->lfs, &mnt->dirs[idx].dir);
    free_dir_handle(mnt, handle);
    mnt_unlock(mnt);
    return err;
}

int littlefs_dir_read(struct lfs_mount *mnt, int handle,
                      struct lfs_entry_info *info)
{
    if (!mnt || !mnt->in_use || !info) return LFS_ERR_INVAL;
    if (!mnt_lock(mnt)) {
        return LFS_ERR_INVAL;
    }
    int idx = validate_dir_handle(mnt, handle);
    if (idx < 0) {
        mnt_unlock(mnt);
        return LFS_ERR_BADF;
    }

    struct lfs_info lfs_info;
    int result = lfs_dir_read(&mnt->lfs, &mnt->dirs[idx].dir, &lfs_info);

    if (result > 0) {
        info->type = lfs_info.type;
        info->size = lfs_info.size;
        lfs_strcpy(info->name, lfs_info.name, sizeof(info->name));
    }

    mnt_unlock(mnt);
    return result;
}

int littlefs_mkdir(struct lfs_mount *mnt, const char *path)
{
    if (!mnt || !mnt->in_use || !path) {
        return LFS_ERR_INVAL;
    }

    if (!mnt_lock(mnt)) {
        return LFS_ERR_INVAL;
    }
    int err = mnt->frozen ? LITTLEFS_ERR_FROZEN
            : lfs_mkdir(&mnt->lfs, path);
    mnt_unlock(mnt);

    return err;
}

int littlefs_remove(struct lfs_mount *mnt, const char *path)
{
    if (!mnt || !mnt->in_use || !path) {
        return LFS_ERR_INVAL;
    }

    if (!mnt_lock(mnt)) {
        return LFS_ERR_INVAL;
    }
    int err = mnt->frozen ? LITTLEFS_ERR_FROZEN
            : lfs_remove(&mnt->lfs, path);
    mnt_unlock(mnt);

    return err;
}

int littlefs_stat_path(struct lfs_mount *mnt, const char *path,
                       struct lfs_entry_info *info)
{
    if (!mnt || !mnt->in_use || !path || !info) {
        return LFS_ERR_INVAL;
    }

    if (!mnt_lock(mnt)) {
        return LFS_ERR_INVAL;
    }

    struct lfs_info lfs_info;
    int err = lfs_stat(&mnt->lfs, path, &lfs_info);

    if (err == 0) {
        info->type = lfs_info.type;
        info->size = lfs_info.size;
        lfs_strcpy(info->name, lfs_info.name, sizeof(info->name));
    }

    mnt_unlock(mnt);
    return err;
}

/* The next name in path that lfs_dir_find() would look up, with its length in
 * *len: 0 at the end. It must skip what lfs_dir_find() skips: slashes, ".",
 * and a name that a later ".." cancels. */
static const char *path_next_name(const char *path, size_t *len)
{
    for (;;) {
        path += strspn(path, "/");
        *len = strcspn(path, "/");
        if ((*len == 1 && path[0] == '.') ||
            (*len == 2 && path[0] == '.' && path[1] == '.')) {
            path += *len;
            continue;
        }

        const char *rest = path + *len;
        int depth = 1;
        while (depth > 0) {
            rest += strspn(rest, "/");
            const size_t n = strcspn(rest, "/");
            if (n == 0) {
                return path;
            }
            depth += (n == 2 && rest[0] == '.' && rest[1] == '.') ? -1 : 1;
            rest += n;
        }
        path = rest;
    }
}

/* True when path names something below dir, however the two are spelled.
 * LittleFS has no links, so the names decide it. */
static bool path_is_below(const char *path, const char *dir)
{
    for (;;) {
        size_t path_len;
        size_t dir_len;
        path = path_next_name(path, &path_len);
        dir = path_next_name(dir, &dir_len);
        if (dir_len == 0) {
            return path_len != 0;
        }
        if (path_len != dir_len || strncmp(path, dir, dir_len) != 0) {
            return false;
        }
        path += path_len;
        dir += dir_len;
    }
}

/* lfs_rename() does not check for a directory moved into itself: it returns 0
 * and the directory is no longer reachable from the root (#1690). */
static int rename_locked(struct lfs_mount *mnt,
                         const char *oldpath, const char *newpath)
{
    if (mnt->frozen) {
        return LITTLEFS_ERR_FROZEN;
    }
    if (path_is_below(newpath, oldpath)) {
        struct lfs_info info;
        const int err = lfs_stat(&mnt->lfs, oldpath, &info);
        if (err) {
            return err;
        }
        if (info.type == LFS_TYPE_DIR) {
            return LFS_ERR_INVAL;
        }
    }
    return lfs_rename(&mnt->lfs, oldpath, newpath);
}

int littlefs_rename(struct lfs_mount *mnt,
                    const char *oldpath, const char *newpath)
{
    if (!mnt || !mnt->in_use || !oldpath || !newpath) {
        return LFS_ERR_INVAL;
    }

    if (!mnt_lock(mnt)) {
        return LFS_ERR_INVAL;
    }
    int err = rename_locked(mnt, oldpath, newpath);
    mnt_unlock(mnt);

    return err;
}

/* ---- Utility Functions ---- */

lfs_t *littlefs_get_lfs(struct lfs_mount *mnt)
{
    return mnt ? &mnt->lfs : NULL;
}

struct blkdev *littlefs_get_blkdev(struct lfs_mount *mnt)
{
    return mnt ? mnt->dev : NULL;
}

uint32_t littlefs_max_op_us(struct lfs_mount *mnt)
{
    if (!mnt) {
        return 0;
    }
    if (!mnt_lock(mnt)) {
        return 0;
    }
    const uint64_t ticks = mnt->max_hold;
    mnt_unlock(mnt);
    return (uint32_t)(ticks * 1000000ULL / timer_get_frequency());
}
