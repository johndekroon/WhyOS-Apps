# The zigbee module as a script uses it; run by test_python.py under
# MicroPython and CPython against zigbeed on the simulated radio. Prints one
# JSON object with what it saw.
import json

import zigbee

out = {}
zb = zigbee.Zigbee()
n = zb.network()
out["channel"] = n["channel"]
out["permit"] = zb.permit_join(30)["permit_join"]
devs = zb.devices()
out["models"] = sorted(d.model for d in devs)

lamp = zb.device("Lamp")
lamp.on()
lamp.level(25)
lamp.color_temp(4000)
out["read"] = lamp.read(zigbee.ONOFF, 0)
out["basic"] = lamp.read(zigbee.BASIC, [4, 5, 0x4000])
lamp.rename("Kitchen lamp")
lamp.set_room("Kitchen")
out["renamed"] = [zb.device("Kitchen lamp").name, zb.device("Kitchen lamp").room]

# a report and a remote's command, as events
zb.subscribe("report", "command")
lamp.toggle()
seen = {}
for _ in range(40):
    ev = zb.next_event(timeout=5)
    if ev is None:
        break
    if ev["event"] == "report" and ev.get("name") == "on_off":
        seen["report"] = ev["value"]
    if ev["event"] == "command":
        seen["command"] = ev["name"]
    if len(seen) == 2:
        break
out["events"] = seen
out["state"] = lamp.refresh().state

# raw ZCL: Identify for 3 s, and a manufacturer-specific write it refuses
out["identify"] = lamp.command(zigbee.IDENTIFY, 0x00, b"\x03\x00")
try:
    zb.device("nonexistent")
except zigbee.ZigbeeError as e:
    out["error"] = str(e)

# the traffic, and a raw ZDO request (active endpoints)
frames = zb.frames(20)
out["frames"] = len(frames)
out["layers"] = [l["name"] for l in zb.frame(frames[-1]["id"])["layers"]][:2]
out["active_ep"] = list(lamp.zdo(0x0005, bytes([int(lamp.nwk, 16) & 0xff, int(lamp.nwk, 16) >> 8])))
out["scan"] = sorted(zb.scan(20))

# finding networks: our own, through the lamp's beacon; then listening and back
out["discover"] = [[n["channel"], n["ours"]] for n in zb.discover(dwell_ms=300, channels=[15])]
zb.listen(20, seconds=5)
out["listen"] = zb.network()["radio_mode"]
zb.stop()
out["after"] = zb.network()["radio_mode"]
print(json.dumps(out))
