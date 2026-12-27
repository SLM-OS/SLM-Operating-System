/*
 * help.c - File-Driven Help System for SLM-OS
 *
 * Centralizes all command help text in one file. Help is written to the
 * filesystem at boot and read on demand, keeping RAM usage minimal.
 *
 * To add help for a new command:
 * 1. Add a HELP_TEXT entry in the help_entries[] array
 * 2. The text will be written to /help/<command>.txt at boot
 */

#include "help.h"
#include "shell.h"
#include "vfs.h"
#include "littlefs_slm.h"
#include "string.h"
#include <stddef.h>

/* ============================================================================
 * Help Text Definitions
 *
 * Each entry defines help for one command. The text is written to
 * /help/<name>.txt at boot time.
 * ============================================================================ */

struct help_entry {
    const char *name;    /* Command name (also filename without .txt) */
    const char *text;    /* Full help text */
};

#define HELP_TEXT(cmd, content) { cmd, content }

#ifdef CONFIG_WEIGHT_PAGER
#define HELP_SLM_PAGER \
        "  pager on <MB> [ram | sd <dir> | sd <slot>=<path> ...] [--verify-all]\n" \
        "                                       Page the weights of CPU prompts through a pool\n" \
        "                                       of 2 MB blocks, filled from RAM or the SD card\n" \
        "  pager off | stats | reset            Stop; counters; empty pool and zero counters\n"
#else
#define HELP_SLM_PAGER ""
#endif

static const struct help_entry help_entries[] = {
    HELP_TEXT("help",
        "help - Display command help\n"
        "\n"
        "Usage:\n"
        "  help          List all available commands\n"
        "  help <cmd>    Show detailed help for a command\n"
        "\n"
        "Examples:\n"
        "  help          Show command list\n"
        "  help cp       Show help for the cp command\n"
        "  help grep     Show help for grep\n"
    ),

    HELP_TEXT("ls",
        "ls - List directory contents\n"
        "\n"
        "Usage:\n"
        "  ls [path]     List directory (default: current directory)\n"
        "\n"
        "Output format for mounted filesystems:\n"
        "  name    [f]    size    - Regular file with size in bytes\n"
        "  name    [d]    0       - Directory\n"
        "\n"
        "Examples:\n"
        "  ls            List current directory\n"
        "  ls /          List root directory\n"
        "  ls /sys       List system info directory\n"
        "  ls ..         List parent directory\n"
    ),

    HELP_TEXT("cd",
        "cd - Change current directory\n"
        "\n"
        "Usage:\n"
        "  cd [path]     Change to path (default: /)\n"
        "\n"
        "Special paths:\n"
        "  .             Current directory (no change)\n"
        "  ..            Parent directory\n"
        "  /             Root directory\n"
        "\n"
        "Examples:\n"
        "  cd /mnt/files     Change to files directory\n"
        "  cd ..             Go up one level\n"
        "  cd                Return to root\n"
    ),

    HELP_TEXT("pwd",
        "pwd - Print working directory\n"
        "\n"
        "Usage:\n"
        "  pwd           Display current directory path\n"
        "\n"
        "Example:\n"
        "  pwd\n"
        "  /mnt/files\n"
    ),

    HELP_TEXT("cat",
        "cat - Display file contents\n"
        "\n"
        "Usage:\n"
        "  cat <path> [offset] [length]\n"
        "\n"
        "Arguments:\n"
        "  path          File to display\n"
        "  offset        Start position in bytes (optional)\n"
        "  length        Number of bytes to read (optional)\n"
        "\n"
        "Examples:\n"
        "  cat /sys/memory           Show memory info\n"
        "  cat hello.txt             Show file contents\n"
        "  cat large.bin 0 64        Show first 64 bytes\n"
        "  cat large.bin 64 64       Show next 64 bytes\n"
    ),

    HELP_TEXT("cp",
        "cp - Copy files\n"
        "\n"
        "Usage:\n"
        "  cp <source> <destination>\n"
        "\n"
        "Copies file contents from source to destination. Works across\n"
        "mount points. Destination is overwritten if it exists.\n"
        "\n"
        "Examples:\n"
        "  cp hello.txt backup.txt           Copy in current dir\n"
        "  cp /mnt/files/a.txt ./b.txt       Copy with paths\n"
    ),

    HELP_TEXT("mv",
        "mv - Move or rename files\n"
        "\n"
        "Usage:\n"
        "  mv <source> <destination>\n"
        "\n"
        "Moves or renames a file or directory. Both paths must be\n"
        "in the same mounted filesystem.\n"
        "\n"
        "Examples:\n"
        "  mv old.txt new.txt       Rename file\n"
        "  mv file.txt subdir/      Move to subdirectory\n"
    ),

    HELP_TEXT("rm",
        "rm - Remove files or directories\n"
        "\n"
        "Usage:\n"
        "  rm <path>\n"
        "\n"
        "Removes a file or empty directory. Directories must be\n"
        "empty before removal.\n"
        "\n"
        "Examples:\n"
        "  rm temp.txt      Remove a file\n"
        "  rm emptydir      Remove empty directory\n"
    ),

    HELP_TEXT("mkdir",
        "mkdir - Create directory\n"
        "\n"
        "Usage:\n"
        "  mkdir <path>\n"
        "\n"
        "Creates a new directory in a mounted filesystem.\n"
        "\n"
        "Examples:\n"
        "  mkdir logs              Create in current dir\n"
        "  mkdir /mnt/files/data   Create with full path\n"
    ),

    HELP_TEXT("touch",
        "touch - Create empty file\n"
        "\n"
        "Usage:\n"
        "  touch <path>\n"
        "\n"
        "Creates an empty file if it doesn't exist. If the file\n"
        "already exists, it is NOT modified or truncated.\n"
        "\n"
        "Examples:\n"
        "  touch newfile.txt       Create empty file\n"
        "  touch log.txt           Create log file\n"
    ),

    HELP_TEXT("write",
        "write - Write content to file\n"
        "\n"
        "Usage:\n"
        "  write <path> <content...>\n"
        "\n"
        "Creates or overwrites a file with the given content.\n"
        "All arguments after path are joined with spaces.\n"
        "\n"
        "Examples:\n"
        "  write test.txt Hello World      Write 'Hello World'\n"
        "  write log.txt Started at boot   Write log entry\n"
    ),

    HELP_TEXT("put",
        "put - Write binary hex to file\n"
        "\n"
        "Usage:\n"
        "  put <path> <hex...>\n"
        "  put -a <path> <hex...>\n"
        "\n"
        "Decodes hexadecimal bytes and writes them to a file. The default\n"
        "mode overwrites the destination; use -a to append another chunk.\n"
        "All hex arguments are concatenated without spaces before decoding.\n"
        "\n"
        "Examples:\n"
        "  put blob.bin 000102ff           Write 4 raw bytes\n"
        "  put -a blob.bin aabbccdd        Append another 4 bytes\n"
    ),

    HELP_TEXT("xput",
        "xput - Framed upload session for binary files\n"
        "\n"
        "Usage:\n"
        "  xput begin <path> <size>\n"
        "  xput chunk <offset> <hex...>\n"
        "  xput status\n"
        "  xput finish\n"
        "  xput abort\n"
        "\n"
        "Starts an upload session, appends offset-checked chunks, and\n"
        "finishes only when the received byte count matches the declared\n"
        "size. This is intended for host upload tools.\n"
        "\n"
        "For higher throughput on large files, prefer `xput-bin` (#597\n"
        "Option B) which streams raw bytes without hex 2x expansion.\n"
        "\n"
        "Examples:\n"
        "  xput begin blob.bin 1024\n"
        "  xput chunk 0 000102ff\n"
        "  xput chunk 4 aabbccdd\n"
        "  xput finish\n"
    ),

    HELP_TEXT("xput-bin",
        "xput-bin - Direct binary upload (#597 Option B)\n"
        "\n"
        "Usage:\n"
        "  xput-bin <path> <total> [<have> <checksum>]\n"
        "\n"
        "Streams `total` raw bytes straight into the named file via the\n"
        "current shell session's TCP transport — no hex encoding, no\n"
        "per-line shell parse. Sustains 1+ MB/s on hardware where the\n"
        "framed `xput chunk` protocol caps at ~125 KB/s due to hex 2x\n"
        "expansion + line-edit per-byte overhead.\n"
        "\n"
        "Wire format: telnet IAC byte-stuffed (0xFF in payload doubles\n"
        "to 0xFF 0xFF on the wire per RFC 854). The client streams from\n"
        "the N of the `XPUT-BIN ready offset=N` response onwards.\n"
        "\n"
        "The bytes go to <path>.xput-tmp, which replaces <path> once all\n"
        "of them are stored. A cut upload leaves it. N is <have> if that\n"
        "file is <have> bytes long with this FNV-1a checksum, else 0.\n"
        "That name is reserved for uploads: a file there is replaced, a\n"
        "directory there makes the upload fail.\n"
        "\n"
        "Use `slm-put.py --protocol binary` to drive this from the\n"
        "host side.\n"
    ),

    HELP_TEXT("xget-bin",
        "xget-bin - Direct binary download (mirror of xput-bin)\n"
        "\n"
        "Usage:\n"
        "  xget-bin <path> [skip]\n"
        "\n"
        "Streams the file at `path` raw over the current shell session's\n"
        "TCP transport. Symmetric counterpart to xput-bin for the\n"
        "device→host direction. `skip` is an optional resume offset —\n"
        "bytes at file positions [skip, total) are sent. Default skip=0.\n"
        "\n"
        "Wire format: telnet IAC byte-stuffed (0xFF in payload doubles\n"
        "to 0xFF 0xFF on the wire per RFC 854). The host's TelnetShell\n"
        "un-stuffs it back to the original bytes.\n"
        "\n"
        "Protocol:\n"
        "  client:  xget-bin <path> [skip]\\n\n"
        "  kernel:  XGET-BIN ready size=<total>\\r\\n\n"
        "  kernel:  <total - skip> raw bytes (with 0xFF doubled)\n"
        "  kernel:  XGET-BIN done size=<total>\\r\\n\n"
        "\n"
        "Use `scripts/tools/slm-get.py` to drive this from the host\n"
        "side.\n"
    ),

    HELP_TEXT("append",
        "append - Append content to file\n"
        "\n"
        "Usage:\n"
        "  append <path> <content...>\n"
        "\n"
        "Appends content to an existing file. Creates the file\n"
        "if it doesn't exist.\n"
        "\n"
        "Examples:\n"
        "  append log.txt New entry        Add to log file\n"
    ),

    HELP_TEXT("truncate",
        "truncate - Truncate file to size\n"
        "\n"
        "Usage:\n"
        "  truncate <path> <size>\n"
        "\n"
        "Truncates a file to the specified size in bytes.\n"
        "Use size 0 to empty a file.\n"
        "\n"
        "Examples:\n"
        "  truncate log.txt 0       Clear log file\n"
        "  truncate data.bin 1024   Truncate to 1KB\n"
    ),

    HELP_TEXT("stat",
        "stat - Show file information\n"
        "\n"
        "Usage:\n"
        "  stat <path>\n"
        "\n"
        "Displays file or directory information including:\n"
        "  - Full path\n"
        "  - Type (regular file, directory, virtual)\n"
        "  - Size in bytes (for files)\n"
        "\n"
        "Examples:\n"
        "  stat hello.txt       Show file info\n"
        "  stat /mnt/files      Show directory info\n"
        "  stat /sys/memory     Show virtual file info\n"
    ),

    HELP_TEXT("tree",
        "tree - Recursive directory listing\n"
        "\n"
        "Usage:\n"
        "  tree [path] [depth]\n"
        "\n"
        "Recursively lists directory contents with indentation.\n"
        "Default path is current directory, default depth is 5.\n"
        "\n"
        "Examples:\n"
        "  tree                  List current dir recursively\n"
        "  tree /mnt/files       List files directory\n"
        "  tree / 2              List root with depth 2\n"
    ),

    HELP_TEXT("wc",
        "wc - Count lines, words, bytes\n"
        "\n"
        "Usage:\n"
        "  wc <path>\n"
        "\n"
        "Counts and displays:\n"
        "  - Number of lines (newline characters)\n"
        "  - Number of words (whitespace-separated)\n"
        "  - Number of bytes (file size)\n"
        "\n"
        "Output format:  lines  words  bytes  path\n"
        "\n"
        "Example:\n"
        "  wc readme.txt\n"
        "        4       12       74  readme.txt\n"
    ),

    HELP_TEXT("hexdump",
        "hexdump - Display file in hexadecimal\n"
        "\n"
        "Usage:\n"
        "  hexdump <path> [offset] [length]\n"
        "\n"
        "Displays file contents in hex with ASCII sidebar.\n"
        "Default length is 256 bytes.\n"
        "\n"
        "Output format:\n"
        "  OFFSET  HEX BYTES (16 per line)  |ASCII|\n"
        "\n"
        "Examples:\n"
        "  hexdump hello.txt             First 256 bytes\n"
        "  hexdump data.bin 0 32         First 32 bytes\n"
        "  hexdump data.bin 256 64       64 bytes at offset 256\n"
    ),

    HELP_TEXT("grep",
        "grep - Search for pattern in file\n"
        "\n"
        "Usage:\n"
        "  grep <pattern> <path>\n"
        "\n"
        "Searches for a substring pattern in the file and prints\n"
        "matching lines with line numbers. Case-sensitive.\n"
        "\n"
        "Output format:\n"
        "  line_number: matching line content\n"
        "  (N matches)\n"
        "\n"
        "Examples:\n"
        "  grep error log.txt       Find lines with 'error'\n"
        "  grep Hello hello.txt     Find 'Hello'\n"
    ),

    HELP_TEXT("find",
        "find - Find files by name pattern\n"
        "\n"
        "Usage:\n"
        "  find <path> <pattern>\n"
        "\n"
        "Recursively searches for files matching the pattern.\n"
        "Works only on mounted filesystems (not virtual dirs).\n"
        "\n"
        "Wildcards:\n"
        "  *     Match any sequence of characters\n"
        "  ?     Match any single character\n"
        "\n"
        "Examples:\n"
        "  find /mnt/files *.txt       All .txt files\n"
        "  find /mnt/files log*        Files starting with 'log'\n"
        "  find /mnt/files test?.c     test1.c, test2.c, etc.\n"
    ),

    HELP_TEXT("df",
        "df - Show filesystem statistics\n"
        "\n"
        "Usage:\n"
        "  df [path]\n"
        "\n"
        "Shows disk usage for mounted filesystems.\n"
        "Default path is /mnt/files.\n"
        "\n"
        "Output:\n"
        "  Filesystem      Blocks     Used     Free   Use%\n"
        "  /mnt/files         256        4      252     1%\n"
        "                   1024K     16K    1008K\n"
    ),

    HELP_TEXT("mem",
        "mem - Show memory statistics\n"
        "\n"
        "Usage:\n"
        "  mem\n"
        "  mem heapmax-reset\n"
        "\n"
        "Displays physical memory manager (PMM) statistics:\n"
        "  - Total and free pages\n"
        "  - Memory in KB/MB\n"
        "  - Buddy allocator state\n"
        "and the Rust heap: total, used, free, and the longest heap\n"
        "lock section (IRQs masked) for alloc and free since boot\n"
        "(images built with HEAP_STATS=ON, and test kernels);\n"
        "heapmax-reset prints, then clears that maximum.\n"
    ),

#if defined(NET_SSHD)
    HELP_TEXT("adduser",
        "adduser - Add SSH user (Phase 3 / #199d)\n"
        "\n"
        "Usage:\n"
        "  adduser <name> <password>\n"
        "\n"
        "Hashes the password via scrypt (N=2^15, r=8, p=1 — RFC 7914\n"
        "floor) with a fresh per-user salt and appends a PHC-encoded\n"
        "line to /mnt/files/etc/passwd. Bootstrap rule: the FIRST\n"
        "user added (typically `adduser root ...`) opens the SSH\n"
        "auth gate — until then sshd refuses every login attempt.\n"
        "\n"
        "Serial console only: a telnet or SSH session gets\n"
        "`adduser: refused` and nothing is changed (#1518).\n"
        "A name that is empty, starts with '#', or has a ':' or a\n"
        "control character is refused with `bad user name`.\n"
    ),

    HELP_TEXT("deluser",
        "deluser - Remove SSH user\n"
        "\n"
        "Usage:\n"
        "  deluser <name>\n"
        "\n"
        "Refuses to remove the LAST remaining user to avoid locking\n"
        "the operator out of SSH.\n"
        "\n"
        "Serial console only: a telnet or SSH session gets\n"
        "`deluser: refused` and nothing is changed (#1518).\n"
    ),

    HELP_TEXT("passwd",
        "passwd - Change an SSH user password\n"
        "\n"
        "Usage:\n"
        "  passwd <name> <new-password>\n"
        "\n"
        "Re-hashes with a fresh random salt. The current password is\n"
        "NOT required: the command runs on the serial console only.\n"
        "A telnet or SSH session gets `passwd: refused` and nothing\n"
        "is changed (#1518). A name that is not in the file is added;\n"
        "the name rules of `adduser` apply.\n"
    ),

    HELP_TEXT("whoami",
        "whoami - Print current user identity\n"
        "\n"
        "Usage:\n"
        "  whoami\n"
        "\n"
        "Returns `console` for the UART shell, `ssh` for sessions\n"
        "opened through the SSH daemon. (#199d ships a partial\n"
        "implementation — per-session identity carry-through lands\n"
        "with the #199d-2 follow-up.)\n"
    ),

    HELP_TEXT("sshd",
        "sshd - SSH daemon (port 22 / 2222)\n"
        "\n"
        "Usage:\n"
        "  sshd                          Show status (alias of `sshd status`)\n"
        "  sshd status                   Running state, port, KEX counters\n"
        "  sshd start [port]             Bring up the listener (default 2222)\n"
        "  sshd stop                     Tear down the listener + active sessions\n"
        "  sshd fingerprint              SHA-256 fingerprint of the host public key\n"
        "  sshd regenerate-host-key      Remove + recreate the host keypair (rare)\n"
        "\n"
        "Wired against the vendored wolfSSH (v1.4.18-stable) + wolfCrypt\n"
        "(v5.7.4-stable) on top of the kernel's lwIP raw TCP API. KEX:\n"
        "curve25519-sha256. Cipher: AES-256-GCM. Host key: Ed25519,\n"
        "persisted to /mnt/files/etc/ssh/host_ed25519_key. The .pub file\n"
        "is OpenSSH-compatible — `cat .pub >> ~/.ssh/known_hosts` works.\n"
        "\n"
        "#199c lands the shell-channel binding (today the daemon refuses\n"
        "shell channels after KEX); #199d adds real password auth; #199e\n"
        "flips the autostart default to ON behind the bootstrap gate.\n"
    ),
#endif

    HELP_TEXT("rng",
        "rng - Crypto-quality random number generator\n"
        "\n"
        "Usage:\n"
        "  rng                       Show source, TRNG state, byte counters\n"
        "  rng status                Same as `rng`\n"
        "  rng stats                 Compact one-line counter dump\n"
        "  rng selftest              4 KB pull + chi-squared sanity check\n"
        "  rng read [N]              Hex-dump N crypto-bytes (1..1024; default 32)\n"
        "\n"
        "Source ordering: architectural TRNG (RNDR on Cortex-A78AE,\n"
        "RDRAND on x86-64) if present, otherwise a SHA-256-mixed\n"
        "timer-jitter pool seeded with DTB /chosen entropy. Distinct\n"
        "from `lwip_rand_slm` — the latter is for TCP ISN choices and\n"
        "is explicitly not cryptographic.\n"
        "\n"
        "The selftest is a sanity check, not a statistical claim — the\n"
        "full SP800-90B audit lives off-target (#199e / #895).\n"
    ),

    HELP_TEXT("tasks",
        "tasks - List all tasks\n"
        "\n"
        "Usage:\n"
        "  tasks\n"
        "\n"
        "Displays all tasks with:\n"
        "  - Task ID\n"
        "  - State (ready, running, blocked, terminated)\n"
        "  - CPU affinity\n"
        "  - Priority\n"
        "  - Task name\n"
    ),

    HELP_TEXT("usertest",
        "usertest - Run the EL0 smoke task (#697 PR-4)\n"
        "\n"
        "Usage:\n"
        "  usertest\n"
        "\n"
        "Creates a user-mode (EL0) task whose entry is `user_smoke_main`\n"
        "in .text.user, runs it on the per-task TTBR0_EL1 from PR-3, and\n"
        "waits up to 1 s for it to terminate. The task prints\n"
        "\"[USERTEST] hello\" via SYS_LOG and exits via SYS_EXIT.\n"
        "\n"
        "Used to verify the EL1 -> EL0 -> EL1 round-trip end-to-end.\n"
    ),

    HELP_TEXT("mmaptest",
        "mmaptest - Run the EL0 sys_mmap/munmap smoke task\n"
        "\n"
        "Usage:\n"
        "  mmaptest\n"
        "\n"
        "Creates a user-mode (EL0) task that calls sys_mmap to allocate\n"
        "a single anonymous RW page, writes a sentinel through the user\n"
        "VA, reads it back, then calls sys_munmap. Logs\n"
        "\"[MMAPTEST] mmap+write+read+munmap ok\" on success.\n"
        "\n"
        "Used to verify the dynamic-user-memory path end-to-end.\n"
    ),

    HELP_TEXT("userelf",
        "userelf - Run the embedded EL0 hello ELF\n"
        "\n"
        "Usage:\n"
        "  userelf\n"
        "\n"
        "Loads a static ARM64 ELF (built from user/hello and embedded\n"
        "in the kernel image at link time) into a fresh per-task EL0\n"
        "address space, then schedules and runs it. The program logs\n"
        "\"[ELFTEST] hello from EL0 ELF\" via SYS_LOG and exits via\n"
        "SYS_EXIT.\n"
        "\n"
        "Same program as `run hello`, but waits for it to exit and\n"
        "prints \"userelf: ok\". `elftest` checks only the ELF header\n"
        "rules and runs nothing.\n"
    ),

    HELP_TEXT("cpu",
        "cpu - Show CPU status\n"
        "\n"
        "Usage:\n"
        "  cpu\n"
        "  cpu resurrect <N>  (Pi 5) restart CPU N if a fault turned it off.\n"
        "                     The supervisor does so by itself within seconds.\n"
        "                     A retired CPU stays off until a reboot: 3 faults\n"
        "                     in an hour, or it died with a scheduler lock.\n"
        "  cpu ndiv <9-135>   (Jetson) pin every core's clock request:\n"
        "                     MHz = 12.8 x NDIV, 105 = 1344, 135 = 1728.\n"
        "                     Diagnostic (#1204). Switches to manual clock mode,\n"
        "                     which `clocks auto` ends; not persistent.\n"
        "\n"
        "Displays per-core information:\n"
        "  - Status: online, offline or retired\n"
        "  - Currently running task\n"
        "  - Isolation state\n"
    ),

    HELP_TEXT("canary",
        "canary - Check task stack canaries (#601 Bug B diagnostic)\n"
        "\n"
        "Usage:\n"
        "  canary\n"
        "\n"
        "Iterates every live task and verifies the 64-byte canary\n"
        "pattern at stack_base. Reports the stack inventory\n"
        "([stack_base..stack_top) for each task) and any tasks whose\n"
        "canary has been smashed by a stack overflow or wild write.\n"
        "Diagnostic only — no side effects.\n"
        "\n"
        "Also runs automatically inside the panic handler to surface\n"
        "stack-corruption symptoms at crash time.\n"
    ),

    HELP_TEXT("kill",
        "kill - Terminate a task\n"
        "\n"
        "Usage:\n"
        "  kill <pid> [wait-ms]\n"
        "\n"
        "Terminates the task with the given process ID.\n"
        "Use 'tasks' to see task IDs.\n"
        "\n"
        "A task in an SLM prompt stops at its next token and gives\n"
        "back what it holds. One that has not stopped after wait-ms\n"
        "(default 5000; at least 20000 during a model load or unless\n"
        "the session is on the CPU path) is killed by force; its\n"
        "session then needs a reload (slm close, slm launch).\n"
        "\n"
        "Example:\n"
        "  kill 5        Terminate task with ID 5\n"
    ),

    HELP_TEXT("run",
        "run - Run a program in user mode\n"
        "\n"
        "Usage:\n"
        "  run           List the built-in programs\n"
        "  run <name>    Start one\n"
        "\n"
        "Starts an ELF program built into the kernel image as a user-mode\n"
        "(EL0) task with its own address space, and returns to the prompt\n"
        "without waiting for it. What the program logs goes to the serial\n"
        "console. Programs take no arguments. ARM64 only: x86-64 has no\n"
        "user mode yet.\n"
        "\n"
        "Example:\n"
        "  run hello     Prints \"[ELFTEST] hello from EL0 ELF\" and exits\n"
    ),

    HELP_TEXT("component",
        "component - Component system management\n"
        "\n"
        "Usage:\n"
        "  component list                           List registered components\n"
        "  component builtins                       List built-in components available to run\n"
        "  component run <name>                     Run a built-in component\n"
        "  component swap <old> <new>               Hot-swap: replace old with new\n"
        "  component send <message>                 Send to the echo demo service\n"
        "  component register <name> <ver> <type> [pri]\n"
        "                                           Register a new component\n"
        "  component unregister <idx>               Unregister by index\n"
        "  component status <name|idx>              Show component details\n"
        "\n"
        "Types: service, driver, application\n"
        "Priorities: idle, low, normal, high, critical\n"
        "\n"
        "Examples:\n"
        "  component builtins\n"
        "  component run counter\n"
        "  component swap counter counter_v2\n"
        "  component register my-svc 1.0.0 service high\n"
        "  component status 0\n"
    ),

    HELP_TEXT("uptime",
        "uptime - Show system uptime\n"
        "\n"
        "Usage:\n"
        "  uptime\n"
        "\n"
        "Displays time since boot in seconds and milliseconds.\n"
    ),

    HELP_TEXT("vmm",
        "vmm - Show virtual memory info\n"
        "\n"
        "Usage:\n"
        "  vmm\n"
        "\n"
        "Displays VMM page table information and memory mappings.\n"
    ),

    HELP_TEXT("ipc",
        "ipc - Show IPC statistics\n"
        "\n"
        "Usage:\n"
        "  ipc\n"
        "\n"
        "Displays message queue and shared buffer statistics.\n"
    ),

    HELP_TEXT("infer",
        "infer - Inference engine admin (dynamic batching)\n"
        "\n"
        "Usage:\n"
        "  infer batch on                        Enable batched dispatch\n"
        "  infer batch off                       Disable (default)\n"
        "  infer batch config <size> <us>        Set batch threshold + flush timeout\n"
        "  infer batch status                    Show batching state + counters\n"
        "\n"
        "Default at boot is OFF. With batching ON, concurrent inference\n"
        "requests are collected into a batch of up to <size> (default 8)\n"
        "and dispatched together via a single engine call once the queue\n"
        "fills or <us> microseconds (default 5000) elapse since the first\n"
        "request landed. Requests carrying a tight `TaskDeadline` bypass\n"
        "the queue and dispatch as singletons. SLM-OS is an exploratory\n"
        "OS — batching is a runtime-toggleable mode, not a default.\n"
        "\n"
        "See `bench infer-stress N [iters]` for the concurrent workload\n"
        "that exercises the feature.\n"
    ),

    HELP_TEXT("model",
        "model - Model registry and inference control\n"
        "\n"
        "Usage:\n"
        "  model                              Show pools + loaded-model summary\n"
        "  model load <path|mnist>            Load a model from VFS or built-in MNIST\n"
        "  model list                         List loaded models\n"
        "  model info <name|idx>              Detailed info for one model\n"
        "  model unload <name|idx>            Free a model slot\n"
        "  model pin <name|idx>               Lock against LRU eviction\n"
        "  model unpin <name|idx>             Allow LRU eviction\n"
        "  model preload                      Run /mnt/files/preload.conf\n"
        "  model preload-status               Show preload progress\n"
        "  model infer <name|idx>             Inference with zero input (validation only)\n"
        "  model infer-file <name|idx> <path> Inference with fp32 input from VFS\n"
        "  model use-gpu <name|idx> <on|off>  Per-model GPU-dispatch toggle\n"
        "  model bench <name|idx> [iters]     Inference latency benchmark\n"
        "  model stats                        Inference rate / latency stats\n"
        "  model pools                        Weight + workspace pool status\n"
        "  model gpu                          Per-model GPU status (on Jetson)\n"
        "  model engines                      Loaded model engines (mnist, raw, etc.)\n"
        "\n"
        "GPU dispatch decision: `model infer-file` routes through the GPU\n"
        "fastpath when the master `gpu use inference` flag AND the per-model\n"
        "`model use-gpu` flag are BOTH on AND the GPU channel with the MNIST\n"
        "pipeline is up (Jetson: the GA10B cold bring-up at boot). Otherwise\n"
        "CPU NEON path. See\n"
        "`gpu use status` for the master flag, `model info` for per-model.\n"
    ),

    HELP_TEXT("dtb",
        "dtb - Show device tree data and platform constants\n"
        "\n"
        "Usage:\n"
        "  dtb\n"
        "\n"
        "Shows what was read from the device tree (memory reservations,\n"
        "boot arguments, seed lengths, bootloader version) and, apart from\n"
        "it, the RAM, UART, GIC, CPU and timer values compiled in from\n"
        "platform.h. On x86-64, which has no device tree, it names the\n"
        "source of the RAM end and the CPU count.\n"
    ),

    HELP_TEXT("dtb-dump",
        "dtb-dump - Dump the firmware-passed DTB as hex\n"
        "\n"
        "Usage:\n"
        "  dtb-dump\n"
        "\n"
        "Prints the runtime DTB (post firmware fix-ups) as a single hex\n"
        "stream between 'DTB-START' and 'DTB-END' markers. Used to diff\n"
        "what the firmware patches into the DTB at handoff vs the on-disk\n"
        ".dtb file.\n"
        "\n"
        "Recovery on the host:\n"
        "  awk '/^DTB-START/{f=1;next} /^DTB-END/{f=0} f' capture.txt \\\n"
        "      | tr -d ' \\r\\n' | xxd -r -p > runtime.dtb\n"
        "  dtc -I dtb -O dts runtime.dtb\n"
        "\n"
        "Originally added during the issue #414 EMMC2 investigation\n"
        "to confirm whether firmware was tagging the DTB differently\n"
        "for Linux vs non-Linux kernel handoff. Kept in tree because\n"
        "DTB triage on Pi/Jetson recurs.\n"
    ),

    HELP_TEXT("clear",
        "clear - Clear the screen\n"
        "\n"
        "Usage:\n"
        "  clear\n"
        "\n"
        "Sends ANSI escape sequence to clear terminal.\n"
    ),

    HELP_TEXT("reboot",
        "reboot - Save /mnt/files and restart the system\n"
        "\n"
        "Usage:\n"
        "  reboot [force]\n"
        "\n"
        "Does what sync does, then resets. If something cannot be saved, it\n"
        "says so and does not reset.\n"
        "\n"
        "force skips the saving and waits for nothing, for a system where\n"
        "that hangs. Unsaved data is lost. A file closed without error is saved.\n"
    ),

    HELP_TEXT("shutdown",
        "shutdown - Save /mnt/files and power off\n"
        "\n"
        "Usage:\n"
        "  shutdown [force]\n"
        "\n"
        "Does what sync does, unmounts /mnt/files and powers off. If something\n"
        "cannot be saved, it says so and stays up.\n"
        "\n"
        "force skips the saving and waits for nothing, for a system where\n"
        "that hangs. Unsaved data is lost. A file closed without error is saved.\n"
        "\n"
        "Jetson: to start again, cut the power, wait at least 45 s, then power\n"
        "on. Never use a quick power cycle after a shutdown.\n"
        "x86-64: only the calling CPU halts; the machine stays on.\n"
    ),

    HELP_TEXT("sync",
        "sync - Write /mnt/files out to the SD card\n"
        "\n"
        "Usage:\n"
        "  sync\n"
        "\n"
        "Saves files that are still open for writing too, and waits for the\n"
        "card. Returns an error if anything could not be saved. A closed file\n"
        "is already saved. Where /mnt/files is a RAM disk, it says so.\n"
    ),

    HELP_TEXT("elftest",
        "elftest - Test the ELF header check\n"
        "\n"
        "Usage:\n"
        "  elftest\n"
        "\n"
        "Feeds the ELF header check a bad, a truncated, a wrong-architecture\n"
        "and a valid header. Loads and runs nothing: `run hello` does.\n"
    ),

    HELP_TEXT("net",
        "net - Network control\n"
        "\n"
        "Usage:\n"
        "  net init      Initialize network subsystem\n"
        "  net status    Show network status\n"
        "  net linklog [n] [eth0|usb0]\n"
        "                Last n carrier changes, oldest first, as\n"
        "                \"[  123.456789] eth0: link down\" (boot clock)\n"
        "  net sessdiag  One line of shell session resource counters:\n"
        "                session pool, task slots, TCP shell contexts,\n"
        "                sshd slots, lwIP PCBs/segments/pbufs, heap (#1392)\n"
        "\n"
        "The network must be initialized before using ping, ifconfig,\n"
        "or netstat commands.\n"
        "\n"
        "Example:\n"
        "  net init\n"
        "  Initializing network...\n"
        "  Network initialized successfully\n"
    ),

    HELP_TEXT("ping",
        "ping - Send ICMP echo request\n"
        "\n"
        "Usage:\n"
        "  ping <ip_address> [count]\n"
        "\n"
        "Sends ICMP echo requests to the specified IP address.\n"
        "Default count is 4 packets.\n"
        "\n"
        "Examples:\n"
        "  ping 10.0.2.2           Ping QEMU gateway (4 packets)\n"
        "  ping 10.0.2.2 10        Send 10 ping packets\n"
        "\n"
        "Note: Requires 'net init' first.\n"
    ),

    HELP_TEXT("ifconfig",
        "ifconfig - Network interface configuration\n"
        "\n"
        "Usage:\n"
        "  ifconfig [<if>]                          Show every interface, or one\n"
        "  ifconfig [<if>] dhcp                     Enable DHCP\n"
        "  ifconfig [<if>] <ip> <netmask> <gateway> Set static IP\n"
        "  ifconfig <if> down|up                    Take out of / back into use\n"
        "\n"
        "Interfaces: eth0 = wired NIC (Jetson RJ45, Pi 5, virtio-net),\n"
        "usb0 = USB CDC-ECM adapter. Without <if>, dhcp/static act on the\n"
        "default-route interface. DEFAULT marks the default route.\n"
        "\n"
        "Examples:\n"
        "  ifconfig\n"
        "  eth0: flags=UP,DHCP(bound),DEFAULT\n"
        "       ether 52:54:00:12:34:56\n"
        "       inet 10.0.2.15  netmask 255.255.255.0\n"
        "       gateway 10.0.2.2\n"
        "\n"
        "  ifconfig usb0 192.168.1.100 255.255.255.0 192.168.1.1\n"
        "  IP set to 192.168.1.100 on usb0\n"
    ),

    HELP_TEXT("iperf3",
        "iperf3 - iperf3-compatible server\n"
        "\n"
        "Usage:\n"
        "  iperf3 -s [-p <port>]    Start the server (default port 5201)\n"
        "\n"
        "A stock iperf3 client drives it as it drives `iperf3 -s`:\n"
        "  iperf3 -c <dut> -t 60 -O 2 -J [-R] [-u -b 950M]\n"
        "TCP -P 1..4, UDP -P 1; --bidir is refused. One test at a time.\n"
        "Stop or inspect it with `iperf3d stop|status`.\n"
    ),

    HELP_TEXT("iperf3d",
        "iperf3d - iperf3 server control\n"
        "\n"
        "Usage:\n"
        "  iperf3d start [<port>]   Listen on TCP+UDP <port> (5201)\n"
        "  iperf3d stop             Abort any test and stop listening\n"
        "  iperf3d status           Listener state and the last test\n"
    ),

    HELP_TEXT("bulk",
        "bulk - Raw-TCP bulk transfer (1 GiB benchmark axis)\n"
        "\n"
        "Usage:\n"
        "  bulk listen [<MiB>] [<port>]  Store up to <MiB> received on TCP\n"
        "                                5002 in RAM; reply \"<sha256> <bytes>\"\n"
        "  bulk send <ip> [<port>]       Send the stored bytes to <ip>:5003\n"
        "  bulk status                   Sizes, times, Mbit/s, sha256\n"
        "  bulk stop                     Close the listener, abort transfers\n"
        "  bulk free                     Also release the store\n"
        "\n"
        "Server side: docs/evidence/nic-25/tools/bulk_xfer.py send|recv.\n"
        "Default store: 1024 MiB on Jetson, 64 MiB elsewhere.\n"
    ),

    HELP_TEXT("netstat",
        "netstat - Show network statistics\n"
        "\n"
        "Usage:\n"
        "  netstat\n"
        "\n"
        "Displays network interface statistics:\n"
        "  - RX/TX packet counts\n"
        "  - RX/TX byte counts\n"
        "  - Error and dropped packet counts\n"
        "\n"
        "Example:\n"
        "  netstat\n"
        "  Network Statistics:\n"
        "    RX packets: 42  bytes: 6048\n"
        "    TX packets: 38  bytes: 3192\n"
        "    RX errors:  0  dropped: 0\n"
        "    TX errors:  0\n"
    ),

    HELP_TEXT("http",
        "http - Minimal HTTP client\n"
        "\n"
        "Usage:\n"
        "  http get <url> <dest> [sha256]\n"
        "\n"
        "Downloads one file over plain HTTP into a mounted filesystem path.\n"
        "Only http:// URLs are supported in this first cut. When a SHA-256\n"
        "hex digest is provided, the download is rejected unless it matches.\n"
        "Requests are HTTP/1.0, and a chunked reply is refused. If the server\n"
        "gives no length, only the SHA-256 shows that the file is complete.\n"
        "\n"
        "Examples:\n"
        "  http get http://10.0.2.2:8080/blob.bin /mnt/files/blob.bin\n"
        "  http get http://example.com/policies/a.blob /mnt/files/a.blob\n"
        "  http get http://10.0.2.2:8080/blob.bin /mnt/files/blob.bin \\\n"
        "    0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\n"
        "\n"
        "Note: Requires 'net init' first.\n"
    ),

    HELP_TEXT("lua",
        "lua - Lua scripting environment\n"
        "\n"
        "Usage:\n"
        "  lua              Enter interactive REPL\n"
        "  lua -e \"code\"    Execute Lua code directly\n"
        "  lua <file>       Run script from filesystem\n"
        "\n"
        "REPL Commands:\n"
        "  exit             Exit the REPL\n"
        "  Ctrl+D           Exit the REPL\n"
        "  Ctrl+C           Cancel current line\n"
        "\n"
        "SLM-OS Bindings (slm module):\n"
        "\n"
        "  System:\n"
        "  slm.print(...)              Print to console\n"
        "  slm.uptime()                Uptime in milliseconds\n"
        "  slm.mem_stats()             {total_kb, free_kb, used_kb}\n"
        "  slm.tasks()                 [{id, name, state, cpu, priority}]\n"
        "  slm.sleep(ms)               Sleep for milliseconds\n"
        "  slm.yield()                 Yield CPU to scheduler\n"
        "  slm.version()               SLM-OS version string\n"
        "  slm.cpu_count()             Number of CPUs\n"
        "  slm.cpu_id()                Current CPU ID\n"
        "\n"
        "  Components:\n"
        "  slm.component_count()       Number of components\n"
        "  slm.component_list()        [{name, version, type, state, ...}]\n"
        "  slm.component_find(name)    Find by name\n"
        "  slm.component_run(name)     Admin only: run built-in component\n"
        "  slm.component_hot_swap(o,n) Admin only: replace component, keep subscriptions\n"
        "  slm.component_hot_swap_stateful(o,n) Admin only: replace + transfer state\n"
        "\n"
        "  CPU / Memory / IPC:\n"
        "  slm.cpu_info()              Per-CPU state\n"
        "  slm.vmm_stats()             {l1_tables, l2_tables, blocks_mapped, ...} (ARM64)\n"
        "  slm.ipc_stats()             {queue_count, buffer_count, msgs_sent, recv}\n"
        "\n"
        "  Model Memory + Inference:\n"
        "  slm.model_stats()           {weights={...}, workspace={...}}\n"
        "  slm.model_load_mnist()      Admin only: load built-in MNIST model\n"
        "  slm.model_list()            [{index, name, format, params, ...}]\n"
        "  slm.model_info(index)       Detailed info (or nil)\n"
        "  slm.model_find(name)        Find model by name, returns index or -1\n"
        "  slm.model_infer(index)      Admin for now: run inference\n"
        "  slm.model_bench(idx, iters) Admin only: inference benchmark\n"
        "  slm.model_load(path[, n])   Admin only: load ONNX from VFS\n"
        "  slm.infer_stats()           {total, min_ns, max_ns, last_ns, errors}\n"
        "  slm.gpu_status()            GPU status table\n"
        "\n"
        "  Message Routing:\n"
        "  slm.msg_publish(topic, data) Publish to topic, returns subscriber count\n"
        "  slm.msg_publish_priority(t, d, prio) Publish with priority 0-255\n"
        "  slm.msg_subscribe(topic, fn) Register Lua callback; returns handle or nil\n"
        "  slm.msg_unsubscribe(handle)  Remove subscription, returns bool\n"
        "  slm.msg_drain()              Dispatch pending callbacks (auto on yield)\n"
        "\n"
        "  Scheduler:\n"
        "  slm.sched_policy()          Current policy name (e.g., 'heuristic')\n"
        "  slm.sched_stats()           {task_count, ready_count, ctx_switches, ...}\n"
        "  slm.sched_set_policy(name)  Admin only: switch policy at runtime\n"
        "  slm.sched_policy_list()     [{name, active}] for all registered policies\n"
        "  slm.ai_sched_stats()        {decisions, fallbacks, ...} or nil\n"
        "  slm.ai_sched_decision(id)   Last AI decision or nil\n"
        "  slm.task_migrate(id, cpu)   Admin only: move a non-running task\n"
        "  slm.task_create(name, fn)   Admin only: spawn Lua task from bytecode\n"
        "  slm.task_kill(id)           Admin only: terminate task\n"
        "  slm.task_set_priority(id,p) Admin only: change priority 0..7\n"
        "  slm.task_pin(id, cpu)       Admin only: pin task (cpu<0 clears)\n"
        "\n"
        "  Eviction (disabled only with DISABLE_EVICTION=ON):\n"
        "  slm.eviction_policy()       Current policy name or nil\n"
        "  slm.eviction_set_policy(name) Admin only: switch policy\n"
        "  slm.eviction_stats()        Detailed stats table or nil\n"
        "  slm.eviction_model_status(kind)   Admin only: blob state\n"
        "  slm.eviction_model_load(k,p)      Admin only: stage blob\n"
        "  slm.eviction_model_activate(kind) Admin only: activate blob\n"
        "  slm.eviction_model_rollback(kind) Admin only: roll back blob\n"
        "  slm.eviction_model_clear(kind)    Admin only: clear blob slots\n"
        "\n"
        "  Shell:\n"
        "  slm.read_line()             Read one line from UART (blocks)\n"
        "  slm.shell_exec(cmd)         Admin only: run a shell command\n"
        "\n"
        "Examples:\n"
        "  lua-admin /mnt/files/demo.lua  Run the industrial IoT demo\n"
        "  lua\n"
        "  >>> slm.print(slm.version())\n"
        "  >>> slm.msg_publish('/sensors/data', '75')\n"
        "  >>> exit\n"
        "\n"
        "  lua -e \"print(slm.sched_policy())\"\n"
    ),

    /* ====================================================================
     * Entries below are kept alphabetized. The
     * test_every_command_has_help_entry regression test in
     * kernel/tests/test_shell.c walks the live builtin_commands[] +
     * external_commands[] tables and fails if any registered command
     * lacks an entry here, so this list is mechanically synchronised
     * with what `help` enumerates.
     * ==================================================================== */

    HELP_TEXT("admin",
        "admin - Seven-page operator TUI for live observability\n"
        "\n"
        "Usage:\n"
        "  admin\n"
        "\n"
        "Launches a 1 Hz read-only dashboard backed by /mnt/files/admin.lua\n"
        "(embedded in the kernel image and written at boot). Pages 1-7 walk\n"
        "Overview, Tasks, Sched, Eviction, Models, Telemetry, REPL. Press a\n"
        "digit 1-7 to switch pages, 'r' to force a repaint, 'q' or Ctrl-C\n"
        "to exit.\n"
        "\n"
        "Uses the safe `slm.*` bindings only. For control-plane mutation\n"
        "(policy swap, gpu_use_set, model_launch) drop into `lua-admin`.\n"
    ),

    HELP_TEXT("ktest",
        "ktest - Run named boot tests again (boot-test kernels only)\n"
        "\n"
        "Usage:\n"
        "  ktest <test[,test...]> [repeat]\n"
        "\n"
        "Runs only the named RUN_TEST functions (exact names), repeat\n"
        "passes (default 1), one [ITER k/N] line per run with its time,\n"
        "then a per-test summary. See docs/testing.md.\n"
        "\n"
        "Examples:\n"
        "  ktest test_preempt_flag_follows_migrated_task 200\n"
    ),

    HELP_TEXT("bench",
        "bench - Performance benchmarks\n"
        "\n"
        "Usage:\n"
        "  bench <subcommand> [args...]\n"
        "\n"
        "Subcommands:\n"
        "  context [cpu] [n]\n"
        "                 Task-to-task switch: two TASK_PRIORITY_HIGH tasks\n"
        "                 pinned to one CPU (default 1; 0 on one CPU) take\n"
        "                 turns; each\n"
        "                 stamps the time and yields, the other times its\n"
        "                 return from yield(). n switches (default 1000).\n"
        "                 Prints the switch_to counts it saw (#1394)\n"
        "  irq [cpu] [n]  Timer tick lateness: deadline (CNTPCT - CVAL on\n"
        "                 ARM64, LAPIC count on x86-64) to timer handler\n"
        "                 entry, n ticks (default 200) on cpu (default 0)\n"
        "  ipc [same|cross] [n]\n"
        "                 Two-task round trip: A sends 8 bytes on a queue,\n"
        "                 B (waiting in msg_recv) replies on a second queue,\n"
        "                 A receives; timed in A. same: A, B on CPU 1;\n"
        "                 cross: CPU 1 and 2 (1 and 0 on two CPUs); on ARM64\n"
        "                 waking an idle CPU waits for its next tick\n"
        "                 (#1396). n round trips (default 100)\n"
        "  eviction       Eviction-policy fault-rate comparison (#117)\n"
        "  eviction-decide [--cands N] [--iters N] [--policy p] [--file f]\n"
        "                 Per-decision eviction latency (p50/p99) per policy\n"
        "                 and the cost of filling one 2 MB block (RAM copy;\n"
        "                 --file: a 2 MB read from that file)\n"
        "  deadline       Deadline-accuracy benchmark\n"
        "  isolate        Core-isolation benchmark\n"
        "  shared [bytes] [passes]\n"
        "                 Shared-buffer write then read of every byte\n"
        "                 (64-bit accesses), MiB/s; default 4096 x 1000\n"
        "                 (L1-resident: not DRAM bandwidth)\n"
        "  smp            Cross-CPU dispatch test (one task per CPU)\n"
        "  stealing [N]   Work-stealing burst: N tasks (default 16) to CPU 1\n"
        "  stealing --sustain [ms] [--depth D] [--work W]\n"
        "                 Keep D tasks (default 16) queued on CPU 1 for ms\n"
        "                 (default 2500); each task runs W (default 8) burst\n"
        "                 work units. Both print one c2t line per CPU with\n"
        "                 the reason every failed steal attempt failed;\n"
        "                 --sustain also prints idle wakes per CPU\n"
        "  stealing --sustain [ms] --assert-shares\n"
        "                 Also fail (ASSERT-SHARES: FAIL, nonzero status)\n"
        "                 if any thief's share is below half the best\n"
        "                 thief's (CPU 1 is the owner) or the run timed out\n"
        "  idle-wakes [ms]\n"
        "                 Idle-task wakes and timer ticks per CPU per\n"
        "                 second at rest over ms (default 5000)\n"
        "  matmul [N]     NEON FP32 matmul (default 20 iters)\n"
        "  conv           NEON FP32 conv2d\n"
        "  quant          int8 quantization throughput\n"
        "  gpu            GPU offload latency (where available)\n"
        "  stats          Scheduler statistics dump\n"
        "  all            Run every benchmark above\n"
        "\n"
        "Examples:\n"
        "  bench context\n"
        "  bench matmul 100\n"
        "  bench all\n"
    ),

    HELP_TEXT("bpmp",
        "bpmp - BPMP IPC smoke test (Jetson Orin Nano only)\n"
        "\n"
        "Usage:\n"
        "  bpmp\n"
        "\n"
        "Sends an MRQ_PING to the BPMP via HSP doorbell + IVC ring buffers,\n"
        "then queries a known clock id and prints the result. Verifies the\n"
        "BPMP path is alive — required for downstream features (camera\n"
        "clocks, PCIe-C8 bring-up, USB networking, GPU cold bring-up).\n"
    ),

    HELP_TEXT("diag",
        "diag - Pi 5 IRQ-delivery diagnostics (PI5_IRQ_DIAG build only)\n"
        "\n"
        "Usage:\n"
        "  diag <el2|vec|fiq|all>\n"
        "\n"
        "Probes which path can deliver hardware timer IRQs to NS EL1/EL2\n"
        "on Pi 5. See `docs/archive/investigations/pi5-preemption-resolution.md` for the\n"
        "interpretation of each subprobe. The `fiq` mode writes\n"
        "ICC_IGRPEN0 — do NOT run on Jetson, it crashes the EL3 handler.\n"
    ),

    HELP_TEXT("eviction",
        "eviction - AI page-eviction policy and statistics\n"
        "\n"
        "Usage:\n"
        "  eviction                                 Show summary + per-pool policy\n"
        "  eviction policy                          List policies + per-pool config\n"
        "  eviction policy <name>                   Set both pools to <name>\n"
        "  eviction policy weight <name>            Set weight pool only (#120)\n"
        "  eviction policy workspace <name>         Set workspace pool only (#120)\n"
        "  eviction stats                           Decisions, fallbacks, latency\n"
        "  eviction trajectory [N]                  Last N CACHEUS weight snapshots\n"
        "  eviction features                        Feature-name introspection\n"
        "  eviction model status                    Runtime blob status (per kind)\n"
        "  eviction model load <kind> <path>        Stage a runtime blob from VFS\n"
        "  eviction model activate <kind>           Activate the staged blob\n"
        "  eviction model rollback <kind>           Roll back to the previous payload\n"
        "  eviction model clear <kind>              Clear staged + active for a kind\n"
        "  eviction model autoload status           Show autoload config (per kind)\n"
        "  eviction model autoload set <kind> <path>\n"
        "                                           Set a kind's autoload path\n"
        "  eviction model autoload clear <kind>     Clear autoload for a kind\n"
        "\n"
        "Policies include LRU, LFU, FirstCandidate, SlmHeuristic, XGBoost,\n"
        "MLP, and CACHEUS (ensemble). Build with DISABLE_EVICTION=ON to\n"
        "compile the framework out entirely.\n"
    ),

    HELP_TEXT("gpu",
        "gpu - GPU information and control\n"
        "\n"
        "Usage:\n"
        "  gpu                              Show GPU driver / aperture status\n"
        "  gpu read <hex-offset>            Dump a 32-bit BAR0 word (Jetson)\n"
        "  gpu qmd-selftest                 Byte-compare the QMD encoder\n"
        "                                   against a host-built reference\n"
        "                                   (Jetson — issue #558 Phase 4)\n"
        "  gpu use status                   Tabular view of all consumer toggles\n"
        "  gpu use sched <on|off>           Scheduler-policy GPU dispatch (ai_mlp on Jetson)\n"
        "  gpu use eviction <on|off>        Eviction-policy GPU dispatch (mlp on Jetson)\n"
        "  gpu use inference <on|off>       Master GPU inference dispatch toggle\n"
        "\n"
        "The `gpu use` family flips per-consumer flags read by the engine\n"
        "before attempting GPU dispatch. `inference` is wired through the\n"
        "MNIST GA10B fastpath (Jetson, on the cold GPU channel). `sched`\n"
        "dispatches through `ai_mlp` on Jetson (PR-3 of gpu-policy-models.md;\n"
        "built-in model only, so an active runtime mlp blob stays on the CPU),\n"
        "`eviction` dispatches through `mlp` on Jetson (PR-6; also needs\n"
        "`inference` on as the master toggle, plus EVICTION_MODELS=ON and no\n"
        "runtime mlp blob) — each routes to GPU when the active policy\n"
        "declares `has_gpu_backend = true` and the cold bring-up built the\n"
        "matching pipeline on the GPU channel (`nvgpu cold check` tests\n"
        "both), else falls back to CPU.\n"
        "With no GPU-backed policy active, the flip is accepted with a\n"
        "`note: scaffold only…` warning. `eviction stats` reports eviction\n"
        "GPU attempts / ok / fallback. See docs/design/gpu-policy-models.md.\n"
        "\n"
        "Usage on x86-64 (richer external command, registered via\n"
        "nvidia_gpu_register_shell_commands):\n"
        "  gpu init       Initialise the NVIDIA GSP path\n"
        "  gpu vram       Print VRAM region + WPR boundaries\n"
        "  gpu regs       Dump key bringup registers\n"
        "  gpu sec2       SEC2 / Booter-Load probe\n"
    ),

    HELP_TEXT("hailo",
        "hailo - Hailo NPU control\n"
        "\n"
        "Usage:\n"
        "  hailo                          Status\n"
        "  hailo probe                    Drive PCIe probe + bring-up\n"
        "  hailo boot                     Boot the firmware\n"
        "  hailo load <path>              Load a .hef into the inference engine\n"
        "  hailo fw [log|loghex]          Firmware control / log readback\n"
        "  hailo bist                     Run the on-chip ECC BIST\n"
        "  hailo peek <hex-off>           Read a 32-bit BAR0 register\n"
        "  hailo poke <hex-off> <hex-val> Write a 32-bit BAR0 register\n"
        "  hailo cfgstream <in|out> <ch>  Configure a context-switch stream\n"
        "  hailo cfgdump                  Dump captured CS wire bytes\n"
        "  hailo ctxsmoke [min|out|in|full] CS-translator smoke test\n"
        "\n"
        "Most subcommands mutate driver state. Available on Pi 5 + Jetson\n"
        "when the Hailo NPU is wired up; PCIe enumeration is required\n"
        "before `boot` / `load`.\n"
    ),

    HELP_TEXT("hspdiag",
        "hspdiag - HSP dimensioning + BPMP doorbell probe (Jetson only)\n"
        "\n"
        "Usage:\n"
        "  hspdiag\n"
        "\n"
        "Reads HSP_DIMENSIONING from the top-level HSP block to confirm\n"
        "shared-mailbox / doorbell / shared-semaphore counts, then\n"
        "exercises the BPMP_DOORBELL the BPMP IVC stack uses. Useful\n"
        "when investigating BPMP IPC failure modes.\n"
    ),

    HELP_TEXT("imx219",
        "imx219 - Read IMX219 sensor CHIP_ID via cam_i2c (Jetson only)\n"
        "\n"
        "Usage:\n"
        "  imx219\n"
        "\n"
        "Hardware Task 1 verification gate of the camera plan: drives the\n"
        "Tegra234 HSI2C controller against the IMX219 sensor at slave 0x10\n"
        "and reads CHIP_ID (registers 0x0000 high + 0x0001 low). Combined\n"
        "value should be 0x0219.\n"
        "\n"
        "Prerequisites:\n"
        "  1. IMX219 module attached to connector A (J17).\n"
        "  2. cam_i2c powered: the boot-time cold run clocks and resets\n"
        "     it through BPMP (`camstate` shows the I2C3 clock).\n"
        "  3. Sensor powered on (XCLK + reset GPIO programmed by the\n"
        "     sensor driver itself; no Linux DT overlay is involved).\n"
        "\n"
        "A NACK or RX-empty result with init=OK is the expected diagnostic\n"
        "for `sensor in reset / clock-gated`; not an HSI2C bug. See\n"
        "`docs/jetson-camera-imx219-plan.md`.\n"
    ),

    HELP_TEXT("kernel",
        "kernel - Manage staged / active boot kernel image (Pi 5 tryboot)\n"
        "\n"
        "Usage:\n"
        "  kernel status                    Show staged / active / previous state\n"
        "  kernel stage <vfs-path>          Copy a VFS file into the SD boot\n"
        "                                   partition as `tryboot.img` and\n"
        "                                   compute its SHA-256 sidecar.\n"
        "  kernel activate [force]          Save /mnt/files, set the Pi 5 tryboot\n"
        "                                   flag and reboot. Refused if the save\n"
        "                                   fails, or if the card has no\n"
        "                                   tryboot.txt that boots tryboot.img\n"
        "                                   (see deploy/pi5/tryboot.txt) or the\n"
        "                                   image is incomplete. force skips the\n"
        "                                   save, not the checks, and still\n"
        "                                   waits for other sessions' commands\n"
        "  kernel promote                   Make `tryboot.img` the new\n"
        "                                   `kernel_2712.img`; refused unless\n"
        "                                   it matches its SHA-256 sidecar\n"
        "  kernel rollback                  Delete `tryboot.img`, clear flag\n"
        "\n"
        "Admin-gated. Drives the dynamic kernel-replace state machine\n"
        "(empty -> staged -> armed -> promoted | rolled_back). The running\n"
        "kernel's identity is reported via the SLMOS_VERSION /\n"
        "SLMOS_BUILD_STAMP / SLMOS_BUILD_SHA triple from build_info.h —\n"
        "see also `cat /sys/version`. Pi 5 only today.\n"
    ),

    HELP_TEXT("lua-admin",
        "lua-admin - Lua REPL with admin/global-control bindings\n"
        "\n"
        "Usage:\n"
        "  lua-admin              Enter admin REPL\n"
        "  lua-admin -e \"code\"    Execute Lua code (admin surface)\n"
        "  lua-admin <file>       Run script with admin surface\n"
        "\n"
        "Identical to `lua` (see `help lua` for the full slm.* binding\n"
        "list) except the slm table also exposes mutating bindings:\n"
        "scheduler policy swap, component hot-swap, model load/unload,\n"
        "task lifecycle, telnetd start/stop, runtime blob activate, etc.\n"
        "Use this REPL when you need to mutate global state; otherwise\n"
        "prefer plain `lua` for safe observability.\n"
    ),

    HELP_TEXT("macbdiag",
        "macbdiag - MACB IRQ delivery diagnostic (Pi 5 + networking only)\n"
        "\n"
        "Usage:\n"
        "  macbdiag\n"
        "\n"
        "Probes whether the BCM2712 GENET MAC IRQ reaches the GIC at NS\n"
        "EL1, then dumps RX/TX counters. Companion to the broader timer\n"
        "IRQ work; Pi 5 cooperative-preemption issue (#99) made hardware\n"
        "IRQ delivery a recurring blocker.\n"
    ),

    HELP_TEXT("msg",
        "msg - Message router commands\n"
        "\n"
        "Usage:\n"
        "  msg                              Show usage (no subcommand)\n"
        "  msg list                         List topics and subscribers\n"
        "  msg send <topic> <data...>       Publish message to topic\n"
        "  msg subscribe <topic> <idx>      Subscribe component <idx> to topic\n"
        "\n"
        "Wildcard subscriptions: a topic ending in `/*` matches every\n"
        "topic with that prefix. The Lua surface (`slm.msg_*`) exposes\n"
        "the same router with per-session callbacks.\n"
        "\n"
        "Examples:\n"
        "  msg list\n"
        "  msg send /sensors/temp 75\n"
        "  msg subscribe /sensors/* 2\n"
    ),

    HELP_TEXT("nvgpu",
        "nvgpu - Jetson nvgpu bring-up (Jetson Orin Nano only)\n"
        "\n"
        "Usage:\n"
        "  nvgpu cold [step]  Bring GA10B up from cold (#1088); runs every\n"
        "                   step up to `step`, resuming after the last one\n"
        "                   done. Runs automatically at boot.\n"
        "  nvgpu cold check Run the sched MLP and eviction Q-net GPU\n"
        "                   pipelines on the synthetic inputs and compare\n"
        "                   with the CPU reference (#1092).\n"
        "  nvgpu cold cg [on|off]  GPU clock gating (#1543): state and\n"
        "                   register read-back; on at boot, off for a\n"
        "                   power comparison.\n"
        "  nvgpu oplib cold Operator library state on the cold channel.\n"
        "  nvgpu oplib wpool <MB>  Size the cold channel's weights pool\n"
        "                   (run before `slm load`; none at boot).\n"
        "  nvgpu oplib vmrace [<rounds> [cpu] | stop]  Test only (#1173):\n"
        "                   race the weights-pool VM writes against\n"
        "                   `slm launch --gpu on`; no argument prints the\n"
        "                   counts and the VM lock's contention.\n"
        "  nvgpu oplib vmhold [<ms> [cpu]]  Test only (#1159): hold the\n"
        "                   GPU VM lock for <ms> (1000..60000) on a task, so\n"
        "                   a `slm close` meanwhile is deferred.\n"
        "  nvgpu wait       Pauses between polls of a GPU step since boot,\n"
        "                   and how long they lasted on average (#1543).\n"
        "  nvgpu prepare    Prepare GA10B GPU state (clocks, power)\n"
        "  nvgpu info       Print GPU revision / aperture status\n"
        "\n"
        "This command mutates GPU clock/power state via BPMP.\n"
    ),

    HELP_TEXT("pci",
        "pci - List PCI/PCIe devices (x86-64 only)\n"
        "\n"
        "Usage:\n"
        "  pci\n"
        "\n"
        "Walks the PCI configuration space and prints bus:device.function\n"
        "for every responding endpoint with vendor/device ids and the\n"
        "matched device-class string. Read-only.\n"
    ),

    HELP_TEXT("c8",
        "c8 - PCIe C8 (RTL8168 RJ45) cold bring-up, state, evidence (Jetson only)\n"
        "\n"
        "Usage:\n"
        "  c8 [status]       predicate, last bring-up, BPMP + supply state\n"
        "  c8 asfound        BPMP queries + vpcie3v3 GPIO only (safe when cold)\n"
        "  c8 up [novreg] [norefclk] [noenum] [noirq] [timeout=<ms>]\n"
        "                    power off if on, then cold bring-up without the\n"
        "                    listed steps\n"
        "  c8 off [supply]   power C8 down (vpcie3v3 too with `supply`)\n"
        "  c8 dump           APPL/DBI/iATU/config/DT-supply evidence sections\n"
        "\n"
        "C8 MMIO is touched only while SLM-OS has powered C8 (#25).\n"
    ),

    HELP_TEXT("pcietrain",
        "pcietrain - Tegra PCIe C8 host init + link train + EP probe (Jetson only)\n"
        "\n"
        "Usage:\n"
        "  pcietrain\n"
        "\n"
        "Drives the Tegra PCIe-C8 controller through host-mode init,\n"
        "LTSSM training, and an iATU window probe of the attached\n"
        "endpoint (typically the RTL8168 NIC). Used by #25 for the\n"
        "Jetson networking path.\n"
        "\n"
        "Refused without BPMP (-22) and when not booted through UEFI\n"
        "(-21); returns -23 when host init fails and -24 when the link\n"
        "does not reach L0.\n"
    ),

    HELP_TEXT("peek",
        "peek - Read physical memory\n"
        "\n"
        "Usage:\n"
        "  peek <phys-hex> [count]\n"
        "\n"
        "Reads `count` 32-bit words (default 1) from physical address\n"
        "<phys-hex>. The address is mapped through the kernel identity\n"
        "map; reads to unmapped or CBB-firewalled regions can crash on\n"
        "Jetson — start with one-word probes when bring-up is uncertain.\n"
        "\n"
        "Examples:\n"
        "  peek 0x40000000          One word at start of RAM\n"
        "  peek 0x17000000 4        First 4 words of GPU BAR0 (Jetson)\n"
    ),

    HELP_TEXT("poke",
        "poke - Write a 32-bit word to physical memory\n"
        "\n"
        "Usage:\n"
        "  poke <phys-hex> <val-hex>\n"
        "\n"
        "Writes the 32-bit value at `<phys-hex>`. Use with care: the\n"
        "address is identity-mapped, so a wrong address can crash the\n"
        "kernel or mutate hardware state. Mutating: serialised against\n"
        "other shell sessions.\n"
        "\n"
        "Refuses the kernel's code and constants: they are read-only.\n"
        "\n"
        "Example:\n"
        "  poke 0x10000000 deadbeef\n"
    ),

    HELP_TEXT("rtl",
        "rtl - RJ45 Ethernet (RTL8168H on PCIe C8) state and statistics\n"
        "\n"
        "Usage:\n"
        "  rtl [status]   chip, PCI, MAC, link, rings, MSI-X, last reset\n"
        "  rtl stats      packet, error, interrupt and recovery counters\n"
        "  rtl counters   the chip's tally counters (ip -s -s link / ethtool -S)\n"
        "  rtl regs       BAR2 0x00-0xFC as NAME OFFSET VALUE lines\n"
        "  rtl phy        PHY registers 0-31 (page 0)\n"
        "  rtl mmd        EEE MMD registers 3.1, 3.20, 7.60, 7.61 and ERI 0x1E0\n"
        "  rtl eee        EEE state in `ethtool --show-eee` layout\n"
        "  rtl ethtool    link settings, ring sizes, offloads, Wake-on\n"
        "  rtl dump       all of the above between === rtl:* === markers\n"
        "  rtl reset      reset the chip (rings re-armed, link kept); on a\n"
        "                 chip the driver could not re-open, try again\n"
        "  rtl linkflap [<ms> [tx <n>]]\n"
        "                 power the PHY down for <ms> (default 2000),\n"
        "                 post <n> test frames while it is down, power\n"
        "                 up and time link, carrier and the first TX\n"
        "  rtl speed 1000|100|10|auto\n"
        "                 test only: restart autonegotiation advertising\n"
        "                 one mode (full duplex), or all modes (auto)\n"
        "\n"
        "Refused (one line, return code, no register read) while PCIe\n"
        "C8 is not powered (-20), when not booted through UEFI (-21)\n"
        "or while the endpoint is not usable (-39: link\n"
        "down, or not yet enumerated after a power-up or retrain).\n"
    ),

    HELP_TEXT("rtldiag",
        "rtldiag - RTL8168 PCIe probe diagnostic (Jetson + networking)\n"
        "\n"
        "Usage:\n"
        "  rtldiag\n"
        "\n"
        "Walks the post-LTSSM PCIe config space for the RTL8168 NIC,\n"
        "prints BAR programming, link width/speed, and reports whether\n"
        "the device is responsive to MMIO. Companion to `pcietrain`.\n"
        "\n"
        "Refused (one line, return code, no register read) while PCIe\n"
        "C8 is not powered (-20) or when not booted through UEFI\n"
        "(-21).\n"
    ),

    HELP_TEXT("sched",
        "sched - Scheduler control\n"
        "\n"
        "Usage:\n"
        "  sched                              Show current policy\n"
        "  sched policy                       List all registered policies\n"
        "  sched policy <name>                Switch active policy at runtime\n"
        "  sched stats                        Per-CPU statistics + utilisation\n"
        "  sched ai-prio [on|off]             AI policies' priority actions\n"
        "                                     (off = CPU placement only)\n"
        "  sched model status                 Runtime blob status (CONFIG_AI_SCHEDULER)\n"
        "  sched model load <kind> <path>     Stage a runtime blob from VFS\n"
        "  sched model activate <kind>        Activate a staged blob\n"
        "  sched model rollback <kind>        Roll back to the previous payload\n"
        "  sched model clear <kind>           Clear staged + active for a kind\n"
        "  sched model autoload status        Show autoload config (per kind)\n"
        "  sched model autoload set <kind> <path>\n"
        "                                     Set a kind's autoload path\n"
        "  sched model autoload clear <kind>  Clear autoload for a kind\n"
        "\n"
        "The `ai-prio` and `model` subcommands are only present when the kernel is\n"
        "built with `CONFIG_AI_SCHEDULER` (i.e. `make kernel AI_SCHED=ON`).\n"
        "\n"
        "Examples:\n"
        "  sched policy                       List\n"
        "  sched policy heuristic             Switch\n"
        "  sched stats\n"
    ),

    HELP_TEXT("sleep",
        "sleep - Sleep for N milliseconds\n"
        "\n"
        "Usage:\n"
        "  sleep <ms>\n"
        "\n"
        "Suspends the shell task for the requested number of milliseconds\n"
        "via the cooperative-tick path. Reports the actually-elapsed time\n"
        "alongside the request — under heavy contention or coarse tick\n"
        "granularity the actual sleep can overshoot the request.\n"
        "\n"
        "Example:\n"
        "  sleep 250        Sleep 250 ms\n"
    ),

    HELP_TEXT("slm",
        "slm - Small language model control (Phase SLM, M7)\n"
        "\n"
        "Usage:\n"
        "  slm <verb> [args...]\n"
        "\n"
        "Verbs:\n"
        "  load   <vfs-path>                    Parse a GGUF model into the SLM registry\n"
        "  list                                 List loaded SLMs (handle, arch, vocab)\n"
        "  info   <handle>                      Show full metadata for a model\n"
        "  unload <handle>                      Remove a model from the registry\n"
        "  launch <handle> [opts]               Open a session over a loaded model\n"
        "                                       (--ctx N --sampler greedy|temp|topk|topp|topkp\n"
        "                                        --temp F --topk N --topp F --seed N\n"
        "                                        --gpu auto|cpu|on --threads K)\n"
        "                                       --threads: CPUs a step on the CPU path may\n"
        "                                       use; the output doesn't depend on it\n"
        "  prompt <session> [--raw] [--max N] \"<text>\"\n"
        "                                       Render the chat template around the text\n"
        "                                       and stream the reply. --raw feeds the text\n"
        "                                       as-is, parsing <|im_start|> and friends.\n"
        "                                       \\n and \\t in the text are a newline and tab.\n"
        "                                       Ctrl-C stops it.\n"
        "  stream <session> [--raw] [--max N]   Read a prompt until a blank line, then run it\n"
        "  stop   <session>                     Stop a running prompt, from another session\n"
        "  reset  <session>                     Clear KV cache (keeps model loaded)\n"
        "  close  <session>                     Close a session, free its KV slot\n"
        "  status                               One-line summary (models / sessions)\n"
        "  stats  <session> [opts]              Per-session telemetry; live during a prompt:\n"
        "         --verbose                     Inter-token latency min/avg/max\n"
        "         --profile [on|off]            Per-token rolling and per-op time; stays on\n"
        "                                       from the next token until turned off\n"
        "         --gpu                         Tier per op, launches, GPU busy, clocks, DRAM\n"
        "                                       estimate, tensor-core utilization\n"
        "         --power                       Temperatures; no rail sensor is read\n"
        "         --follow [ms]                 One line per interval until the prompt ends\n"
        "  gpu                                  Per-op tier and dispatch counters\n"
        "  threads [reset]                      What the CPU workers behind --threads did\n"
        "  threads wait spin|wfe                How a worker waits between two ops\n"
        HELP_SLM_PAGER
        "\n"
        "A stopped session takes new prompts; its conversation continues.\n"
        "Use `slm reset` for a fresh one.\n"
        "\n"
        "Example:\n"
        "  slm load /mnt/files/qwen2.5-1.5b-instruct-q4_k_m.gguf\n"
        "  slm launch 0 --ctx 4096 --sampler topkp --temp 0.7 --topk 40 --topp 0.9\n"
        "  slm prompt 0 \"Hello, world!\"\n"
        "  slm stats 0\n"
    ),

    HELP_TEXT("tcpsh",
        "tcpsh - Deprecated alias for `telnetd`\n"
        "\n"
        "Usage:\n"
        "  tcpsh ...\n"
        "\n"
        "Identical behaviour to `telnetd`; argv[0] is preserved for\n"
        "self-consistent status output. New scripts should use\n"
        "`telnetd`. See `help telnetd` for the subcommand list.\n"
    ),

    HELP_TEXT("telemetry",
        "telemetry - Admin telemetry feed\n"
        "\n"
        "Usage:\n"
        "  telemetry                              Same as `telemetry stats`\n"
        "  telemetry stats                        Per-topic publish counters + total\n"
        "  telemetry list-topics                  Show the eviction + inference topic names\n"
        "  telemetry server start [port]          Start the network feed (default port 2325)\n"
        "  telemetry server stop                  Stop the network feed\n"
        "  telemetry server status                Listener state + per-server counters\n"
        "  telemetry server sessions              List connected peers\n"
        "  telemetry server kick <id>             Force-disconnect a session by id\n"
        "\n"
        "The kernel publishes structured events on message-router topics\n"
        "from the eviction decision site and the inference call site. Any\n"
        "Lua client can subscribe to the wildcard topic `tel.*` to\n"
        "consume the whole feed — see the Lua binding\n"
        "`slm.telemetry_subscribe(pattern, fn)`.\n"
        "\n"
        "`telemetry server` exposes the same `tel.*` events to a host-side\n"
        "monitor over TCP. Wire format: newline-terminated\n"
        "`<topic> seq=<n> ts=<ms> <payload>` records. Per-client glob filter\n"
        "(default `tel.*`) re-settable via `SUB <pattern>` on the same\n"
        "connection; `BYE` closes gracefully. Slow-client policy is\n"
        "per-client drop-oldest — the publisher is never blocked.\n"
        "\n"
        "Example:\n"
        "  telemetry list-topics\n"
        "  telemetry server start              # then `nc <host> 2325` from a workstation\n"
        "  lua -e 'slm.telemetry_subscribe(\"tel.*\", function(t,d) print(t,d) end)'\n"
    ),

    HELP_TEXT("telnetd",
        "telnetd - Telnet shell daemon\n"
        "\n"
        "Usage:\n"
        "  telnetd start [port]            Start listener (default port 2323)\n"
        "  telnetd stop                    Stop listener (existing sessions live on)\n"
        "  telnetd status                  Listener state, port, session counts\n"
        "  telnetd sessions                List active sessions (id, peer, age)\n"
        "  telnetd kick <id>               Force-disconnect a session by id\n"
        "\n"
        "Each accepted connection runs an independent shell session with\n"
        "its own line buffer and per-session cwd. The same Lua + admin\n"
        "split applies as on the UART console.\n"
        "\n"
        "Requires `net init` (or DHCP) to have completed first.\n"
    ),

    HELP_TEXT("pmu",
        "pmu - ARM Performance Monitor Unit probe (non-x86)\n"
        "\n"
        "Usage:\n"
        "  pmu [probe [<iters>]]\n"
        "\n"
        "Re-enables the PMU on the calling CPU, runs a tight integer\n"
        "loop, and prints the cycle counter + the six preset event\n"
        "counters (L1D miss, L2D miss, INST_RETIRED, branch mispred,\n"
        "MEM_ACCESS, backend stall). Use to verify that ARMv8-A PMU\n"
        "access is not trapped by EL3 firmware on the current platform.\n"
        "\n"
        "Default iteration count is 100000. Override the second positional\n"
        "argument to stretch the loop on slow cores or to amplify\n"
        "low-rate events.\n"
        "\n"
        "Examples:\n"
        "  pmu                 Default probe (100k loop iterations)\n"
        "  pmu probe 1000000   1M-iteration probe — amplifies event counts\n"
        "\n"
        "On Jetson, the probe is the canonical check for NS-EL2 PMU access\n"
        "under NVIDIA's BL31. If `pmu_enable_self` reports false, MDCR_EL3\n"
        "trap bits are set and a TF-A patch (parallel to the IRQ-routing\n"
        "patch in tools/tfa-patches/0004-*) is needed.\n"
    ),

    HELP_TEXT("coherency",
        "coherency - Cache-coherency litmus suite (ARM64 only, #1193)\n"
        "\n"
        "Usage:\n"
        "  coherency regs          Per-CPU CurrentEL, SCTLR, HCR_EL2, TCR, MAIR,\n"
        "                          CLIDR, MIDR, MPIDR, CTR and CCSIDR per cache level,\n"
        "                          plus raw CPUECTLR_EL1 and CLUSTERECTLR_EL1 on Pi 5\n"
        "                          and Jetson (read only, never written).\n"
        "  coherency litmus [s]    P1-P6, S1 and S2 over every CPU pair (P4, P6 over\n"
        "                          all CPUs) on cacheable memory with no cache\n"
        "                          maintenance. s divides the spec iteration counts\n"
        "                          (default 1). Rows: pattern cpus iters forbidden\n"
        "                          timeouts ms; P1/P2/S1 rows add observed= and\n"
        "                          held=0, or held=1 held_us= when the writer\n"
        "                          waited for its reader (#1230; held rows are\n"
        "                          accepted on QEMU only, weak on hardware); P4\n"
        "                          rows add pairs= straddles= per reader and\n"
        "                          coverage=ok|weak. Then one SENS line\n"
        "                          per pair (S1, S2, P2/P3 sensitive yes|no) and\n"
        "                          coherency: PASS or FAIL (n rows).\n"
        "  coherency litmus [s] rowtime\n"
        "                          As litmus, plus a '# rowtime:' line (each CPU's\n"
        "                          cluster, and NDIV/MHz on Jetson) and after every\n"
        "                          row 'ROWT pat= cpus= class=same|cross|all us='\n"
        "                          (#1204 diagnostic; cluster = MPIDR Aff2).\n"
        "  coherency neg [s]       Negative controls, report only: P2 and P4 with the\n"
        "                          reader on a Non-shareable alias (a), then on a\n"
        "                          Non-cacheable alias (b), of the block holding the\n"
        "                          variables; then (c) a reader with SCTLR.C=0 against\n"
        "                          a writer that leaves P1 dirty, then cleans it.\n"
        "                          Each row uses fresh lines, written with a\n"
        "                          sentinel and cleaned to PoC before the aliases\n"
        "                          exist; reboot after about three runs at 6 CPUs.\n"
        "\n"
        "Every P1/P2/S1/P4 value carries a per-row tag (tag << 40 | index); a\n"
        "reader that never sees its own tag times out. A row fails on any\n"
        "forbidden outcome or any 1 s no-progress timeout, and when weak: a P1/P2\n"
        "reader observed no write in progress, or a P4 reader saw no write land\n"
        "between its two reads. P4 runs at least N writes, then until each\n"
        "reader has 1e5 straddles or 2 s pass. S1 (P2 without DMBs) and S2 (P3\n"
        "without DMBs) are reported, never judged. The calling CPU plays its own\n"
        "side of a pair inline; other CPUs run pinned worker tasks that never\n"
        "print.\n"
        "Spec: docs/archive/coherency-gauntlet/litmus-spec.md (revision 3).\n"
    ),

    HELP_TEXT("clocks",
        "clocks - Clock rates and clock mode (Jetson Orin Nano only)\n"
        "\n"
        "Usage:\n"
        "  clocks             Print the mode, the clock changes since it was set,\n"
        "                     what the clock governor is doing and why, each CPU's\n"
        "                     speed measured over 2 ms and the clock it asks for,\n"
        "                     and what BPMP reports for the memory (emc) and the\n"
        "                     GPU (gpc0clk, gpc1clk, gpusysclk).\n"
        "  clocks fixed       CPU 1728 MHz, GPU 1020 MHz and EMC 3199 MHz until\n"
        "                     `clocks auto`: for benchmarks. Returns when all read\n"
        "                     back as set, or says that it failed.\n"
        "  clocks auto        The mode after boot: CPU 730 MHz, GPU 306 MHz and\n"
        "                     EMC 204 MHz, and the high rates while a language\n"
        "                     model prompt, an ONNX inference or an `slm` GPU check\n"
        "                     runs and for 1 s after it. Loading or launching a\n"
        "                     model raises CPU and EMC, and so does a CPU at least\n"
        "                     90 % loaded for 500 ms, until its load is under 20 %,\n"
        "                     and for a hold after it: 1 s, doubled up to 30 s each\n"
        "                     time a CPU is busy again within 10 s of a lowering.\n"
        "                     `clocks` prints each CPU's load and the last hold.\n"
        "                     BPMP may hold the EMC higher for some seconds more;\n"
        "                     `clocks` says so.\n"
        "  clocks emc <MHz>   Set another EMC rate and switch to manual mode, in\n"
        "                     which nothing else changes a clock. BPMP picks the\n"
        "                     nearest rate its table allows. Above 3199 MHz is\n"
        "                     refused; a refused rate leaves the mode as it was.\n"
        "\n"
        "Scheduling and eviction policies on the GPU don't raise the clocks: measure\n"
        "them in fixed mode.\n"
        "\n"
        "Boot runs at the high rates. The EMC is checked after every boot step and\n"
        "every 2 s after boot, and set again if it fell below what was last asked\n"
        "for. The 'emc hold' line counts the checks and the drops, and names where\n"
        "the first and last drop were seen.\n"
    ),

    HELP_TEXT("thermal",
        "thermal - Temperatures, clocks, fan PWM and CPU liveness (Pi 5, Jetson)\n"
        "\n"
        "Pi 5:\n"
        "  thermal            SoC temperature, ARM clock (set, measured, firmware\n"
        "                     maximum), the firmware's throttle word decoded, and\n"
        "                     the clock boost for SLM prompts\n"
        "  thermal log <ms>   Print one line of these plus per-CPU ticks/schedules/\n"
        "                     current task on the console every <ms> (min 100)\n"
        "  thermal log 0      Stop the log\n"
        "\n"
        "  The ARM clock goes to 2400 MHz while a prompt runs and back to the rate\n"
        "  it had when the last one ends, also if its task is killed (#1544). In\n"
        "  the boost state 'restoring' means no prompt is left but the old rate is\n"
        "  not confirmed yet; it is set again after 500 ms, then after twice as\n"
        "  long each time, up to 30 s.\n"
        "\n"
        "  The measured clock can read 2400 MHz while the CPU is throttled:\n"
        "  only the throttle word shows it.\n"
        "\n"
        "Jetson Orin Nano:\n"
        "  thermal            Read the BPMP thermal zones (cpu, gpu, soc0-2, tj) in C\n"
        "  thermal fan        Fan mode, level, hottest zone, rpm and PWM3 CSR\n"
        "  thermal fan auto   Return the fan to the temperature curve\n"
        "  thermal fan <n>    Hold the fan at level n (0-255) until `auto`\n"
        "  thermal log <ms>   Print zones plus per-CPU ticks/schedules/current task\n"
        "                     on the console every <ms> (min 100), from a task\n"
        "                     pinned to the last CPU (off CPU 0)\n"
        "  thermal log 0      Stop the log\n"
        "\n"
        "A CPU whose tick count stops advancing in the log is spinning with\n"
        "IRQs masked; the task shown is the one it is stuck in (#1093).\n"
        "The log prints from a secondary CPU, so its lines can interleave\n"
        "with shell output on CPU 0.\n"
        "\n"
        "Fan control (#1105): a task on the highest online CPU (test\n"
        "kernels: none, a fixed level) polls every 2 s and\n"
        "follows nvfancontrol's quiet profile on the hottest of cpu/gpu/\n"
        "soc0-2: off at <= 35 C, linear to 187 at 74 C, 255 from 95 C,\n"
        "10 levels per step, kicked at 64 from a stop. Two failed temperature\n"
        "reads in a row (or none at boot) drive the fan at 255, with BPMP\n"
        "then retried every 16 s. That and >= 95 C both override a manual\n"
        "level, which then stays at 255 until `thermal fan auto` (or a new\n"
        "level once the temperature is back).\n"
    ),

    HELP_TEXT("timdiag",
        "timdiag - Timer / interrupt-delivery diagnostic (non-x86)\n"
        "\n"
        "Usage:\n"
        "  timdiag [fiq]\n"
        "\n"
        "Dumps live ARM generic-timer and GIC state — Group register\n"
        "configuration, CPU interface registers, SPI group bitmap,\n"
        "PPI/SGI status — to help diagnose hardware-timer IRQ delivery.\n"
        "Useful for investigating the cooperative-preemption blocker\n"
        "(#99 on Pi 5, equivalent on Jetson).\n"
        "\n"
        "**Do not** pass `fiq` on Jetson. The optional FIQ delivery\n"
        "test writes ICC_IGRPEN0; TF-A traps the access on Jetson and\n"
        "crashes the EL3 handler. Pi 5 / QEMU only.\n"
    ),

    HELP_TEXT("top",
        "top - Live system dashboard\n"
        "\n"
        "Usage:\n"
        "  top [-n <iter>] [refresh_secs]\n"
        "\n"
        "Refreshes a fixed-screen dashboard with task table + per-CPU\n"
        "load + memory + scheduler / eviction summary. Press `q` or\n"
        "Ctrl+C to exit.\n"
        "\n"
        "Arguments:\n"
        "  -n <iter>     Stop after N refreshes (default: run until quit)\n"
        "  refresh_secs  Refresh interval, 1..N seconds (default 1)\n"
        "\n"
        "Examples:\n"
        "  top              Dashboard, refresh once per second\n"
        "  top 2            Refresh every 2 seconds\n"
        "  top -n 10        Quit after 10 refreshes\n"
    ),

    HELP_TEXT("xhci",
        "xhci - Tegra XHCI controller info (Jetson only)\n"
        "\n"
        "Usage:\n"
        "  xhci\n"
        "\n"
        "Reads the Tegra XUSB host controller capability + operational\n"
        "registers and prints HCS/HCC params, port count, and current\n"
        "USBSTS. Read-only diagnostic for the USB networking path after\n"
        "the XUSB cold bring-up (#266 / #309 / #1084).\n"
    ),

    HELP_TEXT("xhcidiag",
        "xhcidiag - Tegra XHCI CBB-at-EL2 probe (Jetson + networking)\n"
        "\n"
        "Usage:\n"
        "  xhcidiag\n"
        "\n"
        "Like `xhci`, but specifically targets the Tegra XHCI MMIO/SMMU\n"
        "envelope to identify which sub-apertures CBB lets through at\n"
        "NS EL2 vs which ones still raise RAS. See\n"
        "`docs/jetson-cbb-report.md` and `docs/jetson-usb-networking-plan.md`.\n"
    ),
};

#define NUM_HELP_ENTRIES (sizeof(help_entries) / sizeof(help_entries[0]))

/* ============================================================================
 * Implementation
 * ============================================================================ */

/*
 * Initialize the help system.
 * Creates /help/ directory and writes all help files.
 */
int help_init(void)
{
    /* Get mount context for /mnt/files */
    const char *subpath = NULL;
    struct lfs_mount *mnt = (struct lfs_mount *)vfs_get_mount_ctx("/mnt/files", &subpath);
    if (!mnt) {
        return -1;  /* No filesystem mounted */
    }

    /* Create /help directory */
    int ret = littlefs_mkdir(mnt, "/help");
    if (ret < 0 && ret != LFS_ERR_EXIST) {
        return -1;
    }

    /* Write each help file */
    for (size_t i = 0; i < NUM_HELP_ENTRIES; i++) {
        const struct help_entry *e = &help_entries[i];

        /* Build path: /help/<name>.txt */
        char path[64];
        path[0] = '/'; path[1] = 'h'; path[2] = 'e'; path[3] = 'l';
        path[4] = 'p'; path[5] = '/';

        size_t pos = 6;
        const char *n = e->name;
        while (*n && pos < 55) {
            path[pos++] = *n++;
        }
        path[pos++] = '.'; path[pos++] = 't'; path[pos++] = 'x'; path[pos++] = 't';
        path[pos] = '\0';

        /* Write help text (only when it differs from the file) */
        (void)littlefs_put_file(mnt, path, e->text, strlen(e->text));
    }

    return 0;
}

/*
 * Display help for a specific command.
 */
int help_show(const char *command)
{
    if (!command || !*command) {
        return -1;
    }

    /* Build path: /mnt/files/help/<command>.txt */
    char path[VFS_MAX_PATH];
    size_t pos = 0;
    const char *prefix = "/mnt/files/help/";
    while (*prefix) path[pos++] = *prefix++;

    const char *c = command;
    while (*c && pos < VFS_MAX_PATH - 5) {
        path[pos++] = *c++;
    }
    path[pos++] = '.'; path[pos++] = 't'; path[pos++] = 'x'; path[pos++] = 't';
    path[pos] = '\0';

    /* Read and display */
    char buf[512];
    int total = 0;
    size_t offset = 0;

    while (1) {
        int bytes = vfs_read_path(path, buf, sizeof(buf) - 1, offset);
        if (bytes <= 0) break;

        buf[bytes] = '\0';
        /* shell_puts routes through the bound session's io backend;
         * UART gets `\n` -> `\r\n` translation in shell_io_uart, and
         * telnet gets the same translation in shell_io_tcp. Using
         * uart_puts here would dump the help text to the physical
         * UART even when the user is on a telnet session, leaving
         * the telnet client with no visible output. */
        shell_puts(buf);
        total += bytes;
        offset += bytes;

        if ((size_t)bytes < sizeof(buf) - 1) break;
    }

    if (total == 0) {
        shell_printf("No help available for '%s'\n", command);
        return -1;
    }

    return 0;
}

/*
 * Check if help exists for a command.
 */
int help_exists(const char *command)
{
    if (!command || !*command) {
        return 0;
    }

    /* Check if command is in our help entries */
    for (size_t i = 0; i < NUM_HELP_ENTRIES; i++) {
        if (strcmp(help_entries[i].name, command) == 0) {
            return 1;
        }
    }
    return 0;
}
