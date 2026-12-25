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

#include <wolfssh/ssh.h>

/* `peer_closed`: set by sshd.c's lwIP callbacks on the peer's FIN or RST;
 * borrowed like `ssh`. is_open() is false from then on, while reads still
 * return what arrived before it. */
struct shell_io *shell_io_ssh_create(WOLFSSH *ssh,
                                     const volatile bool *peer_closed);
void             shell_io_ssh_destroy(struct shell_io *io);

#endif /* SHELL_IO_SSH_H */
