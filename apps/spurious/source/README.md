# SDRunk

SDRunk shows what is on the air around 2.4 GHz: Wi-Fi networks, Bluetooth,
Zigbee, a microwave oven. At the top the spectrum (now), below it the
waterfall (the last half minute, newest on top); a marker reads the frequency,
the level and the channel. It receives with the badge's own ESP32-C6, which
runs an SDR firmware instead of Wi-Fi while the app listens
([`../../docs/SDR.md`](../../docs/SDR.md)). In radio terms a spurious signal is
an unwanted one.

It only receives: no sound and no decoding. The C6 hands over short bursts and
the spectra of them, not a continuous stream. A burst of raw I/Q can be kept
and looked at over time, down to the microsecond, and a catcher keeps the
bursts in which a signal stands out.

## Screens

| Screen | What it shows | Keys |
|---|---|---|
| Spectrum | The header: the marker's frequency, the level there in dBFS and its channel ("Wi-Fi 6", "BLE 38"), the gain, and a pill: LIVE, HOLD, REC with the time, CATCH with the bursts caught of those fetched, STARTING or OFF (the radio off: Enter listens, ■ has the recordings). The channel numbers (Wi-Fi, Bluetooth or Zigbee, a setting), the line from -10 to -80 dBFS with the peak (pink) behind it, the MHz axis, the waterfall with its age on the left | ← → the marker (held: faster), ↑ ↓ zoom: the band (2400 to 2484 MHz, three tunings), 40, 20, 10 and 5 MHz around the marker, Enter centres on the marker, ■ options, ▲ hold or go on, ✕ record or stop |
| Go to a channel | Wi-Fi 1 to 13, Bluetooth's advertising channels 37 to 39, Zigbee 11 to 26, each with its frequency; a check on the one the view is centred on | Enter tunes there, letters filter ("6", "ble 38") |
| Recordings | The recordings on the card, newest first: when (or its name), the range and how long, the size | Enter plays, ■ Play, Rename…, Export as CSV, Delete… |
| Recording | A recording played back on the same screen, with PLAY or PAUSED, the time and a bar under the waterfall | ▲ pause or play, Fn ← → 5 s back or on, ← → the marker, ↑ ↓ zoom into what was recorded |
| I/Q bursts | The bursts on the card, newest first: when (to the second), the frequency, the sample rate, how long, and how long the burst in it is | Enter opens, ■ Open, Delete… |
| Burst | One burst over time. The header: the marker's time from the start, the power there and the strongest frequency at that moment. On top the power over time (0 to -70 dBFS), the burst that stands out in pink behind it; the time axis in µs; below it a spectrogram, time across and frequency up, in the waterfall's colours; under it the whole burst as a bar, with the part on screen and the burst marked | ← → the marker (held: faster; the view follows), ↑ ↓ zoom in time around the marker (down to 256 samples), Enter centres, ▲ the FFT's size (32 to 512), ✕ back to the burst, ■ Delete… |

The ■ options of the spectrum: Tune to… (whole MHz, 1900 to 2850), Go to a
channel…, Recordings…, I/Q bursts…, Save screenshot, Save I/Q burst, Catch
bursts (Stop catching while it runs), and Clear the waterfall.

Starting asks first ("Wi-Fi, Bluetooth and LoRa go off", Cancel focused); a
setting leaves the question out. Cancel keeps the app open with the radio
off and Wi-Fi on: Enter asks again, and ■ Options › Recordings and I/Q bursts
show what was kept. Starting the radio takes a few seconds ("Starting the radio…"). The
logo key pauses the app and gives the radio back, and Wi-Fi returns; going
back to the app asks again before the radio goes off. A recording that runs
is saved at a pause.

## What it shows

- **The band** is three tunings of 40 MHz (2414, 2442 and 2470 MHz), each
  used ±15 MHz around its centre. Its gain is the PHY's automatic gain for one
  sweep, then the lowest of the three, fixed, so the pieces join without a
  step; Settings can fix a gain step for every view. 40 MHz and 20 MHz are one
  tuning at 40 MS/s; 10 MHz and 5 MHz one at 16 MS/s, so the bins are 2.5 times
  narrower (16 kHz at 1024 bins) and the marker reads to 10 kHz.
- **A spectrum** is the highest of the FFTs the C6 combined into it; the line
  averages the last 1 to 8 (Smoothing), the waterfall does not.
- **The waterfall** takes a row every Waterfall / 276 seconds when something
  came, the highest per column. Its colours start at the noise floor (dark
  blue just under it, white 50 dB over it), so they read the same at any gain.
  The floor is the level a fifth of the columns stay below, one for the whole
  view, and it moves over a few seconds, so a signal coming in does not change
  the colours.
- **A recording** keeps every spectrum as it came (about 30 a second), not only
  the waterfall's rows, with the columns it did not reach as they were last.
- **A burst** is 16,380 samples in a row: 0.4 ms at 40 MS/s, 1 ms at 16 MS/s.
  The Burst screen works it out on the badge with integers: per column of the
  plot the strongest sample, and an FFT of a Hann window around the column's
  middle; 0 dBFS is a full-scale tone. A burst stands out where 64-sample
  blocks lie the Catch threshold over the noise (the level a fifth of the
  blocks stay below); a signal through the whole burst does not stand out.
- **Catching** alternates a spectrum run of 100 ms with a burst, so the
  spectrum stays live; a burst in which nothing stands out is dropped. It
  stops after 25 bursts kept.
- **Levels** are dBFS: relative, not calibrated to a power.

## Settings

Gain (Auto or Manual, and the Manual step), Resolution (256 to 2048 bins),
Smoothing, Waterfall (10 s, 30 s, 2 min), Channel markers, Peak line,
Suppress the center spike, Catch threshold (6, 10, 15 or 20 dB; also what the
Burst screen marks), Ask before the radio goes off.

## Files

On the card, in `APP_DATA` (`/mnt/sd/badge/appdata/spurious/`):

| Path | What |
|---|---|
| `recordings/<time>.spur` | A recording: every spectrum with its time, range and gain (`store.h` has the format). Files opens it with the app, which plays it without the radio |
| `recordings/<name>.csv` | Export as CSV: a row per spectrum, the time, then dBFS per column |
| `snapshots/<time>.png`, `.csv` | Save screenshot: the screen, and the spectrum's line and peak per column |
| `iq/<time>.cs8`, `.sigmf-meta` | Save I/Q burst: 16,380 samples at the view's sample rate (40 MS/s, or 16 at 10 and 5 MHz) as signed bytes (I, Q), with a [SigMF](https://sigmf.org) description that names the `.cs8` as its dataset (`core:dataset`), so a SigMF reader finds the samples; where a burst stands out is its annotation. Catch bursts saves them the same way, `-2`, `-3` after the time for more in one second. Files opens a `.cs8` with the app, on the Burst screen |

## Building and testing

```sh
sdapps/build.sh spurious                        # in the VM
python3 -m pytest -q sdapps/spurious/tests       # on Linux (the tests use a Unix socket)
```

| Part | What |
|---|---|
| `spurious.c` | The screens and keys (the SDK) |
| `engine.c` | sdrd's socket and the SDR firmware's protocol: a `SYNC` first, short `SPEC` runs one tuning after another, CRC-checked frames, going on after a reply lost on the line; an I/Q burst lost or damaged is asked again, three times in all |
| `view.c` | The spectra folded into the plot's 632 columns, the line, the peak, the waterfall, the marker and the channels; integers only |
| `iqview.c` | A burst over time: the power per column, the spectrogram (a fixed-point FFT), the zoom and the marker, and finding where a burst stands out; integers only |
| `store.c` | The files: a recording, its CSV, the PNG, the I/Q bursts and their descriptions |

`tests/unit/test_logic.c` tests the view, the parser, finding a burst, the
Burst screen's numbers (a tone's frequency, 0 dBFS at full scale) and the files
without the screen. `tests/test_spurious.py` runs the app under the sandbox's simulation
against `../../sdr/tests/fakesdr.py` in sdrd's place: the question, the
spectrum and waterfall on the panel, tuning and zoom (down to 5 MHz at 16 MS/s), channels, settings
reaching the radio, the band's fixed gain, hold, recording and playing back,
a pause, an I/Q burst (also at 16 MS/s), catching bursts (the fake C6's
`BURSTS`: every other one has a tone in noise), the I/Q bursts list and the
Burst screen, a screenshot, and a recording and a burst opened from Files.
