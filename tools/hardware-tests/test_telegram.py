"""The development server's --telegram against a fake Telegram on 127.0.0.1: the firmware's own
requests and its reading of the replies. Nothing leaves the machine; the /live edit takes a minute."""

import contextlib
import io
import json
import socket
import socketserver
import threading
import time
import unittest

from test_web import get, post, web_server
from webclient import Client

TOKEN = "111111111:MADE-UP-token-for-tests-only_000000"
CHAT = -1009999


class Fake(socketserver.ThreadingTCPServer):
    daemon_threads = True

    def __init__(self):
        super().__init__(("127.0.0.1", 0), Bot)
        self.calls = []  # (method, body)
        self.updates = []
        self.hang = self.drop = False
        self.hanging = 0  # polls held open now
        threading.Thread(target=self.serve_forever, daemon=True).start()

    def say(self, text):
        ident = len(self.updates) + 1
        self.updates.append({"update_id": ident, "message": {
            "message_id": ident, "date": int(time.time()), "chat": {"id": CHAT},
            "from": {"is_bot": False, "first_name": "Tester"}, "text": text}})


class Bot(socketserver.StreamRequestHandler):
    def handle(self):
        fake = self.server
        path = self.rfile.readline().decode().split()[1]
        headers = dict(line.decode().rstrip().split(": ", 1)
                       for line in iter(self.rfile.readline, b"\r\n"))
        body = json.loads(self.rfile.read(int(headers["Content-Length"])))
        token, method = path[len("/bot"):].split("/")
        if token != TOKEN or headers["Host"] != web_server.TELEGRAM_HOST:
            return
        fake.calls.append((method, body))
        if fake.drop:
            fake.drop = False
            return
        if fake.hang and method == "getUpdates":
            fake.hanging += 1
            with contextlib.suppress(OSError):
                self.connection.recv(1)  # until the other end gives up
            fake.hanging -= 1
            return
        result = True
        if method == "getMe":
            result = {"username": "made_up_bot"}
        elif method == "sendMessage":
            result = {"message_id": len(fake.calls)}
        elif method == "getUpdates":
            until = time.monotonic() + body["timeout"]
            while True:
                result = [u for u in fake.updates if u["update_id"] >= body["offset"]][:1]
                if result or fake.hang or time.monotonic() >= until:
                    break
                time.sleep(0.05)
        reply = json.dumps({"ok": True, "result": result}).encode()
        with contextlib.suppress(OSError):
            self.wfile.write(b"HTTP/1.1 200 OK\r\nContent-Length: %d\r\n\r\n%s" % (len(reply), reply))


class RealTelegram(unittest.TestCase):
    def wait(self, wanted, seconds=30):
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            found = wanted()
            if found:
                return found
            time.sleep(0.05)
        self.fail("it never happened:\n%s" % self.output.getvalue())

    def sent(self, part, method="sendMessage"):
        return self.wait(lambda: [b for m, b in self.fake.calls
                                  if m == method and part in b["text"]], 90)[0]

    def test_the_chat(self):
        self.fake = Fake()
        self.addCleanup(self.fake.server_close)
        self.addCleanup(self.fake.shutdown)
        self.output = io.StringIO()
        with contextlib.redirect_stdout(self.output), contextlib.redirect_stderr(self.output):
            server = web_server.serve("normal", 60, telegram=True,
                                      fake_port=self.fake.server_address[1])
            try:
                seen = self.chat(server)
            finally:
                web_server.stop(server)
        for text in (self.output.getvalue(), seen):
            self.assertNotIn(TOKEN.split(":")[1], text)
        self.assertNotIn("Tester", self.output.getvalue())
        self.assertNotIn(str(CHAT), self.output.getvalue())

    def chat(self, server):
        fake = self.fake
        app = Client("127.0.0.1", server.server_port)
        self.addCleanup(app.close)
        app.ok("telegram_token", token=TOKEN)
        app.ok("telegram_code")
        telegram = self.wait(lambda: app.next_state()["telegram"].get("code") and app.state["telegram"])
        self.assertGreater(telegram["code_s"], 500)  # real seconds, at 60x
        fake.say("/connect " + telegram["code"])
        self.sent("connected")
        self.wait(lambda: app.next_state()["telegram"]["chat"])

        fake.say("/status")
        self.sent("Humidity ")
        fake.say("/set target 88")
        self.sent("target: ")
        rows = app.ok("settings")["settings"]
        self.assertEqual([r["value"] for r in rows if r["name"] == "target"], [88])

        fake.say("/live")
        live = self.wait(lambda: [b for m, b in fake.calls if b.get("disable_notification")])[0]
        self.assertIn("Updated ", live["text"])
        post(server, {"sensor": "dead"})
        self.wait(lambda: [b for m, b in fake.calls if m == "sendMessage"
                           and "sensor" in b["text"].lower() and "Updated" not in b["text"]])
        post(server, {"sensor": "auto"})
        self.sent("Updated ", "editMessageText")

        # A poll that never answers holds nothing up.
        fake.hang = True
        self.wait(lambda: fake.hanging)
        started = time.monotonic()
        app.ok("settings")
        status, state = post(server, {"tank": "empty"})
        self.assertEqual((status, state["telegram_real"]), (200, True))
        self.assertLess(time.monotonic() - started, 2)
        self.assertEqual(post(server, {"speed": 600}), (400, "at most 60x with real Telegram"))

        # A power cut drops it; the new board polls again, and only once.
        post(server, {"power_cut": 3600})
        polls = len(fake.calls)
        self.wait(lambda: len(fake.calls) > polls and fake.hanging == 1)

        fake.hang = False
        app = Client("127.0.0.1", server.server_port)
        self.addCleanup(app.close)
        app.next_state()
        post(server, {"tank": "full"})
        fake.drop = True
        self.wait(lambda: "request failed (connection closed)" in self.output.getvalue())
        fake.say("/help")
        self.sent("/settings - ")
        return "".join(app.seen) + get(server, "/sim/state")[1] + get(server, "/csv/events")[1]


class Bounds(unittest.TestCase):
    def test_speed_is_limited(self):
        with self.assertRaises(ValueError):
            web_server.serve("normal", 600, telegram=True)

    def test_off_by_default(self):
        server = web_server.serve("normal")
        self.addCleanup(web_server.stop, server)
        self.assertFalse(server.sim.telegram)
        self.assertFalse(json.loads(get(server, "/sim/state")[1])["telegram_real"])


if __name__ == "__main__":
    unittest.main()
