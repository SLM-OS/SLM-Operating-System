# Networking

TCP/IP networking in SLM-OS: the lwIP stack, the network services and the NIC
drivers behind them, on every platform.

**Status.** Networking is built by default on every platform (QEMU ARM64,
x86-64, Pi 5, Jetson). On the Jetson both interfaces work after a UEFI-direct
boot: `eth0` (the onboard RJ45, an RTL8168H on PCIe C8, #25) and `usb0` (a USB
CDC-ECM adapter). The lab's two Jetsons use the RJ45 only: their USB adapters were
removed in December 2026. On the Pi 5, `eth0` (Cadence MACB) gets a lease and carries
the shell, but bulk traffic collapses (#1425). x86-64 has virtio-net in QEMU
only; the test PC's NIC has no driver (#243).

**Security, in one paragraph.** SLM-OS has no user/kernel isolation yet (#29):
every network shell runs kernel code with every shell command available,
including `poke` (write physical memory), `reboot` and `lua-admin`. The
telnet shell on port 2323 has **no authentication and no encryption**, and on
the Pi 5 and the Jetson it **starts at boot by default**. The telemetry feed,
the iperf3 server and the bulk-transfer listener are also unauthenticated when
started. SSH is the only authenticated service, and it is **not in a default
build** (`NET_SSHD=ON` adds it; it is not built for x86-64). **While the
telnet shell runs, SSH protects nothing:** a telnet session can create or
reset SSH accounts (#1518) and read the files under `/mnt/files`, the
password hashes and the host key included. Run SLM-OS only on a network
whose every host is trusted. [`security.md`](security.md) has the
threat model.

---

## Contents

1. [Interfaces by platform](#interfaces-by-platform)
2. [Services and their defaults](#services-and-their-defaults)
3. [Bringing networking up](#bringing-networking-up)
4. [Addresses: DHCP and the static fallback](#addresses-dhcp-and-the-static-fallback)
5. [Shell commands](#shell-commands)
6. [Build options](#build-options)
7. [Configuration (lwIP)](#configuration-lwip)
8. [Implementation](#implementation) (drivers, `net_pump`, lwIP integration)
9. [QEMU configuration](#qemu-configuration)
10. [Platform support](#platform-support) (the Jetson RJ45 and USB paths)
11. [API reference](#api-reference)
12. [Testing](#testing)
13. [SSH](#ssh)
14. [Future work](#future-work)

---

## Interfaces by platform

| Platform | Interface | Driver | State |
|---|---|---|---|
| QEMU ARM64 | `eth0` | virtio-net, MMIO (`virtio_net.c`) | ✅ user-mode networking (`10.0.2.15`) |
| x86-64 in QEMU | `eth0` | virtio-net, PCI (`virtio_net_pci.c`) | ✅ user-mode networking |
| x86-64 test PC | none | none | ❌ the PC's Realtek NIC has no driver (#243) |
| Raspberry Pi 5 | `eth0` | Cadence MACB/GEM in RP1 (`macb.c`) | 🟡 DHCP, ping and the telnet shell work; bulk receive collapses to 0.01-0.05 Mbit/s and the network stays degraded until a power cycle (#1425); pi-5-1 gets no carrier on any build (#1393) |
| Jetson Orin Nano | `eth0` | RTL8168H on PCIe C8 (`eth_rtl8169.c`, `eth_rtl8169_hw.c`) | ✅ brought up from cold on every boot (#25); default route while it has carrier and a lease |
| Jetson Orin Nano | `usb0` | USB CDC-ECM (`cdc_ecm.c`) over SLM-OS's own xHCI driver | ✅ an RTL8153 adapter behind a USB 2.0 hub, after SLM-OS powers XUSB up (#1084); the polled-driver grace window took board-to-host TCP from 3.6 to 326.9 Mbit/s (issue #1318, fixed by PR #1333) |
| every platform | `lo` | lwIP loopback (`127.0.0.1`) | ✅ on-board TCP, used by the test suite's loopback round trip (#1347) |

**Known Pi 5 problems.** The Pi 5 Ethernet is usable for a shell and not for
bulk data:

- **#1425:** under bulk receive (iperf3, `slm-xload.py`) throughput collapses
  and the link stays degraded (ping RTT up to 2 s, slow shell) until a power
  cycle. In the D1 campaign 15 of 19 iperf3 runs failed
  ([results.md](results.md#network)).
- **#1393:** pi-5-1 gets no Ethernet carrier on any build (PHY
  auto-negotiation times out); the suite then skips its DHCP requirement by
  name ([`testing.md`](testing.md#network-requirement-1347)).
- **pi-5-2, PR #1496's suite boot (2026-12-08):** `eth0` bound a DHCP lease
  early in the run, but `test_net_require_dhcp_bound` later got no lease within
  20 s and two `test_netif_multi` tests failed; the cause was not established
  ([`evidence/pi5-2-armstub/suite-boot-2026-12-08.txt`](evidence/pi5-2-armstub/suite-boot-2026-12-08.txt)).

**Throughput.** Measured figures, with their manifests, are in
[`results.md`](results.md#network):

| Link | SLM-OS | Linux, same board | Source |
|---|---|---|---|
| Jetson `usb0`, TCP to / from the board | 338.9-339.5 / 326.2-327.6 Mbit/s (3 boots) | 355.4 / 346.6 Mbit/s | [results.md](results.md#network), D1, jetson-nano-1 |
| Jetson `eth0` (RJ45), iperf3 TCP to / from the board, 60 s | 941.5 / 940.6 Mbit/s | 941.4 / 931.5 Mbit/s | [Onboard RJ45](#onboard-rj45-jetson-rtl8168-on-pcie-c8-25), jetson-nano-2, `evidence/nic-25/` (before D1) |
| Pi 5 `eth0`, TCP to the board | 0.01-0.05 Mbit/s on the runs that completed (#1425) | 941.5 Mbit/s | [results.md](results.md#network), D1, pi-5-2 |

The Jetson figures are from before the clock governor (#39), at full clocks;
measure with `clocks fixed` to repeat them. In auto mode a transfer starts at the
idle clocks, and they rise 0.5 to 1 s later if it fills CPU 0. iperf3 between the
two Jetsons ran at 522 and 675 Mbit/s to the board and 829 and 798 from it in the
first second, and at 933-944 and 940-941 after it. Over 10 s that makes 897 and
930 Mbit/s, over 20 s 927 and 933, against 941 and 936-939 in fixed mode
(jetson-nano-1, 2026-12-22; auto at ccd36ae2, one run each; fixed at 4c8620d2, 3
runs of 10 s each). At the idle clocks throughout it is 403 and 709-716. All
figures and how the rule works:
[jetson-bringup.md](jetson-bringup.md#clock-governor-39).

---

## Services and their defaults

Every listener binds `0.0.0.0`, so it answers on every interface (`eth0`,
`usb0`, `lo`). There is no option to restrict a service to one interface
or peer; `ifconfig <if> down` takes a whole interface out of use.

| Service | Port | Started by | Starts at boot by default | Authentication |
|---|---|---|---|---|
| Telnet shell (`telnetd`, the TCP shell) | TCP 2323 | `telnetd start [port]` | **Yes on Pi 5 and Jetson** (`NET_TELNETD_AUTOSTART=ON`); no on QEMU and x86-64 | **None, no encryption** |
| SSH (`sshd`) | TCP 2222 | `sshd start [port]` | Only in a `NET_SSHD=ON` build: then yes on Pi 5 and Jetson (`NET_SSHD_AUTOSTART`), no elsewhere. A default build has no `sshd` at all; x86-64 never has it | Password (scrypt); refuses every login until the first `adduser` |
| Telemetry feed (`telemetryd`) | TCP 2325 | `telemetry server start [port]` | No (`NET_TELEMETRYD_AUTOSTART=OFF`) | None (read-only feed) |
| iperf3 server (`iperf3d`) | TCP and UDP 5201 | `iperf3 -s [-p port]` or `iperf3d start [port]` | No (`NET_IPERF3D_AUTOSTART=OFF`) | None |
| Bulk transfer (`bulk`) | TCP 5002 in; connects out to 5003 | `bulk listen`, `bulk send <ip>` | No | None |
| HTTP client (`http get`) | outbound only | `http get <url> <dest> [sha256]` | n/a | Plain `http://` only, no TLS; an optional SHA-256 rejects a wrong file |

The telnet shell is the "TCP shell": `tcp_shell_server.c` speaks the telnet
protocol (it negotiates ECHO, SGA, NAWS and TERMINAL-TYPE and maps IAC IP to
Ctrl-C), and a raw `nc` client also works. Telnet and SSH sessions share one
pool of 16 shell sessions (`MAX_TCP_SHELL_SESSIONS`); SSH takes at most 4 of
them (`SSHD_MAX_SESSIONS`). A network session runs the same REPL as the serial
console, with every command, and the prompt is `slmos> `.

There is no `exit` or `logout` command: a session ends when the client
disconnects (telnet: `Ctrl-]` then `quit`; OpenSSH: `~.` at the start of a
line, or closing the client; `nc`: `Ctrl-C`). `telnetd kick <id>` ends a
telnet session from the board (an SSH session: `kill` its task, `sshd-<N>` in
`tasks`, or `sshd stop`, which ends them all). `lua`, `top`, `admin` and any Lua script that a session was running
end once its client is gone, a script after a second for clean-up
([`lua.md`](lua.md)).

**Stopping the telnet shell.** At run time, run `telnetd sessions` first
and `telnetd kick <id>` each open session, then `telnetd stop`: `stop`
closes only the listener, sessions already open stay open, and once the
listener is stopped `telnetd sessions` prints `telnetd: not running`
instead of the list (`kick` still works with a known id). A later
`net restart` or `net init` restarts a telnetd that was stopped while the
network was down (see below). Sessions have no idle timeout. To build an image without it, pass the CMake
option: `make kernel PLATFORM=JETSON_ORIN_NANO
EXTRA_KERNEL_CMAKE_ARGS=-DNET_TELNETD_AUTOSTART=OFF` (it is not a Make
variable). The autostart code also reads `/etc/telnetd.conf` (`enabled=`,
`port=`), but no mount provides `/etc`, so that file cannot be used today
(#1399).

**Listeners after `net restart` (#1415).** `net restart` runs `net_shutdown()`
then `net_init()`. Every running listener is released by its own owner and
comes back on the same port; in QEMU (2026-12-13, `NET_SSHD=ON` image):

```
[INFO] net: telnetd listening again on port 2323
[INFO] net: telemetryd listening again on port 2325
[INFO] net: iperf3d listening again on port 5201
[INFO] net: sshd listening again on port 2222
Network restarted
```

The owners are the rows of `net_listen_services[]` in `kernel/net/lwip_slm.c`:
telnetd, telemetryd, iperf3d, bulk (released, not restored: a transfer re-arms
it) and sshd (`NET_SSHD` builds). `net_shutdown` records which of them were
running and on which port, calls each row's release function, and aborts the
active and TIME-WAIT connections; `net_init` then restarts the recorded ones.
Open sessions do not survive: `net restart` over telnet ends that session
(the command says so first). **On a Pi 5 the Ethernet receives nothing
after `net restart`** (#1919, seen on pi-5-2 on 2026-12-27, 4 of 4
restarts on two builds): the link and the listeners come back, DHCP then
times out, and only a power cycle brings the network back. On
jetson-nano-2 the same command rebinds DHCP (2 of 2 that day). A listening pcb that no row owns is left open
with a `listen pcb on port N has no owner row` warning: only the code that
holds a pcb may free it, and a new listening service adds a row. A service
stopped while the network is down (after `net_shutdown`, or after a failed
`net_init`) is still restarted by the next successful `net_init`; stop it
again after the restart to keep it down.

Before #1415, `net_shutdown` closed every listening pcb itself, sshd's
included, while sshd kept the pointer. The next listener created took the same
memory slot (iperf3d's, in the lab), so after a reinit port 2222 refused
connections, and `sshd stop` then closed iperf3d's listener.

**Session slots (#1392).** Until #1392 the per-task session map was indexed by
task id, so once ids passed `MAX_TASKS` (64; about 50 to 60 sessions after boot, #1392)
every new network session's task stayed bound to the console and the network
shells stopped answering. The map is indexed by task slot now. `net sessdiag`
prints one line of per-session counters for checking that a closed session
gives everything back; `bind_refused` should stay 0:

```
slmos> net sessdiag
sessdiag: sess=0/16 tasks=6/64 ready=1 blocked=1 running=4 terminated=0 shell_tasks=0 max_task_id=7 bind_refused=0 tcpio=0 telnet_acc=1 sshd=0 sshd_acc=2 tcp_pcb=0 tcp_seg=0 pbuf_pool=0 lwip_heap=72 rust_heap=4096 free_pages=128139
```

`sess` is the shared shell-session pool, `tasks` the task table (live and by
state), `shell_tasks` the live `shell-tcp*`/`sshd-*` tasks, `tcpio` the telnet
I/O contexts (a closed one stays for 1.5 s while its heap delta settles),
`telnet_acc`/`sshd_acc` the connections accepted, `tcp_pcb`/`tcp_seg`/`pbuf_pool`
lwIP's pools, `lwip_heap` and `rust_heap` bytes in use and `free_pages` the PMM.

---

## Bringing networking up

### QEMU

`make run` attaches virtio-net with QEMU user-mode networking and forwards
host `127.0.0.1:2323` to the guest's telnet port (see
[QEMU configuration](#qemu-configuration)). A QEMU build does not start the
network at boot; `net init` does, and DHCP binds within a few seconds. Real
output (QEMU ARM64, main `a81f8838`, 2026-12-13):

```
slmos> net init
Initializing network...
[INFO] Initializing network subsystem...
[INFO] lwIP 2.2.0 initialized
[INFO] Initializing VirtIO-Net driver...
[INFO] VirtIO-Net found at 0xa003e00 (mmio version=2)
...
[INFO] Network interface initialized: eth0 (virtio-net-mmio)
[INFO]   MAC: 52:54:00:12:34:56
[INFO] Network configured: eth0 IP=10.0.2.15 GW=10.0.2.2 Mask=255.255.255.0
[INFO] DHCP client started on eth0 (at boot)
[INFO] DHCP auto-start armed on eth0 (timeout 10000 ms)
[INFO] net: default route via eth0 (gw 10.0.2.2)
[INFO] DHCP bound on eth0: IP=10.0.2.15 GW=10.0.2.2 Mask=255.255.255.0
Network initialized successfully
slmos> telnetd start
[TCPSH] Listening on 0.0.0.0:2323 (unauthenticated — trusted networks only)
telnetd: listening on port 2323
```

From the host, `telnet 127.0.0.1 2323` (or `nc 127.0.0.1 2323`) gets a shell
with no login:

```
SLM-OS Debug Shell (tcp)
Type 'help' for available commands.

slmos> net status
Network: UP
  Default route: eth0
  Interface: eth0
    IP Address: 10.0.2.15
    Link: connected
    DHCP bound at: 2.921654 s (boot clock)
    Link changes: up=0 down=0 replayed=0 driver_events=0 dhcp_restarts=0 last_ms=0
    RX 10 pkts 1678 bytes (dropped 0)  TX 10 pkts 1238 bytes (errors 0, ring-full retries 0, no-carrier drops 0)
```

SSH in QEMU needs a `NET_SSHD=ON` build and a forward for port 2222, which
`make run` does not add; [`ssh.md`](ssh.md#trying-it-in-qemu) has the command
and the session.

### Jetson Orin Nano (UEFI-direct)

1. **Cables.** Plug the RJ45 into a switch with a DHCP server for `eth0`; the
   lab boards use nothing else. An optional USB adapter gives `usb0`: an
   RTL8153 is the validated device (CDC-ECM
   configuration 2) in a USB Type-A port; the validated setups had it
   behind a USB 2.0 hub (on jetson-nano-2 hub `0bda:5489` port 3, root
   port 6, `evidence/usb0-1318/README.md`), and the driver binds the first
   CDC-ECM device on a one-tier hub. Other CDC-ECM adapters are untested.
   Plug the adapter in before power-on. One plugged into the onboard hub after
   boot is probably not picked up: with the hub empty, the driver's second
   enumeration fails and blocks later retries (#1852; not tested with an
   adapter). Either interface
   alone is enough; without a DHCP server, set an address with `ifconfig`
   ([next section](#addresses-dhcp-and-the-static-fallback)).
2. **Build.** `make kernel PLATFORM=JETSON_ORIN_NANO` gives networking and
   the telnet shell. For SSH add `NET_SSHD=ON`:
   `make kernel PLATFORM=JETSON_ORIN_NANO NET_SSHD=ON`. Deploy
   `build/kernel/slmos.bin` with `scripts/jetson-uefi-deploy.sh`
   ([`deploy/jetson-uefi-direct.md`](deploy/jetson-uefi-direct.md)).
   The network starts at boot only because an autostart starts it (the
   telnet shell, sshd in a `NET_SSHD=ON` image, or the iperf3 server with
   `NET_IPERF3D_AUTOSTART=ON`); an image with all of them off boots with
   the network down until `net init`. The console
   shows which autostarts an image has: `[TELNETD] autostart: listening
   on port 2323` and `[SSHD] autostart: listening on port 2222`. After
   changing `NET_SSHD` or `EXTRA_KERNEL_CMAKE_ARGS`, check the build
   directory reconfigured ([`building.md`](building.md#when-a-build-directory-reconfigures)).
3. **Console.** The serial console (UARTC, 115200 8N1;
   [`jetson-boot.md`](jetson-boot.md#serial-console)) shows the network coming
   up. The shell prompt appears before the leases arrive, because DHCP waits
   for carrier on each interface (from a jetson-nano-2 boot with a USB
   adapter; without one the `usb0` lines are missing,
   [`evidence/nic-25/final/slmos/final_image_c5e1e44e/raw/boot_console_slmos.txt`](evidence/nic-25/final/slmos/final_image_c5e1e44e/raw/boot_console_slmos.txt)):

   ```
   [INFO] Network interface initialized: usb0 (usb-cdc-ecm)
   ...
   [INFO] DHCP auto-start on usb0 deferred until link-ready (timeout 10000 ms)
   ...
   [INFO] rtl8168: up, MAC 3c:6d:66:b5:49:08, rings 1024/1024, MSI-X vector 0, PHY MCU code 0x0000
   ...
   [INFO] Network interface initialized: eth0 (rtl8168)
   ...
   [INFO] Network configured: eth0 IP=10.0.2.15 GW=10.0.2.2 Mask=255.255.255.0
   [INFO] DHCP auto-start on eth0 deferred until link-ready (timeout 10000 ms)
   ...
   [TCPSH] Listening on 0.0.0.0:2323 (unauthenticated — trusted networks only)
   [TELNETD] autostart: listening on port 2323
   ...
   slmos>
   ```

   The `10.0.2.15` on `eth0` is the placeholder address, not a lease (see
   [the next section](#addresses-dhcp-and-the-static-fallback)). A few seconds
   later each lease prints `[INFO] DHCP bound on <if>: IP=... GW=...`, and
   `ifconfig` shows `DHCP(bound)` with the address. In the D1 campaign
   jetson-nano-1 accepted a telnet connection 45.8 s after power-on
   (median, n=5; [results.md](results.md#boot-time)); the #25 RJ45 runs on
   jetson-nano-2 measured 47.25 s to the first ping (a different board and
   image).
4. **Telnet.** `telnet <board-ip> 2323` gives a shell with no login.
5. **SSH** (`NET_SSHD=ON` image). sshd starts at boot on port 2222 but
   refuses every login until a user exists. On the serial console:

   ```
   slmos> adduser root <password>
   slmos> sshd status
   slmos> sshd fingerprint
   ```

   Then `ssh -p 2222 root@<board-ip>` and compare the host-key fingerprint
   OpenSSH shows with `sshd fingerprint`. The details, including what does not
   work, are in [`ssh.md`](ssh.md#operator-guide). Two facts to know first:
   - **Every reboot forgets the user and makes a new host key** (#1400):
     `/mnt/files` is RAM-backed. Run `adduser` again after each
     boot, and expect OpenSSH's "REMOTE HOST IDENTIFICATION HAS CHANGED"
     warning; remove the old key with `ssh-keygen -R "[<board-ip>]:2222"`
     after checking the new fingerprint on the console.
   - `adduser` also works from a telnet session, so anyone who can reach port
     2323 can create an SSH user (#1518). The SSH password gate protects
     nothing while the telnet shell is running.
6. **Lab boards.** The lab's addresses, consoles and the scripted check of
   the RJ45 (`--net-smoke`: DHCP, ping, ARP, the telnet shell, SSH,
   iperf3) are in [`lab-operations.md`](lab-operations.md#jetson-networking-smoke-test).
   Three smoke runs after #1333 (jetson-nano-2, 2026-12-03, `eth0` and `usb0`) passed 12 of 12 checks each
   ([`evidence/usb0-1318/raw/smoke-run1.txt`](evidence/usb0-1318/raw/smoke-run1.txt)
   to `smoke-run3.txt`).

With both interfaces up, `eth0` is the default route while it has carrier and
a lease, and `usb0` takes over when the cable is pulled
([Interfaces and routing](#interfaces-and-routing)).

### Raspberry Pi 5

`make kernel PLATFORM=RASPI5` (deploy: [`deploy/pi5-sdcard.md`](deploy/pi5-sdcard.md)).
The telnet shell starts at boot as on the Jetson. `eth0` takes a DHCP lease
when it has carrier (`PHY auto-negotiate timed out — no link` on the console
means it has none, as on pi-5-1, #1393). Use it for the shell only: bulk
transfers collapse (#1425). A `NET_SSHD=ON` build keeps its
users and host key in `/mnt/files` on the SD card, unencrypted (#1551).
On a board this is checked for files in `/mnt/files`, not for the key and the
users themselves ([`security.md`](security.md#host-key-persistence)).

---

## Addresses: DHCP and the static fallback

`NET_DHCP_AT_BOOT` (CMake, default ON) makes `net_init()` start a DHCP client
on every interface. Each interface's DHCP waits for its carrier, so a boot
with no cable never blocks.

- **Timeout.** If no server answers within the DHCP timeout
  (`NET_DHCP_TIMEOUT_DEFAULT_MS`, 10 s), the interface stops DHCP and falls back
  to its static configuration, and `ifconfig` shows `DHCP(failed)`. DHCP is
  retried on the next carrier up.
- **What the fallback is (#1413).** The last non-zero address set with
  `ifconfig <if> <ip> <netmask> <gateway>`. Before one is set, the fallback is
  the attach-time placeholder: `10.0.2.15/24` with gateway `10.0.2.2` (QEMU's
  user-mode addresses) on `eth0` whenever it has a driver (else on the
  first interface to attach), and no address on any other. So a Jetson
  `usb0` on a network without DHCP needs `ifconfig usb0 <ip> <mask> <gw>`. **On hardware the placeholder
  is not a usable address:** a Jetson or Pi 5 `eth0` whose DHCP timed out
  shows `10.0.2.15` and is reachable only after `ifconfig eth0 <ip> <mask>
  <gw>` or a later lease. `net restart` re-attaches the interfaces and resets
  each fallback to the placeholder. Before #1413 a set address was not kept as
  the fallback, so `usb0` fell back to `0.0.0.0` after a DHCP timeout.
- **Static address.** `ifconfig <if> <ip> <netmask> <gateway>` stops DHCP on
  that interface and sets the address, which also becomes its fallback;
  `ifconfig <if> dhcp` starts DHCP again (QEMU, 2026-12-13):

  ```
  slmos> ifconfig eth0 10.0.2.20 255.255.255.0 10.0.2.2
  [INFO] Static IP set on eth0: 10.0.2.20
  IP set to 10.0.2.20 on eth0
  slmos> ifconfig eth0
  eth0: flags=UP,STATIC,DEFAULT
       ether 52:54:00:12:34:56
       inet 10.0.2.20  netmask 255.255.255.0
       gateway 10.0.2.2
  slmos> ifconfig dhcp
  [INFO] DHCP client started on eth0 (manual request)
  DHCP enabled on eth0
  ```

- **Status.** `struct net_info.dhcp_status` reports DISABLED, PENDING, BOUND
  or FAILED; `ifconfig` prints it as `DHCP(bound)`, `DHCP(pending)`,
  `DHCP(failed)` or `STATIC`. Each bind prints `[INFO] DHCP bound on <if>:
  IP=... GW=... Mask=...` once.
- **Carrier changes.** On carrier down a bound lease is kept and DHCP still
  discovering is paused; on carrier up the lease is re-confirmed, and a DHCP
  that had timed out to the fallback starts again.

`-DNET_DHCP_AT_BOOT=OFF` (through `EXTRA_KERNEL_CMAKE_ARGS`) leaves DHCP off
until `ifconfig dhcp`.

**Runtime DHCP API** (for tests and diagnostics):

| Function | Purpose |
|---|---|
| `net_set_dhcp_timeout_ms(ms)` | Override the bind timeout at run time. 0 is an immediate timeout (tests). |
| `net_get_dhcp_timeout_ms()` | Query the current timeout. |
| `net_dhcp_check_timeout()` | Run the fallback check directly. Returns 1 if fallback fired, 0 otherwise. Lets tests trigger `NET_DHCP_FAILED` without racing the receive path. |
| `net_get_dhcp_bind_count()` | Number of distinct DHCP-bound transitions since boot (#201). |
| `net_get_static_fallback_if(idx, &ip)` | The address an interface falls back to (#1413). |

---

## Shell commands

`help <command>` prints each command's help; `help net` lists only part of
`net` (#1520), so the full list is here, from the handler in
`kernel/src/net_shell.c`. Outputs below are from QEMU ARM64 (2026-12-13)
unless marked.

### net

| Command | Does |
|---|---|
| `net init` (also `net start`) | Initialise lwIP and every registered NIC driver; start DHCP |
| `net status` | One block per interface: address, link, DHCP bind time, carrier changes, packet counters |
| `net stop` | Tear down: release leases, abort TCP connections, release listeners |
| `net restart` | `net stop`, then `net init`; listeners come back ([above](#services-and-their-defaults)) |
| `net linklog [n] [eth0\|usb0]` | Last n carrier changes on the boot clock |
| `net dhcpbench <if> [n]` | Time n fresh DHCP exchanges as JSON lines. Releases the lease each time: run it from the serial console, not over a session on that interface |
| `net watchdog [<ms>]` | Show or set the RX-stall watchdog threshold |
| `net sessdiag` | Shell-session resource counters (#1392) |
| `net pump [poll\|wake\|grace <ms>]` | `net_pump`'s cadence and counters ([Background net_pump task](#background-net_pump-task)) |
| `net rx [direct\|copy]`, `net chksum [fast\|ref]`, `net memcpy [fast\|byte]` | A/B switches for the receive path ([Throughput tuning](#throughput-tuning)) |

```
slmos> net status
Network: DOWN (not initialized)
  Use 'net init' to initialize
slmos> net pump
net_pump: poll, yields 1, sleeps 316, irq wakes 0, grace 2 ms (grace yields 0)
```

### ifconfig

```
slmos> ifconfig
eth0: flags=UP,DHCP(bound),DEFAULT
     ether 52:54:00:12:34:56
     inet 10.0.2.15  netmask 255.255.255.0
     gateway 10.0.2.2
```

`ifconfig` lists every attached interface and `ifconfig <if>` one. `ifconfig
[<if>] dhcp` and `ifconfig [<if>] <ip> <netmask> <gateway>` act on the named
interface, else on the default-route interface; `DEFAULT` marks that one.
`ifconfig <if> down` releases that interface's lease, takes it out of the
route choice and discards its frames; `ifconfig <if> up` brings it back with
DHCP. Before #25 the single interface was named `sl0`.

### ping

```
slmos> ping 10.0.2.2 2
PING 10.0.2.2: 2 packets
Reply from 10.0.2.2: seq=1 time=1 ms
Reply from 10.0.2.2: seq=2 time=0 ms

--- 10.0.2.2 ping statistics ---
2 packets transmitted, 2 received, 0% packet loss
rtt min/avg/max = 0/0/1 ms
```

`ping <ip> [count]`, 4 packets by default. It takes an IPv4 address only;
the shell has no name-lookup command. (`http get` does resolve names,
through lwIP's DNS client and the server DHCP supplied.)

### netstat

```
slmos> netstat
Network Statistics:
  RX packets: 2  bytes: 1180
  TX packets: 3  bytes: 742
  RX errors:  0  dropped: 0  no_buffers: 0
  TX errors:  0
RX-stall watchdog:
  state:      armed  threshold: 60000 ms  idle: 1049 ms
  events:     stalls=0  recoveries=0
  pbuf pool:  0/1024  (peak 1, alloc-err 0)   tcp pcbs: 0/32
  lwip heap:  72/4194304  (peak 480)
Shell-tcp sessions:
  opened:     0  closed: 0  active: 0  peak: 0
  heap delta: last=0 max=0
  leaks:      warnings=0  total=0 bytes
```

- `errors`: protocol or format errors the driver saw during TX/RX.
- `dropped`: packets that reached lwIP but could not be queued (pbuf
  allocation failed, or lwIP rejected the input).
- `no_buffers`: the driver could not post a fresh RX buffer; non-zero means
  sustained traffic overran the RX ring.

### telnetd

```
slmos> telnetd start
[TCPSH] Listening on 0.0.0.0:2323 (unauthenticated — trusted networks only)
telnetd: listening on port 2323
slmos> telnetd status
telnetd: running on port 2323 — accepted=0 active=0 max=16
(a host client connects)
slmos> telnetd sessions
   ID  Peer IP          Port  Connected
  ---  ---------------  ----  ---------
    1  10.0.2.2         57122  14 s
slmos> telnetd kick 1
telnetd: kicked session 1
slmos> telnetd stop
telnetd: stopped
```

`telnetd start [port]` (default 2323), `stop` (open sessions live on),
`status`, `sessions` (prints `telnetd: not running` once the listener is
stopped, even while a session remains), `kick <id>`. `tcpsh` is a deprecated
alias. The architecture is in [`shell.md`](shell.md) ("Multi-Session Shell").

### telemetry server (telemetryd)

A push-only TCP feed on port 2325 that carries the in-kernel `tel.*` message
topics to a host-side monitor. No shell, no authentication.

```
slmos> telemetry server start
[TELD] Listening on 0.0.0.0:2325 (telemetry feed)
telemetry server: listening on port 2325
```

From the host, `nc <board-ip> 2325`:

```
# SLM-OS telemetryd v1
# subscribe with: SUB <pattern>
# default filter: tel.*
tel.cpu seq=1 ts=9932 c0=100 c1=0 c2=0 c3=0
tel.stl seq=2 ts=9933 att=0 ok=0 stl=0 emp=0 fll=0
tel.mem seq=3 ts=9933 fp=144619 tp=252528 wev=0 xev=0
```

Six topics share the `tel.*` namespace: `tel.evi` (eviction decision or
re-fault), `tel.inf` (inference call) and `tel.aix` (AI scheduler decision,
only when an AI policy is active) are published per event; `tel.cpu`,
`tel.stl` and `tel.mem` once a second from `net_poll`. `SUB <pattern>` sets
the client's glob filter (default `tel.*`) and `BYE` closes. A slow client
loses its oldest lines; the publisher never waits. `telemetry server
stop|status|sessions|kick <id>` control it, and
[`design/admin-telemetry-suite.md`](design/admin-telemetry-suite.md) §7.1 and
§7.4 give the payload fields and the wire format.

### iperf3 and bulk

`iperf3 -s [-p <port>]` or `iperf3d start [<port>]` starts the iperf3 3.x
server (default 5201); `iperf3d stop` and `iperf3d status` control it:

```
slmos> iperf3 -s
[INFO] iperf3d: listening on port 5201
iperf3: listening on port 5201
slmos> iperf3d status
iperf3d: listening on port 5201, idle
  tests completed=0 failed=0 denied=0
```

A stock iperf3 client drives it (TCP `-P` 1 to 4, UDP `-P` 1, `-R`; `--bidir`
refused; one test at a time). `bulk listen|send|status|stop|free` is the
board side of the 1 GiB transfer benchmark. Both are described under the
[Onboard RJ45](#iperf3-server) section, where they were built.

### http

```
slmos> http get http://10.0.2.2:18089/blob.bin /mnt/files/blob.bin
http: downloaded 1088 bytes to /mnt/files/blob.bin (status=200 sha256=76deeebe4746138ffe8f514880427d680ab9ffcf4aca5957b6cf49b87407a983)
```

`http get <url> <dest> [sha256]` downloads one file over plain HTTP
(`http://` only, IPv4 address or name, 40 s overall timeout) into a mounted
path, through a temporary file. The file is written between packets, so the
download pauses while another task has a long file operation under way. After
about 15 s without data from the server it ends with a timeout and leaves no
file. The longest operation measured on pi-5-2, for a 7.9 MB file, took 5.94 s;
a file that fills the store can take longer than the 15 s ([`filesystem.md`](filesystem.md#time-with-interrupts-off)). With a SHA-256 the file is kept only if it
matches. A reply with a malformed status line or content length is refused at
once and leaves no file. `kernel/src/net_http.c`, tests in `kernel/tests/test_net_http.c`.

Requests are HTTP/1.0, with a `Host` header and `Connection: Close`, so a
server answers with a `Content-Length` or with a body that ends when it closes
the connection. The client has no chunked decoder: a reply with a
`Transfer-Encoding` other than `identity` is refused with a message, leaves no
file, and does not touch an existing one. Redirects are not followed; any
status outside 200 to 299 is a failure. A server or proxy that refuses
HTTP/1.0 (some answer 426) therefore fails with that status.

With a `Content-Length`, a body of another length is a failure. Without one, a
reset connection or a timeout is a failure, but an orderly close halfway
through looks the same as the end of the file. The command then says that the
server gave no length, and only the SHA-256 shows that the file is complete.

---

## Build options

Networking options are CMake options. `NET_SSHD`, `NET_SSHD_AUTOSTART` and
`NET_SSHD_DEMO_ALLOW_ALL` are also Make variables (`make kernel NET_SSHD=ON`);
the others are passed through `EXTRA_KERNEL_CMAKE_ARGS`, for example
`make kernel EXTRA_KERNEL_CMAKE_ARGS="-DNET_IPERF3D_AUTOSTART=ON"`.

| Option | Default | Effect |
|---|---|---|
| `ENABLE_NETWORKING` | ON on QEMU_VIRT, X86_64, RASPI5, JETSON_ORIN_NANO | lwIP, the drivers and every network command |
| `NET_DHCP_AT_BOOT` | ON | `net_init()` starts DHCP on each interface |
| `NET_TELNETD_AUTOSTART` | **ON on RASPI5 and JETSON_ORIN_NANO**, OFF elsewhere | Start the unauthenticated telnet shell (and the network) at boot |
| `NET_TELEMETRYD_AUTOSTART` | OFF | Start the telemetry feed at boot |
| `NET_IPERF3D_AUTOSTART` | OFF | Start the iperf3 server at boot |
| `NET_SSHD` | OFF (every platform) | Build the SSH daemon and the `adduser`, `passwd`, `deluser`, `whoami` and `sshd` commands (ARM64 only; the SSH sources are not compiled for X86_64) |
| `NET_SSHD_AUTOSTART` | ON on RASPI5 and JETSON_ORIN_NANO, OFF elsewhere | Start sshd at boot. No effect without `NET_SSHD=ON` |
| `NET_SSHD_DEMO_ALLOW_ALL` | OFF | Debugging only: sshd accepts every login; the warning is printed only when autostart starts sshd |

A build without `ENABLE_NETWORKING` compiles the network code out
(`#if defined(ENABLE_NETWORKING)`). A new platform with a NIC needs a
`struct net_driver`, its registration in `kernel/src/main.c` and the
platform added to the `ENABLE_NETWORKING` default in `CMakeLists.txt`
([`net-driver-checklist.md`](net-driver-checklist.md)).

---

## Configuration (lwIP)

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

---

## Implementation

### Files

| File | Purpose |
|------|---------|
| `kernel/include/net.h` | Public network API |
| `kernel/include/net_driver.h` | Driver abstraction (`struct net_driver`, the carrier contract) |
| `kernel/include/lwipopts.h` | lwIP configuration |
| `kernel/net/lwip_slm.c` | lwIP wrapper: netifs, driver registration, DHCP and fallback, routing, `net_pump`, listener owners |
| `kernel/net/sys_arch.c` | lwIP OS abstraction (`sys_now`, the core lock) |
| `kernel/drivers/virtio_net.c` | VirtIO-Net MMIO driver (QEMU ARM64) |
| `kernel/drivers/virtio_net_pci.c` | VirtIO-Net PCI driver (x86-64) |
| `kernel/drivers/macb.c` | Cadence MACB/GEM driver (Pi 5) |
| `kernel/drivers/eth_rtl8169.c`, `eth_rtl8169_hw.c` | RTL8168 driver (Jetson `eth0`) |
| `kernel/drivers/pcie/` | PCIe C8 cold bring-up and guard (Jetson) |
| `kernel/usb/class/cdc_ecm.c` | USB CDC-ECM class driver (Jetson `usb0`) |
| `kernel/drivers/usb/xhci/` | xHCI host driver and the T234 XUSB cold bring-up |
| `kernel/src/tcp_shell_server.c`, `telnet.c`, `telnetd_config.c`, `telnetd_autostart.c` | Telnet shell (port 2323) |
| `kernel/src/tcp_telemetry_server.c` | Telemetry feed (port 2325) |
| `kernel/net/iperf3d.c`, `iperf3_proto.c`, `bulk_xfer.c` | iperf3 server, bulk transfer |
| `kernel/src/net_http.c` | HTTP client (`http get`) |
| `kernel/net/ssh/` | SSH daemon (`NET_SSHD=ON` only; [`ssh.md`](ssh.md)) |
| `kernel/src/net_shell.c` | Network shell commands |
| `kernel/tests/test_net*.c`, `test_netif_multi.c` and the others in [Testing](#testing) | Network tests |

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
    uint8_t  iface;      /* enum net_if_class: NET_IF_ETH (eth0) or usb0 */
    uint32_t features;   /* NET_DRV_F_* (checksum offload, polled driver) */
    uint32_t tx_depth;   /* TX descriptors the driver can hold in flight */
    int (*send_sg)(const struct net_tx_seg *segs, unsigned nseg, size_t total,
                   void *token);                 /* optional zero-copy TX */
};

void net_register_driver(const struct net_driver *drv);
```

`net_init()` calls each registered driver's `init()` (up to one per interface class) and attaches one netif per driver; the lwIP netif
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
| `net_init()` | Initialise lwIP and every registered driver, attach the netifs, start DHCP and restart recorded listeners |
| `net_shutdown()` | Release listeners through their owners, abort connections, detach the netifs |
| `net_is_up()` | Check if network is initialized |
| `net_poll()` | Drain RX and TX completions and run lwIP timers (`net_pump` calls it) |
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
   `0x107C013880`, mapped in `vmm_setup_platform`. The request
   goes through one of eight cache-line-sized cacheable BSS buffers
   (low < 1 GB, required for the legacy VC bus-address encoding
   `phys | 0xC0000000`), with `cache_clean_range` +
   `cache_invalidate_range` around the round-trip. A request with
   no reply within 1 s keeps its buffer until the reply comes, so a
   late reply is not taken for the next call's (#1280). Pi 5 EEPROM implements this tag from **2025-05-08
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

The hardware drivers follow the same rule with their own memory layout:

- **Pi 5 MACB** puts its descriptor rings in the Non-Cacheable DMA block
  (`ncmem_alloc`, falling back to cacheable rings with explicit
  maintenance) and cleans each TX buffer before handing it over and
  invalidates each RX buffer before reading it (`kernel/drivers/macb.c`).
- **Jetson RTL8168** puts its rings and tally block in the NC block and its
  packet buffers in cacheable low pages, cleaned before TX and invalidated
  after RX (`kernel/drivers/eth_rtl8169.c`).
- **Jetson CDC-ECM and xHCI** use NC DMA pools for rings and bounce buffers
  (`cdc_ecm: NC DMA pools ready` at boot).

**DMA rule: DC CIVAC writes back dirty data before invalidating.** If the
CPU holds a dirty line for a buffer the device has just written,
`cache_invalidate_range()` first writes the stale CPU data to the PoC, over
the device's data. A driver therefore cleans (or discards) an RX buffer
before handing it to the device, and does not write it from the CPU while
the device owns it. The investigation behind this section (#203, written
before the hardware drivers existed) is archived at
[`archive/investigations/net-dma-coherence.md`](archive/investigations/net-dma-coherence.md);
the cross-CPU side of the cache model is in
[`adr/0007-cross-cpu-coherency.md`](adr/0007-cross-cpu-coherency.md).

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

`make test` uses `QEMU_TEST_NET`, the same devices with no host forward.

### Port Forwarding

`make run` forwards only the telnet port. For SSH, the telemetry feed or
iperf3, run QEMU by hand with more `hostfwd=` entries, inside the same
`systemd-run` memory and CPU caps `make test` uses (the root `CLAUDE.md`
explains why). For example, for a `NET_SSHD=ON` image on QEMU ARM64:

```bash
systemd-run --user --scope -q -p MemoryMax=3G -p CPUQuota=200% \
    timeout 600 qemu-system-aarch64 -machine virt -cpu cortex-a76 \
    -smp cores=4 -m 1G -nographic -semihosting -accel tcg,tb-size=128 \
    -global virtio-mmio.force-legacy=false \
    -device virtio-net-device,netdev=net0 \
    -netdev user,id=net0,hostfwd=tcp:127.0.0.1:2323-:2323,hostfwd=tcp:127.0.0.1:2222-:2222 \
    -kernel build/kernel/slmos.elf
```

Keep each forward bound to `127.0.0.1`, so the guest's unauthenticated
services are not reachable from the host's LAN.

---

## Platform Support

| Platform | Status | Transport | Driver |
|----------|--------|-----------|--------|
| QEMU virt (ARM64) | Implemented | VirtIO MMIO | `virtio_net.c` |
| x86-64 QEMU | Implemented | VirtIO PCI | `virtio_net_pci.c` |
| Raspberry Pi 5 | Implemented; bulk receive collapses (#1425), no carrier on pi-5-1 (#1393) | Cadence MACB/GEM via RP1 | `macb.c` |
| Jetson Orin Nano (`usb0`) | Implemented, UEFI-direct (#1084) | USB CDC-ECM over SLM-OS's xHCI driver, after the XUSB cold bring-up (`xusb_t234_cold.c`) | `kernel/usb/class/cdc_ecm.c` + `kernel/drivers/usb/xhci/*` |
| Jetson Orin Nano (`eth0`, onboard RJ45) | Implemented, UEFI-direct (#25) | Realtek RTL8168H on Tegra234 PCIe C8, cold bring-up after UEFI-direct boot | `eth_rtl8169.c` (Jetson glue) + `eth_rtl8169_hw.c` (chip core) |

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
| `eth0` | `NET_IF_ETH` (default for a driver that sets no `.iface`) | Jetson RJ45 (RTL8168), Pi 5 MACB, QEMU/x86 virtio-net | 10.0.2.15/24 (QEMU's placeholder) |
| `usb0` | `NET_IF_USB` | USB CDC-ECM adapter | none while an `eth0` driver is registered (always on a Jetson whose RJ45 came up); 10.0.2.15/24 only when no `eth0` driver exists |

- **Registration and hot plug.** A driver registered before `net_init()`
  attaches there; one registered later (CDC-ECM after a late USB
  enumeration on Jetson) is initialised outside the lwIP core lock and
  attached by the next `net_poll()`. A netif never changes to another
  class's driver, so a late CDC-ECM registration cannot take over eth0.
  `net_unregister_class()` detaches a netif (lease released).
- **DHCP on both.** Each netif runs its own DHCP client with the auto-DHCP
  rules above (deferred until carrier, fallback after the timeout, retry
  on the next carrier up). Only one netif gets the 10.0.2.15
  placeholder (`eth0` whenever it has a driver, even if `usb0` attaches
  first), so two netifs never share an address.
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
slmos> iperf3 -s                 # or: iperf3d start [port]
server$ iperf3 -c <dut> -t 60 -O 2 -J
server$ iperf3 -c <dut> -t 60 -O 2 -J -R
server$ iperf3 -c <dut> -t 60 -O 2 -J -u -b 950M
server$ iperf3 -c <dut> -t 60 -O 2 -J -u -b 950M -R
slmos> iperf3d status            # last test, bytes, Mbit/s, retransmits, UDP loss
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
slmos> bulk listen [MiB]          # store on TCP 5002; default 1024 MiB on Jetson
server$ python3 bulk_xfer.py send <dut> /tmp/nic25_1g.bin   # -> sha_match
server$ python3 bulk_xfer.py recv 300 &                     # listens on 5003
slmos> bulk send <server>         # sends the stored bytes back
slmos> bulk status                # bytes, us, Mbit/s, sha256
slmos> bulk free                  # release the store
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
not left the store after 1000 sleeps of 1 ms (6.5 s in QEMU, because a
sleep lasts up to a 10 ms tick), and a `bulk listen` whose grow runs out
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
receiver's 1 MiB window open throughout). `docs/evidence/nic-25/tools/bulk_xfer.py` no longer
sets it (tuning-log.md, iteration 5).

### USB networking (Jetson `usb0`)

`usb0` is a USB CDC-ECM Ethernet adapter driven through SLM-OS's own USB
stack. After a UEFI-direct boot, `xusb_t234_cold.c` powers XUSB through
BPMP, programs the pads from fuses and waits for the controller (its falcon
boots from IFR firmware; nothing is loaded), the xHCI driver enumerates the
USB 2.0 hub in front of the adapter (`0bda:5489` on jetson-nano-2) with
`ADDRESS_DEVICE` BSR=0, and `cdc_ecm` binds the
first downstream device that offers a CDC-ECM configuration (#1084). The
validated adapter is an RTL8153 (configuration 2), on hub port 3 in the lab
setups until the adapters were removed in December 2026; a
low-speed HID device on another port is skipped (#575). Hubs of hubs,
several NICs and other USB classes are not supported (#384).

`usb0` is a polled driver (`NET_DRV_F_POLLED`): `net_pump` keeps polling
for a grace window after traffic instead of sleeping, which took
board-to-host TCP from 3.6 to 326.9 Mbit/s (issue #1318, fixed by PR
#1333; figures in
[results.md](results.md#network)).

| Layer | Files |
|---|---|
| USB core (HCD ops, URBs, descriptor parser, enumeration, one-tier hub walk) | `kernel/include/usb.h`, `kernel/usb/core/usb_core.c` |
| CDC-ECM class driver (`struct net_driver` for `usb0`) | `kernel/include/cdc_ecm.h`, `kernel/usb/class/cdc_ecm.c` |
| xHCI host driver | `kernel/drivers/usb/xhci/xhci.c`, `xhci_device.c`, `xhci_xfer.c`, `xhci_ring.{c,h}`, `xhci.h`, `xhci_regs.h`, `xhci_trb.h`, `xhci_trb_build.h`, `xhci_ctx.h`, `xhci_attach.h`, `xhci_internal.h`, `xhci_xfer_helpers.h` |
| Tegra234 XUSB | `xhci_tegra.h` (FPCI / BAR2 access), `xusb_t234_cold.{c,h}` (cold bring-up), `xusb_t234_padctl.h` (pad programming) |

Every PORTSC read-modify-write starts from `xhci_portsc_neutral()`:
carrying PED (write-1-to-disable) back disables the port.

The unit tests run on every platform in `make test`, against mock HCDs
(no hardware): `test_usb_core`, `test_cdc_ecm`, `test_xhci_ring`,
`test_xhci_tegra`, `test_xhci_device`, `test_xhci_xfer`
(`kernel/tests/`). The bring-up record, including the kexec-era root-hub
handoff that ADR 0018 removed, is archived in
[`archive/plans/jetson-usb-networking-plan.md`](archive/plans/jetson-usb-networking-plan.md).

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

The network tests are Unity suites in `kernel/tests/`, run by `make test`
on QEMU ARM64 and x86-64 (QEMU's virtio-net with user-mode networking) and
by the hardware suite runs on the boards. How to run them and what counts
as a pass are in [`testing.md`](testing.md).

| Area | Files |
|---|---|
| Address helpers, driver contract, DHCP and fallback, virtqueue bookkeeping, live virtio-net TX/RX, IRQ/MSI-X, TX watchdog, listener owners across `net restart` (#1415) | `test_net.c` |
| Carrier changes with a fake driver | `test_net_link.c` |
| Two interfaces, routing, `ifconfig <if> down/up`, the static fallback (#1413) | `test_netif_multi.c` |
| The network requirement (#1347): a DHCP bind within 20 s and a 1460-byte TCP round trip over `127.0.0.1` | `test_net_require.c`, named skips in `test_net_skip.h` |
| A killed telnet or SSH session, and `sshd stop` with a session open: connection, session slot, transfer file and Lua state are given back (#1802, #1578, #1427) | `test_session_end.c` |
| Telnet protocol, `telnetd` commands and config, the telemetry feed | `test_telnet.c`, `test_telnetd_cmd.c`, `test_telnetd_config.c`, `test_tcp_telemetry_server.c` |
| iperf3, bulk transfer, HTTP client, TCP PAWS | `test_iperf3.c`, `test_bulk_xfer.c`, `test_net_http.c`, `test_tcp_paws.c` |
| RTL8168 chip core and rings (host-independent) | `test_rtl8168_hw.c`, `test_rtl8168_ring.c` |
| USB core, CDC-ECM, xHCI (mock HCDs) | `test_usb_core.c`, `test_cdc_ecm.c`, `test_xhci_*.c` |
| SSH (`NET_SSHD=ON` only; not on x86-64) | `test_sshd.c`, `test_host_key.c`, `test_passwd.c`, `test_wolf_heap.c`, `test_rng.c`, `test_sshd_autostart.c` ([`ssh.md`](ssh.md#tests)) |

A test that needs hardware the board lacks skips with
`TEST_IGNORE_MESSAGE`, never a silent pass; the network requirement may
skip only by a name listed in `test_net_skip.h` (pi-5-1's missing carrier,
#1393, is one). The live-integration list a new NIC driver must pass is in
[`net-driver-checklist.md`](net-driver-checklist.md).

On hardware, `scripts/tests/jetson-uefi-net-smoke.sh` (the deploy skill's
`--net-smoke`) checks DHCP, ping, ARP, the telnet shell, SSH and iperf3 on
the Jetson interfaces it is given; on the lab boards that is `eth0` ([`lab-operations.md`](lab-operations.md#jetson-networking-smoke-test)).

---

## SSH

The SSH daemon (wolfSSH, port 2222, `NET_SSHD=ON` builds only) is described
in [`ssh.md`](ssh.md): build, first login, the Jetson's per-boot host key
(#1400), what does not work yet, and the tests.

---

## Future Work

- **Pi 5 Ethernet**: bulk receive collapse (#1425), pi-5-1 carrier (#1393)
- **x86-64 test PC NIC driver** (#243)
- **Jetson onboard RJ45 follow-ups**: PHY RAM code (#1301), scatter-gather TX (#1302), TCP RTT from timestamps (#1300)
- **General USB host support** beyond the one-tier CDC-ECM path (#384)
- **Authentication for the telnet shell, or SSH by default**, and user/kernel isolation (#29, #923)
- **TLS** for the HTTP client; **mDNS**

The original hardware-driver roadmap is archived in
[`archive/plans/networking-expansion-plan.md`](archive/plans/networking-expansion-plan.md).

---

*Last updated: 25 December 2026*
