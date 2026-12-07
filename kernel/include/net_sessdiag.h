/*
 * net_sessdiag.h — per-session resource counters for the network shells (#1392).
 *
 * One snapshot of everything a TCP shell or SSH session takes and must give
 * back when it closes: a shell_session pool slot, a task slot, a
 * shell_io_tcp context or sshd connection slot, lwIP PCBs, segments and
 * pbufs, and heap. `net sessdiag` prints it as one line; a leak shows as a
 * count that does not return to its baseline after a session closes.
 */
#ifndef NET_SESSDIAG_H
#define NET_SESSDIAG_H

#include <stdint.h>

struct net_sessdiag {
    uint32_t sess_in_use;      /* shell_session pool slots in use */
    uint32_t sess_max;         /* MAX_TCP_SHELL_SESSIONS */
    uint32_t tasks_live;       /* task slots holding a non-terminated task */
    uint32_t tasks_ready;
    uint32_t tasks_blocked;
    uint32_t tasks_running;
    uint32_t tasks_terminated; /* slots still holding a terminated task */
    uint32_t tasks_max;        /* MAX_TASKS */
    uint32_t shell_tasks;      /* live tasks named shell-tcp* or sshd-* */
    uint32_t max_task_id;      /* highest id among live tasks */
    uint32_t bind_refused;     /* shell_session_bind calls not recorded */
    uint32_t tcpio_active;     /* shell_io_tcp contexts in use */
    uint32_t telnet_accepted;  /* telnetd sessions accepted since start */
    uint32_t sshd_active;      /* sshd connection slots in use (0 without NET_SSHD) */
    uint32_t sshd_accepted;
    uint32_t tcp_pcb_used;     /* lwIP MEMP_TCP_PCB in use */
    uint32_t tcp_seg_used;     /* lwIP MEMP_TCP_SEG in use */
    uint32_t pbuf_pool_used;   /* lwIP MEMP_PBUF_POOL in use */
    uint32_t lwip_heap_used;   /* lwip_stats.mem.used */
    uint64_t rust_heap_used;   /* bytes */
    uint64_t free_pages;       /* PMM free pages */
};

/* Fill `out`. Safe from any task; takes no lock beyond what the
 * individual counters take. */
void net_sessdiag_snapshot(struct net_sessdiag *out);

#endif /* NET_SESSDIAG_H */
