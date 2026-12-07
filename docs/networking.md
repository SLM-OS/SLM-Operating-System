# Networking

TCP/IP networking support using lwIP with pluggable NIC drivers.

**Status:** Implemented on QEMU (ARM64 + x86-64); hardware platforms pending real NIC drivers.

---

## Overview

SLM-OS includes a networking subsystem that provides TCP/IP connectivity via the lwIP TCP/IP stack. A lightweight `net_driver` abstraction decouples the lwIP netif adapter from any specific hardware driver, letting each platform register its own NIC at boot time.

```
┌─────────────────────────────────────────────────────────────┐
│  Shell Commands: ping, ifconfig, netstat, net              │
├─────────────────────────────────────────────────────────────┤
│  lwIP TCP/IP Stack                                          │
│  - ICMP (ping), TCP, UDP, DHCP                              │
├─────────────────────────────────────────────────────────────┤
│  lwip_slm.c (SLM-OS wrapper)                                │
│  - sys_arch.c: critical sections, timers                    │
│  - netif adapter: bridges lwIP to struct net_driver         │
├─────────────────────────────────────────────────────────────┤
│  net_driver abstraction (kernel/include/net_driver.h)       │
│  - Platform registers driver via net_register_driver()      │
├─────────────────────────────────────────────────────────────┤
│  Drivers (one per platform)                                 │
│  - QEMU ARM64: virtio_net.c (MMIO @ 0x0A000000)             │
│  - x86-64:     virtio_net_pci.c (PCI, BAR-mapped regs)      │
└─────────────────────────────────────────────────────────────┘
```

---

## Configuration

### lwIP Settings

The lwIP stack is configured in `kernel/include/lwipopts.h`:

| Option | Value | Description |
|--------|-------|-------------|
| `NO_SYS` | 1 | Single-threaded, polled mode |
| `MEM_SIZE` | 256 KB / 4 MB | Heap for TCP send/retransmit buffers, ARP queues, HTTP/DNS state. RX no longer draws from this heap (uses `PBUF_POOL`). |
| `PBUF_POOL_SIZE` | 64 / 1024 | Number of receive packet buffers (chained for frames > 1536 B) |
| `PBUF_POOL_BUFSIZE` | 1536 | Size of each packet buffer |
| `TCP_MSS` | 1460 | TCP maximum segment size (Ethernet MTU − headers) |
| `TCP_WND` | 32×MSS (~46 KB) / 720×MSS (1,051,200 B) | Per-connection receive window. Bumped from 4×MSS in #581; gigabit profile: >= 1 MiB with RFC 7323 scaling (shift 5), line rate up to ~8 ms RTT |
| `TCP_SND_BUF` | 32×MSS / 720×MSS | Per-connection send buffer |
| `LWIP_TCP_TIMESTAMPS` | 0 / 1 | RFC 7323 timestamps with PAWS (SLM-OS patch, see below) |
| `TCP_OOSEQ_MAX_PBUFS` | none / 768 | Cap on out-of-order pbufs per connection, so reordering cannot take the whole pool |
| `TCP_SND_QUEUELEN` | 2×`TCP_SND_BUF`/MSS (64 / 1440) | Per-connection in-flight pbuf queue (lwIP guidance) |
| `MEMP_NUM_PBUF` | = `TCP_SND_QUEUELEN` | One reference pbuf per zero-copy `tcp_write` segment |
| `MEMP_NUM_TCP_SEG` | `TCP_SND_QUEUELEN` + 64 | Total TCP segment-buffer pool |
| `LWIP_NETIF_TX_SINGLE_PBUF` | 1 / 0 | Gigabit profile lets `tcp_write` reference long-lived buffers (no copy inside lwIP) |
| `LWIP_TCP_SACK_OUT` | 0 / 1 | Receive-side SACK in the gigabit profile |
| `LWIP_SINGLE_NETIF` | 0 | eth0 and usb0 can be up together (#25) |
| `LWIP_HAVE_LOOPIF` / `LWIP_NETIF_LOOPBACK` | 1 / 1 | `lo` (127.0.0.1) for on-board TCP; `net_poll` calls `netif_poll_all()` to deliver looped packets; `LWIP_LOOPBACK_MAX_PBUFS` 64 (#1347) |
| `LWIP_CHECKSUM_CTRL_PER_NETIF` | 1 | Checksum offload per netif, from `net_driver.features` |
| `MEMP_NUM_TCP_PCB` | 32 | Active + TIME_WAIT TCP control blocks |
| `LWIP_TCP` | 1 | Enable TCP support |
| `LWIP_UDP` | 1 | Enable UDP support |
| `LWIP_ICMP` | 1 | Enable ICMP (ping) support |
| `LWIP_DHCP` | 1 | Enable DHCP client |
| `LWIP_SOCKET` | 0 | Disable BSD sockets (raw API only) |
| `LWIP_NETCONN` | 0 | Disable netconn API |

Where two values are given, the first is the default profile (Pi 5,
x86-64; the pre-#25 values) and the second the gigabit profile (Jetson,
QEMU virt). Every throughput knob is an `SLM_NET_*` macro at the top of
`lwipopts.h` and can be overridden with `-D`; see "Throughput tuning".

**RX path memory model:** every received Ethernet frame allocates from
`PBUF_POOL` rather than the lwip heap. The 64-slot pool (≈ 96 KB BSS)
absorbs RX bursts without competing with TCP send buffers, ARP queues,
or DNS state on the shared heap. See `kernel/net/lwip_slm.c` and
issue #581 for the prior heap-exhaustion stall.

### Default IP Configuration

QEMU user-mode networking provides:

| Parameter | Value |
|-----------|-------|
| IP Address | 10.0.2.15 |
| Netmask | 255.255.255.0 |
| Gateway | 10.0.2.2 |
| DNS | 10.0.2.3 |

The gateway (10.0.2.2) is the host machine from the VM's perspective.

### Auto-DHCP at Boot

The `NET_DHCP_AT_BOOT` CMake option (default ON) makes `net_init()`
call `dhcp_start()` before returning, so the system comes up with a
DHCP-assigned address without a manual `ifconfig dhcp` invocation.

Behavior:
- Non-blocking: lwIP runs DISCOVER/OFFER/REQUEST/ACK in the background
  while `net_poll()` drives the timers.
- Timeout: if no DHCP server responds within `dhcp_timeout_ms`
  (`NET_DHCP_TIMEOUT_DEFAULT_MS` = 10 s at compile time, runtime-
  adjustable via `net_set_dhcp_timeout_ms()`), the system stops DHCP
  and falls back to the interface's static configuration: the last
  non-zero address set with `net_set_static_ip_if()` (`ifconfig <if>
  <addr>`), else the attach-time placeholder in the interface table
  (eth0/usb0, below) (#1385; before, a set address was not kept as the
  fallback, so usb0 fell back to 0.0.0.0). `net_get_static_fallback_if()`
  reads it. The fallback lasts until the interface is re-attached:
  `net restart` resets it to the placeholder.
- Status: `struct net_info.dhcp_status` reports DISABLED, PENDING,
  BOUND, or FAILED. `ifconfig` prints this as `DHCP(bound)` etc.

Override with `-DNET_DHCP_AT_BOOT=OFF` to restore the previous
manual-`ifconfig dhcp` behavior.

**Runtime DHCP API** (primarily for tests and diagnostics):

| Function | Purpose |
|---|---|
| `net_set_dhcp_timeout_ms(ms)` | Override the bind timeout at runtime. Accepts 0 for immediate fallback (tests). |
| `net_get_dhcp_timeout_ms()` | Query the current timeout. |
| `net_dhcp_check_timeout()` | Run the fallback check directly. Returns 1 if fallback fired, 0 otherwise. Used by tests to deterministically trigger `NET_DHCP_FAILED` without racing the recv path. |
| `net_get_dhcp_bind_count()` | Number of distinct DHCP-bound transitions since boot. Increments on every false→true edge of `dhcp_supplied_address()`, i.e. every fresh bind after DISCOVER/OFFER/REQUEST/ACK. Used by tests (#201) to verify the bind announcement fired. |

When DHCP binds successfully, `net_poll()` detects the transition and
logs `[INFO] DHCP bound: IP=... GW=... Mask=...` once per bind. This
saves the user from running `ifconfig` after boot just to discover the
DHCP-assigned address.

---

## Shell Commands

### net

Initialize or query network status.

```
SLM-OS> net init
Initializing network...
Network initialized successfully

SLM-OS> net status
Network: UP
  Default route: eth0
  Interface: eth0
    IP Address: 10.0.2.15
    Link: connected
    Link changes: up=0 down=0 replayed=0 driver_events=0 dhcp_restarts=0 last_ms=0
    RX 412 pkts 51230 bytes (dropped 0)  TX 380 pkts 40112 bytes (errors 0, ring-full retries 0)
```

One `Interface:` block per attached interface (eth0, usb0).

`net restart` runs `net_shutdown()` then `net_init()`. Every listening
service is released by its own owner and comes back on the same port
after the re-init (#1415):

```
[INFO] net: telnetd listening again on port 2323
[INFO] net: iperf3d listening again on port 5201
[INFO] net: sshd listening again on port 2222
```

The owners are the rows of `net_listen_services[]` in
`kernel/net/lwip_slm.c`: telnetd, telemetryd, iperf3d, bulk (released, not
restored: a transfer re-arms it) and sshd (NET_SSHD builds). `net_shutdown`
records which of them were running and on which port, calls each row's
release function, and aborts the active and TIME-WAIT connections; `net_init`
then restarts the recorded ones. A listening pcb that no row owns is left open
with a `listen pcb on port N has no owner row` warning
(`net_shutdown_unowned_listeners()` counts them): only the code that holds a
pcb may free it. A new listening service adds a row. A service stopped
while the network is down (after `net_shutdown`, or after a `net_init` that
failed) is still restarted by the next successful `net_init`, because its
stop finds no listener and the recorded port stays. To keep it down, stop
it again after the restart.

Before #1415 `net_shutdown` closed every listening pcb itself, sshd's
included, while sshd kept the pointer. The next listener created took the
same memp slot (iperf3d's, in the lab), so `sshd stop` closed that one:
after a reinit, port 2222 refused connections, and after `sshd stop` and
`sshd start` iperf3d still reported `listening on port 5201` while 5201
refused.

`net sessdiag` prints one line of per-session resource counters for the
network shells (telnetd and sshd), for checking that a closed session
gives everything back:

```
sessdiag: sess=1/16 tasks=11/64 ready=3 blocked=2 running=6 terminated=0 shell_tasks=1 max_task_id=513 bind_refused=0 tcpio=1 telnet_acc=501 sshd=0 sshd_acc=0 tcp_pcb=1 tcp_seg=0 pbuf_pool=0 lwip_heap=144 rust_heap=4096 free_pages=904502
```

`sess` is the shared shell-session pool, `tasks` the task table (live
and by state), `shell_tasks` the live `shell-tcp*`/`sshd-*` tasks,
`tcpio` the telnet I/O contexts (a closed one stays for 1.5 s while its
heap delta settles), `tcp_pcb`/`tcp_seg`/`pbuf_pool` lwIP's pools,
`lwip_heap` and `rust_heap` bytes in use and `free_pages` the PMM.
`bind_refused` counts session tasks the per-task session map could not
record. Until #1392 the map was indexed by task id, so once ids passed
`MAX_TASKS` (64; about 51 sessions after boot, or one session after a
`coherency litmus`, #1351) every new session task stayed on the console:
its banner went to the UART, it read UART input beside the serial shell,
and the network shells stopped answering. The map is indexed by task
slot now and `bind_refused` should stay 0.

### ping

Send ICMP echo requests to a remote host.

```
SLM-OS> ping 10.0.2.2
PING 10.0.2.2: 4 packets
Reply from 10.0.2.2: seq=1 time=1 ms
Reply from 10.0.2.2: seq=2 time=0 ms
Reply from 10.0.2.2: seq=3 time=0 ms
Reply from 10.0.2.2: seq=4 time=0 ms

--- 10.0.2.2 ping statistics ---
4 packets transmitted, 4 received, 0% packet loss
rtt min/avg/max = 0/0/1 ms

SLM-OS> ping 10.0.2.2 2
PING 10.0.2.2: 2 packets
Reply from 10.0.2.2: seq=1 time=0 ms
Reply from 10.0.2.2: seq=2 time=0 ms

--- 10.0.2.2 ping statistics ---
2 packets transmitted, 2 received, 0% packet loss
rtt min/avg/max = 0/0/0 ms
```

### ifconfig

Display or configure network interface. With auto-DHCP at boot, the
default output shows the DHCP-bound state:

```
SLM-OS> ifconfig
eth0: flags=UP,DHCP(bound),DEFAULT
     ether 52:54:00:12:34:56
     inet 10.0.2.15  netmask 255.255.255.0
     gateway 10.0.2.2

SLM-OS> ifconfig dhcp
DHCP enabled on eth0

SLM-OS> ifconfig usb0 192.168.1.100 255.255.255.0 192.168.1.1
IP set to 192.168.1.100 on usb0
```

`ifconfig` lists every attached interface; `ifconfig <if>` shows one.
`dhcp` and the static form take an optional interface name first and
otherwise act on the primary (default-route) interface. `DEFAULT` marks
the default-route interface. Before #25 the single interface was named
`sl0`.

The DHCP status label on line one is one of:
- `DHCP(bound)` — DHCP server answered, this IP is a lease
- `DHCP(pending)` — DHCP started, no offer yet (normal during boot)
- `DHCP(failed)` — DHCP timed out, fell back to static IP
- `STATIC` — DHCP disabled or never started

### netstat

Display network statistics.

```
SLM-OS> netstat
Network Statistics:
  RX packets: 42  bytes: 6048
  TX packets: 38  bytes: 3192
  RX errors:  0  dropped: 0  no_buffers: 0
  TX errors:  0
```

Counter semantics:
- `errors` — protocol/format errors seen by the driver during TX/RX
- `dropped` — packets that reached lwIP but couldn't be enqueued (pbuf alloc failed, or lwIP netif input rejected the packet)
- `no_buffers` — the NIC driver couldn't post a fresh RX descriptor after recv (virtqueue descriptor pool exhausted under burst). Nonzero here indicates sustained traffic overrunning the 16-buffer default pool.

### telnetd

Multi-session TCP shell — start the listener, then connect with
`nc localhost 2323` or `telnet localhost 2323` from the host.
`tcpsh` is a deprecated alias kept for backward compatibility.

```
SLM-OS> telnetd start
[TCPSH] Listening on 0.0.0.0:2323 (unauthenticated — trusted networks only)
telnetd: listening on port 2323

SLM-OS> telnetd status
telnetd: running on port 2323 — accepted=0 active=0 max=16

SLM-OS> telnetd sessions
   ID  Peer IP          Port  Connected
  ---  ---------------  ----  ---------
    1  10.0.2.2         40876  5 s

SLM-OS> telnetd kick 1
telnetd: kicked session 1

SLM-OS> telnetd stop
telnetd: stopped
```

The TCP shell uses the lwIP raw callback API (required because the
port builds with `NO_SYS=1` / `LWIP_SOCKET=0`). Pi 5 and Jetson
lab/demo builds default `NET_TELNETD_AUTOSTART=ON`; other platforms
still need an explicit `-DNET_TELNETD_AUTOSTART=ON` plus
`/etc/telnetd.conf` in the VFS to bring the daemon up automatically at
boot. See
`docs/shell.md` § Multi-Session Shell and
`docs/archive/plans/multi-session-shell-plan.md` for the architecture.

### telemetryd

Push-only TCP server on port 2325 that bridges the in-process `tel.*`
msg_router topics out to the network. A host-side monitor subscribes
once and reads newline-terminated samples; no shell semantics, no
authentication. Same trust-the-LAN posture as `telnetd`.

```
SLM-OS> telemetry server start
[TELD] Listening on 0.0.0.0:2325 (telemetry feed)
telemetry server: listening on port 2325

SLM-OS> telemetry server status
telemetry server: running on port 2325 — active=1 opened=1 closed=0 rejects=0
  samples dequeued=12 delivered=12 dropped=0
```

From the host:

```
$ nc 10.0.2.15 2325
# SLM-OS telemetryd v1
# subscribe with: SUB <pattern>
# default filter: tel.*
tel.cpu seq=1 ts=120000 c0=42 c1=99 c2=18 c3=7
tel.stl seq=2 ts=120000 att=12 ok=11 stl=0 emp=1 fll=0
tel.mem seq=3 ts=120000 fp=10240 tp=12000 wev=0 xev=0
tel.aix seq=4 ts=120010 p=m c=2 pa=1 pe=0 dt=8421 fb=0
tel.inf seq=5 ts=120031 dt=42 ok=1
tel.evi seq=6 ts=120052 dt=87 fb=0
SUB tel.evi
# filter=tel.evi
tel.evi seq=7 ts=120120 dt=63 fb=0
BYE
```

Six topics share the `tel.*` namespace:
- **Event-driven** (publish on each occurrence): `tel.evi` (eviction decision / re-fault), `tel.inf` (inference call), `tel.aix` (AI scheduler decision — only when an AI policy is active).
- **Periodic** (1 Hz from `net_poll`): `tel.cpu` (per-CPU load%), `tel.stl` (work-stealing deltas), `tel.mem` (memory pressure + eviction-count deltas).

`SUB <pattern>` re-sets the per-client glob filter on the same
connection (default `tel.*`); `BYE` closes gracefully. Slow-client
back-pressure is per-client drop-oldest with line alignment — the
publisher is never stalled. Build with `-DNET_TELEMETRYD_AUTOSTART=ON`
to bring the listener up at boot. See
`docs/design/admin-telemetry-suite.md` §7.1 for the per-topic payload
field reference and §7.4 for the architecture and wire-format spec.

---

## Implementation

### Files

| File | Purpose |
|------|---------|
| `kernel/include/net.h` | Public network API |
| `kernel/include/net_driver.h` | Driver abstraction (`struct net_driver`) |
| `kernel/include/lwipopts.h` | lwIP configuration |
| `kernel/include/virtio.h` | VirtIO MMIO definitions |
| `kernel/include/virtio_net.h` | VirtIO-Net MMIO driver API |
| `kernel/drivers/virtio_net.c` | VirtIO-Net MMIO driver (QEMU ARM64) |
| `kernel/drivers/virtio_net_pci.c` | VirtIO-Net PCI driver (x86-64) |
| `kernel/net/lwip_slm.c` | lwIP wrapper, netif, driver registration |
| `kernel/net/sys_arch.c` | lwIP OS abstraction (sys_now, IRQ-safe locks) |
| `kernel/src/net_shell.c` | Shell commands |
| `kernel/tests/test_net.c` | Network tests |

### Driver Abstraction

Each platform implements a `struct net_driver` and registers it during kernel init:

```c
struct net_driver {
    const char *name;
    int  (*init)(void);
    int  (*send)(const void *buf, size_t len);  /* async submit */
    int  (*recv)(void *buf, size_t max_len);
    void (*get_mac)(uint8_t mac[6]);
    bool (*link_status)(void);
    void (*tx_reap)(void);                       /* called from net_poll */
};

void net_register_driver(const struct net_driver *drv);
```

`net_init()` calls the registered driver's `init()` function; the lwIP netif
adapter (`lwip_slm.c`) funnels all packet I/O through the driver ops. Adding
a new NIC driver means writing one C file that exports a `net_driver` and
calling `net_register_driver()` before `net_init()` — no changes to lwIP
integration are required.

**TX is asynchronous** (#204): `send()` submits a packet by allocating a slot
from the driver's TX buffer pool, copying the data, queuing a descriptor on
the TX virtqueue, kicking the device, and returning. It does **not** spin
waiting for the device to ack. Returns:

- `0` — submitted; the caller may free the input buffer
- `NET_E_BUSY` — TX pool exhausted (all slots in flight); caller should
  retry after `net_poll()` runs
- `NET_E_TOO_LARGE` — packet exceeds 1514 bytes
- other `NET_E_*` — see Error codes table in API Reference

Completion happens later when `net_poll()` calls `tx_reap()`, which drains
the TX used ring and frees the pool slots. Drivers that complete TX
synchronously (e.g. an in-driver IRQ handler that clears the slot) may
leave `tx_reap` NULL; the polling fallback only runs when it's set.

**Carrier (link) handling** (#25; the contract text is in
`kernel/include/net_driver.h`):

- `init()` must not wait for carrier or autonegotiation. A boot with no
  cable gets a working netif with the link down; auto-DHCP is deferred
  until the first link up and never blocks the shell.
- `link_status()` runs on every `net_poll()` under the lwIP core lock
  (IRQs off): cheap, non-blocking, no UART, and no MMIO of a block that
  may be unpowered. A value cached by the IRQ handler or the driver's own
  PHY poll is the expected implementation.
- `net_driver_link_event(bool up)` is optional: a driver calls it from any
  context (IRQ handler included) after updating the value `link_status()`
  returns. It only updates atomics. When carrier drops and returns between
  two polls, the level reads "up" both times; the latched down event makes
  `net_poll()` replay the down + up pair, so lwIP re-confirms a bound lease
  (DHCP REBOOT) and a mid-discovery DHCP restarts.
- On carrier down: netif link down; DHCP still discovering is paused (its
  fallback timer stops); a bound lease is kept. On carrier up: netif link
  up; a bound lease is re-confirmed with a fresh fallback budget (without
  it, a lease held longer than the DHCP timeout fell back to the static
  address on the first poll after a flap); paused or deferred DHCP starts;
  DHCP that had timed out to the static fallback is restarted
  (`net_set_static_ip()` cancels that).
- Counters: `net_get_link_stats()`; `net status` prints them on a
  `Link changes:` line. Tests: `kernel/tests/test_net_link.c` (fake driver
  with a link-change "IRQ").

The TX buffer pool is sized to allow multiple in-flight packets (currently
16 in both VirtIO drivers — adjustable per driver). Bursts up to that depth
submit without blocking; sustained traffic above that depth surfaces as
`NET_E_BUSY` from `send()`. The retry behaviour depends on the caller:

- **TCP** (via lwIP) — the packet sits in the TCP retransmit queue and
  `tcp_slowtmr()` re-invokes `linkoutput` after the retransmit interval.
- **ARP** (via lwIP) — pending packets are queued in the ARP layer and
  retried when ARP resolves.
- **UDP, ICMP, raw** — lwIP returns `ERR_IF` from `linkoutput` and the
  packet is dropped at the netif. One-shot; the application sees the
  drop (UDP is best-effort, ICMP likewise).

`net_poll()` itself does not re-submit dropped packets — its role is
only to drain `tx_reap` so the pool has free slots by the time the
next `send()` runs.

### Key Functions

| Function | Description |
|----------|-------------|
| `net_init()` | Initialize VirtIO driver and lwIP stack |
| `net_is_up()` | Check if network is initialized |
| `net_poll()` | Poll for incoming packets (call frequently) |
| `net_ping()` | Send ICMP echo request |
| `net_get_info()` | Get current IP configuration |
| `net_set_static_ip()` | Configure static IP address |
| `net_enable_dhcp()` | Enable DHCP client |
| `net_get_stats()` | Get TX/RX statistics |

### VirtIO-Net MMIO Driver (QEMU ARM64)

`kernel/drivers/virtio_net.c` uses VirtIO MMIO transport at address
0x0A000000 on the QEMU virt machine:

1. **Device Discovery**: Scan all 32 MMIO slots
   (0x0A000000 + slot × 0x200) for the first slot with
   device_id == VIRTIO_DEVICE_NET. QEMU assigns virtio-mmio devices
   to the highest free slot, so the slot the NIC lands in depends
   on what other `-device` flags were passed — hardcoding slot 0 is
   wrong. The GIC IRQ derives from the slot the device actually
   landed in.
2. **Version Check**: Accept only version ≥ 2 (modern MMIO). Version 1
   (legacy) uses the `QUEUE_PFN` register layout, which this driver
   does not implement. Run QEMU with `-global
   virtio-mmio.force-legacy=false` (already in `QEMU_NET` — see below)
   to get the modern interface; otherwise `virtio_net_init()` fails
   loudly rather than hanging on the first silent TX timeout.
3. **Feature Negotiation**: `VIRTIO_NET_F_MAC | VIRTIO_NET_F_STATUS |
   VIRTIO_F_VERSION_1`. VERSION_1 is required by the modern transport
   and implies a 12-byte `struct virtio_net_hdr` (see "Packet Header
   Size" below).
4. **Queue Setup**: Initialize RX (queue 0) and TX (queue 1) virtqueues
5. **Packet I/O**: DMA-based packet transmission. TX completions are
   reaped both by `net_poll()` (opportunistic, keeps pool slots free
   under heavy load without waiting for the IRQ to land) and by the
   registered IRQ handler — see "IRQ Dispatch" below. RX is still
   drained from `net_poll()` (moving RX to IRQ context would require
   `pbuf_alloc` and lwIP input from IRQ, a much bigger change).
6. **IRQ Dispatch**: After queue setup the driver calls
   `gic_register_handler(irq, virtio_net_irq_handler)` and
   `gic_enable_irq(irq)`. The IRQ number is slot-derived
   (`VIRTIO_DEVICE_IRQ(slot) = 48 + slot`) and exposed via
   `virtio_net_get_irq()`. The EL1 IRQ dispatcher in
   `kernel/arch/arm64/exceptions.c` looks up the registered handler
   for any IRQ not matched by a compile-time case (timer, UART) and
   invokes it after EOI. On real hardware this drains TX pool slots
   without waiting for `net_poll()` — the on-QEMU latency
   improvement is modest because the opportunistic reap in `send()`
   already keeps the pool clear.

### VirtIO-Net PCI Driver (x86-64)

`kernel/drivers/virtio_net_pci.c` uses VirtIO PCI transport — the modern
virtio-net device exposes its config, notify, ISR, and device-specific
regions through PCI capability structures (cap_vndr=0x09). The driver:

1. Scans PCI for vendor 0x1AF4 / device 0x1041 (modern) or 0x1000
   (transitional).
2. Walks the PCI capabilities list to locate each `cfg_type` region
   (common, notify, ISR, device) and maps them at their BAR+offset.
3. Negotiates features (MAC, STATUS, VIRTIO_F_VERSION_1).
4. Sets up RX/TX virtqueues in guest RAM with the same split-ring
   format used by the MMIO driver.
5. Probes the PCI MSI-X capability (cap id 0x11) and, if present,
   programs table entry 0 to route both queue and config-change
   interrupts to IDT vector 50 on the boot CPU's LAPIC. Both queues'
   `queue_msix_vector` registers and `msix_config` are bound to
   that entry; the capability's Enable bit is set last so no
   interrupt can fire against a half-programmed table. If MSI-X is
   absent (e.g. `-device virtio-net-pci,msix=off`) the driver falls
   back cleanly to polling via `net_poll()` — `tx_reap` on the
   net_driver hook still drains completions.
6. Registers `virtio_net_pci_irq_handler` against the IDT via
   `irq_register(VIRTIO_NET_MSIX_IRQ, ...)`. The handler drains the
   TX used ring and picks up link-status changes; RX remains
   polled (moving RX to IRQ context would need `pbuf_alloc` +
   lwIP input from IRQ, same trade-off as the MMIO driver).

Accessor APIs for tests and diagnostics:
`virtio_net_pci_msix_enabled()`, `virtio_net_pci_get_msix_vector()`,
`virtio_net_pci_get_irq_count()`. The first two surface whether the
hot path is IRQ-driven vs polled; the third lets tests verify the
dispatch is alive during traffic.

The virtqueue ring layout (descriptor table, available ring, used ring)
is identical between the two drivers; only the transport differs.

### Cadence MACB/GEM Driver (Pi 5, #202)

`kernel/drivers/macb.c` drives the Gigabit Ethernet controller on the
Raspberry Pi 5. Despite the Broadcom SoC (BCM2712), the MAC itself is
**Cadence MACB/GEM** IP inside the RP1 southbridge — Linux identifies
it as `compatible = "raspberrypi,rp1-gem", "cdns,macb"`. BCM GENET
was used on Pi 4 and earlier; Pi 5 chose a different IP.

**Memory map** (within RP1's PCIe BAR1 window):

| Symbol | Address | Purpose |
|--------|---------|---------|
| `RP1_ETH_IP_BASE` | `0x1F00100000` | MACB/GEM register block (MMIO) |
| `RP1_ETH_CFG_BASE` | `0x1F00104000` | Additional CFG registers |
| `RP1_CLOCKS_BASE + 0x64` | `0x1F0001_8064` | `CLK_ETH_CTRL` — 125 MHz TX clock gate |
| `RP1_CLOCKS_BASE + 0x134` | `0x1F00018134` | `CLK_ETH_TSU_CTRL` — 50 MHz TSU clock |
| `RP1_IO_BANK1_BASE` | `0x1F000D4000` | GPIO control (GPIO 32 = PHY reset) |
| `GENET_IRQ` | `MACB_IRQ = 166` | GIC IRQ via MIP0 vector 6 → SPI 134 |

The IP + CFG bases fall in the same 2 MB page already mapped by
`vmm_setup_platform` for UART/GPIO, so no additional page-table
entry is required.

**Bring-up sequence** (`macb_init` in the driver):

1. **Clock enable.** `RP1_CLK_ETH_CTRL` and `RP1_CLK_ETH_TSU_CTRL`
   both get their `CLK_CTRL_ENABLE` bit (bit 11) set. Idempotent —
   firmware may already have them running.
2. **MID probe.** `MACB_MID` (offset 0xFC) must be non-zero; we
   confirm idnum 0x0007 (Cadence GEM).
3. **MDIO bring-up.** `NCFGR[20:18]` = MDC divider ÷96, `NCR.MPE`
   set to enable the management port.
4. **PHY reset release.** Drive RP1 GPIO 32 low then high — the
   BCM54213PE's reset line is active-low active per the Pi 5 DTS.
5. **PHY probe.** MDIO-read `PHYID1`/`PHYID2` from address 1.
   BCM54213PE reports `0x600d / 0x84a2`.
6. **Auto-negotiate.** `BMCR.ANENABLE | BMCR.ANRESTART`, then
   poll `BMSR.LSTATUS + ANEGCOMPLETE` with a 5-second budget.
   MVP assumes 1000 Mbps full-duplex post-ANEG without a
   vendor-specific AUX read.
7. **Link config.** `NCFGR` gets speed/duplex, `GEM_NCFGR_GBE` for
   1000 Mbps, plus `MACB_NCFGR_BIG` (accept 1536-byte frames) and
   `MACB_NCFGR_DRFCS` (strip FCS from RX). Without these two, the
   MAC either drops all normal frames (no BIG) or hands lwIP
   garbage (+4 bytes of FCS trailing).
8. **MAC address program.** `SA1B`/`SA1T` with the factory MAC
   obtained through a 3-tier lookup (see "MAC source priority"
   below). Pi 5 boards in the lab now boot with the address printed
   on the sticker and the DHCP reservation key Linux uses.
9. **TX ring + RX ring init.** 16 × 2048-byte TX buffers in
   cacheable DRAM (per-buffer cache maintenance at DMA sync
   points), 16 × 1536-byte RX buffers the same way. **The rings
   themselves live in non-cacheable (NC) memory** — eight 8-byte
   MACB descriptors share one 64-byte cacheline, so a CPU write to
   descriptor N would dirty the whole line and a later clean would
   write the CPU's stale view of descriptors N±1..N±7 back to
   DRAM, overwriting concurrent MAC DMA. NC memory side-steps the
   false-sharing window entirely. Allocated from the 2 MB
   `ncmem` pool (`ncmem_alloc`); falls back to cacheable BSS with
   a loud WARN if the pool is exhausted. `DMACFG` set via RMW:
   FBL=16, RXBS=24 (1536/64), RXBMS=3, TXPBMS=1, DDRP=1.
10. **Enable RE + TE in NCR.** MAC starts consuming RX descriptors
    and accepting TX kicks.

**MAC source priority (#250, #255).** `macb_program_mac_address`
walks a three-tier lookup, stopping at the first source that
yields a usable address:

1. **VideoCore mailbox, property tag `0x00010003`
   (`GET_BOARD_MAC_ADDRESS`).** BCM2712 mailbox MMIO at
   `0x107C013880`, mapped in `vmm_setup_platform`. Buffer is a
   16-byte-aligned cacheable BSS (low < 1 GB, required for the
   legacy VC bus-address encoding `phys | 0xC0000000`), with
   `cache_clean_range` + `cache_invalidate_range` around the
   round-trip. Pi 5 EEPROM implements this tag from **2025-05-08
   onward** (rpi-eeprom #698); older EEPROM returns buffer-level
   parse error `0x80000001`, which the driver treats as
   "tag unsupported on this revision" rather than a generic failure.
   Code lives in `kernel/drivers/bcm_mailbox.c`.
2. **DTB `local-mac-address`** at
   `/axi/pcie@1000120000/rp1/ethernet@100000`. The Pi 5
   bootloader patches the factory MAC into this property before
   handing the kernel off, so this tier works on **every** EEPROM
   revision — the fallback that closes the "old firmware" gap left
   by tier 1. Uses the general-purpose FDT reader at
   `kernel/lib/fdt/fdt.c` via `dtb_get_blob()`
   (`kernel/src/dtb.c`). Rejects an all-zero / all-0xFF MAC as a
   sign the bootloader didn't patch.
3. **Fixed locally-administered MAC** `02:00:00:5A:00:01` with a
   loud WARN. Last-resort safety net — single-board lab safe,
   collision-prone on a shared subnet.

Hardware result on pi-5-1 (EEPROM firmware `0x66f16700`, late 2024):
tier 1 fails with parse error, tier 2 returns `2c:cf:67:ca:a0:b5`
(Raspberry Pi Trading OUI — matches the sticker and the DHCP
reservation key Linux uses). DHCP now binds the same IP Linux
would get on the same board.

The **FDT reader** (`kernel/include/fdt.h`, `kernel/lib/fdt/fdt.c`)
is general-purpose — not MACB-specific. Any driver needing a DT-
sourced value at init time can call `fdt_init` +
`fdt_get_property_by_path` (or `fdt_get_u32` for single-cell
numerics). Tests live in `kernel/tests/test_fdt.c`.

**Polling model.** Polling is the operational path, for a different
reason than #134 (timer PPI-30 policy). The peripheral-IRQ path via
RP1 MSIX_CFG was wired up (see "IRQ infrastructure" below) and is
confirmed inert: MIP0 sees the MAC asserting but MSIX_CFG never
fires a TLP. `net_poll()` drives recv on the RX ring; `macb_tx_one`
polls the `USED` bit on the TX descriptor.

**IRQ infrastructure (dormant).** The driver registers
`macb_irq_handler` against GIC IRQ 166 via `gic_register_handler`,
unmasks MACB_IER, and configures `RP1_MSIX_CFG[vec 6]` with
`ENABLE | IACK_EN`. All correctly set up — shown by the `polled + IRQ`
status line — but no TLP ever crosses BAR3 → MIP0 → GIC. The handler
is ready to take over TX/RX drain the day the MSIX_CFG blocker is
solved (see **#247** for the shared tracker — same issue UART RX
hit). Three accessors surface the live state for investigators:

| Accessor | Purpose |
|----------|---------|
| `macb_get_irq_count()` | Bumped on every handler invocation. Stays 0 while MSIX_CFG is blocked. |
| `macb_get_last_isr()` | Last `MACB_ISR` value the handler saw. |
| `macb_irq_is_registered()` | Whether `gic_register_handler` succeeded. |

The `macbdiag` shell command (`PLATFORM_RASPI5 + ENABLE_NETWORKING`)
dumps all three alongside live MIP0 `MSIX_CFG[6]` / `INTSTATL` state.
Sample output after DHCP + ping on pi-5-1:

```
=== MACB IRQ Diagnostic ===
  GIC handler registered: YES
  IRQ count:              0            <- MSIX_CFG never fired a TLP
  Last MACB_ISR observed: 0x00000000
  MIP0 MSIX_CFG[vec 6]:   0x00000009 ENABLE IACK_EN
  MIP0 INTSTATL (0-31):   0x02000040
    ETH vec 6 asserted:    YES         <- MAC IS asserting, just not forwarded
=== End Diagnostic ===
```

**Hardware verified on pi-5-1 2026-04-17:**

```
[INFO] DHCP bound: IP=192.168.4.215 GW=192.168.4.1 Mask=255.255.255.0
Reply from 192.168.4.1: seq=2 time=3 ms
Reply from 192.168.4.1: seq=3 time=2 ms
Reply from 192.168.4.1: seq=4 time=2 ms
rtt min/avg/max = 2/2/3 ms
```

### Background net_pump task

`net_poll()` is the drain point for RX + lwIP timers — it picks up
incoming frames, runs DHCP/ARP/ICMP state machines, and fires the
ping-reply path. Foreground commands (the `ping` wait loop, the
DHCP bind wait in `net_init`) call it inline, but the shell sitting
at its prompt doesn't. Without a background driver, SLM-OS would
only respond to inbound traffic while actively sending.

`net_pump_task_entry` in `kernel/net/lwip_slm.c` loops
`net_poll()`, then `yield()` after a busy poll or `task_sleep_ms(10)`
(ended early by `net_driver_rx_wake()`) after an idle one. The task is
spawned from `main.c`
at boot (guarded on `ENABLE_NETWORKING` + `!ENABLE_BOOT_TESTS`) at
`TASK_PRIORITY_IDLE` pinned to CPU 0. Pinning matches where
peripheral IRQs land today (virtio-mmio SPI, MACB SPI), and
`PRIORITY_IDLE` means the pump yields to anything else that's
runnable — `net_poll` is latency-insensitive at 10 ms cadence.

The `!ENABLE_BOOT_TESTS` guard is because the test kernel's
scheduler policy tests check exact `assigned_cpu` values and task
counts; an extra background task pinned to CPU 0 shifts those
counts. Live network tests in `test_net.c` drive `net_poll()`
inline from their wait loops, so they don't need the pump running.

Verified: with net_pump active and SLM-OS sitting at the shell
prompt on pi-5-1, an external host gets **10/10 ICMP echo replies**
at 3-15 ms RTT. Before this task, inbound pings got 0/4 unless
the Pi 5 was itself running an outbound `ping` at the time.

### Stuck-descriptor watchdog (#204 item 4)

Both drivers track a wall-clock timestamp of the last successful TX
reap. When `tx_reap_locked` runs with a non-empty in-flight pool
and has not made progress for `TX_STALL_THRESHOLD_MS` (5000 ms), it
logs a single `WARN("TX descriptors stuck: no completion for %u ms
(virtio-mmio|virtio-pci)", elapsed)` line. The latch resets on the
next successful reap, so a transient stall that resolves does not
log — but a truly stuck link logs exactly once per stall episode.
Non-fatal: the driver stays usable (polling still works) and the
warning surfaces the problem to the shell / serial log for
operator action rather than failing the whole transport.

### Descriptor Ring Cache Maintenance

VirtIO devices DMA through the point of coherency (PoC). On platforms
whose devices do not snoop the CPU caches (Pi 5, Jetson), a plain
`dsb sy` is not enough: dirty cachelines for the descriptor table, the
`avail` ring slot, and `avail->idx` stay in L1/L2 and the device reads
stale data from DRAM.

`virtqueue_add_buf()` in `kernel/drivers/virtio_net.c` pairs each
`virtio_mb()` with `cache_clean_range()` on the three regions it wrote.
`virtqueue_get_buf()` uses `cache_invalidate_range()` on `used->idx`
and the used-ring slot so the CPU re-reads PoC values written by the
device. On coherent platforms the cache helpers resolve to a `dmb ish`
(QEMU ARM64) or a compiler barrier (x86-64) — there is no per-platform
`#ifdef` in the driver.

A set of synthetic-virtqueue unit tests in `kernel/tests/test_net.c`
exercises `virtqueue_add_buf` / `virtqueue_get_buf` bookkeeping (free
list, avail-idx wrap, descriptor reuse) independent of any device, so
regressions in the cache-maintenance calls surface in `make test`.

The current model is validated on QEMU and on the currently shipped real
hardware paths (Pi 5 MACB/GEM and Jetson USB CDC-ECM). Additional
real-hardware transports may still require platform-specific measures —
see
[`docs/net-dma-coherence.md`](net-dma-coherence.md) (#203) for the
open questions and the verification plan for the first
real-hardware NIC driver.

### Packet Header Size

`struct virtio_net_hdr` must be **12 bytes** because we negotiate
`VIRTIO_F_VERSION_1` (virtio 1.1 spec §5.1.6.1). The 12th/13th bytes
are the `num_buffers` field — zero on TX, populated by the device on
RX.

Dropping `num_buffers` and using a 10-byte header — easy to do
accidentally from older docs or code samples — silently corrupts
everything: QEMU reads the first 2 bytes of packet data as part of
the header, drops the outgoing frame before it reaches the netdev
backend, and on RX writes packets offset by 2 bytes so they never
decode. The ring-level TX completion still fires, so stats advance
and nothing looks wrong — but no traffic actually goes over the wire.

Guarded by `static_assert(sizeof(struct virtio_net_hdr) == 12, ...)`
in both the MMIO header and the PCI driver source. Any future field
addition that changes the size fails at compile time.

### lwIP Integration

The integration runs in `NO_SYS` mode (single-threaded):

- **Polling**: `net_poll()` must be called regularly to process packets
- **Timers**: lwIP timers are checked during poll
- **Critical Sections**: `sys_arch_protect()` uses spinlocks
- **Memory**: Static pools, no dynamic allocation

**Core lock.** `NO_SYS` protects only the lwIP heap
(`SYS_ARCH_PROTECT` + CPU-0 pinning); pcb state has no guard of its
own. Because tasks like sshd and the TCP shell sessions call
`tcp_write`/`tcp_output` from preemptible task context while
`net_pump` runs the lwIP core, every lwIP raw-API call from task
context and `net_poll`'s core-processing sections must be bracketed
with `lwip_core_lock()` / `lwip_core_unlock()`
(`kernel/include/arch/sys_arch.h`). The lock is `irq_save`-based —
nestable and callback-recursion-safe — and relies on the same
"every lwIP caller is pinned to CPU 0" invariant documented in
`kernel/net/sys_arch.c`; it serialises nothing across CPUs. Never
hold it across crypto, `sleep_ms`, or `yield` — wrap only the lwIP
calls themselves.

`net_poll()` holds the lock for its whole post-init body (driver
`recv`/`tx_reap`, lwIP input and timers, DHCP and ping state, the
telnet and telemetry TX drains), so a second caller (the shell's
`ping` loop, `net_http_get_file`) takes turns with `net_pump` instead
of interleaving with it. The USB hot-plug poll at the top of
`net_poll` runs outside the lock behind a reentrancy flag.

**Checking.** `lwipopts.h` routes lwIP's `LWIP_ASSERT_CORE_LOCKED()`
(called at every raw-API entry) to `lwip_core_assert_locked()`, which
counts and WARNs on calls made with IRQs unmasked or off CPU 0
(`lwIP raw API called without lwip_core_lock ...`). It is armed when
`net_pump` starts; boot-time init and the test kernel (no `net_pump`)
run unchecked. `test_lwip_core_lock_held_by_task_context_paths`
(`kernel/tests/test_net.c`) arms it around the task-context paths and
fails if any of them drops the lock. Background: #1065 — the race
became live when #1047 made running tasks preemptible.

---

## QEMU Configuration

The Makefile configures QEMU with VirtIO networking, selecting the
transport (MMIO vs PCI) per platform:

```makefile
ifeq ($(PLATFORM),X86_64)
    QEMU_NET := -device virtio-net-pci,netdev=net0 \
                -netdev user,id=net0,hostfwd=tcp:127.0.0.1:2323-:2323
else ifeq ($(PLATFORM),QEMU_VIRT)
    QEMU_NET := -global virtio-mmio.force-legacy=false \
                -device virtio-net-device,netdev=net0 \
                -netdev user,id=net0,hostfwd=tcp:127.0.0.1:2323-:2323
endif
```

This provides user-mode networking where:
- The guest can access the host and internet via NAT
- The host's loopback reaches the guest's port 2323 (TCP shell —
  see `docs/shell.md`). Bound to `127.0.0.1` so the guest's
  unauthenticated shell doesn't accidentally become visible on the
  host's LAN.
- No root/admin privileges required

### Port Forwarding

To expose additional guest ports to the host, extend the `hostfwd=`
list — each entry forwards a single host:port to a guest port:

```makefile
# Additional forward: host 2222 → guest 22 (for a future SSH server).
QEMU_NET := -device virtio-net-device,netdev=net0 \
            -netdev user,id=net0,hostfwd=tcp:127.0.0.1:2323-:2323,hostfwd=tcp::2222-:22
```

---

## Platform Support

| Platform | Status | Transport | Driver |
|----------|--------|-----------|--------|
| QEMU virt (ARM64) | Implemented | VirtIO MMIO | `virtio_net.c` |
| x86-64 QEMU | Implemented | VirtIO PCI | `virtio_net_pci.c` |
| Raspberry Pi 5 | Implemented | Cadence MACB/GEM via RP1 | `macb.c` |
| Jetson Orin Nano | Implemented | USB CDC-ECM over retained Tegra XHCI root-hub handoff | `cdc_ecm.c` + `kernel/drivers/usb/xhci/*` |
| Jetson Orin Nano (onboard RJ45) | Implemented, UEFI-direct only (#25) | Realtek RTL8168H on Tegra234 PCIe C8, cold bring-up after UEFI-direct boot | `eth_rtl8169.c` (Jetson glue) + `eth_rtl8169_hw.c` (chip core) |

### Onboard RJ45 (Jetson, RTL8168 on PCIe C8, #25)

The Jetson Orin Nano Super Developer Kit's RJ45 is a Realtek RTL8168H
(`10EC:8168`, rev `0x15`, XID `0x541`) behind Tegra234 PCIe root complex
C8, Gen1 x1, not the Tegra EQOS MAC. Under UEFI-direct boot SLM-OS
drives it natively, with no Linux in the boot chain: DHCP, ping, the
multi-session TCP shell, telnet, an iperf3-protocol server and a 1 GiB
bulk-transfer protocol run on it as `eth0`, beside the USB CDC-ECM
adapter as `usb0` (epic #1252 item a). The quality bar is stock Jetson
Linux (L4T 36.4.7, Realtek's out-of-tree `r8168` driver) on the same
board: equal or better on every correctness and reliability axis, and at
least 90 % of its iperf3 TCP throughput in both directions.

UEFI tears C8 down at ExitBootServices, so SLM-OS brings it up from
cold (BPMP power, `vpcie3v3` on GPIO PAA.05, REFCLK, PERST#, DesignWare
host init, link training, Type 0 enumeration of bus 1, MSI-X self-test)
before the RTL8168 driver runs; see
[`jetson-pcie-investigation.md`](jetson-pcie-investigation.md) for the
sequence and the root cause of the old link-training stall. Jetson boots
UEFI-direct only (ADR 0018), so the RJ45 is brought up on every boot; the
-21 "not a UEFI boot" refusal is reachable only on QEMU DIRECT, where
`test_c8_guard.c` exercises it.

| Part | State |
|---|---|
| PCIe C8 cold bring-up | ✅ L0 on 10/10 cold boots (C1) and on 10/10 cold + 10/10 warm boots (C4); MSI-X 500/500 per boot |
| RTL8168 driver: MAC, PHY, rings, MSI-X, recovery | ✅ 1000/full, EEE as r8168, MAC registers match the Linux dump; passed blind critic round 4 and slmos-review round 6 (C2) |
| lwIP netifs, route policy, DHCP, ping, TCP shell, telnet | ✅ eth0 beside usb0; eth0 default route while leased |
| iperf3-protocol server, 1 GiB bulk protocol, throughput against Linux | ✅ TCP and UDP at or above the Linux reference; 1 GiB to-DUT about 0.2 % behind the Linux best case (Linux 9.127-9.320 s by boot; table below) |
| Guards, carrier contract, cable-absent boot | ✅ (C4; the kexec refusal, -21, was also measured 3/3 before ADR 0018 removed the kexec boot) |
| Link flap (operator cable pull) | ☐ fix for the TX stall after link loss landed and measured with `rtl linkflap`; the operator re-test on the final image is pending |
| Host checks and QEMU suites | ✅ `make check-pcie-c8-cold-order`, `make check-c8-guard`; `test_pcie_tegra_cold`, `test_c8_guard`, `test_rtl8168_ring`, `test_rtl8168_hw`, `test_net_link`, `test_netif_multi`, `test_tcp_paws`, `test_iperf3`, `test_bulk_xfer`, `test_efi_reloc` |

#### Measured against Linux (jetson-nano-2, same switch and server)

Server: test-pc (Ubuntu, iperf3 3.16), driven from the server for both
operating systems; SLM-OS with `ifconfig usb0 down`, Linux with Wi-Fi
and the USB adapter down, so only the RJ45 carries traffic. SLM-OS
numbers are from `docs/evidence/nic-25/slmos/c3/bundle.json` (C3
iteration 3: TCP timestamps on, 1 MiB window) and
`slmos/c4/bundle.json`, and the 1 GiB re-measurement from
`docs/evidence/nic-25/final/slmos/bulk_fix/` (C3 iteration 5, after the
bulk tool stopped clamping its send buffer); Linux numbers from
`docs/evidence/nic-25/linux-reference/bundle.json`, and the Linux 1 GiB
to-DUT rerun with the fixed tool from
`docs/evidence/nic-25/linux-reference/raw/bulk_fixed_tool/`.

| Axis | SLM-OS | Linux |
|---|---|---|
| Cold boots linked at 1000 Mb/s | 10/10 | 10/10 |
| Power-on to first ping (median) | 47.25 s | 61.05 s |
| iperf3 TCP DUT-RX, 60 s | 941.5 Mbit/s, 0 retransmits | 941.4 Mbit/s, 0 retransmits |
| iperf3 TCP DUT-TX, 60 s | 940.6 Mbit/s, 0 retransmits | 931.5 Mbit/s, 0 retransmits |
| iperf3 UDP -b 950M DUT-RX | 950.0 Mbit/s, 0 % loss | 950.0 Mbit/s, 0 % loss |
| iperf3 UDP -b 950M DUT-TX | 950.0 Mbit/s, 0 % loss | 926.0 Mbit/s, 0 % loss (3069 datagrams lost in the omitted warm-up intervals) |
| 1 GiB to / from DUT, sha256 checked | 9.139 s / 9.185 s, match (iteration 3); `bulk_fix/`, 3 runs, fixed tool: 9.140-9.147 s / 9.142-9.143 s, match; to-DUT about 0.2 % behind the Linux best case | to-DUT 9.127-9.320 s by boot: 9.127 s (`bundle.json`, old tool; the bar) and 9.320 s median of 10 (one 9.134 s) on a later boot with the fixed tool (`bulk_fixed_tool/`; the same boot gave 9.327 s with the old tool); from-DUT 9.172 s (`bundle.json`) and 9.143 s (`bulk_fixed_tool/`); all match |
| ping -c 1000 -i 0.05: loss, p50 / p99 / max | 0 %, 0.212 / 0.230 / 0.266 ms | 0 %, 0.530 / 0.543 / 0.591 ms |
| DHCP DISCOVER to ACK, x10 median | 0.032 s | 0.036 s (on the wire, `dhcp_10_wire.jsonl`) |
| NIC error counters after the bench | 0 | 0 |
| Link flap, replug to first ping | before the fix 5.58-5.98 s (5/5 recovered); re-test pending | 0.85 s median (5/5 recovered) |

The 90 % floors were 847.3 Mbit/s (TCP DUT-RX) and 838.4 Mbit/s (TCP
DUT-TX). CPU is not comparable as reported: SLM-OS's iperf3
`remote_total` is whole-system busy time (TCP DUT-RX 77.7 %, DUT-TX
30.8 % of one CPU), Linux's is the iperf3 process alone (21.6 % and
3.1 %, with TSO and SG on); a whole-system Linux figure is scheduled for
the final run. Offload capability and CPU per byte are judged but are
not pass/fail floors for #25.

#### RTL8168 driver (`eth_rtl8169_hw.c`, `eth_rtl8169.c`)

- **Init sequence:** Realtek r8168 8.053.00 `CFG_METHOD_30` (TxConfig
  `0x57100F80`, r8169 `VER_46`): exit OOB, hw init, EPHY, PHY parameters,
  EEE (MAC + PHY, MMD 7.60 = 100TX|1000T), hw config, start, autoneg
  10/100/1000 + pause. Realtek's MAC MCU patch and PHY RAM code are not
  shipped (#1301): after a cold UEFI-direct boot the PHY runs its ROM
  code (PHY MCU code `0x0000`); `0x0083` appears only on a warm reboot
  after Linux's r8168 loaded it. A 5+5-boot A/B found no axis worse with
  the ROM code: link-up 3637 ms both, 200-ping p50 0.206 vs 0.216 ms,
  first TX after a PHY flap 42 vs 46 ms (median), 0 resets
  (`docs/evidence/nic-25/slmos/c2/raw/phy_rom_vs_ram.txt`).
- **Interrupts:** MSI-X vector 0 through the DesignWare iMSI-RX,
  IntrMask `0x013F` (r8168's `0x0115` plus LinkChg, RxErr, TxErr). The
  handler acks, masks until `recv()`/`tx_reap()` find the RX ring empty,
  notes PHY link edges and wakes `net_pump`. RX drops for lack of buffers reach
  `net_stats_rx_no_buffers_inc()` from `tx_reap()`.
- **Offloads:** TX checksums (IPv4 header, TCP/UDP over IPv4; the
  descriptor IPv6 path is compiled and host-tested but unused, lwIP is
  IPv4-only, so `tx-checksum-ipv6` reads `off [fixed]`;
  the driver seeds the pseudo-header sum like Linux's CHECKSUM_PARTIAL,
  in its own copy of the header segment), `NET_DRV_F_TX_CSUM_*`. RX: the
  NIC checks every frame and frames it flags bad are dropped; the stack
  skips only the IPv4 header check (`NET_DRV_F_RX_CSUM_IP`), because the
  NIC cannot check TCP/UDP inside IP fragments and the contract has no
  per-packet flag. Scatter-gather TX (`send_sg`: payload pbufs cleaned by
  VA and DMAed in place on FirstFrag/LastFrag descriptors, released at TX
  completion) is implemented and host-tested but not advertised
  (`RTL_TX_SG` 0, #1302): on jetson-nano-2 it gave 713 Mbit/s TCP DUT-TX
  at 95 % of a CPU with the ring full, the copy path 940.6 Mbit/s at
  27.6 %. No TSO
  (lwIP builds no segment above the MSS), no TX VLAN insertion (lwIP is
  built without VLAN). `rtl ethtool` reports these as fixed, not
  switchable: `scatter-gather: off [fixed]`, `tcp-segmentation-offload:
  off [fixed]`, `tx-vlan-offload: off [fixed]` and `rx-vlan-offload: on
  [fixed]`.
- **VLAN:** CPlusCmd RxVlan is on (`0x2061`, as Linux), so the NIC strips
  802.1Q tags into the descriptor. SLM-OS has no VLAN interfaces: frames
  with a VID other than 0 are dropped and counted (`rx_vlan_dropped`);
  priority-tagged frames (VID 0) are delivered as untagged. A
  priority-tagged frame that carries an inner 802.1Q tag (QinQ) is
  delivered with the inner tag still in it, and lwIP drops it (unknown
  ethertype 0x8100). Measured with a VLAN 5 interface on test-pc: 0
  replies, `rx_vlan_dropped` 0 -> 11 (`slmos/c2/raw/vlan5_from_test_pc.txt`).
- **Wake-on-LAN:** not supported: no suspend or shutdown path keeps the
  NIC in D3 with PME. The open disarms what firmware armed (Config3
  LinkUp/Magic, Config5 UWF/MWF/BWF, ERI 0xDE bit 0) and `rtl ethtool`
  reports `Supports Wake-on: d`, `Wake-on: d`.
- **Diagnostics:** `rtl status` prints the live TxConfig, the carrier and
  the time from the driver's open to the first carrier (`link-up:`).
  `rtl phy` reads BMSR (1) and ANER (6) twice and reports the second
  read, so the latched link-down and page-received bits do not show
  stale state. `rtl speed 1000|100|10|auto` (test only) restarts
  autonegotiation advertising one full-duplex mode.
- **DMA:** rings and tally block in the NC region, packet buffers
  cacheable with DC CVAC / CIVAC.
- **C8 power:** every BAR2 access is bracketed by
  `tegra_pcie_c8_access_begin()/_end()`, which opens only once a cold
  run enumerated the NIC and passed the MSI-X self-test (not after
  `c8 up noenum|noirq`, a retrain or a failed enumeration). C8
  power-off, host init and retrain clear the flags and wait for open
  brackets before PERST#; after 200 ms they refuse with
  `TEGRA_PCIE_ERR_BUSY` and leave C8 up. Held TX segments go back to
  lwIP only once the endpoint is quiesced (PERST# and clocks off) or
  after the next open's chip reset. After `c8 up` the `rtl_watch` task
  re-opens the chip (C8 generation counter, `rtl_reopen_decide`: one
  attempt per generation, retries 200 ms apart doubling up to 5 s, at
  most 6 attempts); a chip left down or dead at the same generation is
  re-opened too (at most 6 times per generation; 10 min running or
  resetting without a death forgives earlier re-opens), and `rtl reset`
  forces another round.
- **Carrier (r8168 `rtl8168_check_link_status`):** on link down the
  driver closes the TX path at once (`send()` returns
  `NET_E_LINK_DOWN`, counted as `tx_no_carrier`), reports the carrier
  down, and the next `rtl_watch` step clears the rings with a chip reset,
  as r8168's `link_down_patch` does. On link up the watch step resets,
  configures and starts the MAC again with the link up, writes the duplex
  into TxConfig, then opens the TX path and reports the carrier up
  (`link_on_patch`: `rtl8168_hw_config`, which resets the MAC, and
  `hw_start`, then `netif_carrier_on`). Both resets count in
  `link_resets`, not `resets`. Without the link-up restart the 8168 sent
  nothing after a link loss until the 5 s TX timeout reset it, even with
  the ring cleared and nothing posted during the outage (operator flap
  test, #25: 5.6 s from re-plug to the first ping, `tx_timeouts` 1 per
  re-plug; `rtl linkflap` on jetson-nano-2: the same with only the
  carrier gate and the link-down reset). With the restart, `rtl linkflap`
  (PHY power-down, 3000 ms x5 and 20000 ms x1) shows the first TX 2-10 ms
  after the carrier opens (2-61 ms after PHY link), 0 resets and 0 TX timeouts
  (`slmos/c2/raw/linkflap.txt`, before/after files alongside). `rtl
  linkflap <ms> [tx <n>]` drops the carrier by powering the PHY down and
  times the recovery. The operator cable-pull re-test on the final image
  is still pending.
- **Recovery (`rtl_watch`, 100 ms):** TX timeout (5 s with the NIC
  owning a descriptor and the carrier up), RX stall (FIFO overflow / no
  descriptors for 1 s while the NIC owns the ring head), SYSErr: chip
  reset in task context (MAC stopped before the rings are re-armed; a
  stuck CmdReset marks the device failed).
- **Shell:** `rtl [status|stats|counters|regs|phy|mmd|eee|ethtool|dump|reset|linkflap|speed]`; output is formatted under a
  short C8 bracket and printed after it;
  `rtl dump` feeds `docs/evidence/nic-25/tools/c2_capture.py`.

Evidence (SLM-OS and Linux bundles in the same format) lives under
`docs/evidence/nic-25/` (index: `docs/evidence/nic-25/README.md`).
The network bench bundle is `docs/evidence/nic-25/slmos/c3/` (raw files
named as in the Linux reference, plus `tuning-log.md`).

#### Interfaces and routing

One lwIP netif per registered driver class (`enum net_if_class`,
`net_driver.h`), all up together:

| Name | Class | Driver | Fallback address when DHCP times out (until a static address is set) |
|------|-------|--------|--------------------------------------|
| `eth0` | `NET_IF_ETH` (default for a driver that sets no `.iface`) | Jetson RJ45 (RTL8168), Pi 5 MACB, QEMU/x86 virtio-net | 10.0.2.15/24 if it attached first |
| `usb0` | `NET_IF_USB` | USB CDC-ECM adapter | 10.0.2.15/24 if it attached first, else none |

- **Registration and hot plug.** A driver registered before `net_init()`
  attaches there; one registered later (CDC-ECM after a late USB
  enumeration on Jetson) is initialised outside the lwIP core lock and
  attached by the next `net_poll()`. A netif never changes to another
  class's driver, so a late CDC-ECM registration cannot take over eth0.
  `net_unregister_class()` detaches a netif (lease released).
- **DHCP on both.** Each netif runs its own DHCP client with the auto-DHCP
  rules above (deferred until carrier, fallback after the timeout, retry
  on the next carrier up). Only the first netif to attach gets the
  10.0.2.15 placeholder, so two netifs never share an address.
- **Carrier per netif.** The #25 carrier contract holds per netif:
  `link_status()` is read for each attached netif on every poll, and
  `net_driver_link_event_from(drv, up)` latches on the netif of `drv`
  (`net_driver_link_event(up)` is the eth0 shorthand). Counters per netif:
  `net_get_link_stats_if()`, `net status`.
- **Default route.** Re-evaluated on every `net_poll()`; each change prints
  `net: default route via <if> (gw ...)`. Rank (higher wins, eth0 wins
  ties): 4 = carrier and a DHCP lease or an address set with
  `ifconfig <if> <ip> ...`; 3 = carrier and another address (DHCP
  fallback); 2 = carrier, no address; 1 = attached without carrier. So
  the RJ45 is preferred whenever its link is up and leased, and USB takes
  over when the cable is pulled.
- **Source routing.** `LWIP_HOOK_IP4_ROUTE_SRC` (`slm_ip4_route_src()`):
  traffic from a socket bound to a netif's address (every accepted TCP
  connection) leaves through that netif while it has carrier, even when
  both netifs sit on the same subnet (the Jetson lab LAN). Unbound sends
  to the default netif's subnet use the default netif.
- **Taking one out of use.** `ifconfig <if> down` releases that
  interface's lease, takes its netif down and out of the route choice and
  discards its frames; `ifconfig <if> up` brings it back with DHCP. The
  bench runs with `ifconfig usb0 down` so only the RJ45 carries traffic.
- **Attach exactly once.** `net_init()` (shell) and `net_poll()`
  (net_pump) can both reach the attach step; a slot is claimed under the
  core lock before the driver's `init()` runs, so `init()` runs once and
  a concurrent caller skips it (`test_attach_inits_driver_once`). eth0
  gets the 10.0.2.15 placeholder whenever it has a driver, even when usb0
  finishes attaching first.
- **TTL.** `IP_DEFAULT_TTL` is 64 (lwIP's default is 255), as Linux sends.
- **TCP timestamps and PAWS (gigabit profile).** At 1 Gb/s the sequence
  space wraps in ~34 s, under 2*MSL, so old duplicates must be rejected
  by timestamp. lwIP 2.2 only echoes TSval; SLM-OS patches
  `kernel/lib/lwip/src/core/tcp_in.c` (blocks marked `SLM-OS #25 PAWS`)
  to drop, with an ACK, any segment whose TSval is older than TS.Recent
  (RFC 7323 5.3), ignoring a TS.Recent older than 24 days (5.5). The
  test is `slm_tcp_paws_reject()` in `kernel/include/tcp_paws.h`
  (`test_tcp_paws.c`). RTT is still sampled by lwIP's one-segment timer,
  not from TSecr (RTTM): #1300. Timestamps are negotiated only when the
  peer's SYN carries them (Linux does by default); each segment then
  carries 12 option bytes, so the MSS seen by the peer is 1448.
- **DHCP timing.** `net dhcpbench <if> [n]` releases the lease and times
  a fresh exchange n times. Each line is
  `{"try":N,"dhcp_s":X,"addr":"...","discover_us":..,"offer_us":..,"request_us":..,"ack_us":..,"bound_us":..}`:
  the phases are microseconds after `dhcp_start()`, taken when the
  DISCOVER/REQUEST frame is handed to the driver and when the OFFER/ACK
  frame comes up from it (a frame parser runs only while a measurement is
  armed); `dhcp_s` is DISCOVER to ACK, the Linux reference's on-the-wire
  definition, or start to bound if a phase was not seen. The bench file
  is `dhcp_10_wire.jsonl`. It releases the lease, so run it from the
  serial console, not over a telnet session on that interface.
- **Listeners.** telnetd, the telemetry feed, sshd, iperf3d and bulk bind
  `IP_ADDR_ANY`, so they answer on every interface.
- **Wake hook.** `net_pump` sleeps 10 ms after an idle poll; a driver with
  an RX interrupt calls `net_driver_rx_wake()` from the handler (IRQ-safe:
  a counter plus `task_sleep_wake`) so the next poll runs at once.
  `net_pump` also stays in its fast `yield()` cadence while frames are
  being sent, not only received. A wake that lands before the pump sleeps
  is not lost (`test_pump_wake_not_lost`). `net pump [poll|wake]` shows
  the yield/sleep/wake counters and switches the cadence; "wake"
  (re-poll only after RX) was measured on jetson-nano-2 and saves nothing
  for TCP while spinning the UDP sender, so "poll" is the default
  (`docs/evidence/nic-25/slmos/c3/tuning-log.md`, iteration 3). A
  NAPI-style conversion therefore has nothing to save: in "poll" mode the
  pump already sleeps until the MSI-X wake whenever a poll finds no work
  (6.2 M sleeps and 6.6 M interrupt wakes over the A/B; "wake" raised the
  UDP sender from 26.3 % to 73.6 % of a CPU). The CPU cost of the RJ45
  path is per-packet work (two RX copies, a DMA invalidate per buffer,
  software TCP/UDP checksums since RX offload covers only the IPv4
  header), not idle spinning.
- **Grace window for interrupt-less drivers (#1318).** usb0 has no
  interrupt: CDC-ECM completions are seen only when `net_poll()` drains
  the polled xHCI event ring, and nothing calls `net_driver_rx_wake()`.
  With the 10 ms sleep at the first empty pass, a host->board TCP stream
  (one frame per ~40 us) overran the 4 posted RX URBs and the adapter's
  FIFO, then fell into RTO stalls, and a board->host stream waited up to
  10 ms for each ACK with its 4 TX URBs spent. A driver without an
  interrupt sets `NET_DRV_F_POLLED` (`cdc_ecm` does); after rx/tx on such
  an interface the pump keeps yielding until `grace` ms (default 2) pass
  with none, then sleeps as before. Interrupt-driven drivers (eth0) never
  arm it (`test_pump_grace_counts_polled_only`). `net pump grace <ms>`
  sets it at run time (0 = old behaviour) and `net pump` shows the grace
  yields. Measured on jetson-nano-2, iperf3 TCP from a wired host, 3 x
  10 s medians, same UEFI-direct boot: host->board 88.9 Mbit/s with
  grace 0, 313.9 with grace 2; board->host 3.6 and 326.9. eth0 unchanged
  (941/940). Idle CPU 0 (`top`, serial shell only): 29 % at grace 0, 31 %
  at grace 2. Raw data and both boot paths: `docs/evidence/usb0-1318/`.
  Before the fix the gap looked like a kexec/UEFI parity gap because
  UEFI runs CPU 0 at 1728 MHz and kexec at 1344 MHz: a faster pass more
  often finds the next frame not yet arrived and goes to sleep (an
  inference; the grace A/B is the measured cause).
- **No carrier on TX.** A driver returning `NET_E_LINK_DOWN` from send
  drops the frame and counts it in `tx_no_carrier` ("no-carrier drops" in
  `net status`), not as a TX error; TCP retries from its RTO timer.

Tests: `kernel/tests/test_netif_multi.c` (route policy table, hot attach,
per-netif carrier and counters, source routing, detach, wake hook, a full
TX ring counted as a retry), `test_cdc_ecm.c`
(`test_cdc_registers_usb_class_beside_eth`).

#### iperf3 server

`kernel/net/iperf3_proto.c` (wire protocol, pure) and
`kernel/net/iperf3d.c` (lwIP glue) implement the server side of the
iperf3 3.x protocol: 37-byte cookie, length-prefixed JSON parameters and
results, the state bytes, TCP data streams (cookie per stream), the UDP
"9876"/"6789" handshake, `-R`, `-O` omit accounting (results cover the
span after the omit period, as `iperf3 -s` reports them), `-n`/`-k` for a
sending server, ACCESS_DENIED for a second client, SERVER_ERROR for
unsupported options (`--bidir`, SCTP, UDP `-P` > 1, TCP `-P` > 4, blocks
over 128 KB). The stock client is run exactly as for Linux:

```
SLM-OS> iperf3 -s                 # or: iperf3d start [port]
server$ iperf3 -c <dut> -t 60 -O 2 -J
server$ iperf3 -c <dut> -t 60 -O 2 -J -R
server$ iperf3 -c <dut> -t 60 -O 2 -J -u -b 950M
server$ iperf3 -c <dut> -t 60 -O 2 -J -u -b 950M -R
SLM-OS> iperf3d status            # last test, bytes, Mbit/s, retransmits, UDP loss
```

Data path: a TCP receiver frees each pbuf and calls `tcp_recved` in the
recv callback; a TCP sender queues zero-copy `tcp_write`s from one
static 128 KB buffer, refilled from the sent callback and from
`iperf3d_poll()` (net_poll, core lock); a UDP sender paces datagrams to
the client's `-b` from `iperf3d_poll()`, at most 64 per poll. Nothing
prints per packet. Fields of the results the server returns (the client prints them as
`remote_*` and `*_tcp_congestion`):

- `cpu_util_total` / `cpu_util_system` (client: `remote_total`,
  `remote_system`): whole-system busy time during the test, from the
  scheduler's per-CPU tick accounting (CONFIG_AI_SCHEDULER builds, the
  Jetson and Pi 5 default): non-idle ticks summed over all CPUs divided
  by one CPU's wall ticks, a percentage of one CPU. It includes net_pump,
  interrupt time and every other task, unlike Linux's figure, which is
  the iperf3 process's own user + system time. Builds without the
  accounting report 0.
- `cpu_util_user` (`remote_user`): 0, because all SLM-OS code runs in the
  kernel.
- `congestion_used`: "reno" on TCP tests. lwIP's congestion control is
  Reno with RFC 3465 byte counting: slow start, congestion avoidance,
  fast retransmit after three duplicate ACKs, and fast recovery that ends
  on the first new ACK (no NewReno partial-ACK handling); Linux names
  that algorithm "reno".
- `jitter` (UDP into the server): RFC 3550 interarrival jitter from
  nanosecond arrival times (the platform counter) against the client's
  microsecond send stamps, kept as 16 x J in fixed point (no truncation
  bias) and reported to the picosecond.
- `retransmits` (TCP out of the server): sampled per poll from lwIP's RTO
  count and fast-recovery entries (lwIP keeps no per-connection total),
  so the evidence corroborates them from the peer (capture and `ss -ti`,
  `raw/tcp_dut_tx_server_view.txt`).

Timeline and counts as the stock client reports them (all checked
against a stock `iperf3 -s` 3.16 on the same host):

- The server sends TEST_START and TEST_RUNNING back to back once every
  stream is connected, as `iperf_run_server()` does, and starts its omit
  timer then. With `-O 2` the stock 3.16 client sometimes reports one
  omitted interval followed by a merged ~2 s interval that is not marked
  omitted: its omit timer and its periodic stats timer expire in the same
  tick, and when the omit timer runs first it resets the interval. This
  is client-side: against a stock 3.16 server on localhost it happened in
  9 of 12 UDP runs, 8 of 12 UDP `-R` runs and 10 of 12 TCP runs (3 s
  tests).
- UDP into the server: the client counts packets after its own omit
  instant, the server after its own (when it sent TEST_START, one-way
  delay earlier), so the server's post-omit count is higher by about
  one-way delay x packet rate (9 packets is ~110 us at 950 Mb/s; 24 is
  ~300 us including the client's TEST_START handling). Stock servers do
  the same: `iperf_run_server()` starts its omit timer when it sends
  TEST_START. The server cannot see the client's omit instant, so the
  window is not shifted. Loss is not affected: `errors` (the client's
  lost_packets) comes from sequence-number gaps (highest sequence seen
  minus packets received, minus reordered arrivals), exactly as
  `iperf_udp_recv()` computes it, not from comparing the two counts.
- UDP out of the server (`-R`): the server keeps sending until it reads
  TEST_END; datagrams sent after the client stopped counting are counted
  as sent but never as received or lost (loss is computed from sequence
  gaps among received datagrams). 73 packets is ~0.9 ms at 950 Mb/s.
  A stock server on localhost showed the same (22,330 sent, 22,321
  received, 0 lost). CMake `NET_IPERF3D_AUTOSTART=ON`
starts it at boot (default OFF). Verified in QEMU against a stock iperf3
3.16 client over user-mode networking (all four modes, JSON results
accepted). Tests: `kernel/tests/test_iperf3.c`, built on control-channel
captures of iperf3 3.16 talking to itself.

#### Bulk transfer (1 GiB axis)

`kernel/net/bulk_xfer.c` is the DUT side of
`docs/evidence/nic-25/tools/bulk_xfer.py` (the same protocol the Linux
reference used):

```
SLM-OS> bulk listen [MiB]          # store on TCP 5002; default 1024 MiB on Jetson
server$ python3 bulk_xfer.py send <dut> /tmp/nic25_1g.bin   # -> sha_match
server$ python3 bulk_xfer.py recv 300 &                     # listens on 5003
SLM-OS> bulk send <server>         # sends the stored bytes back
SLM-OS> bulk status                # bytes, us, Mbit/s, sha256
SLM-OS> bulk free                  # release the store
```

`bulk listen` allocates the store as 2 MiB PMM blocks (no contiguous
gigabyte needed) before it listens. The receive callback only copies;
a `bulk_sha` task on the last CPU hashes behind the receive cursor, so
when the server shuts down its write side the reply
`"<sha256-hex> <byte-count>\n"` follows as soon as the hash catches up.
`bulk send` sends from the store with zero-copy `tcp_write` and closes
after the last ACK. One transfer at a time; a transfer larger than the
store is aborted ("store full"). While `bulk listen` or `bulk free` is
growing or releasing the store (outside the lwIP core lock), incoming
connections, `bulk send` and a second `bulk listen`/`bulk free` are
refused as busy, and the hash task's busy flag and the job flag form a
sequentially consistent handshake, so no path reads or writes a freed
block. `bulk free` also refuses (listener stopped, store kept) while a
transfer that started after its stop is running or the hash task has
not left the store within 1 s, and a `bulk listen` whose grow runs out
of memory frees only the blocks it added. A `bulk send` sends the whole
store unless the last receive failed: a failed send (peer refused or
reset) leaves the store as it was, and the next send carries it all
(#1346: it sent 0 bytes and reported "sent", because the failed send's
state was read as a failed receive).
Tests: `kernel/tests/test_bulk_xfer.c` (reply line, block-crossing store
writes, listener alloc/free, refusals during a resize, hash-task
quiesce timeout, failed grow keeps the store, send after a failed send
carries the store over loopback).

#### Throughput tuning

Gigabit profile (`SLM_NET_PROFILE_GIGABIT`, Jetson and QEMU virt) in
`kernel/include/lwipopts.h`: `SLM_NET_TCP_WND_SEGS` 720,
`SLM_NET_TCP_SND_BUF_SEGS` 720, `SLM_NET_WND_SCALE` 5, `SLM_NET_TCP_TIMESTAMPS` 1,
`SLM_NET_PBUF_POOL_SIZE` 1024, `SLM_NET_OOSEQ_MAX_PBUFS` 768, `SLM_NET_MEM_SIZE` 4 MB,
`SLM_NET_TX_SINGLE_PBUF` 0, `SLM_NET_TCP_SACK_OUT` 1, `SLM_NET_TCP_MSS`
1460; each can be overridden with `-D`. Pi 5 and x86-64 keep the pre-#25
values until re-measured on their hardware.

What the NIC driver has to provide for the window to turn into
throughput: an RX ring that holds what the peer sends between two
`net_poll()` drains (at 1 Gb/s, 256 descriptors are ~3 ms), a TX ring
deep enough that `send()` rarely returns `NET_E_BUSY` (counted as
"ring-full retries" in `net status`, not as errors; TCP retries at once
from the next fill), `net_driver_rx_wake()` from the RX interrupt, and,
optionally, checksum offload through `net_driver.features`
(`NET_DRV_F_*`, contract in `net_driver.h`): lwIP then stops generating
or checking that checksum on that netif only. A driver with `send_sg`
receives each frame as its pbuf chain (up to `NET_TX_MAX_SEGS` segments)
instead of one flattened copy; returning `NET_TX_HELD` keeps the chain
referenced until the driver calls `net_driver_tx_release()` from
`tx_reap()` (`test_scatter_gather_send`).

On jetson-nano-2 the default gigabit profile, the RTL8168 driver's
1024/1024 rings, a 64-frame RX budget per poll and the MSI-X wake already
exceed the Linux reference (table above); no knob was changed for the
bench (`docs/evidence/nic-25/slmos/c3/tuning-log.md`).

CPU cost of the receive path: `net_poll()` receives each frame straight
into a `PBUF_POOL` pbuf (the old path copied it through a static buffer
first), lwIP's checksum is `slm_chksum` (64-bit words, four per loop)
and lwIP's `MEMCPY`/`SMEMCPY` and the bulk store use `slm_memcpy`
(8-byte words, RAM only; the kernel `memcpy` copies byte by byte). Both
live in `kernel/net/slm_chksum.c` and are checked against the reference
algorithm in `test_tcp_paws.c`. On jetson-nano-2 they cut CPU 0 during
a 1 GiB bulk receive from about 85% to about 70%. `net rx [direct|copy]`,
`net chksum [fast|ref]` and `net memcpy [fast|byte]` switch each one at
run time for A/B runs; `bulk status` prints CPU 0 and all-CPU use for
the last receive (AI scheduler builds; "n/a" without the scheduler's
tick counters or before a receive completes). While the pool is empty,
`pbuf_pool_err` counts one per drain-loop pass per interface (the driver
API has no "frame pending" op, so the direct path allocates first), plus
one per dropped frame (also counted in `rx_dropped`). Tests:
`test_net_rx_direct_path`.

The bulk sender must leave its socket send buffer to Linux autotuning.
An explicit `SO_SNDBUF` is clamped to `net.core.wmem_max` (212992 on a
stock host) and disables autotuning; with that ~416 KB buffer the
sender's per-chunk file read and hash left the socket empty once per
MiB in about half the runs (9.4-9.6 s per GiB instead of 9.13 s, with the
receiver's 1 MiB window open throughout). `tools/bulk_xfer.py` no longer
sets it (tuning-log.md, iteration 5).

### USB networking (Jetson, shipped path + archived bring-up)

The Jetson USB CDC-ECM path tracked in #266 is now shipped for the
validated `jetson-nano-2` lab topology: the onboard Realtek hub and the
RTL8153 behind it are enumerated after SLM-OS powers XUSB up from cold
(#1084), with no manual unplug/replug, then `net init`, DHCP, and ping
all succeed. (It first shipped on the kexec path, with Linux handing the
attached hub over; ADR 0018 removed that path.) The detailed bring-up and
dead-end investigation record is archived at
[`docs/archive/plans/jetson-usb-networking-plan.md`](archive/plans/jetson-usb-networking-plan.md).
Follow-on broadening work is tracked in #384, #385, #386, and #387.

**Phase 1** landed a platform-neutral USB core:

- `kernel/include/usb.h` — `struct usb_device`, `struct usb_urb`,
  `struct usb_hcd` ops table, standard descriptor layouts, and
  standard request constants.
- `kernel/usb/core/usb_core.c` — HCD registration, URB
  submit / wait / cancel, descriptor parser (skips alternate
  settings != 0 and class-specific descriptors), and the 10-step
  root-port enumeration state machine (port reset → GET_DESCRIPTOR
  stub → SET_ADDRESS → full descriptor → config tree → parse →
  SET_CONFIGURATION → endpoint_configure).
- `kernel/tests/test_usb_core.c` — 42 unit tests against a mock HCD:
  URB lifecycle, URB cancel on a pending transfer, URB submit-wait
  timeout (deferred control + cancel-on-expiry), descriptor parse
  (valid, too-short input, invalid header, bad-bLength config
  header, orphan endpoint, alt-setting skip, interface-table
  overflow, endpoint-table overflow), full enumeration plus every
  error-injection branch (port reset failure, device open failure,
  SET_CONFIGURATION failure, endpoint_configure failure, generic
  control-msg failure), device_close symmetry (fires on every
  post-open error, does NOT fire when port_reset or device_open
  failed), speed propagation, return-code contract (HCDs returning
  a positive status-enum value are normalised to -USB_URB_IO_ERROR),
  null-HCD / null-URB guards, and `usb_core_hotplug_poll`
  (#309 re-plug entry: no-HCD safety, no-device-connected no-op,
  attach enumeration, idempotence, enumerate-failure propagation).

The core compiles on every platform (QEMU, Pi 5, Jetson, x86-64);
HCD drivers that register against it are gated per-platform. The
mock HCD has no hardware dependency, so `make test` runs the full
suite on the host QEMU build.

Phases 2-5 will add the CDC-ECM class driver, the XHCI host driver
(`kernel/drivers/usb/xhci/`), the `net_driver` glue, and the
reliability sweep (`labctl boot_test --count 10` with DHCP + ping).

**Phase 2** landed the CDC-ECM class driver on top of the Phase 1 core:

- `kernel/include/cdc_ecm.h` — public API (`cdc_ecm_probe_and_register`,
  `cdc_ecm_reset` test hook, test-visible MAC parser, counters).
- `kernel/usb/class/cdc_ecm.c` — probe (CDC control + data interface
  scan, Ethernet functional descriptor walk, `iMACAddress` string
  decode with locally-administered fallback), static 4-slot RX and
  4-slot TX pools (2 KB per buffer, BSS today — Phase 3A XHCI
  decides on NC-memory relocation), and a `struct net_driver` that
  plugs directly into the existing `lwip_slm` glue.
- `kernel/tests/test_cdc_ecm.c` — 29 unit tests against a CDC-ECM-
  shaped mock HCD. Every public symbol and every error-injection
  branch in `cdc_ecm.c` is covered: MAC-string parser edge cases,
  full probe + driver registration, net `init` RX submission,
  `send` (happy path, pool exhaustion, oversized, null), `recv`
  (happy path, empty, small buffer truncation), fallback MAC
  synthesis, probe rejection of non-CDC devices, pre-probe op
  rejection (`NET_E_NOT_INIT`), `cdc_ecm_poll` safety, default MTU
  when `wMaxSegmentSize == 0`, probe success when the functional
  descriptor is absent, RX-error drop, and the Phase 4 chain
  (`cdc_ecm_reset` forces re-probe; `net_poll` binds on
  enumeration; idempotent after bind; safe with no HCD).

**Phase 3A** (XHCI host controller) — status as of 2026-04-19:

| Step | Status | Notes |
|---|---|---|
| 1-4 (capability probe, halt, ring allocation, NO_OP) | ✅ | Originally mothballed 2026-04-18; unblocked by PR #303 |
| SMMU blocker | ✅ | PR #303 — a Linux kernel module (removed in #1252) suppressed arm-smmu's `.shutdown` callback and installed an identity IOMMU mapping for SLM-OS's NC region, so inherited SMMU state was usable across kexec (kexec-path history) |
| 5 (port scan, slot addressing) | ✅ | PR #308 — `xhci_hcd_port_status`, `xhci_hcd_port_reset`, `xhci_hcd_device_open` with ENABLE_SLOT + ADDRESS_DEVICE(BSR=1), intercepted SET_ADDRESS |
| 6 (control transfers) | ✅ | PR #308 — Setup / Data / Status Stage TRB builders + EP0 dispatch |
| 7 (CONFIGURE_ENDPOINT + bulk) | ✅ | PR #308 — per-endpoint transfer-ring allocation, Normal TRB for bulk/interrupt |
| Post-kexec retained hub handoff (history, removed in ADR 0018) | ✅ then | On `jetson-nano-2`, the Linux helper deauthorized the USB2 root hub before `kexec`, preserves the cleaned addressed slot-1 handoff, and skips only the stale slot-3 handoff. SLM-OS adopts the retained high-speed Realtek root hub with no manual re-plug. |
| Minimal hub support | ✅ | `usb_core` has one-tier USB 2.0 hub scaffolding sufficient for the current Jetson lab path. The walker (#575) iterates every downstream port and commits to the first one that exposes a CDC-ECM configuration — non-CDC peripherals (keyboards/mice plugged into a USB-A pass-through dongle) are released via `device_close` and skipped. Still single-device-bound and single-tier (no hub-of-hub traversal). |
| General USB host support beyond the current NIC path | ☐ Planned | Tracked in #384. The next step is to replace the current one-tier/root-hub-specific model with generic multi-device topology, hotplug, alternate-setting, and class-binding support. See `docs/archive/plans/usb-host-generalization-plan.md`. |
| Phase 4 (lwIP integration) | ✅ | Validated on both `jetson-nano-2` (CDC-ECM on hub port 3, no other peripherals) and `jetson-nano-1` (CDC-ECM on hub port 3, low-speed HID on hub port 1 — the hub-walker fix in #575 makes this path work). `cdc_ecm` binds Config 2, DHCP succeeds, and `ping` to the gateway round-trips in ~2 ms on both. |

Source layout in `kernel/drivers/usb/xhci/`:

| File | Content |
|---|---|
| `xhci.c` | Controller init, capability/operational register setup, command ring, NO_OP, `xhci_op_r32/w32`, `xhci_ring_doorbell`, `xhci_cmd_submit_and_wait`, `xhci_event_ring_drain`, HCD op table |
| `xhci_regs.h` | Register offsets and bitfield macros |
| `xhci_ring.{c,h}` | Transfer-ring allocation + TRB enqueue with PCS flip |
| `xhci_trb.h` | TRB layout + completion-code macros |
| `xhci_ctx.h` | Slot / EP / Input context layout helpers keyed by DCI (CSZ-aware byte offsets, no overlaid C structs) |
| `xhci_internal.h` | Cross-TU shared state (non-static via `extern`) and HCD-op prototypes |
| `xhci_trb_build.h` | Pure-logic Setup/Data/Status/Normal TRB builders (shared with tests) |
| `xhci_attach.h` | `STALE → WAIT_RECONNECT → FRESH` hot-plug state machine (pure logic, unit-tested) |
| `xhci_device.c` | `port_status`, `port_reset`, `device_open` (ENABLE_SLOT, ADDRESS_DEVICE BSR=1), `device_close`, `endpoint_configure` |
| `xhci_xfer.c` | `submit_urb` (control + bulk), `cancel_urb`, `poll`, transfer-event dispatcher; intercepts USB `SET_ADDRESS` since xHCI handles addressing |
| `xhci_tegra.{c,h}` | Tegra234-specific FPCI / BAR2 register access + firmware header readout |

Tests covering the Phase 3A path (all run on every platform via
`make test`):

- `kernel/tests/test_xhci_ring.c` — 9 ring-allocation / enqueue
  tests.
- `kernel/tests/test_xhci_tegra.c` — 6 Tegra234 wrapper offset + CSB
  paging tests.
- `kernel/tests/test_xhci_device.c` — 26 tests: PORTSC decode (6
  speeds + change-bit isolation + NULL-safety), context layout
  (stride, offsets, DCI math, CSZ=0+CSZ=1 accessor round-trip +
  neighbour non-bleed), hot-plug attach state machine (all 6
  transitions + full replug walkthrough + idempotence).
- `kernel/tests/test_xhci_xfer.c` — 14 TRB builder tests pinning
  every bit (Setup TRT field, Data Stage DIR + ISP + length
  truncate + 64-bit buffer, Status Stage IOC, Normal TRB IOC+ISP,
  scratch-zeroing invariant).

On other platforms networking continues to work via virtio-net
(QEMU + x86-64) and MACB (Pi 5).

### Build-Time Configuration

Networking is gated behind the `ENABLE_NETWORKING` CMake option, which
defaults `ON` on platforms that have a driver (QEMU_VIRT, X86_64) and
`OFF` on the others. The option controls both the lwIP library
compilation and the `ENABLE_NETWORKING` preprocessor define used in
`test_net.c`, `shell.c`, `main.c`, and `test_harness.c`:

```c
#if defined(ENABLE_NETWORKING)
// Networking code
#endif
```

To enable networking on a platform without a driver, write a new
`struct net_driver` implementation, register it during platform init,
and add `-DENABLE_NETWORKING=ON` to the CMake invocation.

---

## API Reference

### Error codes

Public `net_*` functions return 0 (`NET_OK`) on success and a negative
`enum net_error` value on failure. Enum values:

| Code | Value | Meaning |
|---|---|---|
| `NET_OK` | 0 | Success |
| `NET_E_GENERIC` | -1 | Catch-all (preserved for source compat) |
| `NET_E_NOT_INIT` | -2 | Networking subsystem not initialized |
| `NET_E_NO_DRIVER` | -3 | No `net_driver` registered |
| `NET_E_NO_DEVICE` | -4 | Driver couldn't find hardware |
| `NET_E_NO_MEM` | -5 | Allocation failed (pbuf / pmm / pool) |
| `NET_E_BUSY` | -6 | Operation in progress (pending ping, queue full) |
| `NET_E_TIMEOUT` | -7 | TX completion, DHCP bind, ARP resolve |
| `NET_E_INVAL` | -8 | Bad argument (NULL, out of range) |
| `NET_E_TOO_LARGE` | -9 | Packet exceeds MTU |
| `NET_E_LINK_DOWN` | -10 | Physical link down |
| `NET_E_PROTO` | -11 | Feature negotiation / version mismatch |

All codes are ≤ 0, so existing `if (rc < 0)` checks continue to work
when upgrading callers. `net_strerror(int)` returns a short human
description for logging and diagnostics.

### net_ip4_addr

Create IPv4 address in network byte order.

```c
uint32_t addr = net_ip4_addr(10, 0, 2, 15);
```

### net_ip_to_str

Convert IP address to string.

```c
char buf[16];
net_ip_to_str(addr, buf);  // "10.0.2.15"
```

### net_str_to_ip

Parse IP address from string.

```c
uint32_t addr;
if (net_str_to_ip("10.0.2.15", &addr) == 0) {
    // Success
}
```

### net_ping

Send ICMP echo request with callback.

```c
void my_callback(uint16_t seq, uint32_t addr, uint32_t rtt_ms,
                 bool success, void *user) {
    if (success) {
        uart_printf("Reply: seq=%d, rtt=%dms\n", seq, rtt_ms);
    }
}

net_ping(net_ip4_addr(10, 0, 2, 2), 1, my_callback, NULL);

// Must poll for response
while (!done) {
    net_poll();
}
```

### DHCP Control

```c
/* Adjust the bind timeout before starting DHCP (tests, diagnostics) */
net_set_dhcp_timeout_ms(500);  /* 500 ms */
net_enable_dhcp();

/* Poll for a bit, then check status */
for (int i = 0; i < 100; i++) net_poll();

struct net_info info;
net_get_info(&info);
switch (info.dhcp_status) {
    case NET_DHCP_BOUND:    uart_puts("lease acquired"); break;
    case NET_DHCP_PENDING:  uart_puts("still waiting");  break;
    case NET_DHCP_FAILED:   uart_puts("timed out");      break;
    case NET_DHCP_DISABLED: uart_puts("not running");    break;
}
```

For tests that need deterministic fallback without racing the packet
receive path, call `net_dhcp_check_timeout()` directly after setting
`net_set_dhcp_timeout_ms(0)`.

### net_register_driver

Platform hook called during kernel init so the lwIP netif adapter can
route packet I/O through a NIC-specific driver without a per-platform
`#ifdef` in `lwip_slm.c`.

```c
static int my_nic_init(void)       { ...  return 0; }
static int my_nic_send(const void *buf, size_t len)  { ... }
static int my_nic_recv(void *buf, size_t max_len)    { ... }
static void my_nic_get_mac(uint8_t mac[6])           { ... }
static bool my_nic_link_status(void)                 { ... }

static const struct net_driver my_nic_driver = {
    .name        = "my-nic",
    .init        = my_nic_init,
    .send        = my_nic_send,
    .recv        = my_nic_recv,
    .get_mac     = my_nic_get_mac,
    .link_status = my_nic_link_status,
};

/* From platform init (kernel/src/main.c), before net_init(): */
net_register_driver(&my_nic_driver);
```

---

## Testing

Network tests are in `kernel/tests/test_net.c`. They fall into three tiers:

**Tier 1 — IP utility functions** (run on any platform with
`ENABLE_NETWORKING`, no device required):

| Test | Description |
|------|-------------|
| `test_net_ip4_addr_*` | Address creation + edge cases |
| `test_net_ip_to_str_*` | Address-to-string conversion |
| `test_net_str_to_ip_valid` / `_invalid` | Parser correctness |
| `test_net_ip_roundtrip` | Parse/format consistency |
| `test_net_get_info_*` | Info-query edge cases |
| `test_net_commands_without_init` | Graceful failure pre-init |
| `test_net_get_stats_*` | Stats-struct safety |

**Tier 2 — virtqueue ring bookkeeping** (QEMU_VIRT only; exercises
the MMIO driver's `virtqueue_add_buf` / `virtqueue_get_buf` against
a synthetic virtqueue in BSS):

| Test | Description |
|------|-------------|
| `test_virtqueue_add_buf_*` | Descriptor allocation, flags, exhaustion |
| `test_virtqueue_avail_idx_beyond_size` | Avail ring wrap at TVQ_SIZE |
| `test_virtqueue_get_buf_*` | Used ring read-back and descriptor free |
| `test_virtqueue_add_two_distinct_buffers` | Independent slots |

**Tier 3 — live integration against QEMU's virtio-net device** (runs
on both ARM64 MMIO and x86-64 PCI paths):

| Test | Description |
|------|-------------|
| `test_net_driver_registered` | Platform init hooked `net_register_driver()` |
| `test_net_init_live` | Driver probes device, reads MAC, brings link UP; on a `net_init` failure it skips only when no NIC driver is registered, otherwise it fails with the driver error (#1347) |
| `test_net_poll_after_init` | Recv path doesn't fault on empty ring |
| `test_net_auto_dhcp_at_boot` | `NET_DHCP_AT_BOOT=ON` starts DHCP during init |
| `test_net_dhcp_binds` | QEMU SLIRP answers DISCOVER → BOUND state |
| `test_net_dhcp_fallback` | Forced timeout → `NET_DHCP_FAILED`, static IP restored |
| `test_net_shutdown_clears_in_tree_listeners` | `net_shutdown` releases telnetd and telemetryd; `net_init` restores both on their ports |
| `test_net_restart_each_service_accepts` | 3 restarts: no listener left without an owner, nothing running while down, then telnetd, telemetryd, iperf3d and (NET_SSHD) sshd accept on 127.0.0.1 on their original ports (#1415) |
| `test_net_restart_then_sshd_stop_keeps_other_listeners` | NET_SSHD only: after a restart, `sshd_stop` refuses only sshd's port; the other listeners still accept, and `sshd_start` brings sshd back (#1415) |
| `test_net_shutdown_leaves_unowned_listener_open` | A listener not in the owner table is warned about and left open, not freed behind its holder's back (#1415) |
| `test_net_driver_tx` | Raw 64-byte frame traverses the TX virtqueue to completion |
| `test_net_driver_has_tx_reap` | Driver exposes the async TX reap op (#204) |
| `test_net_send_returns_quickly` | `send()` returns in <50 ms — guards against the spin-wait regression (#204) |
| `test_net_send_oversized_rejected` | 2048-byte packet rejected with `NET_E_TOO_LARGE` (#204) |
| `test_net_send_pool_exhaustion` | 32 submits without intervening poll never hit an unexpected error — only 0 or `NET_E_BUSY` (#204) |
| `test_net_burst_8_sends_async` | 8 back-to-back submits succeed without blocking; pool absorbs them; `net_poll()` drains completions (#204) |
| `test_net_irq_handler_registered` | MMIO driver called `gic_register_handler` — dispatch table points to `virtio_net_irq_handler` for the runtime IRQ (#204) |
| `test_net_irq_handler_drains_tx` | Direct handler invocation bumps `virtio_net_get_irq_count()` and drains the TX used ring (#204) |
| `test_net_msix_enabled` | PCI driver enabled MSI-X during init (#204 item 3) |
| `test_net_msix_vector_is_in_range` | MSI-X vector is in the 50-63 reserved range (#204 item 3) |
| `test_net_msix_handler_drains_tx` | Direct handler invocation bumps `virtio_net_pci_get_irq_count()` and drains the TX used ring (#204 item 3) |
| `test_net_mmio_watchdog_quiet` / `test_net_pci_watchdog_quiet` | Watchdog stays silent on normal TX burst + drain (#204 item 4) |
| `test_net_mmio_watchdog_fires_on_stall` / `test_net_pci_watchdog_fires_on_stall` | Synthetic trigger bumps the stall counter exactly once (#204 item 4) |
| `test_net_require_dhcp_bound` | Some interface reaches a DHCP bind within 20 s; every board with a NIC, QEMU included (#1347, `docs/testing.md` "Network Requirement") |
| `test_net_require_loopback_tcp_round_trip` | 1460-byte TCP echo over 127.0.0.1 through the loopback netif (#1347) |

**Tier 4 — USB core against a mock HCD** (`kernel/tests/test_usb_core.c`,
runs on every platform the test harness builds for — the mock HCD has
no hardware dependency):

| Test | Description |
|------|-------------|
| `test_urb_status_strings` | `usb_urb_status_str` handles every enum value plus a bad value |
| `test_hcd_registration` | `usb_core_register_hcd` / `usb_core_get_hcd` round-trip |
| `test_start_and_enumerate` | Happy-path boot → enumeration → CONFIGURED |
| `test_enumerate_no_device` | Empty root port leaves `usb_core_first_device()` NULL |
| `test_enumerate_speed_low_propagates` | Reported port speed is recorded on `dev->speed` |
| `test_enumerate_port_reset_failure` | `port_reset != 0` bails before SET_ADDRESS |
| `test_enumerate_device_open_failure` | `device_open != 0` bails before any control transfer |
| `test_enumerate_set_config_failure` | SET_CONFIGURATION failure leaves the device un-exposed |
| `test_enumerate_endpoint_configure_failure` | `endpoint_configure != 0` unwinds the enumeration |
| `test_enumerate_control_failure` | Early GET_DESCRIPTOR failure bails without addressing |
| `test_enumerate_resets_previous_device` | Failed re-enumerate must clear stale `first_device()` |
| `test_descriptor_parse` | End-to-end parse populates ifaces + endpoints correctly |
| `test_find_endpoint_direction_filter` | IN vs OUT selection works on a mixed-direction interface |
| `test_find_endpoint_mismatch` | Missing ep / unknown iface / NULL dev return NULL |
| `test_descriptor_parse_invalid_header` | Non-CONFIGURATION top-level descriptor rejected |
| `test_descriptor_parse_too_short` | Undersized blob rejected without crashing |
| `test_descriptor_parse_bad_config_blength` | Config header with `bLength != 9` rejected before `p` advances |
| `test_descriptor_parse_oversized_rejected` | `raw_config_len > sizeof(raw_config)` rejected (prevents OOB walker read) |
| `test_descriptor_parse_exact_cap_accepted` | `raw_config_len == sizeof(raw_config)` accepted (off-by-one guard on the cap) |
| `test_hcd_reregister_same_is_silent` | Re-registering the same HCD pointer and clearing via NULL both stay silent — only a genuine two-HCD fight warns |
| `test_descriptor_parse_interface_overflow` | More than `USB_MAX_INTERFACES_PER_DEV` interfaces: first N accepted, rest dropped without smearing their endpoints onto earlier interfaces |
| `test_descriptor_parse_endpoint_overflow` | More than `USB_MAX_ENDPOINTS_PER_DEV` endpoints: first N accepted, rest dropped |
| `test_descriptor_parse_orphan_endpoint` | Endpoint before any interface is skipped |
| `test_cancel_pending_urb` | Deferred URB → `usb_cancel_urb` → status CANCELLED |
| `test_cancel_with_no_hcd` | `usb_cancel_urb` returns `-USB_URB_IO_ERROR` for missing HCD / NULL URB |
| `test_submit_urb_no_hcd` | Graceful failure with negative return when no HCD is registered |
| `test_submit_urb_null_args` | NULL urb / NULL dev rejected without dereference |
| `test_submit_urb_hcd_positive_normalized` | HCD returning positive status-enum value is normalised to `-USB_URB_IO_ERROR` (contract shield) |
| `test_poll_no_hcd_is_safe` | `usb_core_poll` is a no-op with no HCD |
| `test_poll_calls_hcd` | `usb_core_poll` dispatches to `hcd->poll` every call |
| `test_control_msg_timeout` | Deferred control URB → `usb_wait_urb` times out, cancels, and returns `-USB_URB_TIMEOUT` |
| `test_enumerate_closes_device_on_control_failure` | Post-open control failure fires `hcd->device_close` exactly once |
| `test_enumerate_closes_device_on_set_config_failure` | Deep-pipeline SET_CONFIGURATION failure fires `hcd->device_close` |
| `test_enumerate_no_close_on_port_reset_failure` | Pre-open port_reset failure does NOT call `device_close` (nothing to release) |
| `test_enumerate_no_close_on_device_open_failure` | Failed `device_open` does NOT call `device_close` (HCD owns its own partial state) |
| `test_control_msg_returns_actual_length` | `usb_control_msg` returns bytes transferred on success |
| `test_control_msg_unknown_request_returns_error` | Unknown request → negative return |
| `test_hotplug_poll_no_hcd_is_safe` | `usb_core_hotplug_poll` called before any HCD registration returns 0 without crashing |
| `test_hotplug_poll_no_device_connected` | Mock HCD reports disconnected → no enumerate, no `device_open` |
| `test_hotplug_poll_enumerates_on_attach` | Port reports connected → hotplug_poll drives full enumeration, returns 1 |
| `test_hotplug_poll_idempotent_after_enumeration` | Once a device is present, subsequent polls return 0 and do not re-open the device — safe to call every `net_poll` tick |
| `test_hotplug_poll_propagates_enumerate_failure` | Port connected but `device_open` fails → hotplug_poll returns the negative error, no stale device |

**Tier 5 — CDC-ECM class driver against a mock HCD**
(`kernel/tests/test_cdc_ecm.c`, runs on every platform the test
harness builds for with `ENABLE_NETWORKING=ON`):

| Test | Description |
|------|-------------|
| `test_parse_mac_string_happy` | 12-hex-char UTF-16LE string descriptor decodes to the expected 6-byte MAC |
| `test_parse_mac_string_rejects_short_buffer` | 25-byte input rejected (header says 26) |
| `test_parse_mac_string_rejects_wrong_type` | Non-`USB_DT_STRING` header rejected |
| `test_parse_mac_string_rejects_non_ascii` | Any non-zero high byte of a UTF-16 unit rejected |
| `test_parse_mac_string_rejects_non_hex` | Any non-`[0-9a-fA-F]` character rejected |
| `test_parse_mac_string_null_args` | NULL `desc` or NULL output buffer rejected |
| `test_probe_binds_and_registers` | Full probe → `net_register_driver` → MAC/MTU/endpoints all visible via public API |
| `test_probe_skips_when_no_device` | `usb_core_first_device() == NULL` → probe returns 0 and leaves no driver registered |
| `test_net_init_queues_rx_urbs` | `net_driver->init()` submits exactly one bulk IN URB per RX slot (4) |
| `test_send_goes_to_bulk_out` | `send(buf, len)` copies the payload into a bulk-OUT URB and completes exactly once |
| `test_send_busy_when_pool_full` | Submitting `CDC_ECM_TX_SLOTS + 1` without `tx_reap` returns `NET_E_BUSY`; after reap, the next submit succeeds |
| `test_send_rejects_oversized` | Payload larger than `CDC_ECM_BUF_SIZE` returns `NET_E_TOO_LARGE` |
| `test_send_rejects_null` | NULL buffer or zero length returns `NET_E_INVAL` |
| `test_recv_returns_frame_and_resubmits` | Completed bulk-IN URB → `recv()` returns the frame + re-submits its URB so the RX pool stays full |
| `test_recv_zero_when_nothing_ready` | `recv()` with no completions returns 0 (caller retries on next poll) |
| `test_recv_handles_small_buffer` | `recv(buf, 32)` on a 128-byte frame copies exactly 32 bytes and does not scribble past |
| `test_mac_fallback_when_imac_zero` | `iMACAddress == 0` → synthesised locally-administered MAC, unicast bit clear |
| `test_probe_rejects_non_cdc_device` | Device with no CDC control/data interface pair fails probe with negative return AND clears `link_status`/MAC from a previous successful probe |
| `test_probe_failure_clears_public_mac` | Failed probe clears `cdc_ecm_get_mac()` back to NULL (regression guard on probe-resets-state) |
| `test_net_driver_ops_fail_when_unprobed` | `init` / `send` / `recv` on the registered driver all return `NET_E_NOT_INIT` when a subsequent probe failed |
| `test_poll_before_probe_is_noop` | `cdc_ecm_poll` does NOT dispatch to `hcd->poll` when unprobed (guards the `if (cdc.probed)` gate) |
| `test_poll_after_probe_dispatches_to_hcd` | `cdc_ecm_poll` dispatches to `hcd->poll` exactly once per call after a successful probe |
| `test_default_mtu_when_mss_zero` | Functional descriptor with `wMaxSegmentSize == 0` → driver falls back to 1514 |
| `test_probe_without_functional_descriptor` | Absent Ethernet functional descriptor → probe still succeeds with synthesised MAC + default MTU |
| `test_rx_completion_error_drops_slot` | Bulk-IN URB completing with `USB_URB_STALL` bumps the RX counter but leaves no payload for `recv()` (driver never forwards errored frames) |
| `test_cdc_ecm_reset_forces_reprobe` | After a successful bind, `cdc_ecm_reset()` clears the probed flag so the next `cdc_ecm_probe_and_register()` re-runs the full flow; re-registration targets the same driver pointer (Phase 4 public test-hook contract) |
| `test_net_poll_binds_cdc_ecm_on_enumeration` | First `net_poll()` call with a usb_core that's seen enumeration invokes `cdc_ecm_probe_and_register` and ends with `net_get_driver()` populated — the Phase 4 wiring chain |
| `test_net_poll_is_idempotent_after_bind` | 50 subsequent `net_poll()` ticks keep the same driver pointer (no re-probe, no re-register) — safe to call on every tick from `net_pump_task` |
| `test_net_poll_no_hcd_is_safe` | `net_poll()` called before any HCD / device exists doesn't crash and doesn't register a driver (the cold-start path `net_pump_task` hits before `net_init`) |

**Tier 6 — XHCI ring primitives** (`kernel/tests/test_xhci_ring.c`,
runs on every platform; Phase 3A mothballed code kept for regression
coverage per `docs/archive/plans/jetson-usb-networking-plan.md` §8):

| Test | Description |
|------|-------------|
| `test_ring_init_rejects_null` | `xhci_ring_init` rejects NULL ring + NULL TRB buffer |
| `test_ring_init_rejects_tiny` | `num_trbs < 4` rejected (need room for Link TRB + producer slots) |
| `test_ring_init_zeroes_and_writes_link` | Init zeroes the buffer and writes a Link TRB with `TYPE=Link`, `TC=1`, cycle=0 |
| `test_enqueue_rejects_null` | `xhci_ring_enqueue` rejects NULL ring / NULL TRB |
| `test_enqueue_sets_cycle_to_pcs` | Enqueued TRB's cycle bit always matches ring PCS regardless of what the caller's TRB carried |
| `test_enqueue_preserves_non_cycle_bits` | IOC / IDT / chain flags pass through unchanged — only the cycle bit is rewritten |
| `test_enqueue_copies_payload` | All four dwords of the caller's TRB are copied into the ring slot |
| `test_enqueue_wraps_at_link_trb` | 8-TRB ring → 7 usable slots; the 8th enqueue wraps to slot 0, toggles PCS, flips the Link TRB's cycle bit so the HC follows it |
| `test_enqueue_double_wrap_toggles_pcs_back` | Two full wraps bring PCS back to the starting value (1 → 0 → 1) |
| `test_event_ring_init` | `xhci_event_ring_init` zeroes the buffer and sets dequeue=0, ECS=1 |
| `test_event_ring_peek_empty` | Empty ring (all cycle=0, ECS=1): peek returns false; dequeue doesn't advance |
| `test_event_ring_peek_consumes_matching_cycle` | Synthetic event with cycle=ECS: peek returns it, advances dequeue, second peek sees mismatch |
| `test_event_ring_peek_wraps_and_toggles_ecs` | 4 events consumed in a 4-TRB ring: dequeue wraps to 0, ECS toggles 1→0, subsequent peek against stale cycle=1 slots returns false |
| `test_event_ring_dequeue_phys` | `xhci_event_ring_dequeue_phys` = base + dequeue × 16 (for ERDP programming) |
| `test_event_ring_peek_null_args` | NULL ring / NULL out-param rejected without dereference |
| `test_event_ring_peek_then_dequeue_phys_tracks_advance` | After every successful peek, `xhci_event_ring_dequeue_phys` reports the next-to-consume slot; regression cover for `xhci_send_noop` writing ERDP on every consumed event |
| `test_event_ring_peek_skip_then_match_advances_through_all` | Models `xhci_send_noop`'s skip-and-continue loop: stale completion in slot 0 + real completion in slot 1 — both are consumed, both advance `dequeue_phys` |
| `test_event_ring_dequeue_phys_after_wrap` | After a full lap (dequeue wraps, ECS toggles), `dequeue_phys` points at the ring base rather than past the end — guard against ERDP arithmetic going off the end |
| `test_erst_entry_layout` | Event Ring Segment Table entry is 16 bytes, fields at spec-mandated offsets (xHCI 1.2 §6.5) — catches regressions from accidental padding after the driver switched ERST storage to `ncmem_alloc` |

**Tier 7 — Tegra234 XHCI wrapper + CSB paging** (`kernel/tests/test_xhci_tegra.c`,
runs on every platform; Phase 3A.2 of #266 IFR-bringup revival per
`docs/archive/plans/jetson-usb-networking-plan.md` §9-10):

| Test | Description |
|------|-------------|
| `test_csb_page_math_zero` | CSB address 0 decomposes to page=0, offset=0 |
| `test_csb_page_math_falc_cpuctl` | `XUSB_FALC_CPUCTL` (0x100) → page=0, offset=0x100 |
| `test_csb_page_math_mp_apmap` | `XUSB_CSB_MP_APMAP` (0x10181c) → page=0x80c, offset=0x01c — the exact value used to prove CSB paging control works on hardware |
| `test_csb_page_math_mp_iload_base_hi` | `XUSB_CSB_MP_ILOAD_BASE_HI` (0x101a08) → page=0x80d, offset=0x008 — different page from APMAP, rules out accidental fixed-value decoding |
| `test_csb_page_math_aru_scratch0` | `XUSB_CSB_ARU_SCRATCH0` (0x100100) → page=0x800, offset=0x100 — interesting corner case |
| `test_csb_page_math_roundtrip_boundaries` | For a sampled set of addresses including 0x1ff / 0x200 / 0xffffffff, `(page_select(x) << 9) \| page_offset(x) == x` |
| `test_csb_page_math_masks_are_sane` | CSB_PAGE_SELECT_SHIFT=9, SELECT_MASK=0x7fffff (23 bits), OFFSET_MASK=0x1ff (9 bits) — catches silent drift that would route CSB reads to the wrong register |
| `test_fpci_cfg_offsets_match_linux` | FPCI register offsets CFG_1/4/7/ARU_C11_CSBRANGE/CSB_BASE_ADDR match `linux-xhci-tegra.c` verbatim |
| `test_fpci_cfg1_bus_master_bit` | IO_SPACE_EN=bit 0, MEM_SPACE_EN=bit 1, BUS_MASTER_EN=bit 2 |
| `test_fpci_bar_address_masks` | BASE_ADDR_SHIFT=15 / MASK=0x1ffff (BAR0, 32 KB aligned); BASE2_ADDR_SHIFT=16 / MASK=0xffff (BAR2, 64 KB aligned) |
| `test_bar2_offsets_match_linux` | BAR2 ARU_MBOX_CMD/DATA_IN/DATA_OUT/OWNER, FW_SCRATCH, CSBRANGE, CSB_BASE_ADDR offsets match Linux reference |
| `test_falcon_csb_offsets_match_linux` | CSB offsets FALC_CPUCTL/BOOTVEC/DMACTL, ARU_SCRATCH0, MP_ILOAD_BASE_LO/HI, MP_APMAP match Linux reference |
| `test_falcon_cpuctl_bits` | STARTCPU=bit 1, STATE_HALTED=bit 4, STATE_STOPPED=bit 5 — pinned because Path 3 in §10.5 may write STARTCPU via CSB |
| `test_fw_header_created_time_offset` | `fwimg_created_time` is at byte offset 44 in the firmware header |
| `test_fw_ioctl_shift` | FW_IOCTL_TYPE_SHIFT=24, FW_IOCTL_CFGTBL_READ=17 — pinned despite the mailbox path being unsafe to call (see §9.2) |

**Tier 8 — XHCI port/context/hot-plug** (`kernel/tests/test_xhci_device.c`,
runs on every platform; covers Phase 3A Step 5 + #309 re-plug state machine):

| Test | Description |
|------|-------------|
| `test_portsc_disconnected` | CCS=0 decodes to connected=false, speed=UNKNOWN regardless of speed bits |
| `test_portsc_high_speed` / `_full_speed` / `_low_speed` / `_super_speed` | Each USB speed ID decodes to the correct `enum usb_speed` |
| `test_portsc_unknown_speed_id` | Reserved speed ID → connected=true, speed=UNKNOWN, return=false so callers can flag |
| `test_portsc_ignores_change_bits` | PRC / PEC / CSC do not perturb the (connected, speed) decode |
| `test_portsc_null_output_safe` | Decode with both output pointers NULL does not crash |
| `test_ctx_stride_matches_csz` | `xhci_ctx_stride(false)==32`, `(true)==64` — CSZ=0/1 baseline |
| `test_ctx_dev_bytes` / `_in_bytes` | Device Context = 32 contexts, Input Context = 33 contexts, at either stride |
| `test_ctx_dev_offset` / `_in_offset` | DCI-indexed byte offsets for both CSZ sizes |
| `test_dci_ep_addresses` | `bEndpointAddress` → DCI math (ep 1 OUT→2, ep 15 IN→31, etc.) |
| `test_ctx_accessor_round_trip_csz0` / `_csz1` | Writes at DCI N land at the exact byte offset for that stride |
| `test_ctx_dev_neighbours_csz0` / `_csz1` | Write at DCI 3/5/7, confirm DCI 2/4/6/8 stay zero — catches CSZ=1 padding-split-across-DCI bugs |
| `test_attach_wait_reports_disconnected_while_empty` | WAIT_RECONNECT + CCS=0 stays, reports disconnected |
| `test_attach_wait_reconnect_advances_on_attach` | WAIT_RECONNECT + CCS=1 advances to FRESH and surfaces the speed |
| `test_attach_fresh_passes_through_connected` / `_disconnect` | FRESH reports the raw CCS+speed; stays in FRESH regardless |
| `test_attach_is_idempotent` | Repeated calls with the same inputs keep `transitioned=false` and `report_connected` stable |

**Tier 9 — XHCI TRB builders** (`kernel/tests/test_xhci_xfer.c`,
runs on every platform; covers Phase 3A Step 6 + 7b TRB construction):

| Test | Description |
|------|-------------|
| `test_setup_stage_no_data` / `_data_out` / `_data_in` | Setup Stage TRT field (0/2/3), IDT bit, cycle bit, 8-byte Transfer Length, packed SETUP bytes |
| `test_data_stage_in` / `_data_stage_out` | Data Stage DIR bit, ISP bit, length, 64-bit buffer address, cycle bit |
| `test_data_stage_length_truncates` | Bits above 16:0 of `length` do not leak into TD Size / IT fields |
| `test_status_stage_in` / `_status_stage_out` | Status Stage DIR + IOC; no data or length |
| `test_normal_sets_ioc_isp` | Normal TRB has both IOC and ISP set |
| `test_normal_64bit_address` | High 32 bits of a 64-bit buffer land in `param_hi` verbatim |
| `test_normal_cycle_0` | Cycle bit is respected |
| `test_builders_zero_scratch` | Every builder zeroes caller stack memory first — stack garbage never leaks into TRB bits the HC reads |

Run tests with:

```bash
make test
```

---

## SSH

The Phase 3 SSH daemon (#199) is wired against the same lwIP raw
TCP API as telnetd, but with a wolfSSH 1.4.18 + wolfCrypt
(wolfSSL 5.7.4) crypto stack on top. Enabled with
`make kernel NET_SSHD=ON`.

### Cryptographic surface

| Layer | Choice |
|---|---|
| KEX | curve25519-sha256 |
| Host key | Ed25519 (RFC 8032) |
| Cipher | AES-256-GCM |
| MAC | implicit (GCM tag) |
| Password KDF | scrypt N=2^15, r=8, p=1 (RFC 7914) |

Detailed crypto + entropy threat model: [`docs/security.md`](security.md).

### Operator workflow

```
slmos> adduser root <password>          # bootstrap — opens the auth gate
slmos> sshd start [port]                # default 2222; only needed if autostart is OFF
slmos> sshd status                      # running state + KEX counters
slmos> sshd fingerprint                 # SHA256:base64 — pin against client's known_hosts
slmos> sshd regenerate-host-key         # compromise recovery
```

Then from the workstation:

```
ssh -p 2222 root@<board-ip>
```

### Configuration

`/mnt/files/etc/sshd.conf` overrides the compile-time autostart
default. Same flat `key=value` shape as `telnetd.conf`:

```
enabled=true
port=2222
```

### Bootstrap gate

`sshd_userauth_passwd` refuses every login attempt while
`passwd_any_users()` is false. On a fresh image with
`NET_SSHD_AUTOSTART=ON`, the listener accepts connections but no
login can succeed until the operator runs `adduser` on the local
console. That's what makes the autostart default-on flip safe on
Pi 5 / Jetson lab images.

### Concurrency

- `SSHD_MAX_SESSIONS = 4` (raises in lockstep with the
  `MAX_TCP_SHELL_SESSIONS = 16` shared shell-session pool).
- One kernel task per connection. `wolfSSH_accept` runs on the
  per-conn task; after KEX, the same task runs the shell REPL via
  a `shell_io_ssh` backend over `wolfSSH_stream_read/send`.
- Per-IP rate limiting is the open #199e gap.

### File layout

| Path | Purpose |
|---|---|
| `/mnt/files/etc/passwd` | User database (PHC-style scrypt entries) |
| `/mnt/files/etc/ssh/host_ed25519_key` | 32-byte raw private seed |
| `/mnt/files/etc/ssh/host_ed25519_key.pub` | OpenSSH-format public key line |
| `/mnt/files/etc/sshd.conf` | Autostart config (optional) |

---

## Future Work

- **Pi 5 NIC driver**: RP1 gigabit Ethernet driver
- **Jetson onboard RJ45 follow-ups**: PHY RAM code (#1301), faster scatter-gather TX (#1302), TCP RTT from timestamps (#1300)
- **TCP server**: Accept incoming connections
- **HTTP client**: Download model updates
- **mDNS**: Zero-configuration discovery
- **TLS**: Secure communications

See `docs/archive/plans/networking-expansion-plan.md` for the full hardware-driver
roadmap.

---

*Last updated: 30 November 2026*
