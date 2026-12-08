# zigbee: zigbeed, a Zigbee coordinator for the badge

How it works and how to use it: [`../docs/ZIGBEE.md`](../docs/ZIGBEE.md).

| Path | What |
|---|---|
| `esp_zb_proto.h` | The radio protocol between the C6 and Linux, the one copy (the kernel patch and c6-slave patch 0012 carry copies) |
| `src/main.c` | Options, the radio (`/dev/zb0` or a test socket), the loop |
| `src/net.c` | The stack: MAC, NWK, APS, the trust centre, ZDO, the interview, ZCL |
| `src/devices.c` | The device table, `network.json` and `devices.json` |
| `src/api.c` | The socket: JSON lines, requests and events |
| `src/traffic.c` | The traffic ring, its decoding, the pcap capture |
| `src/zframe.c` | MAC, NWK and APS frames, with security |
| `src/zcrypt.c` | AES-128, CCM*, the MMO hash and HMAC, the key derivations |
| `src/zcl.c` | ZCL types, names, and what attributes mean |
| `src/json.c` | A small JSON parser and writer |
| `src/zbctl.c` | `zbctl`, the socket from a shell |
| `test/sim.py` | A simulated C6 and simulated Zigbee devices, a stack of their own over Python's `cryptography` |
| `test/test_zigbeed.py` | zigbeed with a lamp and a sleeping sensor behind it |
| `test/test_python.py`, `test/py_check.py` | The Python module under MicroPython and CPython |
| `test/test_crypto.py`, `test/zbcrypt.c` | The crypto against `cryptography` and FIPS 197 |
| `test/test_wireshark.py` | A capture of the test run, read by Wireshark |

## Building

```bash
make                      # build-host/: zigbeed, zbctl, zbcrypt
make test                 # needs python3 with pytest and cryptography
make badge CC=...         # build-badge/, with a Buildroot toolchain
```

`sdapps/build.sh zigbee` builds the service package for the badge.

For the module under MicroPython too, set `MICROPYTHON` to a MicroPython
built for the host (the Unix port of the version in `sdapps/build.sh`):

```bash
MICROPYTHON=/path/to/micropython make test
```

To check the frames with Wireshark: run the tests with `OUT=dir`, which
keeps the capture and its network key, then
`python3 test/test_wireshark.py dir` where `tshark` is.

## License

MIT.
