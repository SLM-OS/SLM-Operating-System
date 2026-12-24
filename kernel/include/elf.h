/*
 * elf.h - ELF64 loader for SLM-OS
 *
 * ELF64 header check and the loader for ARM64 user-mode (EL0) programs.
 * Programs are not loaded into the kernel's address space.
 *
 * Usage: task_create_user_elf() (task.h), which calls elf_load_user().
 */

#ifndef ELF_H
#define ELF_H

#include <stdint.h>
#include <stddef.h>

/* ELF Magic Number */
#define ELF_MAGIC       0x464C457F  /* "\x7FELF" in little-endian */

/* ELF Class (32-bit vs 64-bit) */
#define ELFCLASS64      2

/* ELF Data Encoding */
#define ELFDATA2LSB     1           /* Little-endian */

/* ELF Type */
#define ET_EXEC         2           /* Executable file */
#define ET_DYN          3           /* Shared object (PIE) */

/* ELF Machine */
#define EM_AARCH64      183         /* ARM 64-bit */

/* Program Header Types */
#define PT_NULL         0           /* Unused entry */
#define PT_LOAD         1           /* Loadable segment */
#define PT_DYNAMIC      2           /* Dynamic linking info */
#define PT_INTERP       3           /* Interpreter path */
#define PT_NOTE         4           /* Auxiliary info */
#define PT_PHDR         6           /* Program header table */

/* Program Header Flags */
#define PF_X            0x1         /* Execute */
#define PF_W            0x2         /* Write */
#define PF_R            0x4         /* Read */

/* ELF64 Header */
typedef struct {
    uint8_t     e_ident[16];    /* ELF identification */
    uint16_t    e_type;         /* Object file type */
    uint16_t    e_machine;      /* Machine type */
    uint32_t    e_version;      /* Object file version */
    uint64_t    e_entry;        /* Entry point address */
    uint64_t    e_phoff;        /* Program header offset */
    uint64_t    e_shoff;        /* Section header offset */
    uint32_t    e_flags;        /* Processor-specific flags */
    uint16_t    e_ehsize;       /* ELF header size */
    uint16_t    e_phentsize;    /* Program header entry size */
    uint16_t    e_phnum;        /* Number of program headers */
    uint16_t    e_shentsize;    /* Section header entry size */
    uint16_t    e_shnum;        /* Number of section headers */
    uint16_t    e_shstrndx;     /* Section name string table index */
} Elf64_Ehdr;

/* ELF64 Program Header */
typedef struct {
    uint32_t    p_type;         /* Segment type */
    uint32_t    p_flags;        /* Segment flags */
    uint64_t    p_offset;       /* File offset */
    uint64_t    p_vaddr;        /* Virtual address */
    uint64_t    p_paddr;        /* Physical address */
    uint64_t    p_filesz;       /* Size in file */
    uint64_t    p_memsz;        /* Size in memory */
    uint64_t    p_align;        /* Alignment */
} Elf64_Phdr;

/* Maximum number of loadable segments */
#define ELF_MAX_SEGMENTS    8

/* Error codes */
#define ELF_OK                  0
#define ELF_ERR_INVALID         (-1)   /* Not a valid ELF file */
#define ELF_ERR_ARCH            (-2)   /* Wrong architecture */
#define ELF_ERR_TYPE            (-3)   /* Not an executable */
#define ELF_ERR_NOMEM           (-4)   /* Out of memory */
#define ELF_ERR_SEGMENTS        (-5)   /* Too many segments */
#define ELF_ERR_TRUNCATED       (-6)   /* File truncated */

/*
 * Validate an ELF file without loading.
 *
 * @buffer: Pointer to ELF file in memory
 * @size:   Size of buffer
 *
 * Returns: ELF_OK if valid, error code otherwise.
 */
int elf_validate(const void *buffer, size_t size);

/*
 * Get a human-readable error message.
 *
 * @err: Error code from elf_validate() or elf_load_user()
 *
 * Returns: Static string describing the error.
 */
const char *elf_strerror(int err);

/*
 * Load a static ARM64 ELF into a per-task EL0 address space.
 *
 * For each PT_LOAD segment the loader allocates fresh physical pages
 * from PMM, copies p_filesz bytes, zero-fills the BSS tail up to
 * p_memsz, and maps each page into the user L1 at p_vaddr with
 * VMM_FLAG_USER + VMM_FLAG_PMM_OWNED + the R/W/X bits derived from
 * p_flags. Because every page is PMM_OWNED, vmm_destroy_user_l1 will
 * reclaim every leaf when the task is torn down — including any
 * partial install left behind by a failure mid-load. Callers are
 * expected to destroy the L1 themselves on a non-OK return.
 *
 * Per-segment validation (failure → ELF_ERR_INVALID):
 *   - p_vaddr must be page-aligned.
 *   - the entire segment ([p_vaddr, p_vaddr+p_memsz)) must lie below
 *     USER_ELF_STACK_PAGE_VA (so segments cannot collide with the
 *     stack the caller is about to map).
 *
 * @blob:      Pointer to the ELF image (typically a kernel-VA pointer
 *             into an .incbin'd blob).
 * @len:       Size of the ELF image.
 * @l1_pa:     Physical address of the per-task L1 to install into.
 * @entry_out: Receives the ELF's entry point (e_entry) on success.
 *
 * Returns ELF_OK on success or one of the existing ELF_ERR_* codes.
 */
int elf_load_user(const void *blob, size_t len,
                  uint64_t l1_pa, uint64_t *entry_out);

#endif /* ELF_H */
