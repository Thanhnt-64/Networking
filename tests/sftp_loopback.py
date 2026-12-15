"""Exercise our SSH and SFTP server with independent OpenSSH clients."""

import base64
import os
from pathlib import Path
import select
import shutil
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import time


def u32(value):
    return struct.pack("!I", value)


def blob(value):
    return u32(len(value)) + value


def message(code, fields):
    return blob(bytes([code]) + fields)


def read_exact(stream, size):
    result = bytearray()
    deadline = time.monotonic() + 5
    while len(result) < size:
        remaining = deadline - time.monotonic()
        assert remaining > 0 and select.select([stream], [], [], remaining)[0], "SFTP read timed out"
        block = os.read(stream.fileno(), size - len(result))
        assert block, "SFTP closed while a message was outstanding"
        result.extend(block)
    return bytes(result)


def read_message(stream):
    size = struct.unpack("!I", read_exact(stream, 4))[0]
    assert 0 < size <= 128 * 1024, size
    return read_exact(stream, size)


def status(code, request):
    return bytes([101]) + u32(request) + u32(code)


def free_port():
    with socket.socket() as reserve:
        reserve.bind(("127.0.0.1", 0))
        return reserve.getsockname()[1]


def make_keys(root, server):
    subprocess.run(
        ["openssl", "genpkey", "-algorithm", "ED25519", "-out", "host.pem"],
        cwd=root, check=True,
    )
    for key in ("rover", "other"):
        subprocess.run(
            ["ssh-keygen", "-q", "-t", "ed25519", "-N", "", "-f", key],
            cwd=root, check=True,
        )
    der = subprocess.check_output(
        ["openssl", "pkey", "-in", "host.pem", "-pubout", "-outform", "DER"], cwd=root,
    )
    oid = bytes.fromhex("302a300506032b6570032100")
    assert der.startswith(oid) and len(der) == len(oid) + 32
    host_public = b"ssh-ed25519 " + base64.b64encode(blob(b"ssh-ed25519") + blob(der[len(oid):]))
    assert subprocess.check_output([server, "--host-public-key", "host.pem"], cwd=root).strip() == host_public
    return host_public


def wait_until_ready(server, log):
    for _ in range(80):
        if "sftp_server_ready" in log.read_text():
            return
        assert server.poll() is None, log.read_text()
        time.sleep(0.025)
    raise AssertionError(log.read_text())


def client_options(port, key, known):
    return [
        "-F", "/dev/null", "-i", key, "-oIdentitiesOnly=yes", "-oIdentityAgent=none",
        "-oBatchMode=yes", "-oPreferredAuthentications=publickey", "-oStrictHostKeyChecking=yes",
        f"-oUserKnownHostsFile={known}", "-oGlobalKnownHostsFile=/dev/null",
        "-oConnectTimeout=3", "-oLogLevel=ERROR", f"-oPort={port}",
    ]


def batch(root, port, commands, key="rover", known="known_hosts", user="lab"):
    return subprocess.run(
        ["sftp", "-B", "65536", "-R", "16", "-b", "-", *client_options(port, key, known),
         f"{user}@127.0.0.1"],
        cwd=root, input=commands, text=True, capture_output=True, timeout=15,
    )


def assert_success(result):
    assert result.returncode == 0, result.stdout + result.stderr


def test_upload_lifecycle(root, port, export):
    args = ["ssh", *client_options(port, "rover", "known_hosts"), "-T", "-s", "lab@127.0.0.1", "sftp"]
    with subprocess.Popen(args, cwd=root, stdin=subprocess.PIPE, stdout=subprocess.PIPE) as client:
        def request(code, request_id, fields):
            client.stdin.write(message(code, u32(request_id) + fields))
            client.stdin.flush()
            return read_message(client.stdout)

        def open_upload(request_id, name):
            opened = request(3, request_id, blob(name) + u32(0x1A) + u32(0))
            header = bytes([102]) + u32(request_id) + u32(4)
            assert opened.startswith(header) and len(opened) == len(header) + 4, opened
            return opened[5:]

        # Exercise partial input and multiple SFTP messages in one byte stream.
        hello = message(1, u32(3))
        client.stdin.write(hello[:2])
        client.stdin.flush()
        client.stdin.write(hello[2:] + message(16, u32(1) + blob(b".")))
        client.stdin.flush()
        assert read_message(client.stdout) == bytes([2]) + u32(3)
        assert read_message(client.stdout).startswith(bytes([104]) + u32(1) + u32(1) + blob(b"/"))

        # A traversal path is rejected, with the correct SFTP request ID.
        assert request(3, 2, blob(b"../outside.bin") + u32(1) + u32(0)).startswith(status(3, 2))

        # A failed WRITE prevents CLOSE from publishing earlier bytes.
        handle = open_upload(3, b"too-large.bin")
        assert request(6, 4, handle + struct.pack("!Q", 0) + blob(b"start")).startswith(status(0, 4))
        assert request(6, 5, handle + struct.pack("!Q", 8 * 1024 * 1024) + blob(b"x")).startswith(status(4, 5))
        assert request(4, 6, handle).startswith(status(4, 6))
        assert not (export / "too-large.bin").exists()

        # Confirm that an upload remains invisible until an explicit CLOSE.
        handle = open_upload(7, b"interrupted.bin")
        assert request(6, 8, handle + struct.pack("!Q", 0) + blob(b"unfinished")).startswith(status(0, 8))
        assert not (export / "interrupted.bin").exists()
        client.kill()
        client.wait(timeout=3)

    for _ in range(80):
        if not list(export.glob(".sftp-*")):
            break
        time.sleep(0.025)
    assert not list(export.glob(".sftp-*")), "aborted upload file was not cleaned up"
    assert not (export / "interrupted.bin").exists()


def run(server_path):
    server_path = str(Path(server_path).resolve())
    with tempfile.TemporaryDirectory(prefix="gnss-sftp-") as scratch:
        root = Path(scratch)
        export = root / "export"
        export.mkdir()
        host_public = make_keys(root, server_path)
        port = free_port()
        host = f"[127.0.0.1]:{port} ".encode()
        (root / "known_hosts").write_bytes(host + host_public + b"\n")
        (root / "wrong_hosts").write_bytes(host + (root / "other.pub").read_bytes())
        (root / "outside.bin").write_bytes(b"outside the export")
        (export / "symlink.bin").symlink_to(root / "outside.bin")
        (export / "corrections.rtcm3").write_bytes(b"loopback file fixture")
        # Over 2 MiB to exercise channel windows across multiple packets.
        contents = bytes(range(256)) * 12_000
        (root / "upload.bin").write_bytes(contents)
        log = root / "server.log"
        with log.open("w") as output, subprocess.Popen(
            [server_path, f"127.0.0.1:{port}", "export", "host.pem", "lab", "rover.pub"],
            cwd=root, stdout=output, stderr=subprocess.STDOUT,
        ) as server:
            try:
                wait_until_ready(server, log)
                result = batch(root, port, "ls\nget corrections.rtcm3 retrieved.rtcm3\n"
                               "put upload.bin incoming.bin\nget incoming.bin returned.bin\nbye\n")
                assert_success(result)
                assert "corrections.rtcm3" in result.stdout and "symlink.bin" not in result.stdout
                assert (root / "retrieved.rtcm3").read_bytes() == (export / "corrections.rtcm3").read_bytes()
                assert (export / "incoming.bin").read_bytes() == (root / "returned.bin").read_bytes() == contents

                for settings, reason in (
                    ({"key": "other"}, "Permission denied"),
                    ({"user": "other"}, "Permission denied"),
                    ({"known": "wrong_hosts"}, "Host key verification failed"),
                ):
                    failed = batch(root, port, "ls\n", **settings)
                    assert failed.returncode != 0 and reason in failed.stderr, failed.stderr

                for command in ("get symlink.bin should-not-exist", "put upload.bin corrections.rtcm3"):
                    failed = batch(root, port, command + "\n")
                    assert failed.returncode != 0, failed.stdout + failed.stderr
                assert not (root / "should-not-exist").exists()
                assert (export / "corrections.rtcm3").read_bytes() == b"loopback file fixture"

                denied_shell = subprocess.run(
                    ["ssh", *client_options(port, "rover", "known_hosts"), "-T", "lab@127.0.0.1", "echo unused"],
                    cwd=root, text=True, capture_output=True, timeout=5,
                )
                assert denied_shell.returncode != 0 and "exec request failed" in denied_shell.stderr
                test_upload_lifecycle(root, port, export)
                assert_success(batch(root, port, "ls\nbye\n"))
                for entry in ("sftp_ssh_keys_ready", "sftp_ssh_authenticated", "sftp_subsystem_started",
                              f"sftp_upload_closed bytes={len(contents)}"):
                    assert entry in log.read_text(), log.read_text()
            except Exception:
                print(log.read_text(), file=sys.stderr)
                raise
            finally:
                if server.poll() is None:
                    server.send_signal(signal.SIGTERM)
                assert server.wait(timeout=4) == 0, log.read_text()
    print("OpenSSH interop passed: SSH key exchange/authentication, SFTP list/get/put and export limits")


if __name__ == "__main__":
    missing = [name for name in ("ssh", "sftp", "ssh-keygen", "openssl") if not shutil.which(name)]
    if missing:
        print("SKIP: missing " + ", ".join(missing))
        sys.exit(77)
    run(sys.argv[1])
