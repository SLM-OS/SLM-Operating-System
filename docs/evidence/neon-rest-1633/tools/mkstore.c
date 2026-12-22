/*
 * mkstore.c - build a files.lfs that already holds files, on the host (#1633)
 *
 * The Pi 5 kernel keeps /mnt/files in 0:/slmstore/files.lfs, a LittleFS image
 * whose size may be any multiple of 4096. This program writes such an image
 * with the repo's own kernel/lib/littlefs and the kernel's geometry (kernel/
 * drivers/persistent_lfs_store.c, kernel/fs/littlefs_slm.c), then mounts it
 * again from the file and compares every byte with the source. See mkstore.sh.
 *
 * usage: mkstore <image> <megabytes> <source file>[:<name in the store>]...
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lfs.h"

#define BLOCK 4096u
#define CHUNK (1u << 20)

static uint8_t *image;

static int bd_read(const struct lfs_config *c, lfs_block_t b, lfs_off_t off, void *buf, lfs_size_t n)
{
    memcpy(buf, image + (size_t)b * c->block_size + off, n);
    return 0;
}

static int bd_prog(const struct lfs_config *c, lfs_block_t b, lfs_off_t off, const void *buf, lfs_size_t n)
{
    memcpy(image + (size_t)b * c->block_size + off, buf, n);
    return 0;
}

static int bd_erase(const struct lfs_config *c, lfs_block_t b)
{
    memset(image + (size_t)b * c->block_size, 0xFF, c->block_size);
    return 0;
}

static int bd_sync(const struct lfs_config *c)
{
    (void)c;
    return 0;
}

static void check(int err, const char *what)
{
    if (err < 0) {
        fprintf(stderr, "mkstore: %s: error %d\n", what, err);
        exit(1);
    }
}

static FILE *open_or_die(const char *path, const char *mode)
{
    FILE *f = fopen(path, mode);
    if (!f) {
        perror(path);
        exit(1);
    }
    return f;
}

int main(int argc, char **argv)
{
    static uint8_t a[CHUNK], b[CHUNK];
    if (argc < 4) {
        fprintf(stderr, "usage: mkstore <image> <megabytes> <source>[:<name>]...\n");
        return 2;
    }
    const size_t bytes = strtoul(argv[2], NULL, 10) << 20;
    image = malloc(bytes);
    if (bytes == 0 || !image) {
        fprintf(stderr, "mkstore: bad size\n");
        return 2;
    }
    memset(image, 0xFF, bytes);

    struct lfs_config cfg = {
        .read = bd_read, .prog = bd_prog, .erase = bd_erase, .sync = bd_sync,
        .read_size = 1, .prog_size = 512, .block_size = BLOCK,
        .block_count = (lfs_size_t)(bytes / BLOCK),
        .block_cycles = 500, .cache_size = 4096, .lookahead_size = 8192,
    };
    lfs_t lfs;
    lfs_file_t file;
    const char **names = calloc((size_t)argc, sizeof(*names));
    if (!names) {
        return 1;
    }
    check(lfs_format(&lfs, &cfg), "format");
    check(lfs_mount(&lfs, &cfg), "mount");
    for (int i = 3; i < argc; i++) {
        char *name = strchr(argv[i], ':');
        if (name) {
            *name++ = '\0';
        } else {
            name = strrchr(argv[i], '/') ? strrchr(argv[i], '/') + 1 : argv[i];
        }
        names[i] = name;
        FILE *src = open_or_die(argv[i], "rb");
        size_t n;
        check(lfs_file_open(&lfs, &file, name, LFS_O_WRONLY | LFS_O_CREAT | LFS_O_EXCL), name);
        while ((n = fread(a, 1, CHUNK, src)) > 0) {
            lfs_ssize_t w = lfs_file_write(&lfs, &file, a, (lfs_size_t)n);
            check(w, "write");
            if ((size_t)w != n) {
                fprintf(stderr, "mkstore: short write\n");
                return 1;
            }
        }
        check(lfs_file_close(&lfs, &file), "close");
        fclose(src);
    }
    check(lfs_unmount(&lfs), "unmount");

    FILE *out = open_or_die(argv[1], "wb");
    if (fwrite(image, 1, bytes, out) != bytes || fclose(out) != 0) {
        perror(argv[1]);
        return 1;
    }

    /* Read back from the file, not from the buffer that was written. */
    memset(image, 0, bytes);
    out = open_or_die(argv[1], "rb");
    if (fread(image, 1, bytes, out) != bytes) {
        perror(argv[1]);
        return 1;
    }
    fclose(out);
    check(lfs_mount(&lfs, &cfg), "second mount");
    for (int i = 3; i < argc; i++) {
        const char *name = names[i];
        FILE *src = open_or_die(argv[i], "rb");
        size_t n, total = 0;
        check(lfs_file_open(&lfs, &file, name, LFS_O_RDONLY), name);
        while ((n = fread(a, 1, CHUNK, src)) > 0) {
            if (lfs_file_read(&lfs, &file, b, (lfs_size_t)n) != (lfs_ssize_t)n || memcmp(a, b, n) != 0) {
                fprintf(stderr, "mkstore: %s differs near byte %zu\n", name, total);
                return 1;
            }
            total += n;
        }
        if (lfs_file_size(&lfs, &file) != (lfs_soff_t)total) {
            fprintf(stderr, "mkstore: %s has the wrong size\n", name);
            return 1;
        }
        check(lfs_file_close(&lfs, &file), "close");
        fclose(src);
        printf("%s: %zu bytes, read back identical\n", name, total);
    }
    printf("blocks used %d of %u\n", (int)lfs_fs_size(&lfs), (unsigned)cfg.block_count);
    return 0;
}
