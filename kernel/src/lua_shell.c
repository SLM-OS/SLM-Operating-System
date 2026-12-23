/**
 * lua_shell.c - Lua Shell Commands for SLM-OS
 *
 * Provides 'lua' command for interactive scripting and script execution.
 */

#include "lua_slm.h"
#include "shell.h"
#include "shell_session.h"
#include "debug.h"

#include "../lib/lua/src/lua.h"      /* lua_newtable, lua_setglobal, lua_pcall */
#include <stddef.h>

struct lua_arg_list {
    int argc;           /* 0: no `arg` table */
    char **argv;
};

/* lua_pcall body: set the global `arg` from the struct lua_arg_list, as a
 * standalone Lua interpreter does (arg[0] = script path, arg[1..] = extra
 * args), or to nil. Persistent per-session Lua states must not leak argv
 * from a prior script or -e run. */
static int set_arg_global(lua_State *L) {
    const struct lua_arg_list *args = lua_touserdata(L, 1);
    if (args->argc == 0) {
        lua_pushnil(L);
    } else {
        lua_newtable(L);
        for (int i = 1; i < args->argc; i++) {
            lua_pushstring(L, args->argv[i]);
            lua_rawseti(L, -2, i - 1);
        }
    }
    lua_setglobal(L, "arg");
    return 0;
}

/**
 * lua [script] - Run Lua script or enter REPL
 *
 * Usage:
 *   lua              - Enter interactive REPL
 *   lua -e "code"    - Execute code directly
 *   lua <filename>   - Run script from filesystem
 */
static int cmd_lua_common(int argc, char *argv[], bool admin) {
    struct shell_session *sess = shell_session_current();
    bool persistent_repl = (!admin && sess && sess->id != 0 && argc == 1);
    bool close_on_return = !persistent_repl;
    lua_State *L = (persistent_repl && sess) ? (lua_State *)sess->lua : NULL;
    if (persistent_repl && sess && !L) {
        L = lua_slm_newstate();
        if (L) {
            sess->lua = L;
        }
    }
    if (!persistent_repl) {
        L = admin ? lua_slm_newstate_admin() : lua_slm_newstate();
    }
    if (L == NULL) {
        shell_printf("Failed to initialize Lua\n");
        return -1;
    }

    int rc = 0;
    lua_slm_session_begin(L);

    const bool inline_code = argc >= 3 && argv[1][0] == '-' && argv[1][1] == 'e';
    struct lua_arg_list args = {
        .argc = argc >= 2 && !inline_code ? argc : 0,
        .argv = argv,
    };
    /* Protected: out of Lua memory must fail the command, not end the
     * shell task (#1696). */
    lua_pushcfunction(L, set_arg_global);
    lua_pushlightuserdata(L, &args);
    if (lua_pcall(L, 1, 0, 0) != LUA_OK) {
        const char *msg = lua_slm_geterror(L);
        shell_printf("Failed to set the Lua arguments: %s\n",
                     msg ? msg : "(unknown)");
        lua_pop(L, 1);
        rc = -1;
    } else if (argc == 1) {
        /* No arguments - enter REPL */
        lua_slm_repl(L);
    } else if (inline_code) {
        /* -e "code" - execute code */
        rc = lua_slm_dostring(L, argv[2]) == 0 ? 0 : -1;
    } else if (argc >= 2) {
        /* Filename + optional positional args */
        if (lua_slm_dofile(L, argv[1]) != 0) {
            /* File loading failed - try as inline code */
            rc = lua_slm_dostring(L, argv[1]) == 0 ? 0 : -1;
        }
    } else {
        shell_printf("Usage:\n");
        shell_printf("  %s                        - Enter interactive REPL\n",
                     admin ? "lua-admin" : "lua");
        shell_printf("  %s -e \"code\"              - Execute code directly\n",
                     admin ? "lua-admin" : "lua");
        shell_printf("  %s <filename> [args...]   - Run script with positional args\n",
                     admin ? "lua-admin" : "lua");
    }

    if (close_on_return) {
        lua_slm_close(L);       /* ends the watch too, after the finalizers */
    } else {
        lua_slm_session_end(L);
    }

    return rc;
}

static int cmd_lua(int argc, char *argv[]) {
    return cmd_lua_common(argc, argv, false);
}

static int cmd_lua_admin(int argc, char *argv[]) {
    return cmd_lua_common(argc, argv, true);
}

/*
 * admin - Launch the seven-page admin & telemetry suite TUI (M6).
 *
 * Thin wrapper around `lua /mnt/files/admin.lua`. The script is
 * embedded in the kernel image (via demo_scripts.S) and written
 * to /mnt/files/admin.lua at boot by demo_init().
 *
 * Uses the safe Lua bindings only — every mutating control plane
 * (policy swap, gpu_use_set, model_launch) is reachable through
 * a separate `lua-admin` session. Operators run `admin` over telnet
 * for read-only observation; `lua-admin` for control surfaces.
 */
static int cmd_admin(int argc, char *argv[]) {
    (void)argc;
    (void)argv;
    /* Forge an `argv` for cmd_lua_common: it expects argc>=2 with
     * argv[1] as the script path. */
    char *fake_argv[2];
    fake_argv[0] = "admin";
    fake_argv[1] = "/mnt/files/admin.lua";
    return cmd_lua_common(2, fake_argv, false);
}

/* Command registration. Convention (see kernel/src/shell.c): grouped by
 * category, alphabetized within. All entries are SCRIPTING. */
static const shell_cmd_t lua_commands[] = {
    {"admin",     cmd_admin,     "Launch the admin & telemetry TUI (M6)",          false, SHELL_CAT_SCRIPTING},
    {"lua",       cmd_lua,       "Lua scripting (concurrent-safe REPL or script)", false, SHELL_CAT_SCRIPTING},
    {"lua-admin", cmd_lua_admin, "Lua scripting with global admin bindings",       true,  SHELL_CAT_SCRIPTING},
};

void lua_shell_init(void) {
    for (size_t i = 0; i < sizeof(lua_commands) / sizeof(lua_commands[0]); i++) {
        shell_register_command(&lua_commands[i]);
    }
    lua_slm_init();
}
