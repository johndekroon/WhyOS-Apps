# Corresponding source: Duke Nukem 3D

Together with the download below, this directory is the complete
corresponding source of the `duke3d` package (docs/package.md §2.10). The
files here are the badge-specific ones, copied from WhyOS `sdapps/`,
`libwb/` and `sandbox/` at commit `f010cb3`; the toolchain and the build script are in
[toolchain/](../../../toolchain/README.md).

| Upstream | URL | SHA-256 or commit |
|---|---|---|
| RetroESP32-P4 (Chocolate Duke3D ported to the ESP32-P4): `components/duke3d` and `apps/psram_duke3d/compat` | https://github.com/giltal/RetroESP32-P4 | `339f17ff74eea4fe250d749fdcf0b5e544519c2a` |
| tinyalsa 2.0.0 | https://github.com/tinyalsa/tinyalsa/archive/v2.0.0/tinyalsa-2.0.0.tar.gz | `573ae0b2d3480851c1d2a12503ead2beea27f92d44ed47b74b553ba947994ef1` |

The game's code (`Game/`, `audiolib/`) is under the GNU GPL, version 2 or
later (`LICENSES/chocolate-duke3d.txt`); the Build engine (`Engine/`) is
under Ken Silverman's Build licence (`LICENSES/BUILDLIC.txt`, the file the licence calls BUILDLIC.TXT):

    // "Build Engine & Tools" Copyright (c) 1993-1997 Ken Silverman
    // Ken Silverman's official web site: "http://www.advsys.net/ken"
    // See the included license file "BUILDLIC.TXT" for license info.

`patches/0001-on-the-badge.patch` changes `Engine/display.c`, `draw.c`,
`draw.h`, `engine.c`, `platform.h` and `tiles.c`: these files have been
modified from Ken Silverman's original release.

| File | What |
|---|---|
| `sdl/sdl_badge.c` | our SDL for the game (`sdapps/duke3d/sdl/`): the panel through `/dev/ppa` (or `/dev/fb0`), the keypad, the clock, the sound through bsound, the size of the tile cache, and `sync` after a save so it survives a reset |
| `sdl/malloc.h` | what the game expects from `malloc.h` |
| `patches/0001-on-the-badge.patch` | the port on the badge: ended from outside, it saves its settings as the menu's Quit does; a tile cache that leaves the memory pool room, typed names for saved games, the keypad's keys, and `duke3d.grp` read from the app's data folder |
| `patches/0002-sound.patch` | the effects and voices on: eight voices at 22050 Hz in one channel, mixed in integers, no reverb, no music |
| `flags`, `sources` | the compiler flags and the source files that are built |
| `test_duke3d.py` | its test: a level, typed names and a load in the sandbox's simulation, as RV32 under `qemu-riscv32` |
| `app.conf` | the menu entry of the hand-installed app (the store writes its own) |
| `sound/bsound.c`, `sound/bsound.h` | bsound (`sdapps/sound/`): a thread that plays a game's sound on the output chosen in Settings > Sound |
| `sound/bsound_sim.c`, `sound/bsound_sim.py` | bsound in the sandbox's simulation, for the test |
| `tinyalsa/0001-sync-ptr-without-mmap.patch`, `tinyalsa/noplugins.c` | tinyalsa as bsound uses it, without mmap and plugins (`sdapps/tinyalsa/`) |
| `libwb/wbppa.h` | the `/dev/ppa` interface from WhyOS's drawing library `libwb/`; `libwb/bluetooth_setting.h` is what `sandbox/policy.h` includes |
| `sandbox/` | `policy.h` and `test/sbsim.*` from WhyOS `sandbox/`: what the test runs the game under |

Build: put `sdl/`, `patches/`, `flags`, `sources` and `app.conf` in
`sdapps/duke3d/`, `sound/` and `tinyalsa/` in `sdapps/`, and `libwb/` and
`sandbox/` next to `sdapps/`, as in WhyOS, and run `sdapps-build.sh duke3d`.
The package holds the program and the game's data, `duke3d.grp`, which
the build takes from RetroESP32-P4 (it checks its SHA-256). In the build VM,
`python3 test_duke3d.py` (in that layout) runs it.
