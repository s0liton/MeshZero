# SPDX-License-Identifier: GPL-3.0-only
"""What the end-to-end tests of meshzerod share: playing the app's part as a
client of the service, and counting what failed."""
import asyncio
import os
import struct

from meshtastic.protobuf import mesh_pb2, portnums_pb2

failures = 0


def check(cond, what):
    global failures
    print(("ok: " if cond else "FAIL: ") + what, flush=True)
    if not cond:
        failures += 1


def frame(data):
    return b"\x94\xc3" + struct.pack(">H", len(data)) + data


class Frames:
    """Cuts a stream into the messages it carries."""

    def __init__(self):
        self.buffer = b""

    def feed(self, data):
        self.buffer += data
        out = []
        while True:
            start = self.buffer.find(b"\x94\xc3")
            if start < 0:
                self.buffer = self.buffer[-1:]
                return out
            self.buffer = self.buffer[start:]
            if len(self.buffer) < 4:
                return out
            length = struct.unpack(">H", self.buffer[2:4])[0]
            if len(self.buffer) < 4 + length:
                return out
            out.append(self.buffer[4:4 + length])
            self.buffer = self.buffer[4 + length:]


# ---------------------------------------------------------------------- app

class App:
    """A client of the service on this device, as the app is."""

    def __init__(self, port):
        self.port = port
        self.writer = None
        self.control = {}   # what the service last said, by setting
        self.found = []     # the radios it listed
        self.messages = []  # everything else it sent
        self.drops = 0

    async def connect(self):
        reader, self.writer = await asyncio.open_connection("127.0.0.1", self.port)
        asyncio.ensure_future(self.pump(reader, self.writer))
        self.ask("net?")

    async def pump(self, reader, writer):
        frames = Frames()
        while True:
            try:
                data = await reader.read(4096)
            except OSError:
                data = b""
            if not data:
                if self.writer is writer:
                    self.writer = None
                    self.drops += 1
                return
            for payload in frames.feed(data):
                msg = mesh_pb2.FromRadio()
                msg.ParseFromString(payload)
                p = msg.packet
                if (msg.WhichOneof("payload_variant") == "packet" and getattr(p, "from") == 0
                        and p.decoded.portnum == portnums_pb2.PRIVATE_APP and p.decoded.payload.startswith(b"mz:")):
                    key, _, value = p.decoded.payload[3:].decode().partition("=")
                    if key == "extdevs":
                        self.found = []
                    elif key == "extdev":
                        self.found.append(value.split("|", 3))
                    self.control[key] = value
                else:
                    self.messages.append(msg)

    def send(self, msg):
        self.writer.write(frame(msg.SerializeToString()))

    def ask(self, request):
        msg = mesh_pb2.ToRadio()
        msg.packet.to = 0
        msg.packet.decoded.portnum = portnums_pb2.PRIVATE_APP
        msg.packet.decoded.payload = b"mz:" + request.encode()
        self.send(msg)

    async def until(self, cond, timeout=15.0):
        """Waits for cond, connecting again whenever the service dropped us."""
        deadline = asyncio.get_event_loop().time() + timeout
        while asyncio.get_event_loop().time() < deadline:
            if self.writer is None:
                try:
                    await self.connect()
                except OSError:
                    pass
            if cond():
                return True
            await asyncio.sleep(0.1)
        return cond()

    async def do(self, requests, cond, timeout=20.0):
        """Asks until cond holds. With no radio up the service drops its clients
        about once a second, and what was asked just then is lost; every
        request here can be made twice without harm."""
        deadline = asyncio.get_event_loop().time() + timeout
        while asyncio.get_event_loop().time() < deadline:
            await self.until(lambda: self.writer is not None, 5.0)
            for request in requests:
                if self.writer is not None:
                    self.ask(request)
            if await self.until(cond, 2.0):
                return True
        return cond()

    async def config(self, nonce):
        self.messages = []
        self.send(mesh_pb2.ToRadio(want_config_id=nonce))
        await self.until(lambda: any(m.config_complete_id == nonce for m in self.messages), 20.0)
        return [m.WhichOneof("payload_variant") for m in self.messages]


def note(state):
    """What the service last noted for the app about the radio."""
    try:
        return open(os.path.join(state, "radio-status")).read().strip()
    except OSError:
        return ""


def text_of(path):
    try:
        return open(path, errors="replace").read()
    except OSError:
        return ""


async def said(app, nonce, text):
    """Asks for the radio's configuration, sends a message on the first
    channel and waits for its acknowledgement. The radio's node number."""
    await app.until(lambda: app.writer is not None)
    await app.config(nonce)
    nums = [m.my_info.my_node_num for m in app.messages if m.WhichOneof("payload_variant") == "my_info"]
    app.messages = []
    packet = mesh_pb2.ToRadio()
    packet.packet.to = 0xFFFFFFFF
    packet.packet.want_ack = True
    packet.packet.decoded.portnum = portnums_pb2.TEXT_MESSAGE_APP
    packet.packet.decoded.payload = text
    app.send(packet)
    ok = await app.until(lambda: any(m.packet.decoded.portnum == portnums_pb2.ROUTING_APP for m in app.messages))
    return nums[0] if ok and nums else 0


