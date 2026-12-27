"""What is run on the board, and the guided relay polarity check."""

import gzip
import http.client

from board import CaseSkipped, check
from webclient import Client, Refused

CASES = []  # (name, function, needs the mister)
ERASES = set()  # names of the cases that wipe the recorded history


def case(function, needs_mister=False):
    CASES.append((function.__name__.replace("_", "-"), function, needs_mister))
    return function


def mister_case(function):
    return case(function, needs_mister=True)


def erasing_case(function):
    ERASES.add(function.__name__.replace("_", "-"))
    return case(function)


def history_ok(board, text):
    """Retries: the history is busy while flash is being written."""
    for attempt in range(20):
        reply = board.command(text)
        if reply["ok"] or "busy" not in reply["error"]:
            break
        board.sleep(0.5)
    check(reply["ok"], "'%s' was rejected: %s" % (text, reply.get("error")))
    return reply


def history_idle(board):
    for _ in range(60):
        if not history_ok(board, "history")["working"]:
            return
        board.sleep(0.5)
    check(False, "the history task never finished")


def history_read(board, log):
    """Every entry of a log, page by page."""
    entries, start = [], ""
    for _ in range(2000):
        page = history_ok(board, "history read %s%s" % (log, start))
        entries += page["entries"]
        if page["end"]:
            return entries
        start = " " + page["next"]
    check(False, "%s never ended" % log)


def made_up(events):
    return [e[6] for e in events if e[3] == 1 and e[4] == "pulse" and e[5] == 0]


@erasing_case
def history_console(board):
    history_idle(board)
    check(not board.command("history clear")["ok"], "cleared without the word")
    board.ok("history clear yes")
    history_idle(board)
    check(made_up(history_read(board, "events")) == [], "events left after clearing")
    board.ok("history fill events 100")
    history_idle(board)
    board.ok("history fill fine 40")
    history_idle(board)
    check(made_up(history_read(board, "events")) == list(range(100)), "not the events filled in")
    fine = history_read(board, "fine")
    check(len(fine) >= 40, "%d fine records after filling 40" % len(fine))
    board.ok("history clear yes")
    history_idle(board)
    check(made_up(history_read(board, "events")) == [], "events left after clearing")
    check(len(history_read(board, "fine")) < 40, "fine records left after clearing")


def outputs_off(board):
    outputs = board.ok("outputs")
    for name in ("fans", "mister"):
        check(not outputs[name]["requested"] and not outputs[name]["on"],
              "%s should be off and not requested: %s" % (name, outputs[name]))


@case
def banner(board):
    board.log.clear()
    board.ok("banner")
    version = board.ok("status")["version"]
    check("Sporacus %s" % version in board.log,
          "no banner line with version %s in %a" % (version, list(board.log)))


@case
def sensor_reads(board):
    board.ok("inject off")
    board.wait_until("sensor", lambda r: r["state"] == "ok", 20, "a good read")
    board.sleep(6)
    reading = board.ok("sensor")
    check(reading["source"] == "real" and reading["state"] == "ok", "not reading: %s" % reading)
    check(reading["age_ms"] < 5000, "no new read in 6 s: %s" % reading)
    check(-40 <= reading["temperature_c"] <= 80 and 0 <= reading["humidity"] <= 100,
          "implausible values: %s" % reading)


@case
def injected_states(board):
    for humidity, expected in ((85, "within"), (95, "above"), (10, "below")):
        board.ok("inject reading 22.5 %d" % humidity)
        reading = board.ok("sensor")
        check((reading["source"], reading["state"], reading["temperature_c"], reading["humidity"],
               reading["range"]) == ("injected", "ok", 22.5, humidity, expected),
              "expected %d %%RH, %s: %s" % (humidity, expected, reading))
    check(board.ok("status")["sensor_source"] == "injected", "status does not mark the fake")
    board.ok("inject fail")
    reading = board.ok("sensor")
    check(reading["source"] == "injected" and reading["state"] == "failed",
          "expected a failed sensor: %s" % reading)
    board.ok("inject off")
    check(board.ok("sensor")["source"] == "real", "inject off did not restore the real sensor")


@case
def injection_expires(board):
    for command in ("inject reading 21 50 3", "inject fail 3"):
        board.ok(command)
        board.sleep(2)
        check(board.ok("sensor")["source"] == "injected", "'%s' was gone after 2 s" % command)
        board.sleep(2)
        check(board.ok("sensor")["source"] == "real", "'%s' is still there after 4 s" % command)


def fans_released(board):
    """Off, and long enough ago for the guard to switch again (2 s after it switched off)."""
    board.ok("fans off")
    board.sleep(4.5)


def left_alone(board, name):
    """Asking for one output must not touch the other."""
    state = board.ok("outputs")[name]
    check(not state["requested"] and not state["on"], "the %s were not asked for: %s" % (name, state))


def fans_held(board, on, when):
    state = board.ok("outputs")["fans"]
    check(state["on"] == on and state["reason"] == "min-switch",
          "no 2 s minimum %s: %s" % (when, state))


@case
def fans(board):
    fans_released(board)
    board.ok("fans on 30")
    check(board.ok("outputs")["fans"]["on"], "fans did not switch on")
    left_alone(board, "mister")
    board.ok("fans off")
    fans_held(board, True, "after switching on")
    board.sleep(1.5)
    fans_held(board, True, "1.5 s after switching on")
    board.wait_until("outputs", lambda r: not r["fans"]["on"], 4, "the fans switching off")
    board.ok("fans on 30")
    fans_held(board, False, "after switching off")
    board.sleep(1)  # up to 1.5 s after the switch, which was seen within 0.5 s
    fans_held(board, False, "1 s after switching off")
    board.wait_until("outputs", lambda r: r["fans"]["on"], 4, "the fans switching on")
    fans_released(board)
    outputs_off(board)
    board.ok("fans on 3")
    check(board.ok("outputs")["fans"]["on"], "fans did not switch on")
    board.sleep(4)
    outputs_off(board)


def wait_uptime(board, ms):
    """Returns the board's uptime, once it is at least ms."""
    last = 0
    while True:
        uptime = board.ok("status")["uptime_ms"]
        # Also what ends the wait on a board that keeps restarting.
        check(uptime >= last, "the board restarted by itself")
        last = uptime
        if uptime >= ms:
            return uptime
        board.sleep(min((ms - uptime) / 1000.0, 1.0))


# What the timed cases count on. Settings survive restarts, and a run leaves the board's alone.
DEFAULTS = {"target": 90, "dry_below": 85, "very_dry_below": 75, "dry_pulse": 20, "settle": 180,
            "spread_delay": 5, "spread": 5, "max_run": 60, "rest": 30, "cooling_temp": 35,
            "fresh_interval": 1800}


def needs_defaults(board, *names):
    settings = board.ok("settings")
    changed = [name for name in names or DEFAULTS if settings.get(name, DEFAULTS[name]) != DEFAULTS[name]]
    if changed:
        raise CaseSkipped("needs the default %s" % ", ".join(changed))


def mister_state(board, on, reason, when):
    state = board.ok("outputs")["mister"]
    check(state["on"] == on and state["reason"] == reason,
          "%s: expected on=%s reason=%s, got %s" % (when, on, reason, state))


@mister_case
def mister_limits(board):
    needs_defaults(board)
    board.reboot()
    board.ok("mister on 100")
    mister_state(board, False, "boot-rest", "just after boot")
    wait_uptime(board, 26000)
    mister_state(board, False, "boot-rest", "near the end of the boot rest")
    board.wait_until("outputs", lambda r: r["mister"]["on"], 10, "the mister after the boot rest")
    started = board.ok("status")["uptime_ms"]  # at most 0.5 s after it switched on
    left_alone(board, "fans")
    wait_uptime(board, started + 57000)
    mister_state(board, True, "none", "within the run limit")
    wait_uptime(board, started + 62000)
    mister_state(board, False, "max-run", "past the run limit")
    board.ok("mister off")
    board.ok("mister on 100")
    mister_state(board, False, "max-run", "asked again during the rest")
    wait_uptime(board, started + 86000)
    mister_state(board, False, "max-run", "near the end of the rest")
    wait_uptime(board, started + 95000)
    mister_state(board, True, "none", "after the rest")

    board.ok("mister off")  # while it runs
    mister_state(board, False, "none", "switched off")
    check(not board.ok("outputs")["mister"]["requested"], "off left the mister requested")
    stopped = board.ok("status")["uptime_ms"]
    board.ok("mister on 40")
    mister_state(board, False, "rest", "asked again after a stop")
    wait_uptime(board, stopped + 26000)
    mister_state(board, False, "rest", "near the end of the rest after a stop")
    wait_uptime(board, stopped + 32000)
    mister_state(board, True, "none", "after the rest")
    wait_uptime(board, stopped + 37000)
    mister_state(board, True, "none", "before the request expires")
    wait_uptime(board, stopped + 44000)
    state = board.ok("outputs")["mister"]
    check(not state["requested"] and not state["on"], "a 40 s request did not expire: %s" % state)

    board.ok("mister on 60")
    board.wait_until("outputs", lambda r: r["mister"]["on"], 35, "the mister after the rest")
    board.reboot()  # in the middle of a run
    outputs_off(board)
    board.ok("mister on 5")
    mister_state(board, False, "boot-rest", "after a reboot during a run")


@mister_case
def climate_mists_when_dry(board):
    needs_defaults(board)
    board.reboot()  # no wait left over from earlier misting
    board.ok("inject reading 22 95")
    board.ok("grow on")
    state = board.ok("climate")
    check(state["mister_reason"] == "fine" and not state["mister"],
          "a humid box should get no pulse: %s" % state)
    board.ok("inject reading 22 80")
    state = board.ok("climate")
    check(state["mister"] and state["mister_reason"] == "pulse" and state["band"] == "dry",
          "a dry box should get a pulse: %s" % state)
    check(board.ok("outputs")["mister"]["requested"], "the pulse never reached the outputs")
    board.wait_until("outputs", lambda r: r["mister"]["on"], 40, "the mister after the boot rest")
    state = board.wait_until("climate", lambda r: not r["mister"], 30, "the end of the pulse")
    check(state["grow"] and state["last"] == "control" and 19 <= state["last_s"] <= 21,
          "the pulse did not run its 20 s: %s" % state)
    board.ok("inject reading 22 95")
    state = board.ok("climate")
    check(state["grow"] and state["band"] == "fine" and not state["mister"],
          "too humid to mist: %s" % state)
    # The spread burst is still to come: see it come and go, then nothing more.
    board.wait_until("outputs", lambda r: r["fans"]["requested"], 10, "the spread burst")
    board.wait_until("outputs", lambda r: not r["fans"]["requested"], 10, "the end of the burst")
    board.sleep(5)
    outputs = board.ok("outputs")
    check(not (outputs["fans"]["requested"] or outputs["mister"]["requested"]),
          "nothing should be requested: %s" % outputs)


def fast_clock(board, factor, humidity):
    needs_defaults(board)
    board.ok("inject reading 22 %d" % humidity)
    board.ok("clock fast %d" % factor)


def run_fast(board, control_s, check_each=lambda state: None):
    """Waits for that much control time, the relays off all along; returns the clock's state."""
    def done(state):
        check(state["fast"], "the fast clock ended: %s" % state)
        check(state["relays"] == {"fans": False, "mister": False}, "a relay is on: %s" % state)
        outputs = board.ok("outputs")
        check(not (outputs["fans"]["relay"] or outputs["mister"]["relay"]),
              "a relay is on: %s" % outputs)
        check_each(state)
        return state["control_s"] >= control_s

    return board.wait_until("clock", done, 900, "%d s of control time" % control_s)


@case
def fast_clock_humid_day(board):
    fast_clock(board, 600, 95)
    state = run_fast(board, 86400)
    check(state["pulses"] == 0 and state["mist_s"] == 0, "a humid box was misted: %s" % state)
    # A minute's run every half hour.
    check(40 <= state["fresh_runs"] <= 49, "not fresh air about every 30 min: %s" % state)
    check(state["fan_s"] >= 60 * (state["fresh_runs"] - 1), "the runs were cut short: %s" % state)
    board.reboot("clock normal")


@case
def fast_clock_dry(board):
    fast_clock(board, 60, 80)

    def waits(state):
        # 20 s of mist and 3 min of waiting.
        check(state["pulses"] <= state["control_s"] // 200 + 1, "pulses too close: %s" % state)

    state = run_fast(board, 700, waits)
    check(3 <= state["pulses"] <= 5, "expected pulses every 200 s or so: %s" % state)
    check(19 * (state["pulses"] - 1) <= state["mist_s"] <= 20 * state["pulses"],
          "pulses not of 20 s: %s" % state)
    board.reboot("clock normal")


@case
def fast_clock_changes_nothing(board):
    before = (board.ok("settings"), board.ok("grow")["grow"])
    fast_clock(board, 60, 80)
    board.ok("override fans on 600")
    board.ok("mister on 60")
    for command in ("set rest 31", "set defaults yes", "grow start x", "inject off",
                    "history clear yes", "wifi portal"):
        check(not board.command(command)["ok"], "'%s' was taken on the fast clock" % command)
    state = run_fast(board, 300)
    check(state["fan_s"] > 0 and state["mist_s"] > 0, "nothing was simulated: %s" % state)
    board.reboot("clock normal")
    after = (board.ok("settings"), board.ok("grow")["grow"])
    for reply in (before[0], after[0]):
        reply.pop("id", None)
    check(after == before, "not as before: %s, was %s" % (after, before))
    check(not board.ok("clock")["fast"], "still on the fast clock")
    check(board.ok("sensor")["source"] == "real", "the fake reading survived")
    outputs_off(board)


MALFORMED = (
    b"nonsense\n",
    b"fans on\r\n",
    b"fans on 601\r",
    b"mister on 121\n",
    b"inject reading 1\n",
    b"x" * 300 + b"\n",
    b"\x00\xff\xfe\n",
)


@case
def alerts_and_light(board):
    board.ok("alerts test off")
    board.ok("alerts test hot 30")
    listed = board.ok("alerts")
    check(any(a["fault"] == "hot" and a["fake"] for a in listed["active"]),
          "the test fault is not listed as fake: %s" % listed)
    check("test start hot" in listed["queued"], "no message marked as a test: %s" % listed)
    check("TEST" in board.ok("alerts hot")["message"], "the message does not say it is a test")
    state = board.ok("light")["state"]
    check(state in ("attention", "fault"), "the light ignores the fault: %s" % state)
    board.ok("alerts test off")
    check(all(a["fault"] != "hot" for a in board.ok("alerts")["active"]), "the test fault stayed")
    check(board.ok("light misting 2")["state"] == "misting", "no preview")
    board.sleep(3)
    check(not board.ok("light")["preview"], "the preview did not end")


@case
def malformed_commands(board):
    for line in MALFORMED:
        replies = board.send_raw(line)
        check(len(replies) == 1 and not replies[0]["ok"],
              "%r should get one rejection, got %s" % (line[:20], replies))
    check(board.send_raw(b"\r\n\n\r") == [], "empty lines got a reply")
    check(board.send_raw(b"stat") == [], "half a line got a reply")
    replies = board.send_raw(b"us\r\n")
    check(len(replies) == 1 and replies[0]["ok"], "the other half did not run: %s" % replies)
    outputs_off(board)
    check(board.ok("sensor")["source"] == "real", "something got injected")


@case
def reboot_recovers(board):
    board.ok("inject reading 21 50")
    status = board.reboot()
    check(status["sensor_source"] == "real", "a fake reading survived the reboot")
    board.wait_until("sensor", lambda r: r["state"] == "ok", 20, "a good read")


@case
def settings_and_grow_survive_a_reboot(board):
    if board.ok("status").get("storage", "ok") != "ok":
        raise CaseSkipped("saved state was lost: setting anything would hide that")
    rest = board.ok("settings")["rest"]
    other = rest + 1 if rest < 600 else rest - 1
    board.ok("set rest %d" % other)
    try:
        board.ok('grow start "sporacus test"')
        grow = board.ok("grow")
        board.reboot()
        after = board.ok("grow")
        check(after["grow"] and (after["name"], after["grow_id"]) == (grow["name"], grow["grow_id"]),
              "the grow did not survive: %s" % after)
        check(board.ok("settings")["rest"] == other, "the setting did not survive")
        board.ok("grow stop")
        board.reboot()
        check(not board.ok("grow")["grow"], "a stopped grow came back")
    finally:
        board.ok("set rest %d" % rest)


@case
def reboot_during_a_run(board):
    fans_released(board)
    board.ok("fans on 600")
    check(board.ok("outputs")["fans"]["on"], "fans did not switch on")
    board.reboot()
    outputs_off(board)


@case
def network_and_clock(board):
    check(board.ok("name")["host"].endswith(".local"), "no .local name")
    check(board.ok("time")["source"] in ("unknown", "phone", "ntp"), "no clock source")
    check(not board.command("timezone Mars/Base")["ok"], "took a made-up zone")
    check(not board.command("wifi add x short")["ok"], "took a short password")
    def saved():
        # Not "failed": every change of the list clears it, and so may a try in between.
        return [(n["ssid"], n["open"]) for n in board.ok("wifi")["saved"]]

    board.command('wifi remove "sporacus test"')  # left by a run that was cut off
    before = saved()
    # A full list would drop the oldest real network.
    if len(before) < 5:
        try:
            board.ok('wifi add "sporacus test" not-a-real-secret')
            check(("sporacus test", False) in saved(), "not saved")
        finally:
            board.command('wifi remove "sporacus test"')
        check(saved() == before, "the saved networks changed")
    board.ok("wifi scan")
    board.wait_until("wifi scan results", lambda r: r["found"] is not None, 120, "a scan")
    board.ok("wifi loss 60")
    board.wait_until("wifi", lambda r: r["state"] != "connected", 5, "the simulated loss")
    board.ok("wifi loss off")


@case
def wiring_guards(board):
    wiring = board.ok("wiring")
    check(wiring["state"] == "set", "the wiring is %s" % wiring["state"])
    check(not board.command("wiring set dht11 0 5 6 low")["ok"], "took a strapping pin")
    check(not board.command("wiring set dht11 4 4 6 low")["ok"], "took a pin twice")
    after = board.ok("wiring")
    check(all(after[key] == wiring[key] for key in ("sensor_pin", "fans_pin", "mister_pin")),
          "the wiring changed")


def wiring_command(wiring, relay_on):
    return "wiring set %s %d %d %d %s" % (wiring["sensor"], wiring["sensor_pin"],
                                          wiring["fans_pin"], wiring["mister_pin"], relay_on)


def polarity(board, ask, out):
    """Guided check of the wiring's relay signal. Returns an exit code; the caller switches all
    off."""

    def yes(question):
        return ask(question + " [y/N] ").strip().lower().startswith("y")

    out("If the polarity is wrong, \"off\" switches a relay ON, so nothing may be plugged in.")
    if not yes("Are the mister AND the fans unplugged from their relays?"):
        out("Unplug them and run this again.")
        return 2
    needs_defaults(board, "max_run", "rest")  # the waits below count on them
    wiring = board.ok("wiring")
    board.ok("mister off")
    fans_released(board)
    if not yes("Both are requested off. Are BOTH relays released (relay LEDs dark)?"):
        other = "high" if wiring["relay_on"] == "low" else "low"
        out("If both are energised, your relays switch on with a %s signal: send '%s' on the "
            "serial console (the board restarts) and run this again. If only one is, check its "
            "wiring." % (other.upper(), wiring_command(wiring, other)))
        return 1

    def switched(name):
        """True, or the exit code to stop with."""
        if yes("Did the %s relay (GPIO%d), and only it, switch on?"
               % (name, wiring["%s_pin" % name])):
            return True
        if not board.ok("outputs")[name]["on"]:
            out("It had already switched off by itself. Run this again.")
            return 2
        out("Check which pin the %s relay is wired to." % name)
        return 1

    board.ok("fans on 600")
    answer = switched("fans")
    if answer is not True:
        return answer
    board.ok("fans off")
    out("Waiting for the mister's rest to end (up to 30 s)...")
    board.ok("mister on 90")  # up to 30 s of rest, then a full 60 s run
    board.wait_until("outputs", lambda r: r["mister"]["on"], 45, "the mister switching on")
    answer = switched("mister")
    if answer is not True:
        return answer
    out("The relay polarity and wiring are right.")
    return 0


WEB_PORT = 80


def web_address(board):
    """The board's address on the network this computer shares with it."""
    reply = board.command("wifi")
    if not reply["ok"] or reply.get("state") != "connected":
        raise CaseSkipped("the board is not on a network")
    return reply["ip"]


def web_get(address, path, headers=()):
    connection = http.client.HTTPConnection(address, WEB_PORT, timeout=10)
    connection.request("GET", path, headers=dict(headers))
    response = connection.getresponse()
    body = response.read()
    connection.close()
    return response, body


@case
def web_page(board):
    address = web_address(board)
    response, body = web_get(address, "/")
    check(response.status == 200 and b"Sporacus" in gzip_or_plain(response, body), "no page")
    tag = response.getheader("ETag")
    if tag:
        check(web_get(address, "/", [("If-None-Match", tag)])[0].status == 304, "not cached")
    check(web_get(address, "/", [("Host", "example.com")])[0].status == 403,
          "another site's name was accepted")
    check(web_get(address, "/nothing")[0].status == 404, "a page that is not there")


def gzip_or_plain(response, body):
    return gzip.decompress(body) if response.getheader("Content-Encoding") == "gzip" else body


@case
def web_socket(board):
    address = web_address(board)
    try:
        client = Client(address, WEB_PORT, origin="http://example.com")
    except Refused:
        pass
    else:
        client.close()
        check(False, "another site's page was let in")
    client = Client(address, WEB_PORT)
    try:
        check(client.next_state()["version"], "no state")
        for command in ("settings", "rules", "wifi", "history", "events"):
            answer = client.call(command)
            check(answer["ok"], "%s: %s" % (command, answer.get("error")))
        # Too long: an error or a closed socket, and the box carries on.
        client.send_raw(b" " * 2000)
        try:
            check(not client.reply(None)["ok"], "an overlong message was taken")
        except ConnectionError:
            pass
    finally:
        client.close()
    client = Client(address, WEB_PORT)
    try:
        check(client.call("rules")["ok"], "no answer after an overlong message")
    finally:
        client.close()


@case
def web_csv(board):
    address = web_address(board)
    response, body = web_get(address, "/csv/fine")
    check(response.status == 200 and b"incomplete" not in body[-60:], "the long download failed")
    response, body = web_get(address, "/csv/events")
    check(response.status == 200 and body.startswith(b'"time_utc"'), "no CSV: %d" % response.status)
