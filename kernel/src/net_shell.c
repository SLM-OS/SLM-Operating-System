/**
 * Network Shell Commands for SLM-OS
 *
 * Implements ping, ifconfig, and netstat commands for the debug shell.
 */

#include "net.h"
#include "net_http.h"
#include "net_driver.h"   /* net_get_rx_wake_count */
#include "shell.h"
#include "shell_internal.h"
#include "shell_session.h"   /* MAX_TCP_SHELL_SESSIONS */
#include "tcp_shell_server.h"
#include "shell_io_tcp.h"
#include "debug.h"
#include "timer.h"
#include "arch/sys_arch.h"
#include "iperf3d.h"
#include "bulk_xfer.h"
#include "net_sessdiag.h"
#include "task.h"
#include "pmm.h"
#include "slm_ffi.h"   /* rust_heap_used_bytes */
#include "lwip/stats.h"
#include "lwip/memp.h"
#if defined(NET_SSHD)
#include "../net/ssh/sshd.h"
#endif

#include <stddef.h>
#include <string.h>

/* -------------------------------------------------------------------------- */
/* Ping Command                                                                */
/* -------------------------------------------------------------------------- */

static volatile bool ping_done;
static volatile bool ping_success;
static volatile uint32_t ping_rtt;

static void ping_callback(uint16_t seq, uint32_t addr, uint32_t rtt_ms,
                         bool success, void *user) {
    (void)seq;
    (void)addr;
    (void)user;

    ping_done = true;
    ping_success = success;
    ping_rtt = rtt_ms;
}

/**
 * ping <ip> [count] - Send ICMP echo requests
 */
static int cmd_ping(int argc, char *argv[]) {
    if (argc < 2) {
        shell_printf("Usage: ping <ip_address> [count]\n");
        shell_printf("  Example: ping 10.0.2.2\n");
        return -1;
    }

    if (!net_is_up()) {
        shell_printf("Network not initialized\n");
        return -1;
    }

    uint32_t ip_addr;
    if (net_str_to_ip(argv[1], &ip_addr) < 0) {
        shell_printf("Invalid IP address: %s\n", argv[1]);
        return -1;
    }

    int count = 4;  /* Default ping count */
    if (argc >= 3) {
        count = 0;
        for (const char *p = argv[2]; *p >= '0' && *p <= '9'; p++) {
            count = count * 10 + (*p - '0');
        }
        if (count <= 0 || count > 100) {
            count = 4;
        }
    }

    char ip_str[16];
    net_ip_to_str(ip_addr, ip_str);
    shell_printf("PING %s: %d packets\n", ip_str, count);

    int sent = 0;
    int received = 0;
    uint32_t min_rtt = 0xFFFFFFFF;
    uint32_t max_rtt = 0;
    uint32_t total_rtt = 0;

    for (int i = 0; i < count; i++) {
        ping_done = false;
        ping_success = false;
        ping_rtt = 0;

        if (net_ping(ip_addr, i + 1, ping_callback, NULL) < 0) {
            shell_printf("Failed to send ping\n");
            continue;
        }
        sent++;

        /* Wait for response (poll network) */
        uint32_t start = sys_now();
        while (!ping_done && (sys_now() - start) < 2000) {
            net_poll();
        }

        if (ping_success) {
            shell_printf("Reply from %s: seq=%d time=%u ms\n",
                       ip_str, i + 1, ping_rtt);
            received++;
            total_rtt += ping_rtt;
            if (ping_rtt < min_rtt) min_rtt = ping_rtt;
            if (ping_rtt > max_rtt) max_rtt = ping_rtt;
        } else {
            shell_printf("Request timeout for seq=%d\n", i + 1);
        }

        /* Wait 1 second between pings */
        if (i < count - 1) {
            uint32_t wait_start = sys_now();
            while (sys_now() - wait_start < 1000) {
                net_poll();
            }
        }
    }

    /* Print summary */
    shell_printf("\n--- %s ping statistics ---\n", ip_str);
    shell_printf("%d packets transmitted, %d received, %d%% packet loss\n",
               sent, received, sent > 0 ? ((sent - received) * 100 / sent) : 0);

    if (received > 0) {
        shell_printf("rtt min/avg/max = %u/%u/%u ms\n",
                   min_rtt, total_rtt / received, max_rtt);
    }

    return 0;
}

/* -------------------------------------------------------------------------- */
/* Ifconfig Command                                                            */
/* -------------------------------------------------------------------------- */

/**
 * ifconfig - Display or configure network interface
 */
static bool any_iface_attached(void) {
    for (int i = 0; i < NET_MAX_IFACES; i++) {
        if (net_iface_attached(i)) {
            return true;
        }
    }
    return false;
}

static void print_iface(int idx) {
    struct net_info info;
    if (net_get_info_if(idx, &info) < 0) {
        return;
    }
    char ip_str[16], nm_str[16], gw_str[16];
    net_ip_to_str(info.ip_addr, ip_str);
    net_ip_to_str(info.netmask, nm_str);
    net_ip_to_str(info.gateway, gw_str);

    const char *dhcp_label;
    switch (info.dhcp_status) {
    case NET_DHCP_BOUND:    dhcp_label = "DHCP(bound)";    break;
    case NET_DHCP_PENDING:  dhcp_label = "DHCP(pending)";  break;
    case NET_DHCP_FAILED:   dhcp_label = "DHCP(failed)";   break;
    case NET_DHCP_DISABLED:
    default:                dhcp_label = "STATIC";         break;
    }

    shell_printf("%s: flags=%s%s%s\n", net_iface_name(idx),
               !net_iface_admin_up(idx) ? "ADMIN-DOWN," : (info.link_up ? "UP," : "DOWN,"),
               dhcp_label,
               net_default_iface() == idx ? ",DEFAULT" : "");
    shell_printf("     ether %02x:%02x:%02x:%02x:%02x:%02x\n",
               info.mac[0], info.mac[1], info.mac[2],
               info.mac[3], info.mac[4], info.mac[5]);
    shell_printf("     inet %s  netmask %s\n", ip_str, nm_str);
    shell_printf("     gateway %s\n", gw_str);
}

/**
 * ifconfig [<if>] [dhcp | <ip> <mask> <gw>]
 *
 * Without an interface name: shows every attached interface, and the
 * dhcp / static forms act on the primary interface (net.h).
 */
static int cmd_ifconfig(int argc, char *argv[]) {
    if (!any_iface_attached()) {
        shell_printf("Network not initialized\n");
        return -1;
    }

    int idx = -1;
    int a = 1;
    if (argc >= 2 && net_iface_lookup(argv[1]) >= 0) {
        idx = net_iface_lookup(argv[1]);
        a = 2;
        if (!net_iface_attached(idx)) {
            shell_printf("%s: not attached\n", argv[1]);
            return -1;
        }
    }

    if (argc == a) {
        if (idx >= 0) {
            print_iface(idx);
            return 0;
        }
        for (int i = 0; i < NET_MAX_IFACES; i++) {
            if (net_iface_attached(i)) {
                print_iface(i);
            }
        }
        return 0;
    }

    if (idx < 0) {
        idx = net_primary_iface();
    }

    if (argc == a + 1 && (strcmp(argv[a], "down") == 0 || strcmp(argv[a], "up") == 0)) {
        bool up = strcmp(argv[a], "up") == 0;
        int rc = net_iface_set_admin(idx, up);
        if (rc < 0) {
            shell_printf("ifconfig: %s %s failed (%s)\n", net_iface_name(idx), argv[a],
                         net_strerror(rc));
            return -1;
        }
        shell_printf("%s %s\n", net_iface_name(idx), up ? "up (DHCP restarted)" : "down");
        return 0;
    }

    /* Check for configuration commands */
    if (argc == a + 1 && strcmp(argv[a], "dhcp") == 0) {
        if (net_enable_dhcp_if(idx) < 0) {
            shell_printf("Failed to enable DHCP\n");
            return -1;
        }
        shell_printf("DHCP enabled on %s\n", net_iface_name(idx));
        return 0;
    }

    if (argc == a + 3) {
        /* ifconfig [<if>] <ip> <netmask> <gateway> */
        uint32_t ip, nm, gw;
        if (net_str_to_ip(argv[a], &ip) < 0) {
            shell_printf("Invalid IP address: %s\n", argv[a]);
            return -1;
        }
        if (net_str_to_ip(argv[a + 1], &nm) < 0) {
            shell_printf("Invalid netmask: %s\n", argv[a + 1]);
            return -1;
        }
        if (net_str_to_ip(argv[a + 2], &gw) < 0) {
            shell_printf("Invalid gateway: %s\n", argv[a + 2]);
            return -1;
        }

        if (net_set_static_ip_if(idx, ip, nm, gw) < 0) {
            shell_printf("Failed to set IP configuration\n");
            return -1;
        }

        char ip_str[16];
        net_ip_to_str(ip, ip_str);
        shell_printf("IP set to %s on %s\n", ip_str, net_iface_name(idx));
        return 0;
    }

    shell_printf("Usage:\n");
    shell_printf("  ifconfig [<if>]                  - Show configuration (all, or eth0/usb0)\n");
    shell_printf("  ifconfig [<if>] dhcp             - Enable DHCP\n");
    shell_printf("  ifconfig <if> down|up            - Take an interface out of / back into use\n");
    shell_printf("  ifconfig [<if>] <ip> <mask> <gw> - Set static IP\n");
    return -1;
}

/* -------------------------------------------------------------------------- */
/* Net Command (init/status)                                                   */
/* -------------------------------------------------------------------------- */

/**
 * net init|stop|start|restart|status|watchdog - Network subsystem control
 *
 * stop / start / restart added in #609 for wedge recovery without
 * reboot. `start` is a synonym for `init` (wraps the same net_init);
 * `restart` chains stop → start. All three abort every TCP PCB, so
 * if invoked over telnet they kill the calling session — recovery
 * from a wedged stack should be initiated from serial console.
 */
/*
 * `net linklog [n] [eth0|usb0]` (#25): the last n carrier changes, oldest
 * first, in the console line format ("[  123.456789] eth0: link down"),
 * so a log fetched over telnet after a flap test parses like the
 * console. A trailing " (replayed)" marks half of a bounce seen only as
 * a driver event. Works whether or not the netifs are up.
 */
static int net_cmd_linklog(int argc, char *argv[]) {
    int want = NET_LINKLOG_LEN;
    int only = -1;
    for (int a = 2; a < argc; a++) {
        if (argv[a][0] >= '0' && argv[a][0] <= '9') {
            int v = 0;
            for (const char *c = argv[a]; *c >= '0' && *c <= '9'; c++) {
                v = v * 10 + (*c - '0');
                if (v > NET_LINKLOG_LEN) {
                    v = NET_LINKLOG_LEN;
                }
            }
            want = v;
            continue;
        }
        only = -2;
        for (int i = 0; i < NET_MAX_IFACES; i++) {
            if (strcmp(argv[a], net_iface_name(i)) == 0) {
                only = i;
            }
        }
        if (only == -2) {
            shell_printf("net linklog: unknown interface %s\n", argv[a]);
            return -1;
        }
    }
    struct net_link_event ev[NET_LINKLOG_LEN];   /* 1.5 KiB; per session */
    int n = net_linklog_read(ev, NET_LINKLOG_LEN);
    int shown = 0;
    /* Keep the newest `want` of the matching entries. */
    int match = 0;
    for (int i = 0; i < n; i++) {
        if (only < 0 || ev[i].iface == only) {
            match++;
        }
    }
    int skip = match > want ? match - want : 0;
    for (int i = 0; i < n; i++) {
        if (only >= 0 && ev[i].iface != only) {
            continue;
        }
        if (skip > 0) {
            skip--;
            continue;
        }
        shell_printf(NET_LINKLOG_FMT "%s\n", NET_LINKLOG_ARGS(&ev[i]),
                     ev[i].replayed ? " (replayed)" : "");
        shown++;
    }
    shell_printf("linklog: %d shown, %u logged since boot\n", shown,
                 (unsigned)net_linklog_count());
    return 0;
}

/* -------------------------------------------------------------------------- */
/* Session resource counters (#1392)                                           */
/* -------------------------------------------------------------------------- */

static uint32_t memp_used(memp_t t)
{
#if MEMP_STATS
    return lwip_stats.memp[t] ? (uint32_t)lwip_stats.memp[t]->used : 0u;
#else
    (void)t;
    return 0u;
#endif
}

void net_sessdiag_snapshot(struct net_sessdiag *out)
{
    if (!out) {
        return;
    }
    memset(out, 0, sizeof(*out));
    out->sess_in_use = shell_session_pool_in_use();
    out->sess_max    = MAX_TCP_SHELL_SESSIONS;
    out->tasks_max   = MAX_TASKS;
    for (uint32_t i = 0; i < MAX_TASKS; i++) {
        /* Iterate slots, not ids: ids are monotonic (#321). */
        struct task *t = task_slot(i);
        if (!t || t->id == 0) {
            continue;
        }
        if (t->state == TASK_TERMINATED) {
            out->tasks_terminated++;
            continue;
        }
        out->tasks_live++;
        if (t->id > out->max_task_id) {
            out->max_task_id = t->id;
        }
        switch (t->state) {
        case TASK_READY:   out->tasks_ready++;   break;
        case TASK_BLOCKED: out->tasks_blocked++; break;
        case TASK_RUNNING: out->tasks_running++; break;
        default: break;
        }
        if (strncmp(t->name, "shell-tcp", 9) == 0 ||
            strncmp(t->name, "sshd-", 5) == 0) {
            out->shell_tasks++;
        }
    }
    out->bind_refused    = shell_session_bind_refused();
    out->tcpio_active    = shell_io_tcp_active_count();
    out->telnet_accepted = tcp_shell_server_accepted();
#if defined(NET_SSHD)
    struct sshd_stats ss;
    sshd_get_stats(&ss);
    out->sshd_active   = ss.active;
    out->sshd_accepted = ss.connections_accepted;
#endif
    out->tcp_pcb_used   = memp_used(MEMP_TCP_PCB);
    out->tcp_seg_used   = memp_used(MEMP_TCP_SEG);
    out->pbuf_pool_used = memp_used(MEMP_PBUF_POOL);
#if MEM_STATS
    out->lwip_heap_used = (uint32_t)lwip_stats.mem.used;
#endif
    out->rust_heap_used = (uint64_t)rust_heap_used_bytes();
    out->free_pages     = (uint64_t)pmm_get_free_pages();
}

static void net_sessdiag_print(void)
{
    struct net_sessdiag d;
    net_sessdiag_snapshot(&d);
    shell_printf("sessdiag: sess=%u/%u tasks=%u/%u ready=%u blocked=%u running=%u "
                 "terminated=%u shell_tasks=%u max_task_id=%u bind_refused=%u tcpio=%u telnet_acc=%u sshd=%u sshd_acc=%u "
                 "tcp_pcb=%u tcp_seg=%u pbuf_pool=%u lwip_heap=%u rust_heap=%lu free_pages=%lu\n",
                 (unsigned)d.sess_in_use, (unsigned)d.sess_max,
                 (unsigned)d.tasks_live, (unsigned)d.tasks_max,
                 (unsigned)d.tasks_ready, (unsigned)d.tasks_blocked,
                 (unsigned)d.tasks_running, (unsigned)d.tasks_terminated,
                 (unsigned)d.shell_tasks, (unsigned)d.max_task_id,
                 (unsigned)d.bind_refused, (unsigned)d.tcpio_active,
                 (unsigned)d.telnet_accepted, (unsigned)d.sshd_active,
                 (unsigned)d.sshd_accepted, (unsigned)d.tcp_pcb_used,
                 (unsigned)d.tcp_seg_used, (unsigned)d.pbuf_pool_used,
                 (unsigned)d.lwip_heap_used, (unsigned long)d.rust_heap_used,
                 (unsigned long)d.free_pages);
}

static int cmd_net(int argc, char *argv[]) {
    if (argc < 2) {
        shell_printf("Usage: net <init|start|stop|restart|status|linklog|watchdog|sessdiag>\n");
        shell_printf("  net init               - Initialize network subsystem\n");
        shell_printf("  net start              - Synonym for `init`\n");
        shell_printf("  net stop               - Tear down lwIP / abort TCP PCBs / release DHCP\n");
        shell_printf("  net restart            - `stop` then `start` (wedge recovery)\n");
        shell_printf("  net status             - Show network status\n");
        shell_printf("  net linklog [n] [if]   - Last n carrier changes (default all, max %d)\n",
                     NET_LINKLOG_LEN);
        shell_printf("  net dhcpbench <if> [n] - Time n DHCP leases (releases the lease)\n");
        shell_printf("  net watchdog [<ms>]    - Show or set RX-stall watchdog threshold\n");
        shell_printf("  net sessdiag           - Shell session resource counters (#1392)\n");
        return -1;
    }

    if (strcmp(argv[1], "sessdiag") == 0) {
        net_sessdiag_print();
        return 0;
    }

    if (strcmp(argv[1], "watchdog") == 0) {
        if (argc >= 3) {
            uint32_t ms;
            if (shell_parse_uint(argv[2], &ms) < 0) {
                shell_printf("net watchdog: invalid threshold '%s'\n", argv[2]);
                return -1;
            }
            net_watchdog_set_threshold_ms(ms);
            shell_printf("net: RX-stall watchdog threshold set"
                         " (0 = restore default; sub-100 ms clamped to 100)\n");
        }
        struct net_watchdog_snapshot wd;
        net_watchdog_get(&wd);
        shell_printf("net: watchdog state=%s threshold=%u ms idle=%u ms\n",
                     wd.alarmed ? "ALARMED" : (wd.armed ? "armed" : "disarmed"),
                     (unsigned)wd.stall_threshold_ms,
                     (unsigned)wd.ms_since_last_rx);
        shell_printf("net:   stalls=%u recoveries=%u\n",
                     (unsigned)wd.stall_events, (unsigned)wd.recovery_events);
        return 0;
    }

    if (strcmp(argv[1], "rx") == 0) {
        /* net rx [direct|copy]: RX copy path (#25 bulk receive). */
        if (argc >= 3 && strcmp(argv[2], "direct") == 0) {
            net_rx_set_direct(true);
        } else if (argc >= 3 && strcmp(argv[2], "copy") == 0) {
            net_rx_set_direct(false);
        } else if (argc >= 3) {
            shell_printf("Usage: net rx [direct|copy]\n");
            return -1;
        }
        shell_printf("net rx: %s\n", net_rx_get_direct() ? "direct" : "copy");
        return 0;
    }

    if (strcmp(argv[1], "memcpy") == 0) {
        /* net memcpy [fast|byte]: copy routine for network buffers (#25). */
        if (argc >= 3 && strcmp(argv[2], "fast") == 0) {
            slm_memcpy_set_fast(true);
        } else if (argc >= 3 && strcmp(argv[2], "byte") == 0) {
            slm_memcpy_set_fast(false);
        } else if (argc >= 3) {
            shell_printf("Usage: net memcpy [fast|byte]\n");
            return -1;
        }
        shell_printf("net memcpy: %s\n", slm_memcpy_get_fast() ? "fast" : "byte");
        return 0;
    }

    if (strcmp(argv[1], "chksum") == 0) {
        /* net chksum [fast|ref]: software checksum routine (#25). */
        if (argc >= 3 && strcmp(argv[2], "fast") == 0) {
            slm_chksum_set_fast(true);
        } else if (argc >= 3 && strcmp(argv[2], "ref") == 0) {
            slm_chksum_set_fast(false);
        } else if (argc >= 3) {
            shell_printf("Usage: net chksum [fast|ref]\n");
            return -1;
        }
        shell_printf("net chksum: %s\n", slm_chksum_get_fast() ? "fast" : "ref");
        return 0;
    }

    if (strcmp(argv[1], "pump") == 0) {
        /* net pump [wake|poll|grace <ms>]: net_pump cadence (#25
         * CPU-per-byte; grace window for usb0, #1318). */
        if (argc >= 3 && strcmp(argv[2], "wake") == 0) {
            net_pump_set_mode(NET_PUMP_WAKE);
        } else if (argc >= 3 && strcmp(argv[2], "poll") == 0) {
            net_pump_set_mode(NET_PUMP_POLL);
        } else if (argc >= 4 && strcmp(argv[2], "grace") == 0) {
            uint32_t ms = 0;
            if (shell_parse_uint(argv[3], &ms) < 0 || ms > 1000) {
                shell_printf("net pump grace: want 0..1000 ms\n");
                return -1;
            }
            net_pump_set_grace_ms(ms);
        } else if (argc >= 3) {
            shell_printf("Usage: net pump [wake|poll|grace <ms>]\n");
            return -1;
        }
        uint64_t y = 0, sl = 0;
        net_pump_get_counts(&y, &sl);
        shell_printf("net_pump: %s, yields %llu, sleeps %llu, irq wakes %u, "
                     "grace %u ms (grace yields %llu)\n",
                     net_pump_get_mode() == NET_PUMP_WAKE ? "wake" : "poll",
                     (unsigned long long)y, (unsigned long long)sl,
                     (unsigned)net_get_rx_wake_count(),
                     (unsigned)net_pump_get_grace_ms(),
                     (unsigned long long)net_pump_get_grace_yields());
        return 0;
    }

    if (strcmp(argv[1], "dhcpbench") == 0) {
        /* net dhcpbench <if> [n]: n lease measurements (#25 bench),
         * one JSON line each, same fields as the Linux reference. */
        int idx = argc >= 3 ? net_iface_lookup(argv[2]) : -1;
        uint32_t n = 10;
        if (idx < 0 || (argc >= 4 && (shell_parse_uint(argv[3], &n) < 0 || n == 0))) {
            shell_printf("Usage: net dhcpbench <eth0|usb0> [count]\n");
            return -1;
        }
        for (uint32_t i = 1; i <= n; i++) {
            struct net_dhcp_timing d;
            int rc = net_dhcp_measure(idx, 30000, &d);
            if (rc != 0) {
                shell_printf("{\"try\":%u,\"error\":\"%s\"}\n", (unsigned)i, net_strerror(rc));
                continue;
            }
            /* dhcp_s: on-the-wire DISCOVER -> ACK when both were seen
             * (the Linux reference's definition), else start -> bound. */
            uint64_t us = (d.discover_us != 0 && d.ack_us >= d.discover_us)
                        ? d.ack_us - d.discover_us : d.bound_us - d.start_us;
            struct net_info info;
            char ip[16] = "0.0.0.0";
            int prefix = 0;
            if (net_get_info_if(idx, &info) == 0) {
                net_ip_to_str(info.ip_addr, ip);
                for (uint32_t m = info.netmask; m != 0; m &= m - 1) {
                    prefix++;
                }
            }
            shell_printf("{\"try\":%u,\"dhcp_s\":%llu.%06llu,\"addr\":\"%s/%d\",",
                         (unsigned)i, (unsigned long long)(us / 1000000u),
                         (unsigned long long)(us % 1000000u), ip, prefix);
            /* Phase offsets from dhcp_start, microseconds (0 = not seen). */
            uint64_t z = d.start_us;
            shell_printf("\"discover_us\":%llu,\"offer_us\":%llu,\"request_us\":%llu,"
                         "\"ack_us\":%llu,\"bound_us\":%llu}\n",
                         (unsigned long long)(d.discover_us ? d.discover_us - z : 0),
                         (unsigned long long)(d.offer_us ? d.offer_us - z : 0),
                         (unsigned long long)(d.request_us ? d.request_us - z : 0),
                         (unsigned long long)(d.ack_us ? d.ack_us - z : 0),
                         (unsigned long long)(d.bound_us ? d.bound_us - z : 0));
        }
        return 0;
    }

    if (strcmp(argv[1], "init") == 0 || strcmp(argv[1], "start") == 0) {
        if (net_is_up()) {
            shell_printf("Network already initialized\n");
            return 0;
        }
        shell_printf("Initializing network...\n");
        if (net_init() < 0) {
            shell_printf("Network initialization failed\n");
            return -1;
        }
        shell_printf("Network initialized successfully\n");
        return 0;
    }

    if (strcmp(argv[1], "stop") == 0) {
        if (!net_is_up()) {
            shell_printf("Network already down\n");
            return 0;
        }
        /* Print the warning BEFORE actually shutting down — if this
         * was issued over telnet the user's last hope of seeing the
         * message is the queued bytes flushing before the RST goes
         * out. (Slim hope: the abort takes effect immediately, but
         * lwIP may flush queued TX before the RST. Better than nothing.) */
        shell_printf("Tearing down network. If you ran this over telnet, "
                     "your session is about to end.\n");
        net_shutdown();
        shell_printf("Network stopped\n");
        return 0;
    }

    if (strcmp(argv[1], "restart") == 0) {
        shell_printf("Restarting network. If you ran this over telnet, "
                     "your session is about to end.\n");
        if (net_is_up()) {
            net_shutdown();
        }
        shell_printf("Re-initializing network...\n");
        if (net_init() < 0) {
            shell_printf("Network re-initialization failed\n");
            return -1;
        }
        shell_printf("Network restarted\n");
        return 0;
    }

    if (strcmp(argv[1], "linklog") == 0) {
        return net_cmd_linklog(argc, argv);
    }

    if (strcmp(argv[1], "status") == 0) {
        if (!any_iface_attached()) {
            shell_printf("Network: DOWN (not initialized)\n");
            shell_printf("  Use 'net init' to initialize\n");
            return 0;
        }

        shell_printf("Network: %s\n", net_is_up() ? "UP" : "UP (no carrier)");
        int def = net_default_iface();
        shell_printf("  Default route: %s\n", def >= 0 ? net_iface_name(def) : "none");
        for (int i = 0; i < NET_MAX_IFACES; i++) {
            struct net_info info;
            if (net_get_info_if(i, &info) < 0) {
                continue;
            }
            char ip_str[16];
            net_ip_to_str(info.ip_addr, ip_str);
            shell_printf("  Interface: %s\n", net_iface_name(i));
            shell_printf("    IP Address: %s\n", ip_str);
            shell_printf("    Link: %s\n", info.link_up ? "connected" : "disconnected");
            uint64_t bus = net_get_dhcp_bound_us_if(i);
            if (bus != 0) {
                shell_printf("    DHCP bound at: %u.%06u s (boot clock)\n",
                             (unsigned)(bus / 1000000u), (unsigned)(bus % 1000000u));
            }
            /* Carrier counters (#25), for link-flap and cable tests. */
            struct net_link_stats ls;
            if (net_get_link_stats_if(i, &ls) == 0) {
                shell_printf("    Link changes: up=%u down=%u replayed=%u driver_events=%u "
                             "dhcp_restarts=%u last_ms=%u\n",
                             (unsigned)ls.up_transitions, (unsigned)ls.down_transitions,
                             (unsigned)ls.bounces_replayed, (unsigned)ls.driver_events,
                             (unsigned)ls.dhcp_carrier_restarts, (unsigned)ls.last_change_ms);
            }
            struct net_stats st;
            net_get_stats_if(i, &st);
            shell_printf("    RX %llu pkts %llu bytes (dropped %llu)  TX %llu pkts %llu bytes (errors %llu, ring-full retries %llu, no-carrier drops %llu)\n",
                         (unsigned long long)st.rx_packets, (unsigned long long)st.rx_bytes,
                         (unsigned long long)st.rx_dropped,
                         (unsigned long long)st.tx_packets, (unsigned long long)st.tx_bytes,
                         (unsigned long long)st.tx_errors, (unsigned long long)st.tx_busy,
                         (unsigned long long)st.tx_no_carrier);
        }
        return 0;
    }

    shell_printf("Unknown subcommand: %s\n", argv[1]);
    return -1;
}

/* -------------------------------------------------------------------------- */
/* Netstat Command                                                             */
/* -------------------------------------------------------------------------- */

/**
 * netstat - Display network statistics
 */
static int cmd_netstat(int argc, char *argv[]) {
    (void)argc;
    (void)argv;

    if (!net_is_up()) {
        shell_printf("Network not initialized\n");
        return -1;
    }

    struct net_stats stats;
    net_get_stats(&stats);

    shell_printf("Network Statistics:\n");
    shell_printf("  RX packets: %llu  bytes: %llu\n",
               (unsigned long long)stats.rx_packets,
               (unsigned long long)stats.rx_bytes);
    shell_printf("  TX packets: %llu  bytes: %llu\n",
               (unsigned long long)stats.tx_packets,
               (unsigned long long)stats.tx_bytes);
    shell_printf("  RX errors:  %llu  dropped: %llu  no_buffers: %llu\n",
               (unsigned long long)stats.rx_errors,
               (unsigned long long)stats.rx_dropped,
               (unsigned long long)stats.rx_no_buffers);
    shell_printf("  TX errors:  %llu\n",
               (unsigned long long)stats.tx_errors);

    struct net_watchdog_snapshot wd;
    net_watchdog_get(&wd);
    shell_printf("RX-stall watchdog:\n");
    shell_printf("  state:      %s  threshold: %u ms  idle: %u ms\n",
                 wd.alarmed ? "ALARMED" : (wd.armed ? "armed" : "disarmed"),
                 (unsigned)wd.stall_threshold_ms,
                 (unsigned)wd.ms_since_last_rx);
    shell_printf("  events:     stalls=%u  recoveries=%u\n",
                 (unsigned)wd.stall_events, (unsigned)wd.recovery_events);
    shell_printf("  pbuf pool:  %u/%u  (peak %u, alloc-err %u)   tcp pcbs: %u/%u\n",
                 (unsigned)wd.pbuf_pool_used, (unsigned)wd.pbuf_pool_avail,
                 (unsigned)wd.pbuf_pool_peak, (unsigned)wd.pbuf_pool_err,
                 (unsigned)wd.tcp_pcb_used,   (unsigned)wd.tcp_pcb_avail);
    shell_printf("  lwip heap:  %u/%u  (peak %u)\n",
                 (unsigned)wd.heap_used, (unsigned)wd.heap_avail,
                 (unsigned)wd.heap_used_peak);

    struct tcp_shell_server_stats ts;
    tcp_shell_server_get_stats(&ts);
    shell_printf("Shell-tcp sessions:\n");
    shell_printf("  opened:     %u  closed: %u  active: %u  peak: %u\n",
                 (unsigned)ts.sessions_opened, (unsigned)ts.sessions_closed,
                 (unsigned)ts.active, (unsigned)ts.peak_active);
    shell_printf("  heap delta: last=%d max=%d\n",
                 (int)ts.last_session_heap_delta_bytes,
                 (int)ts.max_session_heap_delta_bytes);
    shell_printf("  leaks:      warnings=%u  total=%u bytes\n",
                 (unsigned)ts.leak_warnings,
                 (unsigned)ts.total_suspicious_leak_bytes);

    return 0;
}

/* -------------------------------------------------------------------------- */
/* HTTP Command                                                                */
/* -------------------------------------------------------------------------- */

static int cmd_http(int argc, char *argv[])
{
    struct net_http_get_result result;
    const char *expected_sha256 = NULL;
    char resolved[VFS_MAX_PATH];
    int rc;

    if ((argc != 4 && argc != 5) || strcmp(argv[1], "get") != 0) {
        shell_printf("Usage: http get <url> <dest> [sha256]\n");
        shell_printf("  Example: http get http://10.0.2.2:8080/blob.bin /mnt/files/blob.bin\n");
        return -1;
    }
    if (argc == 5) {
        uint8_t digest[SHA256_DIGEST_LEN];
        if (net_http_parse_sha256_hex(argv[4], digest) != 0) {
            shell_printf("http: invalid sha256 digest\n");
            return -1;
        }
        expected_sha256 = argv[4];
    }
    if (!net_is_up()) {
        shell_printf("Network not initialized\n");
        return -1;
    }
    if (shell_resolve_path(argv[3], resolved, sizeof(resolved)) < 0) {
        shell_printf("http: destination path too long\n");
        return -1;
    }

    rc = net_http_get_file(argv[2], resolved, expected_sha256, &result);
    if (rc != 0) {
        shell_printf("http: fetch failed (rc=%d status=%lu result=%d lwip=%d sha256=%s)\n",
                     rc,
                     (unsigned long)result.http_status,
                     result.httpc_result,
                     result.lwip_err,
                     result.sha256_hex[0] ? result.sha256_hex : "(none)");
        const char *reason = net_http_failure_reason(&result);
        if (reason) {
            shell_printf("http: %s\n", reason);
        }
        return -1;
    }

    shell_printf("http: downloaded %lu bytes to %s (status=%lu sha256=%s)\n",
                 (unsigned long)result.bytes_received,
                 resolved,
                 (unsigned long)result.http_status,
                 result.sha256_hex);
    if (result.content_length == NET_HTTP_CONTENT_LEN_UNKNOWN && !result.hash_checked) {
        shell_printf("http: the server gave no length, so a cut-off file cannot be ruled out; "
                     "check the sha256\n");
    }
    return 0;
}

/* -------------------------------------------------------------------------- */
/* telnetd Command (Phase 3)                                                   */
/*                                                                            */
/* The `telnetd` name supersedes `tcpsh` from Phases 1-2. `tcpsh` is still    */
/* registered as an alias so existing scripts and muscle memory keep working. */
/* (sys_now() for session age display comes from arch/sys_arch.h included     */
/*  at the top of this file.)                                                 */
/* -------------------------------------------------------------------------- */

/* Parse an unsigned decimal in [0, 65535]. Returns -1 on error. */
static int parse_port(const char *s, uint16_t *out)
{
    if (!s || !*s) return -1;
    uint32_t v = 0;
    for (; *s; s++) {
        if (*s < '0' || *s > '9') return -1;
        v = v * 10 + (uint32_t)(*s - '0');
        if (v > 65535) return -1;
    }
    *out = (uint16_t)v;
    return 0;
}

/* Parse an unsigned decimal in [0, UINT32_MAX]. Returns -1 on error. */
static int parse_u32(const char *s, uint32_t *out)
{
    if (!s || !*s) return -1;
    uint64_t v = 0;
    for (; *s; s++) {
        if (*s < '0' || *s > '9') return -1;
        v = v * 10 + (uint32_t)(*s - '0');
        if (v > 0xFFFFFFFFULL) return -1;
    }
    *out = (uint32_t)v;
    return 0;
}

static void print_usage(const char *name)
{
    shell_printf("Usage: %s <start [port] | stop | status | sessions | kick <id>>\n",
                 name);
}

/* Visitor for `telnetd sessions`. Counts rows printed; also prints
 * the entry as a formatted row. */
struct sessions_visitor_ctx {
    uint32_t now;
    uint32_t count;
};

static bool sessions_visitor(const struct tcp_session_info *info, void *c)
{
    struct sessions_visitor_ctx *sv = c;
    char ip[16];
    net_ip_to_str(info->peer_ip, ip);
    uint32_t age_ms = sv->now - info->connected_at;
    shell_printf("  %3u  %-15s  %5u  %u s\n",
                 (unsigned)info->session_id, ip,
                 (unsigned)info->peer_port,
                 (unsigned)(age_ms / 1000));
    sv->count++;
    return true;
}

static int cmd_telnetd(int argc, char *argv[])
{
    const char *name = argv[0];   /* "telnetd" or "tcpsh" alias */

    if (argc < 2) {
        print_usage(name);
        return -1;
    }

    if (strcmp(argv[1], "start") == 0) {
        if (!net_is_up()) {
            shell_printf("%s: network not initialized (run `net init` first)\n",
                         name);
            return -1;
        }
        uint16_t port = 2323;
        if (argc >= 3) {
            if (parse_port(argv[2], &port) != 0) {
                shell_printf("%s: invalid port\n", name);
                return -1;
            }
        }
        int rc = tcp_shell_server_start(port);
        if (rc == 0) {
            shell_printf("%s: listening on port %u\n", name, (unsigned)port);
            return 0;
        }
        shell_printf("%s: start failed (%d)\n", name, rc);
        return rc;
    }

    if (strcmp(argv[1], "stop") == 0) {
        if (!tcp_shell_server_running()) {
            shell_printf("%s: not running\n", name);
            return 0;
        }
        tcp_shell_server_stop();
        shell_printf("%s: stopped\n", name);
        return 0;
    }

    if (strcmp(argv[1], "status") == 0) {
        if (tcp_shell_server_running()) {
            shell_printf("%s: running on port %u — accepted=%u active=%u max=%u\n",
                         name,
                         (unsigned)tcp_shell_server_port(),
                         (unsigned)tcp_shell_server_accepted(),
                         (unsigned)shell_io_tcp_active_count(),
                         (unsigned)MAX_TCP_SHELL_SESSIONS);
        } else {
            shell_printf("%s: stopped\n", name);
        }
        return 0;
    }

    if (strcmp(argv[1], "sessions") == 0) {
        if (!tcp_shell_server_running()) {
            shell_printf("%s: not running\n", name);
            return 0;
        }
        shell_printf("   ID  Peer IP          Port  Connected\n");
        shell_printf("  ---  ---------------  ----  ---------\n");
        struct sessions_visitor_ctx sv = { .now = sys_now(), .count = 0 };
        shell_io_tcp_foreach(sessions_visitor, &sv);
        if (sv.count == 0) {
            shell_printf("  (no active sessions)\n");
        }
        return 0;
    }

    if (strcmp(argv[1], "kick") == 0) {
        if (argc < 3) {
            shell_printf("Usage: %s kick <session-id>\n", name);
            return -1;
        }
        uint32_t id = 0;
        if (parse_u32(argv[2], &id) != 0) {
            shell_printf("%s: invalid session id\n", name);
            return -1;
        }
        if (shell_io_tcp_kick(id)) {
            shell_printf("%s: kicked session %u\n", name, (unsigned)id);
            return 0;
        }
        shell_printf("%s: no active session with id %u\n", name, (unsigned)id);
        return -1;
    }

    shell_printf("%s: unknown subcommand '%s'\n", name, argv[1]);
    print_usage(name);
    return -1;
}

/* -------------------------------------------------------------------------- */
/* iperf3 server (#25)                                                         */
/* -------------------------------------------------------------------------- */

/* Print bytes over microseconds as Mbit/s with one decimal. */
static void print_mbits(uint64_t bytes, uint64_t us)
{
    if (us == 0) {
        shell_printf("0.0");
        return;
    }
    uint64_t tenths = bytes * 80u / us;   /* bits/us = Mbit/s; x10 */
    shell_printf("%llu.%llu", (unsigned long long)(tenths / 10),
                 (unsigned long long)(tenths % 10));
}

static void iperf3d_print_status(void)
{
    struct iperf3d_status st;
    iperf3d_get_status(&st);
    if (!st.listening) {
        shell_printf("iperf3d: stopped\n");
    } else {
        shell_printf("iperf3d: listening on port %u, %s\n", (unsigned)st.port,
                     st.test_active ? "test running" : "idle");
    }
    shell_printf("  tests completed=%u failed=%u denied=%u\n",
                 (unsigned)st.tests_completed, (unsigned)st.tests_failed,
                 (unsigned)st.clients_denied);
    if (st.tests_completed > 0 || st.tests_failed > 0) {
        shell_printf("  last: %llu bytes in %llu us (", (unsigned long long)st.last_bytes,
                     (unsigned long long)st.last_us);
        print_mbits(st.last_bytes, st.last_us);
        shell_printf(" Mbit/s) retransmits=%llu udp_lost=%lld/%lld cpu=%u.%03u%%%s%s\n",
                     (unsigned long long)st.last_retransmits,
                     (long long)st.last_udp_lost, (long long)st.last_udp_packets,
                     (unsigned)(st.last_cpu_milli / 1000), (unsigned)(st.last_cpu_milli % 1000),
                     st.last_error ? " error: " : "",
                     st.last_error ? st.last_error : "");
    }
}

static int iperf3d_do_start(const char *name, uint16_t port)
{
    if (!any_iface_attached()) {
        shell_printf("%s: network not initialized (run `net init` first)\n", name);
        return -1;
    }
    int rc = iperf3d_start(port);
    if (rc != 0) {
        shell_printf("%s: start failed (%s)\n", name, net_strerror(rc));
        return -1;
    }
    shell_printf("%s: listening on port %u\n", name, (unsigned)(port ? port : 5201));
    return 0;
}

/* iperf3d start [port] | stop | status */
static int cmd_iperf3d(int argc, char *argv[])
{
    if (argc >= 2 && strcmp(argv[1], "start") == 0) {
        uint16_t port = 0;
        if (argc >= 3 && parse_port(argv[2], &port) != 0) {
            shell_printf("iperf3d: invalid port\n");
            return -1;
        }
        return iperf3d_do_start("iperf3d", port);
    }
    if (argc >= 2 && strcmp(argv[1], "stop") == 0) {
        iperf3d_stop();
        shell_printf("iperf3d: stopped\n");
        return 0;
    }
    if (argc >= 2 && strcmp(argv[1], "status") == 0) {
        iperf3d_print_status();
        return 0;
    }
    shell_printf("Usage: iperf3d <start [port] | stop | status>\n");
    return -1;
}

/* iperf3 -s [-p port] — the stock spelling of `iperf3d start`. */
static int cmd_iperf3(int argc, char *argv[])
{
    bool server = false;
    uint16_t port = 0;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-s") == 0 || strcmp(argv[i], "--server") == 0) {
            server = true;
        } else if ((strcmp(argv[i], "-p") == 0 || strcmp(argv[i], "--port") == 0) &&
                   i + 1 < argc) {
            if (parse_port(argv[++i], &port) != 0) {
                shell_printf("iperf3: invalid port\n");
                return -1;
            }
        } else if (strcmp(argv[i], "-D") == 0 || strcmp(argv[i], "-1") == 0) {
            /* daemon / one-off: the server always runs in the background */
        } else {
            shell_printf("iperf3: only the server is built in: iperf3 -s [-p port]\n");
            return -1;
        }
    }
    if (!server) {
        shell_printf("Usage: iperf3 -s [-p port]   (see also: iperf3d status|stop)\n");
        return -1;
    }
    return iperf3d_do_start("iperf3", port);
}

/* -------------------------------------------------------------------------- */
/* Bulk transfer (#25)                                                         */
/* -------------------------------------------------------------------------- */

#if defined(PLATFORM_JETSON_ORIN_NANO)
#define BULK_DEFAULT_MIB 1024u
#else
#define BULK_DEFAULT_MIB 64u
#endif

static void bulk_print_status(void)
{
    struct bulk_status st;
    bulk_get_status(&st);
    shell_printf("bulk: %s", bulk_state_name(st.state));
    if (st.listening) {
        shell_printf(", listening on port %u", (unsigned)st.port);
    }
    shell_printf(", store %llu MiB\n", (unsigned long long)(st.capacity >> 20));
    shell_printf("  to-DUT: %llu bytes, hashed %llu, %llu us (",
                 (unsigned long long)st.stored, (unsigned long long)st.hashed,
                 (unsigned long long)st.rx_us);
    print_mbits(st.stored, st.rx_us);
    shell_printf(" Mbit/s) sha256 %s\n", st.sha256_hex[0] ? st.sha256_hex : "-");
    if (st.rx_cpu_valid) {
        shell_printf("  to-DUT CPU: cpu0 %u.%u%%, all CPUs %u.%u%% of one CPU\n",
                     (unsigned)(st.rx_cpu0_permille / 10), (unsigned)(st.rx_cpu0_permille % 10),
                     (unsigned)(st.rx_cpuall_permille / 10), (unsigned)(st.rx_cpuall_permille % 10));
    } else {
        shell_printf("  to-DUT CPU: n/a\n");
    }
    shell_printf("  from-DUT: %llu bytes acked, %llu us (",
                 (unsigned long long)st.sent, (unsigned long long)st.tx_us);
    print_mbits(st.sent, st.tx_us);
    shell_printf(" Mbit/s)\n");
    if (st.error) {
        shell_printf("  error: %s\n", st.error);
    }
}

/* bulk listen [MiB] [port] | send <ip> [port] | status | stop | free */
static int cmd_bulk(int argc, char *argv[])
{
    if (argc >= 2 && strcmp(argv[1], "listen") == 0) {
        if (!any_iface_attached()) {
            shell_printf("bulk: network not initialized (run `net init` first)\n");
            return -1;
        }
        uint32_t mib = BULK_DEFAULT_MIB;
        uint16_t port = 0;
        if (argc >= 3 && parse_u32(argv[2], &mib) != 0) {
            shell_printf("bulk: invalid size '%s' (MiB)\n", argv[2]);
            return -1;
        }
        if (argc >= 4 && parse_port(argv[3], &port) != 0) {
            shell_printf("bulk: invalid port\n");
            return -1;
        }
        /* One 2 MiB block more than asked, so a transfer of exactly the
         * requested size fits with room to detect an overrun. */
        int rc = bulk_listen(((uint64_t)mib << 20) + BULK_CHUNK_BYTES, port);
        if (rc != 0) {
            shell_printf("bulk: listen failed (%s)\n", net_strerror(rc));
            return -1;
        }
        bulk_print_status();
        return 0;
    }
    if (argc >= 3 && strcmp(argv[1], "send") == 0) {
        uint32_t ip;
        uint16_t port = 0;
        if (net_str_to_ip(argv[2], &ip) < 0) {
            shell_printf("bulk: invalid IP address: %s\n", argv[2]);
            return -1;
        }
        if (argc >= 4 && parse_port(argv[3], &port) != 0) {
            shell_printf("bulk: invalid port\n");
            return -1;
        }
        int rc = bulk_send_start(ip, port);
        if (rc != 0) {
            shell_printf("bulk: send failed (%s)\n", net_strerror(rc));
            return -1;
        }
        shell_printf("bulk: sending to %s:%u (see `bulk status`)\n", argv[2],
                     (unsigned)(port ? port : BULK_TX_PORT));
        return 0;
    }
    if (argc >= 2 && strcmp(argv[1], "status") == 0) {
        bulk_print_status();
        return 0;
    }
    if (argc >= 2 && strcmp(argv[1], "stop") == 0) {
        bulk_xfer_stop();
        shell_printf("bulk: stopped\n");
        return 0;
    }
    if (argc >= 2 && strcmp(argv[1], "free") == 0) {
        int rc = bulk_free();
        if (rc != 0) {
            shell_printf("bulk: listener stopped, store kept (%s)\n", net_strerror(rc));
            return -1;
        }
        shell_printf("bulk: store released\n");
        return 0;
    }
    shell_printf("Usage: bulk <listen [MiB] [port] | send <ip> [port] | status | stop | free>\n");
    shell_printf("  listen: receive on TCP 5002 into RAM, reply \"<sha256> <bytes>\"\n");
    shell_printf("  send:   send the stored bytes to <ip>:5003\n");
    return -1;
}

/* -------------------------------------------------------------------------- */
/* Command Registration                                                        */
/* -------------------------------------------------------------------------- */

/* Command definitions. `tcpsh` is an alias for the Phase-1/2-era name
 * and dispatches through the same handler as `telnetd`; the handler
 * uses argv[0] for its "Usage:" / status prefix so either name
 * produces self-consistent output. */
/* Convention (see kernel/src/shell.c): grouped by category, alphabetized
 * within. All entries are NETWORK. */
static const shell_cmd_t net_commands[] = {
    {"bulk",     cmd_bulk,     "Raw-TCP bulk transfer (listen|send|status|stop|free)", true,  SHELL_CAT_NETWORK},
    {"http",     cmd_http,     "HTTP client (get <url> <dest>)",                       true,  SHELL_CAT_NETWORK},
    {"ifconfig", cmd_ifconfig, "Network interface config ([eth0|usb0] ...)",           true,  SHELL_CAT_NETWORK},
    {"iperf3",   cmd_iperf3,   "iperf3 server (iperf3 -s [-p port])",                  true,  SHELL_CAT_NETWORK},
    {"iperf3d",  cmd_iperf3d,  "iperf3 server control (start|stop|status)",            true,  SHELL_CAT_NETWORK},
    {"net",      cmd_net,      "Network control (init/status)",                        true,  SHELL_CAT_NETWORK},
    {"netstat",  cmd_netstat,  "Network statistics",                                   false, SHELL_CAT_NETWORK},
    {"ping",     cmd_ping,     "Send ICMP echo request",                               true,  SHELL_CAT_NETWORK},
#if defined(NET_SSHD)
    /* Serial console only (#1518): the handlers refuse every other session. */
    {"adduser",  cmd_adduser,  "Add SSH user, console only (adduser <name> <password>)", true,  SHELL_CAT_NETWORK},
    {"deluser",  cmd_deluser,  "Remove SSH user, console only (deluser <name>)",         true,  SHELL_CAT_NETWORK},
    {"passwd",   cmd_passwd,   "Change SSH password, console only (passwd <name> <new>)", true, SHELL_CAT_NETWORK},
    {"sshd",     cmd_sshd,     "SSH daemon (start|stop|status|fingerprint|regenerate-host-key)", true, SHELL_CAT_NETWORK},
    {"whoami",   cmd_whoami,   "Print current user (console / ssh)",                   false, SHELL_CAT_NETWORK},
#endif
    {"tcpsh",    cmd_telnetd,  "Alias for telnetd (legacy name)",                      true,  SHELL_CAT_NETWORK},
    {"telnetd",  cmd_telnetd,  "Telnet shell daemon (start|stop|status|sessions|kick)", true,  SHELL_CAT_NETWORK},
};

/**
 * Register network shell commands
 *
 * Called during shell initialization to add network commands.
 */
void net_shell_init(void) {
    for (size_t i = 0; i < sizeof(net_commands) / sizeof(net_commands[0]); i++) {
        shell_register_command(&net_commands[i]);
    }
}
