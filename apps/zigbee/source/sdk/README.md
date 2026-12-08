# The WhyOS SDK

An app on the badge is its own logic plus a description of its screens. The SDK runs the loop,
draws the screens in the design system "Neon Orbit" (`../libwb/`), and keeps the rules every app
follows: the key bar, the help on the diamond key, the log on the circle, the settings on the
clover, Esc one layer back at a time, the screen kept on, the pause on the logo key. The tests of
an app live beside it, not in it.

```c
#include "whyos.h"

static void hello(int arg)
{
	wos_log("Hello from the badge");
}

static const wos_action keys[] = {
	{ WOS_KEY_MAIN, "hello", "Say hello in the log", hello },
	{ 0 }
};

int main(void)
{
	static const wos_app app = { .name = "Hello", .about = "A first app." };
	static wos_screen first = { .kind = WOS_LIST, .actions = keys };

	return wos_run(&app, &first);
}
```

That is a whole app: a screen with its title, a key bar with "▲ hello" and the circle, clover
and diamond, a help pop-up that lists the keys, a log screen with the line in it, a settings
screen that says the app has none, and Esc that closes it. `templates/` has it, and the other
starting points. New to it? `../docs/DEVELOPING.md` explains how the SDK works and builds a first
app, Tally (`examples/tally/`), step by step.

## Contents

| Path | What |
|---|---|
| `include/whyos.h` | The one header an app includes, with `-I sdk/include -I libwb` |
| `include/whyos/core.h` | The app's places, small files written safely, settings, the log, the clock, power |
| `include/whyos/keys.h` | The keys by role, the characters they type |
| `include/whyos/ui.h` | The parts libwb does not draw by itself: the app's key bar, a typed line, a card of lines |
| `include/whyos/app.h` | Screens, actions, settings; `wos_run()` |
| `include/whyos/test.h` | The test channel |
| `include/whyos/dev.h` | The badge's sensors: the BME680's environment, the BMI270's acceleration |
| `include/whyos/check.h` | Unit tests for an app's own logic |
| `python/` | The SDK in MicroPython: the module `whyos`, its guide (`python/README.md`), examples and tests |
| `testing/whyos_testing.py` | The test framework (pytest) |
| `examples/tally/` | The first app of `../docs/DEVELOPING.md`, with its tests |
| `templates/` | Starting points: a list app, an entry app, a canvas app in C, and a list app in Python |
| `tools/whyos-sdk` | New app from a template, test, screenshots, build for the badge |
| `tools/micropython-sbsim.sh` | MicroPython for this computer, to test Python apps |
| `test/` | The SDK's own tests |

Everything is static and header-only, as libwb is: a program links only what it uses
(`-ffunction-sections`, `--gc-sections`). An app is one C file that includes `whyos.h`, plus any
files with its own logic that do not draw.

## Screens

A screen is a `wos_screen` with a `kind`. The SDK draws it whole: the header (an eyebrow, the
title, a value on the right), the content, the key bar.

| Kind | What it is | The app gives | Example |
|---|---|---|---|
| `WOS_LIST` | Rows: focus, scrolling, the run-on at the end, a scroll bar | `n`, `row(i, &r)`, `choose(i)` on Enter, `adjust(i, step)` on ← →, `menu` for ■; or `fields` for a form; `key(code, ch)` for keys of its own, such as letters that filter the rows (it sees Esc first: 1 keeps the screen, the filter cleared instead); `paint` to draw the rows itself | The settings screen, `sdapps/bleak` |
| `WOS_ENTRY` | A line typed, worked out on Enter, the earlier lines above it | `evaluate(line, result)`, `preview(line, result)` while typing, `typed(line, cursor, ch)` | `sdapps/calc` |
| `WOS_COLOUR` | The whole screen one colour, at a brightness | `colour`, `brightness`, `keys_ms` | `sdapps/flashlight` |
| `WOS_EDITOR` | Text over several lines, edited in place: wrapped at word ends, scrolled, tabs shown as arrows; a change marks it dirty | `text` (the app's buffer), `max` (its size), `placeholder` | A note, a snippet |
| `WOS_CANVAS` | An area the app draws itself, with libwb | `paint(x, y, w, h)`, `key(code, ch)`, `release(code)`, `scene` | A graph, a game |

`wos_push(&screen)` opens a screen on top; Esc goes back, and on the first screen Esc closes the
app. `update(screen)` runs before every frame and before every key: it puts the app's data into
the screen's fields (a value on the right of the title, a row count), so the app does not tell the
SDK when to draw, and keys that come before a new screen's first frame find it ready.
The SDK draws after every key, every tick and every change in the log, and only the bands of
40 rows that changed (`wb_bands`, `../libwb/README.md`).

A row (`wos_row`) has a label, an optional second line (`sub`), a value on the right in mono, an
icon, and a kind: `WOS_ROW_OPEN` (a chevron: Enter opens something), `WOS_ROW_PLAIN`,
`WOS_ROW_SWITCH` (with `on`), or `WOS_ROW_INFO` (shown without a focus: ↑ ↓ go past it to the
next row that can take the focus, or one row on when there is none within three rows, so that
rows of information scroll into view; `choose` and the menu then get that row).

A `WOS_LIST` with `paint(x, y, w, h)` draws its rows itself, in a look of its own (a table, rows
of another height); the SDK still keeps the focus, the keys and the rows the test channel shows,
so the app draws `focus` from `row()` as it likes and keeps it in view. `title_right` is then
the app's to draw as well (the test channel still has it).

## Actions

An action is a key that does something on a screen: its word in the key bar, its line in the
help, and a function.

```c
static const wos_action keys[] = {
	{ WOS_KEY_ENTER, "work out", "Work the sum out" },	/* describes Enter, no function */
	{ WOS_KEY_OPTIONS, "White 100%", "White at full brightness", show, 0 },
	{ WOS_KEY_TAB, "deg/rad", "Degrees or radians", toggle },
	{ WOS_KEY_ARROWS, 0, "Step through the modes", step },	/* fn gets -1 or +1 */
	{ 0 }
};
```

In a ■ menu (`.menu`, the same kind of table), an entry's `flags` can start a group under a line
(`WOS_SEP`) or mark it destructive, in red (`WOS_DANGER`), and `value` puts a short value on the
right, such as the present choice: `{ 1, "Sort by…", 0, sort, 0, 0, "Signal" }`.

From that one table the SDK makes the key dispatch, the key bar and the help, so a key cannot be
in the bar and missing from the help:

- The key bar: Enter first, then ■ ▲ ✕ in that order, then other keys with a word, then the
  circle, clover and diamond small and stacked with "log", "settings" and "help", and Esc on
  the right with one of its words: close, back, clear (cancel in a pop-up). What does not fit
  drops out from the end, "Enter open" first. An action without a word is only in the help.
- The help: the screen's title, one or two sentences (`about`), every key with its line, then
  Esc, the circle, clover and diamond and the logo key.
- A screen's `notes` go in the help between the about and the keys: headings with their text,
  ended by `{ 0 }`, such as what the thing in focus means technically
  (`{ "THIS PACKET", why }`). `update()` may point them at new text. A help taller than the
  screen scrolls with up and down, with a scroll bar on its right.
- `WOS_KEY_ARROWS`, `WOS_KEY_LEFTRIGHT` and `WOS_KEY_UPDOWN` are groups: the function gets the
  step.

The circle (log), clover (settings) and diamond (help) belong to the SDK on every screen, and Esc
too. The keys by role are `WOS_KEY_OPTIONS` (■, a context menu), `WOS_KEY_MAIN` (▲, the main
action) and `WOS_KEY_SECOND` (✕, the second), as the design system says when to use them.

Esc peels off one layer: a running action is aborted; a pop-up closes; an entry's typed text is
cleared; a screen goes back (after "Discard changes?" when it has unsaved work); the first screen
closes the app. Logo+L is standby, never the app's: the app does not see it.

## Questions, text and messages

| Call | What |
|---|---|
| `wos_ask(title, body, "Keep|Delete", safe, danger, done)` | A question as the design's dialog: the choices as rows, the focus on the safe one, the destructive one in red; `done(i)` with the choice, or -1 on Esc |
| `wos_ask_text(title, explain, text, done)` | Text typed in a pop-up: the field with the text and its cursor, the explanation under it (up to four lines); on Enter `done(text)` returns 0 to close, or what is wrong, which shows in red and keeps it open; Esc cancels |
| `wos_ask_text_as(title, explain, text, "rename", done)` | The same, with Enter's word in its hints instead of "save" |
| `wos_message("Saved")` | A short line over the key bar for two seconds |

A screen with `.busy` set ("Typing") has an action running: a pop-up with its name, `.busy_sub`
under it when set (what it works on now), and, while `.progress` is 0 to 1000, a bar; no key acts
but Esc, which calls `.abort()` (the design's Esc, step 1). The app clears `.busy` when the action
ends. A canvas with `.release` also gets the keys
let go, for what is held down (a mouse button, a fast move).

A screen with `.dirty` set has unsaved work: Esc there asks "Discard changes?" with "Keep editing"
focused, and goes back only on "Discard" (the design's rule: Esc never discards without asking).

## Settings

```c
static const wos_setting settings[] = {
	{ "angle", "Angle unit", "For sin, cos and tan.", WOS_CHOICE, "deg", "deg=Degrees|rad=Radians",
	  .changed = angle },
	{ "sound", "Sound", 0, WOS_SWITCH, "1" },
	{ "speed", "Speed", 0, WOS_SLIDER, "5", .min = 1, .max = 10, .unit = "km/h" },
	{ "nick", "Nickname", "Shown to others", WOS_TEXT, "anon" },
	{ 0 }
};
```

The clover's screen shows them as rows: a switch flips on Enter, a choice opens a pop-up list
with the present one ticked, a slider moves with ← →, a text opens the text pop-up. A change is
written at once to `APP_CONFIG/settings` (`key=value` lines, written whole and synced) and
`changed()` is called.
A `WOS_LIST` screen with `.fields` is a form: the same kinds of rows from its own table, kept
the same way (a new item's name, size and colour, before the app makes it).

The app reads a setting with `wos_get(key, 0)` (the schema's default when none is set) or
`wos_get_int(key, def)`, and writes one with `wos_set` or `wos_set_int`; a key that is not in
the schema is kept the same way but not shown (the flashlight keeps its mode so).

## The log

`wos_log("text")` adds a line: the circle's screen shows the last 40, the newest at the bottom,
and each goes to stderr too, which `apprun` keeps in `/tmp/app-<id>.log`.

## Sensors

`whyos/dev.h` reads the badge's sensors, found by name so their order does not matter:
`wos_env_read(&e)` the BME680's temperature (centi-°C), humidity (centi-%) and pressure
(deci-kPa), `wos_accel_read(&a)` the BMI270's acceleration in milli-g. Both return 0 when they
read, and look for the device again after a failure. `wos_add_fixed(buf, v, digits, size)` writes
such a value with its decimals. The sensor panel (`../sdapps/sensorpanel`) uses them.

## The rest of core.h

| Call | What |
|---|---|
| `wos_path(place, name, buf, size)` | A path in `WOS_CONFIG`, `WOS_DATA` (on the card), `WOS_CACHE`, `WOS_DIR` (the app's own files) or `WOS_TMP` (`/tmp/app-<id>`), made when missing |
| `wos_read_file`, `wos_write_file` | A small file whole; written to `.new`, synced and renamed, so a reset leaves the old file or the new one |
| `wos_ms()`, `wos_clock_set()` | Monotonic milliseconds; whether NTP has set the wall clock (the badge keeps no time when off) |
| `wos_keep_on()` | The screen stays on, as a key would; `.keep_on = 1` in the app does it every 5 s, never in standby |
| `wos_standby()` | Whether the badge is in standby |
| `wos_backlight(duty)` | The backlight while the app runs, 10 to 80; `apprun` puts the system's back afterwards |
| `wos_copy`, `wos_add`, `wos_add_int`, `wos_int` | Text without stdio |

`.tick` and `.tick_ms` in the app call a function every so often (a clock, a sensor), after which
the SDK draws. `.quit` runs before the end, on Esc, when the system ends the app (SIGTERM from
`apprun`) or `wos_quit()`.

The logo key does not end an app: the system pauses it and brings it back later, with everything
as it was (`../docs/APPS.md`, "Pausing"). `.suspend` runs
when the app is paused: save what needs saving there, as a paused app may not come back.
`.resume` runs when the app continues, before the SDK
draws the screen again; it is the place to undo what `.suspend` did and to read again what may
have changed meanwhile. Both are optional, and a pause calls each once.

| Signal | What the SDK does |
|---|---|
| SIGTSTP (a pause) | Finishes the key or frame at hand, calls `.suspend`, and stops the app (SIGSTOP to itself) |
| SIGCONT | After a pause: lets go of Shift, Ctrl, Alt and Fn, calls `.resume`. Then it draws the whole screen again. It also comes without a pause (after a screenshot), and then only draws |
| SIGTERM, SIGHUP, SIGINT | Finishes the key or frame at hand, calls `.quit` and ends. A paused app that gets SIGTERM runs `.resume` and then `.quit` |

Keys pressed while the app was paused do not reach it. A canvas that tracks held keys (`.release`)
gets no release for a key that was down at the pause: forget them in `.resume`.

## Testing

An app's program has no test code. Its tests are in `tests/` beside it:

```python
from whyos_testing import App

def test_red(tmp_path):
    app = App(["flashlight.c"], "flashlight", tmp=tmp_path)
    app.advance(2)                      # the first two seconds pass
    app.press("✕")
    assert app.screen["colour"] == "#ff0000"
    assert app.backlight == 80
    assert app.settings == {"mode": "2"}
    app.check()
```

`App` builds the app's own C for the computer under the sandbox's simulation
(`../sandbox/test/sbsim.c`): its system calls meet what they meet on the badge, the sandbox's
rules for every path, the panel, the keypad, standby, a pause, the end by the system, on a clock that moves only
when the app waits, so ten minutes take a second and every run repeats exactly.

| Part | What |
|---|---|
| `press("Enter", "◆", "Fn+Esc", "x")`, `type("12*7")` | Keys by their names on the badge |
| `advance(seconds)` | The clock moves on |
| `screen` | What the screen shows, as data: kind, eyebrow, title, rows and focus, the line and result, the key bar, an open pop-up with its items or keys, the log, the settings |
| `pixels`, `pixel(x, y)`, `shot(path)` | The panel, and a PNG of it |
| `settings`, `backlight`, `closed`, `report` | APP_CONFIG/settings, the duty set last, whether it ended, the simulation's report |
| `check()` | No access outside the app's places, no torn frame, the screen drawn in bands equal to it drawn whole |
| `env` | `SBSIM_STANDBY="10000-20000"`, `SBSIM_TERM=3000` (the system ends the app), `SBSIM_PAUSE="2000:60000"` (paused at 2 s for a minute; more with commas), `SBSIM_CONT=2000` (SIGCONT without a pause), `PERMISSIONS=...` |

`screen` comes from the SDK's test channel: when `/tmp/app-<id>/test` exists as the app starts
(or `WOS_TEST` names a directory), the SDK writes what the screen shows to `screen` in it after
every frame, as JSON, and takes keys from the FIFO `keys` (a key code per line; `+code` and
`-code` hold and let go of Shift or Fn). Without that directory it opens nothing. On the badge
a test makes the directory over SSH and starts the app from the menu.

The app's logic is tested without a screen in `tests/unit/*.c` with `whyos/check.h`, built with
the logic files and not the app's `main()`; `whyos_testing.unit()` builds and runs one.

```
python3 -m pytest sdapps/calc/tests      # or: sdk/tools/whyos-sdk test sdapps/calc
```

## Building

With the badge's toolchain, as every app in `../sdapps/` (`../BUILDING.md`):

```
riscv32-buildroot-linux-uclibc-gcc -Os -fPIC -static -ffunction-sections -fdata-sections \
    -I sdk/include -I libwb app.c -Wl,--gc-sections -Wl,--no-relax '-Wl,-elf2flt=-r -s 16384' -o app
```

`sdk/tools/whyos-sdk build <dir>` does this with the toolchain of a badge build (`BR_OUT`), and
`sdapps/build.sh` for the apps in this repository (`sdk_app` in it).

## Limits

- No stdio in the SDK, no floating point in it, no `mmap`: programs are FLAT, NOMMU and
  soft-float (`../sdapps/README.md`, "Building").
- One entry screen per app: its line and earlier lines are the SDK's.
- One question or text pop-up at a time; a text is one line of up to 120 bytes.
- The editor wraps and reaches the first 200 lines of a text.
- The help lists up to 12 keys: the screen's actions and own keys as far as they fit, then always
  Esc, the circle, clover, diamond and the logo key. It holds up to 128 rows: lines of text,
  headings and keys.
- A pop-up list shows up to 24 items, without a filter; a test's screen description has a list's
  first 64 rows.
- 32 settings of up to 71 characters; 40 log lines of up to 95.
- Pop-ups are drawn in bands, so their glass is not blurred (`../libwb/README.md`).
- The SDK's version is `WOS_SDK_VERSION`; until 1.0 its calls may change.
