/*
 * test_onnx_files.h - ONNX files the loader refuses, for the shell and Lua
 * tests (#1726)
 */

#ifndef TEST_ONNX_FILES_H
#define TEST_ONNX_FILES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define ONNX_REFUSED_COUNT 3

struct onnx_refused {
    const char *name;       /* the file is /mnt/files/<name>.onnx */
    const uint8_t *head;
    uint32_t head_len;
    uint32_t zeros;         /* zero bytes after the head */
    int load_code;          /* rust_model_load() */
    int swap_code;          /* rust_model_swap() */
    const char *why;
};

extern const struct onnx_refused onnx_refused[ONNX_REFUSED_COUNT];

/* Write the files; false if one is not complete. */
bool onnx_refused_write(void);
void onnx_refused_remove(void);

#endif /* TEST_ONNX_FILES_H */
