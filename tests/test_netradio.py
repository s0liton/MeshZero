#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Checks that meshzerod can use a Meshtastic radio on the network, such as a
Heltec on Wi-Fi, instead of the LoRa cap.

Two fake radios play the cap's radio daemon and the radio on the network. The
one on the network serves one app at a time and drops the one before for the
next, as the firmware does, so that taking it away can be tried too.

    tests/test_netradio.py build/host/meshzerod

Needs `pip install meshtastic`.
"""
import asyncio
import os
import shutil
import socket
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import mzclient  # noqa: E402
from mzclient import App, check, note, said, text_of  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
API_PORT = 4465
CAP_PORT = 4466
NET_PORT = 4467
CAP_NODE = 0x4D5A0002
NET_NODE = 0x4D5A0003
NET_ADDR = "127.0.0.1:%d" % NET_PORT


def fake_radio(port, node, *extra):
    return subprocess.Popen([sys.executable, os.path.join(ROOT, "tools", "fakeradio.py"), "--port", str(port),
                             "--quiet-mesh", "--node", "%x" % node] + list(extra),
                            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


async def run(daemon, state):
    cap = fake_radio(CAP_PORT, CAP_NODE)
    net = fake_radio(NET_PORT, NET_NODE, "--take-over")
    env = dict(os.environ, MESHZERO_STATE_DIR=state)
    proxy = subprocess.Popen([daemon, "serve", "--listen", "127.0.0.1", "--port", str(API_PORT),
                              "--radio-port", str(CAP_PORT)], env=env, stderr=subprocess.PIPE, text=True)
    thief = None
    try:
        await asyncio.sleep(1.0)
        app = App(API_PORT)
        ok = await app.until(lambda: app.control.get("src") == "cap")
        check(ok and app.control.get("netaddr") == "", "the LoRa cap is the radio, and no other has been set")
        check(await said(app, 11, b"hello through the cap") == CAP_NODE, "and it is the cap's radio the app talks to")

        ok = await app.do(["netaddr=nonsense"], lambda: True, 3.0)
        await asyncio.sleep(0.5)
        check(app.control.get("netaddr") == "", "an address that is no address is not taken")

        ok = await app.do(["netaddr=" + NET_ADDR, "src=net"],
                          lambda: app.control.get("src") == "net" and note(state) == "ok", 30.0)
        check(ok and app.control.get("netaddr") == NET_ADDR, "picking a radio on the network connects to it")
        check(await said(app, 12, b"hello through the network") == NET_NODE,
              "and it is that radio the app talks to")
        net_log = os.path.join(state, "messages-net-127-0-0-1-%d.log" % NET_PORT)
        cap_log = os.path.join(state, "messages.log")
        check("hello through the network" in text_of(net_log) and "network" not in text_of(cap_log),
              "with messages of its own")

        # The radio goes away and comes back.
        net.terminate()
        net.wait()
        ok = await app.until(lambda: note(state) == "net-connect", 15.0)
        check(ok, "a radio that went away is waited for")
        ok = await app.until(lambda: app.control.get("netwhy", "") != "", 15.0)
        check(ok, "with a word on why: %s" % app.control.get("netwhy", ""))
        net = fake_radio(NET_PORT, NET_NODE, "--take-over")
        ok = await app.until(lambda: note(state) == "ok", 30.0)
        check(ok, "and taken up again when it is back")

        # Another app that keeps taking the radio's one connection, as
        # MeshMonitor pointed at the radio itself would.
        async def take(count):
            for _ in range(count):
                try:
                    s = socket.create_connection(("127.0.0.1", NET_PORT))
                    await asyncio.sleep(0.3)
                    s.close()
                except OSError:
                    pass
                await asyncio.sleep(1.5)

        await take(6)
        ok = await app.until(lambda: "another app" in app.control.get("netwhy", ""), 10.0)
        check(ok, "an app that may have taken the radio's connection is named")
        # An app that comes straight back whenever it is thrown off, for a while:
        # with MeshZero backing off, it is thrown off now and then, not every second.
        kicks = 0
        thief = socket.create_connection(("127.0.0.1", NET_PORT))
        thief.setblocking(False)
        deadline = asyncio.get_event_loop().time() + 12.0
        while asyncio.get_event_loop().time() < deadline:
            await asyncio.sleep(0.2)
            try:
                gone = thief.recv(4096) == b""
            except BlockingIOError:
                gone = False
            except OSError:
                gone = True
            if gone:
                kicks += 1
                thief.close()
                thief = socket.create_connection(("127.0.0.1", NET_PORT))
                thief.setblocking(False)
        check(kicks <= 2, "and MeshZero backs off instead of fighting over it (thrown off %d times in 12 s)" % kicks)
        thief.close()
        thief = None
        ok = await app.do(["netaddr=" + NET_ADDR], lambda: note(state) == "ok", 30.0)
        check(ok, "asking again connects at once")

        ok = await app.do(["src=cap"], lambda: app.control.get("src") == "cap" and note(state) != "net-connect", 30.0)
        check(ok and await said(app, 13, b"back on the cap") == CAP_NODE, "going back to the cap talks to the cap")
        check("back on the cap" in text_of(cap_log) and "back on the cap" not in text_of(net_log),
              "and keeps its messages apart")

        # From a shell, as the service user would.
        out = subprocess.run([daemon, "radio", "wifi", NET_ADDR], env=env, capture_output=True, text=True)
        check(out.returncode == 0 and NET_ADDR in out.stdout, "meshzerod radio wifi ADDRESS picks it: " + out.stdout.strip())
        ok = await app.until(lambda: app.control.get("src") == "net" and note(state) == "ok", 30.0)
        check(ok, "and the service follows")
        out = subprocess.run([daemon, "radio", "wifi", "not-an-address"], env=env, capture_output=True, text=True)
        check(out.returncode != 0, "an address that is no address is refused there too")
    finally:
        if thief:
            thief.close()
        proxy.terminate()
        log = proxy.communicate(timeout=5)[1]
        cap.terminate()
        net.terminate()
    if mzclient.failures:
        print(log)


def main():
    state = tempfile.mkdtemp(prefix="mznet")
    try:
        asyncio.run(run(sys.argv[1], state))
    finally:
        shutil.rmtree(state, ignore_errors=True)
    print("all tests of a radio on the network passed" if mzclient.failures == 0
          else "%d checks failed" % mzclient.failures)
    return 0 if mzclient.failures == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
