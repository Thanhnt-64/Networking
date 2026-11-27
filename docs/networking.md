# C++ switch and IPv4 router

The Linux and C++ modes use the same ports, interface addresses and probes.
Both modes put IEEE 802.1Q VLAN 100 between the switch `trunk0` and the router
`trunk0`. `vlan100` terminates the tag in the router namespace before the
router processes Ethernet, ARP and IPv4. The router's `n3right` link to UPF
carries untagged frames. The C++ switch and router are separate processes.

```text
access:n3            switch                         router                 upf:n3
192.0.2.2/24 ── access0 ── trunk0 ═ VLAN 100 ═ trunk0/vlan100 ── n3right ── 198.51.100.2/24
                                             192.0.2.1/24      198.51.100.1/24
```

These are the **outer** N3 IPv4 networks. The C++ router sees UDP and GTP-U as
opaque IP payload. It changes the outer TTL and IPv4 header checksum, then
rewrites the Ethernet header according to the egress port and next hop.

## Process interfaces

The topology script prepares the interfaces and starts these commands in their
respective namespaces in C++ mode:

```bash
l2_switch access0:access:100 trunk0:trunk:100
ipv4_router vlan100:192.0.2.1/24 n3right:198.51.100.1/24
```

Each program expects at least two distinct, already configured Ethernet
interface names. A switch access port has one VID. A trunk takes a comma-separated
VID allowlist, such as `trunk0:trunk:100,200`. The valid VID range is 1–4094.
Router interface arguments supply the addresses that the C++ router owns, so
leave these addresses unassigned in Linux and leave kernel IPv4 forwarding
off in the router namespace. Interface MAC and MTU come from Linux. The route
option has the form `--route PREFIX/LENGTH:IF[:NEXT_HOP]`. For example, a
router can reach an additional subnet behind the UPF-side neighbor with
`--route 203.0.113.0/24:n3right:198.51.100.2`.

Running the binaries requires `CAP_NET_RAW` in their namespaces. For the lab
script and interface creation, follow the privileged Ubuntu setup in the
project README. The topology uses isolated `veth` devices. Host-generated
packets on either side of the custom forwarding path need complete checksums
on the wire. The topology script disables TX checksum offload on the sending
`n3` devices in C++ mode because a raw capture can otherwise contain partial
checksums whose offload metadata is lost when the byte copy is reinjected.

## Switch behavior

- Accepts untagged access ingress and single-tagged `0x8100` trunk ingress.
  Frames with a missing or unexpected tag, reserved VID 0 or 4095, or stacked
  tags are discarded. Tagged trunk-to-trunk forwarding preserves PCP and DEI.
- Learns the unicast source MAC per `(VID, MAC)` and refreshes or moves the entry
  when another frame arrives. Entries expire after five minutes. Capacity is
  4,096 learned entries. Each ingress event removes expired entries.
- Floods broadcast, ordinary multicast and unknown destinations within a VLAN.
  Known unicast goes to the learned egress. The ingress port and ports outside the
  VLAN are excluded. Reserved link-local bridge control frames are dropped.
- Includes one loop-free topology. Spanning tree, link aggregation, VLAN
  translation and provider bridging are outside this implementation's scope.

The raw socket run loop receives complete frames on each port using promiscuous
membership and filters `PACKET_OUTGOING`. If Linux supplied a stripped VLAN
header through `PACKET_AUXDATA`, the runtime restores it before calling the
switch. Transmit sets the interface and link-layer protocol explicitly.

## Router behavior

- Accepts untagged ARP requests and replies directed to the port, plus broadcasts
  for ARP. It responds to requests for its own address. ARP cache entries are
  per interface and live for 60 seconds. Cache capacity is 1,024 entries.
- Adds connected prefixes from the interfaces. Selects the longest matching
  prefix via `Ipv4PrefixTable<Route>`, a radix trie with at most 32 steps per lookup. In an equal-prefix tie, connected routes precede
  static routes, and earlier routes of the same kind win. Static routes may
  define an on-link next hop.
- Accepts unicast IPv4 Ethernet frames addressed to the ingress port MAC.
  Validates header size, total length and checksum. Discards group/broadcast
  IP traffic. Forwarded IPv4 packets receive TTL and header-checksum updates.
- Queues up to eight packets per unresolved neighbor and up to 64 neighbors.
  Sends an initial ARP request and up to two retries at one-second intervals.
  ARP resolution flushes the queue. A third unanswered interval discards it.
- Answers ICMP echo addressed to a local router IP. Reports ICMP Time Exceeded
  for expired TTL, Network Unreachable for missing routes, and Fragmentation
  Needed for an oversized DF packet. ICMP errors quote the original IP header
  and up to eight payload bytes. Errors are suppressed for noninitial fragments
  and incoming ICMP errors.
- Existing IPv4 fragments transit when they fit egress MTU. Oversized non-DF
  packets are dropped. The educational router omits fragmentation, NAT, dynamic
  routing, ARP failure ICMP and processing of IPv4 option semantics. It keeps
  option bytes while forwarding and includes them in the header checksum.

## Proving the path

With the lab up in `cpp` mode, open these captures from the project root in two
terminals and run a rover HTTP or ping probe in another terminal:

```bash
sudo scripts/lab.sh exec router tcpdump -eni trunk0 'vlan 100 and udp port 2152'
sudo scripts/lab.sh exec router tcpdump -eni n3right 'udp port 2152'
sudo scripts/lab.sh exec access curl -fsS --max-time 3 http://10.24.0.2:8080/health
```

For each direction, compare the outer IPv4 source and destination, TTL and
Ethernet addresses on both router ports. The packet sent out by the router has
an outer TTL one lower and a new Ethernet header. The GTP-U TEID and inner
TCP/IP bytes match on both captures. The same checks apply in `linux` mode.

`src/net/dataplane.hpp` exposes `Switch::ingest`, `Router::ingest` and
`Router::tick` with explicit time and returned frames. Unit tests call these
methods directly with in-memory Ethernet frames. They run without raw sockets
or namespace permissions.
