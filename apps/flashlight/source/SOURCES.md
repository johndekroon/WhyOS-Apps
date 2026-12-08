# Corresponding source: Flashlight

The flashlight is our own program, written in Python on the WhyOS SDK's
module `whyos`, which the store's MicroPython has built in. The files are
copied from WhyOS at commit `5de569d`:

| File | What |
|---|---|
| `main.py` | the app (WhyOS `sdk/python/examples/flashlight.py`): its colour screen, the modes and their keys |
| `tests/` | its tests (`test_flashlight.py`, from WhyOS `sdk/python/tests/test_module.py`) |
| `app.conf` | the menu entry of the hand-installed app (the store writes its own) |
| `sdk/testing/` | the SDK's test framework, which runs the app under the sandbox's simulation |
| `sdk/python/README.md` | the guide to the module `whyos` |

Nothing is built: the package holds `main.py`, and the app runs it with
MicroPython (the package `micropython`, `requires.apps`). In WhyOS's layout,
`python3 -m pytest sdk/python/tests` tests it with a MicroPython for the
host (`sdk/tools/micropython-sbsim.sh`).
