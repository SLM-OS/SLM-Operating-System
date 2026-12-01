/*
 * test_iperf3.c - iperf3 wire protocol, server side (#25).
 *
 * The byte arrays below are control-channel captures of a stock iperf3
 * 3.16 client talking to a stock iperf3 3.16 server, recorded through a
 * logging TCP proxy on the dev host (`iperf3 -c ... -t 2 -O 1 -J` for TCP
 * and `-u -b 50M -R` for reverse UDP). The client->server stream is fed
 * to iperf3_ctrl_input() in the chunk sizes it arrived in, and also one
 * byte at a time; the server's own results JSON from the capture checks
 * that iperf3_results_parse() reads what real iperf3 writes and that
 * iperf3_results_format() writes the same keys.
 */
#include "unity.h"
#include "test_harness.h"
#include "../include/iperf3_proto.h"

#include <stdint.h>
#include <stdbool.h>
#include <string.h>

/* ---- captured iperf3 3.16 exchanges (generated, do not edit) ---- */
static const uint8_t cap_tcp_c2s[496] = {
    0x79, 0x63, 0x67, 0x35, 0x64, 0x7a, 0x71, 0x7a, 0x63, 0x6d, 0x6b, 0x79,
    0x75, 0x36, 0x33, 0x75, 0x67, 0x77, 0x66, 0x64, 0x78, 0x69, 0x79, 0x64,
    0x65, 0x6e, 0x70, 0x77, 0x78, 0x68, 0x36, 0x78, 0x63, 0x67, 0x32, 0x36,
    0x00, 0x00, 0x00, 0x00, 0x7b, 0x7b, 0x22, 0x74, 0x63, 0x70, 0x22, 0x3a,
    0x74, 0x72, 0x75, 0x65, 0x2c, 0x22, 0x6f, 0x6d, 0x69, 0x74, 0x22, 0x3a,
    0x31, 0x2c, 0x22, 0x74, 0x69, 0x6d, 0x65, 0x22, 0x3a, 0x32, 0x2c, 0x22,
    0x6e, 0x75, 0x6d, 0x22, 0x3a, 0x30, 0x2c, 0x22, 0x62, 0x6c, 0x6f, 0x63,
    0x6b, 0x63, 0x6f, 0x75, 0x6e, 0x74, 0x22, 0x3a, 0x30, 0x2c, 0x22, 0x70,
    0x61, 0x72, 0x61, 0x6c, 0x6c, 0x65, 0x6c, 0x22, 0x3a, 0x31, 0x2c, 0x22,
    0x6c, 0x65, 0x6e, 0x22, 0x3a, 0x31, 0x33, 0x31, 0x30, 0x37, 0x32, 0x2c,
    0x22, 0x70, 0x61, 0x63, 0x69, 0x6e, 0x67, 0x5f, 0x74, 0x69, 0x6d, 0x65,
    0x72, 0x22, 0x3a, 0x31, 0x30, 0x30, 0x30, 0x2c, 0x22, 0x63, 0x6c, 0x69,
    0x65, 0x6e, 0x74, 0x5f, 0x76, 0x65, 0x72, 0x73, 0x69, 0x6f, 0x6e, 0x22,
    0x3a, 0x22, 0x33, 0x2e, 0x31, 0x36, 0x22, 0x7d, 0x04, 0x00, 0x00, 0x01,
    0x46, 0x7b, 0x22, 0x63, 0x70, 0x75, 0x5f, 0x75, 0x74, 0x69, 0x6c, 0x5f,
    0x74, 0x6f, 0x74, 0x61, 0x6c, 0x22, 0x3a, 0x32, 0x35, 0x2e, 0x38, 0x31,
    0x37, 0x32, 0x31, 0x32, 0x33, 0x35, 0x30, 0x30, 0x31, 0x34, 0x38, 0x38,
    0x34, 0x2c, 0x22, 0x63, 0x70, 0x75, 0x5f, 0x75, 0x74, 0x69, 0x6c, 0x5f,
    0x75, 0x73, 0x65, 0x72, 0x22, 0x3a, 0x30, 0x2e, 0x38, 0x31, 0x30, 0x37,
    0x37, 0x32, 0x30, 0x35, 0x31, 0x35, 0x30, 0x30, 0x30, 0x37, 0x32, 0x37,
    0x2c, 0x22, 0x63, 0x70, 0x75, 0x5f, 0x75, 0x74, 0x69, 0x6c, 0x5f, 0x73,
    0x79, 0x73, 0x74, 0x65, 0x6d, 0x22, 0x3a, 0x32, 0x35, 0x2e, 0x30, 0x30,
    0x36, 0x34, 0x30, 0x37, 0x34, 0x38, 0x31, 0x37, 0x30, 0x37, 0x30, 0x39,
    0x33, 0x2c, 0x22, 0x73, 0x65, 0x6e, 0x64, 0x65, 0x72, 0x5f, 0x68, 0x61,
    0x73, 0x5f, 0x72, 0x65, 0x74, 0x72, 0x61, 0x6e, 0x73, 0x6d, 0x69, 0x74,
    0x73, 0x22, 0x3a, 0x31, 0x2c, 0x22, 0x63, 0x6f, 0x6e, 0x67, 0x65, 0x73,
    0x74, 0x69, 0x6f, 0x6e, 0x5f, 0x75, 0x73, 0x65, 0x64, 0x22, 0x3a, 0x22,
    0x63, 0x75, 0x62, 0x69, 0x63, 0x22, 0x2c, 0x22, 0x73, 0x74, 0x72, 0x65,
    0x61, 0x6d, 0x73, 0x22, 0x3a, 0x5b, 0x7b, 0x22, 0x69, 0x64, 0x22, 0x3a,
    0x31, 0x2c, 0x22, 0x62, 0x79, 0x74, 0x65, 0x73, 0x22, 0x3a, 0x33, 0x33,
    0x31, 0x39, 0x37, 0x39, 0x31, 0x36, 0x31, 0x36, 0x2c, 0x22, 0x72, 0x65,
    0x74, 0x72, 0x61, 0x6e, 0x73, 0x6d, 0x69, 0x74, 0x73, 0x22, 0x3a, 0x30,
    0x2c, 0x22, 0x6a, 0x69, 0x74, 0x74, 0x65, 0x72, 0x22, 0x3a, 0x30, 0x2c,
    0x22, 0x65, 0x72, 0x72, 0x6f, 0x72, 0x73, 0x22, 0x3a, 0x30, 0x2c, 0x22,
    0x6f, 0x6d, 0x69, 0x74, 0x74, 0x65, 0x64, 0x5f, 0x65, 0x72, 0x72, 0x6f,
    0x72, 0x73, 0x22, 0x3a, 0x30, 0x2c, 0x22, 0x70, 0x61, 0x63, 0x6b, 0x65,
    0x74, 0x73, 0x22, 0x3a, 0x30, 0x2c, 0x22, 0x6f, 0x6d, 0x69, 0x74, 0x74,
    0x65, 0x64, 0x5f, 0x70, 0x61, 0x63, 0x6b, 0x65, 0x74, 0x73, 0x22, 0x3a,
    0x30, 0x2c, 0x22, 0x73, 0x74, 0x61, 0x72, 0x74, 0x5f, 0x74, 0x69, 0x6d,
    0x65, 0x22, 0x3a, 0x30, 0x2c, 0x22, 0x65, 0x6e, 0x64, 0x5f, 0x74, 0x69,
    0x6d, 0x65, 0x22, 0x3a, 0x32, 0x2e, 0x30, 0x30, 0x30, 0x33, 0x33, 0x32,
    0x7d, 0x5d, 0x7d, 0x10,
};
static const uint16_t cap_tcp_c2s_chunks[] = { 37, 127, 1, 330, 1 };
static const char cap_tcp_server_results[] =
    "{\"cpu_util_total\":33.457340389009246,\"cpu_util_user\":5.92632711555182,\"cpu_util_system\":27.5309475046663,\"sender_has_retransmits\":-1,\"congestion_used\":\"cubic\",\"streams\":[{\"id\":1,\"bytes\":3390570496,\"retransmits\":-1,\"jitter\":0,\"errors\":0,\"omitted_errors\":0,\"packets\":0,\"omitted_packets\":0,\"start_time\":0,\"end_time\":2.040469}]}";
static const uint8_t cap_tcp_s2c_states[] = { 0x09, 0x0a, 0x01, 0x02, 0x0d, 0x0e };

static const uint8_t cap_udp_r_c2s[532] = {
    0x62, 0x7a, 0x62, 0x6f, 0x72, 0x77, 0x6f, 0x79, 0x64, 0x6a, 0x76, 0x68,
    0x61, 0x67, 0x34, 0x33, 0x6b, 0x63, 0x34, 0x37, 0x6c, 0x6e, 0x63, 0x34,
    0x36, 0x79, 0x69, 0x6e, 0x70, 0x74, 0x71, 0x36, 0x70, 0x36, 0x71, 0x78,
    0x00, 0x00, 0x00, 0x00, 0x9e, 0x7b, 0x22, 0x75, 0x64, 0x70, 0x22, 0x3a,
    0x74, 0x72, 0x75, 0x65, 0x2c, 0x22, 0x6f, 0x6d, 0x69, 0x74, 0x22, 0x3a,
    0x31, 0x2c, 0x22, 0x74, 0x69, 0x6d, 0x65, 0x22, 0x3a, 0x32, 0x2c, 0x22,
    0x6e, 0x75, 0x6d, 0x22, 0x3a, 0x30, 0x2c, 0x22, 0x62, 0x6c, 0x6f, 0x63,
    0x6b, 0x63, 0x6f, 0x75, 0x6e, 0x74, 0x22, 0x3a, 0x30, 0x2c, 0x22, 0x70,
    0x61, 0x72, 0x61, 0x6c, 0x6c, 0x65, 0x6c, 0x22, 0x3a, 0x31, 0x2c, 0x22,
    0x72, 0x65, 0x76, 0x65, 0x72, 0x73, 0x65, 0x22, 0x3a, 0x74, 0x72, 0x75,
    0x65, 0x2c, 0x22, 0x6c, 0x65, 0x6e, 0x22, 0x3a, 0x33, 0x32, 0x37, 0x36,
    0x38, 0x2c, 0x22, 0x62, 0x61, 0x6e, 0x64, 0x77, 0x69, 0x64, 0x74, 0x68,
    0x22, 0x3a, 0x35, 0x30, 0x30, 0x30, 0x30, 0x30, 0x30, 0x30, 0x2c, 0x22,
    0x70, 0x61, 0x63, 0x69, 0x6e, 0x67, 0x5f, 0x74, 0x69, 0x6d, 0x65, 0x72,
    0x22, 0x3a, 0x31, 0x30, 0x30, 0x30, 0x2c, 0x22, 0x63, 0x6c, 0x69, 0x65,
    0x6e, 0x74, 0x5f, 0x76, 0x65, 0x72, 0x73, 0x69, 0x6f, 0x6e, 0x22, 0x3a,
    0x22, 0x33, 0x2e, 0x31, 0x36, 0x22, 0x7d, 0x04, 0x00, 0x00, 0x01, 0x47,
    0x7b, 0x22, 0x63, 0x70, 0x75, 0x5f, 0x75, 0x74, 0x69, 0x6c, 0x5f, 0x74,
    0x6f, 0x74, 0x61, 0x6c, 0x22, 0x3a, 0x30, 0x2e, 0x33, 0x31, 0x32, 0x31,
    0x30, 0x35, 0x35, 0x38, 0x34, 0x36, 0x38, 0x33, 0x31, 0x35, 0x31, 0x31,
    0x39, 0x2c, 0x22, 0x63, 0x70, 0x75, 0x5f, 0x75, 0x74, 0x69, 0x6c, 0x5f,
    0x75, 0x73, 0x65, 0x72, 0x22, 0x3a, 0x30, 0x2e, 0x31, 0x39, 0x34, 0x34,
    0x38, 0x33, 0x39, 0x34, 0x38, 0x35, 0x39, 0x38, 0x30, 0x30, 0x30, 0x35,
    0x38, 0x2c, 0x22, 0x63, 0x70, 0x75, 0x5f, 0x75, 0x74, 0x69, 0x6c, 0x5f,
    0x73, 0x79, 0x73, 0x74, 0x65, 0x6d, 0x22, 0x3a, 0x30, 0x2e, 0x31, 0x31,
    0x37, 0x36, 0x32, 0x31, 0x36, 0x33, 0x36, 0x30, 0x38, 0x35, 0x31, 0x35,
    0x30, 0x36, 0x2c, 0x22, 0x73, 0x65, 0x6e, 0x64, 0x65, 0x72, 0x5f, 0x68,
    0x61, 0x73, 0x5f, 0x72, 0x65, 0x74, 0x72, 0x61, 0x6e, 0x73, 0x6d, 0x69,
    0x74, 0x73, 0x22, 0x3a, 0x2d, 0x31, 0x2c, 0x22, 0x73, 0x74, 0x72, 0x65,
    0x61, 0x6d, 0x73, 0x22, 0x3a, 0x5b, 0x7b, 0x22, 0x69, 0x64, 0x22, 0x3a,
    0x31, 0x2c, 0x22, 0x62, 0x79, 0x74, 0x65, 0x73, 0x22, 0x3a, 0x31, 0x32,
    0x35, 0x31, 0x37, 0x33, 0x37, 0x36, 0x2c, 0x22, 0x72, 0x65, 0x74, 0x72,
    0x61, 0x6e, 0x73, 0x6d, 0x69, 0x74, 0x73, 0x22, 0x3a, 0x2d, 0x31, 0x2c,
    0x22, 0x6a, 0x69, 0x74, 0x74, 0x65, 0x72, 0x22, 0x3a, 0x31, 0x2e, 0x32,
    0x33, 0x34, 0x32, 0x35, 0x37, 0x38, 0x31, 0x37, 0x33, 0x37, 0x34, 0x36,
    0x37, 0x31, 0x33, 0x65, 0x2d, 0x30, 0x35, 0x2c, 0x22, 0x65, 0x72, 0x72,
    0x6f, 0x72, 0x73, 0x22, 0x3a, 0x32, 0x2c, 0x22, 0x6f, 0x6d, 0x69, 0x74,
    0x74, 0x65, 0x64, 0x5f, 0x65, 0x72, 0x72, 0x6f, 0x72, 0x73, 0x22, 0x3a,
    0x32, 0x2c, 0x22, 0x70, 0x61, 0x63, 0x6b, 0x65, 0x74, 0x73, 0x22, 0x3a,
    0x35, 0x38, 0x31, 0x2c, 0x22, 0x6f, 0x6d, 0x69, 0x74, 0x74, 0x65, 0x64,
    0x5f, 0x70, 0x61, 0x63, 0x6b, 0x65, 0x74, 0x73, 0x22, 0x3a, 0x31, 0x39,
    0x39, 0x2c, 0x22, 0x73, 0x74, 0x61, 0x72, 0x74, 0x5f, 0x74, 0x69, 0x6d,
    0x65, 0x22, 0x3a, 0x30, 0x2c, 0x22, 0x65, 0x6e, 0x64, 0x5f, 0x74, 0x69,
    0x6d, 0x65, 0x22, 0x3a, 0x32, 0x2e, 0x30, 0x30, 0x30, 0x30, 0x30, 0x32,
    0x7d, 0x5d, 0x7d, 0x10,
};
static const uint16_t cap_udp_r_c2s_chunks[] = { 37, 162, 1, 331, 1 };
static const char cap_udp_r_server_results[] =
    "{\"cpu_util_total\":100.90562937034207,\"cpu_util_user\":100.90559650290467,\"cpu_util_system\":0,\"sender_has_retransmits\":0,\"streams\":[{\"id\":1,\"bytes\":12779520,\"retransmits\":-1,\"jitter\":1.2342578173746713e-05,\"errors\":2,\"omitted_errors\":2,\"packets\":581,\"omitted_packets\":191,\"start_time\":0,\"end_time\":2.042434}]}";
static const uint8_t cap_udp_r_s2c_states[] = { 0x09, 0x0a, 0x01, 0x02, 0x0d, 0x0e };

/* ---- end of captures ---- */

/* Feed `data` in the given chunks; collect the events in order. */
static int feed(struct iperf3_ctrl *c, const uint8_t *data, const uint16_t *chunks,
                size_t nchunks, size_t total, enum iperf3_ctrl_event *evs, int max_evs)
{
    int nev = 0;
    size_t pos = 0;
    for (size_t k = 0; k <= nchunks && pos < total; k++) {
        size_t len = k < nchunks ? chunks[k] : total - pos;
        const uint8_t *d = data + pos;
        pos += len;
        while (len > 0) {
            enum iperf3_ctrl_event ev;
            size_t used = iperf3_ctrl_input(c, d, len, &ev);
            d += used;
            len -= used;
            if (ev != IPERF3_EV_NONE) {
                if (nev < max_evs) {
                    evs[nev] = ev;
                }
                nev++;
                if (ev == IPERF3_EV_PARAMS) {
                    /* The glue answers CREATE_STREAMS, the streams connect. */
                    iperf3_ctrl_streams_ready(c);
                }
            }
            if (used == 0) {
                break;
            }
        }
    }
    return nev;
}

static struct iperf3_ctrl ctrl;

static void test_tcp_capture_events_in_order(void)
{
    enum iperf3_ctrl_event evs[8];
    iperf3_ctrl_init(&ctrl);
    int n = feed(&ctrl, cap_tcp_c2s, cap_tcp_c2s_chunks,
                 sizeof(cap_tcp_c2s_chunks) / sizeof(cap_tcp_c2s_chunks[0]),
                 sizeof(cap_tcp_c2s), evs, 8);
    TEST_ASSERT_EQUAL_INT(5, n);
    TEST_ASSERT_EQUAL_INT(IPERF3_EV_COOKIE, evs[0]);
    TEST_ASSERT_EQUAL_INT(IPERF3_EV_PARAMS, evs[1]);
    TEST_ASSERT_EQUAL_INT(IPERF3_EV_TEST_END, evs[2]);
    TEST_ASSERT_EQUAL_INT(IPERF3_EV_RESULTS, evs[3]);
    TEST_ASSERT_EQUAL_INT(IPERF3_EV_DONE, evs[4]);
    TEST_ASSERT_EQUAL_INT(IPERF3_PH_DONE, ctrl.phase);
    /* The cookie is the first 36 bytes plus NUL. */
    TEST_ASSERT_EQUAL_MEMORY(cap_tcp_c2s, ctrl.cookie, 36);
    TEST_ASSERT_EQUAL_UINT8(0, ctrl.cookie[36]);
}

static void test_tcp_capture_params(void)
{
    enum iperf3_ctrl_event evs[8];
    iperf3_ctrl_init(&ctrl);
    (void)feed(&ctrl, cap_tcp_c2s, cap_tcp_c2s_chunks, 2, 37 + 127, evs, 8);
    const struct iperf3_params *p = &ctrl.params;
    TEST_ASSERT_TRUE(p->tcp);
    TEST_ASSERT_FALSE(p->udp);
    TEST_ASSERT_FALSE(p->reverse);
    TEST_ASSERT_EQUAL_INT(1, p->omit);
    TEST_ASSERT_EQUAL_INT(2, p->duration);
    TEST_ASSERT_EQUAL_INT(1, p->parallel);
    TEST_ASSERT_EQUAL_UINT32(131072, p->len);
    TEST_ASSERT_EQUAL_UINT32(1000, p->pacing_timer_us);
    TEST_ASSERT_EQUAL_STRING("3.16", p->client_version);
    struct iperf3_params q = *p;
    TEST_ASSERT_EQUAL_INT(0, iperf3_params_check(&q));
}

static void test_udp_reverse_capture_params(void)
{
    enum iperf3_ctrl_event evs[8];
    iperf3_ctrl_init(&ctrl);
    int n = feed(&ctrl, cap_udp_r_c2s, cap_udp_r_c2s_chunks,
                 sizeof(cap_udp_r_c2s_chunks) / sizeof(cap_udp_r_c2s_chunks[0]),
                 sizeof(cap_udp_r_c2s), evs, 8);
    TEST_ASSERT_EQUAL_INT(5, n);
    TEST_ASSERT_EQUAL_INT(IPERF3_EV_DONE, evs[4]);
    const struct iperf3_params *p = &ctrl.params;
    TEST_ASSERT_TRUE(p->udp);
    TEST_ASSERT_TRUE(p->reverse);
    TEST_ASSERT_EQUAL_UINT64(50000000ull, p->bandwidth);
    TEST_ASSERT_EQUAL_UINT32(32768, p->len);
    TEST_ASSERT_FALSE(p->udp_counters_64bit);
}

static void test_capture_one_byte_at_a_time(void)
{
    /* TCP segmentation is arbitrary: one byte per call must give the
     * same events as the recorded chunking. */
    enum iperf3_ctrl_event evs[8];
    int nev = 0;
    iperf3_ctrl_init(&ctrl);
    for (size_t i = 0; i < sizeof(cap_tcp_c2s); i++) {
        enum iperf3_ctrl_event ev;
        size_t used = iperf3_ctrl_input(&ctrl, &cap_tcp_c2s[i], 1, &ev);
        TEST_ASSERT_EQUAL_UINT(1, used);
        if (ev != IPERF3_EV_NONE) {
            if (nev < 8) {
                evs[nev] = ev;
            }
            nev++;
            if (ev == IPERF3_EV_PARAMS) {
                iperf3_ctrl_streams_ready(&ctrl);
            }
        }
    }
    TEST_ASSERT_EQUAL_INT(5, nev);
    TEST_ASSERT_EQUAL_INT(IPERF3_EV_COOKIE, evs[0]);
    TEST_ASSERT_EQUAL_INT(IPERF3_EV_DONE, evs[4]);
}

static void test_client_results_from_capture(void)
{
    enum iperf3_ctrl_event evs[8];
    iperf3_ctrl_init(&ctrl);
    (void)feed(&ctrl, cap_tcp_c2s, cap_tcp_c2s_chunks, 4, 37 + 127 + 1 + 330, evs, 8);
    TEST_ASSERT_EQUAL_INT(IPERF3_PH_WAIT_DONE, ctrl.phase);
    struct iperf3_results r;
    TEST_ASSERT_EQUAL_INT(0, iperf3_results_parse(ctrl.json, ctrl.json_len, &r));
    TEST_ASSERT_EQUAL_INT(1, r.sender_has_retransmits);
    TEST_ASSERT_EQUAL_INT(1, r.nstreams);
    TEST_ASSERT_EQUAL_INT(1, r.s[0].id);
    TEST_ASSERT_EQUAL_UINT64(3319791616ull, r.s[0].bytes);
    TEST_ASSERT_EQUAL_INT64(0, r.s[0].retransmits);
    TEST_ASSERT_EQUAL_UINT64(2000332ull, r.s[0].end_us);
    TEST_ASSERT_EQUAL_UINT32(25817, r.cpu_total_milli);
}

static void test_server_results_from_capture_parse(void)
{
    struct iperf3_results r;
    TEST_ASSERT_EQUAL_INT(0, iperf3_results_parse(cap_udp_r_server_results,
                                                  strlen(cap_udp_r_server_results), &r));
    TEST_ASSERT_EQUAL_INT(0, r.sender_has_retransmits);
    TEST_ASSERT_EQUAL_UINT64(12779520ull, r.s[0].bytes);
    /* "jitter":1.2342578173746713e-05 s -> 12342578 ps */
    TEST_ASSERT_EQUAL_UINT64(12342578ull, r.s[0].jitter_ps);
    TEST_ASSERT_EQUAL_INT64(581, r.s[0].packets);
    TEST_ASSERT_EQUAL_INT64(191, r.s[0].omitted_packets);
    TEST_ASSERT_EQUAL_INT64(2, r.s[0].errors);
    TEST_ASSERT_EQUAL_UINT64(2042434ull, r.s[0].end_us);

    TEST_ASSERT_EQUAL_INT(0, iperf3_results_parse(cap_tcp_server_results,
                                                  strlen(cap_tcp_server_results), &r));
    TEST_ASSERT_EQUAL_INT(-1, r.sender_has_retransmits);
    TEST_ASSERT_EQUAL_UINT64(3390570496ull, r.s[0].bytes);
    TEST_ASSERT_EQUAL_INT64(-1, r.s[0].retransmits);
}

/* The server's state bytes in the capture are the ones the glue sends. */
static void test_server_state_sequence(void)
{
    const uint8_t want[6] = {
        IPERF3_PARAM_EXCHANGE, IPERF3_CREATE_STREAMS, IPERF3_TEST_START,
        IPERF3_TEST_RUNNING, IPERF3_EXCHANGE_RESULTS, IPERF3_DISPLAY_RESULTS,
    };
    TEST_ASSERT_EQUAL_MEMORY(want, cap_tcp_s2c_states, 6);
    TEST_ASSERT_EQUAL_MEMORY(want, cap_udp_r_s2c_states, 6);
}

/* Every key real iperf3 puts in a results stream object is in ours, in
 * the same order, and get_results()'s required keys are present. */
static void test_format_matches_iperf3_keys(void)
{
    static const char *keys[] = {
        "\"cpu_util_total\":", "\"cpu_util_user\":", "\"cpu_util_system\":",
        "\"sender_has_retransmits\":", "\"streams\":[{", "\"id\":", "\"bytes\":",
        "\"retransmits\":", "\"jitter\":", "\"errors\":", "\"omitted_errors\":",
        "\"packets\":", "\"omitted_packets\":", "\"start_time\":", "\"end_time\":",
    };
    struct iperf3_results r;
    memset(&r, 0, sizeof(r));
    r.sender_has_retransmits = 1;
    r.nstreams = 1;
    r.s[0].id = 1;
    r.s[0].bytes = 7050000000ull;
    r.s[0].retransmits = 3;
    r.s[0].jitter_ps = 12345678;
    r.congestion_used = "reno";
    r.s[0].end_us = 60000123;
    char buf[1024];
    int n = iperf3_results_format(&r, buf, sizeof(buf));
    TEST_ASSERT_TRUE(n > 0);
    const char *pos = buf;
    for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
        const char *hit = NULL;
        for (const char *q = pos; *q; q++) {
            if (strncmp(q, keys[i], strlen(keys[i])) == 0) {
                hit = q;
                break;
            }
        }
        TEST_ASSERT_NOT_NULL_MESSAGE(hit, keys[i]);
        TEST_ASSERT_TRUE(hit >= pos);
        pos = hit;
        /* the same keys appear in real iperf3's output */
        bool in_real = false;
        for (const char *q = cap_tcp_server_results; *q; q++) {
            if (strncmp(q, keys[i], strlen(keys[i])) == 0) {
                in_real = true;
                break;
            }
        }
        TEST_ASSERT_TRUE_MESSAGE(in_real, keys[i]);
    }
    /* Round trip through our parser keeps the integers. */
    struct iperf3_results back;
    TEST_ASSERT_EQUAL_INT(0, iperf3_results_parse(buf, (size_t)n, &back));
    TEST_ASSERT_EQUAL_UINT64(7050000000ull, back.s[0].bytes);
    TEST_ASSERT_EQUAL_INT64(3, back.s[0].retransmits);
    TEST_ASSERT_EQUAL_UINT64(12345678ull, back.s[0].jitter_ps);
    TEST_ASSERT_EQUAL_UINT64(60000123ull, back.s[0].end_us);
    /* Fixed-point formatting: 12345 ns -> "0.000012345", 60.000123 s */
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"jitter\":0.000012345678,"));
    /* Stock iperf3 puts congestion_used right after sender_has_retransmits. */
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"sender_has_retransmits\":1,\"congestion_used\":\"reno\",\"streams\""));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"end_time\":60.000123}"));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"start_time\":0,"));
}

static void test_format_rejects_small_buffer(void)
{
    struct iperf3_results r;
    memset(&r, 0, sizeof(r));
    r.nstreams = 1;
    char buf[40];
    TEST_ASSERT_EQUAL_INT(-1, iperf3_results_format(&r, buf, sizeof(buf)));
}

static void test_params_check_refusals(void)
{
    struct iperf3_params p;
    const char bidir[] = "{\"tcp\":true,\"bidirectional\":true,\"parallel\":1}";
    TEST_ASSERT_EQUAL_INT(0, iperf3_params_parse(bidir, strlen(bidir), &p));
    TEST_ASSERT_EQUAL_INT(IPERF3_IE_UNIMP, iperf3_params_check(&p));

    const char many[] = "{\"tcp\":true,\"parallel\":8}";
    TEST_ASSERT_EQUAL_INT(0, iperf3_params_parse(many, strlen(many), &p));
    TEST_ASSERT_EQUAL_INT(IPERF3_IE_NUMSTREAMS, iperf3_params_check(&p));

    const char udp2[] = "{\"udp\":true,\"parallel\":2,\"bandwidth\":950000000}";
    TEST_ASSERT_EQUAL_INT(0, iperf3_params_parse(udp2, strlen(udp2), &p));
    TEST_ASSERT_EQUAL_INT(IPERF3_IE_NUMSTREAMS, iperf3_params_check(&p));

    const char sctp[] = "{\"sctp\":true}";
    TEST_ASSERT_EQUAL_INT(0, iperf3_params_parse(sctp, strlen(sctp), &p));
    TEST_ASSERT_EQUAL_INT(IPERF3_IE_UNIMP, iperf3_params_check(&p));

    const char big[] = "{\"tcp\":true,\"len\":1048576}";
    TEST_ASSERT_EQUAL_INT(0, iperf3_params_parse(big, strlen(big), &p));
    TEST_ASSERT_EQUAL_INT(IPERF3_IE_BLOCKSIZE, iperf3_params_check(&p));

    /* Defaults resolve: UDP without len gets 1460. */
    const char udp[] = "{\"udp\":true,\"time\":60,\"omit\":2,\"bandwidth\":950000000}";
    TEST_ASSERT_EQUAL_INT(0, iperf3_params_parse(udp, strlen(udp), &p));
    TEST_ASSERT_EQUAL_INT(0, iperf3_params_check(&p));
    TEST_ASSERT_EQUAL_UINT32(1460, p.len);
    TEST_ASSERT_EQUAL_UINT64(950000000ull, p.bandwidth);
    TEST_ASSERT_EQUAL_INT(60, p.duration);
    TEST_ASSERT_EQUAL_INT(2, p.omit);
}

static void test_malformed_json_is_an_error(void)
{
    struct iperf3_params p;
    const char *bad[] = { "", "[]", "{\"tcp\":}", "{\"tcp\" true}", "{\"tcp\":true",
                          "{\"a\":\"unterminated}" };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        TEST_ASSERT_TRUE_MESSAGE(iperf3_params_parse(bad[i], strlen(bad[i]), &p) == -1, bad[i]);
    }
    /* Nested objects and arrays are skipped. */
    const char nested[] = "{\"x\":{\"y\":[1,{\"z\":\"}\"}]},\"udp\":true,\"len\":1400}";
    TEST_ASSERT_EQUAL_INT(0, iperf3_params_parse(nested, strlen(nested), &p));
    TEST_ASSERT_TRUE(p.udp);
    TEST_ASSERT_EQUAL_UINT32(1400, p.len);
}

static void test_oversized_or_empty_json_length_fails(void)
{
    uint8_t buf[IPERF3_COOKIE_SIZE + 4];
    memset(buf, 'a', IPERF3_COOKIE_SIZE);
    iperf3_put_be32(buf + IPERF3_COOKIE_SIZE, IPERF3_JSON_MAX + 1);
    enum iperf3_ctrl_event ev;
    iperf3_ctrl_init(&ctrl);
    size_t used = iperf3_ctrl_input(&ctrl, buf, sizeof(buf), &ev);
    TEST_ASSERT_EQUAL_INT(IPERF3_EV_COOKIE, ev);
    (void)iperf3_ctrl_input(&ctrl, buf + used, sizeof(buf) - used, &ev);
    TEST_ASSERT_EQUAL_INT(IPERF3_EV_ERROR, ev);
    TEST_ASSERT_EQUAL_INT(IPERF3_PH_FAILED, ctrl.phase);

    iperf3_put_be32(buf + IPERF3_COOKIE_SIZE, 0);
    iperf3_ctrl_init(&ctrl);
    used = iperf3_ctrl_input(&ctrl, buf, sizeof(buf), &ev);
    (void)iperf3_ctrl_input(&ctrl, buf + used, sizeof(buf) - used, &ev);
    TEST_ASSERT_EQUAL_INT(IPERF3_EV_ERROR, ev);
}

static void test_client_terminate_and_unexpected_bytes(void)
{
    enum iperf3_ctrl_event evs[8];
    iperf3_ctrl_init(&ctrl);
    (void)feed(&ctrl, cap_tcp_c2s, cap_tcp_c2s_chunks, 2, 37 + 127, evs, 8);
    TEST_ASSERT_EQUAL_INT(IPERF3_PH_RUNNING, ctrl.phase);
    uint8_t term = (uint8_t)IPERF3_CLIENT_TERMINATE;
    enum iperf3_ctrl_event ev;
    (void)iperf3_ctrl_input(&ctrl, &term, 1, &ev);
    TEST_ASSERT_EQUAL_INT(IPERF3_EV_TERMINATE, ev);

    iperf3_ctrl_init(&ctrl);
    (void)feed(&ctrl, cap_tcp_c2s, cap_tcp_c2s_chunks, 2, 37 + 127, evs, 8);
    uint8_t junk = 0x63;
    (void)iperf3_ctrl_input(&ctrl, &junk, 1, &ev);
    TEST_ASSERT_EQUAL_INT(IPERF3_EV_ERROR, ev);
}

static void test_stream_ids_like_iperf3(void)
{
    TEST_ASSERT_EQUAL_INT(1, iperf3_stream_id(0));
    TEST_ASSERT_EQUAL_INT(3, iperf3_stream_id(1));
    TEST_ASSERT_EQUAL_INT(4, iperf3_stream_id(2));
    TEST_ASSERT_EQUAL_INT(5, iperf3_stream_id(3));
}

static void test_udp_handshake_bytes(void)
{
    /* On the wire (captured): client "9876", server "6789" — the
     * constants written in little-endian host order. */
    uint32_t msg = IPERF3_UDP_CONNECT_MSG;
    uint32_t reply = IPERF3_UDP_CONNECT_REPLY;
    const uint8_t want_msg[4] = { '9', '8', '7', '6' };
    const uint8_t want_reply[4] = { '6', '7', '8', '9' };
    uint8_t m[4] = { (uint8_t)msg, (uint8_t)(msg >> 8), (uint8_t)(msg >> 16), (uint8_t)(msg >> 24) };
    uint8_t r[4] = { (uint8_t)reply, (uint8_t)(reply >> 8), (uint8_t)(reply >> 16), (uint8_t)(reply >> 24) };
    TEST_ASSERT_EQUAL_MEMORY(want_msg, m, 4);
    TEST_ASSERT_EQUAL_MEMORY(want_reply, r, 4);
}

static void put_pkt(uint8_t *b, uint64_t seq, uint64_t sent_us, bool c64)
{
    iperf3_udp_put_header(b, seq, sent_us, c64);
}

static void test_udp_rx_loss_reorder_jitter(void)
{
    struct iperf3_udp_rx rx;
    uint8_t pkt[1460];
    memset(pkt, 0, sizeof(pkt));
    iperf3_udp_rx_reset(&rx);
    /* Sent every 100 us, arrive with a constant 50 us transit: jitter 0. */
    for (uint64_t s = 1; s <= 10; s++) {
        put_pkt(pkt, s, 1000000 + s * 100, false);
        TEST_ASSERT_EQUAL_INT(0, iperf3_udp_rx_packet(&rx, pkt, sizeof(pkt), false,
                                                      1000000 + s * 100 + 50));
    }
    TEST_ASSERT_EQUAL_INT64(10, rx.packet_count);
    TEST_ASSERT_EQUAL_INT64(0, rx.cnt_error);
    TEST_ASSERT_EQUAL_INT64(0, rx.jitter16_ns);
    TEST_ASSERT_EQUAL_UINT64(10u * 1460u, rx.bytes);

    /* 11 lost, 13 before 12: one loss counted for the gap, then taken
     * back when 12 shows up out of order. */
    put_pkt(pkt, 13, 1001300, false);
    iperf3_udp_rx_packet(&rx, pkt, sizeof(pkt), false, 1001350);
    TEST_ASSERT_EQUAL_INT64(2, rx.cnt_error);
    put_pkt(pkt, 12, 1001200, false);
    iperf3_udp_rx_packet(&rx, pkt, sizeof(pkt), false, 1001360);
    TEST_ASSERT_EQUAL_INT64(1, rx.cnt_error);
    TEST_ASSERT_EQUAL_INT64(1, rx.outoforder);
    TEST_ASSERT_EQUAL_INT64(13, rx.packet_count);
    /* transit of 12 was 160 us vs 50: |d| = 110 us -> J16 = 110000 ns,
     * jitter 110000/16 = 6875 ns exactly */
    TEST_ASSERT_EQUAL_INT64(110000, rx.jitter16_ns);
    TEST_ASSERT_EQUAL_UINT64(6875000ull, iperf3_udp_rx_jitter_ps(&rx));

    /* Omit reset keeps the sequence state, zeroes bytes and jitter. */
    iperf3_udp_rx_omit_done(&rx);
    TEST_ASSERT_EQUAL_INT64(13, rx.omitted_packet_count);
    TEST_ASSERT_EQUAL_INT64(1, rx.omitted_cnt_error);
    TEST_ASSERT_EQUAL_UINT64(0, rx.bytes);
    TEST_ASSERT_EQUAL_INT64(0, rx.jitter16_ns);

    /* 64-bit counters and a runt. */
    iperf3_udp_rx_reset(&rx);
    put_pkt(pkt, 0x100000001ull, 5, true);
    iperf3_udp_rx_packet(&rx, pkt, sizeof(pkt), true, 10);
    TEST_ASSERT_EQUAL_INT64(0x100000001ll, rx.packet_count);
    TEST_ASSERT_EQUAL_INT(-1, iperf3_udp_rx_packet(&rx, pkt, 8, false, 11));
}

static void test_cpu_util_percent_of_one_cpu(void)
{
    TEST_ASSERT_EQUAL_UINT32(0, iperf3_cpu_milli(10, 0));
    TEST_ASSERT_EQUAL_UINT32(0, iperf3_cpu_milli(0, 6000));
    TEST_ASSERT_EQUAL_UINT32(50000, iperf3_cpu_milli(3000, 6000));    /* half a CPU */
    TEST_ASSERT_EQUAL_UINT32(150000, iperf3_cpu_milli(9000, 6000));   /* 1.5 CPUs */
    TEST_ASSERT_EQUAL_UINT32(33333, iperf3_cpu_milli(1, 3));
    /* Formats as iperf3 expects. */
    struct iperf3_results r;
    memset(&r, 0, sizeof(r));
    r.cpu_total_milli = 37125;
    r.cpu_system_milli = 37125;
    char buf[512];
    TEST_ASSERT_TRUE(iperf3_results_format(&r, buf, sizeof(buf)) > 0);
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"cpu_util_total\":37.125,\"cpu_util_user\":0,"));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"cpu_util_system\":37.125,"));
}

/* Nanosecond arrivals: a 333 ns transit change is kept, not rounded
 * to whole microseconds; the fixed-point accumulator converges to the
 * mean |D| without the integer truncation bias. */
static void test_udp_jitter_ns_precision(void)
{
    struct iperf3_udp_rx rx;
    uint8_t pkt[64];
    memset(pkt, 0, sizeof(pkt));
    iperf3_udp_rx_reset(&rx);
    for (uint64_t s = 1; s <= 2000; s++) {
        put_pkt(pkt, s, 1000000 + s * 10, false);
        /* transit alternates 50000 / 50333 ns: |D| = 333 ns each time */
        uint64_t arrive_ns = (1000000 + s * 10) * 1000u + 50000u + ((s & 1) ? 333u : 0u);
        iperf3_udp_rx_packet_ns(&rx, pkt, sizeof(pkt), false, arrive_ns);
    }
    uint64_t ps = iperf3_udp_rx_jitter_ps(&rx);
    TEST_ASSERT_TRUE(ps > 330000 && ps < 334000);   /* ~333 ns */
}

/* A peer may send any 64-bit sequence number: INT64_MAX must be taken
 * as a forward jump (counted as loss), with no signed overflow in the
 * comparison, and later packets count as out of order. */
static void test_udp_rx_pcount_int64_max(void)
{
    struct iperf3_udp_rx rx;
    uint8_t pkt[64];
    memset(pkt, 0, sizeof(pkt));
    iperf3_udp_rx_reset(&rx);
    iperf3_udp_put_header(pkt, 1u, 0u, true);       /* pcount 1, 64-bit */
    TEST_ASSERT_EQUAL_INT(0, iperf3_udp_rx_packet_ns(&rx, pkt, sizeof(pkt), true, 1000u));
    iperf3_put_be32(pkt, 1u);
    iperf3_put_be32(pkt + 4, 0u);
    iperf3_put_be32(pkt + 8, 0x7FFFFFFFu);          /* pcount INT64_MAX */
    iperf3_put_be32(pkt + 12, 0xFFFFFFFFu);
    TEST_ASSERT_EQUAL_INT(0, iperf3_udp_rx_packet_ns(&rx, pkt, sizeof(pkt), true, 2000u));
    TEST_ASSERT_TRUE(rx.packet_count == INT64_MAX);
    TEST_ASSERT_TRUE(rx.cnt_error == INT64_MAX - 2);
    /* Same sequence again: out of order, no overflow. */
    TEST_ASSERT_EQUAL_INT(0, iperf3_udp_rx_packet_ns(&rx, pkt, sizeof(pkt), true, 3000u));
    TEST_ASSERT_EQUAL_UINT64(1, (uint64_t)rx.outoforder);
    TEST_ASSERT_TRUE(rx.packet_count == INT64_MAX);
}

static void test_udp_header_layout(void)
{
    uint8_t b[16];
    iperf3_udp_put_header(b, 0x01020304u, 7000123u, false);
    const uint8_t want[12] = { 0, 0, 0, 7, 0, 0, 0, 123, 1, 2, 3, 4 };
    TEST_ASSERT_EQUAL_MEMORY(want, b, 12);
    TEST_ASSERT_EQUAL_UINT(12, iperf3_udp_header_len(false));
    TEST_ASSERT_EQUAL_UINT(16, iperf3_udp_header_len(true));
}

int test_suite_iperf3(void)
{
    UnityBegin("test_iperf3.c");
    RUN_TEST(test_tcp_capture_events_in_order);
    RUN_TEST(test_tcp_capture_params);
    RUN_TEST(test_udp_reverse_capture_params);
    RUN_TEST(test_capture_one_byte_at_a_time);
    RUN_TEST(test_client_results_from_capture);
    RUN_TEST(test_server_results_from_capture_parse);
    RUN_TEST(test_server_state_sequence);
    RUN_TEST(test_format_matches_iperf3_keys);
    RUN_TEST(test_format_rejects_small_buffer);
    RUN_TEST(test_params_check_refusals);
    RUN_TEST(test_malformed_json_is_an_error);
    RUN_TEST(test_oversized_or_empty_json_length_fails);
    RUN_TEST(test_client_terminate_and_unexpected_bytes);
    RUN_TEST(test_stream_ids_like_iperf3);
    RUN_TEST(test_udp_handshake_bytes);
    RUN_TEST(test_udp_rx_loss_reorder_jitter);
    RUN_TEST(test_udp_header_layout);
    RUN_TEST(test_udp_jitter_ns_precision);
    RUN_TEST(test_udp_rx_pcount_int64_max);
    RUN_TEST(test_cpu_util_percent_of_one_cpu);
    return UnityEnd();
}
