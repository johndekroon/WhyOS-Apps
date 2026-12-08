# Corresponding source: BLEak

BLEak is our own program, written for the badge on the WhyOS SDK.
Together with the download below, this directory is the complete
corresponding source of the `bleak` package (docs/package.md §2.10). The
files are copied from WhyOS at commit `5de569d`:

| Upstream | URL | SHA-256 |
|---|---|---|
| tinyalsa 2.0.0 | https://github.com/tinyalsa/tinyalsa/archive/v2.0.0/tinyalsa-2.0.0.tar.gz | `573ae0b2d3480851c1d2a12503ead2beea27f92d44ed47b74b553ba947994ef1` |

| File | What |
|---|---|
| `bleak.c` | the screens, described for the SDK |
| `hci.c`, `ble.h` | the controller: the HCI user channel, commands, scanning, the connection, the ATT client |
| `smp.c`, `crypt.c` | pairing, encryption and bonds; AES-128, AES-CMAC and the Security Manager's functions |
| `adv.c`, `formats.c`, `enocean.c` | what an advert says and the device list; other devices' adverts and the SIG's characteristics in words; EnOcean's telegrams and their signatures |
| `dec.c`, `explain.c`, `pkt.c` | a packet decoded, what it and its fields mean, the live ring and a pcapng read back |
| `rec.c` | the recordings, the watch list and the names kept from GATT |
| `sound.c` | Hunt's tick and the chime, through bsound |
| `ids.c`, `ids.txt`, `mkids.py` | names of company IDs and 16-bit UUIDs; `mkids.py` makes `ids.txt` from the Bluetooth SIG's Assigned Numbers (https://bitbucket.org/bluetooth-SIG/public, `assigned_numbers/`, read 2026-11-19) |
| `README.md` | what BLEak does and how |
| `tests/` | its tests: `test_ble.c` the logic on its own, `test_bleak.py` the app against a controller written from the Core specification (`fakehci.py`, `fakesmp.py`) |
| `app.conf` | the menu entry of the hand-installed app (the store writes its own) |
| `sdk/` | WhyOS's SDK, `sdk/`: `include/` what the app is built with, `testing/` the test framework, `README.md` the guide |
| `libwb/` | the files of WhyOS's drawing library `libwb/` that the SDK and the tests use, as built; `gen/` the scripts that made its data, with the fonts' licences (the fonts themselves: WhyOS `libwb/gen/fonts/`) |
| `sandbox/` | `policy.h` and `test/sbsim.*` from WhyOS `sandbox/`: what the tests run the app under |
| `sound/` | bsound (`sdapps/sound/`): a thread that plays the sound on the output chosen in Settings > Sound; `bsound_sim.*` stands in for it in the tests |
| `tinyalsa/0001-sync-ptr-without-mmap.patch`, `tinyalsa/noplugins.c` | tinyalsa as bsound uses it, without mmap and plugins (`sdapps/tinyalsa/`) |

Build: put the app's files and `tests/` in `sdapps/bleak/`, `sound/` and
`tinyalsa/` in `sdapps/`, and `sdk/`, `libwb/` and `sandbox/` next to
`sdapps/`, as in WhyOS, and run `sdapps-build.sh bleak`. That builds
tinyalsa and `sound/bsound.c`, then

```
$CC -Os -fPIC -static -ffunction-sections -fdata-sections -w -Wall \
    -I sdk/include -I libwb -I sdapps/sound \
    sdapps/bleak/{bleak,adv,hci,ids,rec,sound,crypt,smp,dec,explain,pkt,enocean,formats}.c \
    bsound.o -L$PREFIX/lib -ltinyalsa -lpthread \
    -Wl,--gc-sections -Wl,--no-relax "-Wl,-elf2flt=-r -s 32768" -o bleak
```

and puts `ids.txt` beside the program. On a Linux or macOS host,
`python3 -m pytest sdapps/bleak/tests` (in that layout, after tinyalsa's
headers are fetched) tests it.
