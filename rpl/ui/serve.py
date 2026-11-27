"""Serve the local RPL lab and proxy commands to its C++ simulator."""

from argparse import ArgumentParser
from http import HTTPStatus
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
from pathlib import Path
import subprocess
import threading


ASSETS = Path(__file__).resolve().parent
STATIC = {
    "/": ("index.html", "text/html; charset=utf-8"),
    "/style.css": ("style.css", "text/css; charset=utf-8"),
    "/app.js": ("app.js", "text/javascript; charset=utf-8"),
}


class Engine:
    def __init__(self, executable):
        self.lock = threading.Lock()
        self.process = subprocess.Popen(
            [str(executable)], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
            text=True, encoding="utf-8", bufsize=1,
        )

    def command(self, command):
        with self.lock:
            self.process.stdin.write(command + "\n")
            self.process.stdin.flush()
            output = self.process.stdout.readline()
            if not output:
                raise RuntimeError("C++ simulator stopped")
            return output

    def close(self):
        if self.process.poll() is None:
            self.process.terminate()
            try:
                self.process.wait(timeout=2)
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.process.wait()
        self.process.stdin.close()
        self.process.stdout.close()


def as_integer(data, field, minimum, maximum):
    value = data.get(field)
    if type(value) is not int or not minimum <= value <= maximum:
        raise ValueError(f"invalid {field}")
    return value


def parse_command(data):
    if not isinstance(data, dict):
        raise ValueError("expected a JSON object")
    action = data.get("action")
    if not isinstance(action, str):
        raise ValueError("invalid action")
    if action in {"state", "step", "repair", "refresh"}:
        return action
    if action == "run":
        return f"run {as_integer(data, 'ms', 1, 60000)}"
    if action == "reset":
        scenario = data.get("scenario")
        if scenario not in ("diamond", "line", "mesh"):
            raise ValueError("invalid scenario")
        seed = as_integer(data, "seed", 0, 2**32 - 1)
        mode = as_integer(data, "mop", 0, 2)
        if mode == 1:
            raise ValueError("unsupported MOP")
        return f"reset {scenario} {seed} {mode}"
    if action == "link":
        link = as_integer(data, "id", 0, 495)
        up = data.get("up")
        if type(up) is not bool:
            raise ValueError("invalid link state")
        loss = as_integer(data, "loss", 0, 100)
        cost = as_integer(data, "cost", 1, 9)
        return f"link {link} {int(up)} {loss} {cost}"
    if action in {"probe", "dis"}:
        source = as_integer(data, "source", 1, 32)
        target = as_integer(data, "target", 1 if action == "probe" else 0, 32)
        return f"{action} {source} {target}"
    raise ValueError("unknown action")


class Handler(BaseHTTPRequestHandler):
    def setup(self):
        self.request.settimeout(10)
        super().setup()

    def log_message(self, format, *args):
        pass

    def write_response(self, status, content_type, body):
        self.send_response(status)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.send_header("X-Content-Type-Options", "nosniff")
        self.send_header("Content-Security-Policy",
                         "default-src 'self'; style-src 'self' 'unsafe-inline'; "
                         "base-uri 'none'; frame-ancestors 'none'; form-action 'none'")
        self.end_headers()
        self.wfile.write(body)

    def reply(self, status, output):
        self.write_response(status, "application/json; charset=utf-8", output.encode("utf-8"))

    def error(self, status, reason):
        self.reply(status, json.dumps({"error": reason}))

    def local_request(self):
        port = self.server.server_port
        host = self.headers.get("Host")
        origin = self.headers.get("Origin")
        return host in (f"127.0.0.1:{port}", f"localhost:{port}") and (
            origin is None or origin == f"http://{host}"
        )

    def call_engine(self, command):
        try:
            result = self.server.engine.command(command)
            status = HTTPStatus.BAD_REQUEST if "error" in json.loads(result) else HTTPStatus.OK
            self.reply(status, result)
        except (OSError, RuntimeError, json.JSONDecodeError):
            self.error(HTTPStatus.SERVICE_UNAVAILABLE, "C++ simulator unavailable")

    def do_GET(self):
        if not self.local_request():
            self.error(HTTPStatus.FORBIDDEN, "use the printed localhost URL")
        elif self.path in STATIC:
            filename, content_type = STATIC[self.path]
            self.write_response(HTTPStatus.OK, content_type, (ASSETS / filename).read_bytes())
        elif self.path == "/api/state":
            self.call_engine("state")
        else:
            self.error(HTTPStatus.NOT_FOUND, "unknown resource")

    def do_POST(self):
        if not self.local_request():
            self.error(HTTPStatus.FORBIDDEN, "use the printed localhost URL")
            return
        if self.path != "/api/command":
            self.error(HTTPStatus.NOT_FOUND, "unknown resource")
            return
        if self.headers.get_content_type() != "application/json":
            self.error(HTTPStatus.UNSUPPORTED_MEDIA_TYPE, "expected application/json")
            return
        try:
            size = int(self.headers.get("Content-Length", "0"))
            if not 0 < size <= 4096:
                raise ValueError("invalid request size")
            command = parse_command(json.loads(self.rfile.read(size)))
        except (UnicodeDecodeError, ValueError, TimeoutError) as error:
            self.error(HTTPStatus.BAD_REQUEST, str(error))
            return
        self.call_engine(command)


def main():
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("--engine", type=Path, default=ASSETS.parent / "build" / "rpl_sim")
    parser.add_argument("--port", type=int, default=8765)
    args = parser.parse_args()

    try:
        engine = Engine(args.engine.resolve())
    except OSError as error:
        parser.exit(2, f"Build rpl_sim first. {error}\n")

    try:
        with ThreadingHTTPServer(("127.0.0.1", args.port), Handler) as server:
            server.engine = engine
            engine.command("run 3000")
            print(f"RPL Lab → http://127.0.0.1:{server.server_port}", flush=True)
            server.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        engine.close()


if __name__ == "__main__":
    main()
