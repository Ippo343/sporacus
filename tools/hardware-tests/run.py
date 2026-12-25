"""Runs test cases on a real board over USB serial. See docs/console.md."""

import argparse
import contextlib
import os
import signal
import subprocess
import sys

from board import Board, CaseFailed, HarnessError, choose_port
from cases import CASES, polarity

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
    ("fans off", "the fans may be ON (expires within 10 min)"),
    ("mister off", "the mister may be ON (expires within 2 min)"),
    ("inject off", "a fake sensor reading may be active (expires within 10 min)"),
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
    return shown


def switch_everything_off(board, out):
    """Sends every off and reads the state back, then once more for what is still set.
    False if anything may still be."""
    with held_interrupts():
        left = dict(OFFS)
        for attempt in range(2):
            if attempt:
                board.sleep(1)  # a port that just dropped needs a moment to come back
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


def run_cases(board, cases, allow_mister, out):
    """Returns (name, "PASS" | "FAIL" | "SKIP", detail) for each case."""
    results = []
    for name, function, needs_mister in cases:
        if needs_mister and not allow_mister:
            results.append((name, "SKIP", "needs --allow-mister (water in the tank)"))
            continue
        out("running %s" % name)
        verdict, detail, clean = "PASS", "", True
        try:
            function(board)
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
    parser.add_argument("--upload", action="store_true", help="flash the firmware first")
    parser.add_argument("--polarity", action="store_true", help="guided relay polarity check")
    args = parser.parse_args(argv)

    if args.list:
        for name, _, needs_mister in CASES:
            out(name + ("  (--allow-mister)" if needs_mister else ""))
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
    try:
        port = choose_port([] if args.port else ports(), args.port)
        if args.upload and uploader(port) != 0:
            raise HarnessError("upload failed")
        board = Board(lambda: opener(port), **board_options)
        try:
            if args.upload:
                board.wait_for_board()
            else:
                board.connect()
                board.ok("status")
        except OSError as error:
            raise HarnessError("cannot open %s: %s\nIs a serial monitor using it?" % (port, error))
        except CaseFailed as error:
            raise HarnessError("%s on %s: is this firmware on the board?" % (error, port))
        out("board on %s" % port)

        if args.polarity:
            clean = False
            try:
                code = polarity(board, ask, out)
            finally:
                clean = switch_everything_off(board, out)
            return code if clean else 1
        chosen = [c for c in CASES if not args.cases or c[0] in args.cases]
        return summarise(run_cases(board, chosen, args.allow_mister, out), out)
    except KeyboardInterrupt:
        out("interrupted")
        if board:
            # Again, in case the interrupt landed before a cleanup had started.
            with contextlib.suppress(KeyboardInterrupt):
                switch_everything_off(board, out)
        return 130
    except HarnessError as error:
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
