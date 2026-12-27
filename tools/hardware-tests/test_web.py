"""The whole of docs/web-api.md against the development server: the firmware's own core on a model
of the box. Needs g++ to build it, as test_harness.py does."""

import gzip
import http.client
import importlib.util
import json
import os
import shutil
import tempfile
import time
import unittest

import cases
from webclient import Client, Refused

_PATH = os.path.join(os.path.dirname(__file__), "..", "simulator", "web-server.py")
_SPEC = importlib.util.spec_from_file_location("web_server", _PATH)
web_server = importlib.util.module_from_spec(_SPEC)
_SPEC.loader.exec_module(web_server)

PASSWORD = "sup3r-s3cret-pass"
TOKEN = "123456789:AAHsecretSECRETsecretSECRETsecret_-9"


def get(server, path, host=None):
    connection = http.client.HTTPConnection("127.0.0.1", server.server_port, timeout=10)
    connection.request("GET", path, headers={"Host": host or "127.0.0.1:%d" % server.server_port})
    response = connection.getresponse()
    body = response.read().decode("utf-8")
    connection.close()
    return response, body


def post(server, body, **headers):
    """One change from the control page; a header set to None is left out."""
    here = "127.0.0.1:%d" % server.server_port
    headers = {"Host": here, "Origin": "http://" + here, "Content-Type": "application/json", **headers}
    connection = http.client.HTTPConnection("127.0.0.1", server.server_port, timeout=10)
    connection.request("POST", "/sim/set", body if isinstance(body, str) else json.dumps(body),
                       {name: value for name, value in headers.items() if value is not None})
    response = connection.getresponse()
    text = response.read().decode("utf-8")
    connection.close()
    return response.status, json.loads(text) if response.status == 200 else text


def fetch(server, path, **headers):
    connection = http.client.HTTPConnection("127.0.0.1", server.server_port, timeout=10)
    connection.request("GET", path, headers=headers)
    response = connection.getresponse()
    body = response.read()
    connection.close()
    return response, body


class App(unittest.TestCase):
    """The one page the firmware embeds, served as the board serves it."""

    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.web = os.path.join(folder.name, "web")
        shutil.copytree(web_server.WEB, self.web)

    def change(self, name, old, new):
        with open(os.path.join(self.web, name), encoding="utf-8") as file:
            text = file.read()
        self.assertIn(old, text)
        with open(os.path.join(self.web, name), "w", encoding="utf-8") as file:
            file.write(text.replace(old, new))

    def test_it_is_one_page_sent_once(self):
        server = web_server.serve("normal", static=self.web)
        self.addCleanup(web_server.stop, server)
        first, body = fetch(server, "/")
        self.assertEqual(first.status, 200)
        page = gzip.decompress(body).decode()
        self.assertNotIn('<script src', page)
        self.assertNotIn('rel="stylesheet"', page)
        self.assertIn("App.start();", page)
        self.assertGreater(page.index("<script>"), page.index('id="sheet"'))
        self.assertEqual(first.getheader("Content-Encoding"), "gzip")
        self.assertEqual(first.getheader("Cache-Control"), "no-cache")
        self.assertEqual(first.getheader("Vary"), "Accept-Encoding")
        tag = first.getheader("ETag")
        again, nothing = fetch(server, "/index.html", **{"If-None-Match": 'W/"x", ' + tag})
        self.assertEqual((again.status, nothing), (304, b""))
        for name in ("ETag", "Cache-Control", "Content-Length", "Vary"):
            self.assertEqual(again.getheader(name), first.getheader(name), name)
        self.assertEqual(fetch(server, "/app.js")[0].status, 404)
        self.change("start.js", "App.start();", "App.start(); // changed")
        new, _ = fetch(server, "/", **{"If-None-Match": tag})
        self.assertEqual(new.status, 200)
        self.assertNotEqual(new.getheader("ETag"), tag)

    def refused(self, error=ValueError):
        with self.assertRaises(error):
            web_server.web_bundle.build(self.web)

    def test_what_would_be_fetched_fails_the_build(self):
        self.change("index.html", "</body>", '<img src="logo.png"></body>')
        self.refused()

    def test_a_missing_file_fails_the_build(self):
        os.remove(os.path.join(self.web, "lib.js"))
        self.refused(FileNotFoundError)

    def test_a_script_that_would_end_early_fails_the_build(self):
        self.change("start.js", "App.start();", "App.start('</SCRIPT>');")
        self.refused()
        self.change("start.js", "App.start('</SCRIPT>');", "App.start(); // <!--")
        self.refused()


class Server(unittest.TestCase):
    scenario = "normal"
    speed = 1
    new_box = False

    @classmethod
    def setUpClass(cls):
        cls.server = web_server.serve(cls.scenario, cls.speed, new_box=cls.new_box)

    @classmethod
    def tearDownClass(cls):
        web_server.stop(cls.server)

    def client(self, **kwargs):
        client = Client("127.0.0.1", self.server.server_port, **kwargs)
        self.addCleanup(client.close)
        return client

    def pages(self, client, cmd, key, cursor, send=None, **fields):
        items = []
        for _ in range(100):
            answer = client.ok(cmd, **fields)
            items += answer[key]
            if answer[cursor] is None:
                return items
            fields[send or cursor] = answer[cursor]
        self.fail("the pages do not end")


class Normal(Server):
    def test_state_comes_unasked(self):
        client = self.client()
        state = client.next_state()
        self.assertEqual(state["version"], "sim")
        self.assertEqual(state["grow"]["name"], "Shiitake Happens")
        self.assertEqual(state["net"]["host"], "sporacus.local")
        for key in ("say", "why", "next", "fans", "mister"):
            self.assertTrue(state["status"][key])
        self.assertGreater(client.next_state()["uptime_s"], 0)

    def test_every_read(self):
        client = self.client()
        table = self.pages(client, "settings", "settings", "next", "from")
        self.assertEqual(len({row["name"] for row in table}), len(table))
        self.assertIn("target", [row["name"] for row in table])
        for section in range(client.ok("rules")["sections"]):
            self.assertTrue(client.ok("rules", section=section)["items"])
        self.assertEqual(client.ok("wifi")["saved"][0]["ssid"], "Home WiFi")
        self.assertEqual(client.ok("diary")["total_g"], 410)
        self.assertEqual(client.ok("reports")["reports"], [])
        points = client.ok("history", span=3600, points=60)
        self.assertEqual((points["tier"], points["bucket"]), ("fine", 60))
        self.assertGreater(len(points["points"]), 30)
        self.assertTrue(all(len(point) == 11 for point in points["points"]))
        first = client.ok("events")
        events = first["events"] + client.ok("events", before=first["before"])["events"]
        times = [event["t"] for event in events]
        self.assertEqual(times, sorted(times, reverse=True))
        yours = self.pages(client, "events", "events", "before", filter="yours")
        self.assertIn("harvest", [event["kind"] for event in yours])

    def test_downloads(self):
        for what in ("fine", "medium", "coarse", "events"):
            response, body = get(self.server, "/csv/" + what)
            self.assertEqual(response.status, 200)
            self.assertIn("attachment", response.getheader("Content-Disposition"))
            self.assertTrue(body.startswith('"time_utc","boot"'), what)
            self.assertGreater(body.count("\r\n"), 2)
        self.assertEqual(get(self.server, "/csv/diary")[0].status, 404)
        self.assertEqual(get(self.server, "/csv/report?n=abc")[0].status, 404)

    def test_other_sites_are_refused(self):
        here = "127.0.0.1:%d" % self.server.server_port
        for origin in ("http://evil.com", "null", "https://" + here, "http://127.0.0.1:1"):
            with self.assertRaises(Refused):
                self.client(origin=origin)
        with self.assertRaises(Refused):
            self.client(host_header="evil.com", origin="http://evil.com")
        self.assertEqual(get(self.server, "/csv/events", host="evil.com")[0].status, 403)
        self.client(origin="http://" + here).next_state()

    def test_limits_and_rubbish(self):
        client = self.client()
        for rubbish in (b"", b"{", b"\xff\xfe", b'{"cmd":[]}', b"[1]"):
            client.send_raw(rubbish)
            self.assertFalse(client.reply(None)["ok"])
        for _ in range(100):
            client.send_raw(b'{"cmd":"nothing","id":1}')
        errors = [client.reply(1)["error"] for _ in range(100)]
        self.assertIn("unknown command", errors)
        self.assertIn("too many messages", errors)
        big = self.client()
        big.send_raw(b" " * 2000)
        with self.assertRaises((ConnectionError, OSError)):
            while True:
                big.receive()

    def test_four_clients_at_once(self):
        time.sleep(0.3)  # for the other tests' to be gone
        clients = [self.client() for _ in range(4)]
        with self.assertRaises(Refused):
            self.client()
        for client in clients:
            client.ok("rules")
        for client in clients:
            client.close()
        time.sleep(0.3)


class Commands(Server):
    """Each test leaves the box as the next one can take it."""

    def test_settings_and_overrides(self):
        client = self.client()
        client.ok("set", name="target", value=88.5)
        self.assertEqual(client.call("set", name="target", value=95)["ok"], False)
        client.ok("override", output="fans", mode="on", seconds=60)
        client.seen.clear()
        state = client.next_state()
        self.assertTrue(state["fans"]["override"]["on"])
        client.ok("override", output="fans", mode="auto")
        client.ok("refilled")
        client.ok("alert_test", fault="hot")
        self.assertIn("hot", [banner["fault"] for banner in client.next_state()["banners"]])
        client.ok("alert_test", off=True)
        changed = [e for e in client.ok("events", filter="yours")["events"] if e["kind"] == "setting"]
        self.assertEqual((changed[0]["by"], changed[0]["after"]), ("web", 88.5))
        self.assertFalse(client.call("factory_reset", confirm=True)["ok"])
        client.ok("factory_reset", confirm="RESET")

    def test_a_grow_to_its_report(self):
        client = self.client()
        client.ok("note_add", text="caps opening \u00e9 \U0001F344")
        time.sleep(0.2)
        client.ok("picking_add", grams=300)
        time.sleep(0.2)
        entry = client.ok("diary")["entries"][-1]["entry"]
        client.ok("picking_set", entry=entry, grams=320)
        time.sleep(0.2)
        client.ok("diary_delete", entry=entry, confirm=True)
        time.sleep(0.2)
        self.assertFalse(client.call("grow_start", name="second")["ok"])
        self.assertFalse(client.call("grow_finish")["ok"])
        client.ok("grow_finish", confirm=True, note="done")
        for _ in range(20):
            if not client.next_state()["grow"]["on"]:
                break
        self.assertFalse(client.state["grow"]["on"])
        report = client.ok("reports")["reports"][0]
        self.assertEqual(report["name"], "Shiitake Happens")
        for part in ("summary", "flushes", "pickings", "notes", "days", "settings", "changes",
                     "faults"):
            client.ok("report", n=report["n"], part=part)
        self.assertIn("caps opening \u00e9 \U0001F344",
                      get(self.server, "/csv/report?n=%d" % report["n"])[1])
        client.ok("report_delete", n=report["n"], confirm=True)
        client.ok("grow_start", name="Lion's mane")
        client.ok("grow_abandon", confirm=True)
        time.sleep(0.2)
        client.ok("grow_start", name="Oyster")

    def test_network_telegram_and_secrets(self):
        client = self.client()
        client.ok("name", name="Spore Box")
        client.ok("timezone", zone="Europe/London")
        client.ok("time", unix=1800000000)
        client.ok("wifi_add", ssid="Other", password=PASSWORD)
        client.ok("wifi_scan")
        client.ok("telegram_token", token=TOKEN)
        client.ok("telegram_commands", on=True)
        client.ok("telegram_code")
        for _ in range(3):
            client.next_state()
        self.assertEqual(client.state["telegram"]["bot"], "sporacus_sim_bot")
        self.assertTrue(client.state["telegram"]["code"])
        self.assertIn("Other", [network["ssid"] for network in client.ok("wifi")["saved"]])
        self.assertFalse(client.call("telegram_token", token=TOKEN[:20])["ok"])
        self.assertFalse(client.call("wifi_add", ssid="x", password="sup3r")["ok"])
        for command in ("settings", "rules", "wifi", "diary", "reports", "history", "events"):
            client.ok(command)
        everything = "".join(client.seen)
        for what in ("fine", "events"):
            everything += get(self.server, "/csv/" + what)[1]
        for secret in ("sup3r", "secretSECRET", "AAHsecret"):
            self.assertNotIn(secret, everything)
        client.ok("wifi_remove", ssid="Other", confirm=True)
        client.ok("telegram_off", confirm=True)
        client.ok("restart", confirm=True)


class NewBox(Server):
    new_box = True

    def test_nothing_runs_until_the_wiring_is_set(self):
        client = self.client()
        state = client.next_state()
        self.assertEqual((state["wiring"], state["grow"]["on"], state["sensor"]["state"]),
                         ("unset", False, "waiting"))
        self.assertEqual(state["banners"], [])
        self.assertFalse(client.call("grow_start", name="x")["ok"])
        wiring = client.ok("wiring")
        client.ok("wiring_set", confirm=True, relay_on="low", **wiring["suggested"])
        with self.assertRaises((ConnectionError, OSError)):
            while True:
                client.receive()
        again = self.client()
        self.assertEqual(again.next_state()["wiring"], "set")
        again.ok("grow_start", name="x")


class BoardCases(Server):
    """The harness's cases over WiFi, with a console that points them here."""

    def test_they_pass(self):
        port = self.server.server_port

        class Console:
            def command(self, text):
                return {"ok": True, "state": "connected", "ip": "127.0.0.1"}

        old, cases.WEB_PORT = cases.WEB_PORT, port
        self.addCleanup(setattr, cases, "WEB_PORT", old)
        for case in (cases.web_page, cases.web_socket, cases.web_csv):
            case(Console())


class Controls(Server):
    """The control page at /sim; each test releases what it took."""

    speed = 60

    def client(self, **kwargs):
        client = super().client(**kwargs)
        client.next_state()
        return client

    def change(self, **changes):
        status, state = post(self.server, changes)
        self.assertEqual(status, 200, state)
        return state

    def until(self, client, wanted):
        deadline = time.monotonic() + 20
        while time.monotonic() < deadline:
            state = client.next_state()
            if wanted(state):
                return state
        self.fail("the app never showed it")

    def test_the_page(self):
        response, page = get(self.server, "/sim")
        self.assertEqual(response.status, 200)
        self.assertIn("Simulated box", page)
        self.assertIn("--card:", page)  # the app's style
        self.assertNotIn("Simulated box", gzip.decompress(fetch(self.server, "/")[1]).decode())
        self.assertIn("sensor_humidity", get(self.server, "/sim/state")[1])

    def test_by_hand_reaches_the_app_and_is_released(self):
        client = self.client()
        state = self.change(humidity=77.4, temperature=23.6)
        self.assertEqual((state["mode"], state["sensor_humidity"], state["sensor_temperature"]),
                         ("hand", 77.0, 23.6))
        sensor = self.until(client, lambda s: s["sensor"]["humidity"] == 77)["sensor"]
        self.assertEqual((sensor["temperature_c"], sensor["fake"]), (23.6, False))
        self.assertNotEqual(state["air_humidity"], 77.0)
        self.assertEqual(self.change(sensor="stuck")["sensor_humidity"], 77.0)
        self.assertEqual(self.change(sensor="high")["range"], "above")
        self.assertEqual(self.change(sensor="auto")["mode"], "auto")
        self.until(client, lambda s: s["sensor"]["humidity"] != 95)

    def test_a_dead_sensor(self):
        client = self.client()
        self.assertEqual(self.change(sensor="dead")["mode"], "dead")
        failed = lambda s: "sensor" in [banner["fault"] for banner in s["banners"]]
        self.until(client, failed)
        self.change(sensor="auto")
        self.until(client, lambda s: s["sensor"]["state"] == "ok" and not failed(s))

    def test_box_time_and_radio(self):
        client = self.client()
        self.assertEqual(self.change(tank="empty")["tank_s"], 0)
        state = self.change(tank="full", room_humidity=20, room_temperature=30)
        self.assertGreater(state["tank_s"], 0.99 * state["tank_full_s"])
        self.assertEqual((state["room_humidity"], state["room_temperature"]), (20, 30))
        self.assertEqual(self.change(speed=10)["speed"], 10)
        self.assertFalse(self.change(wifi="off")["wifi"])
        self.until(client, lambda s: s["net"]["state"] == "offline")
        self.change(wifi="on", speed=60, room_humidity=55, room_temperature=21)
        self.until(client, lambda s: s["net"]["state"] == "connected")

    def test_a_power_cut(self):
        client = self.client()
        client.ok("set", name="target", value=87)
        self.assertLess(self.change(power_cut=600)["uptime_s"], 60)
        with self.assertRaises((ConnectionError, OSError)):
            while True:
                client.receive()
        again = self.client()
        state = self.until(again, lambda s: s["net"]["clock"] != "unknown")
        self.assertEqual((state["grow"]["name"], state["net"]["saved"]), ("Shiitake Happens", 1))
        rows = again.ok("settings")["settings"]
        self.assertEqual([row["value"] for row in rows if row["name"] == "target"], [87])
        outage = [e for e in again.ok("events")["events"] if e["kind"] == "outage"]
        self.assertAlmostEqual(outage[0]["seconds"], 600, delta=60)

    def test_the_apps_restart_restarts_it(self):
        client = self.client()
        client.ok("set", name="target", value=86)
        client.ok("restart", confirm=True)
        with self.assertRaises((ConnectionError, OSError)):
            while True:
                client.receive()
        again = self.client()
        self.assertLess(again.next_state()["uptime_s"], 600)  # speed 60
        rows = again.ok("settings")["settings"]
        self.assertEqual([row["value"] for row in rows if row["name"] == "target"], [86])
        # A restart, not a power cut.
        events = again.ok("events")["events"]
        self.assertEqual([e["reason"] for e in events if e["kind"] == "boot"][0], 3)
        self.assertNotIn("outage", [e["kind"] for e in events[:3]])

    def test_only_this_page_may_change_it(self):
        here = "127.0.0.1:%d" % self.server.server_port
        for origin in ("http://evil.com", "null", "https://" + here, "http://127.0.0.1:1"):
            self.assertEqual(post(self.server, {"tank": "empty"}, Origin=origin)[0], 403, origin)
        self.assertEqual(post(self.server, {"tank": "empty"}, Host="evil.com",
                              Origin="http://evil.com")[0], 403)
        self.assertEqual(get(self.server, "/sim/state", host="evil.com")[0].status, 403)
        self.assertEqual(get(self.server, "/sim", host="evil.com")[0].status, 403)
        self.assertEqual(post(self.server, {"tank": "empty"}, **{"Content-Type": "text/plain"})[0],
                         415)
        for bad in ('{"tank":"gone"}', '{"humidity":101}', '{"humidity":"50"}', '{"speed":0}',
                    '{"nothing":1}', '{"humidity":NaN}', '[1]', 'x',
                    '{"tank":"empty","speed":"1"}'):
            self.assertEqual(post(self.server, bad)[0], 400, bad)
        self.assertEqual(post(self.server, '"%s"' % ("x" * 600))[0], 413)
        state = json.loads(get(self.server, "/sim/state")[1])
        self.assertGreater(state["tank_s"], 0)
        self.assertEqual(state["mode"], "auto")


class Setup(Server):
    scenario = "wifi-setup"
    speed = 5

    def test_the_phone_sets_the_box_up(self):
        client = self.client()
        net = client.next_state()["net"]
        self.assertEqual((net["ap"], net["clock"], net["saved"]), (True, "unknown", 0))
        self.assertEqual(client.ok("history")["tier"], "fine")
        client.ok("time", unix=int(time.time()))
        client.ok("wifi_add", ssid="Home WiFi", password="password-of-home")
        for _ in range(10):
            if client.next_state()["net"]["state"] == "connected":
                break
        self.assertEqual(client.state["net"]["ip"], "192.168.1.50")


if __name__ == "__main__":
    unittest.main()
