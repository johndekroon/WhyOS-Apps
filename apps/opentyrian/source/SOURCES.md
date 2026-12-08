# Corresponding source: OpenTyrian

Together with the downloads below, this directory is the complete
corresponding source of the `opentyrian` package (docs/package.md §2.10).
The files here are the badge-specific ones, copied from WhyOS `sdapps/`,
`libwb/` and `sandbox/` at commit `5de569d`; the toolchain and the build
script are in [toolchain/](../../../toolchain/README.md).

| Upstream | URL | SHA-256 or commit |
|---|---|---|
| OpenTyrian 2.1.20260913 | https://github.com/opentyrian/opentyrian/archive/refs/tags/v2.1.20260913.tar.gz | `dbcd96383d4fa571137242c36bd7eca054cf5a08a9bf2eec15ef230d6e60680d` |
| Tyrian 2.1 (data only) | https://www.camanis.net/tyrian/tyrian21.zip | `7790d09a2a3addcd33c66ef063d5900eb81cc9c342f4807eb8356364dd1d9277` |
| tinyalsa 2.0.0 | https://github.com/tinyalsa/tinyalsa/archive/v2.0.0/tinyalsa-2.0.0.tar.gz | `573ae0b2d3480851c1d2a12503ead2beea27f92d44ed47b74b553ba947994ef1` |

| File | What |
|---|---|
| `sdl/sdl_badge.c`, `sdl/SDL.h`, `sdl/SDL_endian.h`, `sdl/SDL_types.h` | our SDL (`sdapps/opentyrian/sdl/`): the part of SDL2's API that OpenTyrian uses, on the panel through `/dev/ppa` (or `/dev/fb0`), the keypad, the clock and bsound |
| `patches/0001-texture-in-rgb565.patch` | the game's texture in RGB565, the panel's format |
| `patches/0002-scaler-none.patch` | the scaler None, so the PPA does the scaling |
| `patches/0003-opl-float.patch` | no `double` in the OPL emulation of the music, which the badge computes in software |
| `test/oplcmp.c`, `test/test_oplcmp.sh` | compares the patched OPL emulation with the original on the build host |
| `test_opentyrian.py` | its test: a level in the sandbox's simulation |
| `app.conf` | the menu entry of the hand-installed app (the store writes its own) |
| `sound/bsound.c`, `sound/bsound.h` | bsound (`sdapps/sound/`): a thread that plays a game's sound on the output chosen in Settings > Sound |
| `tinyalsa/0001-sync-ptr-without-mmap.patch`, `tinyalsa/noplugins.c` | tinyalsa as bsound uses it, without mmap and plugins (`sdapps/tinyalsa/`) |
| `libwb/wbppa.h` | the `/dev/ppa` interface from WhyOS's drawing library `libwb/`; `libwb/bluetooth_setting.h` is what `sandbox/policy.h` includes |
| `sandbox/` | `policy.h` and `test/sbsim.*` from WhyOS `sandbox/`: what the test runs the game under |

Build: put `sdl/`, `patches/`, `test/` and `app.conf` in
`sdapps/opentyrian/`, `sound/` and `tinyalsa/` in `sdapps/`, and `libwb/`
and `sandbox/` next to `sdapps/`, as in WhyOS, and run
`sdapps-build.sh opentyrian`. It copies the data files of `tyrian21.zip`
without its DOS programs (`*.exe`) into the app's `data/`.
`python3 test_opentyrian.py` (in that layout) tests it.
