/*
 * elf.c - ELF64 header check and error strings
 *
 * elf_user.c loads programs, into a user address space only.
 */

#include "elf.h"
#include <stddef.h>

/*
 * Validate ELF header.
 */
static int validate_header(const Elf64_Ehdr *ehdr, size_t size)
{
    /* Check minimum size for header */
    if (size < sizeof(Elf64_Ehdr)) {
        return ELF_ERR_TRUNCATED;
    }

    /* Check magic number */
    if (*(uint32_t *)ehdr->e_ident != ELF_MAGIC) {
        return ELF_ERR_INVALID;
    }

    /* Check 64-bit */
    if (ehdr->e_ident[4] != ELFCLASS64) {
        return ELF_ERR_INVALID;
    }

    /* Check little-endian */
    if (ehdr->e_ident[5] != ELFDATA2LSB) {
        return ELF_ERR_INVALID;
    }

    /* Check architecture matches current platform */
#if defined(PLATFORM_X86_64)
    if (ehdr->e_machine != 0x3E) {  /* EM_X86_64 = 62 */
        return ELF_ERR_ARCH;
    }
#else
    if (ehdr->e_machine != EM_AARCH64) {
        return ELF_ERR_ARCH;
    }
#endif

    /* Check executable type */
    if (ehdr->e_type != ET_EXEC && ehdr->e_type != ET_DYN) {
        return ELF_ERR_TYPE;
    }

    /* Check program header size */
    if (ehdr->e_phentsize != sizeof(Elf64_Phdr)) {
        return ELF_ERR_INVALID;
    }

    /* Check program headers are within file. Compute in 64-bit and guard
     * the addition against overflow — a crafted ehdr could otherwise wrap
     * and produce a small sum that passes a naive bounds check. */
    if (ehdr->e_phoff > size) {
        return ELF_ERR_TRUNCATED;
    }
    uint64_t phdr_bytes = (uint64_t)ehdr->e_phnum * sizeof(Elf64_Phdr);
    if (phdr_bytes > size - ehdr->e_phoff) {
        return ELF_ERR_TRUNCATED;
    }

    return ELF_OK;
}

int elf_validate(const void *buffer, size_t size)
{
    return validate_header(buffer, size);
}

const char *elf_strerror(int err)
{
    switch (err) {
    case ELF_OK:
        return "Success";
    case ELF_ERR_INVALID:
        return "Not a valid ELF file";
    case ELF_ERR_ARCH:
        return "Wrong architecture (expected ARM64)";
    case ELF_ERR_TYPE:
        return "Not an executable";
    case ELF_ERR_NOMEM:
        return "Out of memory";
    case ELF_ERR_SEGMENTS:
        return "Too many segments";
    case ELF_ERR_TRUNCATED:
        return "File truncated";
    default:
        return "Unknown error";
    }
}
