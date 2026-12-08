"""SDRunk (spurious.c) under sbsim, against a stand-in for sdrd and the C6's ESP-SDR
(WhyOS sdr/tests/fakesdr.py) on a Unix socket, in real time: the question before the radio goes
off, starting, the spectrum and waterfall, tuning and zoom, the settings that reach the radio,
recording, the list of recordings, playing one back, an I/Q burst, a pause. Its logic without the
screen: unit/test_logic.c. On the badge: Tools/usb/hil/test_hil_spurious.py.

    python3 -m pytest -q sdapps/spurious/tests
"""
import os
import re
import struct
import sys
import time

import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
APP = os.path.normpath(os.path.join(HERE, ".."))
WHYOS = os.path.normpath(os.path.join(APP, "..", ".."))
sys.path.insert(0, os.path.join(WHYOS, "sdk", "testing"))
sys.path.insert(0, os.path.join(WHYOS, "sdr", "tests"))

import whyos_testing  # noqa: E402
from whyos_testing import App  # noqa: E402
import fakesdr  # noqa: E402

SOURCES = [os.path.join(APP, f) for f in ("spurious.c", "view.c", "engine.c", "store.c")]
DATA = "/mnt/sd/badge/appdata/spurious"
SHOTS = os.environ.get("SHOTS")
VOID = (0x0A, 0x0A, 0x14)


@pytest.fixture
def radio(tmp_path):
    path = str(tmp_path / "sdrd.sock")
    log = str(tmp_path / "c6.log")
    fakesdr.start_socket_thread(path, sdrd=True, log=log)
    return path, log


def spurious(tmp_path, sock, settings=None, files=None, args=None):
    env = {"PERMISSIONS": "sdr", "SBSIM_REALTIME": "1", "SPURIOUS_SDRD": sock}
    app = App(SOURCES, "spurious", tmp_path, settings=settings, files=files, env=env)
    if args:
        app.args = list(args)
    return app


def commands(log, app=None):
    """What the C6 was asked on the last connection; none when nothing connected. With app: after
    a run to where the test is (runs are lazy)."""
    if app is not None:
        app.report
    if not os.path.exists(log):
        return []
    with open(log) as f:
        return [l.strip() for l in f]


def shot(app, name):
    if SHOTS:
        os.makedirs(SHOTS, exist_ok=True)
        app.shot(os.path.join(SHOTS, name + ".png"))


def live_check(app):
    r = app.report
    assert r["refused"] == [] and r["ioctls_refused"] == 0, r["refused"]
    assert r["torn"] == 0, r.get("first_torn")


def near(a, b, d=24):
    return all(abs(x - y) <= d for x, y in zip(a, b))


def listening(app):
    """Past the question: Start listening, and the radio is up."""
    app.press("Down", "Enter")
    app.advance(3)
    return app


def test_logic(tmp_path):
    out = whyos_testing.unit(os.path.join(HERE, "unit", "test_logic.c"),
                             [os.path.join(APP, f) for f in ("view.c", "engine.c", "store.c")], tmp_path,
                             flags=())
    assert out.strip().endswith("0 of 13 failed"), out


def test_name_and_icon():
    """The menu lists it as SDRunk with the bottle, an icon the menu knows (home.c icon_named)."""
    with open(os.path.join(APP, "app.conf")) as f:
        conf = f.read()
    assert re.search(r'^NAME="SDRunk"$', conf, re.M)
    icon = re.search(r"^ICON=(\w+)$", conf, re.M).group(1)
    assert icon == "bottle"
    with open(os.path.join(WHYOS, "patches", "buildroot", "overlay-src", "home.c")) as f:
        home = f.read()
    table = re.search(r"icon_named\(const char \*name\)\n\{(.*?)\};", home, re.S).group(1)
    assert '{ "%s", &r_%s }' % (icon, icon) in table
    with open(os.path.join(WHYOS, "libwb", "wb_assets.h")) as f:
        assert "static const struct wb_icon r_%s = { 26, 26," % icon in f.read()


def test_asks_first_with_cancel_focused(tmp_path, radio):
    app = spurious(tmp_path, radio[0])
    s = app.screen
    assert s["popup"]["kind"] == "ask"
    assert s["popup"]["title"] == "Wi-Fi, Bluetooth and LoRa go off"
    assert s["popup"]["items"] == ["Cancel", "Start listening"]
    assert s["popup"]["focus"] == 0
    shot(app, "ask")
    app.press("Enter")
    # Cancel: the app stays, the radio off (B5)
    s = app.screen
    assert not app.closed and s["popup"] is None
    assert s["keybar"][0] == ["Enter", "listen"] and s["keybar"][-1] == ["Esc", "close"], s["keybar"]
    assert "▲" not in dict(s["keybar"]) and "#2" not in dict(s["keybar"]), s["keybar"]
    shot(app, "radio-off")
    app.press("■")
    assert [l.split("\t")[0] for l in app.screen["popup"]["items"]] == ["Recordings…"], app.screen["popup"]
    app.press("Esc", "Enter")                 # Enter asks again
    assert app.screen["popup"]["title"] == "Wi-Fi, Bluetooth and LoRa go off"
    app.press("Enter")
    assert commands(radio[1], app) == []     # the radio was never asked
    app.check()
    app.press("Esc")
    assert app.closed


def test_no_question_when_switched_off(tmp_path, radio):
    app = spurious(tmp_path, radio[0], settings={"ask": "0"})
    app.advance(3)
    s = app.screen
    assert s["popup"] is None
    assert "Radio ready" in s["log"]
    live_check(app)


def test_listens_and_draws(tmp_path, radio):
    app = listening(spurious(tmp_path, radio[0]))
    s = app.screen
    assert s["kind"] == "canvas" and s["title"] == "Spectrum"
    assert "Radio ready" in s["log"]
    assert [k for k, w in s["keybar"]][:4] == ["Enter", "#1", "#2", "#3"]
    assert dict(s["keybar"])["#2"] == "hold" and dict(s["keybar"])["#3"] == "rec"
    cmds = commands(radio[1], app)
    # the band: three tunings, a spectrum run each
    for mhz in (2414, 2442, 2470):
        assert "FREQ %d" % mhz in cmds, cmds
    assert any(c.startswith("SPEC 150 1 1 1 1 1024") for c in cmds), cmds
    px = app.pixels
    # the waterfall has rows (not the console's colour everywhere) and the line is drawn
    wf = [whyos_testing.sbsim.pixel(px, x, 380) for x in range(70, 690, 7)]
    assert any(not near(p, (6, 6, 13), 6) for p in wf), wf
    line = [whyos_testing.sbsim.pixel(px, x, y) for x in range(70, 690, 9) for y in range(166, 337, 2)]
    assert any(near(p, (0x61, 0xF2, 0xFF), 30) for p in line)
    shot(app, "live-band")
    live_check(app)


def test_zoom_and_tune(tmp_path, radio):
    app = listening(spurious(tmp_path, radio[0]))
    app.press("Up")                     # the band -> 40 MHz around the marker (2437)
    app.advance(2)
    cmds = commands(radio[1], app)
    assert "FREQ 2437" in cmds, cmds
    assert any(c.startswith("SPEC 300 ") for c in cmds), cmds
    shot(app, "live-40")
    app.press("■")
    s = app.screen
    assert s["popup"]["kind"] == "menu"
    labels = s["popup"]["items"]
    assert labels == ["Tune to…", "Go to a channel…", "Recordings…", "Save screenshot", "Save I/Q burst",
                      "Clear the waterfall"]
    app.press("Enter")                  # Tune to…
    s = app.screen
    assert s["popup"]["kind"] == "text" and s["popup"]["title"] == "Tune to"
    app.press("Backspace", "Backspace", "Backspace", "Backspace")
    app.type("1500")
    app.press("Enter")
    assert app.screen["popup"]["error"] == "The badge radio tunes from 1900 to 2850 MHz."
    for _ in range(4):
        app.press("Backspace")
    app.type("2462")
    app.press("Enter")
    app.advance(2)
    assert app.screen["popup"] is None
    assert "FREQ 2462" in commands(radio[1], app)
    live_check(app)


def test_go_to_a_channel(tmp_path, radio):
    app = listening(spurious(tmp_path, radio[0]))
    app.press("■", "Down", "Enter")
    s = app.screen
    assert s["title"] == "Go to a channel" and s["eyebrow"] == "OPTIONS ›"
    labels = [r["label"] for r in s["rows"]]
    assert labels[0] == "WI-FI" and "Wi-Fi 6" in labels and "BLE 38" in labels and "Zigbee 26" in labels
    assert len([l for l in labels if l.startswith(("Wi-Fi", "BLE", "Zigbee"))]) == 13 + 3 + 16
    assert labels[s["focus"]] == "Wi-Fi 1", s["focus"]     # on a channel, not on its heading
    app.type("ble 38")
    s = app.screen
    assert [r["label"] for r in s["rows"]] == ["BLE 38"]
    assert s["rows"][0]["value"] == "2 426 MHz"
    app.press("Enter")
    app.advance(2)
    assert app.screen["title"] == "Spectrum"
    assert "FREQ 2426" in commands(radio[1], app)
    live_check(app)


def test_settings_reach_the_radio(tmp_path, radio):
    app = listening(spurious(tmp_path, radio[0], settings={"gain": "manual", "step": "33", "bins": "2048",
                                                           "dc": "0"}))
    cmds = commands(radio[1], app)
    assert "GAIN MANUAL 33" in cmds and "DC 0" in cmds, cmds
    assert any(c.endswith(" 1 2048") and c.startswith("SPEC") for c in cmds), cmds
    app.press("♣")
    s = app.screen
    assert s["title"] == "Settings"
    labels = [r["label"] for r in s["rows"]]
    assert labels == ["Gain", "Manual gain step", "Resolution", "Smoothing", "Waterfall", "Channel markers",
                      "Peak line", "Suppress the center spike", "Ask before the radio goes off"]
    live_check(app)


def test_band_fixes_its_gain(tmp_path, radio):
    app = listening(spurious(tmp_path, radio[0]))
    app.advance(2)
    cmds = commands(radio[1], app)
    # automatic for one sweep, then the lowest of the three, fixed (D10)
    assert "GAIN HARDWARE" in cmds and "GAIN MANUAL 42" in cmds, cmds
    assert cmds.index("GAIN HARDWARE") < cmds.index("GAIN MANUAL 42")
    live_check(app)


def test_hold(tmp_path, radio):
    app = listening(spurious(tmp_path, radio[0]))
    app.press("▲")
    s = app.screen
    assert dict(s["keybar"])["#2"] == "resume"
    app.advance(1.5)
    assert dict(app.screen["keybar"])["#2"] == "resume"
    app.press("▲")
    assert dict(app.screen["keybar"])["#2"] == "hold"
    live_check(app)


def test_record_list_and_play(tmp_path, radio):
    app = listening(spurious(tmp_path, radio[0], settings={"wf": "10"}))
    app.press("✕")
    assert dict(app.screen["keybar"])["#3"] == "stop"
    app.advance(3)
    app.press("✕")
    s = app.screen
    assert dict(s["keybar"])["#3"] == "rec"
    assert any(l.startswith("Recording saved: ") for l in s["log"]), s["log"]
    rec_dir = app.path(DATA + "/recordings")
    files = [f for f in os.listdir(rec_dir) if f.endswith(".spur")]
    assert len(files) == 1
    size = os.path.getsize(os.path.join(rec_dir, files[0]))
    assert size > 64 + 10 * 648 and (size - 64) % 648 == 0
    app.press("■", "Down", "Down", "Enter")   # Recordings…
    s = app.screen
    assert s["title"] == "Recordings" and s["title_right"] == "1 recording"
    assert s["rows"][0]["sub"].startswith("2 400–2 484 MHz · ")
    app.press("Enter")
    s = app.screen
    assert s["title"] == "Recording" and s["eyebrow"].startswith("RECORDING › ")
    assert dict(s["keybar"])["#2"] in ("pause", "play")
    shot(app, "playback")
    app.press("Esc")
    assert app.screen["title"] == "Recordings"
    live_check(app)


def test_pause_gives_the_radio_back(tmp_path, radio):
    app = spurious(tmp_path, radio[0], settings={"ask": "0"})
    app.env["SBSIM_PAUSE"] = "4000:3000"
    app.advance(5)
    # paused at 4 s: the connection went (sdrd gives the C6 back); back at 7 s, it starts again
    app.advance(4)
    s = app.screen
    assert s["log"].count("Radio ready") >= 2, s["log"]
    live_check(app)


def test_no_radio_service(tmp_path):
    app = spurious(tmp_path, str(tmp_path / "none.sock"), settings={"ask": "0"})
    app.advance(1)
    s = app.screen
    assert "Radio: The radio service is not running." in s["log"]
    assert s["keybar"][0] == ["Enter", "try again"] and "#2" not in dict(s["keybar"]), s["keybar"]
    shot(app, "failed")
    app.press("Esc")
    assert app.closed
    app.check()


def test_iq_burst(tmp_path, radio):
    app = listening(spurious(tmp_path, radio[0]))
    app.press("■", "Down", "Down", "Down", "Down", "Enter")
    app.advance(2)
    assert "CAP16 16380 1" in commands(radio[1], app)
    iq = app.path(DATA + "/iq")
    names = sorted(os.listdir(iq))
    assert len(names) == 2 and names[0].endswith(".cs8") and names[1].endswith(".sigmf-meta")
    assert os.path.getsize(os.path.join(iq, names[0])) == 16380 * 2
    with open(os.path.join(iq, names[1])) as f:
        meta = f.read()
    assert '"core:datatype": "ci8"' in meta and '"core:sample_rate": 40000000' in meta
    live_check(app)


def test_iq_burst_lost_once_is_asked_again(tmp_path, radio, monkeypatch):
    """A burst cut short on the line (an overrun on the badge's UART) is asked again and saved."""
    monkeypatch.setattr(fakesdr, "CUT_CAPTURES", 1)
    app = listening(spurious(tmp_path, radio[0]))
    app.press("■", "Down", "Down", "Down", "Down", "Enter")
    app.advance(6)
    assert commands(radio[1], app).count("CAP16 16380 1") == 2
    assert any(l.startswith("Lost on the line, going on after: CAP16") for l in app.screen["log"])
    names = sorted(os.listdir(app.path(DATA + "/iq")))
    assert len(names) == 2 and os.path.getsize(os.path.join(app.path(DATA + "/iq"), names[0])) == 16380 * 2
    live_check(app)


def test_iq_burst_lost_three_times_says_so(tmp_path, radio, monkeypatch):
    monkeypatch.setattr(fakesdr, "CUT_CAPTURES", 3)
    app = listening(spurious(tmp_path, radio[0]))
    app.press("■", "Down", "Down", "Down", "Down", "Enter")
    app.advance(12)
    assert commands(radio[1], app).count("CAP16 16380 1") == 3
    assert "The I/Q burst did not come whole three times" in app.screen["log"]   # and the message
    assert not os.path.exists(app.path(DATA + "/iq")) or not os.listdir(app.path(DATA + "/iq"))
    live_check(app)


def test_screenshot(tmp_path, radio):
    app = listening(spurious(tmp_path, radio[0]))
    app.press("■", "Down", "Down", "Down", "Enter")
    app.advance(1)
    d = app.path(DATA + "/snapshots")
    names = sorted(os.listdir(d))
    assert [n[-4:] for n in names] == [".csv", ".png"]
    with open(os.path.join(d, names[1]), "rb") as f:
        png = f.read()
    assert png[:8] == b"\x89PNG\r\n\x1a\n"
    import zlib
    assert struct.unpack(">II", png[16:24]) == (720, 616)
    idat = png[png.index(b"IDAT") + 4:png.index(b"IEND") - 8]
    assert len(zlib.decompress(idat)) == 616 * (1 + 720 * 3)
    with open(os.path.join(d, names[0])) as f:
        rows = f.read().splitlines()
    assert rows[0] == "MHz,dBFS,peak dBFS" and len(rows) == 633
    live_check(app)


# ---- playback from Files: no radio, deterministic --------------------------------------------

def spur_file(rows=40, lo=2400000, hi=2484000, start=1764544920):
    head = b"SPUR1\n\0\0" + struct.pack("<IIIIii", 632, start, rows, (rows - 1) * 100, lo, hi)
    head += b"\0" * (64 - len(head))
    body = b""
    for r in range(rows):
        cols = bytes(150 if 280 < c < 360 and r % 4 < 2 else 60 + (c * 7 + r) % 9 for c in range(632))
        body += struct.pack("<IiiBBH", r * 100, lo, hi, 255, 0, 0) + cols
    return head + body


def test_files_opens_a_recording_without_the_radio(tmp_path):
    path = DATA + "/recordings/kitchen.spur"
    app = App(SOURCES, "spurious", tmp_path, files={path: spur_file()}, env={"PERMISSIONS": "sdr"})
    app.args = [path]
    s = app.screen
    assert s["title"] == "Recording" and s["popup"] is None     # no question: no radio
    assert dict(s["keybar"])["#2"] == "pause"
    assert s["keybar"][-1] == ["Esc", "close"]
    app.advance(5)
    assert dict(app.screen["keybar"])["#2"] == "play"          # it ended
    px = app.pixels
    # 45 dB over the floor: near the top of the waterfall's ramp (yellow to white), the floor dark
    hi, lo = whyos_testing.sbsim.pixel(px, 64 + 320, 378), whyos_testing.sbsim.pixel(px, 64 + 100, 378)
    assert sum(hi) > 600 and sum(lo) < 200, (hi, lo)
    shot(app, "files-playback")
    app.press("▲")
    assert dict(app.screen["keybar"])["#2"] == "pause"
    app.press("Esc")
    assert app.closed


def test_playback_keys_draw_in_bands_as_whole(tmp_path):
    # short: check() plays everything again drawn whole, a second of the simulation a frame
    path = DATA + "/recordings/short.spur"
    app = App(SOURCES, "spurious", tmp_path, files={path: spur_file(rows=6)}, env={"PERMISSIONS": "sdr"})
    app.args = [path]
    app.press("▲", "Fn+Left", "Up", "Right", "Right")
    assert app.screen["title"] == "Recording"
    app.check()
