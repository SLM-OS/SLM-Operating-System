/*
 * test_onnx_files.c - ONNX files the loader refuses, for the shell and Lua
 * tests (#1726)
 */

#include "test_onnx_files.h"
#include "../include/littlefs_slm.h"
#include "../include/uart.h"
#include "../include/vfs.h"

/* An initializer with only an `external_data` entry. */
static const uint8_t onnx_ext[] = { 0x3A, 0x06, 0x2A, 0x04, 0x6A, 0x02, 0x0A, 0x00 };

/* y = MatMul(x, w); w is INT64, [1, 1]. */
static const uint8_t onnx_int[] = {
    0x3A, 0x28,                                         /* graph */
    0x0A, 0x11, 0x0A, 0x01, 'x', 0x0A, 0x01, 'w',       /* node */
    0x12, 0x01, 'y', 0x22, 0x06, 'M', 'a', 't', 'M', 'u', 'l',
    0x2A, 0x13, 0x08, 0x01, 0x08, 0x01, 0x10, 0x07,     /* initializer w */
    0x42, 0x01, 'w', 0x4A, 0x08, 1, 0, 0, 0, 0, 0, 0, 0,
};

/* One FP16 initializer of 2^19 + 1 elements, 2 MB + 4 bytes as FP32. Its
 * 1048578 bytes of data are the zeros that follow. */
static const uint8_t onnx_big[] = {
    0x3A, 0x90, 0x80, 0x40, 0x2A, 0x8C, 0x80, 0x40,     /* graph, initializer */
    0x08, 0x81, 0x80, 0x20, 0x10, 0x0A,                 /* dims, type */
    0x4A, 0x82, 0x80, 0x40,                             /* raw_data */
};

const struct onnx_refused onnx_refused[ONNX_REFUSED_COUNT] = {
    { "ext", onnx_ext, sizeof(onnx_ext), 0, -2, -5,
      "its weights are in a separate file, which is not supported" },
    { "int", onnx_int, sizeof(onnx_int), 0, -1, -4,
      "integer weights in MatMul are not supported, only FP32/FP16" },
    { "big", onnx_big, sizeof(onnx_big), 1048578, -1, -4,
      "weights take 2.1 MB, the limit is 2 MB per model" },
};

static struct lfs_mount *refused_path(size_t i, char *path, size_t size, const char **subpath)
{
    uart_snprintf(path, size, "/mnt/files/%s.onnx", onnx_refused[i].name);
    return vfs_get_mount_ctx(path, subpath);
}

bool onnx_refused_write(void)
{
    static const uint8_t zeros[4096];

    for (size_t i = 0; i < ONNX_REFUSED_COUNT; i++) {
        char path[32];
        const char *subpath;
        struct lfs_mount *mnt = refused_path(i, path, sizeof(path), &subpath);
        if (!mnt) {
            return false;
        }
        int fd = littlefs_file_open(mnt, subpath, LFS_O_WRONLY | LFS_O_CREAT | LFS_O_TRUNC);
        if (fd < 0) {
            return false;
        }
        uint32_t len = onnx_refused[i].head_len;
        bool ok = littlefs_file_write(mnt, fd, onnx_refused[i].head, len) == (int)len;
        for (uint32_t left = onnx_refused[i].zeros; ok && left > 0; left -= len) {
            len = left < sizeof(zeros) ? left : sizeof(zeros);
            ok = littlefs_file_write(mnt, fd, zeros, len) == (int)len;
        }
        if (littlefs_file_close(mnt, fd) < 0 || !ok) {
            return false;
        }
    }
    return true;
}

void onnx_refused_remove(void)
{
    for (size_t i = 0; i < ONNX_REFUSED_COUNT; i++) {
        char path[32];
        const char *subpath;
        struct lfs_mount *mnt = refused_path(i, path, sizeof(path), &subpath);
        if (mnt) {
            littlefs_remove(mnt, subpath);
        }
    }
}
