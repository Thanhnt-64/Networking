"""Exercise the simulator's same-origin HTTP API over a real loopback connection."""

import json
from pathlib import Path
import signal
import subprocess
import sys
from urllib.error import HTTPError
from urllib.request import Request, urlopen


def request(base, path, data=None, origin=None):
    body = json.dumps(data).encode() if data is not None else None
    headers = {"Content-Type": "application/json"} if body is not None else {}
    if origin:
        headers["Origin"] = origin
    return urlopen(Request(base + path, data=body, headers=headers), timeout=3)


def test(engine):
    ui = Path(__file__).resolve().parents[1] / "ui" / "serve.py"
    with subprocess.Popen([sys.executable, ui, "--engine", engine, "--port", "0"],
                          stdout=subprocess.PIPE, text=True) as server:
        try:
            base = server.stdout.readline().split()[-1]
            with request(base, "/") as page:
                assert "Content-Security-Policy" in page.headers
                assert "RPL Lab" in page.read().decode()
            with request(base, "/api/state") as response:
                initial = json.load(response)
                assert initial["time"] == 3000 and len(initial["nodes"]) == 5

            def command(**data):
                with request(base, "/api/command", data) as response:
                    return json.load(response)

            assert command(action="probe", source=1, target=4)["probe"]["path"] == [1, 2, 4]
            command(action="link", id=2, up=False, loss=0, cost=1)
            assert command(action="run", ms=2500)["nodes"][3]["parent"] == 3
            assert command(action="probe", source=1, target=4)["probe"]["path"] == [1, 3, 4]
            reset = command(action="reset", scenario="line", seed=42, mop=0)
            assert reset["mop"] == 0 and reset["time"] == 0
            next_state = command(action="step")
            assert next_state["time"] > 0
            assert command(action="run", ms=4500)["stats"]["dao"] == 0

            for payload, origin, expected in (
                ({"action": "run", "ms": -1}, None, 400),
                ({"action": "reset", "scenario": "line", "seed": 1, "mop": 1}, None, 400),
                ({"action": "repair"}, "http://example.test", 403),
            ):
                try:
                    request(base, "/api/command", payload, origin)
                except HTTPError as error:
                    assert error.code == expected
                else:
                    raise AssertionError("invalid command accepted")
        finally:
            server.send_signal(signal.SIGINT)
            assert server.wait(timeout=4) == 0


if __name__ == "__main__":
    test(sys.argv[1])
