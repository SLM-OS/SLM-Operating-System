#ifndef BLOB_AUTOLOAD_H
#define BLOB_AUTOLOAD_H

#include <stddef.h>
#include <stdint.h>
#include "vfs.h"

#define BLOB_AUTOLOAD_CONF_PATH "/mnt/files/blob_autoload.conf"
#define BLOB_AUTOLOAD_STORE_DIR "/mnt/files/autoload"

struct blob_autoload_info {
    char path[VFS_MAX_PATH];
    uint32_t size_bytes;
    uint32_t checksum;
    int present;
};

/* Results of set, clear and get besides 0, 1 and enum runtime_blob_file_result
 * (#1582). READ_FAILED: the config, or a blob it names, could not be read.
 * That is not "absent" (get returns 1 for that), and set and clear then leave
 * the config as it is. STORE_FAILED: set or clear could not write. */
#define BLOB_AUTOLOAD_READ_FAILED  (-20)
#define BLOB_AUTOLOAD_STORE_FAILED (-21)

/* Create the /mnt/files config if there is none. Writes nothing to the FAT
 * boot partition, where blob_autoload_set() creates what it needs. */
int blob_autoload_init_files(void);
void blob_boot_autoload(void);
int blob_autoload_get(const char *domain, const char *kind,
                      char *path_out, size_t path_out_cap);
int blob_autoload_info_get(const char *domain, const char *kind,
                           struct blob_autoload_info *out);
int blob_autoload_set(const char *domain, const char *kind, const char *path);
int blob_autoload_clear(const char *domain, const char *kind);
void blob_autoload_test_fail_next_write(void);
void blob_autoload_test_fail_next_fat_mount(void);

#endif /* BLOB_AUTOLOAD_H */
