# Architecture and development

See the [component and class diagrams](component-diagrams.md), [sequence and
activity diagrams](flows.md), and [operations guide](operations.md).

## Topology

```text
access              switch                    router               upf                   server
rover client                                                                               RTCM TCP/9000
  ↕ tun-rover                                                                                HTTP TCP/8080
gtp_tunnel ─ n3 ─ access0 | trunk0 ──────── trunk0                          gtp_tunnel       SSH/SFTP TCP/2222
             .2     untagged      802.1Q VLAN 100 │                          ↕ tun-upf                │
                                               vlan100 ─ route ─ n3right ─ n3 | dn ──────────────── eth0
```

All five roles run in network namespaces local to one machine. The role
named `access` hosts both the rover process and its gNB tunnel endpoint.
The diagram shows the single profile. The dual profile adds one TUN
at each endpoint and policy routing in access.
The reference mode uses a VLAN-aware Linux bridge and kernel routing.
C++ mode starts an AF_PACKET switch and IPv4 router. Linux still handles
the VLAN subinterface at the router, UDP sockets, TUN and endpoint TCP.

| Link/interface | Addressing |
|---|---|
| Access N3 and router VLAN 100 | `192.0.2.2/24`, `192.0.2.1/24` |
| Router right and UPF N3 | `198.51.100.1/24`, `198.51.100.2/24` |
| UPF data network and server | `10.24.0.1/24`, `10.24.0.2/24` |
| Rover TUN and UPF TUN | Rover `10.23.0.2/32`; UPF TUN is unnumbered |

Access routes the UPF N3 IP through the left router gateway and routes
`10.24.0.0/24` into its TUN with source `10.23.0.2`. The UPF routes
the gNB N3 IP through the right gateway and `10.23.0.2/32` into its TUN.
The server routes `10.23.0.2/32` through the UPF data-network address.
The UPF kernel forwards between TUN and the server link. Only the
reference router has Linux IPv4 addresses on its transport interfaces.
The TUN MTU is 1464 bytes for an N3 IP MTU of 1500 bytes after accounting
for outer IPv4 (20), UDP (8) and the basic GTP-U header (8).

The `sftp` client in `access` uses the same inner IPv4 route as the rover
and reaches `sftp_server` on `10.24.0.2:2222`. SSH handles the secure session
and carries the SFTP request stream. [SSH/SFTP component design](sftp-spec.md)

## Packet path

1. The rover opens a TCP connection from `10.23.0.2` to `10.24.0.2`.
2. The access kernel routes the IP packet into TUN. The gNB process reads it,
   adds GTP-U TEID 1001 and sends it in UDP to the UPF.
3. The access-to-switch link carries untagged Ethernet. The switch tags
   VLAN 100 on the trunk. The transport router forwards by outer IPv4.
4. The UPF checks its receive TEID and writes the inner IP packet to
   `tun-upf`. Linux forwards it to the server link.
5. The response follows the reverse route. The UPF sends it with TEID
   1002, which the gNB validates before writing it to the rover TUN.

## Development workflow

Build with CMake and run CTest after changes. Use reference mode first
to distinguish tunnel or endpoint bugs from raw Ethernet forwarding bugs.
Then exercise the C++ transport with the same endpoints and packet captures.
Use `scripts/lab.sh down` to stop the lab and remove its namespaces.
The logs remain in `build/lab-state`.

| Setting | Default | Usage |
|---|---|---|
| `LAB_BUILD` | `build` under the repository | Absolute path to the CMake output dir. |
| `LAB_STATE` | `LAB_BUILD/lab-state` | Dedicated writable directory for logs and runtime state. |
| `LAB_PREFIX` | `gnss5g` | Prefix for namespace names. Use a distinct prefix and state dir for each lab instance. |
| `LAB_RTCM_FILE` | Generated synthetic fixture | Absolute path to a local RTCM 3 recording. |

Fault commands are `sudo scripts/lab.sh fault teid`,
`sudo scripts/lab.sh fault vlan` and `sudo scripts/lab.sh fault clear`.
Capture points include `access tun-rover` for inner IP,
`router trunk0` for tagged N3 traffic and `router n3right` for the
routed untagged link. Inspect `build/lab-state/gnb.log` for rejected TEIDs.
A restored fault configuration can start a new TCP session. Restart the
rover probe to check recovery independently of TCP retry timing.

When extending the lab, assign new address ranges and TEIDs in the
topology script and update the test assertions alongside the changes.

## Component interfaces

```text
gtp_tunnel TUN LOCAL_IP:PORT PEER_IP:PORT TX_TEID RX_TEID
gtp_tunnel --config FILE
gtp_tunnel --check-config FILE
rtcm_server LISTEN_IP:PORT FILE INTERVAL_MS
rover_client SERVER_IP:PORT FRAME_COUNT [TIMEOUT_MS]
sftp_server LISTEN_IP:PORT EXPORT_DIR HOST_KEY_PEM USER AUTHORIZED_KEY
```

Create and configure the TUN interfaces before starting the tunnel processes.
Each endpoint attaches to its TUN devices by name and uses one UDP socket
on its N3 address. The receive path checks the peer configured for a TEID. The reciprocal requirement is
`gnb.tx == upf.rx` and `upf.tx == gnb.rx`. Counters are written on SIGUSR1 and on process shutdown. The first unknown TEID is also logged when it occurs.

The RTCM server loads valid frames from the supplied file and loops the
recording at a fixed interval for each of up to eight simultaneous clients. The rover
exits successfully when it reaches the requested valid frame count within
its time budget. Codec responsibilities live under `include/lab/`. At the tunnel boundary,
`gtp_tunnel.cpp` attaches real Linux TUN interfaces through a device factory.
`tunnel/reactor.cpp` consumes a packet-oriented FD, which lets its loopback
test substitute datagram socket pairs while running the same event loop,
UDP socket, and reload logic. The
pure Ethernet and IPv4 dataplanes live under `src/net/` and can be tested
without privileges or packet sockets. See [networking.md](networking.md)
for the switch and router command lines and forwarding behavior.
