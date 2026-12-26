"""A small WebSocket client for docs/web-api.md: enough for the tests, standard library only."""

import base64
import json
import os
import socket
import struct
import time


class Refused(Exception):
    pass


class Client:
    def __init__(self, host, port=80, origin=None, host_header=None, timeout=10):
        self.socket = socket.create_connection((host, port), timeout=timeout)
        self.timeout = timeout
        name = host_header or (host if port == 80 else "%s:%d" % (host, port))
        lines = ["GET /ws HTTP/1.1", "Host: " + name, "Upgrade: websocket",
                 "Connection: Upgrade", "Sec-WebSocket-Version: 13",
                 "Sec-WebSocket-Key: " + base64.b64encode(os.urandom(16)).decode()]
        if origin is not None:
            lines.append("Origin: " + origin)
        self.socket.sendall(("\r\n".join(lines) + "\r\n\r\n").encode())
        self.buffer = b""
        self.ident = 0
        self.state = None
        self.seen = []  # every message, as text
        while b"\r\n\r\n" not in self.buffer:
            self.fill()
        head, self.buffer = self.buffer.split(b"\r\n\r\n", 1)
        if b" 101 " not in head.split(b"\r\n")[0]:
            self.close()
            raise Refused(head.split(b"\r\n")[0].decode())

    def close(self):
        self.socket.close()

    def fill(self):
        data = self.socket.recv(8192)
        if not data:
            raise ConnectionError("closed")
        self.buffer += data

    def read(self, count):
        while len(self.buffer) < count:
            self.fill()
        data, self.buffer = self.buffer[:count], self.buffer[count:]
        return data

    def send_raw(self, payload, opcode=1):
        mask = os.urandom(4)
        head = bytes([0x80 | opcode])
        if len(payload) < 126:
            head += bytes([0x80 | len(payload)])
        else:
            head += bytes([0x80 | 126]) + struct.pack(">H", len(payload))
        self.socket.sendall(head + mask + bytes(b ^ mask[i % 4] for i, b in enumerate(payload)))

    def receive(self):
        while True:
            first, second = self.read(2)
            length = second & 0x7F
            if length == 126:
                length = struct.unpack(">H", self.read(2))[0]
            elif length == 127:
                length = struct.unpack(">Q", self.read(8))[0]
            payload = self.read(length)
            if first & 0x0F == 8:
                raise ConnectionError("closed")
            if first & 0x0F == 9:
                self.send_raw(payload, 10)
            elif first & 0x0F == 1:
                text = payload.decode("utf-8")
                self.seen.append(text)
                message = json.loads(text)
                if message["type"] == "state":
                    self.state = message
                return message

    def reply(self, ident):
        """The reply to request `ident`; states on the way are kept in `state`."""
        end = time.monotonic() + self.timeout
        while time.monotonic() < end:
            message = self.receive()
            if message["type"] == "reply" and message.get("id") == ident:
                return message
        raise TimeoutError("no reply")

    def next_state(self):
        while True:
            message = self.receive()
            if message["type"] == "state":
                return message

    def call(self, cmd, **fields):
        self.ident += 1
        self.send_raw(json.dumps(dict(fields, id=self.ident, cmd=cmd),
                                 ensure_ascii=False).encode("utf-8"))
        return self.reply(self.ident)

    def ok(self, cmd, **fields):
        answer = self.call(cmd, **fields)
        if not answer["ok"]:
            raise AssertionError("%s: %s" % (cmd, answer.get("error")))
        return answer
