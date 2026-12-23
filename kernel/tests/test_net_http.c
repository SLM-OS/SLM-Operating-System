#include "unity.h"

#include "../include/net_http.h"
#include "../include/shell.h"
#include "../include/net.h"
#include "../include/vfs.h"
#include "../include/lua_slm.h"
#include "../include/shell_io.h"
#include "../include/shell_session.h"
#include "../include/task.h"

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
 * 127.0.0.1 (#1683, #1708). The server holds the connection open after a
 * reply that must be refused, so only the client can end that transfer. */
#define HTTP_REPLY_PORT 5096u
#define HTTP_REPLY_URL  "http://127.0.0.1:5096/f"
#define HTTP_REPLY_DEST "/mnt/files/http_reply.bin"
#define HTTP_REPLY_PART "/mnt/files/.http_get.part"
#define HTTP_BODY       "hello, body\n"

/* What the server does with the connection after its reply. */
enum after_reply {
    REPLY_CLOSE,
    REPLY_HOLD_OPEN,
    REPLY_RESET,        /* once the client has the reply */
};

static struct {
    struct tcp_pcb *listener;
    struct tcp_pcb *conn;
    const char *reply;
    enum after_reply after;
    char request[512];
    size_t request_len;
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
    reply_srv.request_len += pbuf_copy_partial(
        p, reply_srv.request + reply_srv.request_len,
        (u16_t)(sizeof(reply_srv.request) - 1u - reply_srv.request_len), 0);
    pbuf_free(p);
    if (reply_srv.reply != NULL) {
        (void)tcp_write(pcb, reply_srv.reply, (u16_t)strlen(reply_srv.reply),
                        TCP_WRITE_FLAG_COPY);
        reply_srv.reply = NULL;
        if (reply_srv.after == REPLY_CLOSE) {
            (void)tcp_shutdown(pcb, 0, 1);
        }
        (void)tcp_output(pcb);
    }
    return ERR_OK;
}

static err_t reply_srv_sent(void *arg, struct tcp_pcb *pcb, u16_t len)
{
    (void)arg;
    (void)len;
    if (reply_srv.after == REPLY_RESET) {
        tcp_abort(pcb);
        return ERR_ABRT;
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
    tcp_sent(pcb, reply_srv_sent);
    tcp_err(pcb, reply_srv_err);
    return ERR_OK;
}

static bool reply_srv_start(const char *reply, enum after_reply after)
{
    ip_addr_t lo;

    IP_ADDR4(&lo, 127, 0, 0, 1);
    memset(&reply_srv, 0, sizeof(reply_srv));
    reply_srv.reply = reply;
    reply_srv.after = after;

    sys_prot_t lev = lwip_core_lock();
    struct tcp_pcb *pcb = tcp_new_ip_type(IPADDR_TYPE_V4);
    if (pcb != NULL) {
        if (tcp_bind(pcb, &lo, HTTP_REPLY_PORT) == ERR_OK) {
            reply_srv.listener = tcp_listen(pcb);
        }
        if (reply_srv.listener != NULL) {
            tcp_accept(reply_srv.listener, reply_srv_accept);
        } else {
            tcp_abort(pcb);
        }
    }
    lwip_core_unlock(lev);
    return reply_srv.listener != NULL;
}

static void reply_srv_stop(void)
{
    sys_prot_t lev = lwip_core_lock();
    if (reply_srv.conn != NULL) {
        tcp_abort(reply_srv.conn);   /* also frees the port from TIME_WAIT */
    }
    (void)tcp_close(reply_srv.listener);
    lwip_core_unlock(lev);
}

static int fetch_reply(const char *reply, enum after_reply after,
                       struct net_http_get_result *result)
{
    if (!reply_srv_start(reply, after)) {
        return NET_E_NO_MEM;   /* no caller expects it */
    }
    const int rc = net_http_get_file(HTTP_REPLY_URL, HTTP_REPLY_DEST, NULL, result);
    reply_srv_stop();
    return rc;
}

static void check_no_file_left(void)
{
    struct vfs_entry_info info;

    TEST_ASSERT_NOT_EQUAL(0, vfs_stat_path(HTTP_REPLY_DEST, &info));
    TEST_ASSERT_NOT_EQUAL(0, vfs_stat_path(HTTP_REPLY_PART, &info));
}

static void check_body_stored(void)
{
    char body[64] = {0};

    TEST_ASSERT_EQUAL_INT((int)strlen(HTTP_BODY),
                          vfs_read_path(HTTP_REPLY_DEST, body, sizeof(body) - 1u, 0));
    TEST_ASSERT_EQUAL_STRING(HTTP_BODY, body);
    TEST_ASSERT_EQUAL_INT(0, shell_execute("rm " HTTP_REPLY_DEST));
}

static void check_accepted_with_length(const char *reply, uint32_t content_length)
{
    struct net_http_get_result result;

    TEST_ASSERT_TRUE_MESSAGE(fetch_reply(reply, REPLY_CLOSE, &result) == 0, reply);
    TEST_ASSERT_EQUAL_UINT32(200, result.http_status);
    TEST_ASSERT_EQUAL_UINT32(strlen(HTTP_BODY), result.bytes_received);
    TEST_ASSERT_TRUE_MESSAGE(result.content_length == content_length, reply);
    check_body_stored();
}

static void check_reply_accepted(const char *reply)
{
    check_accepted_with_length(reply, (uint32_t)strlen(HTTP_BODY));
}

static void check_fails_with(const char *reply, enum after_reply after,
                             httpc_result_t expected)
{
    struct net_http_get_result result;

    TEST_ASSERT_TRUE_MESSAGE(fetch_reply(reply, after, &result) == NET_E_GENERIC, reply);
    TEST_ASSERT_EQUAL_INT((int)expected, result.httpc_result);
    check_no_file_left();
}

static void check_reply_refused(const char *reply)
{
    check_fails_with(reply, REPLY_HOLD_OPEN, HTTPC_RESULT_ERR_SVR_RESP);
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
                                         REPLY_CLOSE, &result));
    TEST_ASSERT_EQUAL_UINT32(30, result.bytes_received);
    TEST_ASSERT_EQUAL_INT(0, shell_execute("rm " HTTP_REPLY_DEST));
}

/* An HTTP/1.0 request may not be answered with chunks (#1708). Servers that
 * pick a site by name still need the Host header. */
static void test_http_request_is_http_1_0(void)
{
    SKIP_IF_NET_DOWN();
    check_reply_accepted("HTTP/1.0 200 OK\r\nContent-Length: 12\r\n\r\n" HTTP_BODY);
    TEST_ASSERT_EQUAL_INT(0, strncmp(reply_srv.request, "GET /f HTTP/1.0\r\n", 17));
    TEST_ASSERT_NOT_NULL(strstr(reply_srv.request, "\r\nHost: 127.0.0.1\r\n"));
    TEST_ASSERT_NOT_NULL(strstr(reply_srv.request, "\r\nConnection: Close\r\n"));
    TEST_ASSERT_NULL(strstr(reply_srv.request, "eep-"));   /* keep-alive */
    TEST_ASSERT_EQUAL_STRING("\r\n\r\n", reply_srv.request + reply_srv.request_len - 4);
}

static void test_http_header_names_match_in_any_case(void)
{
    static const char *const headers[] = {
        "Content-Length: 12", "content-length: 12", "CONTENT-LENGTH: 12",
        "cOnTeNt-lEnGtH: 12", "Content-Length:12", "content-length: \t 12 \t ",
        "Content-Length : 12",
        "Server: x\r\nContent-Type: a/b\r\ncontent-length: 12\r\nDate: y",
    };
    char reply[160];

    SKIP_IF_NET_DOWN();
    for (size_t i = 0; i < sizeof(headers) / sizeof(headers[0]); i++) {
        snprintf(reply, sizeof(reply), "HTTP/1.1 200 OK\r\n%s\r\n\r\n%s",
                 headers[i], HTTP_BODY);
        check_reply_accepted(reply);
        /* The same reply cut short is an error: the length was seen. */
        reply[strlen(reply) - 5u] = '\0';
        check_fails_with(reply, REPLY_CLOSE, HTTPC_RESULT_ERR_CONTENT_LEN);
    }
}

static void test_http_similar_header_names_are_ignored(void)
{
    SKIP_IF_NET_DOWN();
    check_accepted_with_length("HTTP/1.1 200 OK\r\nX-Content-Length: 5\r\n"
                               "Content-Length-X: 6\r\nX-Note: Content-Length: 7\r\n"
                               "X-Transfer-Encoding: chunked\r\nTE: chunked\r\n"
                               "Content-Length\r\n\r\n" HTTP_BODY,
                               NET_HTTP_CONTENT_LEN_UNKNOWN);
}

#define CHUNKED_REPLY(headers) \
    "HTTP/1.1 200 OK\r\n" headers "\r\n\r\nc\r\n" HTTP_BODY "\r\n0\r\n\r\n"

static void test_http_chunked_reply_is_refused(void)
{
    static const char *const replies[] = {
        CHUNKED_REPLY("Transfer-Encoding: chunked"),
        CHUNKED_REPLY("transfer-encoding:chunked"),
        CHUNKED_REPLY("TRANSFER-ENCODING: \t CHUNKED \t"),
        CHUNKED_REPLY("Transfer-Encoding : Chunked"),
        CHUNKED_REPLY("Transfer-Encoding: gzip, chunked"),
        CHUNKED_REPLY("Transfer-Encoding: gzip\r\nTransfer-Encoding: chunked"),
        CHUNKED_REPLY("Transfer-Encoding: identity\r\nTransfer-Encoding: chunked"),
        CHUNKED_REPLY("Transfer-Encoding:\r\n chunked"),
        CHUNKED_REPLY("Transfer-Encoding: gzip"),
        CHUNKED_REPLY("Content-Length: 12\r\nTransfer-Encoding: chunked"),
        CHUNKED_REPLY("Transfer-Encoding: chunked\r\nContent-Length: 12"),
        /* The coding is the reason, also next to a malformed length. */
        CHUNKED_REPLY("Content-Length: 12x\r\nTransfer-Encoding: chunked"),
        CHUNKED_REPLY("Transfer-Encoding: chunked\r\nContent-Length: 0000000000000012"),
    };
    struct vfs_entry_info info;

    SKIP_IF_NET_DOWN();
    for (size_t i = 0; i < sizeof(replies) / sizeof(replies[0]); i++) {
        check_fails_with(replies[i], REPLY_HOLD_OPEN, HTTPC_RESULT_ERR_TRANSFER_CODING);
    }

    /* A file from an earlier download stays as it was. */
    struct net_http_get_result result;
    TEST_ASSERT_EQUAL_INT(0, fetch_reply("HTTP/1.1 200 OK\r\n\r\n" HTTP_BODY,
                                         REPLY_CLOSE, &result));
    TEST_ASSERT_EQUAL_INT(NET_E_GENERIC,
                          fetch_reply(replies[0], REPLY_HOLD_OPEN, &result));
    TEST_ASSERT_NOT_EQUAL(0, vfs_stat_path(HTTP_REPLY_PART, &info));
    check_body_stored();
}

static void test_http_identity_coding_is_accepted(void)
{
    SKIP_IF_NET_DOWN();
    check_reply_accepted("HTTP/1.1 200 OK\r\nTransfer-Encoding: Identity\r\n"
                         "Content-Length: 12\r\n\r\n" HTTP_BODY);
}

static void test_http_content_length_must_be_one_number(void)
{
    SKIP_IF_NET_DOWN();
    check_reply_refused("HTTP/1.1 200 OK\r\nContent-Length: -1\r\n\r\n" HTTP_BODY);
    check_reply_refused("HTTP/1.1 200 OK\r\nContent-Length: 12x\r\n\r\n" HTTP_BODY);
    check_reply_refused("HTTP/1.1 200 OK\r\nContent-Length:\r\n\r\n" HTTP_BODY);
    check_reply_refused("HTTP/1.1 200 OK\r\nContent-Length: 12\r\n"
                        "content-length: 5\r\n\r\n" HTTP_BODY);
    check_reply_accepted("HTTP/1.1 200 OK\r\nContent-Length: 12\r\n"
                         "content-length: 12\r\n\r\n" HTTP_BODY);
}

static void test_http_body_until_close_is_stored(void)
{
    SKIP_IF_NET_DOWN();
    check_accepted_with_length("HTTP/1.0 200 OK\r\n\r\n" HTTP_BODY,
                               NET_HTTP_CONTENT_LEN_UNKNOWN);
}

/* Without a length only a reset or a timeout shows that a body is not whole:
 * an orderly close is also how a whole one ends. */
static void test_http_cut_transfer_fails(void)
{
    SKIP_IF_NET_DOWN();
    check_fails_with("HTTP/1.0 200 OK\r\nContent-Length: 1000\r\n\r\n" HTTP_BODY,
                     REPLY_CLOSE, HTTPC_RESULT_ERR_CONTENT_LEN);
    check_fails_with("HTTP/1.0 200 OK\r\nContent-Length: 1000\r\n\r\n" HTTP_BODY,
                     REPLY_RESET, HTTPC_RESULT_ERR_CLOSED);
    check_fails_with("HTTP/1.0 200 OK\r\n\r\n" HTTP_BODY,
                     REPLY_RESET, HTTPC_RESULT_ERR_CLOSED);
    check_fails_with("HTTP/1.0 200 OK\r\nServer: x\r\n",
                     REPLY_CLOSE, HTTPC_RESULT_ERR_CLOSED);
}

static void test_http_error_status_is_reported(void)
{
    static const struct {
        uint32_t status;
        const char *reply;
    } cases[] = {
        { 301, "HTTP/1.1 301 Moved Permanently\r\nLocation: http://127.0.0.1/x\r\n"
               "Content-Length: 0\r\n\r\n" },
        { 302, "HTTP/1.0 302 Found\r\nLocation: /x\r\n\r\n" HTTP_BODY },
        { 404, "HTTP/1.0 404 Not Found\r\ncontent-length: 12\r\n\r\n" HTTP_BODY },
        { 500, "HTTP/1.1 500 x\r\n\r\n" },
    };
    struct net_http_get_result result;

    SKIP_IF_NET_DOWN();
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        TEST_ASSERT_EQUAL_INT(NET_E_GENERIC,
                              fetch_reply(cases[i].reply, REPLY_CLOSE, &result));
        TEST_ASSERT_EQUAL_UINT32(cases[i].status, result.http_status);
        TEST_ASSERT_EQUAL_INT(HTTPC_RESULT_OK, result.httpc_result);
        check_no_file_left();
    }
}

/* Shell output of one command. */
static char cap_buf[1024];
static size_t cap_len;

static void cap_write(struct shell_io *io, const char *buf, size_t len)
{
    (void)io;
    for (size_t i = 0; i < len && cap_len + 1u < sizeof(cap_buf); i++) {
        cap_buf[cap_len++] = buf[i];
    }
    cap_buf[cap_len] = '\0';
}

static void cap_flush(struct shell_io *io)
{
    (void)io;
}

static bool cap_is_open(struct shell_io *io)
{
    (void)io;
    return true;
}

#define HTTP_GET_REPLY  "http get " HTTP_REPLY_URL " " HTTP_REPLY_DEST
#define HTTP_BODY_SHA256 \
    "4b8854054b4ca5b4f0ba9f8258872703c851f7cc4497f1d8f7e534f95a02cd10"

/* `command` against one reply, with its output in cap_buf. */
static int shell_fetch(const char *command, const char *reply, enum after_reply after)
{
    struct shell_io io;
    struct shell_session *s;
    int rc = -100;

    ensure_net_shell_commands_registered();
    cap_len = 0;
    cap_buf[0] = '\0';
    memset(&io, 0, sizeof(io));
    io.write = cap_write;
    io.flush = cap_flush;
    io.is_open = cap_is_open;
    s = shell_session_alloc();
    if (s == NULL) {
        return rc;
    }
    s->io = &io;
    if (reply_srv_start(reply, after)) {
        shell_session_bind(task_current(), s);
        rc = shell_execute(command);
        shell_session_unbind(task_current());
        reply_srv_stop();
    }
    s->io = NULL;
    shell_session_free(s);
    return rc;
}

static void test_http_shell_names_the_reason(void)
{
    SKIP_IF_NET_DOWN();
    TEST_ASSERT_EQUAL_INT(-1, shell_fetch(HTTP_GET_REPLY,
                                          CHUNKED_REPLY("Transfer-Encoding: chunked"),
                                          REPLY_HOLD_OPEN));
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(cap_buf, "http: fetch failed"), cap_buf);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(cap_buf, "chunked"), cap_buf);
    check_no_file_left();

    /* An error status is the reason, however its page is sent. */
    TEST_ASSERT_EQUAL_INT(-1, shell_fetch(HTTP_GET_REPLY,
                                          "HTTP/1.1 404 Not Found\r\n"
                                          "Transfer-Encoding: chunked\r\n\r\n0\r\n\r\n",
                                          REPLY_CLOSE));
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(cap_buf, "status=404"), cap_buf);
    TEST_ASSERT_TRUE_MESSAGE(strstr(cap_buf, "chunked") == NULL, cap_buf);

    TEST_ASSERT_EQUAL_INT(0, shell_fetch(HTTP_GET_REPLY,
                                         "HTTP/1.0 200 OK\r\n\r\n" HTTP_BODY, REPLY_CLOSE));
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(cap_buf, "http: downloaded 12 bytes"), cap_buf);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(cap_buf, "gave no length"), cap_buf);
    check_body_stored();

    /* A matching SHA-256 shows that the file is whole. */
    TEST_ASSERT_EQUAL_INT(0, shell_fetch(HTTP_GET_REPLY " " HTTP_BODY_SHA256,
                                         "HTTP/1.0 200 OK\r\n\r\n" HTTP_BODY, REPLY_CLOSE));
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(cap_buf, "http: downloaded 12 bytes"), cap_buf);
    TEST_ASSERT_TRUE_MESSAGE(strstr(cap_buf, "gave no length") == NULL, cap_buf);
    check_body_stored();

    TEST_ASSERT_EQUAL_INT(0, shell_fetch(HTTP_GET_REPLY,
                                         "HTTP/1.0 200 OK\r\nContent-Length: 12\r\n\r\n"
                                         HTTP_BODY, REPLY_CLOSE));
    TEST_ASSERT_TRUE_MESSAGE(strstr(cap_buf, "gave no length") == NULL, cap_buf);
    check_body_stored();
}

/* Runs `script` against one reply. */
static int lua_fetch(const char *script, const char *reply, enum after_reply after)
{
    int rc = -100;
    lua_State *L = lua_slm_newstate_admin();

    if (L == NULL) {
        return rc;
    }
    if (reply_srv_start(reply, after)) {
        rc = lua_slm_dostring(L, script);
        reply_srv_stop();
    }
    lua_slm_close(L);
    return rc;
}

static void test_http_lua_returns_the_reason(void)
{
    SKIP_IF_NET_DOWN();
    TEST_ASSERT_EQUAL_INT(0, lua_fetch(
        "local r, why = slm.http_get('" HTTP_REPLY_URL "', '" HTTP_REPLY_DEST "')\n"
        "assert(r == nil)\n"
        "assert(type(why) == 'string' and why:find('chunked', 1, true), tostring(why))\n",
        CHUNKED_REPLY("Transfer-Encoding: chunked"), REPLY_HOLD_OPEN));
    check_no_file_left();

    TEST_ASSERT_EQUAL_INT(0, lua_fetch(
        "local r, why = slm.http_get('" HTTP_REPLY_URL "', '" HTTP_REPLY_DEST "')\n"
        "assert(r == nil)\n"
        "assert(type(why) == 'string' and why:find('status=404', 1, true), tostring(why))\n",
        "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\n\r\n", REPLY_CLOSE));

    TEST_ASSERT_EQUAL_INT(0, lua_fetch(
        "local r, why = slm.http_get('" HTTP_REPLY_URL "', '" HTTP_REPLY_DEST "')\n"
        "assert(r and r.status == 200 and r.bytes_received == 12, tostring(why))\n"
        "assert(r.content_length == 0xFFFFFFFF)\n",
        "HTTP/1.0 200 OK\r\n\r\n" HTTP_BODY, REPLY_CLOSE));
    check_body_stored();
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
    RUN_TEST(test_http_request_is_http_1_0);
    RUN_TEST(test_http_header_names_match_in_any_case);
    RUN_TEST(test_http_similar_header_names_are_ignored);
    RUN_TEST(test_http_chunked_reply_is_refused);
    RUN_TEST(test_http_identity_coding_is_accepted);
    RUN_TEST(test_http_content_length_must_be_one_number);
    RUN_TEST(test_http_body_until_close_is_stored);
    RUN_TEST(test_http_cut_transfer_fails);
    RUN_TEST(test_http_error_status_is_reported);
    RUN_TEST(test_http_shell_names_the_reason);
    RUN_TEST(test_http_lua_returns_the_reason);

    return UNITY_END();
}
