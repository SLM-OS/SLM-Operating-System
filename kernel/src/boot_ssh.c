/*
 * boot_ssh.c - The UEFI stub's SSH host key and user file record (#1400).
 *
 * See boot_ssh.h. The stub (kernel/arch/arm64/efi_ssh.c) fills the record;
 * this file checks a file's envelope and hands its payload to host_key.c
 * or passwd.c exactly once.
 */

#include "boot_ssh.h"

#include "sha256.h"
#include "wipe_witness.h"

/* .data: the non-zero status initialisers keep the whole object out of
 * .bss, so the stub's write survives the relocation copy and the BSS
 * clear (boot_ssh.h). */
struct boot_ssh_record slmos_boot_ssh = {
    .key    = { .status = BOOT_SSH_NOT_UEFI },
    .passwd = { .status = BOOT_SSH_NOT_UEFI },
};

/* .data for the same reason (boot_ssh.h). */
uint64_t slmos_boot_ssh_loaded_at = BOOT_SSH_LOADED_AT_NONE;

bool boot_ssh_loaded_copy_check(uint64_t loaded_at,
                                const struct boot_ssh_record *running,
                                size_t *nonzero)
{
    if (nonzero != NULL) {
        *nonzero = 0;
    }
    if (loaded_at == BOOT_SSH_LOADED_AT_NONE || loaded_at == 0 ||
        (loaded_at & 7u) != 0 ||
        loaded_at == (uint64_t)(uintptr_t)running) {
        return false;
    }
    const volatile uint8_t *p = (const volatile uint8_t *)(uintptr_t)loaded_at;
    size_t n = 0;
    for (size_t i = BOOT_SSH_REC_DATA_OFF; i < BOOT_SSH_REC_SIZE; i++) {
        if (p[i] != 0) {
            n++;
        }
    }
    if (nonzero != NULL) {
        *nonzero = n;
    }
    return true;
}

/*
 * Whether the stub ran, latched once by kernel_main while one CPU runs
 * and no task exists (boot_ssh_latch_source()). boot_ssh_active() reads
 * this word and never the record: a file's status is written by
 * boot_ssh_take() under its caller's lock (READ to TAKEN or REFUSED),
 * and a reader on another task that holds no such lock must not race
 * that store (review round 2, C3). Atomic, so the test kernel's
 * re-latch after it swaps the record is ordered too.
 */
static uint32_t g_boot_ssh_from_stub;

void boot_ssh_latch_source(void)
{
    uint32_t v = (slmos_boot_ssh.key.status != BOOT_SSH_NOT_UEFI) ? 1u : 0u;
    __atomic_store_n(&g_boot_ssh_from_stub, v, __ATOMIC_RELEASE);
}

bool boot_ssh_active(void)
{
    return __atomic_load_n(&g_boot_ssh_from_stub, __ATOMIC_ACQUIRE) != 0u;
}

const char *boot_ssh_verdict_str(uint32_t verdict)
{
    switch (verdict) {
    case BOOT_SSH_V_OK:          return "ok";
    case BOOT_SSH_V_READ_ERROR:  return "the firmware could not read it";
    case BOOT_SSH_V_TOO_BIG:     return "larger than the bound for this file";
    case BOOT_SSH_V_SHORT:       return "shorter than its 48-byte header (truncated)";
    case BOOT_SSH_V_MAGIC:       return "not an SLM-OS SSH state file (bad magic)";
    case BOOT_SSH_V_KIND:        return "a file of the other kind";
    case BOOT_SSH_V_LENGTH:      return "its header length and its size disagree (truncated or extended)";
    case BOOT_SSH_V_PAYLOAD_LEN: return "its payload length is not allowed for this file";
    case BOOT_SSH_V_CHECKSUM:    return "SHA-256 mismatch (damaged)";
    case BOOT_SSH_V_CONTENT:     return "its content failed the check";
    case BOOT_SSH_V_UNDETERMINED:
        return "the firmware could not say whether it is there";
    case BOOT_SSH_V_PARTIAL:
        return "an install of the host key and user file was not finished "
               "(\\slmos\\ssh\\" BOOT_SSH_INSTALL_MARKER " is there), so "
               "the two files may not belong together";
    default:                    return "unknown reason";
    }
}

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

enum boot_ssh_verdict boot_ssh_envelope_check(const uint8_t *file, size_t len,
                                              uint32_t kind,
                                              const uint8_t **payload,
                                              size_t *payload_len)
{
    static const uint8_t magic[BOOT_SSH_MAGIC_LEN] = BOOT_SSH_MAGIC;
    size_t file_max = (kind == BOOT_SSH_KIND_HOST_KEY) ? BOOT_SSH_KEY_FILE_MAX
                                                       : BOOT_SSH_PASSWD_FILE_MAX;

    if (payload != NULL) {
        *payload = NULL;
    }
    if (payload_len != NULL) {
        *payload_len = 0;
    }
    if (file == NULL ||
        (kind != BOOT_SSH_KIND_HOST_KEY && kind != BOOT_SSH_KIND_PASSWD)) {
        return BOOT_SSH_V_KIND;
    }
    if (len > file_max) {
        return BOOT_SSH_V_TOO_BIG;
    }
    if (len < BOOT_SSH_HDR_LEN) {
        return BOOT_SSH_V_SHORT;
    }
    for (size_t i = 0; i < BOOT_SSH_MAGIC_LEN; i++) {
        if (file[i] != magic[i]) {
            return BOOT_SSH_V_MAGIC;
        }
    }
    if (le32(file + 8) != kind) {
        return BOOT_SSH_V_KIND;
    }
    /* len <= file_max, so this subtraction cannot wrap and the header's
     * length can only match a value inside the buffer. */
    uint32_t claimed = le32(file + 12);
    if ((size_t)claimed != len - BOOT_SSH_HDR_LEN) {
        return BOOT_SSH_V_LENGTH;
    }
    if (kind == BOOT_SSH_KIND_HOST_KEY) {
        if (claimed != BOOT_SSH_KEY_PAYLOAD_LEN) {
            return BOOT_SSH_V_PAYLOAD_LEN;
        }
    } else if (claimed == 0u || claimed > BOOT_SSH_PASSWD_PAYLOAD_MAX) {
        return BOOT_SSH_V_PAYLOAD_LEN;
    }

    uint8_t digest[SHA256_DIGEST_LEN];
    struct sha256_ctx ctx;
    sha256_init(&ctx);
    sha256_update(&ctx, file, 16);
    sha256_update(&ctx, file + BOOT_SSH_HDR_LEN, claimed);
    sha256_final(&ctx, digest);
    uint8_t diff = 0;
    for (size_t i = 0; i < SHA256_DIGEST_LEN; i++) {
        diff |= (uint8_t)(digest[i] ^ file[16 + i]);
    }
    /* The context's block buffer holds the last 1 to 64 bytes hashed:
     * the end of the private key or of the last user's hash. Wiped
     * before either return (review round 2, C4). */
    wipe_scratch(&ctx, sizeof(ctx));
    wipe_scratch(digest, sizeof(digest));
    if (diff != 0) {
        return BOOT_SSH_V_CHECKSUM;
    }

    if (payload != NULL) {
        *payload = file + BOOT_SSH_HDR_LEN;
    }
    if (payload_len != NULL) {
        *payload_len = claimed;
    }
    return BOOT_SSH_V_OK;
}

/* Volatile stores: the optimiser cannot drop them. */
static void wipe_bytes(uint8_t *p, size_t n)
{
    volatile uint8_t *v = p;
    for (size_t i = 0; i < n; i++) {
        v[i] = 0;
    }
}

static struct boot_ssh_file *file_of(struct boot_ssh_record *rec, uint32_t kind,
                                     uint8_t **data, size_t *cap)
{
    if (kind == BOOT_SSH_KIND_HOST_KEY) {
        *data = rec->key_data;
        *cap = sizeof(rec->key_data);
        return &rec->key;
    }
    if (kind == BOOT_SSH_KIND_PASSWD) {
        *data = rec->passwd_data;
        *cap = sizeof(rec->passwd_data);
        return &rec->passwd;
    }
    return NULL;
}

static enum boot_ssh_take refuse(struct boot_ssh_file *f, uint8_t *data,
                                 size_t cap, uint32_t why, uint32_t *verdict)
{
    wipe_bytes(data, cap);
    f->len = 0;
    f->status = BOOT_SSH_REFUSED;
    f->verdict = why;
    if (verdict != NULL) {
        *verdict = why;
    }
    return BOOT_SSH_TAKE_REFUSED;
}

enum boot_ssh_take boot_ssh_take(struct boot_ssh_record *rec, uint32_t kind,
                                 uint8_t *out, size_t cap, size_t *len,
                                 uint32_t *verdict, uint64_t *efi_status)
{
    uint8_t *data = NULL;
    size_t data_cap = 0;

    if (len != NULL) {
        *len = 0;
    }
    if (verdict != NULL) {
        *verdict = BOOT_SSH_V_OK;
    }
    if (efi_status != NULL) {
        *efi_status = 0;
    }
    if (rec == NULL) {
        return BOOT_SSH_TAKE_NOT_UEFI;
    }
    struct boot_ssh_file *f = file_of(rec, kind, &data, &data_cap);
    if (f == NULL) {
        return BOOT_SSH_TAKE_NOT_UEFI;
    }
    if (efi_status != NULL) {
        *efi_status = f->efi_status;
    }

    switch (f->status) {
    case BOOT_SSH_NOT_UEFI:
        return BOOT_SSH_TAKE_NOT_UEFI;
    case BOOT_SSH_ABSENT:
        return BOOT_SSH_TAKE_ABSENT;
    case BOOT_SSH_TAKEN:
        return BOOT_SSH_TAKE_OK;
    case BOOT_SSH_REFUSED:
        if (verdict != NULL) {
            *verdict = f->verdict;
        }
        return BOOT_SSH_TAKE_REFUSED;
    case BOOT_SSH_READ_ERROR:
        return refuse(f, data, data_cap, BOOT_SSH_V_READ_ERROR, verdict);
    case BOOT_SSH_TOO_BIG:
        return refuse(f, data, data_cap, BOOT_SSH_V_TOO_BIG, verdict);
    case BOOT_SSH_UNDETERMINED:
        return refuse(f, data, data_cap, BOOT_SSH_V_UNDETERMINED, verdict);
    case BOOT_SSH_PARTIAL:
        return refuse(f, data, data_cap, BOOT_SSH_V_PARTIAL, verdict);
    case BOOT_SSH_READ:
        break;
    default:
        /* Not a value the stub writes: the record itself is damaged. */
        return refuse(f, data, data_cap, BOOT_SSH_V_READ_ERROR, verdict);
    }

    /* The stub's length is not trusted either: it must fit the array. */
    if (f->len > data_cap) {
        return refuse(f, data, data_cap, BOOT_SSH_V_TOO_BIG, verdict);
    }
    const uint8_t *payload = NULL;
    size_t payload_len = 0;
    enum boot_ssh_verdict v =
        boot_ssh_envelope_check(data, f->len, kind, &payload, &payload_len);
    if (v != BOOT_SSH_V_OK) {
        return refuse(f, data, data_cap, v, verdict);
    }
    if (out == NULL || payload_len > cap) {
        return refuse(f, data, data_cap, BOOT_SSH_V_PAYLOAD_LEN, verdict);
    }
    for (size_t i = 0; i < payload_len; i++) {
        out[i] = payload[i];
    }
    if (len != NULL) {
        *len = payload_len;
    }
    wipe_bytes(data, data_cap);
    f->len = 0;
    f->status = BOOT_SSH_TAKEN;
    f->verdict = BOOT_SSH_V_OK;
    return BOOT_SSH_TAKE_OK;
}

void boot_ssh_mark_content_refused(struct boot_ssh_record *rec, uint32_t kind)
{
    uint8_t *data = NULL;
    size_t cap = 0;
    struct boot_ssh_file *f = (rec != NULL) ? file_of(rec, kind, &data, &cap) : NULL;
    if (f != NULL && f->status == BOOT_SSH_TAKEN) {
        f->status = BOOT_SSH_REFUSED;
        f->verdict = BOOT_SSH_V_CONTENT;
    }
}

void boot_ssh_wipe(struct boot_ssh_record *rec)
{
    if (rec == NULL) {
        return;
    }
    wipe_bytes(rec->key_data, sizeof(rec->key_data));
    wipe_bytes(rec->passwd_data, sizeof(rec->passwd_data));
    rec->key.len = 0;
    rec->passwd.len = 0;
    if (rec->key.status == BOOT_SSH_READ) {
        rec->key.status = BOOT_SSH_ABSENT;
    }
    if (rec->passwd.status == BOOT_SSH_READ) {
        rec->passwd.status = BOOT_SSH_ABSENT;
    }
}
