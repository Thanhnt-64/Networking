"""Exercise concurrent RTCM streams and the connection cap over TCP loopback."""

import contextlib
import os
import pathlib
import socket
import subprocess
import sys
import tempfile
import time


def connect(port):
    return socket.create_connection(("127.0.0.1", port), timeout=2)


def read_frame(client):
    data = bytearray()
    while len(data) < 9:
        chunk = client.recv(9 - len(data))
        if not chunk:
            raise AssertionError("stream closed before a complete RTCM frame")
        data.extend(chunk)
    return bytes(data)


def wait_ready(server, port):
    for _ in range(40):
        if server.poll() is not None:
            raise AssertionError("replay server quit during startup")
        try:
            return connect(port)
        except ConnectionRefusedError:
            time.sleep(0.025)
    raise AssertionError("replay server never listened")


def run(server_binary, client_binary, generator):
    with tempfile.TemporaryDirectory() as directory:
        fixture = pathlib.Path(directory) / "sample.rtcm3"
        subprocess.run([sys.executable, generator, fixture], check=True)
        first_frame = fixture.read_bytes()[:9]

        with socket.socket() as port_probe:
            port_probe.bind(("127.0.0.1", 0))
            port = port_probe.getsockname()[1]

        with subprocess.Popen([server_binary, f"127.0.0.1:{port}", fixture, "120"]) as server:
            try:
                with contextlib.ExitStack() as clients:
                    first = clients.enter_context(wait_ready(server, port))
                    assert read_frame(first) == first_frame
                    # Keep first connected while a separate, CRC-checking
                    # client must establish its own replay from frame one.
                    result = subprocess.run(
                        [client_binary, f"127.0.0.1:{port}", "3", "1500"],
                        timeout=2,
                        check=True,
                        capture_output=True,
                        text=True,
                        env={**os.environ, "LAB_DEBUG": "1"},
                    )
                    assert "rtcm_valid=3" in result.stdout
                    assert "rover_connected" in result.stderr
                    assert "valid=3 target=3 bad_crc=0" in result.stderr
                    for _ in range(7):
                        # The short-lived client may hold its worker until its
                        # next send detects the peer closed. Retry rejected sockets.
                        for attempt in range(10):
                            with contextlib.ExitStack() as attempt_scope:
                                active = attempt_scope.enter_context(connect(port))
                                try:
                                    frame = read_frame(active)
                                except (AssertionError, ConnectionResetError):
                                    if attempt == 9:
                                        raise
                                    time.sleep(0.05)
                                    continue
                                assert frame == first_frame
                                clients.enter_context(attempt_scope.pop_all())
                                break
                    with connect(port) as rejected:
                        try:
                            assert rejected.recv(1) == b"", "ninth client should be rejected"
                        except ConnectionResetError:
                            pass
                    server.terminate()
                    assert server.wait(timeout=3) == 0
            finally:
                if server.poll() is None:
                    server.kill()
                    server.wait()


if __name__ == "__main__":
    run(*sys.argv[1:])
