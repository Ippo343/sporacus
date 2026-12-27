"""The development server for the web app: web-sim.cpp (the firmware's core on a model of the box)
behind HTTP and a WebSocket on 127.0.0.1, speaking docs/web-api.md, and at /sim the page that
changes the simulated box (control.html). Standard library only; needs g++ on the PATH.

    python tools/simulator/web-server.py [scenario] [--speed 60] [--port 8080] [--static <web folder>]
                                         [--telegram] [--new-box]
"""

import argparse
import base64
import hashlib
import http.server
import importlib.util
import json
import os
import re
import socket
import ssl
import struct
import subprocess
import sys
import threading
import time
import urllib.parse

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
SOURCE = os.path.join(ROOT, "tools", "simulator", "web-sim.cpp")
PROGRAM = os.path.join(ROOT, ".pio", "web-sim.exe" if os.name == "nt" else "web-sim")
SCENARIOS = ("normal", "dry", "tank", "dead-sensor", "no-grow", "reports", "wifi-setup")
MAX_MESSAGE = 1023  # WebApi::kMessageSize less its end
TELEGRAM_HOST = "api.telegram.org"
TELEGRAM_SPEED = 60  # the most with real Telegram: the hourly reminders are in the box's time
MAX_REPLY = 64 * 1024  # TelegramWire::kMaxReply
TICK_S = 0.1
CONTROL = os.path.join(ROOT, "tools", "simulator", "control.html")
# What /sim/set takes: one of the words, or a number in the range.
CONTROLS = {
    "sensor": ("auto", "hand", "stuck", "high", "dead"), "humidity": range(0, 101),
    "temperature": range(0, 51), "tank": ("empty", "full"), "room_humidity": range(0, 101),
    "room_temperature": range(0, 41), "speed": range(1, 601), "wifi": ("on", "off"),
    "power_cut": range(1, 86401), "wiring": ("damaged",),
}
_SPEC = importlib.util.spec_from_file_location(
    "web_bundle", os.path.join(ROOT, "build-scripts", "web_bundle.py"))
web_bundle = importlib.util.module_from_spec(_SPEC)
_SPEC.loader.exec_module(web_bundle)


def allowed(key, value):
    choices = CONTROLS.get(key)
    if isinstance(choices, range):
        return type(value) in (int, float) and choices.start <= value <= choices.stop - 1
    return choices is not None and value in choices


def build():
    """Compiles the simulator if any source is newer than it."""
    sources = [SOURCE]
    for folder in ("include", os.path.join("test", "support")):
        folder = os.path.join(ROOT, folder)
        sources += [os.path.join(folder, name) for name in os.listdir(folder)]
    if os.path.exists(PROGRAM):
        if os.path.getmtime(PROGRAM) >= max(map(os.path.getmtime, sources)):
            return
    os.makedirs(os.path.dirname(PROGRAM), exist_ok=True)
    subprocess.run(["g++", "-std=c++17", "-O2", "-Wall", "-Wextra", "-Werror",
                    "-Wno-stringop-truncation", "-static", "-I", os.path.join(ROOT, "include"),
                    "-I", os.path.join(ROOT, "test", "support"), SOURCE, "-o", PROGRAM],
                   check=True)


def complete(reply):
    """Whether an HTTP reply is all there; one without a length ends with the connection."""
    head, found, body = reply.partition(b"\r\n\r\n")
    if not found:
        return False
    head = head.lower()
    if b"transfer-encoding: chunked" in head:
        return body.endswith(b"0\r\n\r\n")
    length = re.search(rb"\ncontent-length: *(\d+)", head)
    return length is not None and len(body) >= int(length[1])


class Wire:
    """One job's connection to Telegram, on its own thread: the firmware's request out, the raw
    reply back for the firmware to read. The request holds the token: nothing of it is printed."""

    def __init__(self, sim, line, fake_port):
        _, self.ident, seconds, request = line.split(" ")
        self.sim = sim
        self.fake_port = fake_port  # tests only: plain TCP to 127.0.0.1
        self.dropped = False
        self.connection = None
        threading.Thread(target=self.run, args=(int(seconds), bytes.fromhex(request)),
                         daemon=True).start()

    def connect(self):
        if self.fake_port is not None:
            return socket.create_connection(("127.0.0.1", self.fake_port), 10)
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)  # checks the certificate and name
        context.load_default_certs()
        plain = socket.create_connection((TELEGRAM_HOST, 443), 10)
        try:
            return context.wrap_socket(plain, server_hostname=TELEGRAM_HOST)
        except BaseException:
            plain.close()
            raise

    def run(self, seconds, request):
        opened, reply, failure = "fail", b"", None
        try:
            with self.connect() as self.connection:
                if self.dropped:
                    return
                opened = "ok"
                deadline = time.monotonic() + seconds
                self.connection.settimeout(seconds)
                self.connection.sendall(request)
                while not complete(reply) and len(reply) <= MAX_REPLY:
                    self.connection.settimeout(max(deadline - time.monotonic(), 0.001))
                    piece = self.connection.recv(4096)
                    if not piece:
                        break
                    reply += piece
        except ssl.SSLCertVerificationError as error:
            opened = "date" if error.verify_code in (9, 10) else "fail"  # not yet, or expired
            failure = "certificate refused"
        except Exception as error:  # its text may hold anything: the kind only
            failure = type(error).__name__
        if self.dropped:
            return
        if failure is None and not complete(reply):
            failure = "connection closed"
        status = reply[9:12]
        if failure is None and status != b"200" and status.isdigit():
            failure = "HTTP " + status.decode()
        if failure is not None:
            print("Telegram: request failed (%s)" % failure, flush=True)
        try:
            self.sim.command("tgr %s %s %s" % (self.ident, opened, reply.hex() or "-"))
        except (OSError, RuntimeError, ValueError):
            pass  # stopped

    def drop(self):
        """The board restarted or stops: whatever comes is for nobody."""
        self.dropped = True
        try:
            self.connection.shutdown(socket.SHUT_RDWR)
        except (AttributeError, OSError):
            pass


class Sim:
    """The one simulator process. A command and its answer are exchanged under the lock."""

    def __init__(self, scenario, speed, telegram=False, fake_port=None, new_box=False):
        self.telegram = telegram
        self.fake_port = fake_port
        self.wire = None
        self.process = subprocess.Popen(
            [PROGRAM, scenario, str(int(time.time())), str(speed)]
            + ["telegram"] * telegram + ["new"] * new_box,
            stdin=subprocess.PIPE, stdout=subprocess.PIPE)
        self.lock = threading.Lock()
        self.clients = {}
        self.next_id = 1
        if self.line() != "ready":
            raise RuntimeError("the simulator did not start")

    def line(self):
        line = self.process.stdout.readline()
        if not line:
            raise RuntimeError("the simulator stopped")
        return line.decode("utf-8").rstrip("\r\n")

    def command(self, text):
        """Runs one command; messages for clients go out, the other lines come back."""
        with self.lock:
            if self.process.poll() is not None:
                return []  # stopped
            self.process.stdin.write((text + "\n").encode("ascii"))
            self.process.stdin.flush()
            answer = []
            while (line := self.line()) != ".":
                if line.startswith("send "):
                    _, to, message = line.split(" ", 2)
                    for ident, client in list(self.clients.items()):
                        if to in ("*", str(ident)):
                            client.send(message.encode("utf-8"))
                elif line.startswith("tg "):
                    self.wire = Wire(self, line, self.fake_port)
                elif line == "restart":
                    if self.wire:
                        self.wire.drop()
                    for client in list(self.clients.values()):
                        client.close()
                else:
                    answer.append(line)
            return answer

    def tick(self):
        last = time.monotonic()
        while self.process.poll() is None:
            time.sleep(TICK_S)
            now = time.monotonic()
            try:
                self.command("tick %d" % min(int((now - last) * 1000), 1000))
            except (OSError, RuntimeError, ValueError):
                return  # stopped
            last = now

    def stop(self):
        with self.lock:
            if self.wire:
                self.wire.drop()
            self.process.kill()
            self.process.wait()
            self.process.stdin.close()
            self.process.stdout.close()


class Socket:
    """The server's end of one WebSocket."""

    def __init__(self, connection):
        self.connection = connection
        self.lock = threading.Lock()

    def frame(self, opcode, payload):
        head = bytes([0x80 | opcode])
        if len(payload) < 126:
            head += bytes([len(payload)])
        else:
            head += bytes([126]) + struct.pack(">H", len(payload))
        try:
            with self.lock:
                self.connection.sendall(head + payload)
        except OSError:
            self.close()

    def send(self, payload):
        self.frame(1, payload)

    def close(self):
        try:
            self.connection.shutdown(2)
        except OSError:
            pass


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    timeout = 30

    def log_message(self, *args):
        pass

    def reply(self, status, body=b"", kind="text/plain", headers=(), length=None):
        self.send_response(status)
        if status != 304:
            self.send_header("Content-Type", kind)
        self.send_header("Content-Length", str(len(body) if length is None else length))
        # "no-cache": kept, but asked about every time.
        self.send_header("Cache-Control", "no-cache")
        for name, value in headers:
            self.send_header(name, value)
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        host = self.headers.get("Host", "")
        url = urllib.parse.urlsplit(self.path)
        if not self.our_host(host):
            self.reply(403, b"wrong host")
        elif url.path == "/sim":
            self.control()
        elif url.path == "/sim/state":
            self.state("state -")
        elif url.path == "/ws":
            self.websocket(host)
        elif url.path.startswith("/csv/"):
            self.csv(url.path[5:], urllib.parse.parse_qs(url.query).get("n", ["0"])[0])
        else:
            self.page(url.path)

    def our_host(self, host):
        return (host.isascii() and " " not in host
                and self.server.sim.command("host " + (host or "-")) == ["ok"])

    def do_POST(self):
        host = self.headers.get("Host", "")
        origin = self.headers.get("Origin", "-")
        length = self.headers.get("Content-Length", "")
        self.close_connection = True
        # Read before refusing: closing on an unread body can lose the answer on Windows.
        body = self.rfile.read(int(length)) if length.isdigit() and int(length) <= 512 else None
        if (not self.our_host(host) or " " in origin or not origin.isascii()
                or self.server.sim.command("origin %s %s" % (host, origin or "-")) != ["ok"]):
            self.reply(403, b"refused")
        elif self.path != "/sim/set":
            self.reply(404, b"not found")
        elif self.headers.get("Content-Type") != "application/json":
            self.reply(415, b"JSON only")
        elif body is None:
            self.reply(413, b"too long")
        else:
            try:
                changes = json.loads(body)
                if not all(allowed(key, value) for key, value in changes.items()):
                    raise ValueError
            except (ValueError, TypeError, AttributeError, RecursionError):
                self.reply(400, b"no such control or value")
                return
            if self.server.sim.telegram and changes.get("speed", 0) > TELEGRAM_SPEED:
                self.reply(400, b"at most 60x with real Telegram")
                return
            self.close_connection = False
            for key, value in changes.items():
                if key in ("speed", "power_cut"):
                    value = int(value)
                self.server.sim.command("sim %s %s" % (key, value))
            self.state("state -")

    def state(self, command):
        for line in self.server.sim.command("sim " + command):
            if line.startswith("state "):
                self.reply(200, line[6:].encode("ascii"), "application/json")
                return
        self.reply(500, b"the simulator stopped")

    def control(self):
        """The control page, in the app's own style."""
        try:
            with open(CONTROL, encoding="utf-8") as page, \
                    open(os.path.join(self.server.static, "app.css"), encoding="utf-8") as style:
                text = page.read().replace("/* app.css */", style.read())
        except OSError as failure:
            self.reply(500, str(failure).encode("utf-8"))
            return
        self.reply(200, text.encode("utf-8"), "text/html; charset=utf-8")

    def csv(self, what, number):
        if what not in ("fine", "medium", "coarse", "events", "report") or not number.isdigit():
            self.reply(404, b"no such download")
            return
        lines = self.server.sim.command("csv %s %s" % (what, number))
        if lines == ["no"]:
            self.reply(404, b"no such download")
            return
        body = b"".join(bytes.fromhex(line[4:]) for line in lines)
        self.reply(200, body, "text/csv; charset=utf-8", [
            ("Content-Disposition", 'attachment; filename="sporacus-%s.csv"' % what)])

    def page(self, path):
        """The app as the board serves it, built anew from the sources on every request."""
        if path not in ("/", "/index.html"):
            self.reply(404, b"not found")
            return
        try:
            data, tag = web_bundle.build(self.server.static)
        except (OSError, ValueError) as failure:
            self.reply(500, str(failure).encode("utf-8"))
            return
        had = self.headers.get("If-None-Match", "").encode("latin-1").hex()
        headers = [("ETag", tag), ("Vary", "Accept-Encoding")]
        if self.server.sim.command("cached %s %s" % (had or "00", tag)) == ["ok"]:
            self.reply(304, headers=headers, length=len(data))
        else:
            self.reply(200, data, "text/html; charset=utf-8",
                       headers + [("Content-Encoding", "gzip")])

    def websocket(self, host):
        sim = self.server.sim
        key = self.headers.get("Sec-WebSocket-Key")
        origin = self.headers.get("Origin", "-")
        if not key or " " in origin or not origin.isascii():
            self.reply(403, b"refused")
            return
        with sim.lock:
            ident, sim.next_id = sim.next_id, sim.next_id + 1
        if sim.command("conn %d %s %s" % (ident, host, origin or "-")) != ["ok"]:
            self.reply(403, b"refused")
            return
        accept = base64.b64encode(hashlib.sha1(
            (key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").encode()).digest()).decode()
        self.send_response(101)
        self.send_header("Upgrade", "websocket")
        self.send_header("Connection", "Upgrade")
        self.send_header("Sec-WebSocket-Accept", accept)
        self.end_headers()
        self.wfile.flush()
        self.connection.settimeout(None)
        socket = Socket(self.connection)
        sim.clients[ident] = socket
        try:
            self.messages(ident, socket)
        except (OSError, ValueError):
            pass
        finally:
            sim.clients.pop(ident, None)
            sim.command("gone %d" % ident)
            self.close_connection = True

    def read(self, count):
        data = self.rfile.read(count)
        if len(data) != count:
            raise ValueError("closed")
        return data

    def messages(self, ident, socket):
        while True:
            first, second = self.read(2)
            opcode, length = first & 0x0F, second & 0x7F
            if length == 126:
                length = struct.unpack(">H", self.read(2))[0]
            # Whole, masked text frames that fit, as a browser sends them.
            if length == 127 or length > MAX_MESSAGE or not second & 0x80 or not first & 0x80:
                socket.frame(8, struct.pack(">H", 1009))
                return
            mask = self.read(4)
            payload = bytes(b ^ mask[i % 4] for i, b in enumerate(self.read(length)))
            if opcode == 8:
                socket.frame(8, payload[:2])
                return
            if opcode == 9:
                socket.frame(10, payload)
            elif opcode == 1:
                self.server.sim.command("msg %d %s" % (ident, payload.hex() or "00"))


class Server(http.server.ThreadingHTTPServer):
    daemon_threads = True

    def __init__(self, port, sim, static=None):
        super().__init__(("127.0.0.1", port), Handler)
        self.sim = sim
        self.static = static

    def handle_error(self, request, client_address):
        pass  # a client that went away


WEB = os.path.join(os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))), "web")


def serve(scenario, speed=1, port=0, static=None, telegram=False, fake_port=None,
          new_box=False):
    """A running server and its simulator, for the tests; port 0 takes a free one. telegram: the
    jobs really go to Telegram, or for the tests to a fake at fake_port on 127.0.0.1."""
    if telegram and speed > TELEGRAM_SPEED:
        raise ValueError("at most %dx with real Telegram" % TELEGRAM_SPEED)
    build()
    sim = Sim(scenario, speed, telegram, fake_port, new_box)
    server = Server(port, sim, static or WEB)
    for run in (server.serve_forever, sim.tick):
        threading.Thread(target=run, daemon=True).start()
    return server


def stop(server):
    server.shutdown()
    server.server_close()
    server.sim.stop()


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("scenario", nargs="?", default="normal", choices=SCENARIOS)
    parser.add_argument("--speed", type=int, default=1, help="simulated seconds per second")
    parser.add_argument("--port", type=int, default=8080)
    parser.add_argument("--static", help="the app's sources, instead of web/")
    parser.add_argument("--telegram", action="store_true",
                        help="really send to Telegram, with the bot token typed into the app")
    parser.add_argument("--new-box", action="store_true",
                        help="start without a wiring, as a box fresh from flashing")
    args = parser.parse_args()
    if args.telegram and args.speed > TELEGRAM_SPEED:
        parser.error("at most --speed %d with --telegram" % TELEGRAM_SPEED)
    server = serve(args.scenario, args.speed, args.port, args.static, args.telegram,
                   new_box=args.new_box)
    if args.telegram:
        print("Telegram is real: messages go out to %s." % TELEGRAM_HOST)
    print("http://127.0.0.1:%d  (ws://127.0.0.1:%d/ws), Ctrl+C to stop" %
          (server.server_port, server.server_port))
    print("control page: http://127.0.0.1:%d/sim" % server.server_port, flush=True)
    try:
        while server.sim.process.poll() is None:
            time.sleep(1)
    except KeyboardInterrupt:
        pass
    stop(server)
    return 0


if __name__ == "__main__":
    sys.exit(main())
