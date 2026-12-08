"""Finding networks and listening (zigbeed's sniff.c) on the simulated radio.

    make test        (python3 -m pytest -q test/test_discover.py)

Next to the badge's own network (channel 15) runs a network zigbeed knows
nothing of, on channel 20: a bridge (its coordinator), a bulb (a router)
and a remote (a sleeping end device that polls the bulb), with their own
network key. Discover finds it through the beacons and the frames heard,
with each device's role and IEEE address; listening shows its frames in the
traffic view, marked as another network's and encrypted; the badge sends
nothing and acks nothing meanwhile, and its own network comes back after.
"""
import os
import random

import pytest

from sim import Device, Sim
from test_zigbeed import start, stop

BRIDGE_EXT = bytes.fromhex("0017880100a1b2c3")[::-1]
BULB_EXT = bytes.fromhex("001788010b4d5e6f")[::-1]
REMOTE_EXT = bytes.fromhex("90fd9ffffe112233")[::-1]
PAN = 0x1a2b


def joined(dev, nwk, parent, key):
    """A device already in the other network, without the joining."""
    dev.channel, dev.pan, dev.nwk, dev.parent = 20, PAN, nwk, parent
    dev.nwk_key, dev.joined = key, True


def other_network(sim):
    """The network on channel 20, with its traffic; returns the bulb."""
    key = bytes(random.randrange(256) for _ in range(16))
    bridge = Device(sim, "bridge", BRIDGE_EXT, router=True)
    bulb = Device(sim, "bulb", BULB_EXT, router=True)
    remote = Device(sim, "remote", REMOTE_EXT, router=False, poll_s=0.4)
    joined(bridge, 0x0000, None, key)
    joined(bulb, 0x4f21, 0x0000, key)
    joined(remote, 0x7a10, 0x4f21, key)
    for a, b in (("badge", "bridge"), ("badge", "bulb"), ("badge", "remote"), ("bridge", "bulb"),
                 ("bulb", "remote")):
        sim.ether.link(a, b)

    # their traffic: link status from both routers now and then, and the bulb's reports for the bridge
    def link_status():
        for d in (bridge, bulb):
            d.mac_send(0xffff, d.secure_nwk(1, 0xfffc, bytes([0x08, 0x61, 0x00, 0x00, 0x77]), radius=1))
        sim.sched(1.0, link_status)

    def data():
        bulb.mac_send(0x0000, bulb.secure_nwk(0, 0x0000, bytes([0x00, 0x01, 0x06, 0x00, 0x04, 0x01, 0x0b, 0x22,
                                                                 0x18, 0x01, 0x0a, 0x00, 0x00, 0x10, 0x01])))
        sim.sched(0.7, data)

    sim.sched(0.5, link_status)
    sim.sched(0.6, data)
    return bulb


@pytest.fixture(scope="module")
def nets(tmp_path_factory):
    tmp = str(tmp_path_factory.mktemp("zbd"))
    sim = Sim(tmp)
    bulb = other_network(sim)
    p, c = start(sim, tmp)
    st = {"sim": sim, "c": c, "p": p, "tmp": tmp, "bulb": bulb}
    yield st
    if st["p"].poll() is None:
        st["p"].terminate()
        st["p"].wait(5)
    print(open(os.path.join(tmp, "zigbeed.log")).read()[-3000:])


def test_own_network_first(nets):
    c, sim = nets["c"], nets["sim"]
    sim.run_for(3, until=lambda: c.ok("network")["formed"])
    n = c.ok("network")
    assert n["channel"] == 15 and n["radio_mode"] == "network" and n["radio_channel"] == 15, n


def test_discover_finds_the_other_network(nets):
    c, sim = nets["c"], nets["sim"]
    c.ok("discover", channels=[15, 20, 25], dwell_ms=1500)
    r = c.ok("networks")
    assert r["mode"] == "discover" and r["steps"] == 3, r
    sim.run_for(10, until=lambda: c.ok("networks")["mode"] == "off")
    r = c.ok("networks")
    assert r["mode"] == "off", r
    other = [n for n in r["networks"] if n["channel"] == 20 and n["pan"] == "0x1a2b"]
    assert other, r["networks"]
    n = other[0]
    assert n["beacon"] and n["open"] and not n["ours"] and n["stack_profile"] == 2, n
    assert n["encrypted"] > 0, n
    devs = {d["nwk"]: d for d in n["devices"]}
    assert devs["0x0000"]["role"] == "coordinator", devs
    assert devs["0x0000"]["ieee"] == "00:17:88:01:00:a1:b2:c3" and devs["0x0000"]["vendor"] == "Philips Hue"
    assert devs["0x4f21"]["role"] == "router" and devs["0x4f21"]["ieee"] == "00:17:88:01:0b:4d:5e:6f", devs
    assert devs["0x7a10"]["role"] == "end device", devs
    # and the network is back on its own channel
    n = c.ok("network")
    assert n["radio_mode"] == "network" and n["radio_channel"] == 15


def test_listen_shows_the_other_networks_frames(nets):
    c, sim = nets["c"], nets["sim"]
    sent = len(sim.c6.frames_in)
    c.ok("listen", channel=20, seconds=30)
    assert c.ok("network")["radio_mode"] == "listen"
    sim.run_for(2.5)
    # nothing of the badge's own on the air, and the network waits
    assert len(sim.c6.frames_in) == sent, [f.hex() for f in sim.c6.frames_in[sent:]]
    r = c.call("permit_join", seconds=10)
    assert not r["ok"] and "listening" in r["error"], r
    frames = [f for f in c.ok("frames", count=100) if f.get("channel") == 20]
    assert frames
    enc = [f for f in frames if f["what"].startswith("Encrypted")]
    assert enc and all(f["foreign"] and f["pan"] == "0x1a2b" and "error" not in f for f in enc), enc[:3]
    assert any("link status" in f["what"] for f in enc), {f["what"] for f in enc}
    assert any(f["from"] == "Coordinator" or f["to"] == "Coordinator" for f in enc)
    assert any(f["what"] == "Data request" for f in frames)
    full = c.ok("frame", frame=enc[0]["id"])
    assert [l["name"] for l in full["layers"]] == ["MAC", "NWK"]
    assert "key unknown" in full["layers"][1]["summary"]
    # listening learns, too
    n = next(n for n in c.ok("networks")["networks"] if n["pan"] == "0x1a2b")
    assert n["frames"] > 3


def test_stop_brings_the_network_back(nets):
    c, sim = nets["c"], nets["sim"]
    c.ok("stop")
    n = c.ok("network")
    assert n["radio_mode"] == "network" and n["radio_channel"] == 15
    assert sim.c6.channel == 15 and not (sim.c6.cfg["flags"] & 2)
    assert c.ok("permit_join", seconds=0)["permit_join"] == 0


def test_listening_ends_by_itself(nets):
    c, sim = nets["c"], nets["sim"]
    c.ok("listen", channel=20, seconds=1)
    sim.run_for(3, until=lambda: c.ok("network")["radio_mode"] == "network")
    assert c.ok("network")["radio_mode"] == "network"
    r = c.call("discover", channels=[30])
    assert not r["ok"]
    stop(sim, nets["p"])
