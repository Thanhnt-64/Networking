# Lab v1 specification

## Purpose

Demonstrate bidirectional access to a data network over an emulated 5G N3
transport. A GNSS rover opens a TCP connection to a correction stream. A
separate HTTP probe gives a quick connectivity check from the same rover.

## Requirements

| ID | Requirement | Acceptance evidence |
|---|---|---|
| F1 | Linux builds C++20 tunnel, switch, router and RTCM programs with CMake. | Clean build and passing CTest. |
| F2 | Support a Linux reference transport and a C++ transport on the same topology. | Repeat the same probes in both modes. |
| F3 | Carry bidirectional IPv4 through N3 using one static GTP-U session. | Ping server from access. Observe uplink TEID 1001 and downlink TEID 1002 on UDP port 2152. |
| F4 | Carry a tagged VLAN 100 link and route the outer IPv4 traffic. | Capture VLAN 100 at the router trunk. Compare outer TTL on either side of the router. |
| F5 | Reach HTTP and RTCM services behind UPF. | HTTP 200 with JSON status and three complete RTCM frames with valid CRC. |
| F6 | Isolate an N3 tunnel failure from underlay reachability. | Configure a downlink TEID mismatch. Direct N3 ping still works, HTTP probe times out and gNB logs `unknown_teid`. |
| F7 | Reproduce VLAN isolation. | Move switch access port to VLAN 200. Direct N3 ping and HTTP probe fail. Restore VLAN and verify recovery. |

## Protocol contract

- **Ethernet and IEEE 802.1Q** — access port untagged, trunk tagged with VLAN
  100. The C++ transport owns VLAN classification, tag rewriting and MAC
  forwarding at the switch. The router uses a Linux VLAN subinterface on
  its tagged link.
- **IPv4** — the N3 router forwards according to the outer destination. The
  inner packet is unchanged while GTP-U encapsulates it across N3.
  ARP resolves Ethernet next hops. ICMP echo exercises underlay and
  tunneled connectivity. The C++ router owns its synthetic IPv4 gateway
  addresses and answers their ARP requests.
- **UDP** — bound to the local N3 IP and port 2152 for both tunnel endpoints.
- **GTP-U** — the lab subset uses version 1, PT set, flags byte 0x30, message type
  0xff (G-PDU) and an eight-byte mandatory header. Length is the number of
  payload bytes following that header. Length and TEID are big-endian.
  Receive TEID is specific to the local tunnel endpoint. Payload is one
  IPv4 packet. See 3GPP TS 29.281 for the full protocol.
- **TCP and RTCM 3** — TCP is the rover-to-server transport. RTCM 3 over TCP
  is a byte stream. Each RTCM frame begins with 0xd3, carries a 10-bit
  payload length and ends with CRC-24Q over the header and payload.
- **HTTP** — `GET /health` on TCP port 8080 returns status 200 and the JSON
  object `{"status":"ok"}`.

The radio side is represented by TUN and the lab provisions TEIDs manually.
The scope covers one rover, one session, G-PDU forwarding and RTCM transport.
A full 5G deployment adds radio protocols, control plane and other header
extensions such as the PDU Session Container carrying QoS information.
Interoperability with a production gNB or UPF is outside the acceptance scope. The lab reports RTCM framing and integrity, while a positioning
engine would be needed to calculate RTK solutions.
