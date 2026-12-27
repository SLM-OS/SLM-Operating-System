/*
 * sshd_autostart.h - Boot-time entry for the SSH daemon.
 *
 * Modeled on `kernel/include/telnetd_autostart.h`. Called once from
 * shell_init at boot; either:
 *
 *   1. /mnt/files/etc/sshd.conf says enable=1  →  start sshd on the
 *      configured port.
 *   2. NET_SSHD_AUTOSTART compile define is set  →  start on the
 *      compile-default port.
 *   3. Otherwise, silent no-op.
 *
 * Default for #199c / #891 is OFF — the bootstrap gate that makes a
 * default-on flip safe lives in #199d / #896, and the flip itself
 * happens in #199e / #895. This module is the wiring; the policy
 * sits in CMakeLists.txt's NET_SSHD_AUTOSTART option.
 */

#ifndef SSHD_AUTOSTART_H
#define SSHD_AUTOSTART_H

void sshd_autostart(void);

/* Two ways autostart's start step ends without calling sshd_start() again,
 * besides sshd_start()'s own codes (sshd.h). Both mean "not started by
 * autostart", and neither is an error of sshd:
 *   SUPERSEDED: sshd_start() or sshd_stop() ran during a wait between two
 *               attempts (`sshd start`, `sshd stop`, `sshd
 *               regenerate-host-key`, a network restart that brought a
 *               listener back). What that call left stands.
 *   NET_DOWN:   the network was shut down during a wait and is still down. */
#define SSHD_AUTOSTART_E_SUPERSEDED  (-100)
#define SSHD_AUTOSTART_E_NET_DOWN    (-101)

#endif /* SSHD_AUTOSTART_H */
