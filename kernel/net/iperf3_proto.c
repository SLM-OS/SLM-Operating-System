/*
 * iperf3 wire protocol, server side (#25). See iperf3_proto.h.
 *
 * Pure code (no lwIP, no allocation) so the framing, the parameter and
 * results JSON and the UDP accounting are unit-tested on canned
 * exchanges captured from a real iperf3 3.16 (kernel/tests/test_iperf3.c).
 */

#include "iperf3_proto.h"

#include <string.h>

/* -------------------------------------------------------------------------- */
/* Byte order helpers                                                          */
/* -------------------------------------------------------------------------- */

void iperf3_put_be32(uint8_t out[4], uint32_t v)
{
    out[0] = (uint8_t)(v >> 24);
    out[1] = (uint8_t)(v >> 16);
    out[2] = (uint8_t)(v >> 8);
    out[3] = (uint8_t)v;
}

uint32_t iperf3_get_be32(const uint8_t in[4])
{
    return ((uint32_t)in[0] << 24) | ((uint32_t)in[1] << 16) |
           ((uint32_t)in[2] << 8) | (uint32_t)in[3];
}

/* -------------------------------------------------------------------------- */
/* Minimal JSON reader: top-level keys of one object                           */
/* -------------------------------------------------------------------------- */

struct jv {
    const char *p;    /* first byte of the value */
    size_t n;         /* value length */
};

static size_t skip_ws(const char *s, size_t i, size_t len)
{
    while (i < len && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r')) {
        i++;
    }
    return i;
}

/* Index just past a JSON string starting at s[i] == '"', or 0 on error. */
static size_t skip_string(const char *s, size_t i, size_t len)
{
    i++;
    while (i < len) {
        if (s[i] == '\\') {
            i += 2;
            continue;
        }
        if (s[i] == '"') {
            return i + 1;
        }
        i++;
    }
    return 0;
}

/* Index just past the value starting at s[i], or 0 on error. */
static size_t skip_value(const char *s, size_t i, size_t len)
{
    if (i >= len) {
        return 0;
    }
    if (s[i] == '"') {
        return skip_string(s, i, len);
    }
    if (s[i] == '{' || s[i] == '[') {
        int depth = 0;
        while (i < len) {
            char c = s[i];
            if (c == '"') {
                i = skip_string(s, i, len);
                if (i == 0) {
                    return 0;
                }
                continue;
            }
            if (c == '{' || c == '[') {
                depth++;
            } else if (c == '}' || c == ']') {
                depth--;
                if (depth == 0) {
                    return i + 1;
                }
            }
            i++;
        }
        return 0;
    }
    /* number, true, false, null */
    size_t start = i;
    while (i < len && s[i] != ',' && s[i] != '}' && s[i] != ']' &&
           s[i] != ' ' && s[i] != '\n' && s[i] != '\r' && s[i] != '\t') {
        i++;
    }
    return i > start ? i : 0;
}

/*
 * Visit every key of the object occupying s[0..len). Calls fn for each
 * key/value; returns 0 if the object is well formed, -1 otherwise.
 */
typedef void (*jv_visit_fn)(const char *key, size_t klen, struct jv v, void *ctx);

static int json_object_walk(const char *s, size_t len, jv_visit_fn fn, void *ctx)
{
    size_t i = skip_ws(s, 0, len);
    if (i >= len || s[i] != '{') {
        return -1;
    }
    i = skip_ws(s, i + 1, len);
    if (i < len && s[i] == '}') {
        return 0;
    }
    while (i < len) {
        if (s[i] != '"') {
            return -1;
        }
        size_t kend = skip_string(s, i, len);
        if (kend == 0) {
            return -1;
        }
        const char *key = s + i + 1;
        size_t klen = kend - i - 2;
        i = skip_ws(s, kend, len);
        if (i >= len || s[i] != ':') {
            return -1;
        }
        i = skip_ws(s, i + 1, len);
        size_t vend = skip_value(s, i, len);
        if (vend == 0) {
            return -1;
        }
        struct jv v = { s + i, vend - i };
        fn(key, klen, v, ctx);
        i = skip_ws(s, vend, len);
        if (i < len && s[i] == ',') {
            i = skip_ws(s, i + 1, len);
            continue;
        }
        if (i < len && s[i] == '}') {
            return 0;
        }
        return -1;
    }
    return -1;
}

static bool key_is(const char *key, size_t klen, const char *want)
{
    size_t n = strlen(want);
    return n == klen && memcmp(key, want, n) == 0;
}

/*
 * Parse a JSON number as an integer scaled by 10^scale (scale 0: the
 * integer part; scale 9: nanos of a seconds value). Fraction digits
 * beyond the scale are truncated; exponents are honoured. Returns 0 on
 * success, -1 if not a number.
 */
static int jv_number_scaled(struct jv v, int scale, int64_t *out)
{
    size_t i = 0;
    bool neg = false;
    if (i < v.n && (v.p[i] == '-' || v.p[i] == '+')) {
        neg = v.p[i] == '-';
        i++;
    }
    if (i >= v.n || v.p[i] < '0' || v.p[i] > '9') {
        return -1;
    }
    /* Collect up to 19 significant digits into mant with exp10 so that
     * value = mant * 10^exp10. */
    uint64_t mant = 0;
    int exp10 = 0;
    int digits = 0;
    while (i < v.n && v.p[i] >= '0' && v.p[i] <= '9') {
        if (digits < 18) {
            mant = mant * 10 + (uint64_t)(v.p[i] - '0');
            if (mant != 0) {
                digits++;
            }
        } else {
            exp10++;
        }
        i++;
    }
    if (i < v.n && v.p[i] == '.') {
        i++;
        while (i < v.n && v.p[i] >= '0' && v.p[i] <= '9') {
            if (digits < 18) {
                mant = mant * 10 + (uint64_t)(v.p[i] - '0');
                if (mant != 0) {
                    digits++;
                }
                exp10--;
            }
            i++;
        }
    }
    if (i < v.n && (v.p[i] == 'e' || v.p[i] == 'E')) {
        i++;
        bool eneg = false;
        if (i < v.n && (v.p[i] == '-' || v.p[i] == '+')) {
            eneg = v.p[i] == '-';
            i++;
        }
        int e = 0;
        while (i < v.n && v.p[i] >= '0' && v.p[i] <= '9') {
            if (e < 1000) {
                e = e * 10 + (v.p[i] - '0');
            }
            i++;
        }
        exp10 += eneg ? -e : e;
    }
    if (i != v.n) {
        return -1;
    }
    exp10 += scale;
    while (exp10 > 0) {
        if (mant > (uint64_t)INT64_MAX / 10) {
            mant = (uint64_t)INT64_MAX;
            break;
        }
        mant *= 10;
        exp10--;
    }
    while (exp10 < 0 && mant != 0) {
        mant /= 10;
        exp10++;
    }
    if (mant > (uint64_t)INT64_MAX) {
        mant = (uint64_t)INT64_MAX;
    }
    *out = neg ? -(int64_t)mant : (int64_t)mant;
    return 0;
}

static int64_t jv_int(struct jv v, int64_t dflt)
{
    int64_t x;
    return jv_number_scaled(v, 0, &x) == 0 ? x : dflt;
}

/* cJSON "item present" semantics: get_parameters() treats any value as set. */
static bool jv_truthy(struct jv v)
{
    return !(v.n == 5 && memcmp(v.p, "false", 5) == 0) &&
           !(v.n == 4 && memcmp(v.p, "null", 4) == 0);
}

/* -------------------------------------------------------------------------- */
/* Parameters                                                                  */
/* -------------------------------------------------------------------------- */

static int32_t clamp_i32(int64_t v)
{
    if (v > INT32_MAX) return INT32_MAX;
    if (v < INT32_MIN) return INT32_MIN;
    return (int32_t)v;
}

static uint32_t clamp_u32(int64_t v)
{
    if (v < 0) return 0;
    if (v > (int64_t)UINT32_MAX) return UINT32_MAX;
    return (uint32_t)v;
}

static void params_visit(const char *key, size_t klen, struct jv v, void *ctx)
{
    struct iperf3_params *p = ctx;
    /* get_parameters() sets the protocol, reverse, nodelay,
     * bidirectional and udp_counters_64bit flags on presence alone. */
    if (key_is(key, klen, "tcp")) {
        p->tcp = true;
    } else if (key_is(key, klen, "udp")) {
        p->udp = true;
    } else if (key_is(key, klen, "sctp")) {
        p->sctp = true;
    } else if (key_is(key, klen, "reverse")) {
        p->reverse = jv_truthy(v);
    } else if (key_is(key, klen, "bidirectional")) {
        p->bidirectional = jv_truthy(v);
    } else if (key_is(key, klen, "nodelay")) {
        p->nodelay = jv_truthy(v);
    } else if (key_is(key, klen, "udp_counters_64bit")) {
        p->udp_counters_64bit = jv_truthy(v);
    } else if (key_is(key, klen, "omit")) {
        p->omit = clamp_i32(jv_int(v, 0));
    } else if (key_is(key, klen, "time")) {
        p->duration = clamp_i32(jv_int(v, 0));
    } else if (key_is(key, klen, "num")) {
        int64_t x = jv_int(v, 0);
        p->num = x > 0 ? (uint64_t)x : 0;
    } else if (key_is(key, klen, "blockcount")) {
        int64_t x = jv_int(v, 0);
        p->blockcount = x > 0 ? (uint64_t)x : 0;
    } else if (key_is(key, klen, "parallel")) {
        p->parallel = clamp_i32(jv_int(v, 1));
    } else if (key_is(key, klen, "len")) {
        p->len = clamp_u32(jv_int(v, 0));
    } else if (key_is(key, klen, "bandwidth")) {
        int64_t x = jv_int(v, 0);
        p->bandwidth = x > 0 ? (uint64_t)x : 0;
    } else if (key_is(key, klen, "pacing_timer")) {
        p->pacing_timer_us = clamp_u32(jv_int(v, 0));
    } else if (key_is(key, klen, "MSS")) {
        p->mss = clamp_u32(jv_int(v, 0));
    } else if (key_is(key, klen, "window")) {
        p->window = clamp_u32(jv_int(v, 0));
    } else if (key_is(key, klen, "client_version")) {
        size_t n = 0;
        if (v.n >= 2 && v.p[0] == '"') {
            for (size_t i = 1; i + 1 < v.n && n + 1 < sizeof(p->client_version); i++) {
                p->client_version[n++] = v.p[i];
            }
        }
        p->client_version[n] = '\0';
    }
}

int iperf3_params_parse(const char *json, size_t len, struct iperf3_params *p)
{
    memset(p, 0, sizeof(*p));
    p->parallel = 1;
    return json_object_walk(json, len, params_visit, p);
}

int iperf3_params_check(struct iperf3_params *p)
{
    if (p->sctp || (!p->tcp && !p->udp) || p->bidirectional) {
        return IPERF3_IE_UNIMP;
    }
    if (p->parallel < 1) {
        p->parallel = 1;
    }
    if (p->parallel > IPERF3_MAX_STREAMS || (p->udp && p->parallel > 1)) {
        return IPERF3_IE_NUMSTREAMS;
    }
    if (p->len == 0) {
        p->len = p->udp ? IPERF3_DEFAULT_UDP_BLKSIZE : IPERF3_DEFAULT_TCP_BLKSIZE;
    }
    if (p->len > IPERF3_MAX_BLKSIZE || (p->udp && p->len > 65507)) {
        return IPERF3_IE_BLOCKSIZE;
    }
    if (p->udp && p->len < iperf3_udp_header_len(p->udp_counters_64bit)) {
        return IPERF3_IE_BLOCKSIZE;
    }
    if (p->omit < 0) {
        p->omit = 0;
    }
    if (p->duration < 0) {
        p->duration = 0;
    }
    return 0;
}

uint32_t iperf3_cpu_milli(uint64_t running_ticks, uint64_t wall_ticks)
{
    if (wall_ticks == 0) {
        return 0;
    }
    uint64_t milli = running_ticks * 100000u / wall_ticks;
    return milli > UINT32_MAX ? UINT32_MAX : (uint32_t)milli;
}

int32_t iperf3_stream_id(int index)
{
    return index == 0 ? 1 : (int32_t)index + 2;
}

/* -------------------------------------------------------------------------- */
/* Results JSON                                                                */
/* -------------------------------------------------------------------------- */

struct jbuf {
    char *p;
    size_t cap;
    size_t n;
    bool overflow;
};

static void jb_putc(struct jbuf *b, char c)
{
    if (b->n + 1 < b->cap) {
        b->p[b->n++] = c;
    } else {
        b->overflow = true;
    }
}

static void jb_puts(struct jbuf *b, const char *s)
{
    while (*s) {
        jb_putc(b, *s++);
    }
}

static void jb_u64(struct jbuf *b, uint64_t v)
{
    char tmp[24];
    int i = 0;
    do {
        tmp[i++] = (char)('0' + v % 10);
        v /= 10;
    } while (v != 0);
    while (i > 0) {
        jb_putc(b, tmp[--i]);
    }
}

static void jb_i64(struct jbuf *b, int64_t v)
{
    if (v < 0) {
        jb_putc(b, '-');
        jb_u64(b, (uint64_t)(-(v + 1)) + 1u);
    } else {
        jb_u64(b, (uint64_t)v);
    }
}

/* value / 10^scale with `scale` decimals, trailing zeros trimmed. */
static void jb_fixed(struct jbuf *b, uint64_t value, int scale)
{
    uint64_t div = 1;
    for (int i = 0; i < scale; i++) {
        div *= 10;
    }
    jb_u64(b, value / div);
    uint64_t frac = value % div;
    if (frac == 0 || scale == 0) {
        return;
    }
    char digits[20];
    for (int i = scale - 1; i >= 0; i--) {
        digits[i] = (char)('0' + frac % 10);
        frac /= 10;
    }
    int last = scale - 1;
    while (last > 0 && digits[last] == '0') {
        last--;
    }
    jb_putc(b, '.');
    for (int i = 0; i <= last; i++) {
        jb_putc(b, digits[i]);
    }
}

int iperf3_results_format(const struct iperf3_results *r, char *buf, size_t cap)
{
    struct jbuf b = { buf, cap, 0, false };
    if (cap == 0) {
        return -1;
    }
    jb_puts(&b, "{\"cpu_util_total\":");
    jb_fixed(&b, r->cpu_total_milli, 3);
    jb_puts(&b, ",\"cpu_util_user\":");
    jb_fixed(&b, r->cpu_user_milli, 3);
    jb_puts(&b, ",\"cpu_util_system\":");
    jb_fixed(&b, r->cpu_system_milli, 3);
    jb_puts(&b, ",\"sender_has_retransmits\":");
    jb_i64(&b, r->sender_has_retransmits);
    if (r->congestion_used != NULL) {
        jb_puts(&b, ",\"congestion_used\":\"");
        jb_puts(&b, r->congestion_used);
        jb_putc(&b, '"');
    }
    jb_puts(&b, ",\"streams\":[");
    for (int i = 0; i < r->nstreams && i < IPERF3_MAX_STREAMS; i++) {
        const struct iperf3_stream_result *s = &r->s[i];
        if (i > 0) {
            jb_putc(&b, ',');
        }
        jb_puts(&b, "{\"id\":");
        jb_i64(&b, s->id);
        jb_puts(&b, ",\"bytes\":");
        jb_u64(&b, s->bytes);
        jb_puts(&b, ",\"retransmits\":");
        jb_i64(&b, s->retransmits);
        jb_puts(&b, ",\"jitter\":");
        jb_fixed(&b, s->jitter_ps, 12);
        jb_puts(&b, ",\"errors\":");
        jb_i64(&b, s->errors);
        jb_puts(&b, ",\"omitted_errors\":");
        jb_i64(&b, s->omitted_errors);
        jb_puts(&b, ",\"packets\":");
        jb_i64(&b, s->packets);
        jb_puts(&b, ",\"omitted_packets\":");
        jb_i64(&b, s->omitted_packets);
        jb_puts(&b, ",\"start_time\":");
        jb_fixed(&b, s->start_us, 6);
        jb_puts(&b, ",\"end_time\":");
        jb_fixed(&b, s->end_us, 6);
        jb_putc(&b, '}');
    }
    jb_puts(&b, "]}");
    if (b.overflow) {
        return -1;
    }
    buf[b.n] = '\0';
    return (int)b.n;
}

static void stream_visit(const char *key, size_t klen, struct jv v, void *ctx)
{
    struct iperf3_stream_result *s = ctx;
    int64_t x = 0;
    if (key_is(key, klen, "id")) {
        s->id = clamp_i32(jv_int(v, 0));
    } else if (key_is(key, klen, "bytes")) {
        x = jv_int(v, 0);
        s->bytes = x > 0 ? (uint64_t)x : 0;
    } else if (key_is(key, klen, "retransmits")) {
        s->retransmits = jv_int(v, -1);
    } else if (key_is(key, klen, "jitter")) {
        if (jv_number_scaled(v, 12, &x) == 0 && x > 0) {
            s->jitter_ps = (uint64_t)x;
        }
    } else if (key_is(key, klen, "errors")) {
        s->errors = jv_int(v, 0);
    } else if (key_is(key, klen, "omitted_errors")) {
        s->omitted_errors = jv_int(v, 0);
    } else if (key_is(key, klen, "packets")) {
        s->packets = jv_int(v, 0);
    } else if (key_is(key, klen, "omitted_packets")) {
        s->omitted_packets = jv_int(v, 0);
    } else if (key_is(key, klen, "start_time")) {
        if (jv_number_scaled(v, 6, &x) == 0 && x > 0) {
            s->start_us = (uint64_t)x;
        }
    } else if (key_is(key, klen, "end_time")) {
        if (jv_number_scaled(v, 6, &x) == 0 && x > 0) {
            s->end_us = (uint64_t)x;
        }
    }
}

struct results_ctx {
    struct iperf3_results *r;
    int bad;
    int have_streams;
};

static void results_visit(const char *key, size_t klen, struct jv v, void *ctx)
{
    struct results_ctx *rc = ctx;
    int64_t x = 0;
    if (key_is(key, klen, "cpu_util_total")) {
        if (jv_number_scaled(v, 3, &x) == 0 && x > 0) rc->r->cpu_total_milli = clamp_u32(x);
    } else if (key_is(key, klen, "cpu_util_user")) {
        if (jv_number_scaled(v, 3, &x) == 0 && x > 0) rc->r->cpu_user_milli = clamp_u32(x);
    } else if (key_is(key, klen, "cpu_util_system")) {
        if (jv_number_scaled(v, 3, &x) == 0 && x > 0) rc->r->cpu_system_milli = clamp_u32(x);
    } else if (key_is(key, klen, "sender_has_retransmits")) {
        rc->r->sender_has_retransmits = clamp_i32(jv_int(v, 0));
    } else if (key_is(key, klen, "streams")) {
        rc->have_streams = 1;
        /* Walk the array of objects. */
        size_t i = skip_ws(v.p, 1, v.n);
        if (v.n < 2 || v.p[0] != '[') {
            rc->bad = 1;
            return;
        }
        while (i < v.n && v.p[i] != ']') {
            size_t end = skip_value(v.p, i, v.n);
            if (end == 0 || v.p[i] != '{') {
                rc->bad = 1;
                return;
            }
            if (rc->r->nstreams < IPERF3_MAX_STREAMS) {
                struct iperf3_stream_result *s = &rc->r->s[rc->r->nstreams];
                memset(s, 0, sizeof(*s));
                s->retransmits = -1;
                if (json_object_walk(v.p + i, end - i, stream_visit, s) != 0) {
                    rc->bad = 1;
                    return;
                }
                rc->r->nstreams++;
            }
            i = skip_ws(v.p, end, v.n);
            if (i < v.n && v.p[i] == ',') {
                i = skip_ws(v.p, i + 1, v.n);
            }
        }
    }
}

int iperf3_results_parse(const char *json, size_t len, struct iperf3_results *r)
{
    memset(r, 0, sizeof(*r));
    struct results_ctx rc = { r, 0, 0 };
    if (json_object_walk(json, len, results_visit, &rc) != 0 || rc.bad ||
        !rc.have_streams) {
        return -1;
    }
    return 0;
}

/* -------------------------------------------------------------------------- */
/* Control-channel framing                                                     */
/* -------------------------------------------------------------------------- */

void iperf3_ctrl_init(struct iperf3_ctrl *c)
{
    memset(c, 0, sizeof(*c));
    c->phase = IPERF3_PH_COOKIE;
}

void iperf3_ctrl_streams_ready(struct iperf3_ctrl *c)
{
    if (c->phase == IPERF3_PH_STREAMS) {
        c->phase = IPERF3_PH_RUNNING;
    }
}

static size_t ctrl_fail(struct iperf3_ctrl *c, const char *why, size_t used,
                        enum iperf3_ctrl_event *ev)
{
    c->phase = IPERF3_PH_FAILED;
    c->error = why;
    *ev = IPERF3_EV_ERROR;
    return used;
}

size_t iperf3_ctrl_input(struct iperf3_ctrl *c, const uint8_t *data, size_t len,
                         enum iperf3_ctrl_event *ev)
{
    size_t i = 0;
    *ev = IPERF3_EV_NONE;
    while (i < len) {
        switch (c->phase) {
        case IPERF3_PH_COOKIE:
            c->cookie[c->have++] = data[i++];
            if (c->have == IPERF3_COOKIE_SIZE) {
                c->have = 0;
                c->cookie[IPERF3_COOKIE_SIZE - 1] = '\0';
                c->phase = IPERF3_PH_PARAM_LEN;
                *ev = IPERF3_EV_COOKIE;
                return i;
            }
            break;

        case IPERF3_PH_PARAM_LEN:
        case IPERF3_PH_RESULTS_LEN:
            c->lenbuf[c->have++] = data[i++];
            if (c->have == 4) {
                c->have = 0;
                c->json_len = iperf3_get_be32(c->lenbuf);
                if (c->json_len > IPERF3_JSON_MAX) {
                    return ctrl_fail(c, "JSON length too large", i, ev);
                }
                c->phase = c->phase == IPERF3_PH_PARAM_LEN
                         ? IPERF3_PH_PARAM_JSON : IPERF3_PH_RESULTS_JSON;
                if (c->json_len == 0) {
                    return ctrl_fail(c, "empty JSON", i, ev);
                }
            }
            break;

        case IPERF3_PH_PARAM_JSON:
        case IPERF3_PH_RESULTS_JSON: {
            size_t want = c->json_len - c->have;
            size_t take = len - i < want ? len - i : want;
            memcpy(c->json + c->have, data + i, take);
            c->have += (uint32_t)take;
            i += take;
            if (c->have == c->json_len) {
                c->json[c->json_len] = '\0';
                c->have = 0;
                if (c->phase == IPERF3_PH_PARAM_JSON) {
                    if (iperf3_params_parse(c->json, c->json_len, &c->params) != 0) {
                        return ctrl_fail(c, "malformed parameter JSON", i, ev);
                    }
                    c->phase = IPERF3_PH_STREAMS;
                    *ev = IPERF3_EV_PARAMS;
                } else {
                    c->phase = IPERF3_PH_WAIT_DONE;
                    *ev = IPERF3_EV_RESULTS;
                }
                return i;
            }
            break;
        }

        case IPERF3_PH_STREAMS:
        case IPERF3_PH_RUNNING:
        case IPERF3_PH_WAIT_DONE: {
            int8_t st = (int8_t)data[i++];
            if (st == IPERF3_CLIENT_TERMINATE) {
                c->phase = IPERF3_PH_DONE;
                *ev = IPERF3_EV_TERMINATE;
                return i;
            }
            if (c->phase == IPERF3_PH_RUNNING && st == IPERF3_TEST_END) {
                c->phase = IPERF3_PH_RESULTS_LEN;
                *ev = IPERF3_EV_TEST_END;
                return i;
            }
            if (c->phase == IPERF3_PH_WAIT_DONE && st == IPERF3_IPERF_DONE) {
                c->phase = IPERF3_PH_DONE;
                *ev = IPERF3_EV_DONE;
                return i;
            }
            /* iperf_handle_message_server() accepts TEST_START and
             * IPERF_DONE silently in any state. */
            if (st == IPERF3_TEST_START || st == IPERF3_IPERF_DONE) {
                break;
            }
            return ctrl_fail(c, "unexpected state byte", i, ev);
        }

        case IPERF3_PH_DONE:
        case IPERF3_PH_FAILED:
        default:
            /* Ignore anything after the end. */
            return len;
        }
    }
    return i;
}

/* -------------------------------------------------------------------------- */
/* UDP                                                                         */
/* -------------------------------------------------------------------------- */

size_t iperf3_udp_header_len(bool counters64)
{
    return counters64 ? 16u : 12u;
}

void iperf3_udp_put_header(uint8_t *buf, uint64_t seq, uint64_t now_us, bool counters64)
{
    iperf3_put_be32(buf, (uint32_t)(now_us / 1000000u));
    iperf3_put_be32(buf + 4, (uint32_t)(now_us % 1000000u));
    if (counters64) {
        iperf3_put_be32(buf + 8, (uint32_t)(seq >> 32));
        iperf3_put_be32(buf + 12, (uint32_t)seq);
    } else {
        iperf3_put_be32(buf + 8, (uint32_t)seq);
    }
}

void iperf3_udp_rx_reset(struct iperf3_udp_rx *rx)
{
    memset(rx, 0, sizeof(*rx));
}

int iperf3_udp_rx_packet(struct iperf3_udp_rx *rx, const uint8_t *pkt, size_t len,
                         bool counters64, uint64_t now_us)
{
    return iperf3_udp_rx_packet_ns(rx, pkt, len, counters64, now_us * 1000u);
}

uint64_t iperf3_udp_rx_jitter_ps(const struct iperf3_udp_rx *rx)
{
    return rx->jitter16_ns > 0 ? (uint64_t)rx->jitter16_ns * 1000u / 16u : 0;
}

int iperf3_udp_rx_packet_ns(struct iperf3_udp_rx *rx, const uint8_t *pkt, size_t len,
                            bool counters64, uint64_t now_ns)
{
    bool first = !rx->have_first;
    rx->bytes += len;
    if (len < iperf3_udp_header_len(counters64)) {
        return -1;
    }
    uint64_t sec = iperf3_get_be32(pkt);
    uint64_t usec = iperf3_get_be32(pkt + 4);
    int64_t pcount;
    if (counters64) {
        pcount = (int64_t)(((uint64_t)iperf3_get_be32(pkt + 8) << 32) |
                           iperf3_get_be32(pkt + 12));
    } else {
        pcount = (int64_t)iperf3_get_be32(pkt + 8);
    }

    /* Sequence accounting, as iperf_udp_recv(). */
    /* rx->packet_count + 1 would overflow at INT64_MAX (a peer can send
     * any pcount): compare without adding (slmos-review suggestion). */
    if (pcount > rx->packet_count) {
        if (pcount - 1 > rx->packet_count) {
            rx->cnt_error += (pcount - 1) - rx->packet_count;
        }
        rx->packet_count = pcount;
    } else {
        rx->outoforder++;
        if (rx->cnt_error > 0) {
            rx->cnt_error--;
        }
    }

    /* RFC 1889 jitter on transit-time differences; the two clocks need
     * not agree, only the deltas matter. */
    int64_t transit = (int64_t)now_ns - (int64_t)((sec * 1000000u + usec) * 1000u);
    if (first) {
        rx->prev_transit_ns = transit;
        rx->have_first = true;
    }
    int64_t d = transit - rx->prev_transit_ns;
    if (d < 0) {
        d = -d;
    }
    rx->prev_transit_ns = transit;
    /* RFC 3550 A.8: J16 += |D| - J16/16 keeps J = J16/16 without the
     * truncation bias of J += (|D| - J)/16 in integers. */
    rx->jitter16_ns += d - ((rx->jitter16_ns + 8) >> 4);
    return 0;
}

void iperf3_udp_rx_omit_done(struct iperf3_udp_rx *rx)
{
    rx->omitted_packet_count = rx->packet_count;
    rx->omitted_cnt_error = rx->cnt_error;
    rx->jitter16_ns = 0;
    rx->bytes = 0;
    rx->have_first = false;   /* iperf3: first packet = bytes_received == 0 */
}
