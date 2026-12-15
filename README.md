# 5G user-plane lab for GNSS

An offline C++20 lab for tracing RTCM traffic from a rover through a simplified
5G N3 user-plane tunnel. Run it on one Ubuntu machine or VM. The transport
network can use a Linux reference switch and router or the project's own C++
implementations.

The dual profile demonstrates two UE sessions on one N3 socket and a live
TEID update that interrupts only the selected session. The C++ dataplane
includes a learning VLAN switch, an IPv4 forwarder with a radix route table,
an epoll-based GTP-U endpoint, concurrent RTCM replay, and SFTP file transfer
over an SSHv2 server implemented in the lab.

## Build

On Ubuntu, install `build-essential`, `cmake`, `iproute2`, `iputils-ping`,
`ethtool`, `python3`, `curl`, `tcpdump`, `libssl-dev`, `openssl` and
`openssh-client`. Run the lab on a host or VM with network namespaces,
`/dev/net/tun` and sudo access. The CTest suite also runs on unprivileged
loopback.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j
ctest --test-dir build --output-on-failure
```

## Run

```sh
sudo scripts/lab.sh up linux
sudo scripts/lab.sh exec access ping -c 2 10.24.0.2
sudo scripts/lab.sh exec access curl --noproxy '*' --max-time 3 http://10.24.0.2:8080/health
sudo scripts/lab.sh exec access "$PWD/build/rover_client" 10.24.0.2:9000 3 5000
sudo scripts/lab.sh down

sudo scripts/lab.sh up cpp
# Repeat the same probes against the C++ switch and router.
sudo scripts/lab.sh down
```

Keep a lab instance running to capture the tagged N3 traffic while invoking
the HTTP or RTCM probe from another terminal.

```sh
sudo scripts/lab.sh exec router tcpdump -eni trunk0 -s0 -w - 'vlan 100 and udp port 2152' > n3.pcap
```

The default fixture has synthetic RTCM 3 framing and valid CRCs. Set
`LAB_RTCM_FILE` to an absolute path to replay a local recording instead.
No real GNSS hardware or internet connection is required at runtime.

## SFTP file transfer

Both modes start `sftp_server` on `10.24.0.2:2222`. Use the OpenSSH `sftp`
client from the `access` namespace to list the export, retrieve `demo.rtcm3`
or upload a new file. Lab startup provisions the rover key and pins the
server key in a dedicated `known_hosts` file. The spec has a copyable transfer
example. [SSH/SFTP specification and usage](docs/sftp-spec.md)

## Two-session demo

```sh
sudo scripts/lab.sh up cpp dual
sudo scripts/lab.sh exec access curl --noproxy '*' --interface 10.23.0.3 http://10.24.0.2:8080/health
sudo scripts/lab.sh down
```

Set `LAB_DEBUG=1` with `sudo env` when starting the lab to trace per-packet
forwarding decisions and tunnel drops. See the [debug walkthrough](docs/testing.md#lần-theo-một-gói-ở-chế-độ-debug).

The [operations guide](docs/operations.md) walks through changing the TEID
of rover 1 while rover 2 continues to reach the same HTTP service.

## Integration test

The test script creates isolated namespaces, downloads an RTCM file over
SFTP in each transport mode, exercises VLAN and TEID faults in the single
profile, then checks dual-session isolation and live reload.

```sh
sudo ./tests/integration.sh build both
```

## Documentation

- [Requirements and protocol specification](docs/spec.md)
- [Architecture, topology and development guide](docs/design.md)
- [Component and class diagrams](docs/component-diagrams.md)
- [Sequence and activity diagrams](docs/flows.md)
- [Dual-session configuration and operations](docs/operations.md)
- [C++ switch and router behavior](docs/networking.md)
- [SSH and SFTP specification](docs/sftp-spec.md)
- [Test plan and automation](docs/testing.md)
