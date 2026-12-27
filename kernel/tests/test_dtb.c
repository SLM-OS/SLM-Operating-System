/*
 * test_dtb.c - DTB parser regression tests
 *
 * Covers:
 *   - dtb_validate() bounds handling against crafted headers
 *     (BOOT-H1 in docs/archive/code-reviews/code-review-2026-04-12.md)
 *   - /memreserve/ parsing — both standard FDT-header reserve map and
 *     non-standard root-node `memreserve` property (Pi convention)
 *   - /chosen entropy + bootloader metadata parsing
 *
 * DTBs are hand-rolled in-memory; no `dtc` dependency.
 */

#include "unity.h"
#include "../include/dtb.h"
#include "../include/rng.h"
#include "../include/boot_source.h"
#include "../include/platform.h"
#include "../include/smp.h"
#include <stdint.h>
#include <string.h>

/* Build a DTB header in-place using big-endian stores (DTB is always BE). */
static inline uint32_t cpu_to_be32(uint32_t v)
{
    return ((v & 0xFFU) << 24) |
           ((v & 0xFF00U) << 8) |
           ((v & 0xFF0000U) >> 8) |
           ((v & 0xFF000000U) >> 24);
}

static void fill_header(struct fdt_header *hdr,
                        uint32_t magic,
                        uint32_t version,
                        uint32_t off_dt_struct,
                        uint32_t size_dt_struct,
                        uint32_t totalsize)
{
    hdr->magic             = cpu_to_be32(magic);
    hdr->totalsize         = cpu_to_be32(totalsize);
    hdr->off_dt_struct     = cpu_to_be32(off_dt_struct);
    hdr->off_dt_strings    = cpu_to_be32(0);
    hdr->off_mem_rsvmap    = cpu_to_be32(0);
    hdr->version           = cpu_to_be32(version);
    hdr->last_comp_version = cpu_to_be32(version);
    hdr->boot_cpuid_phys   = cpu_to_be32(0);
    hdr->size_dt_strings   = cpu_to_be32(0);
    hdr->size_dt_struct    = cpu_to_be32(size_dt_struct);
}

static void test_dtb_validate_rejects_null(void)
{
    TEST_ASSERT_EQUAL_INT(FDT_ERR_BADPTR, dtb_validate(NULL));
}

static void test_dtb_validate_rejects_bad_magic(void)
{
    struct fdt_header hdr;
    fill_header(&hdr, 0xDEADBEEFU, FDT_VERSION, 64, 16, 1024);
    TEST_ASSERT_EQUAL_INT(FDT_ERR_BADMAGIC, dtb_validate(&hdr));
}

static void test_dtb_validate_rejects_old_version(void)
{
    struct fdt_header hdr;
    fill_header(&hdr, FDT_MAGIC, FDT_VERSION - 1, 64, 16, 1024);
    TEST_ASSERT_EQUAL_INT(FDT_ERR_BADVERSION, dtb_validate(&hdr));
}

static void test_dtb_validate_accepts_well_formed(void)
{
    struct fdt_header hdr;
    fill_header(&hdr, FDT_MAGIC, FDT_VERSION, 64, 128, 512);
    TEST_ASSERT_EQUAL_INT(FDT_OK, dtb_validate(&hdr));
}

/* BOOT-H1 regression: struct block larger than totalsize must be rejected. */
static void test_dtb_validate_rejects_struct_past_total(void)
{
    struct fdt_header hdr;
    fill_header(&hdr, FDT_MAGIC, FDT_VERSION,
                /*off*/ 64,
                /*size*/ 1024,
                /*total*/ 512);
    TEST_ASSERT_EQUAL_INT(FDT_ERR_BADSTRUCT, dtb_validate(&hdr));
}

/* BOOT-H1 regression: off + size overflow must be rejected. */
static void test_dtb_validate_rejects_overflow(void)
{
    struct fdt_header hdr;
    fill_header(&hdr, FDT_MAGIC, FDT_VERSION,
                /*off*/ 0xFFFFFFF0U,
                /*size*/ 0x00000100U,
                /*total*/ 0xFFFFFFFFU);
    TEST_ASSERT_EQUAL_INT(FDT_ERR_BADSTRUCT, dtb_validate(&hdr));
}

/* ============================================================================
 * /memreserve/ + /chosen parsing — exercises parse_memreserves_from_header,
 * parse_memreserves_from_root_property, and parse_chosen (all static in
 * dtb.c, called via dtb_parse and verified through the public getters).
 * ============================================================================ */

struct test_dtb_spec {
    /* /memreserve/ header reserve map (each = u64 addr, u64 size) */
    int      n_rsvmap_entries;
    uint64_t rsvmap[4][2];

    /* memreserve property on root node (each = u32 addr, u32 size) */
    int      n_root_memreserve_pairs;
    uint32_t root_memreserve[4][2];

    /* /chosen entropy */
    const uint8_t *chosen_rng_seed;
    uint32_t       chosen_rng_seed_len;
    const uint8_t *chosen_kaslr_seed;
    uint32_t       chosen_kaslr_seed_len;

    /* /chosen/bootloader */
    const char *chosen_bootloader_version;
    uint32_t    chosen_bootloader_caps;
    uint32_t    chosen_bootloader_build_ts;
    uint32_t    chosen_bootloader_update_ts;
};

static void emit_u32_be(uint8_t *buf, uint32_t *off, uint32_t v)
{
    buf[*off + 0] = (v >> 24) & 0xFF;
    buf[*off + 1] = (v >> 16) & 0xFF;
    buf[*off + 2] = (v >>  8) & 0xFF;
    buf[*off + 3] = (v >>  0) & 0xFF;
    *off += 4;
}

static void emit_u64_be(uint8_t *buf, uint32_t *off, uint64_t v)
{
    emit_u32_be(buf, off, (uint32_t)(v >> 32));
    emit_u32_be(buf, off, (uint32_t) v);
}

static void emit_str_aligned4(uint8_t *buf, uint32_t *off, const char *s)
{
    size_t len = strlen(s) + 1;
    memcpy(buf + *off, s, len);
    *off += len;
    while (*off % 4) buf[(*off)++] = 0;
}

static void emit_bytes_aligned4(uint8_t *buf, uint32_t *off,
                                const uint8_t *data, uint32_t len)
{
    memcpy(buf + *off, data, len);
    *off += len;
    while (*off % 4) buf[(*off)++] = 0;
}

static uint32_t intern_string(uint8_t *buf, uint32_t strings_base,
                              uint32_t *strings_off, const char *s)
{
    uint32_t name_off = *strings_off - strings_base;
    size_t len = strlen(s) + 1;
    memcpy(buf + *strings_off, s, len);
    *strings_off += len;
    return name_off;
}

static void emit_prop(uint8_t *buf, uint32_t *struct_off,
                      uint32_t name_off,
                      const uint8_t *data, uint32_t data_len)
{
    emit_u32_be(buf, struct_off, FDT_PROP);
    emit_u32_be(buf, struct_off, data_len);
    emit_u32_be(buf, struct_off, name_off);
    emit_bytes_aligned4(buf, struct_off, data, data_len);
}

static uint32_t make_test_dtb(uint8_t *buf, uint32_t buf_size,
                              const struct test_dtb_spec *spec)
{
    memset(buf, 0, buf_size);

    const uint32_t off_rsvmap  = 64;
    const uint32_t off_strings = off_rsvmap + (8 + 1) * 16;
    const uint32_t off_struct  = off_strings + 256;
    uint32_t strings_off = off_strings;
    uint32_t struct_off  = off_struct;

    /* Reserve map */
    {
        uint32_t o = off_rsvmap;
        for (int i = 0; i < spec->n_rsvmap_entries; i++) {
            emit_u64_be(buf, &o, spec->rsvmap[i][0]);
            emit_u64_be(buf, &o, spec->rsvmap[i][1]);
        }
        emit_u64_be(buf, &o, 0);   /* terminator */
        emit_u64_be(buf, &o, 0);
    }

    /* Pre-intern string offsets */
    uint32_t s_memreserve = 0, s_rng_seed = 0, s_kaslr_seed = 0;
    uint32_t s_version = 0, s_caps = 0, s_build_ts = 0, s_update_ts = 0;
    if (spec->n_root_memreserve_pairs > 0) {
        s_memreserve = intern_string(buf, off_strings, &strings_off, "memreserve");
    }
    if (spec->chosen_rng_seed_len > 0) {
        s_rng_seed = intern_string(buf, off_strings, &strings_off, "rng-seed");
    }
    if (spec->chosen_kaslr_seed_len > 0) {
        s_kaslr_seed = intern_string(buf, off_strings, &strings_off, "kaslr-seed");
    }
    if (spec->chosen_bootloader_version) {
        s_version    = intern_string(buf, off_strings, &strings_off, "version");
        s_caps       = intern_string(buf, off_strings, &strings_off, "capabilities");
        s_build_ts   = intern_string(buf, off_strings, &strings_off, "build-timestamp");
        s_update_ts  = intern_string(buf, off_strings, &strings_off, "update-timestamp");
    }

    /* / { ... } */
    emit_u32_be(buf, &struct_off, FDT_BEGIN_NODE);
    emit_str_aligned4(buf, &struct_off, "");

    /* Root memreserve property (Pi convention, u32 cells) */
    if (spec->n_root_memreserve_pairs > 0) {
        uint32_t plen = (uint32_t)spec->n_root_memreserve_pairs * 8;
        emit_u32_be(buf, &struct_off, FDT_PROP);
        emit_u32_be(buf, &struct_off, plen);
        emit_u32_be(buf, &struct_off, s_memreserve);
        for (int i = 0; i < spec->n_root_memreserve_pairs; i++) {
            emit_u32_be(buf, &struct_off, spec->root_memreserve[i][0]);
            emit_u32_be(buf, &struct_off, spec->root_memreserve[i][1]);
        }
    }

    bool emit_chosen = (spec->chosen_rng_seed_len > 0)    ||
                       (spec->chosen_kaslr_seed_len > 0)  ||
                       (spec->chosen_bootloader_version);
    if (emit_chosen) {
        emit_u32_be(buf, &struct_off, FDT_BEGIN_NODE);
        emit_str_aligned4(buf, &struct_off, "chosen");

        if (spec->chosen_rng_seed_len > 0) {
            emit_prop(buf, &struct_off, s_rng_seed,
                      spec->chosen_rng_seed, spec->chosen_rng_seed_len);
        }
        if (spec->chosen_kaslr_seed_len > 0) {
            emit_prop(buf, &struct_off, s_kaslr_seed,
                      spec->chosen_kaslr_seed, spec->chosen_kaslr_seed_len);
        }

        if (spec->chosen_bootloader_version) {
            emit_u32_be(buf, &struct_off, FDT_BEGIN_NODE);
            emit_str_aligned4(buf, &struct_off, "bootloader");

            const char *v = spec->chosen_bootloader_version;
            emit_prop(buf, &struct_off, s_version,
                      (const uint8_t *)v, (uint32_t)strlen(v) + 1);

            uint8_t buf32[4];
            #define PUT_U32_BE(out, val) do { \
                (out)[0] = ((val) >> 24) & 0xFF; (out)[1] = ((val) >> 16) & 0xFF; \
                (out)[2] = ((val) >>  8) & 0xFF; (out)[3] = ((val) >>  0) & 0xFF; \
            } while (0)
            PUT_U32_BE(buf32, spec->chosen_bootloader_caps);
            emit_prop(buf, &struct_off, s_caps, buf32, 4);
            PUT_U32_BE(buf32, spec->chosen_bootloader_build_ts);
            emit_prop(buf, &struct_off, s_build_ts, buf32, 4);
            PUT_U32_BE(buf32, spec->chosen_bootloader_update_ts);
            emit_prop(buf, &struct_off, s_update_ts, buf32, 4);
            #undef PUT_U32_BE

            emit_u32_be(buf, &struct_off, FDT_END_NODE);  /* /chosen/bootloader */
        }

        emit_u32_be(buf, &struct_off, FDT_END_NODE);      /* /chosen */
    }

    emit_u32_be(buf, &struct_off, FDT_END_NODE);          /* / */
    emit_u32_be(buf, &struct_off, FDT_END);

    uint32_t struct_size  = struct_off  - off_struct;
    uint32_t strings_size = strings_off - off_strings;
    uint32_t total_size   = struct_off;

    struct fdt_header *hdr = (struct fdt_header *)buf;
    hdr->magic             = cpu_to_be32(FDT_MAGIC);
    hdr->totalsize         = cpu_to_be32(total_size);
    hdr->off_dt_struct     = cpu_to_be32(off_struct);
    hdr->off_dt_strings    = cpu_to_be32(off_strings);
    hdr->off_mem_rsvmap    = cpu_to_be32(off_rsvmap);
    hdr->version           = cpu_to_be32(FDT_VERSION);
    hdr->last_comp_version = cpu_to_be32(FDT_VERSION);
    hdr->boot_cpuid_phys   = cpu_to_be32(0);
    hdr->size_dt_strings   = cpu_to_be32(strings_size);
    hdr->size_dt_struct    = cpu_to_be32(struct_size);

    return total_size;
}

static uint8_t g_test_dtb[2048];

static void test_memreserve_header_single_entry(void)
{
    struct test_dtb_spec spec = {0};
    spec.n_rsvmap_entries = 1;
    spec.rsvmap[0][0] = 0x3fc00000;
    spec.rsvmap[0][1] = 0x00400000;
    make_test_dtb(g_test_dtb, sizeof(g_test_dtb), &spec);

    TEST_ASSERT_EQUAL_INT(FDT_OK, dtb_parse(g_test_dtb));

    dtb_memreserve_t out[4];
    int n = dtb_get_memreserves(out, 4);
    TEST_ASSERT_EQUAL_INT(1, n);
    TEST_ASSERT_EQUAL_UINT64(0x3fc00000, out[0].addr);
    TEST_ASSERT_EQUAL_UINT64(0x00400000, out[0].size);
}

static void test_memreserve_header_multiple_entries(void)
{
    struct test_dtb_spec spec = {0};
    spec.n_rsvmap_entries = 3;
    spec.rsvmap[0][0] = 0x10000;     spec.rsvmap[0][1] = 0x1000;
    spec.rsvmap[1][0] = 0x100000;    spec.rsvmap[1][1] = 0x4000;
    spec.rsvmap[2][0] = 0x40000000;  spec.rsvmap[2][1] = 0x800000;
    make_test_dtb(g_test_dtb, sizeof(g_test_dtb), &spec);

    TEST_ASSERT_EQUAL_INT(FDT_OK, dtb_parse(g_test_dtb));

    dtb_memreserve_t out[4];
    int n = dtb_get_memreserves(out, 4);
    TEST_ASSERT_EQUAL_INT(3, n);
    TEST_ASSERT_EQUAL_UINT64(0x10000,    out[0].addr);
    TEST_ASSERT_EQUAL_UINT64(0x100000,   out[1].addr);
    TEST_ASSERT_EQUAL_UINT64(0x40000000, out[2].addr);
    TEST_ASSERT_EQUAL_UINT64(0x800000,   out[2].size);
}

static void test_memreserve_root_property_pi_convention(void)
{
    struct test_dtb_spec spec = {0};
    spec.n_root_memreserve_pairs = 1;
    spec.root_memreserve[0][0] = 0x3fc00000;
    spec.root_memreserve[0][1] = 0x00400000;
    make_test_dtb(g_test_dtb, sizeof(g_test_dtb), &spec);

    TEST_ASSERT_EQUAL_INT(FDT_OK, dtb_parse(g_test_dtb));

    dtb_memreserve_t out[4];
    int n = dtb_get_memreserves(out, 4);
    TEST_ASSERT_EQUAL_INT(1, n);
    TEST_ASSERT_EQUAL_UINT64(0x3fc00000, out[0].addr);
    TEST_ASSERT_EQUAL_UINT64(0x00400000, out[0].size);
}

static void test_memreserve_both_encodings_concatenated(void)
{
    struct test_dtb_spec spec = {0};
    spec.n_rsvmap_entries = 1;
    spec.rsvmap[0][0] = 0x10000;
    spec.rsvmap[0][1] = 0x1000;
    spec.n_root_memreserve_pairs = 1;
    spec.root_memreserve[0][0] = 0x3fc00000;
    spec.root_memreserve[0][1] = 0x400000;
    make_test_dtb(g_test_dtb, sizeof(g_test_dtb), &spec);

    TEST_ASSERT_EQUAL_INT(FDT_OK, dtb_parse(g_test_dtb));

    dtb_memreserve_t out[4];
    int n = dtb_get_memreserves(out, 4);
    TEST_ASSERT_EQUAL_INT(2, n);
    TEST_ASSERT_EQUAL_UINT64(0x10000,    out[0].addr);
    TEST_ASSERT_EQUAL_UINT64(0x3fc00000, out[1].addr);
}

static void test_memreserve_absent_returns_zero(void)
{
    struct test_dtb_spec spec = {0};
    make_test_dtb(g_test_dtb, sizeof(g_test_dtb), &spec);

    TEST_ASSERT_EQUAL_INT(FDT_OK, dtb_parse(g_test_dtb));

    dtb_memreserve_t out[4];
    int n = dtb_get_memreserves(out, 4);
    TEST_ASSERT_EQUAL_INT(0, n);
}

static void test_chosen_rng_and_kaslr_seed(void)
{
    static const uint8_t rng[8]   = { 1,2,3,4,5,6,7,8 };
    static const uint8_t kaslr[16]= { 9,10,11,12,13,14,15,16,
                                      17,18,19,20,21,22,23,24 };
    struct test_dtb_spec spec = {0};
    spec.chosen_rng_seed     = rng;
    spec.chosen_rng_seed_len = sizeof(rng);
    spec.chosen_kaslr_seed     = kaslr;
    spec.chosen_kaslr_seed_len = sizeof(kaslr);
    make_test_dtb(g_test_dtb, sizeof(g_test_dtb), &spec);

    TEST_ASSERT_EQUAL_INT(FDT_OK, dtb_parse(g_test_dtb));

    const dtb_chosen_t *ch = dtb_get_chosen();
    TEST_ASSERT_EQUAL_UINT32(8,  ch->rng_seed_len);
    TEST_ASSERT_EQUAL_UINT32(16, ch->kaslr_seed_len);
    TEST_ASSERT_EQUAL_UINT8(0x01, ch->rng_seed[0]);
    TEST_ASSERT_EQUAL_UINT8(0x08, ch->rng_seed[7]);
    TEST_ASSERT_EQUAL_UINT8(0x09, ch->kaslr_seed[0]);
    TEST_ASSERT_EQUAL_UINT8(0x18, ch->kaslr_seed[15]);
    TEST_ASSERT_EQUAL_STRING("", ch->bootloader_version);
}

static void test_chosen_bootloader_metadata(void)
{
    struct test_dtb_spec spec = {0};
    spec.chosen_bootloader_version    = "2682625908f5585e5f4832bb82e74e7d757ec48f";
    spec.chosen_bootloader_caps       = 0x7f;
    spec.chosen_bootloader_build_ts   = 0x66f16700;
    spec.chosen_bootloader_update_ts  = 0x69e94a26;
    make_test_dtb(g_test_dtb, sizeof(g_test_dtb), &spec);

    TEST_ASSERT_EQUAL_INT(FDT_OK, dtb_parse(g_test_dtb));

    const dtb_chosen_t *ch = dtb_get_chosen();
    TEST_ASSERT_EQUAL_STRING("2682625908f5585e5f4832bb82e74e7d757ec48f",
                             ch->bootloader_version);
    TEST_ASSERT_EQUAL_UINT32(0x7fU,        ch->bootloader_capabilities);
    TEST_ASSERT_EQUAL_UINT32(0x66f16700U,  ch->bootloader_build_timestamp);
    TEST_ASSERT_EQUAL_UINT32(0x69e94a26U,  ch->bootloader_update_timestamp);
}

static void test_chosen_absent_returns_zero(void)
{
    struct test_dtb_spec spec = {0};
    make_test_dtb(g_test_dtb, sizeof(g_test_dtb), &spec);

    TEST_ASSERT_EQUAL_INT(FDT_OK, dtb_parse(g_test_dtb));

    const dtb_chosen_t *ch = dtb_get_chosen();
    TEST_ASSERT_EQUAL_UINT32(0, ch->rng_seed_len);
    TEST_ASSERT_EQUAL_UINT32(0, ch->kaslr_seed_len);
    TEST_ASSERT_EQUAL_STRING("", ch->bootloader_version);
    TEST_ASSERT_EQUAL_UINT32(0, ch->bootloader_capabilities);
}

static void test_chosen_long_bootloader_version_truncated(void)
{
    char long_version[200];
    for (int i = 0; i < 199; i++) long_version[i] = 'a' + (i % 26);
    long_version[199] = '\0';

    struct test_dtb_spec spec = {0};
    spec.chosen_bootloader_version = long_version;
    make_test_dtb(g_test_dtb, sizeof(g_test_dtb), &spec);

    TEST_ASSERT_EQUAL_INT(FDT_OK, dtb_parse(g_test_dtb));

    const dtb_chosen_t *ch = dtb_get_chosen();
    size_t out_len = strlen(ch->bootloader_version);
    TEST_ASSERT_TRUE(out_len < 80);
    TEST_ASSERT_TRUE(out_len > 0);
}

/* ============================================================================
 * dtb_get_blob_range (#1244) and leaving the boot blob in place
 *
 * dtb_parse() makes its argument the blob every getter reports, so each test
 * above leaves g_dtb_blob pointing at g_test_dtb. test_suite_dtb saves the
 * boot blob first and re-parses it last, so suites that run after this one
 * (and the PMM live-blob tests, wherever they are ordered) see the real blob.
 * ============================================================================ */

static const void *g_boot_blob;

static void set_test_totalsize(uint32_t total)
{
    struct fdt_header *hdr = (struct fdt_header *)g_test_dtb;
    hdr->totalsize = cpu_to_be32(total);
}

static void test_blob_range_reports_parsed_blob(void)
{
    struct test_dtb_spec spec = {0};
    uint32_t total = make_test_dtb(g_test_dtb, sizeof(g_test_dtb), &spec);
    TEST_ASSERT_EQUAL_INT(FDT_OK, dtb_parse(g_test_dtb));

    uint64_t addr = 0, size = 0;
    TEST_ASSERT_TRUE(dtb_get_blob_range(&addr, &size));
    TEST_ASSERT_EQUAL_HEX64((uint64_t)(uintptr_t)g_test_dtb, addr);
    TEST_ASSERT_EQUAL_UINT64(total, size);
    TEST_ASSERT_FALSE(dtb_get_blob_range(NULL, &size));
    TEST_ASSERT_FALSE(dtb_get_blob_range(&addr, NULL));
}

/* A corrupt totalsize must not become a reservation of up to 4 GB. The
 * header still validates (the struct block fits inside the claimed size). */
static void test_blob_range_rejects_oversized_totalsize(void)
{
    struct test_dtb_spec spec = {0};
    uint32_t real_total = make_test_dtb(g_test_dtb, sizeof(g_test_dtb), &spec);

    set_test_totalsize(DTB_MAX_BLOB_SIZE);
    TEST_ASSERT_EQUAL_INT(FDT_OK, dtb_parse(g_test_dtb));
    uint64_t addr = 0, size = 0;
    TEST_ASSERT_TRUE(dtb_get_blob_range(&addr, &size));
    TEST_ASSERT_EQUAL_UINT64(DTB_MAX_BLOB_SIZE, size);

    set_test_totalsize(DTB_MAX_BLOB_SIZE + 1);
    TEST_ASSERT_EQUAL_INT(FDT_OK, dtb_parse(g_test_dtb));
    TEST_ASSERT_FALSE(dtb_get_blob_range(&addr, &size));

    set_test_totalsize(0xFFFFFFFFu);
    TEST_ASSERT_EQUAL_INT(FDT_OK, dtb_parse(g_test_dtb));
    TEST_ASSERT_FALSE(dtb_get_blob_range(&addr, &size));

    /* Leave the test blob with its real size, in case there is no boot
     * blob to re-parse (a QEMU boot whose DTB was not found, #1788) and
     * it stays current after this suite. */
    set_test_totalsize(real_total);
    TEST_ASSERT_TRUE(dtb_get_blob_range(&addr, &size));
}

/* ============================================================================
 * Candidate checks (dtb_check_header / dtb_check_struct) and the QEMU boot
 * blob (#1788). QEMU enters an ELF with x0 = 0; dtb_qemu_find_boot_blob
 * finds QEMU's DTB in memory, and these checks are all that stand between
 * whatever is at that address and the parser.
 * ============================================================================ */

/* Header of a plausible blob at physical `pa`: 1 MB totalsize, blocks as
 * QEMU 8.2's virt DTB lays them out. */
#define CAND_REGION_LO 0x0ull
#define CAND_REGION_HI 0x08000000ull
static void fill_candidate(struct fdt_header *hdr)
{
    fill_header(hdr, FDT_MAGIC, FDT_VERSION, 0x40, 0x1d14, 0x100000);
    hdr->off_dt_strings  = cpu_to_be32(0x1d54);
    hdr->size_dt_strings = cpu_to_be32(0x1cd);
    hdr->off_mem_rsvmap  = cpu_to_be32(0x30);
}

static int check_cand(const struct fdt_header *hdr, uint64_t pa,
                      uint64_t excl_lo, uint64_t excl_hi, uint32_t *used)
{
    return dtb_check_header(hdr, pa, CAND_REGION_LO, CAND_REGION_HI,
                            excl_lo, excl_hi, used);
}

static void test_candidate_accepts_qemu_layout(void)
{
    struct fdt_header hdr;
    fill_candidate(&hdr);
    uint32_t used = 0;
    TEST_ASSERT_EQUAL_INT(FDT_OK, check_cand(&hdr, 0, 0x40000000ull,
                                             0x42000000ull, &used));
    /* end of strings 0x1d54 + 0x1cd = 0x1f21, rounded up to 8 */
    TEST_ASSERT_EQUAL_UINT32(0x1f28, used);
}

static void test_candidate_rejects_bad_magic_and_version(void)
{
    struct fdt_header hdr;
    uint32_t used = 1;
    fill_candidate(&hdr);
    hdr.magic = cpu_to_be32(0x00005A4DU);   /* "MZ": the kernel's own header */
    TEST_ASSERT_EQUAL_INT(FDT_ERR_BADMAGIC, check_cand(&hdr, 0, 0, 0, &used));
    TEST_ASSERT_EQUAL_UINT32(0, used);
    fill_candidate(&hdr);
    hdr.version = cpu_to_be32(FDT_VERSION - 1);
    TEST_ASSERT_EQUAL_INT(FDT_ERR_BADVERSION, check_cand(&hdr, 0, 0, 0, &used));
}

static void test_candidate_rejects_bad_totalsize(void)
{
    struct fdt_header hdr;
    uint32_t used = 0;
    fill_candidate(&hdr);
    hdr.totalsize = cpu_to_be32(0);
    TEST_ASSERT_EQUAL_INT(FDT_ERR_BADRANGE, check_cand(&hdr, 0, 0, 0, &used));
    hdr.totalsize = cpu_to_be32(39);        /* smaller than the header */
    TEST_ASSERT_EQUAL_INT(FDT_ERR_BADRANGE, check_cand(&hdr, 0, 0, 0, &used));
    hdr.totalsize = cpu_to_be32(DTB_MAX_BLOB_SIZE + 1);
    TEST_ASSERT_EQUAL_INT(FDT_ERR_BADRANGE, check_cand(&hdr, 0, 0, 0, &used));
    hdr.totalsize = cpu_to_be32(0xFFFFFFFFu);
    TEST_ASSERT_EQUAL_INT(FDT_ERR_BADRANGE, check_cand(&hdr, 0, 0, 0, &used));
    /* Smaller than its blocks: the strings block would run past the end. */
    hdr.totalsize = cpu_to_be32(0x1f00);
    TEST_ASSERT_EQUAL_INT(FDT_ERR_BADSTRUCT, check_cand(&hdr, 0, 0, 0, &used));
}

static void test_candidate_rejects_blob_outside_region(void)
{
    struct fdt_header hdr;
    uint32_t used = 0;
    fill_candidate(&hdr);
    /* Last MB of the region fits exactly; one byte further does not. */
    TEST_ASSERT_EQUAL_INT(FDT_OK,
                          check_cand(&hdr, CAND_REGION_HI - 0x100000, 0, 0, &used));
    TEST_ASSERT_EQUAL_INT(FDT_ERR_BADRANGE,
                          check_cand(&hdr, CAND_REGION_HI - 0xFFFFF, 0, 0, &used));
    TEST_ASSERT_EQUAL_INT(FDT_ERR_BADRANGE,
                          check_cand(&hdr, CAND_REGION_HI, 0, 0, &used));
    TEST_ASSERT_EQUAL_INT(FDT_ERR_BADRANGE,
                          dtb_check_header(&hdr, 0x1000, 0x2000, 0x8000000,
                                           0, 0, &used));
    /* An empty region accepts nothing. */
    TEST_ASSERT_EQUAL_INT(FDT_ERR_BADRANGE,
                          dtb_check_header(&hdr, 0, 0, 0, 0, 0, &used));
}

static void test_candidate_rejects_overlap_with_kernel(void)
{
    struct fdt_header hdr;
    uint32_t used = 0;
    fill_candidate(&hdr);
    /* Kernel image at [0x200000, 0x400000) inside the region. */
    TEST_ASSERT_EQUAL_INT(FDT_OK,
                          check_cand(&hdr, 0x100000, 0x200000, 0x400000, &used));
    TEST_ASSERT_EQUAL_INT(FDT_ERR_BADRANGE,
                          check_cand(&hdr, 0x100001, 0x200000, 0x400000, &used));
    TEST_ASSERT_EQUAL_INT(FDT_ERR_BADRANGE,
                          check_cand(&hdr, 0x200000, 0x200000, 0x400000, &used));
    TEST_ASSERT_EQUAL_INT(FDT_ERR_BADRANGE,
                          check_cand(&hdr, 0x3FFFFF, 0x200000, 0x400000, &used));
    TEST_ASSERT_EQUAL_INT(FDT_OK,
                          check_cand(&hdr, 0x400000, 0x200000, 0x400000, &used));
    /* A blob at the start of RAM, where the kernel is linked. */
    TEST_ASSERT_EQUAL_INT(FDT_ERR_BADRANGE,
                          dtb_check_header(&hdr, 0x40000000ull, 0x40000000ull,
                                           0x80000000ull, 0x40000000ull,
                                           0x41800000ull, &used));
}

static void test_candidate_rejects_bad_block_offsets(void)
{
    struct fdt_header hdr;
    uint32_t used = 0;

    fill_candidate(&hdr);
    hdr.off_mem_rsvmap = cpu_to_be32(0x10);  /* inside the header */
    TEST_ASSERT_EQUAL_INT(FDT_ERR_BADSTRUCT, check_cand(&hdr, 0, 0, 0, &used));
    hdr.off_mem_rsvmap = cpu_to_be32(0x34);  /* not 8-aligned */
    TEST_ASSERT_EQUAL_INT(FDT_ERR_BADSTRUCT, check_cand(&hdr, 0, 0, 0, &used));
    hdr.off_mem_rsvmap = cpu_to_be32(0x38);  /* no room for the terminator */
    TEST_ASSERT_EQUAL_INT(FDT_ERR_BADSTRUCT, check_cand(&hdr, 0, 0, 0, &used));

    fill_candidate(&hdr);
    hdr.off_dt_struct = cpu_to_be32(0x42);   /* not 4-aligned */
    TEST_ASSERT_EQUAL_INT(FDT_ERR_BADSTRUCT, check_cand(&hdr, 0, 0, 0, &used));

    fill_candidate(&hdr);
    hdr.off_dt_struct  = cpu_to_be32(0xFFFFFFF0u);  /* off + size wraps 32 bits */
    hdr.size_dt_struct = cpu_to_be32(0x100);
    TEST_ASSERT_EQUAL_INT(FDT_ERR_BADSTRUCT, check_cand(&hdr, 0, 0, 0, &used));

    fill_candidate(&hdr);
    hdr.off_dt_strings = cpu_to_be32(0x100); /* inside the structure block */
    TEST_ASSERT_EQUAL_INT(FDT_ERR_BADSTRUCT, check_cand(&hdr, 0, 0, 0, &used));
    hdr.off_dt_strings = cpu_to_be32(0x8);   /* inside the header */
    TEST_ASSERT_EQUAL_INT(FDT_ERR_BADSTRUCT, check_cand(&hdr, 0, 0, 0, &used));

    TEST_ASSERT_EQUAL_INT(FDT_ERR_BADPTR, check_cand(NULL, 0, 0, 0, &used));
    TEST_ASSERT_EQUAL_INT(FDT_ERR_BADPTR, check_cand(&hdr, 0, 0, 0, NULL));
}

/* A make_test_dtb blob with /chosen seeds: a valid tree to break. */
static uint32_t make_seeded_dtb(void)
{
    static const uint8_t rng[32] = { 1, 2, 3, 4 };
    static const uint8_t kaslr[8] = { 9, 8, 7 };
    struct test_dtb_spec spec = {0};
    spec.chosen_rng_seed = rng;
    spec.chosen_rng_seed_len = sizeof(rng);
    spec.chosen_kaslr_seed = kaslr;
    spec.chosen_kaslr_seed_len = sizeof(kaslr);
    return make_test_dtb(g_test_dtb, sizeof(g_test_dtb), &spec);
}

static uint32_t hdr_field(uint32_t byte_off)
{
    const uint8_t *p = g_test_dtb + byte_off;
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static void put_be32_at(uint32_t byte_off, uint32_t v)
{
    uint32_t o = byte_off;
    emit_u32_be(g_test_dtb, &o, v);
}

static void test_struct_check_accepts_well_formed(void)
{
    make_seeded_dtb();
    TEST_ASSERT_EQUAL_INT(FDT_OK, dtb_check_struct(g_test_dtb));
    TEST_ASSERT_EQUAL_INT(FDT_ERR_BADPTR, dtb_check_struct(NULL));
}

static void test_struct_check_rejects_missing_end(void)
{
    make_seeded_dtb();
    uint32_t off_struct = hdr_field(8), size_struct = hdr_field(36);
    /* FDT_END is the last word: make it a NOP, so the walk runs off. */
    put_be32_at(off_struct + size_struct - 4, FDT_NOP);
    TEST_ASSERT_EQUAL_INT(FDT_ERR_BADSTRUCT, dtb_check_struct(g_test_dtb));
}

static void test_struct_check_rejects_unbalanced_nodes(void)
{
    make_seeded_dtb();
    uint32_t off_struct = hdr_field(8), size_struct = hdr_field(36);
    /* The root's END_NODE becomes a NOP: FDT_END is reached at depth 1. */
    put_be32_at(off_struct + size_struct - 8, FDT_NOP);
    TEST_ASSERT_EQUAL_INT(FDT_ERR_BADSTRUCT, dtb_check_struct(g_test_dtb));
}

static void test_struct_check_rejects_bad_property(void)
{
    make_seeded_dtb();
    uint32_t off_struct = hdr_field(8);
    /* Layout: BEGIN_NODE "" (8 B), BEGIN_NODE "chosen" (12 B), then the
     * rng-seed FDT_PROP: token, len, nameoff. */
    uint32_t prop = off_struct + 8 + 12;
    TEST_ASSERT_EQUAL_HEX32(FDT_PROP, hdr_field(prop));
    put_be32_at(prop + 8, hdr_field(32));          /* nameoff = size_strings */
    TEST_ASSERT_EQUAL_INT(FDT_ERR_BADSTRUCT, dtb_check_struct(g_test_dtb));

    make_seeded_dtb();
    put_be32_at(prop + 4, 0x7FFFFFF0u);            /* len past the block */
    TEST_ASSERT_EQUAL_INT(FDT_ERR_BADSTRUCT, dtb_check_struct(g_test_dtb));
}

static void test_struct_check_rejects_unterminated_reserve_map(void)
{
    make_seeded_dtb();
    /* make_test_dtb leaves room for 9 entries before its strings block;
     * point the map at a non-zero word with no terminator before the
     * structure block. */
    uint32_t off_struct = hdr_field(8);
    for (uint32_t o = hdr_field(16); o < off_struct; o += 4) {
        put_be32_at(o, 0x1000u);
    }
    TEST_ASSERT_EQUAL_INT(FDT_ERR_BADSTRUCT, dtb_check_struct(g_test_dtb));
}

static void test_candidate_rejects_strings_over_reserve_map(void)
{
    struct fdt_header hdr;
    uint32_t used = 0;
    fill_candidate(&hdr);
    hdr.off_dt_strings  = cpu_to_be32(0x30);  /* on the map's terminator */
    hdr.size_dt_strings = cpu_to_be32(0x10);
    TEST_ASSERT_EQUAL_INT(FDT_ERR_BADSTRUCT, check_cand(&hdr, 0, 0, 0, &used));
}

static void test_struct_check_rejects_strings_over_reserve_map(void)
{
    make_seeded_dtb();
    /* Point the reserve map at the strings block: the walk finds its
     * terminator in the zero padding after the names, so the map covers
     * them. */
    put_be32_at(16, hdr_field(12));
    TEST_ASSERT_EQUAL_INT(FDT_ERR_BADSTRUCT, dtb_check_struct(g_test_dtb));
}

/* dtb_find_blob, the search dtb_qemu_find_boot_blob runs, pointed at test
 * buffers instead of QEMU's addresses (RAM is mapped one-to-one). */
#define FIND_DST_SIZE 2048u
static uint8_t g_find_dst[FIND_DST_SIZE] __attribute__((aligned(8)));
static uint8_t g_not_a_dtb[64] __attribute__((aligned(8)));

static struct dtb_candidate cand_for(const void *buf, uint32_t size)
{
    struct dtb_candidate c;
    c.pa = (uint64_t)(uintptr_t)buf;
    c.region_lo = c.pa;
    c.region_hi = c.pa + size;
    c.where = "test buffer";
    return c;
}

static bool dst_all(uint8_t v, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) {
        if (g_find_dst[i] != v) {
            return false;
        }
    }
    return true;
}

static void test_find_blob_copies_first_good_candidate(void)
{
    uint32_t total = make_seeded_dtb();
    memset(g_not_a_dtb, 0, sizeof(g_not_a_dtb));
    struct dtb_candidate cand[2] = {
        cand_for(g_not_a_dtb, sizeof(g_not_a_dtb)),
        cand_for(g_test_dtb, sizeof(g_test_dtb)),
    };
    int rc[2] = { 99, 99 };
    memset(g_find_dst, 0xA5, sizeof(g_find_dst));

    const void *got = dtb_find_blob(cand, 2, 0, 0, g_find_dst,
                                    FIND_DST_SIZE, rc);
    TEST_ASSERT_EQUAL_PTR(g_find_dst, got);
    TEST_ASSERT_EQUAL_INT(FDT_ERR_BADMAGIC, rc[0]);
    TEST_ASSERT_EQUAL_INT(FDT_OK, rc[1]);
    TEST_ASSERT_EQUAL_INT(FDT_OK, dtb_check_struct(g_find_dst));
    /* The copy's totalsize is what was copied: at most the source's. */
    uint32_t copied = ((uint32_t)g_find_dst[4] << 24) |
                      ((uint32_t)g_find_dst[5] << 16) |
                      ((uint32_t)g_find_dst[6] << 8) | g_find_dst[7];
    TEST_ASSERT_TRUE(copied > 40u && copied <= total);
    TEST_ASSERT_EQUAL_MEMORY(g_test_dtb + 8, g_find_dst + 8, copied - 8);
}

static void test_find_blob_not_found(void)
{
    make_seeded_dtb();
    memset(g_not_a_dtb, 0, sizeof(g_not_a_dtb));
    /* The real blob, but in a region that ends one byte too early. */
    struct dtb_candidate short_region = cand_for(g_test_dtb, hdr_field(4) - 1);
    struct dtb_candidate cand[2] = {
        cand_for(g_not_a_dtb, sizeof(g_not_a_dtb)),
        short_region,
    };
    int rc[2] = { 99, 99 };
    memset(g_find_dst, 0xA5, sizeof(g_find_dst));

    TEST_ASSERT_NULL(dtb_find_blob(cand, 2, 0, 0, g_find_dst,
                                   FIND_DST_SIZE, rc));
    TEST_ASSERT_EQUAL_INT(FDT_ERR_BADMAGIC, rc[0]);
    TEST_ASSERT_EQUAL_INT(FDT_ERR_BADRANGE, rc[1]);
    TEST_ASSERT_TRUE(dst_all(0xA5, FIND_DST_SIZE));   /* nothing copied */

    /* The kernel-image exclusion: the same blob over an excluded range. */
    struct dtb_candidate whole = cand_for(g_test_dtb, sizeof(g_test_dtb));
    TEST_ASSERT_NULL(dtb_find_blob(&whole, 1, whole.pa + 64, whole.pa + 128,
                                   g_find_dst, FIND_DST_SIZE, rc));
    TEST_ASSERT_EQUAL_INT(FDT_ERR_BADRANGE, rc[0]);
}

static void test_find_blob_too_big_for_buffer(void)
{
    make_seeded_dtb();
    struct dtb_candidate c = cand_for(g_test_dtb, sizeof(g_test_dtb));
    int rc = 99;
    memset(g_find_dst, 0xA5, sizeof(g_find_dst));

    TEST_ASSERT_NULL(dtb_find_blob(&c, 1, 0, 0, g_find_dst, 64, &rc));
    TEST_ASSERT_EQUAL_INT(FDT_ERR_TOOBIG, rc);
    TEST_ASSERT_TRUE(dst_all(0xA5, FIND_DST_SIZE));   /* nothing copied */
}

static void test_find_blob_clears_copy_that_fails_struct_check(void)
{
    make_seeded_dtb();
    uint32_t off_struct = hdr_field(8), size_struct = hdr_field(36);
    put_be32_at(off_struct + size_struct - 4, FDT_NOP);   /* no FDT_END */
    struct dtb_candidate c = cand_for(g_test_dtb, sizeof(g_test_dtb));
    int rc = 99;
    memset(g_find_dst, 0xA5, sizeof(g_find_dst));

    TEST_ASSERT_NULL(dtb_find_blob(&c, 1, 0, 0, g_find_dst,
                                   FIND_DST_SIZE, &rc));
    TEST_ASSERT_EQUAL_INT(FDT_ERR_BADSTRUCT, rc);
    TEST_ASSERT_TRUE(dst_all(0x00, FIND_DST_SIZE));   /* whole buffer cleared */
}

/* The fix-proof for #1788: QEMU enters the test kernel (an ELF loaded with
 * -kernel) with x0 = 0. Before the fix dtb_parse got NULL (code -5) and the
 * boot RNG got no firmware seed: `rng_seed=0B kaslr_seed=0B`. Runs first in
 * the suite, while the boot blob is still the parsed one. */
static void test_qemu_boot_blob_found_and_seeds_absorbed(void)
{
#if defined(PLATFORM_QEMU_VIRT)
    if (boot_source_is_uefi()) {
        TEST_IGNORE_MESSAGE("UEFI-direct boot: the stub hands the DTB over");
    }
    TEST_ASSERT_NOT_NULL_MESSAGE(g_boot_blob,
        "QEMU boot DTB not found (x0 = 0, #1788)");

    /* The blob is the copy inside the kernel image, never address 0. */
    extern char _start[], __kernel_end[];
    uint64_t addr = 0, size = 0;
    TEST_ASSERT_TRUE(dtb_get_blob_range(&addr, &size));
    TEST_ASSERT_TRUE(addr >= (uint64_t)(uintptr_t)_start);
    TEST_ASSERT_TRUE(addr + size <= (uint64_t)(uintptr_t)__kernel_end);
    TEST_ASSERT_EQUAL_INT(FDT_OK, dtb_check_struct(g_boot_blob));

    struct rng_boot_seeds s;
    rng_boot_seeds(&s);
    TEST_ASSERT_TRUE_MESSAGE(s.rng_seed_bytes > 0,
        "boot RNG absorbed no /chosen rng-seed");
    TEST_ASSERT_TRUE_MESSAGE(s.kaslr_seed_bytes > 0,
        "boot RNG absorbed no /chosen kaslr-seed");
#else
    TEST_IGNORE_MESSAGE("QEMU virt only");
#endif
}

static void test_boot_blob_restored(void)
{
    if (g_boot_blob == NULL) {
        TEST_IGNORE_MESSAGE("no boot DTB to restore");
    }
    TEST_ASSERT_EQUAL_PTR(g_boot_blob, dtb_get_blob());
}

/* The CPU count smp_init uses is the platform's constant, not a count from
 * the device tree (#1867). The literals are the values every board has been
 * booting with, so a changed constant or a new source for it shows here. */
static void test_cpu_count_is_the_platform_constant(void)
{
#if defined(PLATFORM_JETSON_ORIN_NANO)
    TEST_ASSERT_EQUAL_UINT32(6, cpu_count);
#else   /* QEMU virt and Pi 5; this file is ARM64 only */
    TEST_ASSERT_EQUAL_UINT32(4, cpu_count);
#endif
    TEST_ASSERT_EQUAL_UINT32(CPU_MAX, cpu_count);
}

int test_suite_dtb(void)
{
    UnityBegin("DTB Parser Tests");

    g_boot_blob = dtb_get_blob();

    RUN_TEST(test_qemu_boot_blob_found_and_seeds_absorbed);
    RUN_TEST(test_cpu_count_is_the_platform_constant);

    RUN_TEST(test_dtb_validate_rejects_null);
    RUN_TEST(test_dtb_validate_rejects_bad_magic);
    RUN_TEST(test_dtb_validate_rejects_old_version);
    RUN_TEST(test_dtb_validate_accepts_well_formed);
    RUN_TEST(test_dtb_validate_rejects_struct_past_total);
    RUN_TEST(test_dtb_validate_rejects_overflow);

    RUN_TEST(test_memreserve_header_single_entry);
    RUN_TEST(test_memreserve_header_multiple_entries);
    RUN_TEST(test_memreserve_root_property_pi_convention);
    RUN_TEST(test_memreserve_both_encodings_concatenated);
    RUN_TEST(test_memreserve_absent_returns_zero);

    RUN_TEST(test_chosen_rng_and_kaslr_seed);
    RUN_TEST(test_chosen_bootloader_metadata);
    RUN_TEST(test_chosen_absent_returns_zero);
    RUN_TEST(test_chosen_long_bootloader_version_truncated);

    RUN_TEST(test_blob_range_reports_parsed_blob);
    RUN_TEST(test_blob_range_rejects_oversized_totalsize);

    RUN_TEST(test_candidate_accepts_qemu_layout);
    RUN_TEST(test_candidate_rejects_bad_magic_and_version);
    RUN_TEST(test_candidate_rejects_bad_totalsize);
    RUN_TEST(test_candidate_rejects_blob_outside_region);
    RUN_TEST(test_candidate_rejects_overlap_with_kernel);
    RUN_TEST(test_candidate_rejects_bad_block_offsets);
    RUN_TEST(test_struct_check_accepts_well_formed);
    RUN_TEST(test_struct_check_rejects_missing_end);
    RUN_TEST(test_struct_check_rejects_unbalanced_nodes);
    RUN_TEST(test_struct_check_rejects_bad_property);
    RUN_TEST(test_struct_check_rejects_unterminated_reserve_map);
    RUN_TEST(test_candidate_rejects_strings_over_reserve_map);
    RUN_TEST(test_struct_check_rejects_strings_over_reserve_map);
    RUN_TEST(test_find_blob_copies_first_good_candidate);
    RUN_TEST(test_find_blob_not_found);
    RUN_TEST(test_find_blob_too_big_for_buffer);
    RUN_TEST(test_find_blob_clears_copy_that_fails_struct_check);

    /* Outside RUN_TEST, so it happens even when a test above failed. */
    if (g_boot_blob != NULL) {
        (void)dtb_parse(g_boot_blob);
    }
    RUN_TEST(test_boot_blob_restored);

    return UnityEnd();
}
