"""The serial link to a board: finding its port, sending commands, reading replies."""

import collections
import json
import random
import time

ESPRESSIF_USB_SERIAL_JTAG = (0x303A, 0x1001)


class HarnessError(Exception):
    """The run can't start: no board, port busy, and the like."""


class CaseFailed(Exception):
    pass


class CaseSkipped(Exception):
    pass


def check(condition, message):
    if not condition:
        raise CaseFailed(message)


def choose_port(ports, requested=None):
    """ports: objects with .device, .vid and .pid, as pyserial's list_ports returns them."""
    if requested:
        return requested
    found = [p.device for p in ports if (p.vid, p.pid) == ESPRESSIF_USB_SERIAL_JTAG]
    if len(found) == 1:
        return found[0]
    if found:
        raise HarnessError("several boards (%s): pick one with --port" % ", ".join(found))
    others = ", ".join(p.device for p in ports) or "none"
    raise HarnessError("no board found (other ports: %s). Plug it in, or name it with --port" % others)


def parse_reply(line):
    """The reply in this line, or None: log lines never start with '{'."""
    if not line.startswith("{"):
        return None
    try:
        reply = json.loads(line)
    except ValueError:
        return None
    return reply if isinstance(reply, dict) and "ok" in reply else None


class Board:
    """opener() returns an object with read(n) (with a timeout), write(bytes) and close()."""

    def __init__(self, opener, clock=time.monotonic, sleep=time.sleep):
        self._opener = opener
        self._transport = None
        self._buffer = b""
        # Random, so a reply left over from an earlier run is not taken for ours.
        self._next_id = random.randrange(1, 100000000)
        self.clock = clock
        self.sleep = sleep
        self.log = collections.deque(maxlen=200)

    def connect(self):
        self.close()
        self._transport = self._opener()
        # Ends any half line the board still holds, as junk: a cut command must not run.
        self._transport.write(b"\x01\n")
        self.collect(0.5)

    def close(self):
        transport, self._transport = self._transport, None
        self._buffer = b""
        if transport:
            try:
                transport.close()
            except OSError:
                pass

    def _lines(self, seconds):
        deadline = self.clock() + seconds
        while True:
            line, newline, rest = self._buffer.partition(b"\n")
            if newline:
                self._buffer = rest
                yield line.decode("utf-8", "replace").rstrip("\r")
            elif self.clock() >= deadline:
                return
            else:
                self._buffer = (self._buffer + self._transport.read(256))[-8192:]

    def collect(self, seconds):
        """Every reply that arrives in the next `seconds`."""
        replies = []
        for line in self._lines(seconds):
            reply = parse_reply(line)
            if reply is None:
                self.log.append(line)
            else:
                replies.append(reply)
        return replies

    def send_raw(self, data, seconds=0.5):
        if not self._transport:
            self.connect()
        self._transport.write(data)
        return self.collect(seconds)

    def command(self, text, timeout=2.0):
        if not self._transport:
            self.connect()
        self._next_id += 1
        self._transport.write(("#%d %s\n" % (self._next_id, text)).encode("ascii"))
        for line in self._lines(timeout):
            reply = parse_reply(line)
            if reply is None:
                self.log.append(line)
            elif reply.get("id") == self._next_id:
                return reply
        raise CaseFailed("no reply to '%s'" % text)

    def ok(self, text):
        reply = self.command(text)
        check(reply["ok"], "'%s' was rejected: %s" % (text, reply.get("error")))
        return reply

    def wait_until(self, text, predicate, seconds, what):
        deadline = self.clock() + seconds
        while True:
            reply = self.ok(text)
            if predicate(reply):
                return reply
            check(self.clock() < deadline, "%s not seen within %g s: %s" % (what, seconds, reply))
            self.sleep(0.5)

    def wait_for_board(self, seconds=20):
        """(Re)opens the port until the board answers, and returns its status."""
        deadline = self.clock() + seconds
        while True:
            try:
                self.connect()
                return self.ok("status")
            except (OSError, CaseFailed) as error:
                self.close()
                if self.clock() >= deadline:
                    raise CaseFailed("the board did not come back: %s" % error)
                self.sleep(0.5)

    def reboot(self, command="reboot"):
        asked = self.clock()
        self.ok(command)
        self.close()
        self.sleep(2)
        status = self.wait_for_board()
        # A board that did not restart has been up longer than we have been waiting.
        check(status["reset_reason"] == "software"
              and status["uptime_ms"] <= (self.clock() - asked) * 1000 + 1,
              "that was not the reboot asked for: %s" % status)
        return status
