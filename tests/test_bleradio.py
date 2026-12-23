#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Checks that meshzerod can use a Meshtastic radio over Bluetooth, without a
Bluetooth adapter or a radio.

This test plays the part of the system's Bluetooth daemon on a D-Bus session
bus of its own (MESHZERO_BT_BUS=user): it has one radio nearby, which asks for
a code before it lets anybody in and passes everything on to the fake radio.
The app's side is played too: looking for radios, picking one, typing the
code.

    tests/test_bleradio.py build/host/meshzerod

Needs `pip install meshtastic dbus-fast` and dbus-run-session.
"""
import asyncio
import os
import shutil
import struct
import subprocess
import sys
import tempfile

from dbus_fast import BusType, DBusError, Message, MessageType, PropertyAccess, Variant
from dbus_fast.aio import MessageBus
from dbus_fast.service import ServiceInterface, dbus_property, method
from meshtastic.protobuf import mesh_pb2, portnums_pb2

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RADIO_PORT = 4455
API_PORT = 4456
CAP_PORT = 4457   # where the service looks for the LoRa cap's radio
CAP_NODE = 0x4D5A0002
SERVICE = "6ba1b218-15a8-461f-9fa8-5dcae273eafd"
TORADIO = "f75c76d2-129e-4dad-a1dd-7866124401e7"
FROMRADIO = "2c55e69e-4993-11ed-b878-0242ac120002"
FROMNUM = "ed9da18c-a800-4f66-a670-aa7547e34453"
ADAPTER = "/org/bluez/hci0"
ADDRESS = "C0:FF:EE:00:00:01"
DEVICE = ADAPTER + "/dev_C0_FF_EE_00_00_01"
NAME = "Fake_0001"
CODE = 123456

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


# ---------------------------------------------------------------- Bluetooth

class World:
    """What the pretend Bluetooth daemon knows and was asked to do."""

    def __init__(self, bus):
        self.bus = bus
        self.agent = None        # (bus name, path) of the pairing agent
        self.default = None      # bus name of whoever asked to be the default agent
        self.asks_first = False  # the radio asks for a code by itself, right after connecting
        self.asking = None       # that request, while it waits for the code
        self.filter = {}
        self.discovering = False
        self.visible = False     # the radio has been heard
        self.removed = 0
        self.disconnects = 0
        self.writes = 0
        self.notifies = 0        # times it was asked to announce what there is to read
        self.broken = False      # the radio no longer lets this device read or write
        self.queue = []          # messages from the radio, waiting to be read
        self.radio = None        # the stream to the fake radio
        self.frames = Frames()
        self.device = Device(self)
        self.chars = [Char(self, "/service0001/char0002", TORADIO), Char(self, "/service0001/char0004", FROMRADIO),
                      Char(self, "/service0001/char0006", FROMNUM)]
        self.from_num = self.chars[2]

    def show(self):
        if not self.visible:
            self.visible = True
            self.bus.export(DEVICE, self.device)

    def hide(self):
        self.drop_link()
        if self.visible:
            self.visible = False
            self.bus.unexport(DEVICE, self.device)

    async def connect(self):
        reader, self.radio = await asyncio.open_connection("127.0.0.1", RADIO_PORT)
        self.frames = Frames()
        self.queue = []
        asyncio.ensure_future(self.pump(reader, self.radio))
        self.device.set(Connected=True)
        await asyncio.sleep(0.2)
        for c in self.chars:
            self.bus.export(DEVICE + c.suffix, c)
        self.device.set(ServicesResolved=True)
        if self.asks_first and not self.device.paired and self.default and self.agent:
            self.asking = asyncio.ensure_future(self.ask_first())

    async def ask_first(self):
        # A pairing the radio starts goes to the default agent.
        reply = await self.bus.call(Message(destination=self.default, path=self.agent[1],
                                            interface="org.bluez.Agent1", member="RequestPasskey",
                                            signature="o", body=[DEVICE]))
        self.asking = None
        if reply.message_type != MessageType.ERROR and reply.body[0] == CODE:
            self.device.set(Paired=True)

    async def pump(self, reader, writer):
        while True:
            data = await reader.read(4096)
            if not data or self.radio is not writer:
                return
            for payload in self.frames.feed(data):
                self.queue.append(payload)
                self.from_num.announce()

    def drop_link(self):
        if self.radio:
            self.radio.close()
            self.radio = None
        if self.device.connected:
            for c in self.chars:
                self.bus.unexport(DEVICE + c.suffix, c)
            self.device.set(ServicesResolved=False)
            self.device.set(Connected=False)


class AgentManager(ServiceInterface):
    def __init__(self):
        super().__init__("org.bluez.AgentManager1")

    @method()
    def RegisterAgent(self, agent: "o", capability: "s"):
        pass  # who asked is taken from the message itself, see run()

    @method()
    def RequestDefaultAgent(self, agent: "o"):
        pass


class Adapter(ServiceInterface):
    def __init__(self, world):
        super().__init__("org.bluez.Adapter1")
        self.world = world
        self.powered = False

    @dbus_property()
    def Powered(self) -> "b":
        return self.powered

    @Powered.setter
    def Powered(self, value: "b"):
        self.powered = value

    @method()
    def SetDiscoveryFilter(self, properties: "a{sv}"):
        self.world.filter = {k: v.value for k, v in properties.items()}

    @method()
    def StartDiscovery(self):
        self.world.discovering = True
        self.world.show()

    @method()
    def StopDiscovery(self):
        self.world.discovering = False

    @method()
    def RemoveDevice(self, device: "o"):
        self.world.removed += 1
        self.world.device.paired = False
        self.world.hide()


class Device(ServiceInterface):
    def __init__(self, world):
        super().__init__("org.bluez.Device1")
        self.world = world
        self.connected = False
        self.paired = False
        self.resolved = False

    def set(self, **changed):
        names = {"Connected": "connected", "Paired": "paired", "ServicesResolved": "resolved"}
        for key, value in changed.items():
            setattr(self, names[key], value)
        self.emit_properties_changed(changed)

    @dbus_property(access=PropertyAccess.READ)
    def Address(self) -> "s":
        return ADDRESS

    @dbus_property(access=PropertyAccess.READ)
    def Alias(self) -> "s":
        return NAME

    @dbus_property(access=PropertyAccess.READ)
    def Paired(self) -> "b":
        return self.paired

    @dbus_property(access=PropertyAccess.READ)
    def Connected(self) -> "b":
        return self.connected

    @dbus_property(access=PropertyAccess.READ)
    def ServicesResolved(self) -> "b":
        return self.resolved

    @dbus_property(access=PropertyAccess.READ)
    def RSSI(self) -> "n":
        return -61

    @dbus_property(access=PropertyAccess.READ)
    def UUIDs(self) -> "as":
        return [SERVICE]

    @method()
    async def Connect(self):
        if not self.connected:
            await self.world.connect()

    @method()
    def Disconnect(self):
        self.world.disconnects += 1
        self.world.drop_link()

    @method()
    async def Pair(self):
        # The radio shows a code, which the other side has to type.
        if self.paired:
            raise DBusError("org.bluez.Error.AlreadyExists", "Already paired")
        if self.world.asking:
            raise DBusError("org.bluez.Error.InProgress", "In Progress")
        if not self.world.agent:
            raise DBusError("org.bluez.Error.AuthenticationFailed", "No agent")
        name, path = self.world.agent
        reply = await self.world.bus.call(Message(destination=name, path=path, interface="org.bluez.Agent1",
                                                  member="RequestPasskey", signature="o", body=[DEVICE]))
        if reply.message_type == MessageType.ERROR:
            raise DBusError("org.bluez.Error.AuthenticationCanceled", "Canceled")
        if reply.body[0] != CODE:
            raise DBusError("org.bluez.Error.AuthenticationFailed", "Authentication Failed")
        self.set(Paired=True)


class Char(ServiceInterface):
    def __init__(self, world, suffix, uuid):
        super().__init__("org.bluez.GattCharacteristic1")
        self.world = world
        self.suffix = suffix
        self.uuid = uuid
        self.count = 0
        self.notifying = False

    def announce(self):
        self.count += 1
        if self.notifying:
            self.emit_properties_changed({"Value": struct.pack("<I", self.count)})

    @dbus_property(access=PropertyAccess.READ)
    def UUID(self) -> "s":
        return self.uuid

    @dbus_property(access=PropertyAccess.READ)
    def Value(self) -> "ay":
        return struct.pack("<I", self.count)

    @method()
    def ReadValue(self, options: "a{sv}") -> "ay":
        if not self.world.device.paired or self.world.broken:
            raise DBusError("org.bluez.Error.NotPermitted", "Read not permitted")
        if self.uuid == FROMRADIO:
            return self.world.queue.pop(0) if self.world.queue else b""
        return struct.pack("<I", self.count)

    @method()
    def WriteValue(self, value: "ay", options: "a{sv}"):
        self.world.writes += 1
        if not self.world.device.paired or self.world.broken or self.uuid != TORADIO:
            raise DBusError("org.bluez.Error.NotPermitted", "Write not permitted")
        self.world.radio.write(frame(bytes(value)))

    @method()
    def StartNotify(self):
        self.world.notifies += 1
        self.notifying = True

    @method()
    def StopNotify(self):
        self.notifying = False


# ---------------------------------------------------------------------- app

class App:
    """A client of the service on this device, as the app is."""

    def __init__(self):
        self.writer = None
        self.control = {}   # what the service last said, by setting
        self.found = []     # the radios it listed
        self.messages = []  # everything else it sent
        self.drops = 0

    async def connect(self):
        reader, self.writer = await asyncio.open_connection("127.0.0.1", API_PORT)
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


async def run(state):
    bus = await MessageBus(bus_type=BusType.SESSION).connect()
    world = World(bus)

    # Whoever registers a pairing agent is the one asked for the code later.
    def on_message(msg):
        if msg.message_type == MessageType.METHOD_CALL and msg.member == "RegisterAgent":
            world.agent = (msg.sender, msg.body[0])
        if msg.message_type == MessageType.METHOD_CALL and msg.member == "RequestDefaultAgent":
            world.default = msg.sender
        return None

    bus.add_message_handler(on_message)
    bus.export("/org/bluez", AgentManager())
    bus.export(ADAPTER, Adapter(world))
    await bus.request_name("org.bluez")

    env = dict(os.environ, MESHZERO_STATE_DIR=state, MESHZERO_BT_BUS="user")
    proxy = subprocess.Popen([sys.argv[1], "serve", "--listen", "127.0.0.1", "--port", str(API_PORT),
                              "--radio-port", str(CAP_PORT)], env=env, stderr=subprocess.PIPE, text=True)
    cap = None
    try:
        await asyncio.sleep(1.0)
        app = App()
        ok = await app.until(lambda: "extstate" in app.control)
        check(ok and app.control.get("src") == "cap" and app.control.get("extcan") == "1"
              and app.control.get("extstate") == "off", "the LoRa cap is the radio until another is picked")
        check(not world.discovering and world.agent is None, "and Bluetooth is left alone until then")

        ok = await app.do(["extscan=1"], lambda: any(f[0] == ADDRESS for f in app.found))
        check(ok and app.control.get("extscan") == "1", "looking for radios finds the one nearby")
        check(world.filter.get("UUIDs") == [SERVICE] and world.filter.get("Transport") == "le",
              "having asked for Meshtastic radios only")
        check(any(f == [ADDRESS, "-61", "0", NAME] for f in app.found), "with its name and signal, not paired")
        check(world.default is None, "without taking pairing from phones while only looking")

        ok = await app.do(["extpick=%s|%s" % (ADDRESS, NAME), "extscan=0", "src=ble"],
                          lambda: app.control.get("src") == "ble" and app.control.get("extstate") == "code")
        check(ok, "picking it connects, and the radio asks for its code")
        check(note(state) == "ext-code", "which the app is told about")

        ok = await app.do(["extcode=111111"], lambda: app.control.get("extwhy") == "the code was not accepted")
        check(ok, "a wrong code is not accepted")
        ok = await app.until(lambda: app.control.get("extstate") == "code", 20.0)
        check(ok, "and the code is asked for again")
        ok = await app.do(["extcode=%06d" % CODE], lambda: app.control.get("extstate") == "ready")
        check(ok and world.device.paired, "the right code pairs")
        check(app.control.get("extaddr") == ADDRESS and app.control.get("extname") == NAME, "the radio is remembered")
        check(not world.discovering, "and nothing is searched for any more")

        await app.until(lambda: app.writer is not None)
        kinds = await app.config(77)
        check(kinds and kinds[0] == "my_info" and kinds[-1] == "config_complete_id",
              "the app gets the radio's whole configuration over Bluetooth")
        check(kinds.count("node_info") == 9 and kinds.count("channel") == 8, "with every node and channel")
        check(note(state) == "ok", "and the radio counts as up")

        app.messages = []
        packet = mesh_pb2.ToRadio()
        packet.packet.to = 0xFFFFFFFF
        packet.packet.want_ack = True
        packet.packet.decoded.portnum = portnums_pb2.TEXT_MESSAGE_APP
        packet.packet.decoded.payload = b"hello through another radio"
        app.send(packet)
        ok = await app.until(lambda: any(m.packet.decoded.portnum == portnums_pb2.ROUTING_APP for m in app.messages))
        check(ok, "a message goes out through it and its acknowledgement comes back")

        # The radio goes out of reach and comes back.
        drops = app.drops
        world.drop_link()
        ok = await app.until(lambda: app.drops > drops and app.control.get("extstate") != "ready")
        check(ok, "when the radio goes away the app is dropped, as when a radio restarts")
        ok = await app.until(lambda: app.control.get("extstate") == "ready", 20.0)
        check(ok, "and the link comes back by itself, without a code this time")
        kinds = await app.config(78)
        check(kinds and kinds[-1] == "config_complete_id", "with the configuration read again")

        # Bluetooth for phones and a radio on Bluetooth do not go together.
        app.ask("bt=1")
        await asyncio.sleep(0.5)
        check(app.control.get("bt") == "0", "phones cannot be let in over Bluetooth meanwhile")

        before = world.disconnects
        ok = await app.do(["src=cap"], lambda: app.control.get("src") == "cap" and world.disconnects > before)
        check(ok and not world.device.connected, "going back to the LoRa cap lets the radio go")
        check(open(os.path.join(state, "radio-source")).read().strip() == "cap", "and is remembered")

        ok = await app.do(["src=ble"], lambda: app.control.get("extstate") == "ready")
        check(ok, "and it can be taken up again")
        ok = await app.do(["extforget"], lambda: app.control.get("extaddr") == "" and world.removed == 1)
        check(ok and app.control.get("extstate") == "off", "forgetting it drops the pairing and the choice")
        check(open(os.path.join(state, "radio-external")).read().strip() == "", "for the next start too")

        # Calling the pairing off lets the radio go, until it is picked again.
        pick = "extpick=%s|%s" % (ADDRESS, NAME)
        ok = await app.do([pick], lambda: app.control.get("extstate") == "code")
        check(ok, "picked again, it asks for its code again")
        ok = await app.do(["extcode="], lambda: app.control.get("extstate") == "stopped")
        await asyncio.sleep(0.5)
        check(ok and app.control.get("extwhy") == "pairing was called off" and not world.device.connected,
              "not typing it calls the pairing off and lets the radio go")
        check(note(state) == "ext-stopped", "which the app is told about")
        await asyncio.sleep(6.0)
        check(app.control.get("extstate") == "stopped" and not world.device.connected, "and nothing is tried by itself")
        ok = await app.do([pick], lambda: app.control.get("extstate") == "code")
        ok = ok and await app.do(["extcode=%06d" % CODE], lambda: app.control.get("extstate") == "ready")
        check(ok, "picking it once more starts over")

        # A radio that was reset still counts as paired here, and lets nothing through.
        await app.config(79)
        world.broken = True
        writes, notifies, drops = world.writes, world.notifies, app.drops
        ok = await app.until(lambda: app.control.get("extstate") == "stopped", 60.0)
        check(ok and "forget it here" in app.control.get("extwhy", ""),
              "a link that lets nothing through is given up, with a word on what to do")
        check(world.notifies - notifies <= 3 and world.writes - writes <= 6 and app.drops - drops <= 4,
              "after a few tries spaced out, not a storm of them")
        world.broken = False
        ok = await app.do([pick], lambda: app.control.get("extstate") == "ready")
        check(ok, "and picking it again takes it up")

        # The cap and the radio on Bluetooth are two radios, each with its own
        # messages, and the app goes from one to the other and back.
        own_log = os.path.join(state, "messages-%s.log" % ADDRESS.replace(":", ""))
        cap_log = os.path.join(state, "messages.log")
        check("hello through another radio" in text_of(own_log) and "hello" not in text_of(cap_log),
              "what went through the radio on Bluetooth is kept as that radio's")
        cap = subprocess.Popen([sys.executable, os.path.join(ROOT, "tools", "fakeradio.py"), "--port", str(CAP_PORT),
                                "--quiet-mesh", "--node", "%x" % CAP_NODE],
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        ok = await app.do(["src=cap"], lambda: app.control.get("src") == "cap" and note(state) == "ok", 30.0)
        check(ok and not world.device.connected, "going back to the cap lets the radio on Bluetooth go")
        check(await said(app, 81, b"hello through the cap") == CAP_NODE, "and the cap is the radio the app talks to")
        check("hello through the cap" in text_of(cap_log) and "the cap" not in text_of(own_log),
              "what goes through the cap is kept as the cap's")
        ok = await app.do(["src=ble"], lambda: app.control.get("extstate") == "ready", 30.0)
        check(ok and await said(app, 82, b"back on the other radio") == 0x4D5A0001,
              "the radio on Bluetooth is taken up again without being picked or paired again")
        check("back on the other radio" in text_of(own_log) and "back on" not in text_of(cap_log),
              "with its own messages")
        ok = await app.do(["clear=all"], lambda: text_of(own_log) == "", 10.0)
        check(ok and "hello through the cap" in text_of(cap_log), "deleting all messages deletes this radio's only")
        removed = world.removed
        ok = await app.do(["extforget"], lambda: app.control.get("extaddr") == "" and world.removed > removed)
        check(ok, "until it is forgotten")

        # A radio that asks for its code by itself, before this side asks to pair.
        world.asks_first = True
        ok = await app.do(["extscan=1"], lambda: any(f[0] == ADDRESS for f in app.found))
        ok = ok and await app.do(["extpick=%s|%s" % (ADDRESS, NAME), "extscan=0"],
                                 lambda: app.control.get("extstate") == "code" and world.asking is not None)
        check(ok, "a radio that asks for its code first has it asked for")
        await asyncio.sleep(7.0)
        check(app.control.get("extstate") == "code" and world.asking is not None,
              "and the question stays while the code is read off the radio")
        ok = await app.do(["extcode=%06d" % CODE], lambda: app.control.get("extstate") == "ready")
        check(ok and world.device.paired, "the code typed then pairs")
    finally:
        if cap:
            cap.terminate()
        proxy.terminate()
        log = proxy.communicate(timeout=5)[1]
    check("123456" not in log and "111111" not in log, "the code stays out of the log")
    if failures:
        print(log)
    bus.disconnect()


def main():
    if os.environ.get("MESHZERO_TEST_BUS") != "1":
        # A bus of its own, so that nothing on the user's bus is in the way.
        if not shutil.which("dbus-run-session"):
            print("no dbus-run-session; skipping")
            return 0
        env = dict(os.environ, MESHZERO_TEST_BUS="1")
        return subprocess.call(["dbus-run-session", "--", sys.executable] + sys.argv, env=env)
    state = tempfile.mkdtemp(prefix="mzext")
    radio = subprocess.Popen([sys.executable, os.path.join(ROOT, "tools", "fakeradio.py"), "--port", str(RADIO_PORT),
                              "--quiet-mesh"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        asyncio.run(run(state))
    finally:
        radio.terminate()
        shutil.rmtree(state, ignore_errors=True)
    print("all tests of a radio on Bluetooth passed" if failures == 0 else "%d checks failed" % failures)
    return 0 if failures == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
