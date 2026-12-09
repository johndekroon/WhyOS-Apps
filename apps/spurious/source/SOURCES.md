# Corresponding source: SDRunk

SDRunk is our own program, written for the badge on the WhyOS SDK. Its
directory, program and data keep the name `spurious`. The files are copied
from WhyOS at commit `550aa2d`:

| File | What |
|---|---|
| `spurious.c` | the app: the spectrum and waterfall screen, the channels, the recordings, the settings, described for the SDK |
| `engine.c`, `engine.h` | sdrd's socket and the SDR firmware's protocol: the runs of spectra, CRC-checked frames, an I/Q burst asked again when it was lost |
| `view.c`, `view.h` | the spectra folded into the plot's columns, the line, the peak, the waterfall, the marker and the channels; integers only |
| `iqview.c`, `iqview.h` | a burst over time: the power, the spectrogram (a fixed-point FFT), the zoom, and finding where a burst stands out; integers only |
| `store.c`, `store.h` | the files: a recording (`.spur`), its CSV, the PNG, the I/Q bursts with their SigMF descriptions |
| `README.md` | the app's screens, keys, settings and files |
| `tests/` | its tests: `unit/test_logic.c` the view, the parser and the files without the screen, `test_spurious.py` the app |
| `app.conf` | the menu entry of the hand-installed app (the store writes its own) |
| `sdr/tests/fakesdr.py` | from WhyOS `sdr/tests/`: the SDR firmware and sdrd simulated, which the tests run the app against |
| `sdk/` | WhyOS's SDK, `sdk/`: `include/` what the app is built with, `testing/` the test framework, `README.md` the guide |
| `libwb/` | WhyOS's drawing library `libwb/`, which the SDK draws with, as built; `gen/` the scripts that made its data, with the fonts' licences (the fonts themselves: WhyOS `libwb/gen/fonts/`) |
| `sandbox/` | `policy.h` and `test/sbsim.*` from WhyOS `sandbox/`: what the tests run the app under |

The app talks to sdrd, which is part of WhyOS, not of this package; so is
the SDR firmware on the C6 ([ESP-SDR](https://github.com/ESPARGOS/esp-sdr),
WhyOS `sdr/` and `docs/SDR.md`).

Build: `sdapps-build.sh spurious` ([toolchain/](../../../toolchain/README.md)),
with the app's files in `sdapps/spurious/`, and `sdk/`, `libwb/`, `sandbox/`
and `sdr/` next to `sdapps/`, as in WhyOS. On a Linux host (the tests use a
Unix socket), `python3 -m pytest sdapps/spurious/tests` (in that layout)
tests it; `test_name_and_icon` also reads the menu's source
(`patches/buildroot/overlay-src/home.c`), which is in WhyOS only.
