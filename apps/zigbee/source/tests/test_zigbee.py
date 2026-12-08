"""The Zigbee app (zigbee.c) under sbsim: without zigbeed, and with zigbeed
on a simulated radio with a lamp (zigbee/test/sim.py) and another network
on channel 20 (zigbee/test/test_discover.py), in real time. The
sandbox's rule for zigbeed's socket (PERMISSIONS zigbee) is tested in
sandbox/test/test_policy.c and on the badge.

    python3 -m pytest -q sdapps/zigbee/tests     (zigbee/build-host/zigbeed built first)
"""
import json
import os
import socket
import sys
import threading

import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
WHYOS = os.path.normpath(os.path.join(HERE, "..", "..", ".."))
ZSRC = os.path.join(WHYOS, "zigbee", "src")
sys.path.insert(0, os.path.join(WHYOS, "sdk", "testing"))
sys.path.insert(0, os.path.join(WHYOS, "zigbee", "test"))

import whyos_testing  # noqa: E402
from whyos_testing import App  # noqa: E402

SOURCES = [os.path.join(HERE, "..", "zigbee.c"), os.path.join(ZSRC, "json.c")]
FLAGS = ["-I" + ZSRC, "-DJSON_NODES=2048"]
SHOTS = os.environ.get("SHOTS")


def shot(app, name):
    if SHOTS:
        os.makedirs(SHOTS, exist_ok=True)
        app.shot(os.path.join(SHOTS, name + ".png"))


def test_without_zigbeed(tmp_path):
    app = App(SOURCES, "zigbee", tmp_path, flags=FLAGS, env={"PERMISSIONS": "zigbee"})
    app.advance(1)
    s = app.screen
    assert s["title"] == "Devices", s
    assert s["rows"][0]["label"] == "Zigbee is off", s["rows"]
    shot(app, "off")
    app.press("◆")
    assert app.screen["popup"], app.screen
    app.press("Esc")
    app.check()


@pytest.fixture(scope="module")
def zigbeed(tmp_path_factory):
    """zigbeed with a lamp named Desk lamp; the radio runs in a thread while the app runs."""
    from sim import Device, Sim
    from test_discover import other_network
    from test_zigbeed import LAMP_EXT, start

    tmp = str(tmp_path_factory.mktemp("zbapp"))
    sim = Sim(tmp)
    lamp = Device(sim, "lamp", LAMP_EXT, router=True)
    other_network(sim)
    sim.ether.link("badge", "lamp")
    p, c = start(sim, tmp)
    sim.run_for(3, until=lambda: c.ok("network")["formed"])
    c.ok("subscribe", events=["device"])
    c.ok("permit_join", seconds=60)
    lamp.join()
    c.wait_event(lambda e: e["event"] == "device" and e["what"] == "interviewed", timeout=15)
    c.ok("set", device="0x%04x" % lamp.nwk, name="Desk lamp", room="Office")
    c.ok("permit_join", seconds=0)
    sock = os.path.join(tmp, "zb.sock")

    stop_ev = threading.Event()

    def radio():
        while not stop_ev.is_set():
            sim.run_for(0.05)
    t = threading.Thread(target=radio, daemon=True)
    t.start()
    yield {"lamp": lamp, "sock": sock}
    stop_ev.set()
    t.join(2)
    p.terminate()
    p.wait(5)


def live_check(app):
    """check() without its second run drawn whole: on a live network two runs differ."""
    r = app.report
    assert r["refused"] == [] and r["ioctls_refused"] == 0, r["refused"]
    assert r["torn"] == 0, r.get("first_torn")


def live_app(zigbeed, tmp_path):
    # sbsim does not stand between an app and Unix sockets: it reaches zigbeed's directly
    return App(SOURCES, "zigbee", tmp_path, flags=FLAGS,
               env={"PERMISSIONS": "zigbee", "SBSIM_REALTIME": "1", "ZIGBEED_SOCK": zigbeed["sock"]})


def test_devices_and_control(zigbeed, tmp_path):
    """Each run plays every key from the start again, so the keys that switch the lamp
    come in one run, checked at its end."""
    lamp = zigbeed["lamp"]
    lamp.state.update(on=False, level=254)
    app = live_app(zigbeed, tmp_path)
    app.advance(1.5)
    s = app.screen
    assert s["title_right"].endswith("ch 15"), s["rows"]
    row = s["rows"][0]
    assert row["label"] == "Desk lamp" and row["sub"] == "Light · Office" and row["value"].startswith("Off"), row
    shot(app, "devices")
    app.press("Enter").advance(1)           # the lamp's screen
    app.press("▲").advance(1)               # on
    app.press("Down", "Left").advance(1.5)  # brightness 100 % -> 90 %
    s = app.screen
    assert s["title"] == "Desk lamp", s
    assert [r["label"] for r in s["rows"]][:3] == ["Power", "Brightness", "Colour temperature"], s["rows"]
    assert lamp.state["on"] and lamp.state["level"] == 229, lamp.state
    assert s["rows"][1]["value"] == "90 %", s["rows"][1]
    shot(app, "control")
    live_check(app)


def test_edit_name_and_room(zigbeed, tmp_path):
    app = live_app(zigbeed, tmp_path)
    app.advance(1.5)
    app.press("■").advance(0.3)
    s = app.screen
    assert s["popup"]["items"][:2] == ["Control", "Edit…"], s["popup"]
    shot(app, "options")
    app.press("Down", "Enter").advance(0.5)          # Edit…
    app.press("Down", "Enter").advance(0.3)          # Room
    for _ in range(6):
        app.press("Backspace")
    app.type("Study").press("Enter").advance(1)
    app.press("Esc").advance(1.5)
    s = app.screen
    assert s["title"] == "Devices" and s["rows"][0]["sub"] == "Light · Study", s
    live_check(app)


def test_traffic(zigbeed, tmp_path):
    app = live_app(zigbeed, tmp_path)
    app.advance(1.5)
    app.press("✕").advance(2)
    s = app.screen
    assert s["title"] == "Traffic", s
    shot(app, "traffic")
    app.press("Up").advance(0.5)           # pauses, picks the newest
    app.press("Enter").advance(1.5)        # the frame in full
    assert app.screen["title"].startswith("Frame "), app.screen
    shot(app, "frame")
    app.press("Esc").advance(0.5)          # back to the traffic
    app.press("■").advance(0.3)
    assert "Discover networks" in app.screen["popup"]["items"]
    live_check(app)


def ask(sock, cmd):
    """One request to zigbeed, beside the app."""
    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    s.connect(sock)
    s.sendall((json.dumps({"id": 1, "cmd": cmd}) + "\n").encode())
    buf = b""
    while b"\n" not in buf:
        buf += s.recv(65536)
    s.close()
    return json.loads(buf.split(b"\n")[0])["result"]


def test_discover_and_listen(zigbeed, tmp_path):
    """Discover finds the badge's own network and the other one; that network's screen lists its
    devices; listening there fills the traffic with its frames; back, the network is the badge's
    again. Every run replays the keys, discovery (16 channels of 1.5 s) included."""
    app = live_app(zigbeed, tmp_path)
    app.advance(1.5)
    app.press("■", "Down", "Down", "Down", "Down", "Enter").advance(27)
    s = app.screen
    assert s["title"] == "Discover", s
    labels = [r["label"] for r in s["rows"]]
    assert "Channel 15 · PAN" in labels[0] and labels[0].endswith("this badge"), labels
    assert "Channel 20 · PAN 0x1a2b" in labels, labels
    other = s["rows"][labels.index("Channel 20 · PAN 0x1a2b")]
    assert other["sub"].startswith("Philips Hue · 3 devices"), other
    shot(app, "discover")
    app.press("Down", "Enter").advance(1)        # the other network
    s = app.screen
    assert s["title"] == "PAN 0x1a2b" and s["rows"][0]["label"] == "Listen on channel 20", s
    roles = {r["label"] for r in s["rows"][1:]}
    assert {"0x0000 · coordinator", "0x4f21 · router", "0x7a10 · end device"} <= roles, roles
    shot(app, "network")
    app.press("Enter").advance(4)                # listen
    s = app.screen
    assert s["title"] == "Traffic" and s["title_right"] == "listening · ch 20", s
    assert ask(zigbeed["sock"], "network")["radio_mode"] == "listen"
    frames = [f for f in ask(zigbeed["sock"], "frames") if f.get("channel") == 20]
    assert any(f["foreign"] and f["what"].startswith("Encrypted") for f in frames)
    shot(app, "listen")
    app.press("Esc").advance(1.5)                # back: listening stops
    assert app.screen["title"] == "PAN 0x1a2b"
    assert ask(zigbeed["sock"], "network")["radio_mode"] == "network"
    live_check(app)
