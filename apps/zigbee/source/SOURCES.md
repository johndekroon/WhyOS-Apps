# Corresponding source: Zigbee

The package is our own code, written for the badge: zigbeed (the
coordinator, the service), zbctl (zigbeed from a shell) and the Zigbee app
(on the WhyOS SDK). The files are copied from WhyOS `sdapps/zigbee/` and
`zigbee/` at commit `5de569d`:

| File | What |
|---|---|
| `zigbee.c` | the app: the devices, a device's controls, adding devices, the traffic, a frame in full, discovering other networks, described for the SDK; it talks to zigbeed's socket |
| `tests/` | the app's tests (`test_zigbee.py`), against zigbeed on a simulated radio with a lamp |
| `app.conf` | the menu entry and the service of the hand-installed package (the store writes its own) |
| `zigbee/src/` | zigbeed (`main.c`, `net.c`, `devices.c`, `api.c`, `traffic.c`, `sniff.c`, `zframe.c`, `zcrypt.c`, `zcl.c`, `json.c`) and `zbctl.c`; the app links `json.c` too |
| `zigbee/esp_zb_proto.h` | the protocol between the C6's 802.15.4 radio and Linux (`/dev/zb0`) |
| `zigbee/test/` | zigbeed's tests: a simulated C6 and simulated Zigbee devices (`sim.py`), the crypto against Python's `cryptography` and FIPS 197, discovery, the Python module, a capture read by Wireshark |
| `zigbee/Makefile`, `zigbee/README.md` | the host build and tests, and what each file does |
| `sdk/` | WhyOS's SDK, `sdk/`: `include/` what the app is built with, `testing/` the test framework, `README.md` the guide |
| `libwb/` | WhyOS's drawing library `libwb/`, which the SDK draws with, as built; `gen/` the scripts that made its data, with the fonts' licences (the fonts themselves: WhyOS `libwb/gen/fonts/`) |
| `sandbox/` | `policy.h` and `test/sbsim.*` from WhyOS `sandbox/`: what the tests run the app under |

The radio itself is part of WhyOS, not of this package: the C6 firmware's
802.15.4 driver (WhyOS `patches/c6-slave/0012`) and the kernel's
`/dev/zb0` (WhyOS `patches/linux/0085`), described in WhyOS
`docs/ZIGBEE.md`.

Build: `sdapps-build.sh zigbee` ([toolchain/](../../../toolchain/README.md)),
with `zigbee.c`, `app.conf` and `tests/` in `sdapps/zigbee/`, and `zigbee/`,
`sdk/`, `libwb/` and `sandbox/` next to `sdapps/`, as in WhyOS. It builds
zigbeed, zbctl and the app. On a Linux host, `make -C zigbee test` builds
zigbeed for the host and tests it (needs python3 with pytest and
cryptography); then `python3 -m pytest sdapps/zigbee/tests` (in that
layout) tests the app.
