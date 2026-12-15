"""Run the production epoll reactor with loopback UDP and socketpair TUN adapters."""

import contextlib
import os
import pathlib
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import time


def packet(ue, uplink):
    addresses = [socket.inet_aton(f"10.23.0.{ue}"), socket.inet_aton("10.24.0.2")]
    if not uplink:
        addresses.reverse()
    return b"\x45\x00\x00\x14" + bytes(8) + b"".join(addresses)


def gpdu(teid, inner):
    return struct.pack("!BBHI", 0x30, 0xFF, len(inner), teid) + inner


def wait_log(process, path, expected):
    deadline = time.monotonic() + 3
    while time.monotonic() < deadline:
        log = path.read_text()
        if expected in log:
            return
        if process.poll() is not None:
            raise AssertionError(f"reactor exited before {expected}\n{log}")
        time.sleep(0.02)
    raise AssertionError(f"reactor did not log {expected}\n{path.read_text()}")


def test_reactor(binary):
    with tempfile.TemporaryDirectory() as directory, contextlib.ExitStack() as stack:
        config = pathlib.Path(directory) / "gnb.conf"
        logs = pathlib.Path(directory) / "gtp.log"

        peer = stack.enter_context(socket.socket(socket.AF_INET, socket.SOCK_DGRAM))
        peer.bind(("127.0.0.1", 0))
        peer.settimeout(2)
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as reserve:
            reserve.bind(("127.0.0.1", 0))
            bind = reserve.getsockname()

        def update(first_rx):
            line = f"listen {bind[0]}:{bind[1]}\n"
            peer_addr = f"127.0.0.1:{peer.getsockname()[1]}"
            staged = config.with_suffix(".tmp")
            staged.write_text(
                line + f"session tun-rover {peer_addr} 1001 {first_rx} 10.23.0.2 gnb\n"
                f"session tun-rover2 {peer_addr} 2001 2002 10.23.0.3 gnb\n"
            )
            staged.replace(config)

        def tun_pair():
            client, adapter = socket.socketpair(socket.AF_UNIX, socket.SOCK_DGRAM)
            stack.enter_context(client)
            stack.enter_context(adapter)
            client.settimeout(2)
            adapter.setblocking(False)
            return client, adapter

        first, first_adapter = tun_pair()
        second, second_adapter = tun_pair()
        descriptors = (first_adapter.fileno(), second_adapter.fileno())
        update(1002)
        with logs.open("w") as output, subprocess.Popen(
            [binary, config, *(str(fd) for fd in descriptors)],
            stderr=output,
            pass_fds=descriptors,
            env={**os.environ, "LAB_DEBUG": "1"},
        ) as reactor:
            try:
                wait_log(reactor, logs, "gtp_tunnel_ready sessions=2 generation=1")
                first.send(packet(2, True))
                assert peer.recvfrom(4096) == (gpdu(1001, packet(2, True)), bind)
                wait_log(reactor, logs, "dir=tx tun=tun-rover teid=1001")
                second.send(packet(3, True))
                assert peer.recvfrom(4096) == (gpdu(2001, packet(3, True)), bind)

                update(2002)  # Duplicate RX TEID is invalid.
                reactor.send_signal(signal.SIGHUP)
                wait_log(reactor, logs, "gtp_tunnel_reload_rejected generation=1")
                peer.sendto(gpdu(1002, packet(2, False)), bind)
                assert first.recv(4096) == packet(2, False)

                update(1999)
                reactor.send_signal(signal.SIGHUP)
                wait_log(reactor, logs, "gtp_tunnel_reloaded generation=2")
                peer.sendto(gpdu(1002, packet(2, False)), bind)
                peer.sendto(gpdu(2002, packet(3, False)), bind)
                assert second.recv(4096) == packet(3, False)
                wait_log(reactor, logs, "unknown_teid=1")
                wait_log(reactor, logs, "tun=tun-rover rx_teid=1999 tx_teid=1001")
                wait_log(reactor, logs, "dir=rx tun=tun-rover2 teid=2002")
                wait_log(reactor, logs, "reason=unknown_teid")
                assert any(line.startswith("gtp_drop ") and "teid=1002 " in line
                           and "reason=unknown_teid" in line for line in logs.read_text().splitlines())
                first.setblocking(False)
                try:
                    assert not first.recv(4096), "stale TEID delivered to rover 1"
                except BlockingIOError:
                    pass
                first.settimeout(2)
                peer.sendto(gpdu(1999, packet(2, False)), bind)
                assert first.recv(4096) == packet(2, False)

                reactor.send_signal(signal.SIGUSR1)
                wait_log(reactor, logs, "gtp_tunnel_stats generation=2 tx=2 rx=3 unknown_teid=1")
                reactor.terminate()
                assert reactor.wait(timeout=3) == 0
            finally:
                if reactor.poll() is None:
                    reactor.kill()
                    reactor.wait()


if __name__ == "__main__":
    test_reactor(sys.argv[1])
