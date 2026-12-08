"""The flashlight on this computer under sbsim (whyos_testing.PyApp):

    python3 -m pytest tests       (needs WhyOS's sdk/tools/micropython-sbsim.sh)
"""
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "sdk", "testing"))
from whyos_testing import PyApp, RED  # noqa: E402

MAIN = os.path.join(HERE, "..", "main.py")


def test_the_flashlight_in_python(tmp_path):
    app = PyApp(MAIN, "flashlight", tmp=tmp_path)
    s = app.screen
    assert s["kind"] == "colour" and s["keybar"][0] == ["#1", "White 100%"] and app.backlight is None
    app.advance(2).press("✕")
    assert app.screen["colour"] == "#ff0000" and app.backlight == 80 and app.settings == {"mode": "2"}
    assert app.pixels == bytes(RED) * (720 * 720)
    app.press("Right", "Right")
    assert app.screen["colour"] == "#ffffff" and app.backlight == 30
    app.press("◆")
    keys = app.screen["popup"]["keys"]
    assert ["#3", "Red at full brightness"] in keys and ["↑↓←→", "Step through the modes"] in keys
    app.press("Esc", "Esc")
    assert app.closed and app.report["status"] == 0
    app.check()


def test_the_python_flashlight_keeps_its_mode(tmp_path):
    again = PyApp(MAIN, "flashlight", tmp=tmp_path, settings={"mode": "2"})
    assert again.screen["colour"] == "#ff0000"
    assert again.advance(600).report["touches"] > 100
