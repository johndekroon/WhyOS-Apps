"""The Python module zigbee (sdapps/micropython/modules/zigbee.py) against
zigbeed on the simulated radio, under MicroPython and under CPython.

    MICROPYTHON=~/mpy-host/src/ports/unix/build-standard/micropython \
        python3 -m pytest -q test/test_python.py

Without MICROPYTHON only CPython runs. A lamp joins first; py_check.py then
uses the module the way a script would.
"""
import json
import os
import subprocess

import pytest

from sim import Device, Sim
from test_zigbeed import LAMP_EXT, start, stop

HERE = os.path.dirname(os.path.abspath(__file__))
MODULES = os.path.join(HERE, "..", "..", "sdapps", "micropython", "modules")

INTERPRETERS = [("cpython", ["python3"])]
if os.environ.get("MICROPYTHON"):
    INTERPRETERS.insert(0, ("micropython", [os.environ["MICROPYTHON"]]))


@pytest.fixture(scope="module")
def net(tmp_path_factory):
    tmp = str(tmp_path_factory.mktemp("zbpy"))
    sim = Sim(tmp)
    lamp = Device(sim, "lamp", LAMP_EXT, router=True)
    sim.ether.link("badge", "lamp")
    p, c = start(sim, tmp)
    sim.run_for(3, until=lambda: c.ok("network")["formed"])
    c.ok("subscribe", events=["device"])
    c.ok("permit_join", seconds=60)
    lamp.join()
    c.wait_event(lambda e: e["event"] == "device" and e["what"] == "interviewed", timeout=15)
    c.ok("rename", device="0x%04x" % lamp.nwk, name="Lamp")
    yield {"sim": sim, "lamp": lamp, "p": p, "tmp": tmp, "c": c}
    stop(sim, p)


@pytest.mark.parametrize("name,cmd", INTERPRETERS, ids=[i[0] for i in INTERPRETERS])
def test_module(net, name, cmd):
    sim, lamp, tmp = net["sim"], net["lamp"], net["tmp"]
    env = dict(os.environ, ZIGBEED_SOCK=os.path.join(tmp, "zb.sock"), MICROPYPATH=MODULES + ":.frozen",
               PYTHONPATH=MODULES)
    lamp.received.clear()
    proc = subprocess.Popen(cmd + [os.path.join(HERE, "py_check.py")], env=env, stdout=subprocess.PIPE,
                            stderr=subprocess.PIPE)

    # the lamp's own button: a Toggle to the badge every half second
    def press():
        if proc.poll() is None:
            lamp.zcl_send(0x0006, 0x01, 0x02, b"")
            sim.sched(0.5, press)
    sim.sched(1.0, press)
    sim.run_for(60, until=lambda: proc.poll() is not None)
    out, err = proc.communicate(timeout=5)
    assert proc.returncode == 0, err.decode()[-2000:]
    r = json.loads(out.decode().strip().splitlines()[-1])

    assert r["channel"] == 15 and r["permit"] == 30
    assert r["models"] == ["SimLamp"]
    assert r["read"] == {"on_off": True}
    assert r["basic"] == {"manufacturer": "WhyOS test", "model": "SimLamp", "sw_build": None}
    assert r["renamed"] == ["Kitchen lamp", "Kitchen"]
    assert r["events"] == {"report": False, "command": "Toggle"}, r["events"]
    assert r["state"]["on"] is False and r["state"]["level"] == 25 and r["state"]["color_temp"] == 4000, r["state"]
    assert r["identify"] == {"status": 0}
    assert (0x0003, 0x00, b"\x03\x00") in lamp.received
    assert r["error"] == "no such device"
    assert r["frames"] == 20 and r["layers"] == ["MAC", "NWK"]
    assert r["active_ep"] == [0, (lamp.nwk & 0xff), lamp.nwk >> 8, 1, 1]
    assert r["scan"] == list(range(11, 27))
    assert r["discover"] == [[15, True]], r["discover"]
    assert r["listen"] == "listen" and r["after"] == "network"
    # back as it was, for the next interpreter
    net["c"].ok("set", device="Kitchen lamp", name="Lamp", room="")
