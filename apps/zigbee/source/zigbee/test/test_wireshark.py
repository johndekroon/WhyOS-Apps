#!/usr/bin/env python3
"""zigbeed's frames read by Wireshark, a Zigbee implementation of its own.

    OUT=build-host/capture python3 -m pytest -q test/test_zigbeed.py   (makes the capture)
    python3 test/test_wireshark.py build-host/capture                 (needs tshark)

With the network key and the default trust centre link key, Wireshark must
decrypt every NWK frame, the network key's transport (key-transport key),
the link key's (key-load key) and the confirm under the new link key, and
find the ZCL commands, reports and source-routed frames in them.
"""
import os
import subprocess
import sys

d = sys.argv[1]
key = open(os.path.join(d, "network.key")).read().strip()
TSHARK = os.environ.get("TSHARK", "tshark")


def fields(*f, filt=None):
    cmd = [TSHARK, "-r", os.path.join(d, "all.pcap"), "-T", "fields", "-E", "separator=|"]
    for o in f:
        cmd += ["-e", o]
    if filt:
        cmd += ["-Y", filt]
    return subprocess.run(cmd, check=True, capture_output=True, text=True).stdout.splitlines()


# both keys go in a profile of their own: tshark reads them from its UAT file
home = os.path.join(d, "wshome")
os.makedirs(os.path.join(home, ".config", "wireshark"), exist_ok=True)
open(os.path.join(home, ".config", "wireshark", "zigbee_pc_keys"), "w").write(
    '"%s","Normal","network"\n"5A6967426565416C6C69616E63653039","Normal","tc"\n' % key.upper())
os.environ["HOME"] = home
os.environ["WIRESHARK_CONFIG_DIR"] = os.path.join(home, ".config", "wireshark")

fails = 0


def check(name, ok, detail=""):
    global fails
    print(("ok   " if ok else "FAIL ") + name + (f": {detail}" if detail and not ok else ""))
    fails += not ok


nwk = fields("frame.number", "zbee_nwk.src", "zbee_nwk.dst", filt="zbee_nwk")
secured = fields("frame.number", filt="zbee_nwk.security == 1")
opened = fields("frame.number", filt="zbee_nwk.security == 1 && (zbee_aps || zbee_nwk.cmd.id)")
check("NWK frames", len(nwk) > 50, len(nwk))
check("every secured NWK frame decrypted", secured == opened and len(secured) > 40,
      sorted(set(secured) - set(opened))[:5])
tk = fields("zbee_aps.cmd.key_type", filt="zbee_aps.cmd.id == 0x05")
check("transport key decrypted (network key, link key)", {"0x01", "0x04"} <= set(tk), tk)
ck = fields("frame.number", filt="zbee_aps.cmd.id == 0x10")
check("confirm key decrypted", len(ck) >= 2, ck)
onoff = fields("zbee_zcl_general.onoff.cmd.srv_rx.id", filt="zbee_zcl_general.onoff.cmd.srv_rx.id")
check("ZCL On/Off commands", {"0x01", "0x00", "0x02"} <= set(onoff), set(onoff))
temp = fields("zbee_zcl_meas_sensing.tempmeas.attr.value", filt="zbee_zcl_meas_sensing.tempmeas.attr.value")
check("temperature report 22.35 °C (2235)", "2235" in temp, temp)
sr = fields("zbee_nwk.relay.count", filt="zbee_nwk.relay.count")
check("source-routed frames", len(sr) > 3, len(sr))
print("wireshark: %s" % ("ok" if not fails else f"{fails} failed"))
sys.exit(1 if fails else 0)
