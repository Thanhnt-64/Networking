# 5G user-plane lab for GNSS

An offline C++20 lab for tracing RTCM traffic from a rover through a simplified
5G N3 user-plane tunnel. Run it on one Ubuntu machine or VM. The transport
network can use a Linux reference switch and router or the project's own C++
implementations.

## Build

On Ubuntu, install `build-essential`, `cmake`, `iproute2`, `iputils-ping`,
`ethtool`, `python3`, `curl` and `tcpdump`. Run the lab on a host or VM
with network namespaces, `/dev/net/tun` and sudo access.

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

## Integration test

The test script creates isolated namespaces, checks each transport mode,
exercises both faults and cleans up.

```sh
sudo ./tests/integration.sh build both
```

## Documentation

- [Requirements and protocol specification](docs/spec.md)
- [Architecture, topology and development guide](docs/design.md)
- [C++ switch and router behavior](docs/networking.md)
- [Test plan and automation](docs/testing.md)
