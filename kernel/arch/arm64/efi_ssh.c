/*
 * efi_ssh.c - Read the SSH host key and user file through UEFI (#1400).
 *
 * Jetson has no block driver at run time (ADR 0002), so this is how the
 * two files reach the kernel on a cold boot: the stub reads
 *
 *   \slmos\ssh\host_ed25519_key
 *   \slmos\ssh\passwd
 *
 * from the first volume that has a \slmos\ssh directory (NVMe volumes
 * first, as for models) and leaves the bytes in slmos_boot_ssh
 * (boot_ssh.h). It keeps a file only when the whole of it fits the bound
 * for its kind; it does not look inside. The kernel checks the envelope
 * and the content (boot_ssh_take(), host_key.c, passwd.c).
 *
 * Rules:
 *   - Nothing here can stop the boot. A file that cannot be read is
 *     recorded as BOOT_SSH_READ_ERROR, and the kernel refuses it.
 *   - The first volume with the directory decides. A second copy on
 *     another volume is never a fallback for a file the first one could
 *     not deliver: that would replace a damaged key with another key.
 *   - No page or pool allocation: the record is in the image's .data.
 *   - Runs after efi_models_load(), which connects the block devices.
 *
 * This code runs from wherever UEFI loaded the image, before the
 * relocation: no absolute addresses (no static tables of pointers), and
 * nothing in .bss survives. Own file, so the model and RNG stub code are
 * not touched.
 */

#include "efi.h"
#include "boot_ssh.h"
#include <stddef.h>

#define EFI_SSH_VOLUMES_MAX     32

static void efi_ssh_print_dec(efi_system_table_t *st, uint64_t v)
{
    efi_char16_t buf[21];
    int i = 20;
    buf[i] = 0;
    do {
        buf[--i] = (efi_char16_t)('0' + v % 10);
        v /= 10;
    } while (v != 0);
    efi_print(st, &buf[i]);
}

static void efi_ssh_print_hex(efi_system_table_t *st, uint64_t v)
{
    efi_char16_t buf[19];
    buf[0] = '0';
    buf[1] = 'x';
    for (int i = 0; i < 16; i++) {
        unsigned nibble = (v >> (60 - 4 * i)) & 0xF;
        buf[2 + i] = (efi_char16_t)(nibble < 10 ? '0' + nibble : 'A' + nibble - 10);
    }
    buf[18] = 0;
    efi_print(st, buf);
}

/* Volatile stores: the optimiser cannot drop them. */
static void efi_ssh_zero(uint8_t *p, uint64_t n)
{
    volatile uint8_t *v = p;
    for (uint64_t i = 0; i < n; i++) {
        v[i] = 0;
    }
}

static void efi_ssh_set(struct boot_ssh_file *f, uint32_t status, uint32_t len,
                        efi_status_t efi_status)
{
    f->status = status;
    f->len = len;
    f->efi_status = efi_status;
    f->verdict = 0;
    f->pad = 0;
}

/*
 * Read one file of at most `max` bytes into `data`, which holds max + 1.
 * `what` names it on the console. The outcome goes in `f`.
 */
static void efi_ssh_read_file(efi_system_table_t *st, efi_file_protocol_t *dir,
                              const uint16_t *name, const efi_char16_t *what,
                              struct boot_ssh_file *f, uint8_t *data,
                              uint32_t max)
{
    efi_file_protocol_t *h = NULL;
    efi_status_t status = dir->open(dir, &h, name, EFI_FILE_MODE_READ, 0);

    efi_print(st, u"[slmos] ssh ");
    efi_print(st, what);
    if (status == EFI_NOT_FOUND) {
        efi_ssh_set(f, BOOT_SSH_ABSENT, 0, status);
        efi_print(st, u": not on the boot partition\r\n");
        return;
    }
    if (status != EFI_SUCCESS || h == NULL) {
        efi_ssh_set(f, BOOT_SSH_READ_ERROR, 0, status);
        efi_print(st, u": ! open error ");
        efi_ssh_print_hex(st, status);
        efi_print(st, u", refused\r\n");
        return;
    }

    /* Up to max + 1 bytes: one more than the bound proves the file is too
     * big without trusting a size field. Each pass adds at least one
     * byte, so the loop ends within max + 1 passes. */
    uint64_t total = 0;
    while (total < (uint64_t)max + 1u) {
        uint64_t n = (uint64_t)max + 1u - total;
        status = h->read(h, &n, data + total);
        if (status != EFI_SUCCESS || n > (uint64_t)max + 1u - total) {
            h->close(h);
            efi_ssh_zero(data, (uint64_t)max + 1u);
            efi_ssh_set(f, BOOT_SSH_READ_ERROR, 0,
                        status != EFI_SUCCESS ? status : EFI_DEVICE_ERROR);
            efi_print(st, u": ! read error ");
            efi_ssh_print_hex(st, f->efi_status);
            efi_print(st, u", refused\r\n");
            return;
        }
        if (n == 0) {
            break;      /* end of file */
        }
        total += n;
    }
    h->close(h);

    if (total > max) {
        efi_ssh_zero(data, (uint64_t)max + 1u);
        efi_ssh_set(f, BOOT_SSH_TOO_BIG, 0, EFI_SUCCESS);
        efi_print(st, u": ! larger than ");
        efi_ssh_print_dec(st, max);
        efi_print(st, u" bytes, refused\r\n");
        return;
    }
    efi_ssh_set(f, BOOT_SSH_READ, (uint32_t)total, EFI_SUCCESS);
    efi_print(st, u": read ");
    efi_ssh_print_dec(st, total);
    efi_print(st, u" bytes\r\n");
}

/*
 * Look for \slmos\ssh on one volume. Returns true when the directory is
 * there (or could not be opened for a reason other than its absence):
 * this volume has then decided both files.
 */
static bool efi_ssh_scan_volume(efi_system_table_t *st, efi_handle_t handle,
                                struct boot_ssh_record *rec)
{
    efi_guid_t sfs_guid = EFI_SIMPLE_FILE_SYSTEM_GUID;
    efi_simple_file_system_protocol_t *sfs = NULL;
    efi_file_protocol_t *root = NULL;
    efi_file_protocol_t *dir = NULL;
    efi_boot_services_t *bs = st->boot_services;

    if (bs->handle_protocol(handle, &sfs_guid, (void **)&sfs) != EFI_SUCCESS ||
        sfs == NULL) {
        return false;
    }
    if (sfs->open_volume(sfs, &root) != EFI_SUCCESS || root == NULL) {
        return false;
    }
    efi_status_t status = root->open(root, &dir, u"\\slmos\\ssh",
                                     EFI_FILE_MODE_READ, 0);
    if (status == EFI_NOT_FOUND) {
        root->close(root);
        return false;
    }
    if (status != EFI_SUCCESS || dir == NULL) {
        /* The directory may be there: its files must not be taken for
         * absent, or a key would be generated in place of the stored one. */
        root->close(root);
        efi_ssh_set(&rec->key, BOOT_SSH_READ_ERROR, 0, status);
        efi_ssh_set(&rec->passwd, BOOT_SSH_READ_ERROR, 0, status);
        efi_print(st, u"[slmos] ssh: ! cannot open \\slmos\\ssh, error ");
        efi_ssh_print_hex(st, status);
        efi_print(st, u"; host key and user file refused\r\n");
        return true;
    }

    efi_ssh_read_file(st, dir, u"host_ed25519_key", u"host key", &rec->key,
                      rec->key_data, BOOT_SSH_KEY_FILE_MAX);
    efi_ssh_read_file(st, dir, u"passwd", u"user file", &rec->passwd,
                      rec->passwd_data, BOOT_SSH_PASSWD_FILE_MAX);
    dir->close(dir);
    root->close(root);
    return true;
}

void efi_ssh_load(efi_system_table_t *sys_table, struct boot_ssh_record *rec)
{
    efi_guid_t sfs_guid = EFI_SIMPLE_FILE_SYSTEM_GUID;
    efi_boot_services_t *bs = sys_table->boot_services;
    efi_handle_t *handles = NULL;
    uint64_t count = 0;

    /* From here on the kernel knows the stub ran: no file is "absent". */
    efi_ssh_zero(rec->key_data, sizeof(rec->key_data));
    efi_ssh_zero(rec->passwd_data, sizeof(rec->passwd_data));
    efi_ssh_set(&rec->key, BOOT_SSH_ABSENT, 0, EFI_NOT_FOUND);
    efi_ssh_set(&rec->passwd, BOOT_SSH_ABSENT, 0, EFI_NOT_FOUND);

    if (bs->locate_handle_buffer(EFI_LOCATE_BY_PROTOCOL, &sfs_guid, NULL,
                                 &count, &handles) != EFI_SUCCESS) {
        efi_print(sys_table, u"[slmos] ssh: no volumes; no host key or user "
                             u"file from the boot partition\r\n");
        return;
    }
    if (count > EFI_SSH_VOLUMES_MAX) {
        count = EFI_SSH_VOLUMES_MAX;
    }
    bool found = false;
    for (int rank = 0; rank < 2 && !found; rank++) {
        for (uint64_t i = 0; i < count && !found; i++) {
            if (efi_model_volume_rank(bs, handles[i]) == rank) {
                found = efi_ssh_scan_volume(sys_table, handles[i], rec);
            }
        }
    }
    bs->free_pool(handles);
    if (!found) {
        efi_print(sys_table, u"[slmos] ssh: no \\slmos\\ssh on any volume; no "
                             u"host key or user file from the boot partition\r\n");
    }
}
