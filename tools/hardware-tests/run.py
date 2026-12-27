"""Runs test cases on a real board over USB serial. See docs/console.md."""

import argparse
import contextlib
import os
import signal
import subprocess
import sys

from board import Board, CaseFailed, CaseSkipped, HarnessError, choose_port
from cases import CASES, ERASES, polarity

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
PYSERIAL_HINT = ("pyserial is missing: run this with PlatformIO's Python, "
                 "%USERPROFILE%\\.platformio\\penv\\Scripts\\python.exe")


def list_ports():
    try:
        from serial.tools import list_ports as tools
    except ImportError:
        raise HarnessError(PYSERIAL_HINT)
    return tools.comports()


def open_serial(port):
    try:
        import serial
    except ImportError:
        raise HarnessError(PYSERIAL_HINT)
    link = serial.Serial()
    link.port = port
    link.baudrate = 115200
    link.timeout = 0.05
    link.write_timeout = 2
    # Set before opening: these lines can reset the chip.
    link.dtr = False
    link.rts = False
    link.open()
    return link


def upload(port):
    return subprocess.call([sys.executable, "-m", "platformio", "run", "-e", "esp32_s3_zero",
                            "-t", "upload", "--upload-port", port], cwd=REPO)


# The offs that undo everything a run can ask for, and what an unconfirmed one may leave behind.
OFFS = (
    ("fans off", "the fans may be ON (a console request expires within 10 min)"),
    ("mister off", "the mister may be ON (a console request expires within 2 min)"),
    ("inject off", "a fake sensor reading may be active (expires within 10 min)"),
    ("grow off", "a grow may be ACTIVE (it survives restarts: send grow stop)"),
    ("override fans auto", "a fans override may be active (expires within 4 h)"),
    ("override mister auto", "a mister override may be active (expires within 4 h)"),
)


@contextlib.contextmanager
def held_interrupts():
    """Ctrl+C, however often, is only raised once the block is done."""
    hits = []
    previous = signal.signal(signal.SIGINT, lambda *_: hits.append(True))
    try:
        yield
    finally:
        signal.signal(signal.SIGINT, previous)
    if hits:
        raise KeyboardInterrupt


def undone(board):
    """The offs whose effect the board shows: an "ok" alone is not proof."""
    outputs = board.ok("outputs")
    shown = []
    if not outputs["fans"]["requested"]:  # still on for up to 2 s, the guard's minimum
        shown.append("fans off")
    if not (outputs["mister"]["requested"] or outputs["mister"]["on"]):
        shown.append("mister off")
    if board.ok("status")["sensor_source"] == "real":
        shown.append("inject off")
    climate = board.ok("climate")
    if not climate["grow"]:
        shown.append("grow off")
    for name in ("fans", "mister"):
        if climate["%s_override_s" % name] is None:
            shown.append("override %s auto" % name)
    return shown


def leave_fast_clock(board):
    """The fast clock refuses some of the offs; leaving it restarts the board."""
    if board.ok("status").get("fast"):
        board.reboot("clock normal")


def switch_everything_off(board, out):
    """Sends every off and reads the state back, then once more for what is still set.
    False if anything may still be."""
    with held_interrupts():
        left = dict(OFFS)
        for attempt in range(2):
            if attempt:
                board.sleep(1)  # a port that just dropped needs a moment to come back
            try:
                leave_fast_clock(board)
            except (OSError, CaseFailed):
                board.close()
            for text in left:
                try:
                    board.ok(text)
                except (OSError, CaseFailed):
                    board.close()  # the next command reopens it
            try:
                for text in undone(board):
                    left.pop(text, None)
            except (OSError, CaseFailed, KeyError):
                board.close()
            if not left:
                break
        if left:
            out("WARNING: the board did not confirm: %s. Unplug the board to be sure."
                % "; ".join(left.values()))
    return not left


GROWING = ("a grow is active on the board and a run would end it: nothing was touched. "
           "Use --force to end it and run anyway")


UNWIRED = ("the board's wiring is %s, so it drives no pin: nothing was touched. With fans and mister "
           "unplugged, send 'wiring set dht11 <sensor pin> <fans pin> <mister pin> high|low' on the "
           "serial console ('wiring' lists the pins), then run --polarity to check the signal")


def growing_before_upload(board):
    """False only if the board shows there is no grow to lose: it has no climate firmware, or the
    port opens and nothing answers. Anything less certain stops the run."""
    opened = 0
    answered = False
    error = "no reply"
    for attempt in range(3):
        if attempt:
            board.sleep(1)
        try:
            board.connect()
            opened += 1
            board.ok("status")
            answered = True
            reply = board.command("climate")
            if reply["ok"]:
                grow = reply["grow"]
                board.close()
                return grow
            error = reply.get("error", "")
            if error.startswith("unknown command"):
                board.close()
                return False
        except (OSError, CaseFailed, KeyError) as failure:
            error = failure
        board.close()
    if opened == 3 and not answered:
        return False
    raise HarnessError("cannot tell whether a grow is active (%s): nothing was uploaded. "
                       "Use --force to upload anyway" % error)


def overridden(climate):
    return any(climate["%s_override_s" % name] is not None for name in ("fans", "mister"))


def run_cases(board, cases, allow_mister, out, allow_erase=False):
    """Returns (name, "PASS" | "FAIL" | "SKIP", detail) for each case."""
    results = []
    for name, function, needs_mister in cases:
        if needs_mister and not allow_mister:
            results.append((name, "SKIP", "needs --allow-mister (water in the tank)"))
            continue
        if name in ERASES and not allow_erase:
            results.append((name, "SKIP", "needs --allow-erase (wipes the history)"))
            continue
        out("running %s" % name)
        verdict, detail, clean = "PASS", "", True
        try:
            function(board)
        except CaseSkipped as skipped:
            verdict, detail = "SKIP", str(skipped)
        except Exception as error:  # a bug in a case must not end the run with outputs on
            verdict, detail = "FAIL", "%s: %s" % (type(error).__name__, error)
            if isinstance(error, OSError):
                board.close()
        finally:
            clean = switch_everything_off(board, out)
        if not clean and verdict == "PASS":
            verdict, detail = "FAIL", "could not switch everything off afterwards"
        results.append((name, verdict, detail))
    return results


def summarise(results, out):
    out("")
    for name, verdict, detail in results:
        out("%s  %s%s" % (verdict, name, "  (%s)" % detail if detail else ""))
    count = {v: sum(1 for r in results if r[1] == v) for v in ("PASS", "FAIL", "SKIP")}
    out("%d passed, %d failed, %d skipped" % (count["PASS"], count["FAIL"], count["SKIP"]))
    if count["FAIL"]:
        return 1
    return 0 if count["PASS"] else 2  # nothing ran


def main(argv, ports=list_ports, opener=open_serial, out=print, ask=input, uploader=upload,
         **board_options):
    """Exit code: 0 all passed, 1 something failed, 2 could not run, 130 interrupted."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("cases", nargs="*", help="cases to run (default: all)")
    parser.add_argument("--port", help="serial port, if not the only board")
    parser.add_argument("--list", action="store_true", help="list the cases and stop")
    parser.add_argument("--allow-mister", action="store_true",
                        help="run cases that switch the mister on: it must not run dry")
    parser.add_argument("--allow-erase", action="store_true",
                        help="run cases that wipe the recorded history")
    parser.add_argument("--upload", action="store_true", help="flash the firmware first")
    parser.add_argument("--force", action="store_true", help="run even if it ends an active grow")
    parser.add_argument("--polarity", action="store_true", help="guided relay polarity check")
    args = parser.parse_args(argv)

    if args.list:
        for name, _, needs_mister in CASES:
            out(name + ("  (--allow-mister)" if needs_mister else "")
                + ("  (--allow-erase)" if name in ERASES else ""))
        return 0
    unknown = set(args.cases) - {name for name, _, _ in CASES}
    if unknown:
        out("unknown case: %s (see --list)" % ", ".join(sorted(unknown)))
        return 2
    if args.polarity and (args.cases or args.upload):
        # An upload boots the firmware before the question about what is plugged in.
        out("--polarity takes no case names and no --upload")
        return 2

    board = None
    ours = False  # nothing is switched off, which would end a grow, before this
    try:
        port = choose_port([] if args.port else ports(), args.port)
        board = Board(lambda: opener(port), **board_options)
        if args.upload:
            if not args.force and growing_before_upload(board):
                raise HarnessError(GROWING)
            if uploader(port) != 0:
                raise HarnessError("upload failed")
        try:
            if args.upload:
                board.wait_for_board()
            else:
                board.connect()
                board.ok("status")
            climate = board.ok("climate")
        except OSError as error:
            raise HarnessError("cannot open %s: %s\nIs a serial monitor using it?" % (port, error))
        except CaseFailed as error:
            raise HarnessError("%s on %s: is this firmware on the board?" % (error, port))
        out("board on %s" % port)
        state = board.ok("wiring")["state"]
        if state != "set":
            raise HarnessError(UNWIRED % state)
        chosen = [c for c in CASES if not args.cases or c[0] in args.cases]
        if not args.polarity and all(c[2] and not args.allow_mister for c in chosen):
            return summarise(run_cases(board, chosen, False, out), out)  # nothing to run
        if climate["grow"] and not args.force:
            raise HarnessError(GROWING)
        ours = True
        leave_fast_clock(board)  # no case may start on it
        # A leftover grow or override would hold the outputs through the first check.
        if climate["grow"] or overridden(climate):
            out("ending the active grow (--force)" if climate["grow"]
                else "lifting the overrides set on the board")
            if not switch_everything_off(board, out):
                return 1

        if args.polarity:
            clean = False
            try:
                code = polarity(board, ask, out)
            finally:
                clean = switch_everything_off(board, out)
            return code if clean else 1
        return summarise(run_cases(board, chosen, args.allow_mister, out, args.allow_erase), out)
    except KeyboardInterrupt:
        out("interrupted")
        if ours:
            # Again, in case the interrupt landed before a cleanup had started.
            with contextlib.suppress(KeyboardInterrupt):
                switch_everything_off(board, out)
        return 130
    except (HarnessError, CaseSkipped) as error:
        out(str(error))
        return 2
    except (OSError, CaseFailed, EOFError) as error:
        out("stopped: %s" % error)
        return 1
    finally:
        if board:
            board.close()


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
