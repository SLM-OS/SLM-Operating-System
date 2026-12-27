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
 *   - "Absent" is recorded only when the firmware said so: no volume, or
 *     every volume opened and none has the directory, or the directory
 *     has no such file. A firmware call that fails before that is known
 *     (LocateHandleBuffer, HandleProtocol, OpenVolume) records both files
 *     as BOOT_SSH_UNDETERMINED with its status, and the kernel refuses
 *     them: sshd stays down instead of running with a generated key.
 *   - Each volume is ranked once (NVMe or not), from one device-path
 *     lookup. A lookup that fails is not "not NVMe": the order of the
 *     volumes is then unknown, and both files are BOOT_SSH_UNDETERMINED
 *     (#1400 review C1; the model reader's two lookups are #1905).
 *   - The first volume with the directory decides. A second copy on
 *     another volume is never a fallback for a file the first one could
 *     not deliver, nor for a volume that would not open: that would
 *     replace the board's key with another key.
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
 * The firmware failed before the stub could tell whether the files are
 * there (#1400 review C2). Both are recorded as undetermined, with the
 * firmware's status, and the kernel refuses them: taking them for absent
 * would let a passing storage fault replace the board's host key with a
 * generated one, or with another volume's.
 */
static void efi_ssh_undetermined(efi_system_table_t *st,
                                 struct boot_ssh_record *rec,
                                 const efi_char16_t *what, efi_status_t status)
{
    /* A failure reported as success (a NULL result) still needs a status
     * that says "failed". */
    if (status == EFI_SUCCESS) {
        status = EFI_DEVICE_ERROR;
    }
    efi_ssh_set(&rec->key, BOOT_SSH_UNDETERMINED, 0, status);
    efi_ssh_set(&rec->passwd, BOOT_SSH_UNDETERMINED, 0, status);
    efi_print(st, u"[slmos] ssh: ! ");
    efi_print(st, what);
    efi_print(st, u" failed, error ");
    efi_ssh_print_hex(st, status);
    efi_print(st, u"; cannot tell whether a host key or user file is "
                  u"there: both refused\r\n");
}

/*
 * Look for \slmos\ssh on one volume. Returns true when this volume has
 * decided both files: the directory is there, or the firmware failed
 * before that could be known (the volume or the directory would not
 * open). Returns false only when the volume opened and has no such
 * directory.
 */
static bool efi_ssh_scan_volume(efi_system_table_t *st, efi_handle_t handle,
                                struct boot_ssh_record *rec)
{
    efi_guid_t sfs_guid = EFI_SIMPLE_FILE_SYSTEM_GUID;
    efi_simple_file_system_protocol_t *sfs = NULL;
    efi_file_protocol_t *root = NULL;
    efi_file_protocol_t *dir = NULL;
    efi_boot_services_t *bs = st->boot_services;
    efi_status_t status;

    /* A volume that will not open may be the one with the files: it is
     * never skipped in favour of a later one. */
    status = bs->handle_protocol(handle, &sfs_guid, (void **)&sfs);
    if (status != EFI_SUCCESS || sfs == NULL) {
        efi_ssh_undetermined(st, rec, u"HandleProtocol on a volume", status);
        return true;
    }
    status = sfs->open_volume(sfs, &root);
    if (status != EFI_SUCCESS || root == NULL) {
        efi_ssh_undetermined(st, rec, u"OpenVolume", status);
        return true;
    }
    status = root->open(root, &dir, u"\\slmos\\ssh", EFI_FILE_MODE_READ, 0);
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

    /* Where this record is in the loaded image, for kernel_main's check
     * that nothing of the files is left there after the relocation. */
    if (rec == &slmos_boot_ssh) {
        slmos_boot_ssh_loaded_at = (uint64_t)(uintptr_t)rec;
    }

    /* From here on the kernel knows the stub ran: no file is "absent". */
    efi_ssh_zero(rec->key_data, sizeof(rec->key_data));
    efi_ssh_zero(rec->passwd_data, sizeof(rec->passwd_data));
    efi_ssh_set(&rec->key, BOOT_SSH_ABSENT, 0, EFI_NOT_FOUND);
    efi_ssh_set(&rec->passwd, BOOT_SSH_ABSENT, 0, EFI_NOT_FOUND);

    /* EFI_NOT_FOUND is the firmware's "no volume has a file system": the
     * files are absent. Any other failure leaves that unknown. */
    efi_status_t status = bs->locate_handle_buffer(EFI_LOCATE_BY_PROTOCOL,
                                                   &sfs_guid, NULL, &count,
                                                   &handles);
    if (status == EFI_NOT_FOUND) {
        efi_print(sys_table, u"[slmos] ssh: no volumes; no host key or user "
                             u"file from the boot partition\r\n");
        return;
    }
    if (status != EFI_SUCCESS || handles == NULL) {
        efi_ssh_undetermined(sys_table, rec, u"LocateHandleBuffer", status);
        return;
    }
    /*
     * Order the list NVMe first, asking each volume's device path exactly
     * once (review round 2, C1: asking again on a second pass let a lookup
     * that failed once hide a volume from both passes). The list is pool
     * memory this function owns until free_pool, so it is reordered in
     * place: handles[0..n_nvme) are the NVMe volumes in the firmware's
     * order, the rest follow in the firmware's order. Nothing is
     * allocated and nothing is sized by `count`.
     *
     * A lookup that fails (other than the firmware's "no device path on
     * this handle") leaves the order unknown: that volume could be the
     * NVMe one, and scanning the others first could take another volume's
     * key. Both files are undetermined, and no volume is opened.
     */
    uint64_t n_nvme = 0;
    for (uint64_t i = 0; i < count; i++) {
        efi_status_t rank_status = EFI_SUCCESS;
        int rank = efi_model_volume_rank_checked(bs, handles[i], &rank_status);
        if (rank < 0) {
            efi_ssh_undetermined(sys_table, rec,
                                 u"HandleProtocol (device path) on a volume",
                                 rank_status);
            bs->free_pool(handles);
            return;
        }
        if (rank == 0) {
            efi_handle_t h = handles[i];
            for (uint64_t j = i; j > n_nvme; j--) {
                handles[j] = handles[j - 1u];
            }
            handles[n_nvme++] = h;
        }
    }
    /* Every handle is visited: no limit that could leave the volume with
     * the files unseen. */
    bool found = false;
    for (uint64_t i = 0; i < count && !found; i++) {
        found = efi_ssh_scan_volume(sys_table, handles[i], rec);
    }
    bs->free_pool(handles);
    if (!found) {
        efi_print(sys_table, u"[slmos] ssh: no \\slmos\\ssh on any volume; no "
                             u"host key or user file from the boot partition\r\n");
    }
}
