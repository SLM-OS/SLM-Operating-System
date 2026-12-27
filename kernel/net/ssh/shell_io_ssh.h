/*
 * shell_io_ssh.h - wolfSSH-backed shell_io constructor.
 *
 * Allocates a shell_io that drives I/O through a wolfSSH stream
 * (see kernel/net/ssh/shell_io_ssh.c). Caller-owned: destroy with
 * shell_io_ssh_destroy when the session ends.
 *
 * Note: the WOLFSSH pointer is borrowed — the caller is responsible
 * for keeping it alive for the lifetime of this shell_io and for
 * freeing it (`wolfSSH_free`) after `shell_io_ssh_destroy`.
 */

#ifndef SHELL_IO_SSH_H
#define SHELL_IO_SSH_H

#include "shell_io.h"

#include <stdint.h>

#include <wolfssh/ssh.h>

struct ssh_wolf_call {
    volatile bool busy;     /* the session's task is inside a wolfSSH call */
    uint16_t      owner;    /* of what it allocates there (wolf_heap.h) */
};

/* `peer_closed`: set by sshd.c's lwIP callbacks on the peer's FIN or RST;
 * borrowed like `ssh`. is_open() is false from then on, while reads still
 * return what arrived before it. `call`: see shell_io_ssh_wolf_begin();
 * borrowed too. */
struct shell_io *shell_io_ssh_create(WOLFSSH *ssh,
                                     const volatile bool *peer_closed,
                                     struct ssh_wolf_call *call);
void             shell_io_ssh_destroy(struct shell_io *io);

/* Around every wolfSSH call that a session's task makes on its object. A kill
 * waits for the end of the call (kill_defer.h), because a task stopped in the
 * middle leaves the object half changed, and freeing that is a wild free.
 * `busy` is true in between: a task that was stopped there by force leaves
 * it set, and then the object must not be touched again; its memory is freed
 * by owner (#1802). A pending kill ends the task in one of the two. */
void shell_io_ssh_wolf_begin(struct ssh_wolf_call *call);
void shell_io_ssh_wolf_end(struct ssh_wolf_call *call);

#endif /* SHELL_IO_SSH_H */
