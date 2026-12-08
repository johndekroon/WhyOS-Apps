"""zigbeed on a simulated radio, with simulated devices (sim.py).

    make test        (python3 -m pytest -q test/test_zigbeed.py)

A network forms on the quietest channel; a lamp (a router) joins the
badge, gets its own link key and is interviewed; it is switched and dimmed
and its reports come in; a sleeping sensor joins through the lamp (Update
Device, the key through a tunnel, polling) and is reached over a source
route; names and rooms are kept across a restart of zigbeed, which goes on
with higher frame counters; the traffic view decodes the frames; a device
is removed. ZIGBEED=path picks the binary (default build-host/zigbeed).
"""
import json
import os
import socket
import subprocess
import time

import pytest

from sim import Device, Sim

HERE = os.path.dirname(os.path.abspath(__file__))
ZIGBEED = os.environ.get("ZIGBEED", os.path.join(HERE, "..", "build-host", "zigbeed"))

LAMP_EXT = bytes.fromhex("842e14fffe3a91c7")[::-1]
SENSOR_EXT = bytes.fromhex("00158d00047b10e2")[::-1]


class Client:
    def __init__(self, sim, path):
        self.sim = sim
        self.s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        for _ in range(100):
            try:
                self.s.connect(path)
                break
            except (FileNotFoundError, ConnectionRefusedError):
                sim.run_for(0.05)
        self.s.setblocking(False)
        self.buf = b""
        self.replies = {}
        self.events = []
        self.next = 1

    def pump(self):
        try:
            while True:
                d = self.s.recv(65536)
                if not d:
                    break
                self.buf += d
        except BlockingIOError:
            pass
        while b"\n" in self.buf:
            line, self.buf = self.buf.split(b"\n", 1)
            msg = json.loads(line)
            if "event" in msg:
                self.events.append(msg)
            else:
                self.replies[msg["id"]] = msg
        return False

    def call(self, cmd, timeout=10, **kw):
        i = self.next
        self.next += 1
        self.s.sendall((json.dumps(dict(kw, id=i, cmd=cmd)) + "\n").encode())
        self.sim.run_for(timeout, until=lambda: self.pump() or i in self.replies)
        assert i in self.replies, f"no reply to {cmd}"
        return self.replies.pop(i)

    def ok(self, cmd, timeout=10, **kw):
        r = self.call(cmd, timeout, **kw)
        assert r["ok"], f"{cmd}: {r}"
        return r.get("result")

    def wait_event(self, pred, timeout=10):
        def found():
            self.pump()
            return any(pred(e) for e in self.events)
        self.sim.run_for(timeout, until=found)
        for e in self.events:
            if pred(e):
                self.events.remove(e)
                return e
        raise AssertionError("event not seen")


def start(sim, tmp):
    log = open(os.path.join(tmp, "zigbeed.log"), "a")
    p = subprocess.Popen([ZIGBEED, "-r", sim.c6.path, "-s", os.path.join(tmp, "zb.sock"), "-d",
                          os.path.join(tmp, "data"), "-v"], stdout=log, stderr=log)
    c = Client(sim, os.path.join(tmp, "zb.sock"))
    return p, c


def zbctl(net, *args):
    """zbctl against zigbeed while the radio runs; returns (status, stdout)."""
    tool = os.path.join(os.path.dirname(ZIGBEED), "zbctl")
    p = subprocess.Popen([tool, "-s", os.path.join(net["tmp"], "zb.sock"), *args], stdout=subprocess.PIPE,
                         stderr=subprocess.PIPE)
    net["sim"].run_for(20, until=lambda: p.poll() is not None)
    out, err = p.communicate(timeout=5)
    return p.returncode, out.decode() + err.decode()


def stop(sim, p):
    p.terminate()
    for _ in range(100):
        if p.poll() is not None:
            break
        sim.run_for(0.05)
    assert p.returncode == 0


@pytest.fixture(scope="module")
def net(tmp_path_factory):
    tmp = str(tmp_path_factory.mktemp("zb"))
    sim = Sim(tmp)
    lamp = Device(sim, "lamp", LAMP_EXT, router=True)
    sensor = Device(sim, "sensor", SENSOR_EXT, router=False, clusters=(0x0000, 0x0001, 0x0003, 0x0402),
                    model="SimSensor", poll_s=0.3)
    sim.ether.link("badge", "lamp")
    sim.ether.link("lamp", "sensor")    # the sensor is out of the badge's reach
    p, c = start(sim, tmp)
    st = {"sim": sim, "lamp": lamp, "sensor": sensor, "p": p, "c": c, "tmp": tmp}
    yield st
    if st["p"].poll() is None:
        st["p"].terminate()
        st["p"].wait(5)
    print(open(os.path.join(tmp, "zigbeed.log")).read()[-4000:])


def lamp_dev(c):
    return next(d for d in c.ok("devices") if d["ieee"] == "84:2e:14:ff:fe:3a:91:c7")


def test_forms_on_quietest_channel(net):
    c = net["c"]
    net["sim"].run_for(3, until=lambda: c.ok("network")["formed"])
    n = c.ok("network")
    assert n["formed"] and n["channel"] == 15, n
    assert n["ieee"] == "01:02:03:04:05:06:07:08"
    # everything from here on, for the check with Wireshark (test_wireshark.py)
    c.ok("capture", path=os.path.join(net["tmp"], "all.pcap"))


def test_lamp_joins_and_is_interviewed(net):
    c, sim, lamp = net["c"], net["sim"], net["lamp"]
    c.ok("subscribe", events=["device", "report", "frame", "network"])
    assert c.ok("permit_join", seconds=60)["permit_join"] == 60
    lamp.join()
    assert lamp.nwk is not None and lamp.nwk_key is not None
    c.wait_event(lambda e: e["event"] == "device" and e["what"] == "interviewed", timeout=15)
    d = c.ok("device", device="84:2e:14:ff:fe:3a:91:c7")
    assert d["model"] == "SimLamp" and d["manufacturer"] == "WhyOS test", d
    assert d["interviewed"] and d["joined"] and d["type"] == "router" and d["kind"] == "light"
    assert d["endpoints"][0]["in"] == [0x0000, 0x0003, 0x0006, 0x0008, 0x0300]
    # Zigbee 3.0: the lamp asked for and verified a link key of its own
    sim.run_for(2, until=lambda: lamp.got_confirm)
    assert lamp.got_confirm and lamp.link_key != b"ZigBeeAlliance09"
    assert c.ok("device", device="84:2e:14:ff:fe:3a:91:c7")["unique_key"]
    # bound and reporting: on/off, level, colour temperature
    assert {0x0006, 0x0008, 0x0300} <= lamp.bound
    assert {0x0006, 0x0008, 0x0300} <= set(lamp.reporting)


def test_switch_and_dim(net):
    c, lamp = net["c"], net["lamp"]
    assert c.ok("rename", device="0x%04x" % lamp.nwk, name="Desk lamp", room="Office")["name"] == "Desk lamp"
    r = c.call("on", device="Desk lamp")
    assert r["ok"], r
    assert lamp.state["on"]
    c.wait_event(lambda e: e["event"] == "report" and e.get("name") == "on_off" and e["value"] is True)
    c.ok("level", device="Desk lamp", level=50, time=0)
    assert lamp.state["level"] == 127
    c.ok("color_temp", device="Desk lamp", kelvin=2700)
    assert lamp.state["mireds"] == 370
    c.wait_event(lambda e: e["event"] == "report" and e.get("name") == "current_level" and e["value"] == 127)
    st = c.ok("device", device="Desk lamp")["state"]
    assert st["on"] is True and st["level"] == 50, st
    c.ok("off", device="Desk lamp")
    assert not lamp.state["on"]
    v = c.ok("read", device="Desk lamp", cluster=0x0000, attrs=[4, 5])
    assert v == {"manufacturer": "WhyOS test", "model": "SimLamp"}, v
    r = c.call("on", device="nonexistent")
    assert not r["ok"] and r["error"] == "no such device"
    # the same from a shell
    rc, out = zbctl(net, "on", "device=Desk lamp")
    assert rc == 0 and lamp.state["on"], out
    rc, out = zbctl(net, "read", "device=Desk lamp", "cluster=0x0006", "attrs=[0]")
    assert rc == 0 and json.loads(out) == {"on_off": True}, out
    rc, out = zbctl(net, "level", "device=nonexistent", "level=5")
    assert rc == 1 and "no such device" in out
    c.ok("off", device="Desk lamp")


def test_sensor_joins_through_the_lamp(net):
    c, sim, sensor, lamp = net["c"], net["sim"], net["sensor"], net["lamp"]
    sensor.join(via="lamp")
    assert sensor.parent == lamp.nwk
    c.wait_event(lambda e: e["event"] == "device" and e["what"] == "interviewed"
                 and e["device"]["model"] == "SimSensor", timeout=40)
    d = c.ok("device", device="00:15:8d:00:04:7b:10:e2")
    assert d["type"] == "sleepy end device" and d["kind"] == "sensor", d
    assert d["parent"] == "0x%04x" % lamp.nwk
    sim.run_for(5, until=lambda: sensor.got_confirm)
    assert sensor.got_confirm
    # a report from the sensor reaches the badge through the lamp
    sensor.state["temp"] = 2235
    sensor.report(0x0402, 0x0000)
    e = c.wait_event(lambda e: e["event"] == "report" and e.get("cluster") == 0x0402 and e["value"] == 2235)
    assert e["state"]["temperature"] == 22.35
    # and a read reaches the sensor over the source route, when it polls
    v = c.ok("read", timeout=25, device="00:15:8d:00:04:7b:10:e2", cluster=0x0001, attrs=[0x21])
    assert v == {"battery_percentage": 150}


def test_traffic_view(net):
    c = net["c"]
    frames = c.ok("frames", count=200)
    assert len(frames) > 20
    whats = {f["what"] for f in frames}
    assert "Beacon request" in whats
    assert any(w.startswith("Association request") for w in whats)
    assert any(w.startswith("Transport key · network key") for w in whats)
    assert any(w.startswith("On/Off · On") for w in whats), whats
    assert any(w.startswith("Temperature · Report") for w in whats), whats
    on = next(f for f in frames if f["what"].startswith("On/Off · On"))
    assert on["dir"] == "tx" and on["from"] == "Badge" and on["to"] == "Desk lamp" and on["layer"] == "ZCL"
    full = c.ok("frame", frame=on["id"])
    assert [l["name"] for l in full["layers"]] == ["MAC", "NWK", "APS", "ZCL"]
    assert "decrypted" in full["layers"][1]["summary"]
    ev = [e for e in c.events if e["event"] == "frame"]
    assert ev, "no frame events"


def test_capture_for_wireshark(net):
    c, tmp = net["c"], net["tmp"]
    c.ok("toggle", device="Desk lamp")
    c.ok("read", device="Desk lamp", cluster=0x0006, attrs=[0])
    c.ok("capture")
    data = open(os.path.join(tmp, "all.pcap"), "rb").read()
    assert data[:4] == bytes.fromhex("d4c3b2a1") and data[20:24] == (230).to_bytes(4, "little")
    assert len(data) > 24 + 50 * 16
    # the capture and its network key, for test_wireshark.py (OUT=dir keeps them)
    key = json.load(open(os.path.join(tmp, "data", "network.json")))["key"]
    out = os.environ.get("OUT")
    if out:
        os.makedirs(out, exist_ok=True)
        open(os.path.join(out, "all.pcap"), "wb").write(data)
        open(os.path.join(out, "network.key"), "w").write(key + "\n")


def test_restart_keeps_devices_and_counters(net):
    sim, lamp = net["sim"], net["lamp"]
    before = lamp.counters_in.get(bytes.fromhex("0102030405060708")[::-1], 0)
    stop(sim, net["p"])
    net["p"], net["c"] = start(sim, net["tmp"])
    c = net["c"]
    sim.run_for(3, until=lambda: c.ok("network")["radio"])
    d = c.ok("device", device="Desk lamp")
    assert d["room"] == "Office" and d["interviewed"]
    replays = lamp.replays
    c.ok("on", device="Desk lamp")
    assert lamp.state["on"]
    assert lamp.replays == replays, "the lamp saw an old frame counter after the restart"
    assert lamp.counters_in[bytes.fromhex("0102030405060708")[::-1]] > before


def test_remove(net):
    c, sim, lamp = net["c"], net["sim"], net["lamp"]
    c.ok("subscribe", events=["device"])
    c.ok("remove", device="Desk lamp")
    e = c.wait_event(lambda e: e["event"] == "device" and e["what"] == "removed")
    assert e["device"]["name"] == "Desk lamp"
    sim.run_for(1, until=lambda: lamp.left)
    assert lamp.left
    assert all(d["ieee"] != "84:2e:14:ff:fe:3a:91:c7" for d in c.ok("devices"))
    stop(sim, net["p"])
