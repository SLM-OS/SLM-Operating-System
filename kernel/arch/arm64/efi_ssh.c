/*
 * efi_ssh.c - Read the SSH host key and user file through UEFI (#1400).
 *
 * Jetson has no block driver at run time (ADR 0002), so this is how the
 * two files reach the kernel on a cold boot: the stub reads
 *
 *   \slmos\ssh\host_ed25519_key
 *   \slmos\ssh\passwd
 *
 * from the boot volume, the one the firmware loaded this image from, and
 * leaves the bytes in slmos_boot_ssh (boot_ssh.h). It keeps a file only
 * when the whole of it fits the bound for its kind; it does not look
 * inside. The kernel checks the envelope and the content
 * (boot_ssh_take(), host_key.c, passwd.c).
 *
 * The boot volume is found without a search: the image handle's
 * EFI_LOADED_IMAGE_PROTOCOL names the device handle the image came from,
 * and that handle's EFI_SIMPLE_FILE_SYSTEM_PROTOCOL is the volume. That
 * is five firmware calls in a fixed order before a file is read:
 *
 *   1. HandleProtocol(image, loaded image)   fails -> undetermined
 *   2. HandleProtocol(device, file system)   fails -> undetermined
 *   3. OpenVolume                            fails -> undetermined
 *   4. Open \slmos\ssh    EFI_NOT_FOUND -> both files absent
 *                         any other failure -> both files read error
 *   5. Open \slmos\ssh\installing (the install marker, boot_ssh.h)
 *                         EFI_NOT_FOUND -> go on to the two files
 *                         it is there -> both files BOOT_SSH_PARTIAL,
 *                                        neither read
 *                         any other failure -> both files read error
 *
 * Rules:
 *   - Nothing here can stop the boot. A file that cannot be read is
 *     recorded as BOOT_SSH_READ_ERROR, and the kernel refuses it.
 *   - No other volume is ever opened: no LocateHandleBuffer, no ranking
 *     of volumes, no second choice. The files on the boot volume are the
 *     board's; a copy on an SD card or a USB stick is another machine's
 *     key and users (#1400 review round 3, C1, C2, C5). So the result
 *     does not depend on which volumes the firmware has connected, nor on
 *     efi_models_load() having run.
 *   - "Absent" is recorded only when the firmware said EFI_NOT_FOUND for
 *     the directory or the file on the boot volume. A step that fails
 *     before that is known (1 to 3 above, a NULL interface or device
 *     handle included) records both files as BOOT_SSH_UNDETERMINED with
 *     its status, and the kernel refuses them: sshd stays down instead of
 *     running with a generated key.
 *   - No page or pool allocation: the record is in the image's .data.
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
        /* A success with no handle is a failure, and its record must not
         * say EFI_SUCCESS (#1400 review round 4, C13). */
        if (status == EFI_SUCCESS) {
            status = EFI_DEVICE_ERROR;
        }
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

void efi_ssh_load(efi_handle_t image, efi_system_table_t *st,
                  struct boot_ssh_record *rec)
{
    efi_guid_t li_guid = EFI_LOADED_IMAGE_PROTOCOL_GUID;
    efi_guid_t sfs_guid = EFI_SIMPLE_FILE_SYSTEM_GUID;
    efi_loaded_image_protocol_t *li = NULL;
    efi_simple_file_system_protocol_t *sfs = NULL;
    efi_file_protocol_t *root = NULL;
    efi_file_protocol_t *dir = NULL;
    efi_boot_services_t *bs = st->boot_services;
    efi_status_t status;

    /* Where this record is in the loaded image, for kernel_main's check
     * that nothing of the files is left there after the relocation. */
    if (rec == &slmos_boot_ssh) {
        slmos_boot_ssh_loaded_at = (uint64_t)(uintptr_t)rec;
    }

    /* From here on the kernel knows the stub ran. Both files start as
     * undetermined: only the directory or file lookup below can make one
     * "absent". */
    efi_ssh_zero(rec->key_data, sizeof(rec->key_data));
    efi_ssh_zero(rec->passwd_data, sizeof(rec->passwd_data));
    efi_ssh_set(&rec->key, BOOT_SSH_UNDETERMINED, 0, EFI_DEVICE_ERROR);
    efi_ssh_set(&rec->passwd, BOOT_SSH_UNDETERMINED, 0, EFI_DEVICE_ERROR);

    /* 1. Which device was this image loaded from? */
    status = bs->handle_protocol(image, &li_guid, (void **)&li);
    if (status != EFI_SUCCESS || li == NULL) {
        efi_ssh_undetermined(st, rec, u"HandleProtocol (loaded image)", status);
        return;
    }
    if (li->device_handle == NULL) {
        /* An image started from memory has no boot volume to ask. */
        efi_ssh_undetermined(st, rec, u"the loaded image's device handle",
                             EFI_NOT_FOUND);
        return;
    }
    /* 2. and 3. That device's file system: the boot volume. */
    status = bs->handle_protocol(li->device_handle, &sfs_guid, (void **)&sfs);
    if (status != EFI_SUCCESS || sfs == NULL) {
        efi_ssh_undetermined(st, rec, u"HandleProtocol (boot volume)", status);
        return;
    }
    status = sfs->open_volume(sfs, &root);
    if (status != EFI_SUCCESS || root == NULL) {
        efi_ssh_undetermined(st, rec, u"OpenVolume on the boot volume", status);
        return;
    }
    /* 4. The directory. Only EFI_NOT_FOUND here means "no files". */
    status = root->open(root, &dir, u"\\slmos\\ssh", EFI_FILE_MODE_READ, 0);
    if (status == EFI_NOT_FOUND) {
        root->close(root);
        efi_ssh_set(&rec->key, BOOT_SSH_ABSENT, 0, EFI_NOT_FOUND);
        efi_ssh_set(&rec->passwd, BOOT_SSH_ABSENT, 0, EFI_NOT_FOUND);
        efi_print(st, u"[slmos] ssh: no \\slmos\\ssh on the boot volume; no "
                      u"host key or user file (other volumes are not read)\r\n");
        return;
    }
    if (status != EFI_SUCCESS || dir == NULL) {
        /* The directory may be there: its files must not be taken for
         * absent, or a key would be generated in place of the stored one. */
        root->close(root);
        if (status == EFI_SUCCESS) {
            status = EFI_DEVICE_ERROR;      /* success with no handle */
        }
        efi_ssh_set(&rec->key, BOOT_SSH_READ_ERROR, 0, status);
        efi_ssh_set(&rec->passwd, BOOT_SSH_READ_ERROR, 0, status);
        efi_print(st, u"[slmos] ssh: ! cannot open \\slmos\\ssh, error ");
        efi_ssh_print_hex(st, status);
        efi_print(st, u"; host key and user file refused\r\n");
        return;
    }

    /*
     * 5. The install marker (BOOT_SSH_INSTALL_MARKER, boot_ssh.h), before
     * either file is read. scripts/jetson-uefi-deploy.sh creates it before
     * it changes a file here and deletes it after the last change is on
     * the drive; a run that stopped in between can leave one new and one
     * old file, each whole and valid. Only EFI_NOT_FOUND means "no install
     * in progress". The marker there: neither file is read, both are
     * BOOT_SSH_PARTIAL. Any other answer: whether an install was
     * interrupted is unknown, both are read errors. The kernel refuses
     * both either way (#1400 review round 3, C4).
     */
    efi_file_protocol_t *mark = NULL;
    status = dir->open(dir, &mark, u"installing", EFI_FILE_MODE_READ, 0);
    if (status != EFI_NOT_FOUND) {
        if (status == EFI_SUCCESS && mark != NULL) {
            mark->close(mark);
            efi_ssh_set(&rec->key, BOOT_SSH_PARTIAL, 0, EFI_SUCCESS);
            efi_ssh_set(&rec->passwd, BOOT_SSH_PARTIAL, 0, EFI_SUCCESS);
            efi_print(st, u"[slmos] ssh: ! \\slmos\\ssh\\installing is there: "
                          u"an install of the host key and user file was not "
                          u"finished; neither is read, both refused\r\n");
        } else {
            if (status == EFI_SUCCESS) {
                status = EFI_DEVICE_ERROR;  /* success with no handle */
            }
            efi_ssh_set(&rec->key, BOOT_SSH_READ_ERROR, 0, status);
            efi_ssh_set(&rec->passwd, BOOT_SSH_READ_ERROR, 0, status);
            efi_print(st, u"[slmos] ssh: ! cannot tell whether "
                          u"\\slmos\\ssh\\installing is there, error ");
            efi_ssh_print_hex(st, status);
            efi_print(st, u"; host key and user file refused\r\n");
        }
        dir->close(dir);
        root->close(root);
        return;
    }

    efi_ssh_read_file(st, dir, u"host_ed25519_key", u"host key", &rec->key,
                      rec->key_data, BOOT_SSH_KEY_FILE_MAX);
    efi_ssh_read_file(st, dir, u"passwd", u"user file", &rec->passwd,
                      rec->passwd_data, BOOT_SSH_PASSWD_FILE_MAX);
    dir->close(dir);
    root->close(root);
}
