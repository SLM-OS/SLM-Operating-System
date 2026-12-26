/*
 * passwd_shell.c - `adduser` / `passwd` / `deluser` / `whoami`.
 *
 * Minimal interactive surface for #199d (#896). For this iteration
 * the password is passed on the command line:
 *
 *   adduser <name> <password>
 *   passwd  <name> <new-password>
 *   deluser <name>
 *   whoami
 *
 * That's a deliberate simplification — proper no-echo prompting
 * requires shell_io changes (#199e candidate) that don't belong in
 * the auth-correctness sub-ticket. Operators on the console see
 * what they type.
 *
 * adduser, passwd and deluser run on the serial console only (#1518,
 * refused_off_console below); whoami runs in every session.
 */

#include "passwd.h"
#include "shell.h"
#include "shell_internal.h"
#include "shell_session.h"
#include "string.h"
#include "uart.h"

#include <stdbool.h>
#include <stddef.h>

static const char *result_str(int rc)
{
    switch (rc) {
    case PASSWD_OK:           return "ok";
    case PASSWD_E_BAD_ARG:    return "bad argument";
    case PASSWD_E_NOT_FOUND:  return "user not found";
    case PASSWD_E_WRONG:      return "wrong password";
    case PASSWD_E_IO:         return "io error (/mnt/files missing, full or failing?)";
    case PASSWD_E_FULL:       return "user table full";
    case PASSWD_E_EXISTS:     return "user already exists";
    case PASSWD_E_LAST_USER:  return "refusing to remove last user";
    case PASSWD_E_FORMAT:     return "passwd file format error";
    case PASSWD_E_KDF:        return "kdf failure";
    case PASSWD_E_COST:       return "passwd entry cost factor too high (corrupt /etc/passwd?)";
    case PASSWD_E_TOO_BIG:    return "/mnt/files/etc/passwd is too large to change; nothing changed";
    case PASSWD_E_BAD_NAME:   return "bad user name (empty, starts with '#', or has a ':' "
                                     "or a control character); nothing changed";
    default:                  return "unknown";
    }
}

/*
 * #1518: the three commands that change the user list run on the serial
 * console only. A telnet session needs no login, so with them open to every
 * session anyone who reached port 2323 could add an SSH user or reset any
 * password; and a logged-in SSH user could do the same to every other user.
 * Checked here, in each handler, before the arguments are looked at: the
 * command table and the help text decide nothing. shell_session_on_console()
 * is false for telnet and SSH sessions and for a task without a session of
 * its own, such as one a network session starts with slm.task_create.
 * The user file itself is still an ordinary file to the other shell commands
 * of a network session (docs/security.md, "User management on the console
 * only").
 */
static bool refused_off_console(const char *verb)
{
    if (shell_session_on_console()) {
        return false;
    }
    shell_printf("%s: refused: user management runs on the serial console "
                 "only (#1518)\r\n", verb);
    return true;
}

int cmd_adduser(int argc, char **argv)
{
    if (refused_off_console("adduser")) {
        return PASSWD_E_NOT_CONSOLE;
    }
    if (argc < 3) {
        shell_printf("usage: adduser <name> <password>\r\n");
        return -1;
    }
    int rc = passwd_adduser(argv[1], argv[2]);
    shell_printf("adduser %s: %s\r\n", argv[1], result_str(rc));
    return rc;
}

/*
 * Console only (#1518), so whoever runs this has the serial console: the
 * old password is not asked for, and any user's password can be set.
 */
int cmd_passwd(int argc, char **argv)
{
    if (refused_off_console("passwd")) {
        return PASSWD_E_NOT_CONSOLE;
    }
    if (argc < 3) {
        shell_printf("usage: passwd <name> <new-password>\r\n");
        return -1;
    }
    int rc = passwd_set(argv[1], argv[2]);
    shell_printf("passwd %s: %s\r\n", argv[1], result_str(rc));
    return rc;
}

int cmd_deluser(int argc, char **argv)
{
    if (refused_off_console("deluser")) {
        return PASSWD_E_NOT_CONSOLE;
    }
    if (argc < 2) {
        shell_printf("usage: deluser <name>\r\n");
        return -1;
    }
    int rc = passwd_deluser(argv[1]);
    shell_printf("deluser %s: %s\r\n", argv[1], result_str(rc));
    return rc;
}

/*
 * `whoami` returns the SSH-authenticated user when running inside an
 * SSH session, or "console" on the UART. shell_session today doesn't
 * carry the authenticated identity — #199d wires the SSH callback to
 * stash it into `shell_session.auth_user` (a new field added in this
 * patch) and falls back to "console" otherwise.
 *
 * For this initial commit, we only have the console-path semantics —
 * SSH sessions also report "console" until the per-session identity
 * plumbing lands. Documenting up-front: the bootstrap gate works
 * (passwd_any_users) but the user-identity carry-through is partial.
 */
int cmd_whoami(int argc, char **argv)
{
    (void)argc; (void)argv;
    struct shell_session *s = shell_session_current();
    if (s && s->id == 0u) {
        shell_printf("console\r\n");
    } else if (s) {
        shell_printf("ssh\r\n");   /* placeholder until #199d-2 plumbs identity */
    } else {
        shell_printf("?\r\n");
    }
    return 0;
}
