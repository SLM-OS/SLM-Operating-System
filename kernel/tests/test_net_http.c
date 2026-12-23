#include "unity.h"

#include "../include/net_http.h"
#include "../include/shell.h"
#include "../include/net.h"
#include "../include/vfs.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>

#include "test_net_skip.h"
#include "arch/sys_arch.h"
#include "lwip/apps/http_client.h"
#include "lwip/tcp.h"

static void test_parse_http_url_basic(void)
{
    struct net_http_url url;

    TEST_ASSERT_EQUAL_INT(0,
        net_http_parse_url("http://example.com/models/a.bin", &url));
    TEST_ASSERT_EQUAL_STRING("example.com", url.host);
    TEST_ASSERT_EQUAL_UINT16(80, url.port);
    TEST_ASSERT_EQUAL_STRING("/models/a.bin", url.uri);
}

static void test_parse_http_url_with_port_and_root_default(void)
{
    struct net_http_url url;

    TEST_ASSERT_EQUAL_INT(0, net_http_parse_url("http://10.0.2.2:8080", &url));
    TEST_ASSERT_EQUAL_STRING("10.0.2.2", url.host);
    TEST_ASSERT_EQUAL_UINT16(8080, url.port);
    TEST_ASSERT_EQUAL_STRING("/", url.uri);
}

static void test_parse_http_url_query_only_uses_root_path(void)
{
    struct net_http_url url;

    TEST_ASSERT_EQUAL_INT(0, net_http_parse_url("http://example.com?sig=abc", &url));
    TEST_ASSERT_EQUAL_STRING("example.com", url.host);
    TEST_ASSERT_EQUAL_UINT16(80, url.port);
    TEST_ASSERT_EQUAL_STRING("/?sig=abc", url.uri);
}

static void test_parse_http_url_rejects_invalid_inputs(void)
{
    struct net_http_url url;

    TEST_ASSERT_TRUE(net_http_parse_url("https://example.com/a", &url) < 0);
    TEST_ASSERT_TRUE(net_http_parse_url("http:///a", &url) < 0);
    TEST_ASSERT_TRUE(net_http_parse_url("http://:8080/a", &url) < 0);
    TEST_ASSERT_TRUE(net_http_parse_url("http://example.com:0/a", &url) < 0);
    TEST_ASSERT_TRUE(net_http_parse_url("http://example.com:abc/a", &url) < 0);
}

static void test_parse_http_url_accepts_long_signed_uri(void)
{
    struct net_http_url url;
    char query[700];
    char long_url[900];
    static const char prefix[] = "/releases/model.blob?X-Amz-Signature=";
    int n;

    memset(query, 'a', sizeof(query) - 1);
    query[sizeof(query) - 1] = '\0';

    n = snprintf(
        long_url,
        sizeof(long_url),
        "http://example.com/releases/model.blob?X-Amz-Signature=%s&X-Amz-Expires=3600",
        query
    );
    TEST_ASSERT_TRUE(n > 0);
    TEST_ASSERT_TRUE((size_t)n < sizeof(long_url));

    TEST_ASSERT_EQUAL_INT(0, net_http_parse_url(long_url, &url));
    TEST_ASSERT_EQUAL_STRING("example.com", url.host);
    TEST_ASSERT_EQUAL_UINT16(80, url.port);
    TEST_ASSERT_TRUE(strncmp(url.uri, prefix, strlen(prefix)) == 0);
}

static void test_parse_sha256_hex_accepts_valid_and_rejects_invalid(void)
{
    uint8_t digest[SHA256_DIGEST_LEN];

    TEST_ASSERT_EQUAL_INT(0,
        net_http_parse_sha256_hex(
            "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef",
            digest));
    TEST_ASSERT_EQUAL_HEX8(0x01, digest[0]);
    TEST_ASSERT_EQUAL_HEX8(0xef, digest[15]);
    TEST_ASSERT_EQUAL_HEX8(0x01, digest[16]);
    TEST_ASSERT_EQUAL_HEX8(0xef, digest[31]);

    TEST_ASSERT_TRUE(net_http_parse_sha256_hex("abc", digest) < 0);
    TEST_ASSERT_TRUE(net_http_parse_sha256_hex(
        "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdeg",
        digest) < 0);
}

static void ensure_net_shell_commands_registered(void)
{
    static bool registered = false;

    if (!registered) {
        net_shell_init();
        registered = true;
    }
}

static void test_http_shell_usage_and_validation(void)
{
    ensure_net_shell_commands_registered();

    TEST_ASSERT_EQUAL_INT(-1, shell_execute("http"));
    TEST_ASSERT_EQUAL_INT(-1, shell_execute("http get"));
    TEST_ASSERT_EQUAL_INT(-1,
        shell_execute("http get https://example.com/a.bin /mnt/files/a.bin"));
    TEST_ASSERT_EQUAL_INT(-1,
        shell_execute("http get http://example.com/a.bin /mnt/files/a.bin badsha"));
}

static void test_http_shell_requires_network_for_valid_request(void)
{
    ensure_net_shell_commands_registered();

    if (net_is_up()) {
        TEST_IGNORE_MESSAGE("network already initialized in this test target");
    }
    TEST_ASSERT_EQUAL_INT(-1,
        shell_execute("http get http://example.com/a.bin /mnt/files/a.bin"));
}

static void test_http_shell_accepts_max_length_destination_path(void)
{
    char path[VFS_MAX_PATH];
    char cmd[1400];
    size_t prefix_len = strlen("/mnt/files/");
    size_t suffix_len = strlen(".bin");
    size_t fill_len;
    int n;

    ensure_net_shell_commands_registered();

    TEST_ASSERT_TRUE(VFS_MAX_PATH > (prefix_len + suffix_len + 1));
    fill_len = (VFS_MAX_PATH - 1) - prefix_len - suffix_len;
    memcpy(path, "/mnt/files/", prefix_len);
    memset(path + prefix_len, 'x', fill_len);
    memcpy(path + prefix_len + fill_len, ".bin", suffix_len);
    path[VFS_MAX_PATH - 1] = '\0';

    n = snprintf(cmd, sizeof(cmd), "http get http://example.com/a.bin %s", path);
    TEST_ASSERT_TRUE(n > 0);
    TEST_ASSERT_TRUE((size_t)n < sizeof(cmd));

    if (net_is_up()) {
        TEST_IGNORE_MESSAGE("network already initialized in this test target");
    }
    TEST_ASSERT_EQUAL_INT(-1, shell_execute(cmd));
}

/* Replies fetched with net_http_get_file from a one-shot server on
 * 127.0.0.1 (#1683). The server holds the connection open after a reply that
 * must be refused, so only the client can end that transfer. */
#define HTTP_REPLY_PORT 5096u
#define HTTP_REPLY_URL  "http://127.0.0.1:5096/f"
#define HTTP_REPLY_DEST "/mnt/files/http_reply.bin"
#define HTTP_REPLY_PART "/mnt/files/.http_get.part"
#define HTTP_BODY       "hello, body\n"

static struct {
    struct tcp_pcb *conn;
    const char *reply;
    bool hold_open;
} reply_srv;

static void reply_srv_err(void *arg, err_t err)
{
    (void)arg;
    (void)err;
    reply_srv.conn = NULL;
}

static err_t reply_srv_recv(void *arg, struct tcp_pcb *pcb, struct pbuf *p, err_t err)
{
    (void)arg;
    (void)err;
    if (p == NULL) {
        return ERR_OK;
    }
    tcp_recved(pcb, p->tot_len);
    pbuf_free(p);
    if (reply_srv.reply != NULL) {
        (void)tcp_write(pcb, reply_srv.reply, (u16_t)strlen(reply_srv.reply),
                        TCP_WRITE_FLAG_COPY);
        reply_srv.reply = NULL;
        if (!reply_srv.hold_open) {
            (void)tcp_shutdown(pcb, 0, 1);
        }
        (void)tcp_output(pcb);
    }
    return ERR_OK;
}

static err_t reply_srv_accept(void *arg, struct tcp_pcb *pcb, err_t err)
{
    (void)arg;
    if (err != ERR_OK || pcb == NULL) {
        return ERR_VAL;
    }
    reply_srv.conn = pcb;
    tcp_recv(pcb, reply_srv_recv);
    tcp_err(pcb, reply_srv_err);
    return ERR_OK;
}

static int fetch_reply(const char *reply, bool hold_open,
                       struct net_http_get_result *result)
{
    struct tcp_pcb *listener = NULL;
    ip_addr_t lo;

    IP_ADDR4(&lo, 127, 0, 0, 1);
    memset(&reply_srv, 0, sizeof(reply_srv));
    reply_srv.reply = reply;
    reply_srv.hold_open = hold_open;

    sys_prot_t lev = lwip_core_lock();
    struct tcp_pcb *pcb = tcp_new_ip_type(IPADDR_TYPE_V4);
    if (pcb != NULL) {
        if (tcp_bind(pcb, &lo, HTTP_REPLY_PORT) == ERR_OK) {
            listener = tcp_listen(pcb);
        }
        if (listener != NULL) {
            tcp_accept(listener, reply_srv_accept);
        } else {
            tcp_abort(pcb);
        }
    }
    lwip_core_unlock(lev);
    if (listener == NULL) {
        return NET_E_NO_MEM;   /* no caller expects it */
    }

    const int rc = net_http_get_file(HTTP_REPLY_URL, HTTP_REPLY_DEST, NULL, result);

    lev = lwip_core_lock();
    if (reply_srv.conn != NULL) {
        tcp_abort(reply_srv.conn);   /* also frees the port from TIME_WAIT */
    }
    (void)tcp_close(listener);
    lwip_core_unlock(lev);
    return rc;
}

static void check_reply_accepted(const char *reply)
{
    struct net_http_get_result result;
    struct vfs_entry_info info;

    TEST_ASSERT_EQUAL_INT(0, fetch_reply(reply, false, &result));
    TEST_ASSERT_EQUAL_UINT32(200, result.http_status);
    TEST_ASSERT_EQUAL_UINT32(strlen(HTTP_BODY), result.bytes_received);
    TEST_ASSERT_EQUAL_INT(0, vfs_stat_path(HTTP_REPLY_DEST, &info));
    TEST_ASSERT_EQUAL_INT(0, shell_execute("rm " HTTP_REPLY_DEST));
}

static void check_reply_refused(const char *reply)
{
    struct net_http_get_result result;
    struct vfs_entry_info info;

    TEST_ASSERT_EQUAL_INT(NET_E_GENERIC, fetch_reply(reply, true, &result));
    TEST_ASSERT_EQUAL_INT(HTTPC_RESULT_ERR_SVR_RESP, result.httpc_result);
    TEST_ASSERT_NOT_EQUAL(0, vfs_stat_path(HTTP_REPLY_DEST, &info));
    TEST_ASSERT_NOT_EQUAL(0, vfs_stat_path(HTTP_REPLY_PART, &info));
}

#define SKIP_IF_NET_DOWN() do {                 \
    if (!net_is_up()) {                         \
        TEST_IGNORE_MESSAGE(NET_NOT_UP_SKIP);   \
    }                                           \
} while (0)

static void test_http_reply_valid_is_stored(void)
{
    SKIP_IF_NET_DOWN();
    check_reply_accepted("HTTP/1.1 200 OK\r\nContent-Length: 12\r\n\r\n" HTTP_BODY);
    /* The longest fields that fit. */
    check_reply_accepted("HTTP/1.1 000000200 OK\r\n"
                         "Content-Length: 000000000000012\r\n\r\n" HTTP_BODY);
    /* No reason phrase; the next space is in a header. */
    check_reply_accepted("HTTP/1.1 200\r\nContent-Length: 12\r\n\r\n" HTTP_BODY);
}

static void test_http_malformed_status_line_is_refused(void)
{
    SKIP_IF_NET_DOWN();
    check_reply_refused("HTTP/1.1 0000000200 OK\r\nContent-Length: 12\r\n\r\n" HTTP_BODY);
}

static void test_http_status_line_without_status_is_refused(void)
{
    SKIP_IF_NET_DOWN();
    check_reply_refused("HTTP/1.1\r\nServer: 200 x\r\n\r\n" HTTP_BODY);
}

static void test_http_malformed_content_length_is_refused(void)
{
    SKIP_IF_NET_DOWN();
    check_reply_refused("HTTP/1.1 200 OK\r\n"
                        "Content-Length: 0000000000000012\r\n\r\n" HTTP_BODY);
}

static void test_http_content_length_out_of_range_is_refused(void)
{
    SKIP_IF_NET_DOWN();
    check_reply_refused("HTTP/1.1 200 OK\r\n"
                        "Content-Length: 4294967308\r\n\r\n" HTTP_BODY);
}

/* Header names in the body are data. */
static void test_http_body_is_not_parsed_as_headers(void)
{
    struct net_http_get_result result;

    SKIP_IF_NET_DOWN();
    TEST_ASSERT_EQUAL_INT(0, fetch_reply("HTTP/1.1 200 OK\r\n\r\n"
                                         "Content-Length: not a header\r\n",
                                         false, &result));
    TEST_ASSERT_EQUAL_UINT32(30, result.bytes_received);
    TEST_ASSERT_EQUAL_INT(0, shell_execute("rm " HTTP_REPLY_DEST));
}

int test_suite_net_http(void)
{
    UNITY_BEGIN();

    RUN_TEST(test_parse_http_url_basic);
    RUN_TEST(test_parse_http_url_with_port_and_root_default);
    RUN_TEST(test_parse_http_url_query_only_uses_root_path);
    RUN_TEST(test_parse_http_url_rejects_invalid_inputs);
    RUN_TEST(test_parse_http_url_accepts_long_signed_uri);
    RUN_TEST(test_parse_sha256_hex_accepts_valid_and_rejects_invalid);
    RUN_TEST(test_http_shell_usage_and_validation);
    RUN_TEST(test_http_shell_requires_network_for_valid_request);
    RUN_TEST(test_http_shell_accepts_max_length_destination_path);
    RUN_TEST(test_http_reply_valid_is_stored);
    RUN_TEST(test_http_malformed_status_line_is_refused);
    RUN_TEST(test_http_status_line_without_status_is_refused);
    RUN_TEST(test_http_malformed_content_length_is_refused);
    RUN_TEST(test_http_content_length_out_of_range_is_refused);
    RUN_TEST(test_http_body_is_not_parsed_as_headers);

    return UNITY_END();
}
