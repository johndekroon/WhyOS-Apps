"""BLEak (bleak.c) under sbsim, against a controller written from the Core spec (fakehci.py) on a
Unix socket, in real time: the list, filtering, the device's tabs, Hunt, watching, connecting and
GATT, a recording. Its logic without the screen: test_ble.c. On the badge:
Tools/usb/hil/test_hil_bleak.py.

    python3 -m pytest -q sdapps/bleak/tests      (in the VM)
"""
import json
import os
import re
import struct
import sys

import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
APP = os.path.normpath(os.path.join(HERE, ".."))
WHYOS = os.path.normpath(os.path.join(APP, "..", ".."))
sys.path.insert(0, os.path.join(WHYOS, "sdk", "testing"))
sys.path.insert(0, os.path.join(WHYOS, "sdapps", "sound"))
sys.path.insert(0, HERE)

import bsound_sim  # noqa: E402
import whyos_testing  # noqa: E402
from whyos_testing import App  # noqa: E402
from fakehci import (VENDOR_A, VENDOR_SVC, VENDOR_W, Controller, Device, Gatt, Periodic, ad, addr_bytes,  # noqa: E402
                     speaker_gatt, u16, u128)
import fakesmp  # noqa: E402
from fakesmp import DISPLAY, KEYBOARD, NOIO, YESNO, Security  # noqa: E402

SOURCES = [os.path.join(APP, f) for f in ("bleak.c", "adv.c", "hci.c", "ids.c", "rec.c", "sound.c", "crypt.c", "smp.c", "dec.c", "explain.c", "pkt.c", "enocean.c",
                                                  "formats.c")]
SOUND = os.path.join(os.environ.get("TMPDIR", "/tmp"), "bleak-bsound")
os.makedirs(SOUND, exist_ok=True)
FLAGS = ["-I" + bsound_sim.HERE] + bsound_sim.objects(SOUND) + bsound_sim.LIBS
SHOTS = os.environ.get("SHOTS")
with open(os.path.join(APP, "ids.txt")) as f:
    IDS = f.read()

JBL_ADV = bytes.fromhex("020106030 32CFE06162CFE2D2B5A020AFC0BFF57001E0641009C021180".replace(" ", ""))
JBL_RSP = bytes.fromhex("0B094A424C20466C69702036")


def devices():
    return [
        Device("B8:F6:53:2C:91:4E", JBL_ADV, JBL_RSP, rssi=-52, gatt=speaker_gatt(), interval=0.3),
        Device("DA:41:7E:0C:33:B5", bytes.fromhex("1EFF4C001219" + "10" * 25), rssi=-61, addr_type=1, evtype=3,
               interval=0.5),
        Device("5F:12:C9:80:4A:77", bytes.fromhex("02011A0AFF4C0010050B1C7D3F48"), rssi=-64, addr_type=1, interval=0.4),
        Device("F1:7A:22:B4:08:C3", ad((1, b"\x06"), (3, u16(0xFEED))), rssi=-73, addr_type=1, interval=0.6),
        Device("A4:C1:38:5E:20:7B", ad((1, b"\x06"), (9, b"GVH5075_207B")), rssi=-77, interval=0.6),
        Device("0C:9E:44:71:D2:18", bytes.fromhex("0303AAFE0E16AAFE10F40377687932303235 07".replace(" ", "")),
               rssi=-81, addr_type=1, evtype=3, interval=0.7),
        Device("64:1C:AE:03:5A:90", ad((1, b"\x06"), (9, b"[TV] Samsung Q80")), rssi=-86, interval=0.8,
               answers=False),
    ]


@pytest.fixture
def ctl(tmp_path):
    c = Controller(str(tmp_path / "hci.sock"), devices()).start()
    yield c
    c.stop()


def shot(app, name):
    if SHOTS:
        os.makedirs(SHOTS, exist_ok=True)
        app.shot(os.path.join(SHOTS, name + ".png"))


def bleak(tmp_path, hci, settings=None, sound=None, ring=None):
    env = {"PERMISSIONS": "bluetooth", "SBSIM_REALTIME": "1", "BLEAK_HCI": "unix:" + hci}
    if sound:
        env["BSOUND_FILE"] = sound
    if ring:
        env["BLEAK_RING"] = str(ring)
    return App(SOURCES, "bleak", tmp_path, files={"ids.txt": IDS}, settings=settings, env=env, flags=FLAGS)


def live_check(app):
    r = app.report
    assert r["refused"] == [] and r["ioctls_refused"] == 0, r["refused"]
    assert r["torn"] == 0, r.get("first_torn")


def labels(s):
    return [r["label"] for r in s["rows"]]


SYMS = {"#1": "■", "#2": "▲", "#3": "✕"}


def bar(s):
    """The key bar as (key, word), the symbols as on the keys."""
    return [(SYMS.get(k, k), w) for k, w in s["keybar"]]


def test_logic(tmp_path):
    out = whyos_testing.unit(os.path.join(HERE, "test_ble.c"), [os.path.join(APP, f) for f in
                             ("adv.c", "hci.c", "ids.c", "rec.c", "crypt.c", "smp.c", "dec.c", "explain.c", "pkt.c", "enocean.c", "formats.c")],
                             tmp_path,
                             flags=())
    assert " failed" in out and out.strip().endswith("0 of 23 failed"), out


def test_list(ctl, tmp_path):
    app = bleak(tmp_path, ctl.path)
    app.advance(4)
    s = app.screen
    assert s["eyebrow"] == "ACTIVE SCAN · 1M · 7 DEVICES", s["eyebrow"]
    names = labels(s)
    # by signal, strongest first; derived names where a device has none
    assert names == ["JBL Flip 6", "Find My accessory", "Apple device · Nearby Info", "Tile", "GVH5075_207B",
                     "Eddystone URL", "[TV] Samsung Q80"], names
    jbl = s["rows"][0]
    assert jbl["sub"] == "CONN · B8:F6:53:2C:91:4E · Public · Harman", jbl
    assert jbl["value"].startswith("-53 ") or jbl["value"].startswith("-52 "), jbl
    assert s["rows"][1]["sub"].startswith("TRACKER · DA:41:7E:0C:33:B5 · Static · Apple"), s["rows"][1]
    assert s["rows"][4]["sub"] == "SENSOR · A4:C1:38:5E:20:7B · Public", s["rows"][4]       # no vendor, none made up
    assert s["rows"][3]["sub"] == "TRACKER · F1:7A:22:B4:08:C3 · Static", s["rows"][3]
    assert s["title_right"] == "1 / 7", s
    assert [k for k, w in bar(s)][:4] == ["Enter", "■", "▲", "✕"], s["keybar"]
    shot(app, "list")
    live_check(app)


def test_order_holds(tmp_path):
    """The order follows the signal smoothed over about 4 s, and a device passes another only when it
    is 6 dB stronger: two devices whose signals waver around each other keep their places, one that
    comes much closer goes up, and nothing moves within 5 s of a key that moved the focus."""
    waver = lambda t: -58 if int(t * 5) % 2 else -67           # -62.5 on average, by 9 dB a step
    near = lambda t: -85 if t < 10 else -45                     # comes close after 10 s
    devs = [Device("11:11:11:11:11:01", ad((1, b"\x06"), (9, b"Steady")), rssi=-62, interval=0.2),
            Device("11:11:11:11:11:02", ad((1, b"\x06"), (9, b"Wavering")), rssi_fn=waver, interval=0.2),
            Device("11:11:11:11:11:03", ad((1, b"\x06"), (9, b"Walker")), rssi_fn=near, interval=0.2)]
    c = Controller(str(tmp_path / "hci.sock"), devs).start()
    try:
        app = bleak(tmp_path, c.path)
        app.advance(4)
        orders = []
        for _ in range(4):                                      # 4 to 12 s: no one comes closer
            orders.append(labels(app.advance(2).screen))
        assert orders[0][2] == "Walker" and all(o == orders[0] for o in orders), orders
        app.press("Down")                                       # the focus on the second row
        for _ in range(2):                                      # Walker would pass by 16 s, but the key holds the order
            s = app.advance(2).screen
            assert labels(s) == orders[0] and s["focus"] == 1, labels(s)
        for _ in range(6):                                      # then it goes up, smoothed past 6 dB
            s = app.advance(3).screen
            if labels(s)[0] == "Walker":
                break
        assert labels(s)[0] == "Walker", [(r["label"], r.get("value")) for r in s["rows"]]
        shot(app, "order")
        assert s["rows"][s["focus"]]["label"] == orders[0][1], (s["focus"], labels(s))  # the focus kept its device
    finally:
        c.stop()


def test_bluetooth_off(tmp_path):
    """Settings > Connection > Bluetooth off: the sandbox refuses the socket (EACCES) and BLEak says
    where to turn it on, at once rather than after its tries."""
    shut = tmp_path / "shut"
    shut.mkdir()
    shut.chmod(0)                       # connecting to a path in it: EACCES, as the sandbox's refusal
    try:                                # each screen read runs it again: shut until the end
        app = bleak(tmp_path, str(shut / "hci"))
        app.advance(0.5)
        s = app.screen
        assert s["eyebrow"] == "NOT SCANNING" and s["rows"][0]["label"] == "Bluetooth is off on the badge", s
        assert "Settings › Connection › Bluetooth" in s["rows"][0]["sub"], s["rows"]
        assert s["keybar"] == [["Enter", "try again"], ["Esc", "close"]], s["keybar"]
        shot(app, "bluetooth-off")
    finally:
        shut.chmod(0o755)


def test_no_controller(tmp_path):
    """No controller after its 40 tries (20 s): BLEak names the bind's error, not an HCI status."""
    app = bleak(tmp_path, str(tmp_path / "none"))
    app.advance(21)
    s = app.screen
    assert s["rows"][0]["label"] == "Bluetooth did not start", s
    assert s["rows"][0]["sub"] == "no Bluetooth controller: No such file or directory · Enter tries again", s["rows"]


def test_starting_then_busy(tmp_path):
    taken = tmp_path / "taken"          # not a socket: connecting is refused, as EBUSY
    taken.write_text("")
    app = bleak(tmp_path, str(taken))
    app.advance(0.2)
    s = app.screen
    assert s["eyebrow"] == "STARTING" and s["rows"][0]["label"] == "Starting Bluetooth…", s
    assert s["keybar"] == [["Esc", "close"]], s["keybar"]
    app.advance(4.5)
    s = app.screen
    assert s["eyebrow"] == "NOT SCANNING" and s["rows"][0]["label"] == "Bluetooth is in use", s
    assert len(s["rows"]) == 1 and "ble_scan, ble_adv or auracast in the Terminal" in s["rows"][0]["sub"], s["rows"]
    assert s["title_right"] == "Stopped", s
    assert s["keybar"] == [["Enter", "try again"], ["Esc", "close"]], s["keybar"]
    shot(app, "busy")
    app.press("◆")
    assert app.screen["popup"]["kind"] == "help"


def test_filter_by_typing(ctl, tmp_path):
    app = bleak(tmp_path, ctl.path)
    app.advance(3)
    app.type("apple").advance(1.2)
    s = app.screen
    assert s["title"] == "BLEak" and s["eyebrow"] == "ACTIVE SCAN · 1M · 2 OF 7", s
    assert labels(s) == ["Find My accessory", "Apple device · Nearby Info"], labels(s)
    assert s["keybar"][-1] == ["Esc", "clear"], s["keybar"]
    app.press("Backspace", "Backspace", "Backspace", "Backspace", "Backspace").type("2c:91").advance(1.2)
    assert labels(app.screen) == ["JBL Flip 6"]
    app.type("x").advance(1.2)
    s = app.screen
    assert labels(s) == ['No devices match "2c:91x"'], s["rows"]
    shot(app, "nomatch")
    app.press("Esc").advance(1.2)
    s = app.screen
    assert len(s["rows"]) == 7 and s["title"] == "BLEak", s
    app.press("Esc")
    assert app.closed


def test_filter_popup_and_sort(ctl, tmp_path):
    app = bleak(tmp_path, ctl.path)
    app.advance(3)
    app.press("■")
    s = app.screen
    p = s["popup"]
    assert p["items"] == ["Details", "Connect", "Hunt", "Watch this device…", "Packets of this device", "Save adverts",
                          "All packets", "Filter…", "Sort by…", "Start recording…", "Recordings",
                          "Identify unnamed devices…", "Kept on the badge", "Clear list…"], p
    assert p["sep"] == [6] and p["danger"] == [13] and p["values"][8] == "Signal", p   # a line, red, the order
    shot(app, "menu")
    app.press("Esc")
    menu(app, "Filter…")
    s = app.screen
    assert s["title"] == "Filter" and s["title_right"] == "7 of 7 shown", s
    shot(app, "filter")
    app.press("Down", "Down", "Down", "Enter").advance(1.2)           # Trackers only
    s = app.screen
    assert s["title_right"] == "2 of 7 shown", s
    app.press("Esc").advance(1.2)
    s = app.screen
    assert labels(s) == ["Find My accessory", "Tile"]
    menu(app, "Sort by…")
    s = app.screen
    assert s["popup"]["kind"] == "ask" and s["popup"]["items"][0] == "Signal, strongest first (now)", s["popup"]
    app.press("Down", "Down", "Down", "Enter").advance(3.5)           # Name
    s = app.screen
    assert labels(s) == ["Find My accessory", "Tile"] and s["settings"]["sort"] == "name", s
    menu(app, "Sort by…")
    p = app.screen["popup"]
    assert p["focus"] == 3 and p["items"][3].endswith("(now)"), p     # the order chosen now
    live_check(app)


def test_device_tabs(ctl, tmp_path):
    app = bleak(tmp_path, ctl.path)
    app.advance(3)
    app.press("Enter").advance(1)
    s = app.screen
    assert s["title"] == "JBL Flip 6" and s["title_right"] == "Overview · 1/3", s
    rows = {r["label"]: r for r in s["rows"]}
    assert rows["Address"]["value"] == "B8:F6:53:2C:91:4E", rows
    assert rows["Address"]["sub"] == "Public: the same every time, can be followed", rows
    assert rows["Vendor"]["value"] == "Harman" and rows["Vendor"]["sub"] == "0x0057 · from manufacturer data", rows
    assert rows["Kind"]["value"] == "Device" and rows["Kind"]["sub"].startswith("named by itself"), rows["Kind"]
    assert rows["Advert"]["value"] == "ADV_IND + SCAN_RSP · 1M", rows
    assert rows["TX power"]["value"] == "-4 dBm", rows
    assert "Google Fast Pair" in rows and "Connectable" in rows, list(rows)
    assert [w for k, w in bar(s)][:3] == ["options", "connect", "hunt"], s["keybar"]
    shot(app, "device")
    app.press("Down", "Down", "Down", "Down", "Down", "Down").advance(0.3)  # only rows that tell: they scroll
    s = app.screen
    assert s["focus"] >= 2, s["focus"]          # to the end (2026-11-20: the focus stood still, nothing scrolled)
    shot(app, "device-scrolled")
    app.press("Up", "Up", "Up", "Up", "Up", "Up")
    app.press("Right").advance(0.5)
    s = app.screen
    assert s["title_right"] == "Data · 2/3", s
    assert [(r["label"], r["value"]) for r in s["rows"]] == [
        ("Flags", "ADV 0x01"), ("16-bit service UUIDs, complete", "ADV 0x03"), ("Service data · 16-bit", "ADV 0x16"),
        ("TX power level", "ADV 0x0A"), ("Manufacturer data", "ADV 0xFF"), ("Complete local name", "RSP 0x09")], s["rows"]
    assert s["rows"][1]["sub"] == "0xFE2C Google LLC", s["rows"][1]
    shot(app, "data")
    app.press("Right").advance(0.5)
    s = app.screen
    assert s["title_right"] == "Raw · 3/3", s
    assert s["rows"][0]["label"] == "ADV_IND" and s["rows"][0]["value"].startswith("29 bytes"), s["rows"][0]
    assert s["rows"][1]["value"] == "02 01 06 03 03 2C FE 06 16 2C FE 2D", s["rows"][1]
    shot(app, "raw")
    app.press("Esc")
    assert app.screen["title"] == "BLEak"
    live_check(app)


def test_hunt(tmp_path):
    rise = Device("DA:41:7E:0C:33:B5", bytes.fromhex("1EFF4C001219" + "10" * 25), addr_type=1, evtype=3,
                  interval=0.1, rssi_fn=lambda t: int(-90 + 6 * t) if t < 6 else -54)
    c = Controller(str(tmp_path / "hci.sock"), [rise]).start()
    try:
        wav = str(tmp_path / "hunt.raw")
        app = bleak(tmp_path, c.path, sound=wav)
        app.advance(2.5)                    # the list shows the device (it redraws once a second)
        app.press("Enter").advance(0.5).press("✕").advance(4)
        s = app.screen
        assert s["title"] == "Find My accessory" and s["eyebrow"] == "HUNT · DA:41:7E:0C:33:B5 · STATIC", s
        assert s["title_right"].endswith("sound on"), s
        dbm = int(s["title_right"].split()[0])
        assert -80 < dbm < -55, s["title_right"]
        shot(app, "hunt")
        app.press("▲").advance(4)
        s = app.screen
        assert s["title_right"].endswith("Near · muted") or s["title_right"].endswith("Very close · muted"), s
        assert bar(s)[1] == ("▲", "unmute"), s["keybar"]
        live_check(app)
        # the ticks: while the sound was on, faster as it rose; none after ▲
        pcm = bsound_sim.samples(wav)
        rate = 22050
        on = pcm[: int(4.5 * rate)]
        ticks = sum(1 for i in range(1, len(on)) if abs(on[i]) > 2000 and abs(on[i - 1]) <= 2000 and
                    all(abs(x) <= 2000 for x in on[max(0, i - 400):i - 1]))
        assert 6 <= ticks <= 40, ticks
        # the thread stops at ▲: the file is as long as the sound was on (about 4.5 s of the 9.5)
        assert 3 < len(pcm) / rate < 6.5, len(pcm) / rate
    finally:
        c.stop()


def test_connect_and_gatt(ctl, tmp_path):
    app = bleak(tmp_path, ctl.path)
    app.advance(3)
    app.press("Enter").advance(0.5).press("▲").advance(4)
    s = app.screen
    assert s["title"] == "GATT" and s["title_right"] == "Connected", s
    assert s["eyebrow"] == "JBL FLIP 6 › GATT · 4 SERVICES · 6 CHARACTERISTICS · MTU 247", s["eyebrow"]
    assert bar(s)[2:4] == [("▲", "read all"), ("✕", "pair")], s["keybar"]
    rows = [(r["label"], r.get("value")) for r in s["rows"]]
    assert rows[:3] == [("GAP", "0x1800"), ("Device Name", '"JBL Flip 6"'), ("Appearance", "0x0841 · Speaker")], rows
    assert ("Battery Level", "85 %") in rows, rows
    assert ("Manufacturer Name String", '"HARMAN"') in rows, rows
    shot(app, "gatt")
    app.press("▲").advance(2)                   # read all: the vendor one needs authentication
    rows = {r["label"] + r.get("sub", ""): r for r in app.screen["rows"]}
    secret = [r for k, r in rows.items() if "0002 · handle" in k]
    assert secret and secret[0]["value"] == "needs pairing", rows
    live_check(app)


def test_connect_extended(tmp_path):
    """On a controller with extended scanning, connecting uses LE Extended Create Connection (0x2043),
    not the legacy 0x200D the controller would reject."""
    c = Controller(str(tmp_path / "hci.sock"), devices(), extended=True).start()
    try:
        app = bleak(tmp_path, c.path)
        app.advance(3)
        app.press("Enter").advance(0.5).press("\u25b2").advance(4)
        s = app.screen
        assert s["title"] == "GATT" and s["title_right"] == "Connected", (s["title"], s.get("busy"), s["popup"])
        assert 0x2043 in c.ops and 0x200D not in c.ops, [hex(o) for o in c.ops]
        live_check(app)
    finally:
        c.stop()


def test_write_and_notify(ctl, tmp_path):
    app = bleak(tmp_path, ctl.path)
    app.advance(3)
    app.press("Enter").advance(0.5).press("▲").advance(4)
    s = app.screen
    chars = [r for r in s["rows"] if "sub" in r]           # the services' rows take no focus
    i = next(k for k, r in enumerate(chars) if r["label"].startswith("Vendor characteristic") and "R" not in
             r["sub"].split(" · ")[-1].split())
    app.press(*(["Down"] * i)).press("Enter").advance(0.5)
    s = app.screen
    assert s["title"] == "Vendor characteristic …0001" and s["eyebrow"] == "JBL FLIP 6 › GATT › VENDOR SERVICE", s
    assert [w for k, w in bar(s)][:3] == ["options", "write", "notify on"], s["keybar"]
    app.press("▲")
    p = app.screen["popup"]
    assert p["title"] == "Write to Vendor characteristic …0001" and p["enter"] == "write", p
    assert p["body"].startswith("Writing can break the device"), p                # the warning first, whole
    app.type("01 0a 00 3c").press("Enter").advance(1)
    s = app.screen
    rows = {r["label"]: r for r in s["rows"]}
    assert rows["Security"]["value"] == "write accepted without encryption", rows
    assert s["message"] == "Written · accepted", s["message"]
    assert (0x000C, bytes.fromhex("010a003c"), True) in ctl.writes, ctl.writes
    app.press("✕").advance(3.5)
    s = app.screen
    rows = {r["label"]: r for r in s["rows"]}
    assert rows["Notifications"]["value"] == "on" and bar(s)[2] == ("✕", "notify off"), (rows, s["keybar"])
    notes = [r for r in s["rows"] if r["label"].count(":") == 2]
    assert len(notes) >= 2 and notes[0]["value"].startswith("01 "), s["rows"]
    shot(app, "characteristic")
    app.press("Esc", "Esc").advance(1)
    s = app.screen
    assert s["title"] == "JBL Flip 6" and "busy" not in s, s
    live_check(app)


NEARBY_ADV = bytes.fromhex("02011A0AFF4C0010050B1C7D3F48")     # Apple Nearby Info, no name


def mac_gatt():
    """A Mac as the user found one (2026-11-24): no name in its adverts, its model over GATT."""
    g = Gatt()
    g.service(u16(0x1800))
    g.char(u16(0x2A01), 0x02, u16(0x0080))
    g.service(u16(0x180A))
    g.char(u16(0x2A29), 0x02, b"Apple Inc.")
    g.char(u16(0x2A24), 0x02, b"Mac17,15")
    return g


def test_kept_from_gatt(tmp_path):
    """What a device says about itself over GATT stays with its address: after connecting, the list,
    the device's title and Overview name the Mac by its model, and so does a later run, from the file."""
    c = Controller(str(tmp_path / "hci.sock"), [Device("5F:12:C9:80:4A:77", NEARBY_ADV, rssi=-60, addr_type=1,
                                                       gatt=mac_gatt(), interval=0.3)]).start()
    try:
        app = bleak(tmp_path, c.path)
        app.advance(3)
        assert labels(app.screen) == ["Apple device · Nearby Info"], app.screen["rows"]
        app.press("Enter").advance(0.5).press("▲").advance(4)
        assert app.screen["title"] == "GATT", app.screen
        app.press("Esc").advance(1)
        s = app.screen
        assert s["title"] == "Mac17,15", s
        rows = {r["label"]: r for r in s["rows"]}
        assert rows["Over GATT"]["value"] == "Mac17,15", rows
        assert rows["Over GATT"]["sub"].startswith("Apple Inc. · read "), rows["Over GATT"]
        assert rows["Kind"]["sub"].startswith("named over GATT"), rows["Kind"]
        app.press("Esc").advance(1)
        assert labels(app.screen) == ["Mac17,15"], app.screen["rows"]
        with open(app.path("/root/.whyos/config/bleak/known")) as f:
            kept = f.read()
        assert kept.startswith("5F:12:C9:80:4A:77 1 ") and kept.endswith("\t\tMac17,15\tApple Inc.\n"), kept
        (tmp_path / "again").mkdir()
        again = bleak(tmp_path / "again", c.path)
        again.files["/root/.whyos/config/bleak/known"] = kept
        again.advance(3)
        assert labels(again.screen) == ["Mac17,15"], again.screen["rows"]
        live_check(app)
    finally:
        c.stop()


def apple(kind, body, prefix="02011A"):
    """Apple Continuity in an advert: one message of a kind with these bytes."""
    msg = bytes([kind, len(body)]) + body
    return bytes.fromhex(prefix) + bytes([len(msg) + 3, 0xFF, 0x4C, 0x00]) + msg


def addr_of(r):
    return re.search(r"([0-9A-F]{2}:){5}[0-9A-F]{2}", r.get("sub", "")).group(0)


def row_of(s, addr):
    return next((r for r in s["rows"] if addr in r.get("sub", "")), None)


def test_identify(tmp_path):
    """✕ on the list connects to each connectable device without a name in turn, the strongest
    first, and keeps what it says: the Mac is named by its model; one that does not answer is
    counted; a device with a name of its own and one that cannot be connected to are left alone."""
    devs = [Device("5F:12:C9:80:4A:77", NEARBY_ADV, rssi=-60, addr_type=1, gatt=mac_gatt(), interval=0.3),
            Device("6B:22:10:33:44:55", apple(0x10, bytes.fromhex("1A1C0D2E3F")), rssi=-70, addr_type=1, interval=0.3,
                   answers=False),
            Device("B8:F6:53:2C:91:4E", JBL_ADV, JBL_RSP, rssi=-52, gatt=speaker_gatt(), interval=0.3),
            Device("DA:41:7E:0C:33:B5", bytes.fromhex("1EFF4C001219" + "10" * 25), rssi=-61, addr_type=1, evtype=3,
                   interval=0.5)]
    c = Controller(str(tmp_path / "hci.sock"), devs).start()
    try:
        app = bleak(tmp_path, c.path)
        app.advance(3)
        s = app.screen
        assert bar(s)[3] == ("✕", "identify"), s["keybar"]
        app.press("✕").advance(0.3)                                    # it asks first, Cancel in focus
        p = app.screen["popup"]
        assert p["title"] == "Identify 2 devices?" and p["items"] == ["Cancel", "Identify"] and p["focus"] == 0, p
        app.press("Down", "Enter").advance(1)
        s = app.screen
        assert s["busy"] == "Identifying 1 of 2", s
        assert s["busy_sub"].startswith("Apple device · Nearby Info · 5F:12:C9:80:4A:77 · "), s["busy_sub"]
        shot(app, "identify")
        app.advance(12)
        s = app.screen
        assert "busy" not in s and s["log"][-1].endswith(" 1 of 2 named · 1 did not answer"), s["log"][-8:]
        assert s["popup"]["title"] == "Identify done" and s["popup"]["body"].startswith("1 of 2 named, 1 did not answer"), \
            s["popup"]
        assert row_of(s, "5F:12:C9:80:4A:77")["label"] == "Mac17,15", s["rows"]
        assert row_of(s, "6B:22:10:33:44:55")["label"] == "Apple device · Nearby Info", s["rows"]
        assert sum("connecting to" in l for l in s["log"]) == 2, s["log"]
        sent = [l for l in s["log"] if " → " in l]                  # scanning again
        assert sent[-1].endswith("→ LE Set Scan Enable") and sent[-3].endswith("→ LE Create Connection Cancel"), sent[-4:]
        live_check(app)
    finally:
        c.stop()


def test_follow(tmp_path):
    """An address that changes: the new one is taken as the same device only when the old one falls
    silent as it starts, alike in fields, lengths, rhythm and signal, and no other address changed
    then; a guess is undone when the old address is heard again."""
    before, after = (lambda t: t < 6), (lambda t: t >= 6)
    devs = [  # the Mac, known by its model, changes its address at 6 s: followed, its name carried
            Device("5F:12:C9:80:4A:77", apple(0x10, bytes.fromhex("050B1C7D3F")), rssi=-60, addr_type=1,
                   interval=0.3, on=before),
            Device("6A:01:02:03:04:05", apple(0x10, bytes.fromhex("0719A3E60C")), rssi=-61, addr_type=1,
                   interval=0.3, on=after),
            # Handoff that changes its length with the address: not alike
            Device("4B:10:00:00:00:01", apple(0x0C, bytes(14)), rssi=-65, addr_type=1, interval=0.3, on=before),
            Device("4B:10:00:00:00:02", apple(0x0C, bytes(15)), rssi=-65, addr_type=1, interval=0.3, on=after),
            # two alike devices that change at about the same time: either could be either
            Device("4C:20:00:00:00:01", apple(0x0F, bytes(5)), rssi=-70, addr_type=1, interval=0.3,
                   on=lambda t: t < 7),
            Device("4C:20:00:00:00:02", apple(0x0F, bytes(5)), rssi=-70, addr_type=1, interval=0.3,
                   on=lambda t: t < 7.2),
            Device("4C:20:00:00:00:03", apple(0x0F, bytes(5)), rssi=-70, addr_type=1, interval=0.3,
                   on=lambda t: t >= 7),
            Device("4C:20:00:00:00:04", apple(0x0F, bytes(5)), rssi=-70, addr_type=1, interval=0.3,
                   on=lambda t: t >= 7.2),
            # alike, but 15 dB weaker after the change: another device
            Device("4D:30:00:00:00:01", apple(0x09, bytes(6)), rssi=-55, addr_type=1, interval=0.3, on=before),
            Device("4D:30:00:00:00:02", apple(0x09, bytes(6)), rssi=-70, addr_type=1, interval=0.3, on=after),
            # followed, then the old address is heard again at 12 s: the guess is undone
            Device("4E:40:00:00:00:01", apple(0x07, bytes(9)), rssi=-66, addr_type=1, interval=0.3,
                   on=lambda t: t < 6 or t >= 12),
            Device("4E:40:00:00:00:02", apple(0x07, bytes(9)), rssi=-66, addr_type=1, interval=0.3, on=after)]
    c = Controller(str(tmp_path / "hci.sock"), devs).start()
    try:
        app = bleak(tmp_path, c.path)
        app.files["/root/.whyos/config/bleak/known"] = "5F:12:C9:80:4A:77 1 1764000000000000\t\tMac17,15\tApple Inc.\n"
        app.advance(10.5)
        s = app.screen
        followed = {addr_of(r): r for r in s["rows"] if r["sub"].endswith("· FOLLOWED")}
        assert set(followed) == {"6A:01:02:03:04:05", "4E:40:00:00:00:02"}, [r["sub"] for r in s["rows"]]
        assert followed["6A:01:02:03:04:05"]["label"] == "Mac17,15?", followed       # a guess says so
        assert row_of(s, "5F:12:C9:80:4A:77")["sub"].endswith("· ADDRESS CHANGED"), s["rows"]
        addrs = [addr_of(r) for r in s["rows"]]
        assert addrs.index("5F:12:C9:80:4A:77") == addrs.index("6A:01:02:03:04:05") + 1, addrs   # under the new one
        shot(app, "follow")
        app.type("5f:12").advance(1.2).press("Enter").advance(0.5)    # the old row: Enter on "Now at"
        s = app.screen
        i = next(k for k, r in enumerate(s["rows"]) if r["label"] == "Now at")
        assert s["rows"][i]["value"] == "6A:01:02:03:04:05" and s["rows"][i]["sub"].endswith("Enter opens it"), s["rows"][i]
        for _ in range(10):                             # ↓ goes past rows that only tell something
            if app.screen["focus"] >= i:
                break
            app.press("Down")
        assert app.screen["focus"] == i, (app.screen["focus"], i)
        app.press("Enter").advance(0.5)
        assert app.screen["title"] == "Mac17,15?", app.screen["title"]
        app.press("Esc", "Esc").advance(1.2)
        app.type("6a:01").advance(1.2).press("Enter").advance(0.5)
        rows = {r["label"]: r for r in app.screen["rows"]}
        assert rows["Earlier address"]["value"] == "5F:12:C9:80:4A:77", rows
        assert rows["Over GATT"]["sub"].endswith("at its earlier address"), rows["Over GATT"]
        app.press("Esc", "Esc").advance(3)
        for _ in range(5):                              # the old address is back from 12 s
            s = app.advance(2).screen
            if any("4E:40:00:00:00:01 heard again" in l for l in s["log"]):
                break
        assert any("4E:40:00:00:00:01 heard again" in l for l in s["log"]), s["log"][-10:]
        assert not row_of(s, "4E:40:00:00:00:02")["sub"].endswith("· FOLLOWED"), s["rows"]
        with open(app.path("/root/.whyos/config/bleak/known")) as f:
            assert f.read().count("\n") == 1           # the guess is not kept
        live_check(app)
    finally:
        c.stop()


def test_guess_checked(tmp_path):
    """Identify reads a followed device again: BLEak logs whether its guessed name held, and what the
    device says replaces the guess."""
    before, after = (lambda t: t < 6), (lambda t: t >= 6)
    other = mac_gatt()
    other.attrs[-1][2] = b"Mac15,3"                     # its model: another Mac than the one guessed
    devs = [Device("5F:12:C9:80:4A:77", apple(0x10, bytes(5)), rssi=-60, addr_type=1, interval=0.3, on=before),
            Device("6A:01:02:03:04:05", apple(0x10, bytes(5)), rssi=-60, addr_type=1, interval=0.3, on=after,
                   gatt=mac_gatt()),
            Device("5E:00:00:00:00:01", apple(0x10, bytes(6)), rssi=-65, addr_type=1, interval=0.3, on=before),
            Device("6E:00:00:00:00:02", apple(0x10, bytes(6)), rssi=-65, addr_type=1, interval=0.3, on=after,
                   gatt=other)]
    c = Controller(str(tmp_path / "hci.sock"), devs).start()
    try:
        app = bleak(tmp_path, c.path)
        app.files["/root/.whyos/config/bleak/known"] = ("5F:12:C9:80:4A:77 1 1764000000000000\t\tMac17,15\tApple Inc.\n"
                                                         "5E:00:00:00:00:01 1 1764000000000000\t\tMac17,15\tApple Inc.\n")
        app.advance(10.5)
        s = app.screen
        assert sum(r["sub"].endswith("· FOLLOWED") for r in s["rows"]) == 2, [r["sub"] for r in s["rows"]]
        app.press("✕").advance(0.3).press("Down", "Enter").advance(8)
        s = app.screen
        assert any(l.endswith("the guess held: 6A:01:02:03:04:05 says Mac17,15, guessed Mac17,15") for l in s["log"]), \
            s["log"][-12:]
        assert any(l.endswith("the guess was wrong: 6E:00:00:00:00:02 says Mac15,3, guessed Mac17,15") for l in s["log"]), \
            s["log"][-12:]
        assert row_of(s, "6E:00:00:00:00:02")["label"] == "Mac15,3", s["rows"]
        with open(app.path("/root/.whyos/config/bleak/known")) as f:
            assert f.read().count("\n") == 4           # the two read now are kept
    finally:
        c.stop()


# ---- pairing ---------------------------------------------------------------------------------

RANDOM = bytes((i * 151 + 7) & 0xFF for i in range(16384))   # /dev/urandom in the simulation: each run alike


def ref_gatt():
    """As Tools/usb/ble-ref: one value open, one that needs encryption, one that needs MITM protection."""
    g = Gatt()
    g.service(u16(0x1800))
    g.char(u16(0x2A00), 0x02, b"BLEakRef")
    g.service(u16(0x180A))
    g.char(u16(0x2A24), 0x02, b"BLEakRef 1")
    g.service(u128(VENDOR_SVC))
    g.char(u128(VENDOR_W), 0x0A, b"open", perms="rw")
    g.char(u128(VENDOR_A), 0x0A, b"encrypted", perms="rwe")
    g.char(u128(VENDOR_SVC[:-4] + "0003"), 0x0A, b"authenticated", perms="rwm")
    return g


def values(s):
    return [r.get("value") for r in s["rows"]]


def paired_app(tmp_path, sec, addr="C4:11:22:33:44:55", extra=()):
    """BLEak connected to a device with this security, every value read once."""
    c = Controller(str(tmp_path / "hci.sock"), [Device(addr, ad((1, b"\x06")), rssi=-50, gatt=ref_gatt(),
                                                       interval=0.2, security=sec)] + list(extra)).start()
    app = bleak(tmp_path, c.path)
    app.files["/dev/urandom"] = RANDOM
    app.advance(2.5).press("Enter").advance(0.5).press("▲").advance(3).press("▲").advance(2)
    s = app.screen
    assert s["title"] == "GATT" and s["title_right"] == "Connected", s
    assert values(s).count("needs pairing") == 2 and '"open"' in values(s), values(s)
    return c, app


def pair(app):
    """✕ on the GATT screen, and Pair in its question."""
    app.press("✕").advance(0.3)
    p = app.screen["popup"]
    assert p["title"].startswith("Pair with ") and p["items"] == ["Cancel", "Pair"] and p["focus"] == 0, p
    app.press("Down", "Enter").advance(0.5)
    return app


def test_pair_just_works(tmp_path):
    """A device without display or keys: Just Works over LE Secure Connections. The encrypted value
    reads, the one that needs MITM protection still does not; the keys are kept, and a second
    connection is encrypted with them before anything is read."""
    sec = Security(io=NOIO)
    c, app = paired_app(tmp_path, sec)
    try:
        pair(app).advance(3)
        s = app.screen
        assert any(l.endswith("Paired: Just Works, LE Secure Connections, keys kept") for l in s["log"]), s["log"][-8:]
        assert s["title_right"] == "Encrypted", s
        assert '"encrypted"' in values(s) and values(s).count("needs pairing") == 1, values(s)
        with open(app.path("/root/.whyos/config/bleak/bonds")) as f:
            assert f.read().startswith("C4:11:22:33:44:55 0 "), "bonds"
        app.press("Esc").advance(1.5).press("▲").advance(3).press("▲").advance(2)     # again
        s = app.screen
        assert s["title_right"] == "Encrypted" and '"encrypted"' in values(s), (s["title_right"], values(s))
        assert any(l.endswith("encrypted with the bond") for l in s["log"]), s["log"][-12:]
        again = max(i for i, l in enumerate(s["log"]) if "connected · handle" in l)
        assert not any("SMP →" in l for l in s["log"][again:]), s["log"][again:]   # no pairing the second time
        live_check(app)
    finally:
        c.stop()


def test_pair_passkey_shown_by_the_device(tmp_path):
    """The device shows a passkey (DisplayOnly, MITM): BLEak asks for it; typed right, the link is
    authenticated and both values read; typed wrong, pairing fails and says why."""
    sec = Security(io=DISPLAY, mitm=True, passkey=123456)
    c, app = paired_app(tmp_path, sec)
    try:
        pair(app).advance(1)
        s = app.screen
        assert s["popup"]["kind"] == "text" and s["popup"]["title"] == "Passkey for BLEakRef", s["popup"]
        assert s["popup"]["enter"] == "pair", s["popup"]
        shot(app, "pair-passkey")
        app.type("123456").press("Enter").advance(4)
        for _ in range(4):                              # 20 rounds, then every value read again
            s = app.screen
            if s["title_right"] != "Reading…" and "busy" not in s:
                break
            app.advance(2)
        assert any(l.endswith("Paired: passkey, LE Secure Connections, keys kept") for l in s["log"]), s["log"][-8:]
        assert s["title_right"] == "Authenticated" and '"authenticated"' in values(s), (s["title_right"], values(s))
        shot(app, "paired")
    finally:
        c.stop()
    (tmp_path / "wrong").mkdir()
    sec = Security(io=DISPLAY, mitm=True, passkey=123456)
    c, app = paired_app(tmp_path / "wrong", sec)
    try:
        pair(app).advance(1).type("654321").press("Enter").advance(3)
        s = app.screen
        assert s["popup"]["title"] == "Pairing failed", s["popup"]
        shot(app, "pair-failed")
        assert "confirm value did not match" in s["popup"]["body"], s["popup"]
        assert s["title_right"] == "Connected", s
    finally:
        c.stop()


def test_pair_passkey_shown_by_bleak(tmp_path):
    """A device with keys only (KeyboardOnly, MITM): BLEak shows six digits to type there."""
    sec = Security(io=KEYBOARD, mitm=True, sc=False)
    c, app = paired_app(tmp_path, sec)
    try:
        pair(app).advance(1)
        s = app.screen
        body = s["popup"]["body"]
        title = s["popup"]["title"]
        assert re.match(r"\d{3} \d{3}$", title) and body.startswith("Type this on BLEakRef"), s["popup"]
        shot(app, "pair-show")
        sec.typed = int(title.replace(" ", ""))                # the person types it there
        s = app.advance(4).screen
        assert any(l.endswith("Paired: passkey, legacy, keys kept") for l in s["log"]), s["log"][-8:]
        assert s["title_right"] == "Authenticated" and '"authenticated"' in values(s), (s["title_right"], values(s))
    finally:
        c.stop()


def test_pair_numeric_comparison(tmp_path):
    """A device with a display and yes/no (DisplayYesNo, MITM) over LE Secure Connections: BLEak shows
    the number the device shows too; Yes pairs."""
    sec = Security(io=YESNO, mitm=True)
    c, app = paired_app(tmp_path, sec)
    try:
        pair(app).advance(2)
        s = app.screen
        p = s["popup"]
        assert p["title"].replace(" ", "") == "%06d" % sec.compared, (p, sec.compared)   # big, in the title
        assert p["body"].startswith("Does BLEakRef show this number too?") and p["focus"] == 1, p   # on No
        shot(app, "pair-compare")
        app.press("Up", "Enter").advance(3)
        s = app.screen
        assert any(l.endswith("Paired: numeric comparison, LE Secure Connections, keys kept") for l in s["log"]), \
            s["log"][-8:]
        assert s["title_right"] == "Authenticated", s
    finally:
        c.stop()


def test_pair_legacy_just_works_and_its_rpa(tmp_path):
    """Legacy Just Works: the device hands out its LTK, EDIV and Rand and its IRK; an address made
    with that IRK later is the same device: PAIRED and named, for sure, no guess."""
    sec = Security(io=NOIO, sc=False)
    later = fakesmp.rpa(sec.irk)
    rpa = ":".join("%02X" % b for b in reversed(later))
    twin = Device(rpa, ad((1, b"\x06")), rssi=-52, addr_type=1, interval=0.2, on=lambda t: t >= 14)
    c, app = paired_app(tmp_path, sec, extra=[twin])
    try:
        pair(app).advance(3)
        s = app.screen
        assert any(l.endswith("Paired: Just Works, legacy, keys kept") for l in s["log"]), s["log"][-8:]
        with open(app.path("/root/.whyos/config/bleak/bonds")) as f:
            line = f.read()
        assert " 4660 " in line and " 30313233" in line, line        # EDIV 0x1234, the IRK
        app.press("Esc", "Esc").advance(9)
        s = app.screen
        r = row_of(s, rpa)
        assert r and r["label"] == "BLEakRef" and "· PAIRED" in r["sub"], s["rows"]
    finally:
        c.stop()


# ---- packets ---------------------------------------------------------------------------------

def menu(app, item):
    """■ and the item by its name."""
    app.press("■").advance(0.3)
    items = app.screen["popup"]["items"]
    assert item in items, items
    app.press(*["Down"] * items.index(item)).press("Enter").advance(0.5)
    return app


def field(s, label):
    return next((r for r in s["rows"] if r["label"].strip() == label), None)


def test_packets_live(ctl, tmp_path):
    """■ › Packets on the list: every HCI packet since BLEak started, decoded, the newest in focus;
    typing filters on the text and on bytes in hex; Enter shows a packet's fields and bytes, and
    ← → the packet before or after it."""
    app = bleak(tmp_path, ctl.path)
    app.advance(3)
    menu(app, "All packets").advance(1)
    s = app.screen
    assert s["title"] == "Packets" and s["eyebrow"] == "BLEAK › PACKETS · LIVE", s
    assert s["rows"][0]["label"] == "Reset" and s["rows"][0]["sub"].endswith("· out · CMD"), s["rows"][:2]
    assert s["rows"][1]["label"] == "Command Complete · Reset" and s["rows"][1]["sub"].endswith("· in · EVT"), s["rows"][1]
    n = int(s["title_right"].split(" / ")[1])
    assert s["focus"] == n - 1 and n > 20, s["title_right"]          # following the newest
    assert ("▲", "pause") in bar(s) and not any(k == "✕" for k, w in bar(s)), s["keybar"]   # ✕ next after Find…
    shot(app, "packets")
    app.type("b8:f6:53").advance(0.5)
    s = app.screen
    assert s["rows"] and all("B8:F6:53:2C:91:4E" in r["label"] for r in s["rows"]), labels(s)[:4]
    assert any(r["label"].startswith("SCAN_RSP B8:F6:53:2C:91:4E") and r["label"].endswith("JBL Flip 6")
               for r in s["rows"]), labels(s)[:6]
    app.press("Esc").type("4e912c").advance(0.5)                       # its address in hex, as sent
    s = app.screen
    assert s["rows"] and all("B8:F6:53:2C:91:4E" in r["label"] for r in s["rows"]), labels(s)[:4]
    app.press("▲", "Up", "Enter").advance(0.5)
    s = app.screen
    assert s["title"].startswith("ADV #"), s
    assert field(s, "Address")["value"] == "B8:F6:53:2C:91:4E", s["rows"]
    assert field(s, "0000") and field(s, "0000")["value"].startswith("04 3E"), s["rows"][-3:]
    shot(app, "packet")
    at, n = (int(x) for x in s["title_right"].split(" / "))
    assert at == n - 1, s["title_right"]                               # the one before the newest
    app.press("Down", "Down", "Down", "Down").press("Left").advance(0.3)
    s = app.screen                                                     # (each look runs it again: numbers differ)
    at, n = (int(x) for x in s["title_right"].split(" / "))
    assert at == n - 2 and s["focus"] == 0 and s["title"].startswith("ADV #"), (s["title"], s["title_right"])
    live_check(app)


def test_packets_of_a_connection(ctl, tmp_path):
    """GATT › Traffic: the connection's packets as it goes, ATT with the names of its handles."""
    app = bleak(tmp_path, ctl.path)
    app.advance(3)
    app.press("Enter").advance(0.5).press("▲").advance(4)
    assert app.screen["title"] == "GATT", app.screen
    menu(app, "Packets of this device").advance(1)
    s = app.screen
    assert s["eyebrow"] == "JBL FLIP 6 › PACKETS · LIVE", s
    app.type("att").advance(0.5)
    s = app.screen
    names = labels(s)
    assert "ATT Exchange MTU Request · MTU 247" in names, names
    assert "ATT Read Request 0x0003 (Device Name)" in names, names
    assert 'ATT Read Response · "JBL Flip 6"' in names, names
    assert "ATT Read Response · 55" in names, names                      # the battery: 85 %, not "U"
    assert "ATT Read By Group Type Request 0x0001–0xFFFF · 0x2800 (Primary Service)" in names, names
    assert "ATT Error Response: Read By Type Request 0x0005 · Attribute Not Found" in names, names
    app.press("Esc").type("DA:41").advance(0.5)                        # another device's adverts: not here
    s = app.screen
    assert labels(s) == ['No packets of B8:F6:53:2C:91:4E match "DA:41"'], labels(s)
    assert s["rows"][0]["sub"].startswith("Esc clears the text"), s["rows"]
    shot(app, "traffic")
    live_check(app)


def test_packets_of_a_recording(ctl, tmp_path):
    """A recording's pcapng in the packet view: its HCI commands and events (the scan paused and on
    again while it ran) and adverts; ■ Filter… without adverts, a time window, ■ Find… and ✕."""
    app = bleak(tmp_path, ctl.path)
    app.advance(2)
    menu(app, "Start recording…").press("▲").advance(2)
    app.press("Esc").advance(0.5).press("▲").advance(1).press("▲").advance(2)   # pause, scan again
    menu(app, "Stop recording…").press("▲").advance(1)                         # stop
    app.press("Enter").advance(0.5)
    s = app.screen
    assert ("▲", "all packets") in bar(s), s["keybar"]
    app.press("▲").advance(2)
    s = app.screen
    assert s["title"] == "Packets" and s["eyebrow"].startswith("BLEAK-") and s["eyebrow"].endswith("› PACKETS"), s
    assert " / " in s["title_right"] and "ADV" in [r["sub"].rsplit(" · ", 1)[1] for r in s["rows"]], s
    total = int(s["title_right"].split(" / ")[1])
    menu(app, "Filter…")
    s = app.screen
    assert labels(s) == ["Device", "Adverts", "HCI commands", "HCI events", "ACL and L2CAP", "ATT", "SMP", "From",
                         "To"], labels(s)
    shot(app, "packets-filter")
    app.press("Down", "Enter").advance(1).press("Esc").advance(1)    # no adverts
    s = app.screen
    kinds = {r["sub"].rsplit(" · ", 1)[1] for r in s["rows"]}
    assert kinds and "ADV" not in kinds and int(s["title_right"].split(" / ")[1]) < total, (kinds, s["title_right"])
    assert "LE Set Scan Enable · off" in labels(s) and "LE Set Scan Enable · on" in labels(s), labels(s)
    shot(app, "packets-recording")
    app.press("Up", "Up", "Up", "Up", "Up", "Up", "Up", "Up", "Up", "Up")
    menu(app, "Find…")
    assert app.screen["popup"]["enter"] == "find", app.screen["popup"]
    app.type("0c 20 02 01").press("Enter").advance(0.3)                  # the bytes of the scan going on
    s = app.screen
    assert bar(s)[-1] == ("✕", "next") or ("✕", "next") in bar(s), s["keybar"]
    assert s["message"] is None or "find: 0c 20 02 01" in str(s), s
    assert s["rows"][s["focus"]]["label"] == "LE Set Scan Enable · on", (s["focus"], labels(s))
    app.press("✕").advance(0.3)
    assert app.screen["message"] == "Not found further on", app.screen
    menu(app, "Filter…")
    app.press(*["Down"] * 7, "Enter").type("23:59:59").press("Enter").advance(1).press("Esc").advance(1)
    assert labels(app.screen) == ["No packets match"], labels(app.screen)
    live_check(app)


def pcapng_packets(path):
    """A recording's packets: ("in"|"out", the H4 bytes), in order."""
    with open(path, "rb") as f:
        b = f.read()
    out, at = [], 0
    while at + 12 <= len(b):
        t, n = struct.unpack("<II", b[at:at + 8])
        if t == 6:
            cap = struct.unpack("<I", b[at + 20:at + 24])[0]
            data = b[at + 28:at + 28 + cap]
            out.append(("in" if data[3] & 1 else "out", data[4:]))
        at += n
    return out


def in_order(part, whole):
    """part is a run of whole, packet for packet."""
    if not part:
        return True
    starts = [i for i, p in enumerate(whole) if p == part[0]]
    return any(whole[i:i + len(part)] == part for i in starts)


def test_capture_is_complete(ctl, tmp_path):
    """Everything the controller gave BLEak while it recorded, and everything BLEak sent it, is in the
    pcapng, packet for packet and byte for byte: adverts, connecting, discovery, reads, disconnecting."""
    app = bleak(tmp_path, ctl.path)
    app.advance(2)
    menu(app, "Start recording…").press("▲").advance(2).press("Esc").advance(0.5)
    app.press("Enter").advance(0.5).press("▲").advance(4).press("▲").advance(2)    # connect, read all
    app.press("Esc").advance(1).press("Esc").advance(0.5)                         # disconnect
    menu(app, "Stop recording…").press("▲").advance(1)                             # stop
    data = app.path("/mnt/sd/badge/appdata/bleak")
    pcap = pcapng_packets(os.path.join(data, next(f for f in os.listdir(data) if f.endswith(".pcapng"))))
    sent = ctl.conns[-1].log                                       # this run's connection to the controller
    for way in ("in", "out"):
        got = [p for p in pcap if p[0] == way]
        assert got and in_order(got, [p for p in sent if p[0] == way]), (way, len(got))
    kinds = {p[1][:2] for p in pcap}
    assert {b"\x04\x3e", b"\x01\x0d", b"\x02\x00", b"\x04\x05"} <= kinds, kinds   # adverts, connect, ACL, disconnect
    reads = [p for p in pcap if p[0] == "in" and p[1][:1] == b"\x02" and p[1][9:10] == b"\x0b"]
    assert any(p[1][10:] == b"JBL Flip 6" for p in reads) and any(p[1][10:] == b"HARMAN" for p in reads), reads
    adv_ctl = [p for p in sent if p[0] == "in" and p[1][:4] == b"\x04\x3e\x2b\x02"]
    assert len(pcap) > 50 and adv_ctl, len(pcap)


def test_connect_fails(ctl, tmp_path):
    app = bleak(tmp_path, ctl.path)
    app.advance(3)
    app.press(*["Down"] * 6).press("Enter").advance(0.5)
    assert app.screen["title"] == "[TV] Samsung Q80"
    app.press("▲").advance(1)
    s = app.screen
    assert s["busy"] == "Connecting to [TV] Samsung Q80" and s["busy_sub"].startswith("connecting"), s
    app.advance(6)
    s = app.screen
    assert s["popup"]["kind"] == "ask" and s["popup"]["title"] == "Could not connect", s
    assert s["popup"]["items"] == ["Try again", "Close"], s["popup"]
    shot(app, "connect-failed")
    app.press("Down", "Enter").advance(1.5)
    s = app.screen
    assert s["popup"] is None and s["title"] == "[TV] Samsung Q80", s
    assert app.screen["eyebrow"] == "BLEAK › DEVICE"


def test_connect_tries_again(tmp_path):
    """A connection that fails to be established (0x3E: the first connection event missed, as the
    C6 does now and then beside Wi-Fi) is tried again, twice, before BLEak says it could not connect."""
    devs = [Device("B8:F6:53:2C:91:4E", JBL_ADV, JBL_RSP, rssi=-52, gatt=speaker_gatt(), interval=0.2, fail_first=2),
            Device("C4:00:00:00:00:01", ad((1, b"\x06"), (9, b"Stubborn")), rssi=-55, gatt=speaker_gatt(),
                   interval=0.2, fail_first=3)]
    c = Controller(str(tmp_path / "hci.sock"), devs).start()
    try:
        app = bleak(tmp_path, c.path)
        app.advance(2.5)
        app.press("Enter").advance(0.5).press("▲").advance(5)
        s = app.screen
        assert s["title"] == "GATT", (s["popup"], s["log"][-10:])
        assert sum("connecting again" in l for l in s["log"]) == 2, s["log"][-14:]
        app.press("Esc").advance(1).press("Esc").advance(0.5)
        app.press("Down", "Enter").advance(0.5)
        assert app.screen["title"] == "Stubborn", app.screen["title"]
        app.press("▲").advance(5)
        s = app.screen
        assert s["popup"]["title"] == "Could not connect" and "(0x3E)" in s["popup"]["body"], s["popup"]
        log = s["log"]                                  # the last 40 lines: from its first try on
        log = log[next(i for i, l in enumerate(log) if "connecting to C4:00:00:00:00:01" in l):]
        assert sum("connecting again" in l for l in log) == 2, log
    finally:
        c.stop()


def test_connection_lost(tmp_path):
    """The device ends the connection while GATT is open: back on the device, Connection lost."""
    d = devices()[0]
    d.drop_after = 4
    c = Controller(str(tmp_path / "hci.sock"), [d]).start()
    try:
        app = bleak(tmp_path, c.path)
        app.advance(2.5)
        app.press("Enter").advance(0.5).press("▲").advance(3)
        assert app.screen["title"] == "GATT"
        app.advance(3)
        s = app.screen
        assert s["title"] == "JBL Flip 6" and s["popup"]["title"] == "Connection lost", s
        assert "Remote User Terminated Connection (0x13)" in s["popup"]["body"], s["popup"]
        assert s["popup"]["items"] == ["Connect again", "Close"], s["popup"]
        app.press("Down", "Enter").advance(2)
        s = app.screen
        assert s["popup"] is None and any("LE Set Scan Enable · 0x00" in l for l in s["log"][-3:]), s["log"][-5:]
    finally:
        c.stop()


def test_watch(ctl, tmp_path):
    app = bleak(tmp_path, ctl.path)
    app.advance(3)
    app.press("Down")
    menu(app, "Watch this device…")                                    # Find My
    s = app.screen
    p = s["popup"]
    assert p["kind"] == "text" and p["title"] == "Watch Find My accessory" and p["enter"] == "watch", p
    assert p["body"].startswith("Static random: lost if the device picks a new one."), p    # the warning first
    shot(app, "watch-dialog")
    app.type("Test tag 1").press("Enter").advance(1.2)
    s = app.screen
    assert s["message"] == "Watching Test tag 1", s
    assert s["rows"][1]["sub"].endswith("· WATCHED"), s["rows"][1]
    watch = app.path("/root/.whyos/config/bleak/watch")
    with open(watch) as f:
        assert f.read().startswith("DA:41:7E:0C:33:B5 1 "), watch


def test_watch_alert(ctl, tmp_path):
    """A watched device the app has not seen yet in this run: an alert when it shows up."""
    wav = str(tmp_path / "chime.raw")
    app = bleak(tmp_path, ctl.path, sound=wav)
    app.files["/root/.whyos/config/bleak/watch"] = "DA:41:7E:0C:33:B5 1 0 0 0 Test tag 1\n"
    app.advance(3)
    s = app.screen
    assert s["popup"]["kind"] == "ask" and s["popup"]["title"] == "Test tag 1 is here", s["popup"]
    assert s["popup"]["items"] == ["Hunt it", "Quiet for 5 min", "Stop watching"] and s["popup"]["focus"] == 0, \
        s["popup"]
    assert max(abs(x) for x in bsound_sim.samples(wav)) > 4000      # the chime played
    shot(app, "watch-alert")
    app.press("Enter").advance(1)
    s = app.screen
    assert s["eyebrow"].startswith("HUNT · DA:41:7E:0C:33:B5"), s


def test_record(ctl, tmp_path):
    """Start recording… and ▲ start it; the recording's screen stays, with its counts, and ▲ there
    stops it (2026-11-20 the user found no way back to it but ■ › Stop recording). Enter then
    shows the devices of its CSV; ■ › Recordings… lists it, and Delete… takes it off the card."""
    app = bleak(tmp_path, ctl.path)
    app.advance(2)
    menu(app, "Start recording…")
    s = app.screen
    assert s["title"] == "Start recording" and labels(s) == ["Name", "pcapng", "CSV", "JSON lines"], s
    shot(app, "record-form")
    assert s["rows"][0]["value"].startswith("bleak-") and s["title_right"].startswith("to the SD card"), s
    app.press("▲").advance(3)
    s = app.screen
    assert s["title"] == "Recording" and s["title_right"].startswith("REC 00:0"), s
    assert bar(s)[0] == ("▲", "stop"), s["keybar"]
    shot(app, "recording")
    app.press("Esc").advance(1)                                 # back to the list: it goes on
    s = app.screen
    assert s["title"] == "BLEak" and s["title_right"].startswith("REC 00:0"), s
    menu(app, "Stop recording…").advance(0.5)
    s = app.screen
    assert s["title"] == "Recording", s
    app.press("▲").advance(1)                                   # stop
    s = app.screen
    assert s["title"] == "Recording saved" and s["message"] == "Recording saved", s
    data = app.path("/mnt/sd/badge/appdata/bleak")
    files = sorted(f for f in os.listdir(data) if not f.startswith("."))
    assert [f.rsplit(".", 1)[1] for f in files] == ["csv", "jsonl", "pcapng"], files
    with open(os.path.join(data, files[2]), "rb") as f:
        pcap = f.read()
    assert pcap[:4] == b"\x0a\x0d\x0d\x0a" and struct.unpack("<H", pcap[36:38])[0] == 201
    with open(os.path.join(data, files[1])) as f:
        lines = [json.loads(x) for x in f]
    assert {x["address"] for x in lines} >= {"B8:F6:53:2C:91:4E", "DA:41:7E:0C:33:B5"}, lines[:2]
    with open(os.path.join(data, files[0])) as f:
        csv = f.read().splitlines()
    assert csv[0].startswith("address,address_type,name") and len(csv) == 8, csv
    app.press("Enter").advance(0.5)                             # the devices it saw
    s = app.screen
    assert s["title"].startswith("bleak-") and s["title_right"] == "7 devices", s
    devs = [r for r in s["rows"] if r.get("value", "").startswith("max ")]
    assert devs[0]["label"] == "JBL Flip 6" and "B8:F6:53:2C:91:4E" in devs[0]["sub"], devs
    shot(app, "recording-devices")
    app.press("Esc", "Esc").advance(0.5)
    menu(app, "Recordings").advance(0.5)
    s = app.screen
    data = app.path("/mnt/sd/badge/appdata/bleak")             # the root of the run to now
    stems = sorted({f.rsplit(".", 1)[0] for f in os.listdir(data) if not f.startswith(".")})
    assert s["title"] == "Recordings" and labels(s) == stems and s["title_right"] == "1 on the card", (s, stems)
    shot(app, "recordings")
    app.press("■").advance(0.3)
    p = app.screen["popup"]
    assert p["items"] == ["Packets", "Delete…"] and p["danger"] == [1] and p["sep"] == [1], p
    app.press("Esc")
    menu(app, "Delete…")
    assert app.screen["popup"]["title"] == "Delete the recording?", app.screen["popup"]
    app.press("Down", "Enter").advance(0.5)
    s = app.screen
    data = app.path("/mnt/sd/badge/appdata/bleak")
    assert labels(s) == ["No recordings yet"] and not [f for f in os.listdir(data) if not f.startswith(".")], s


def test_kept_on_the_badge(ctl, tmp_path):
    """■ › Kept on the badge: the watches, the pairings and the names read over GATT, each forgotten
    only after a question."""
    app = bleak(tmp_path, ctl.path)
    app.files["/root/.whyos/config/bleak/watch"] = "DA:41:7E:0C:33:B5 1 0 0 0 Test tag 1\n"
    app.files["/root/.whyos/config/bleak/known"] = "5F:12:C9:80:4A:77 1 1764000000000000\t\tMac17,15\tApple Inc.\n"
    app.advance(3)
    assert app.screen["popup"]["title"] == "Test tag 1 is here"
    app.press("Esc").advance(0.5)                       # the watch alert: Esc keeps it quiet
    menu(app, "Kept on the badge")
    s = app.screen
    assert s["title"] == "Kept on the badge", s
    assert labels(s) == ["WATCHED", "Test tag 1", "PAIRED", "None", "ENOCEAN KEYS", "None", "NAMES READ OVER GATT",
                         "Forget them all…"], labels(s)
    assert s["rows"][1]["sub"].startswith("DA:41:7E:0C:33:B5 · "), s["rows"][1]
    shot(app, "kept")
    app.press("Enter").advance(0.3)                     # the watch
    p = app.screen["popup"]
    assert p["title"] == "Stop watching Test tag 1?" and p["focus"] == 0, p
    app.press("Esc")                                    # nothing changes
    app.press(*["Down"] * 4).advance(0.3)               # over the headings and "None" rows, to the names
    s = app.screen
    assert s["rows"][s["focus"]]["label"] == "Forget them all…", (s["focus"], labels(s))
    app.press("Enter").advance(0.3)
    p = app.screen["popup"]
    assert p["title"] == "Forget all names?" and p["items"] == ["Keep", "Forget all"], p
    app.press("Down", "Enter").advance(0.5)
    s = app.screen
    assert s["message"] == "1 names forgotten" and labels(s)[-1] == "None", (s["message"], labels(s))
    assert s["focus"] == 1, s["focus"]                  # back on the watch, a row that opens
    app.press("Enter").advance(0.3).press("Down", "Enter").advance(0.5)
    s = app.screen
    assert labels(s)[:2] == ["WATCHED", "None"], labels(s)
    with open(app.path("/root/.whyos/config/bleak/watch")) as f:
        assert "DA:41:7E:0C:33:B5" not in f.read()


# EnOcean telegrams from the PTM 215B user manual (C.3.1 to C.3.3: address E2:15:00:00:19:B8, key 3DDA…ABB) and the
# STM 550B one (B.1)
ENO_KEY = "3DDA31AD44767AE3CE56DCE2B3CE2ABB"
PTM = {
    "pressed": bytes.fromhex("0CFFDA035D04000011B2FA88FF"),           # #1117, B1 pressed
    "released": bytes.fromhex("0DFFDA036204000010" "12B9FEACC1"),      # #1122, B1 released, data 12
    "forged": bytes.fromhex("0EFFDA0363040000111234" "52E05117"),      # #1123 with its signature changed
    "learn": bytes.fromhex("1DFFDA0350040000" + ENO_KEY + "B819000015E2"),   # commissioning, #1104
}
STM = bytes.fromhex("1CFFDA03FB27000002684 48D0140420906578AF791E65E23010F0157D3".replace(" ", ""))


def ptm_adverts(t):
    """A pushbutton: a press before BLEak has its key, its commissioning, a release, a forged telegram,
    then the first press again (a replay)."""
    for until, name in ((1.5, "pressed"), (3, "learn"), (4.5, "released"), (6, "forged")):
        if t < until:
            return PTM[name]
    return PTM["pressed"]


def test_enocean(tmp_path):
    """EnOcean pushbutton and sensor telegrams: the key learned from a commissioning telegram, each
    telegram's signature checked (valid, changed, an older counter), the sensor's values; a key typed
    from a label's code; the key under Kept on the badge."""
    devs = [Device("E2:15:00:00:19:B8", ptm_adverts, addr_type=1, evtype=3, rssi=-40, interval=0.05),
            Device("E5:00:77:01:00:00", STM, addr_type=1, evtype=3, rssi=-50, interval=0.1)]
    c = Controller(str(tmp_path / "hci.sock"), devs).start()
    try:
        app = bleak(tmp_path, c.path)
        app.advance(8)
        s = app.screen
        assert labels(s)[:2] == ["EnOcean switch", "EnOcean sensor"], labels(s)
        assert any("EnOcean key of E2:15:00:00:19:B8 learned" in l for l in s["log"]), s["log"][-8:]
        app.press("Enter").advance(0.5)
        s = app.screen
        assert field(s, "Device")["value"] == "PTM 215B/216B pushbutton", field(s, "Device")
        assert field(s, "Key")["value"].startswith("learned "), field(s, "Key")
        rows = s["rows"]
        at = labels(s).index("TELEGRAMS, THE NEWEST FIRST")
        got = [(r["value"], r["sub"].split(" · ")[0]) for r in rows[at + 1:at + 6]]
        assert got == [("B1 pressed · #1117", "valid, but an older counter: sent again later (replayed?)"),
                       ("B1 pressed · data 12 34 · #1123", "signature does not check out: another key, or changed"),
                       ("B1 released · data 12 · #1122", "signature valid"),
                       ("commissioning: its key · #1104", "its key, sent in the clear: kept"),
                       ("B1 pressed · #1117", "no key: not checked")], got
        assert "heard" in rows[at + 3]["sub"], rows[at + 3]      # each telegram is sent more than once
        shot(app, "enocean-switch")
        with open(app.path("/root/.whyos/config/bleak/enocean")) as f:
            assert f.read().startswith("E2:15:00:00:19:B8 1 0 ")
        app.press("Esc").advance(0.3).press("Down", "Enter").advance(0.5)
        s = app.screen
        assert field(s, "Temperature")["value"] == "23.70 °C", field(s, "Temperature")
        assert field(s, "Humidity")["value"] == "43.5 % rh" and field(s, "Light")["value"] == "397 lx", s["rows"]
        assert field(s, "Magnet contact")["value"] == "open", field(s, "Magnet contact")
        assert field(s, "Acceleration")["value"] == "-0.18 -0.92 -0.09 g · periodic", field(s, "Acceleration")
        assert field(s, "Key")["value"] == "none", field(s, "Key")
        shot(app, "enocean-sensor")
        menu(app, "EnOcean key…")
        app.type("30SE215000019B8+Z" + ENO_KEY).press("Enter").advance(0.3)
        p = app.screen["popup"]
        assert p["error"] == "That code is another device's: its address differs", p
        app.press("Esc").advance(0.3)
        menu(app, "EnOcean key…")
        app.type("4DB34DB3070EFC6713FE39E13CF3C939").press("Enter").advance(0.5)
        s = app.screen
        assert s["message"] == "EnOcean key kept" and field(s, "Key")["value"].startswith("typed "), (s["message"],
                                                                                                    field(s, "Key"))
        app.press("Esc").advance(0.3)
        menu(app, "Kept on the badge")
        s = app.screen
        at = labels(s).index("ENOCEAN KEYS")
        assert labels(s)[at + 1:at + 3] == ["E2:15:00:00:19:B8", "E5:00:77:01:00:00"], labels(s)
        assert s["rows"][at + 1]["sub"].startswith("PTM 215B/216B pushbutton · learned "), s["rows"][at + 1]
        assert s["rows"][at]["value"] == "2", s["rows"][at]
    finally:
        c.stop()


def test_enocean_packets(tmp_path):
    """A pushbutton's telegram in the packet view: its parts under the manufacturer data, and the help
    explains them."""
    devs = [Device("E2:15:00:00:19:B8", PTM["pressed"], addr_type=1, evtype=3, rssi=-40, interval=0.2)]
    c = Controller(str(tmp_path / "hci.sock"), devs).start()
    try:
        app = bleak(tmp_path, c.path)
        app.advance(2.5)
        app.press("Enter").advance(0.5)
        menu(app, "Packets of this device")
        s = app.screen
        assert any("EnOcean B1 pressed · #1117" in r["label"] for r in s["rows"]), [r["label"] for r in s["rows"]]
        app.press("Enter").advance(0.5)
        s = app.screen
        f = [r["label"].strip() + ": " + r["value"] for r in s["rows"]]
        assert "Sequence counter: 1117" in f and "Switch status: 0x11 B1 pressed" in f, f
        assert "Signature: B2FA88FF · no key to check it" in f, f
        i = next(i for i, r in enumerate(s["rows"]) if r["label"].strip() == "Switch status")
        app.press(*["Down"] * (i - s["focus"])).advance(0.2).press("◆").advance(0.3)
        p = app.screen["popup"]
        assert p["notes"][1][0] == "THE FIELD IN FOCUS · SWITCH STATUS", p["notes"]
        assert "bit 0 is the energy bar" in p["notes"][1][1], p["notes"]
        live_check(app)
    finally:
        c.stop()


HUE_LIGHT = "932c32bd-%04x-47a2-835a-a8d455b859dd"
HUE_CONFIG = "97fe6561-%04x-4f62-86e9-b71ee2da3d22"


def hue_gatt():
    """A Hue lamp's GATT table as others read it from one: light control and device configuration."""
    g = Gatt()
    g.service(u16(0x1800))
    g.char(u16(0x2A00), 0x02, b"Hue color lamp")
    g.service(u128(HUE_LIGHT % 0))
    g.char(u128(HUE_LIGHT % 1), 0x02, bytes.fromhex("000103010299000202F40103020100"))
    g.char(u128(HUE_LIGHT % 2), 0x1A, b"\x01")
    g.char(u128(HUE_LIGHT % 3), 0x1A, b"\xfe")
    g.char(u128(HUE_LIGHT % 4), 0x1A, b"\xe9\x00")
    g.char(u128(HUE_LIGHT % 6), 0x08, b"", perms="w")
    g.service(u16(0xFE0F))
    g.char(u128(HUE_CONFIG % 1), 0x02, bytes.fromhex("64e27a0801881700"))
    g.char(u128(HUE_CONFIG % 3), 0x0A, b"Lamp")
    return g


def test_hue(tmp_path):
    """A lamp that advertises Signify's 0xFE0F and nothing else is named Philips Hue device; on its GATT
    screen the Hue characteristics have names and their values are in words."""
    devs = [Device("EA:44:13:BD:DB:59", ad((1, b"\x06"), (3, u16(0xFE0F))), addr_type=1, rssi=-45, gatt=hue_gatt())]
    c = Controller(str(tmp_path / "hci.sock"), devs).start()
    try:
        app = bleak(tmp_path, c.path)
        app.advance(2.5)
        assert labels(app.screen)[0] == "Philips Hue device", labels(app.screen)
        app.press("Enter").advance(0.5).press("▲").advance(5)
        s = app.screen
        assert s["title"] == "GATT", (s["popup"], s["log"][-8:])
        app.press("▲").advance(3)
        s = app.screen
        rows = {r["label"]: r.get("value") for r in s["rows"]}
        assert rows.get("Hue light control") and rows.get("Signify Netherlands B.V. (formerly Philips Lighting B.V.)") \
            is not None, list(rows)
        assert rows["Hue on/off"] == "on" and rows["Hue brightness"] == "100 % · 254 of 254", rows
        assert rows["Hue colour temperature"] == "4292 K · 233 mired", rows
        assert rows["Hue Zigbee address"] == "00:17:88:01:08:7A:E2:64", rows
        assert rows["Hue device name"] == '"Lamp"' and "Hue identify" in rows, rows
        assert any(l.startswith("Vendor characteristic") for l in rows), rows       # 0001: nobody knows it
        shot(app, "hue-gatt")
        live_check(app)
    finally:
        c.stop()


def hr_gatt():
    """A heart-rate strap: GAP, Heart Rate with a measurement and the sensor's place, Device Information."""
    g = Gatt()
    g.service(u16(0x1800))
    g.char(u16(0x2A00), 0x02, b"HRM-Pro")
    g.service(u16(0x180D))
    g.char(u16(0x2A37), 0x12, bytes.fromhex("16480004CD03"), cccd=True)
    g.char(u16(0x2A38), 0x02, b"\x01")
    g.service(u16(0x180A))
    g.char(u16(0x2A50), 0x02, bytes.fromhex("026D042BC51302"))
    return g


def test_formats(tmp_path):
    """Devices whose adverts formats.c reads: named after them in the list, their values under a heading
    on Overview and in the Data tab's line; a heart-rate strap's characteristics in words on GATT."""
    devs = [Device("CB:B8:33:4C:88:4F", ad((1, b"\x06"), (0xFF, bytes.fromhex(
                "99040512FC5394C37C0004FFFC040CAC364200CDCBB8334C884F"))), addr_type=1, evtype=3, rssi=-40),
            Device("5C:11:22:33:44:55", ad((1, b"\x1a"), (0xFF, bytes.fromhex(
                "4C 00 07 19 01 0E 20 55 99 37 39 00 00 96 72 71 1A E6 A9 65 73 7C 80 D8 05 03 97 73 D1"))),
                addr_type=1, evtype=3, rssi=-46),
            Device("A4:C1:38:00:00:01", ad((1, b"\x06"), (0x16, bytes.fromhex("D2FC4002C40903BF13"))), addr_type=0,
                   evtype=3, rssi=-52),
            Device("E8:00:00:00:00:02", ad((1, b"\x06"), (3, u16(0x180D)), (9, b"HRM-Pro")), rssi=-58,
                   gatt=hr_gatt())]
    c = Controller(str(tmp_path / "hci.sock"), devs).start()
    try:
        app = bleak(tmp_path, c.path)
        app.advance(2.5)
        s = app.screen
        assert labels(s)[:4] == ["Ruuvi tag", "AirPods Pro", "BTHome sensor", "HRM-Pro"], labels(s)
        assert s["rows"][0]["sub"].startswith("SENSOR · "), s["rows"][0]
        app.press("Enter").advance(0.5)
        s = app.screen
        assert "RUUVI" in labels(s) and field(s, "Temperature")["value"] == "24.30 °C", labels(s)
        assert field(s, "Ruuvi")["value"].startswith("24.30 °C · 53.49 % · 1000.44 hPa"), field(s, "Ruuvi")
        assert labels(s).index("Ruuvi") < labels(s).index("Advert"), labels(s)     # near the top
        assert field(s, "Pressure")["value"] == "1000.44 hPa", field(s, "Pressure")
        shot(app, "formats-ruuvi")
        app.press("Right").advance(0.5)
        s = app.screen
        assert any("Temperature 24.30 °C" in r.get("sub", "") for r in s["rows"]), [r.get("sub") for r in s["rows"]]
        app.press("Esc").advance(0.3).press("Down", "Enter").advance(0.5)
        s = app.screen
        assert s["title"] == "AirPods Pro" and field(s, "Case")["value"] == "70 %", (s["title"], labels(s))
        assert field(s, "Left")["value"] == "90 %, charging", field(s, "Left")
        shot(app, "formats-airpods")
        app.press("Esc").advance(0.3).press("Down", "Down", "Enter").advance(0.5).press("▲").advance(5)
        s = app.screen
        assert s["title"] == "GATT", (s["popup"], s["log"][-8:])
        app.press("▲").advance(3)
        rows = {r["label"]: r.get("value") for r in app.screen["rows"]}
        assert rows.get("Heart Rate Measurement") == "72 bpm · RR 950 ms", rows
        assert rows.get("Body Sensor Location") == "chest", rows
        assert rows.get("PnP ID") == "USB vendor 0x046D · product 0xC52B · version 2.1.3", rows
        shot(app, "formats-gatt")
        live_check(app)
    finally:
        c.stop()


def test_close_while_recording(ctl, tmp_path):
    """Esc on the list while a recording runs asks first: closing would end it. A typed filter goes
    first, without a question."""
    app = bleak(tmp_path, ctl.path)
    app.advance(2)
    menu(app, "Start recording…").press("▲").advance(2).press("Esc").advance(0.5)
    app.type("jbl").press("Esc").advance(0.3)
    assert app.screen["popup"] is None and not app.closed, app.screen["popup"]
    app.press("Esc").advance(0.3)
    p = app.screen["popup"]
    assert p["title"] == "Close BLEak?" and p["items"] == ["Keep BLEak open", "Stop recording and close"], p
    assert p["focus"] == 0 and p["danger"] == 1, p
    app.press("Enter").advance(0.5)
    assert not app.closed and app.screen["title_right"].startswith("REC "), app.screen
    app.press("Esc").advance(0.3).press("Down", "Enter")
    assert app.closed
    data = app.path("/mnt/sd/badge/appdata/bleak")
    assert any(f.endswith(".pcapng") for f in os.listdir(data)), os.listdir(data)


def test_packet_filter_shown_and_reset(ctl, tmp_path):
    """The packet bar names the filter; the next opening starts with every kind again; ■ on a packet
    narrows to its device; clearing the live packets asks first."""
    app = bleak(tmp_path, ctl.path)
    app.advance(3)
    menu(app, "All packets").advance(1)
    menu(app, "Filter…")
    app.press("Down", "Enter").advance(0.5)              # no adverts
    app.press("Esc").advance(1)
    s = app.screen
    assert "ADV" not in {r["sub"].rsplit(" · ", 1)[1] for r in s["rows"]}, s["rows"][:3]
    app.press("Esc").advance(0.5)
    menu(app, "All packets").advance(1)                 # again: every kind
    s = app.screen
    assert "ADV" in {r["sub"].rsplit(" · ", 1)[1] for r in s["rows"]}, s["rows"][:3]
    assert s["settings"].get("pf_adv", "1") == "1", s["settings"]
    app.type("SCAN_RSP B8").advance(0.5)
    app.press("Enter").advance(0.5)
    menu(app, "Follow this device").advance(1)
    s = app.screen
    assert s["title"] == "Packets" and s["eyebrow"] == "JBL FLIP 6 › PACKETS · LIVE", s["eyebrow"]
    menu(app, "Clear the packet view…")
    p = app.screen["popup"]
    assert p["title"] == "Clear the packet view?" and p["items"] == ["Keep", "Clear"] and p["focus"] == 0, p
    app.press("Down", "Enter").advance(0.3)
    assert app.screen["message"] == "The packet view is empty", app.screen["message"]


def test_packet_view_holds(ctl, tmp_path):
    """The live ring (2.3 kB here, so it turns over within seconds) holds still for the packet view: opening
    a packet pauses it, and coming back finds the list as it was; with the focus off the newest, newer
    packets push older ones out up to the one in focus, which then is the oldest and the view pauses;
    ▲ follows again."""
    app = bleak(tmp_path, ctl.path, ring=2300)
    app.advance(3)
    menu(app, "All packets").advance(1)
    app.press("Enter").advance(8)                                       # the newest, opened
    s = app.screen
    assert s["title"].startswith(("ADV #", "EVT #")) and re.match(r"\d+ / \d+$", s["title_right"]), s["title_right"]
    at, n = (int(x) for x in s["title_right"].split(" / "))
    assert at == n and n > 10, s["title_right"]                         # nothing dropped meanwhile
    app.press("Esc").advance(1)
    s = app.screen
    at, n = (int(x) for x in s["title_right"].split(" / "))
    assert at == n and n > 10 and ("▲", "follow") in bar(s), (s["title_right"], s["keybar"])
    shot(app, "packets-held")
    app.press("▲").advance(2)                                           # follow: the ring goes on
    s = app.screen
    at, n = (int(x) for x in s["title_right"].split(" / "))
    assert at == n and ("▲", "pause") in bar(s), (s["title_right"], s["keybar"])
    app.press("Up", "Up", "Up", "Up", "Up").advance(8)                  # off the newest
    s = app.screen
    at, n = (int(x) for x in s["title_right"].split(" / "))
    assert at == 1 and n > 5 and ("▲", "follow") in bar(s), (s["title_right"], s["keybar"])   # the oldest, held
    live_check(app)


def test_follow_and_save_packets(ctl, tmp_path):
    """■ Follow this device on a packet: its packets, live; ■ Save these packets…: the list as it is, a pcapng
    beside the recordings that holds exactly those packets."""
    app = bleak(tmp_path, ctl.path)
    app.advance(3)
    menu(app, "All packets").advance(1)
    app.type("SCAN_RSP B8").advance(0.5)
    menu(app, "Follow this device").advance(1)
    s = app.screen
    assert s["settings"]["pf_dev"] == "B8:F6:53:2C:91:4E" and s["eyebrow"] == "JBL FLIP 6 › PACKETS · LIVE", s
    assert ("▲", "pause") in bar(s), s["keybar"]
    app.press("▲").advance(0.3)
    menu(app, "Save these packets…")
    p = app.screen["popup"]
    assert p["kind"] == "text" and p["text"].startswith("packets-") and p["enter"] == "save", p
    app.press(*["Backspace"] * 30).type("hil-saved").press("Enter").advance(0.5)
    s = app.screen                                                     # (the one look after the save: each runs it again)
    m = re.match(r"Saved (\d+) packets as hil-saved\.pcapng$", s["message"] or "")
    assert m and int(m.group(1)) == int(s["title_right"].split(" / ")[1]) > 2, (s["message"], s["title_right"])
    n = int(m.group(1))
    path = next(os.path.join(d, f) for d, _, fs in os.walk(tmp_path) for f in fs if f == "hil-saved.pcapng")
    data = open(path, "rb").read()
    assert data[:4] == b"\x0a\x0d\x0d\x0a" and data[28 + 8] == 201, data[:40]
    at, blocks = 48, 0
    while at < len(data):
        kind, size = struct.unpack_from("<II", data, at)
        assert kind == 6 and b"\x4e\x91\x2c\x53\xf6\xb8" in data[at:at + size], (kind, data[at:at + size])
        at += size
        blocks += 1
    assert blocks == n, (blocks, n)
    live_check(app)


def test_packet_help(ctl, tmp_path):
    """◆ on a packet explains what it is and does and the field in focus, and scrolls when that is taller
    than the screen; on the packet list it explains the packet in focus."""
    app = bleak(tmp_path, ctl.path)
    app.advance(3)
    menu(app, "All packets").advance(1)
    app.press("◆").advance(0.3)
    p = app.screen["popup"]
    assert p["kind"] == "help" and p["notes"][0][0] == "THE PACKET IN FOCUS", p
    assert "HCI" in p["notes"][0][1], p["notes"]
    app.press("Esc").type("ADV_IND B8").advance(0.5)
    app.press("Enter", "◆").advance(0.3)
    p = app.screen["popup"]
    assert [h for h, _ in p["notes"]] == ["THIS PACKET", "THE FIELD IN FOCUS · PACKET TYPE"], p["notes"]
    assert "ADV_IND: connectable and scannable" in p["notes"][0][1], p["notes"][0]
    assert "It does not go over the air" in p["notes"][1][1], p["notes"][1]
    shot(app, "packet-help")
    app.press(*["Down"] * 10).advance(0.3)                              # it scrolls
    p = app.screen["popup"]
    assert p["scroll"] > 0, p["scroll"]
    shot(app, "packet-help-scrolled")
    app.press("Esc", "Down", "Down", "Down", "Down", "Down", "Down").advance(0.3)   # the address type
    s = app.screen
    assert s["rows"][s["focus"]]["label"].strip() == "Address type", s["focus"]
    app.press("◆").advance(0.3)
    p = app.screen["popup"]
    assert p["notes"][1][0] == "THE FIELD IN FOCUS · ADDRESS TYPE", p["notes"]
    assert "A public address: given out by the maker" in p["notes"][1][1], p["notes"][1]
    live_check(app)


def test_settings(ctl, tmp_path):
    """♣: the eight settings; a controller without extended scanning keeps 1M when Coded is asked
    for, and Radio time starts the scan again with its window."""
    app = bleak(tmp_path, ctl.path)
    app.advance(2)
    app.press("♣")
    s = app.screen
    assert labels(s) == ["Scan type", "PHY", "Radio time", "Hide weaker than", "Forget devices after",
                         "Follow address changes", "Alert sound", "Hunt sound"], labels(s)
    assert field(s, "Hide weaker than")["value"] == "-100 dBm", s["rows"]
    shot(app, "settings")
    app.press("Down", "Enter", "Down", "Enter").advance(1)          # PHY: 1M + Coded
    app.press("Down", "Enter", "Down", "Enter").advance(1.5)        # Radio time: Continuous
    s = app.screen
    assert s["settings"]["phy"] == "coded" and s["settings"]["radio"] == "continuous", s["settings"]
    assert any("no extended scanning: 1M only" in l for l in s["log"]), s["log"]
    assert sum("→ LE Set Scan Parameters" in l for l in s["log"]) >= 3, s["log"]
    assert 0x2041 not in ctl.ops, [hex(o) for o in ctl.ops]
    app.press("Esc").advance(1.2)
    s = app.screen
    assert s["eyebrow"] == "ACTIVE SCAN · 1M · 7 DEVICES", s["eyebrow"]
    live_check(app)


def test_coded_on_an_extended_controller(tmp_path):
    c = Controller(str(tmp_path / "hci.sock"), devices(), extended=True).start()
    try:
        app = bleak(tmp_path, c.path, settings={"phy": "coded"})
        app.advance(3)
        s = app.screen
        assert s["eyebrow"] == "ACTIVE SCAN · 1M + CODED · 7 DEVICES", s["eyebrow"]
        assert 0x2041 in c.ops and 0x2042 in c.ops, [hex(o) for o in c.ops]
        assert labels(s)[0] == "JBL Flip 6", labels(s)
    finally:
        c.stop()


BASE = bytes.fromhex("29 16 51 18 40 9C 00 01 02 06 00 00 00 00 0A 02 01 08 02 02 01 03 04 64 00 00 "
                     "01 06 05 03 01 00 00 00 02 06 05 03 02 00 00 00")
BIGINFO = bytes.fromhex("02 04 08 00 01 00 02 64 00 10 27 00 64 00 02 00 00")   # 2 BISes, 10 ms, open


def test_periodic_advertising(tmp_path):
    """An extended advertiser with periodic advertising (an Auracast broadcast, as the badge's own sends it):
    Overview shows its rhythm; ■ › Follow periodic advertising asks the controller for the train (Create Sync
    with its address and set), then shows the BASE that comes in parts and the BIGInfo in words; the train
    lost, followed again, and Stop ends the sync."""
    pa = Periodic(BASE, interval=8, sid=3, biginfo=BIGINFO, chunk=20, stop_after=4)
    devs = [Device("C2:00:00:00:00:01", ad((1, b"\x06"), (0x16, u16(0x1852) + b"\x34\x12\x00"), (0x30, b"Badge")),
                   addr_type=1, rssi=-50, periodic=pa)]
    c = Controller(str(tmp_path / "hci.sock"), devs, extended=True).start()
    try:
        app = bleak(tmp_path, c.path)
        app.advance(2.5)
        app.press("Enter").advance(0.5)
        s = app.screen
        assert 0x2041 in c.ops, [hex(o) for o in c.ops]     # extended scanning without Coded asked
        assert "PERIODIC ADVERTISING" in labels(s), labels(s)
        assert field(s, "Rhythm")["value"] == "every 10.00 ms", field(s, "Rhythm")
        menu(app, "Follow periodic advertising").advance(1.5)
        s = app.screen
        assert c.syncs and c.syncs[0][:9] == bytes([0, 3, 1]) + addr_bytes("C2:00:00:00:00:01"), c.syncs
        assert field(s, "Following")["value"].endswith("reports · -52 dBm"), field(s, "Following")
        assert field(s, "Data")["value"] == "42 bytes", field(s, "Data")       # three parts put together
        assert field(s, "Codec")["value"] == "LC3 · 2 BISes", labels(s)
        assert field(s, "Octets per frame")["value"] == "100 · 80 kbit/s", field(s, "Octets per frame")
        assert field(s, "BIS 2")["value"] == "front right", field(s, "BIS 2")
        assert field(s, "Broadcast group")["value"] == "2 BISes · 10.00 ms · open", field(s, "Broadcast group")
        shot(app, "periodic")
        app.advance(4)
        assert field(app.screen, "Following")["value"] == "lost", field(app.screen, "Following")
        menu(app, "Stop following periodic advertising")
        menu(app, "Follow periodic advertising").advance(3)            # the controller's time is wall time
        s = app.screen
        assert field(s, "Codec"), (labels(s), s["log"][-10:])            # each screen read replays the run
        menu(app, "Stop following periodic advertising")
        s = app.screen
        assert 0x2046 in c.ops, [hex(o) for o in c.ops]
        assert not field(s, "Following") and field(s, "Rhythm"), labels(s)
        live_check(app)
    finally:
        c.stop()


def test_pause_while_connected(ctl, tmp_path):
    """The logo key while GATT is open: BLEak lets go of the controller, and back from the pause
    it is on the device's screen, scanning again, with the gap in its log."""
    app = bleak(tmp_path, ctl.path)
    app.env["SBSIM_PAUSE"] = "9000:3000"
    app.advance(2.5)
    app.press("Enter").advance(0.5).press("▲").advance(5)
    s = app.screen
    assert s["title"] == "GATT", (s["title"], s.get("busy"), s["popup"], s["log"][-8:])
    app.advance(6)                                  # paused at 9 s for 3 s, then 2 s more
    s = app.screen
    assert s["title"] == "JBL Flip 6" and s["popup"] is None, s
    assert any("BLEak paused at" in l for l in s["log"]), s["log"]
    assert any("a gap in the scan" in l for l in s["log"]), s["log"]
    assert any("LE Set Scan Enable · 0x00" in l for l in s["log"][-4:]), s["log"][-6:]
    assert app.report["paused"] >= 1, app.report
