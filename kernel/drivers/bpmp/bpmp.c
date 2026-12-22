/*
 * kernel/drivers/bpmp/bpmp.c - Public BPMP API (Tegra234)
 *
 * Glue layer tying hsp.c + ivc.c + mrq.c together behind the public
 * bpmp.h interface. Replaces the old monolithic kernel/drivers/bpmp.c
 * that shipped with #190 and never successfully completed a single
 * MRQ round-trip on the former kexec boot (root causes: wrong IVC struct
 * layout, missing handshake, hardcoded doorbell offset).
 */

#include "platform.h"
#include "bpmp.h"

#if defined(PLATFORM_JETSON_ORIN_NANO)

#include "hsp.h"
#include "ivc.h"
#include "mrq.h"
#include "debug.h"
#include <stdbool.h>
#include <stdint.h>

static bool g_bpmp_initialised;

/* #1161: see bpmp_set_post_op_hook in bpmp.h. */
static bpmp_post_op_hook_t g_post_op_hook;
static bool g_in_post_op_hook;

void bpmp_set_post_op_hook(bpmp_post_op_hook_t hook)
{
    g_post_op_hook = hook;
}

static int post_op(const char *op, uint32_t id, int rc)
{
    bpmp_post_op_hook_t hook = g_post_op_hook;
    if (hook != NULL && !g_in_post_op_hook) {
        g_in_post_op_hook = true;
        hook(op, id, rc);
        g_in_post_op_hook = false;
    }
    return rc;
}

int bpmp_init(void)
{
    if (g_bpmp_initialised) {
        return 0;
    }

    int rc = hsp_init(HSP_TOP_BASE);
    if (rc != 0) {
        WARN("BPMP: hsp_init failed rc=%d", rc);
        return rc;
    }

    rc = mrq_init(BPMP_TX_BASE, BPMP_RX_BASE);
    if (rc != 0) {
        WARN("BPMP: mrq_init failed rc=%d", rc);
        return rc;
    }

    g_bpmp_initialised = true;
    return 0;
}

bool bpmp_is_available(void)
{
    if (!g_bpmp_initialised) {
        return false;
    }

    /*
     * MRQ_PING payload is a 4-byte challenge (see linux-bpmp-abi.h
     * struct mrq_ping_request). BPMP replies with reply = challenge
     * left-shifted by 1, carry-bit discarded (per the ABI doc,
     * not a rotate).
     */
    uint32_t challenge = 0xDEADBEEF;
    uint32_t expected  = challenge << 1;
    uint32_t reply     = 0;
    int32_t  err       = -1;

    int rc = mrq_send(MRQ_PING,
                      &challenge, sizeof(challenge),
                      &reply, sizeof(reply),
                      &err);
    if (rc != 0) {
        WARN("BPMP: MRQ_PING transport rc=%d", rc);
        return false;
    }
    if (err != 0) {
        WARN("BPMP: MRQ_PING rejected by firmware (err=%ld)", (long)err);
        return false;
    }
    if (reply != expected) {
        WARN("BPMP: MRQ_PING reply mismatch (reply=0x%08lx expected=0x%08lx)",
             (unsigned long)reply, (unsigned long)expected);
        return false;
    }
    INFO("BPMP: MRQ_PING OK (reply=0x%08lx)", (unsigned long)reply);
    return true;
}

/* ============================================================================
 * MRQ_CLK wrappers
 * ============================================================================ */

struct mrq_clk_payload_v1 {
    uint32_t cmd_and_id;
    uint32_t reserved[3];
};

static int bpmp_clk_command(uint32_t cmd, uint32_t clock_id)
{
    if (!g_bpmp_initialised) {
        return -1;
    }

    struct mrq_clk_payload_v1 req = {
        .cmd_and_id = MRQ_CLK_CMD_AND_ID(cmd, clock_id),
    };

    int32_t err = 0;
    int rc = mrq_send(MRQ_CLK, &req, sizeof(req), NULL, 0, &err);
    if (rc != 0) {
        return rc;
    }
    return (int)err;
}

int bpmp_clk_enable(uint32_t clock_id)
{
    return post_op("clk_enable", clock_id,
                   bpmp_clk_command(CMD_CLK_ENABLE, clock_id));
}

int bpmp_clk_disable(uint32_t clock_id)
{
    return post_op("clk_disable", clock_id,
                   bpmp_clk_command(CMD_CLK_DISABLE, clock_id));
}

int bpmp_clk_is_enabled(uint32_t clock_id, int *state_out)
{
    if (!g_bpmp_initialised || state_out == NULL) {
        return -1;
    }

    struct mrq_clk_payload_v1 req = {
        .cmd_and_id = MRQ_CLK_CMD_AND_ID(CMD_CLK_IS_ENABLED, clock_id),
    };

    /* Response is struct cmd_clk_is_enabled_response { int32_t state; } */
    int32_t reply_state = 0;
    int32_t err = 0;
    int rc = mrq_send(MRQ_CLK, &req, sizeof(req),
                      &reply_state, sizeof(reply_state),
                      &err);
    if (rc != 0) {
        return rc;
    }
    if (err != 0) {
        return (int)err;
    }

    *state_out = (int)reply_state;
    return 0;
}

/*
 * MRQ_CLK / CMD_CLK_SET_RATE wire format (Linux bpmp-abi.h:1515):
 *   request:  cmd_and_id (1 word) | int32_t unused | int64_t rate
 *   response: int64_t actual_rate
 * 16-byte request body, 8-byte response body.
 */
struct mrq_clk_set_rate_request {
    uint32_t cmd_and_id;
    int32_t  unused;
    int64_t  rate;
} __attribute__((packed));

struct mrq_clk_set_rate_response {
    int64_t rate;
} __attribute__((packed));

int bpmp_emc_floor_khz(uint32_t client_id, uint32_t floor_khz, uint64_t *rate_hz_out)
{
    if (!g_bpmp_initialised) {
        return -1;
    }
    /* MRQ_BWMGR_INT / CMD_BWMGR_INT_CALC_AND_SET (bpmp-abi.h), what
     * tegra234_mc_icc_set sends. Packed: 4 + 16 + 1 bytes. */
    struct __attribute__((packed)) {
        uint32_t cmd;
        uint32_t client_id;
        uint32_t niso_bw;
        uint32_t iso_bw;
        uint32_t mc_floor;
        uint8_t floor_unit;
    } req = {
        .cmd = 2u,          /* CMD_BWMGR_INT_CALC_AND_SET */
        .client_id = client_id,
        .mc_floor = floor_khz,
        .floor_unit = 1u,   /* BWMGR_INT_UNIT_KHZ */
    };
    uint64_t rate = 0;
    int32_t err = 0;
    int rc = mrq_send(83u /* MRQ_BWMGR_INT */, &req, sizeof(req), &rate, sizeof(rate), &err);
    if (rc != 0) {
        return post_op("bwmgr_floor", client_id, rc);
    }
    if (err != 0) {
        return post_op("bwmgr_floor", client_id, (int)err);
    }
    if (rate_hz_out) {
        *rate_hz_out = rate;
    }
    return post_op("bwmgr_floor", client_id, 0);
}

int bpmp_clk_set_rate(uint32_t clock_id, uint64_t rate_hz,
                      uint64_t *actual_hz_out)
{
    if (!g_bpmp_initialised) {
        return -1;
    }

    struct mrq_clk_set_rate_request req = {
        .cmd_and_id = MRQ_CLK_CMD_AND_ID(CMD_CLK_SET_RATE, clock_id),
        .unused     = 0,
        .rate       = (int64_t)rate_hz,
    };

    struct mrq_clk_set_rate_response resp = { .rate = 0 };
    int32_t err = 0;
    int rc = mrq_send(MRQ_CLK, &req, sizeof(req),
                      &resp, sizeof(resp), &err);
    if (rc != 0) {
        return post_op("clk_set_rate", clock_id, rc);
    }
    if (err != 0) {
        return post_op("clk_set_rate", clock_id, (int)err);
    }

    if (actual_hz_out) {
        *actual_hz_out = (uint64_t)resp.rate;
    }
    return post_op("clk_set_rate", clock_id, 0);
}

/*
 * CMD_CLK_SET_PARENT / CMD_CLK_GET_PARENT (Linux bpmp-abi.h
 * cmd_clk_set_parent_request / _response): the request body is a
 * uint32_t parent_id (empty for GET), the response a uint32_t parent_id.
 */
struct mrq_clk_parent_request {
    uint32_t cmd_and_id;
    uint32_t parent_id;
} __attribute__((packed));

int bpmp_clk_set_parent(uint32_t clock_id, uint32_t parent_id,
                        uint32_t *parent_out)
{
    if (!g_bpmp_initialised) {
        return -1;
    }
    struct mrq_clk_parent_request req = {
        .cmd_and_id = MRQ_CLK_CMD_AND_ID(CMD_CLK_SET_PARENT, clock_id),
        .parent_id  = parent_id,
    };
    uint32_t got = 0;
    int32_t err = 0;
    int rc = mrq_send(MRQ_CLK, &req, sizeof(req), &got, sizeof(got), &err);
    if (rc != 0) {
        return post_op("clk_set_parent", clock_id, rc);
    }
    if (err != 0) {
        return post_op("clk_set_parent", clock_id, (int)err);
    }
    if (parent_out) {
        *parent_out = got;
    }
    return post_op("clk_set_parent", clock_id, 0);
}

int bpmp_clk_get_parent(uint32_t clock_id, uint32_t *parent_out)
{
    if (!g_bpmp_initialised || parent_out == NULL) {
        return -1;
    }
    struct mrq_clk_payload_v1 req = {
        .cmd_and_id = MRQ_CLK_CMD_AND_ID(CMD_CLK_GET_PARENT, clock_id),
    };
    uint32_t got = 0;
    int32_t err = 0;
    int rc = mrq_send(MRQ_CLK, &req, sizeof(req), &got, sizeof(got), &err);
    if (rc != 0) {
        return rc;
    }
    if (err != 0) {
        return (int)err;
    }
    *parent_out = got;
    return 0;
}

/* CMD_CLK_GET_RATE: empty request body, response int64_t rate. */
int bpmp_clk_get_rate(uint32_t clock_id, uint64_t *rate_hz_out)
{
    if (!g_bpmp_initialised || rate_hz_out == NULL) {
        return -1;
    }

    struct mrq_clk_payload_v1 req = {
        .cmd_and_id = MRQ_CLK_CMD_AND_ID(CMD_CLK_GET_RATE, clock_id),
    };
    struct mrq_clk_set_rate_response resp = { .rate = 0 };
    int32_t err = 0;
    int rc = mrq_send(MRQ_CLK, &req, sizeof(req),
                      &resp, sizeof(resp), &err);
    if (rc != 0) {
        return rc;
    }
    if (err != 0) {
        return (int)err;
    }
    *rate_hz_out = (uint64_t)resp.rate;
    return 0;
}

/* ============================================================================
 * MRQ_RESET wrappers
 * ============================================================================ */

struct mrq_reset_request {
    uint32_t cmd;
    uint32_t reset_id;
};

static int bpmp_reset_command(uint32_t cmd, uint32_t reset_id)
{
    if (!g_bpmp_initialised) {
        return -1;
    }

    struct mrq_reset_request req = { .cmd = cmd, .reset_id = reset_id };

    int32_t err = 0;
    int rc = mrq_send(MRQ_RESET, &req, sizeof(req), NULL, 0, &err);
    if (rc != 0) {
        return rc;
    }
    return (int)err;
}

int bpmp_reset_assert(uint32_t reset_id)
{
    return post_op("reset_assert", reset_id,
                   bpmp_reset_command(CMD_RESET_ASSERT, reset_id));
}

int bpmp_reset_deassert(uint32_t reset_id)
{
    return post_op("reset_deassert", reset_id,
                   bpmp_reset_command(CMD_RESET_DEASSERT, reset_id));
}

/* CMD_RESET_MODULE: BPMP asserts the reset, waits and deasserts it,
 * which is what Linux's reset_control_reset sends. */
int bpmp_reset_module(uint32_t reset_id)
{
    return post_op("reset_module", reset_id,
                   bpmp_reset_command(CMD_RESET_MODULE, reset_id));
}

/* ============================================================================
 * MRQ_UPHY
 * ============================================================================ */

/*
 * Wire layout from ~/slmos-ref/linux/linux-bpmp-abi.h struct mrq_uphy_request:
 *
 *   offset 0   uint16_t lane
 *   offset 2   uint16_t cmd
 *   offset 4+  union { sub-command payloads }
 *
 * For CMD_UPHY_PCIE_CONTROLLER_STATE the sub-command payload is:
 *   offset 4   uint8_t pcie_controller
 *   offset 5   uint8_t enable
 * Total packed size: 6 bytes (Linux quotes "6" in the ABI doc
 * "Minimum payload length" table).
 */
struct mrq_uphy_ctrl_state_payload {
    uint16_t lane;                /* 0 — we don't target a specific lane */
    uint16_t cmd;                 /* CMD_UPHY_PCIE_CONTROLLER_STATE */
    uint8_t  pcie_controller;
    uint8_t  enable;
};

int bpmp_uphy_pcie_controller_state(uint32_t pcie_controller_id, bool enable)
{
    if (!g_bpmp_initialised) {
        return -1;
    }

    struct mrq_uphy_ctrl_state_payload req = {
        .lane            = 0,
        .cmd             = CMD_UPHY_PCIE_CONTROLLER_STATE,
        .pcie_controller = (uint8_t)(pcie_controller_id & 0xFF),
        .enable          = enable ? 1u : 0u,
    };

    int32_t err = 0;
    int rc = mrq_send(MRQ_UPHY, &req, sizeof(req), NULL, 0, &err);
    return post_op("uphy_pcie", pcie_controller_id, rc != 0 ? rc : (int)err);
}

/* ============================================================================
 * MRQ_PG (Power Gate / Power Domain)
 * ============================================================================ */

/*
 * linux-bpmp-abi.h struct mrq_pg_request for CMD_PG_SET_STATE:
 *   offset 0   uint32  cmd    (1 = CMD_PG_SET_STATE)
 *   offset 4   uint32  id     (TEGRA234_POWER_DOMAIN_*)
 *   offset 8   uint32  state  (PG_STATE_ON=1, _OFF=0)
 * Total 12 bytes (matches ABI doc).
 */
struct mrq_pg_set_state_payload {
    uint32_t cmd;
    uint32_t id;
    uint32_t state;
};

int bpmp_pg_set_state(uint32_t domain_id, bool on)
{
    if (!g_bpmp_initialised) {
        return -1;
    }

    struct mrq_pg_set_state_payload req = {
        .cmd   = CMD_PG_SET_STATE,
        .id    = domain_id,
        .state = on ? PG_STATE_ON : PG_STATE_OFF,
    };

    int32_t err = 0;
    int rc = mrq_send(MRQ_PG, &req, sizeof(req), NULL, 0, &err);
    return post_op(on ? "pg_on" : "pg_off", domain_id, rc != 0 ? rc : (int)err);
}

/* CMD_PG_GET_STATE (linux-bpmp-abi.h struct cmd_pg_get_state_response):
 * same 12-byte request as SET_STATE (state word unused), 4-byte reply.
 * Read-only: a query, never a power change. */
int bpmp_pg_get_state(uint32_t domain_id, int *state_out)
{
    if (!g_bpmp_initialised || state_out == NULL) {
        return -1;
    }

    struct mrq_pg_set_state_payload req = {
        .cmd   = CMD_PG_GET_STATE,
        .id    = domain_id,
        .state = 0,
    };

    uint32_t reply_state = 0;
    int32_t err = 0;
    int rc = mrq_send(MRQ_PG, &req, sizeof(req),
                      &reply_state, sizeof(reply_state), &err);
    if (rc != 0) {
        return rc;
    }
    if (err != 0) {
        return (int)err;
    }
    *state_out = (int)reply_state;
    return 0;
}

_Static_assert(sizeof(struct bpmp_thermal_request) == 20,
               "MRQ_THERMAL request is the 20-byte Linux ABI struct");

int bpmp_thermal_get_temp(uint32_t zone, int32_t *temp_mc)
{
    if (!g_bpmp_initialised || temp_mc == NULL) {
        return -1;
    }

    struct bpmp_thermal_request req = {
        .type = CMD_THERMAL_GET_TEMP,
        .zone = zone,
    };
    /* Response: struct cmd_thermal_get_temp_response { int32_t temp; } */
    int32_t temp = 0;
    int32_t err = 0;
    int rc = mrq_send(MRQ_THERMAL, &req, sizeof(req), &temp, sizeof(temp), &err);
    if (rc != 0) {
        return post_op("thermal", zone, rc);
    }
    if (err != 0) {
        return post_op("thermal", zone, (int)err);
    }
    *temp_mc = temp;
    return post_op("thermal", zone, 0);
}

/* linux-bpmp-abi.h struct mrq_debug_request / mrq_debug_response for the
 * three commands used here: a command word, then the file name or the fd. */
#define BPMP_DEBUG_NAME_MAX  (IVC_DATA_MAX - 4u)
#define BPMP_DEBUG_READ_MAX  (IVC_DATA_MAX - 4u)
/* The first debug request of a boot took longer than mrq_send()'s 100 ms. */
#define BPMP_DEBUG_TIMEOUT_US 2000000u

struct mrq_debug_open_payload {
    uint32_t cmd;
    char name[BPMP_DEBUG_NAME_MAX];
};
struct mrq_debug_fd_payload {
    uint32_t cmd;
    uint32_t fd;
};
struct mrq_debug_open_reply {
    uint32_t fd;
    uint32_t datalen;
};
struct mrq_debug_read_reply {
    uint32_t readlen;
    char data[BPMP_DEBUG_READ_MAX];
};
_Static_assert(sizeof(struct mrq_debug_open_payload) == IVC_DATA_MAX &&
               sizeof(struct mrq_debug_read_reply) == IVC_DATA_MAX,
               "MRQ_DEBUG open request and read reply fill one IVC frame");

int bpmp_debug_read(const char *path, char *buf, uint32_t cap)
{
    if (!g_bpmp_initialised || path == NULL || buf == NULL || cap == 0u) {
        return -1;
    }
    buf[0] = '\0';

    struct mrq_debug_open_payload open_req = { .cmd = CMD_DEBUG_OPEN_RO };
    uint32_t n = 0;
    for (; path[n] != '\0'; n++) {
        if (n >= BPMP_DEBUG_NAME_MAX - 1u) {
            return -1;
        }
        open_req.name[n] = path[n];
    }

    struct mrq_debug_open_reply file = { 0 };
    int32_t err = 0;
    int rc = mrq_send_timeout(MRQ_DEBUG, &open_req, sizeof(open_req), &file, sizeof(file), &err,
                              BPMP_DEBUG_TIMEOUT_US);
    if (rc != 0 || err != 0) {
        return rc != 0 ? rc : (int)err;
    }

    struct mrq_debug_fd_payload fd_req = { .cmd = CMD_DEBUG_READ, .fd = file.fd };
    uint32_t got = 0;
    while (got < file.datalen && got < cap - 1u) {
        struct mrq_debug_read_reply r = { 0 };
        rc = mrq_send_timeout(MRQ_DEBUG, &fd_req, sizeof(fd_req), &r, sizeof(r), &err,
                              BPMP_DEBUG_TIMEOUT_US);
        if (rc != 0 || err != 0) {
            break;
        }
        if (r.readlen == 0u || r.readlen > sizeof(r.data)) {
            rc = -5;    /* fail, so that cut text is not taken as the file's */
            break;
        }
        for (uint32_t i = 0; i < r.readlen && got < cap - 1u; i++) {
            buf[got++] = r.data[i];
        }
    }
    buf[got] = '\0';

    /* Close even after a failed read: BPMP allows one open file. */
    fd_req.cmd = CMD_DEBUG_CLOSE;
    int32_t cerr = 0;
    int crc = mrq_send_timeout(MRQ_DEBUG, &fd_req, sizeof(fd_req), NULL, 0, &cerr,
                               BPMP_DEBUG_TIMEOUT_US);
    if (rc != 0 || err != 0) {
        return rc != 0 ? rc : (int)err;
    }
    return crc != 0 ? crc : (int)cerr;
}

#else /* !PLATFORM_JETSON_ORIN_NANO */

/* Stubs for QEMU / Pi 5 / x86-64. */

int  bpmp_init(void)                         { return 0; }
bool bpmp_is_available(void)                 { return false; }
int  bpmp_clk_enable(uint32_t id)            { (void)id; return 0; }
int  bpmp_clk_disable(uint32_t id)           { (void)id; return 0; }
int  bpmp_clk_is_enabled(uint32_t id, int *out) { (void)id; if (out) *out = 0; return 0; }
int  bpmp_clk_set_rate(uint32_t id, uint64_t rate, uint64_t *out) { (void)id; (void)rate; if (out) *out = 0; return 0; }
int  bpmp_clk_get_rate(uint32_t id, uint64_t *out) { (void)id; if (out) *out = 0; return -1; }
int  bpmp_emc_floor_khz(uint32_t id, uint32_t khz, uint64_t *out) { (void)id; (void)khz; if (out) *out = 0; return -1; }
int  bpmp_reset_assert(uint32_t id)          { (void)id; return 0; }
int  bpmp_reset_deassert(uint32_t id)        { (void)id; return 0; }
int  bpmp_reset_module(uint32_t id)          { (void)id; return 0; }
int  bpmp_clk_set_parent(uint32_t id, uint32_t parent, uint32_t *out) { (void)id; if (out) { *out = parent; } return 0; }
int  bpmp_clk_get_parent(uint32_t id, uint32_t *out) { (void)id; if (out) { *out = 0; } return -1; }
int  bpmp_uphy_pcie_controller_state(uint32_t id, bool en) { (void)id; (void)en; return 0; }
int  bpmp_pg_set_state(uint32_t id, bool on) { (void)id; (void)on; return 0; }
int  bpmp_pg_get_state(uint32_t id, int *out) { (void)id; if (out) *out = 0; return -1; }
/* No BPMP: there is no temperature to report. */
int  bpmp_thermal_get_temp(uint32_t zone, int32_t *t) { (void)zone; (void)t; return -1; }
int  bpmp_debug_read(const char *path, char *buf, uint32_t cap) { (void)path; if (buf && cap) { buf[0] = '\0'; } return -1; }
void bpmp_set_post_op_hook(bpmp_post_op_hook_t hook) { (void)hook; }

#endif /* PLATFORM_JETSON_ORIN_NANO */
