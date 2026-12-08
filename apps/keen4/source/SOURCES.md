# Corresponding source: Commander Keen 4

Together with the downloads below, this directory is the complete
corresponding source of the `keen4` package (docs/package.md §2.10). The
files here are the badge-specific ones, copied from WhyOS `sdapps/`,
`libwb/` and `sandbox/` at commit `5de569d`; the toolchain and the build
script are in [toolchain/](../../../toolchain/README.md).

| Upstream | URL | SHA-256 or commit |
|---|---|---|
| Omnispeak | https://github.com/sulix/omnispeak/archive/46cefb33b5f604448da9b81d67368aed82b4c3da.tar.gz | `b74bf6e46b1aa08fb14ea3d81760ab1a8e06688b6e07febccdb5f04e5ee2258c` |
| Commander Keen 4 v1.4 EGA, shareware (data only) | https://davidgow.net/keen/4keen14.zip | `f92e2d02d3779a2e717a50287ef3ed116c22fdf7bcc12ccf676a412e97195cfe` |
| tinyalsa 2.0.0 | https://github.com/tinyalsa/tinyalsa/archive/v2.0.0/tinyalsa-2.0.0.tar.gz | `573ae0b2d3480851c1d2a12503ead2beea27f92d44ed47b74b553ba947994ef1` |

| File | What |
|---|---|
| `badge.c` | the badge backend on Omnispeak's null backends (`sdapps/keen4/`): the panel through `/dev/ppa` (or `/dev/fb0`), the keypad and the clock |
| `sound.c` | the sound: the AdLib (Omnispeak's copy of DOSBox's OPL emulator) and the PC speaker, tick by tick, through bsound |
| `patches/0001-clock.patch` | `SD_GetTimeCount` runs what the PC's timer interrupt ran for the time that has passed |
| `patches/0002-files.patch` | Omnispeak's portable file code instead of `openat`, which the sandbox refuses |
| `patches/0003-saves.patch` | `sync` when a written file in `APP_DATA` is closed, so a saved game survives a reset |
| `sources` | the Omnispeak source files that are built (`src/`) |
| `test_keen4.py` | its test: a level, a save, a load and Quit in the sandbox's simulation, on the host and as RV32 under `qemu-riscv32` |
| `app.conf` | the menu entry of the hand-installed app (the store writes its own) |
| `sound/bsound.c`, `sound/bsound.h` | bsound (`sdapps/sound/`): a thread that plays a game's sound on the output chosen in Settings > Sound |
| `sound/bsound_sim.c`, `sound/bsound_sim.py` | bsound in the sandbox's simulation, for the test |
| `tinyalsa/0001-sync-ptr-without-mmap.patch`, `tinyalsa/noplugins.c` | tinyalsa as bsound uses it, without mmap and plugins (`sdapps/tinyalsa/`) |
| `libwb/wbppa.h` | the `/dev/ppa` interface from WhyOS's drawing library `libwb/`; `libwb/bluetooth_setting.h` is what `sandbox/policy.h` includes |
| `sandbox/` | `policy.h` and `test/sbsim.*` from WhyOS `sandbox/`: what the test runs the game under |

Build: put `badge.c`, `sound.c`, `sources`, `patches/` and `app.conf` in
`sdapps/keen4/`, `sound/` and `tinyalsa/` in `sdapps/`, and `libwb/` and
`sandbox/` next to `sdapps/`, as in WhyOS, and run `sdapps-build.sh keen4`.
It unpacks the shareware data without `Keen4e.exe` into the app and adds
Omnispeak's `data/keen4/` files. In the build VM, `python3 test_keen4.py`
(in that layout) tests it.
