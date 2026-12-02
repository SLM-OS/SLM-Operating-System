/*
 * test_boot_path.h - What the boot path promises the tests (#1231).
 *
 * Several tests assert state that depends on how SLM-OS was entered. A
 * kexec boot, QEMU -kernel and x86-64 have no SLM-OS-built GPU channel
 * and no /boot/models mount. A Jetson UEFI-direct boot brings the GPU up
 * from cold (ga10b_cold_run, #1088), attaches the operator library to
 * that channel (#1092), so slm_prog has a backend, and mounts
 * /boot/models when the EFI stub read models (ADR 0002). Tests branch on
 * these helpers and assert the matching behaviour on each path, instead
 * of assuming the kexec boot's state.
 */
#ifndef TEST_BOOT_PATH_H
#define TEST_BOOT_PATH_H

#include <stdbool.h>
#include "../include/boot_source.h"

/*
 * True when this boot should have the cold GPU channel with the operator
 * library attached: a UEFI-direct boot on Jetson. slm_prog_available()
 * must then be 1. On every other boot (kexec, QEMU, Pi 5, x86-64) it must
 * be 0. Only Jetson has the cold bring-up (slm_prog.c's jetson_backend()).
 *
 * The Jetson UEFI-direct suite therefore needs a test kernel with the
 * operator library's SASS (nvcc present, `make oplib-shaders`). Without
 * it the cold bring-up stops at MNIST, slm_prog_available() is 0 with
 * SLM_PROG_WHY_NO_SASS, and the tests that use this helper fail on
 * purpose: on that boot the cold channel is broken, not absent.
 */
static inline bool boot_expects_cold_channel(void)
{
#if defined(PLATFORM_JETSON_ORIN_NANO)
    return boot_source_is_uefi();
#else
    return false;
#endif
}

#endif /* TEST_BOOT_PATH_H */
