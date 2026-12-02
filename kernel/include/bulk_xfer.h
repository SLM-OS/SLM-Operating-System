/*
 * Raw-TCP bulk transfer, DUT side (#25).
 *
 * Implements the OS-neutral protocol of
 * docs/evidence/nic-25/tools/bulk_xfer.py so the same server commands
 * time a 1 GiB transfer to and from Linux and SLM-OS:
 *
 *   to-DUT   : the server connects to DUT:5002, sends the file and shuts
 *              down its write side. SLM-OS stores every byte in RAM,
 *              computes SHA-256 while the data arrives, replies one ASCII
 *              line "<sha256-hex> <byte-count>\n" and closes.
 *              (server: bulk_xfer.py send <dut_ip> <file>)
 *   from-DUT : the server listens on :5003; `bulk send <server>` connects
 *              and sends the stored bytes, then closes.
 *              (server: bulk_xfer.py recv [timeout_s])
 *
 * Shell (net_shell.c): bulk listen [MiB] [port] | send <ip> [port] |
 * status | stop | free.
 *
 * Storage is a list of 2 MiB PMM blocks allocated by `bulk listen`
 * (outside any lock), so 1 GiB needs no contiguous gigabyte. The hash
 * runs on a helper task on the last CPU that follows the receive
 * cursor, so the lwIP receive path (CPU 0, core lock held) only copies.
 */

#ifndef BULK_XFER_H
#define BULK_XFER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define BULK_RX_PORT        5002
#define BULK_TX_PORT        5003
#define BULK_CHUNK_BYTES    (2u * 1024u * 1024u)
#define BULK_MAX_CHUNKS     1024u              /* 2 GiB */
#define BULK_REPLY_MAX      96                 /* 64 hex + ' ' + 20 digits + '\n' + NUL */

/*
 * Allocate `capacity` bytes of store (rounded up to 2 MiB blocks; an
 * existing store of at least that size is reused) and listen on `port`
 * (5002 when 0). Returns 0 or a negative NET_E_* code; on NET_E_NO_MEM
 * the store keeps the blocks it had before the call.
 */
int bulk_listen(uint64_t capacity, uint16_t port);

/* Connect to ip:port (5003 when 0, ip in network byte order) and send
 * the bytes received last. Returns 0 once the connect is under way. */
int bulk_send_start(uint32_t ip, uint16_t port);

/* Close the listener and abort any transfer; keeps the store. */
void bulk_xfer_stop(void);

/* bulk_xfer_stop() and release the store. Returns 0, or NET_E_BUSY
 * (listener stopped, store kept) when a transfer started after the
 * stop, a concurrent bulk_listen/bulk_free is resizing the store, or
 * the hash task did not leave the store within 1 s. */
int bulk_free(void);

enum bulk_state {
    BULK_IDLE = 0,
    BULK_LISTENING,
    BULK_RECEIVING,
    BULK_HASHING,         /* peer finished; hash catching up */
    BULK_REPLIED,         /* reply sent; ready for `bulk send` or another run */
    BULK_SENDING,
    BULK_SENT,
    BULK_FAILED,
};

struct bulk_status {
    enum bulk_state state;
    bool     listening;
    uint16_t port;
    uint64_t capacity;
    uint64_t stored;          /* bytes received in the last to-DUT run */
    uint64_t hashed;
    uint64_t rx_us;           /* accept .. reply sent */
    uint64_t sent;            /* bytes acknowledged in the last from-DUT run */
    uint64_t tx_us;           /* connect .. last ACK */
    char     sha256_hex[65];  /* last to-DUT digest, "" if none */
    uint32_t rx_cpu0_permille;   /* last to-DUT run: CPU 0 busy, x10 percent */
    uint32_t rx_cpuall_permille; /* all CPUs' busy over one CPU's wall, x10 percent */
    bool rx_cpu_valid;           /* the two above were measured (AI scheduler
                                  * builds, after a completed to-DUT run) */
    const char *error;
};

void bulk_get_status(struct bulk_status *out);
const char *bulk_state_name(enum bulk_state s);

/* Pure helpers (tested in test_bulk_xfer.c). */

/* The reply line "<64 hex> <count>\n". Returns its length. */
size_t bulk_format_reply(const uint8_t digest[32], uint64_t count,
                         char out[BULK_REPLY_MAX]);

/* Copy `len` bytes into a chunked store at `offset`, crossing 2 MiB
 * block boundaries. Returns bytes copied (short if past the blocks). */
size_t bulk_store_write(uint8_t *const *chunks, size_t nchunks, size_t chunk_bytes,
                        uint64_t offset, const uint8_t *src, size_t len);

#endif /* BULK_XFER_H */
