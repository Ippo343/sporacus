"""The harness against fake serial ports: python -m unittest discover -s tools/hardware-tests

Needs no board, but g++ on the PATH (as the native tests do) to build the simulated firmware."""

import collections
import json
import os
import shutil
import signal
import subprocess
import tempfile
import unittest

import board as board_module
import run
from board import Board, CaseFailed, HarnessError, choose_port, parse_reply

Port = collections.namedtuple("Port", "device vid pid")
BOARD_PORT = Port("COM7", 0x303A, 0x1001)


IDLE = {"requested": False, "on": False}


OFFS = [command for command, _ in run.OFFS]


def echo(command, ident, mister=IDLE, grow=False):
    """A board with nothing requested, whatever it is told."""
    return [json.dumps({"ok": True, "id": ident, "fans": IDLE, "mister": mister,
                        "sensor_source": "real", "grow": grow, "fans_override_s": None,
                        "mister_override_s": None, "state": "set", "sensor": "dht11",
                        "sensor_pin": 7, "fans_pin": 8, "mister_pin": 9, "relay_on": "low"})]


class Fake:
    """A serial port whose far end is respond(command, id) -> lines. Also the clock."""

    def __init__(self, respond=echo, chunk=256):
        self.respond = respond
        self.chunk = chunk
        self.sent = []
        self.pending = b""
        self.now = 0.0

    def write(self, data):
        for line in data.decode("ascii", "replace").splitlines():
            head, _, command = line.partition(" ")
            if not head.startswith("#"):
                continue
            self.sent.append(command)
            for reply in self.respond(command, int(head[1:])):
                self.pending += reply.encode() + b"\r\n"

    def read(self, size):
        data = self.pending[:min(size, self.chunk)]
        self.pending = self.pending[len(data):]
        if not data:
            self.now += 0.05
        return data

    def close(self):
        pass

    def clock(self):
        return self.now

    def sleep(self, seconds):
        self.now += seconds

    def board(self):
        return Board(lambda: self, clock=self.clock, sleep=self.sleep)


HERE = os.path.dirname(os.path.abspath(__file__))
SIM = None


INCLUDE = os.path.join(HERE, "..", "..", "include")


def build(include):
    """firmware-sim.cpp: the console and OutputGuard as the headers in `include` have them."""
    folder = tempfile.TemporaryDirectory()
    unittest.addModuleCleanup(folder.cleanup)
    program = os.path.join(folder.name, "firmware-sim.exe")
    subprocess.run(["g++", "-std=c++17", "-Wall", "-Wextra", "-Werror", "-static", "-I", include,
                    "-I", os.path.join(HERE, "..", "..", "test", "support"),
                    os.path.join(HERE, "firmware-sim.cpp"), "-o", program], check=True)
    return program


def setUpModule():
    global SIM
    SIM = build(INCLUDE)


class FirmwareBoard(Fake):
    """A serial port with the simulated firmware behind it, on the fake clock."""

    def __init__(self, program=None, unwired=False):
        super().__init__()
        self.process = subprocess.Popen([program or SIM] + ["new"] * unwired, stdin=subprocess.PIPE,
                                        stdout=subprocess.PIPE)

    def step(self, data=b""):
        self.process.stdin.write(b"%d %s\n" % (int(self.now * 1000), data.hex().encode()))
        self.process.stdin.flush()
        for line in iter(self.process.stdout.readline, b""):
            if line.rstrip() == b".":
                return
            self.pending += self.sent_back(line)
        raise AssertionError("the simulated firmware died")

    def sent_back(self, line):
        return line

    def write(self, data):
        self.step(data)

    def read(self, size):
        if not self.pending:
            self.now += 0.05
            self.step()
        data, self.pending = self.pending[:size], self.pending[size:]
        return data

    def sleep(self, seconds):
        for _ in range(int(seconds * 10) + 1):
            self.now += 0.1
            self.step()

    def stop(self):
        self.process.communicate()


class Cases(unittest.TestCase):
    def firmware(self, kind=FirmwareBoard):
        fake = kind()
        self.addCleanup(fake.stop)
        return fake

    def requested(self, fake):
        outputs = fake.board().ok("outputs")
        return [name for name in ("fans", "mister") if outputs[name]["requested"]]

    def results(self, fake):
        return run.run_cases(fake.board(), run.CASES, True, lambda line: None, True)

    def test_every_case_passes_on_the_firmware(self):
        fake = self.firmware()
        results = self.results(fake)
        # The simulator's console has no network; test_web.py runs those against the web server.
        self.assertEqual([r for r in results if r[1] != "PASS" and not r[0].startswith("web-")], [])
        self.assertEqual([r for r in results if r[1] == "FAIL"], [])
        self.assertEqual(self.requested(fake), [])

    def test_a_board_that_breaks_the_fan_minimum_fails(self):
        class NoMinimum(FirmwareBoard):
            def sent_back(self, line):
                return line.replace(b'"reason":"min-switch"', b'"reason":"none"')

        results = self.results(self.firmware(NoMinimum))
        self.assertEqual([r[0] for r in results if r[1] == "FAIL"], ["fans"])

    def failures(self, fake, name):
        cases = [c for c in run.CASES if c[0] == name]
        return [r[0] for r in run.run_cases(fake.board(), cases, True, lambda line: None)
                if r[1] == "FAIL"]

    def broken(self, header, right, wrong):
        """The firmware with one line of a header changed."""
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        include = shutil.copytree(INCLUDE, os.path.join(folder.name, "include"))
        with open(os.path.join(include, header), encoding="utf-8") as f:
            text = f.read()
        self.assertEqual(text.count(right), 1, "%s changed: update '%s' here" % (header, right))
        with open(os.path.join(include, header), "w", encoding="utf-8") as f:
            f.write(text.replace(right, wrong))
        program = build(include)
        return self.firmware(lambda: FirmwareBoard(program))

    def assert_caught(self, case_name, header, right, wrong):
        fake = self.broken(header, right, wrong)
        self.assertEqual(self.failures(fake, case_name), [case_name], wrong)

    def test_a_broken_rest_fails(self):
        self.assert_caught("mister-limits", "output-guard.h",
                           "mMisterResting = true;\n            mMisterSinceMs",
                           "mMisterResting = wanted;\n            mMisterSinceMs")
        self.assert_caught(
            "mister-limits", "output-guard.h", "nowMs - mMisterSinceMs >= mRestMs",
            "nowMs - mMisterSinceMs >= (mRestReason == GuardReason::MaxRun ? 7000 : mRestMs)")

    def test_a_longer_run_limit_fails(self):
        self.assert_caught("mister-limits", "output-guard.h", ">= mRunMs;", ">= mRunMs + 4000;")

    def test_a_missing_or_short_fan_minimum_fails(self):
        self.assert_caught("fans", "output-guard.h", "mFansHeld = true;\n        mFansSinceMs",
                           "mFansHeld = wanted;\n        mFansSinceMs")
        self.assert_caught("fans", "output-guard.h", "nowMs - mFansSinceMs >= mFanSwitchMs",
                           "nowMs - mFansSinceMs >= 600")

    def test_crossed_requests_fail(self):
        right = "{fans.running(), mister.running()}"
        self.assert_caught("fans", "control.h", right,
                           "{fans.running(), mister.running() || fans.running()}")
        self.assert_caught("mister-limits", "control.h", right,
                           "{fans.running() || mister.running(), mister.running()}")

    def test_a_mister_request_that_never_expires_fails(self):
        self.assert_caught("mister-limits", "control.h", "mister.update(nowMs);", "")

    def test_an_injection_that_expires_at_the_wrong_time_fails(self):
        self.assert_caught("injection-expires", "control.h",
                           "mFake.update(nowMs);\n        mCountdown.start(nowMs, durationMs);",
                           "mFake.update(nowMs);\n        mCountdown.start(nowMs, durationMs / 6);")
        self.assert_caught("injection-expires", "control.h",
                           "mFake.fail();\n        mCountdown.start(nowMs, durationMs);",
                           "mFake.fail();\n        mCountdown.start(nowMs, durationMs * 100);")

    def deaf_to_mister_off(self):
        class Deaf(FirmwareBoard):
            def write(self, data):
                super().write(data.replace(b" mister off\n", b" banner\n"))

        return self.firmware(Deaf)

    def test_a_mister_off_that_does_nothing_fails_the_case(self):
        self.assertEqual(self.failures(self.deaf_to_mister_off(), "mister-limits"),
                         ["mister-limits"])

    def test_a_mister_off_that_does_nothing_is_not_taken_for_cleanup(self):
        fake = self.deaf_to_mister_off()
        lines = []
        code = run.main(["--polarity"], ports=lambda: [BOARD_PORT], opener=lambda port: fake,
                        out=lines.append, ask=lambda q: "y", clock=fake.clock, sleep=fake.sleep)
        self.assertEqual(code, 1)
        self.assertIn("mister may be ON", "\n".join(lines))

    def test_a_board_that_does_not_restart_fails(self):
        class NoRestart(FirmwareBoard):
            def write(self, data):
                super().write(data.replace(b" reboot\n", b" banner\n"))

        fake = self.firmware(NoRestart)
        fake.sleep(10)
        with self.assertRaisesRegex(CaseFailed, "not the reboot"):
            fake.board().reboot()

    def polarity(self, answer, fake=None):
        fake = fake or self.firmware()
        code = run.main(["--polarity"], ports=lambda: [BOARD_PORT], opener=lambda port: fake,
                        out=lambda line: None, ask=answer, clock=fake.clock, sleep=fake.sleep)
        self.assertEqual(self.requested(fake), [])
        return code

    def answering_no(self, relay, after):
        fake = self.firmware()

        def answer(question):
            if relay not in question:
                return "y"
            fake.sleep(after)
            return "n"

        return self.polarity(answer, fake)

    def test_polarity_passes(self):
        self.assertEqual(self.polarity(lambda question: "y"), 0)

    def test_a_wrong_wire_is_reported(self):
        self.assertEqual(self.answering_no("fans relay", 30), 1)
        self.assertEqual(self.answering_no("mister relay", 50), 1)

    def test_a_late_answer_is_not_blamed_on_the_wiring(self):
        self.assertEqual(self.answering_no("fans relay", 700), 2)
        self.assertEqual(self.answering_no("mister relay", 90), 2)

    def test_a_board_without_wiring_is_left_alone_with_a_hint(self):
        for argv in (["--polarity"], ["banner"]):
            fake = self.firmware(lambda: FirmwareBoard(unwired=True))
            lines = []
            code = run.main(argv, ports=lambda: [BOARD_PORT], opener=lambda port: fake,
                            out=lines.append, ask=lambda q: "y", clock=fake.clock, sleep=fake.sleep)
            self.assertEqual(code, 2, lines)
            self.assertIn("wiring set dht11", "\n".join(lines))
            self.assertEqual([c for c in fake.sent if " on " in c or c in OFFS], [])

    def test_the_console_sets_the_wiring_of_a_new_box(self):
        fake = self.firmware(lambda: FirmwareBoard(unwired=True))
        board = fake.board()
        board.ok("wiring set dht11 10 11 12 high")
        fake.sleep(1)
        wiring = board.ok("wiring")
        self.assertEqual((wiring["state"], wiring["fans_pin"], wiring["relay_on"]),
                         ("set", 11, "high"))
        asked = []
        run.main(["--polarity"], ports=lambda: [BOARD_PORT], opener=lambda port: fake,
                 out=lambda line: None, ask=lambda q: asked.append(q) or "y", clock=fake.clock,
                 sleep=fake.sleep)
        self.assertIn("GPIO11", "".join(asked))

    def climate(self, fake):
        return fake.board().ok("climate")

    def busy_board(self, kind=FirmwareBoard):
        """A grow on a dry box, and both outputs overridden."""
        fake = self.firmware(kind)
        board = fake.board()
        for command in ("grow on", "override fans on 14400", "override mister off 14400"):
            board.ok(command)
        return fake

    def test_cleanup_and_a_run_leave_the_fast_clock(self):
        fake = self.firmware()
        board = fake.board()
        for leave in (lambda: run.switch_everything_off(board, self.fail),
                      lambda: run.main(["banner"], ports=lambda: [BOARD_PORT],
                                       opener=lambda port: fake, out=lambda line: None,
                                       clock=fake.clock, sleep=fake.sleep)):
            board.ok("inject reading 22 80")
            board.ok("clock fast 600")
            self.assertTrue(board.ok("status")["fast"])
            leave()
            self.assertFalse(board.ok("clock")["fast"])

    def test_the_fast_clock_ends_by_itself(self):
        fake = self.firmware()
        board = fake.board()
        board.ok("inject reading 22 80")
        board.ok("clock fast 2")
        fake.sleep(30 * 60 + 1)
        fake.pending = b""
        self.assertFalse(board.ok("clock")["fast"])

    def test_cleanup_ends_a_grow_and_the_overrides(self):
        fake = self.busy_board()
        lines = []
        self.assertTrue(run.switch_everything_off(fake.board(), lines.append), lines)
        state = self.climate(fake)
        self.assertEqual((state["grow"], state["fans_override_s"], state["mister_override_s"]),
                         (False, None, None))
        self.assertEqual(self.requested(fake), [])

    def test_a_cleanup_that_leaves_the_grow_or_an_override_is_reported(self):
        for command, warning in (("grow off", "grow may be ACTIVE"),
                                 ("override fans auto", "fans override"),
                                 ("override mister auto", "mister override")):
            class Deaf(FirmwareBoard):
                def write(self, data, command=command):
                    super().write(data.replace(b" %s\n" % command.encode(), b" banner\n"))

            lines = []
            self.assertFalse(run.switch_everything_off(self.busy_board(Deaf).board(),
                                                       lines.append))
            self.assertIn(warning, "\n".join(lines))

    def run_main(self, fake, *argv, **extra):
        self.lines = []
        return run.main(list(argv), ports=lambda: [BOARD_PORT], opener=lambda port: fake,
                        out=self.lines.append, clock=fake.clock, sleep=fake.sleep, **extra)

    def test_an_active_grow_is_left_alone_without_force(self):
        uploads = []
        for argv in (["banner"], ["--polarity"], ["banner", "--upload"]):
            fake = self.busy_board()
            code = self.run_main(fake, *argv, uploader=lambda port: uploads.append(port) or 0,
                                 ask=lambda q: "y")
            self.assertEqual(code, 2, argv)
            self.assertIn("--force", "\n".join(self.lines))
            self.assertTrue(self.climate(fake)["grow"], argv)
            self.assertIsNotNone(self.climate(fake)["fans_override_s"], argv)
        self.assertEqual(uploads, [])

    def test_force_ends_the_grow_and_runs(self):
        fake = self.busy_board()
        self.assertEqual(self.run_main(fake, "banner", "--force"), 0, self.lines)
        self.assertFalse(self.climate(fake)["grow"])

    def test_a_run_leaves_changed_settings_and_skips_what_needs_the_defaults(self):
        fake = self.firmware()
        fake.board().ok("set rest 45")
        self.assertEqual(self.run_main(fake, "climate-mists-when-dry",
                                       "settings-and-grow-survive-a-reboot", "--allow-mister"),
                         0, self.lines)
        self.assertIn("needs the default rest", "\n".join(self.lines))
        self.assertEqual(fake.board().ok("settings")["rest"], 45)

    def test_the_climate_case_notices_a_mister_that_never_runs(self):
        self.assert_caught("climate-mists-when-dry", "output-guard.h",
                           "if (wanted && !mMisterResting)", "if (wanted && !mStarted)")

    def test_the_climate_case_notices_a_controller_deaf_to_humidity(self):
        self.assert_caught("climate-mists-when-dry", "climate-controller.h",
                           "below > 0 && (!mSuspected || testDue)",
                           "(!mSuspected || testDue)")

    def test_the_climate_case_notices_a_spread_burst_that_never_ends_or_never_comes(self):
        right = "mSinceRanMs - mSpreadDelayMs < mSpreadMs;"
        for wrong in ("mSinceRanMs - mSpreadDelayMs < UINT32_MAX;",
                      "mSinceRanMs - mSpreadDelayMs < 0 * mSpreadMs;"):
            self.assert_caught("climate-mists-when-dry", "climate-controller.h", right, wrong)

    def test_an_upload_stops_if_the_port_drops_after_a_silent_try(self):
        fake = Fake(lambda command, ident: [])
        opens = []
        uploads = []

        def opener(port):
            opens.append(port)
            if len(opens) > 1:
                raise OSError("gone")
            return fake

        code = run.main(["banner", "--upload"], ports=lambda: [BOARD_PORT], opener=opener,
                        out=lambda line: None, uploader=lambda port: uploads.append(port) or 0,
                        clock=fake.clock, sleep=fake.sleep)
        self.assertEqual((code, uploads), (2, []))

    def test_the_climate_case_notices_a_restart_in_the_middle(self):
        class Restarts(FirmwareBoard):
            done = False

            def sent_back(self, line):
                if not self.done and b'"cmd":"outputs"' in line and b'"on":true' in line:
                    self.done = True
                    self.restart = True
                return line

            def step(self, data=b""):
                super().step(data)
                if getattr(self, "restart", False):
                    self.restart = False
                    super().step(b"reboot\n")

        self.assertEqual(self.failures(self.firmware(Restarts), "climate-mists-when-dry"),
                         ["climate-mists-when-dry"])

    def test_leftover_overrides_are_lifted_before_the_first_check(self):
        for argv, extra in ((["fans"], {}), (["--polarity"], {"ask": lambda q: "y"})):
            fake = self.firmware()
            board = fake.board()
            board.ok("override fans on 14400")
            fake.sleep(3)
            self.assertEqual(self.run_main(fake, *argv, **extra), 0, self.lines)
            self.assertIn("lifting the overrides", "\n".join(self.lines))
            self.assertIsNone(self.climate(fake)["fans_override_s"])

    def test_nothing_to_run_leaves_the_grow_alone(self):
        fake = self.busy_board()
        self.assertEqual(self.run_main(fake, "mister-limits", "--force"), 2)
        self.assertTrue(self.climate(fake)["grow"])

    def test_an_upload_waits_for_a_clear_answer_about_the_grow(self):
        def lost(command, ident):
            return [] if command == "climate" else echo(command, ident)

        def old(command, ident):
            if command == "climate":
                return [json.dumps({"ok": False, "id": ident,
                                    "error": "unknown command, try help"})]
            return echo(command, ident)

        def growing(command, ident):
            return echo(command, ident, grow=True)

        for respond, uploaded in ((lost, False), (growing, False), (old, True),
                                  (lambda command, ident: [], True)):
            uploads = []
            self.run_main(Fake(respond), "banner", "--upload",
                          uploader=lambda port: uploads.append(port) or 1)
            self.assertEqual(bool(uploads), uploaded, self.lines)

    def test_the_climate_case_notices_a_grow_that_never_reaches_the_controller(self):
        self.assert_caught("climate-mists-when-dry", "control.h", "in.growActive = grow;",
                           "in.growActive = false;")

    def test_a_half_line_left_on_the_board_never_runs(self):
        fake = self.firmware()
        fake.write(b"fans on 600")
        self.assertEqual(self.requested(fake), [])


class Cleanup(unittest.TestCase):
    def interrupting(self, *at, answers=True):
        """A fake port where Ctrl+C is pressed as the n-th off (1-based) arrives, for n in at."""
        seen = []

        def respond(command, ident):
            if command in OFFS:
                seen.append(command)
                if len(seen) in at:
                    signal.raise_signal(signal.SIGINT)
            return echo(command, ident) if answers or command == "status" else []

        return Fake(respond)

    def offs(self, fake):
        return [c for c in fake.sent if c in OFFS]

    def test_ctrl_c_is_held_until_every_off_is_sent(self):
        for at in ((1,), (1, 2), (2, 3)):
            fake = self.interrupting(*at)
            with self.assertRaises(KeyboardInterrupt):
                run.switch_everything_off(fake.board(), lambda line: None)
            self.assertEqual(self.offs(fake), OFFS, at)
        self.assertIs(signal.getsignal(signal.SIGINT), signal.default_int_handler)

    def test_unconfirmed_offs_are_sent_twice_and_named_even_through_ctrl_c(self):
        fake = self.interrupting(1, 4, answers=False)
        lines = []
        with self.assertRaises(KeyboardInterrupt):
            run.switch_everything_off(fake.board(), lines.append)
        self.assertEqual(self.offs(fake), OFFS * 2)
        for part in ("fans may be ON", "mister may be ON", "fake sensor reading", "10 min",
                     "2 min", "Unplug the board"):
            self.assertIn(part, lines[0])

    def test_only_what_the_board_still_shows_is_resent_and_named(self):
        running = {"requested": True, "on": True}
        fake = Fake(lambda command, ident: echo(command, ident, mister=running))
        lines = []
        self.assertFalse(run.switch_everything_off(fake.board(), lines.append))
        self.assertEqual(self.offs(fake), OFFS + ["mister off"])
        self.assertIn("mister", lines[0])
        self.assertNotIn("fans", lines[0])

    def main(self, argv, fake, **extra):
        self.lines = []
        return run.main(argv, ports=lambda: [BOARD_PORT], opener=lambda port: fake,
                        out=self.lines.append, clock=fake.clock, sleep=fake.sleep, **extra)

    def test_ctrl_c_in_the_cleanup_after_a_case(self):
        for at in ((1,), (1, 2)):
            fake = self.interrupting(*at)
            self.assertEqual(self.main(["banner"], fake), 130)
            self.assertEqual(self.offs(fake)[-len(OFFS) * 2:], OFFS * 2, at)

    def test_ctrl_c_in_the_cleanup_after_polarity(self):
        # The check's own offs are the first two; the cleanup's start at the third.
        for at in ((3,), (3, 4)):
            fake = self.interrupting(*at)
            answers = iter(["y", "n"])
            self.assertEqual(self.main(["--polarity"], fake, ask=lambda q: next(answers)), 130)
            self.assertEqual(self.offs(fake)[-len(OFFS) * 2:], OFFS * 2, at)

    def test_polarity_fails_if_its_cleanup_does(self):
        dead = []

        def respond(command, ident):
            if dead:
                return []
            running = {"requested": True, "on": True}
            return echo(command, ident, mister=running)

        def ask(question):
            if "mister relay" in question:
                dead.append(True)
            return "y"

        self.assertEqual(self.main(["--polarity"], Fake(respond), ask=ask), 1)
        self.assertIn("WARNING", "\n".join(self.lines))


class Replies(unittest.TestCase):
    def test_log_lines_and_junk_are_not_replies(self):
        for line in ("reading: 21.0 C", "", "{broken", '{"no":"ok"}', ' {"ok":true}'):
            self.assertIsNone(parse_reply(line), line)
        self.assertEqual(parse_reply('{"ok":false,"error":"x"}')["error"], "x")

    def test_the_reply_with_our_id_is_picked_out_of_the_noise(self):
        fake = Fake(lambda command, ident: [
            "sensor: ok", '{"ok":false,"id":%d}' % (ident - 1), '{"ok":true,"id":%d}' % ident],
            chunk=3)
        board = fake.board()
        self.assertTrue(board.ok("status")["ok"])
        self.assertEqual(list(board.log), ["sensor: ok"])

    def test_silence_and_rejection_fail_the_case(self):
        with self.assertRaisesRegex(CaseFailed, "no reply"):
            Fake(lambda c, i: []).board().command("status")
        refusing = Fake(lambda c, i: ['{"ok":false,"id":%d,"error":"why"}' % i])
        with self.assertRaisesRegex(CaseFailed, "why"):
            refusing.board().ok("fans on 1")

    def test_a_board_that_never_ends_a_line_stays_in_bounded_memory(self):
        fake = Fake()
        board = fake.board()
        board.connect()
        fake.pending = b"x" * 100000
        self.assertEqual(board.collect(1), [])
        self.assertLessEqual(len(board._buffer), 8192)

    def test_waiting_for_the_board_reopens_until_it_answers(self):
        fake = Fake()
        failures = [OSError("gone"), OSError("gone")]

        def opener():
            if failures:
                raise failures.pop()
            return fake

        board = Board(opener, clock=fake.clock, sleep=fake.sleep)
        self.assertTrue(board.wait_for_board()["ok"])
        self.assertEqual(failures, [])


class Ports(unittest.TestCase):
    def test_choice(self):
        other = Port("COM1", None, None)
        self.assertEqual(choose_port([other, BOARD_PORT]), "COM7")
        self.assertEqual(choose_port([], "COM3"), "COM3")
        with self.assertRaisesRegex(HarnessError, "no board.*COM1"):
            choose_port([other])
        with self.assertRaisesRegex(HarnessError, "--port"):
            choose_port([BOARD_PORT, Port("COM8", 0x303A, 0x1001)])


def passes(board):
    pass


def fails(board):
    board_module.check(False, "it broke")


def crashes(board):
    raise KeyError("reason")


class Running(unittest.TestCase):
    def test_verdicts_summary_and_cleanup_after_every_case(self):
        fake = Fake()
        lines = []
        results = run.run_cases(fake.board(), [("a", passes, False), ("b", fails, False),
                                               ("c", crashes, False), ("d", passes, True)],
                                False, lines.append)
        self.assertEqual([r[1] for r in results], ["PASS", "FAIL", "FAIL", "SKIP"])
        self.assertEqual([c for c in fake.sent if c in OFFS], OFFS * 3)
        self.assertEqual(run.summarise(results, lines.append), 1)
        self.assertEqual(lines[-1], "1 passed, 2 failed, 1 skipped")
        self.assertEqual(run.summarise([("a", "PASS", ""), ("d", "SKIP", "x")], lines.append), 0)
        self.assertEqual(run.summarise([("d", "SKIP", "x")], lines.append), 2)

    def test_the_mister_needs_its_flag(self):
        results = run.run_cases(Fake().board(), [("d", passes, True)], True, lambda line: None)
        self.assertEqual(results[0][1], "PASS")
        needing = {name for name, _, needs in run.CASES if needs}
        self.assertEqual(needing, {"mister-limits", "climate-mists-when-dry"})

    def test_erasing_needs_its_flag(self):
        cases = [c for c in run.CASES if c[0] == "history-console"]
        fake = Fake()
        results = run.run_cases(fake.board(), cases, True, lambda line: None)
        self.assertEqual(results[0][1], "SKIP")
        self.assertEqual(fake.sent, [])


class Main(unittest.TestCase):
    def main(self, argv, fake=None, ports=(BOARD_PORT,), opener=None, **extra):
        fake = fake or Fake()
        self.lines = []
        self.uploads = []
        return run.main(argv, ports=lambda: list(ports), opener=opener or (lambda port: fake),
                        out=self.lines.append, uploader=lambda port: self.uploads.append(port) or 0,
                        clock=fake.clock, sleep=fake.sleep, **extra)

    def said(self, text):
        self.assertIn(text, "\n".join(self.lines))

    def test_no_board(self):
        self.assertEqual(self.main([], ports=()), 2)
        self.said("no board found")

    def test_busy_port(self):
        def busy(port):
            raise PermissionError("access denied")

        self.assertEqual(self.main([], opener=busy), 2)
        self.said("cannot open COM7")

    def test_silent_board(self):
        self.assertEqual(self.main([], fake=Fake(lambda c, i: [])), 2)
        self.said("is this firmware on the board")

    def test_list_and_unknown_case_need_no_board(self):
        self.assertEqual(self.main(["--list"], ports=()), 0)
        self.said("mister-limits  (--allow-mister)")
        self.assertEqual(self.main(["nope"], ports=()), 2)

    def test_uploads_only_when_asked(self):
        self.main(["banner"])
        self.assertEqual(self.uploads, [])
        self.main(["banner", "--upload"])
        self.assertEqual(self.uploads, ["COM7"])

    def test_polarity_takes_no_cases_and_no_upload(self):
        self.assertEqual(self.main(["--polarity", "fans"]), 2)
        self.assertEqual(self.main(["--polarity", "--upload"]), 2)
        self.assertEqual(self.uploads, [])

    def test_ctrl_c_before_the_grow_is_known_touches_nothing(self):
        def respond(command, ident):
            if command == "climate":
                raise KeyboardInterrupt
            return echo(command, ident)

        fake = Fake(respond)
        self.assertEqual(self.main(["banner"], fake=fake), 130)
        self.assertEqual([c for c in fake.sent if c in OFFS], [])

    def test_interrupting_a_case_switches_everything_off(self):
        def interrupted(board):
            raise KeyboardInterrupt

        fake = Fake()
        with self.assertRaises(KeyboardInterrupt):
            run.run_cases(fake.board(), [("a", interrupted, False)], False, lambda line: None)
        self.assertEqual([c for c in fake.sent if c in OFFS], OFFS)

    def test_a_case_that_cannot_clean_up_does_not_pass(self):
        fake = Fake(lambda command, ident: [])
        results = run.run_cases(fake.board(), [("a", passes, False)], False, lambda line: None)
        self.assertEqual(results[0][1], "FAIL")

    def test_interrupting_polarity_switches_everything_off(self):
        def interrupt(question):
            raise KeyboardInterrupt

        fake = Fake()
        self.assertEqual(self.main(["--polarity"], fake=fake, ask=interrupt), 130)
        self.assertEqual([c for c in fake.sent if c in OFFS][-len(OFFS):],
                         OFFS)

    def test_a_failing_case_gives_exit_code_1(self):
        self.assertEqual(self.main(["banner"]), 1)
        self.said("FAIL  banner")

    def test_polarity_refuses_with_things_plugged_in(self):
        fake = Fake()
        self.assertEqual(self.main(["--polarity"], fake=fake, ask=lambda q: "n"), 2)
        self.assertEqual([c for c in fake.sent if " on " in c], [])

    def test_inverted_polarity_is_reported_and_leaves_everything_off(self):
        fake = Fake()
        answers = iter(["y", "n"])
        self.assertEqual(self.main(["--polarity"], fake=fake, ask=lambda q: next(answers)), 1)
        self.said("wiring set dht11 7 8 9 high")
        self.assertEqual([c for c in fake.sent if c in OFFS][-len(OFFS):],
                         OFFS)


if __name__ == "__main__":
    unittest.main()
