#!/usr/bin/env python3
"""Commander Keen 4's badge code in the sandbox's simulation (sandbox/test/sbsim.c): through
/dev/ppa and /dev/fb0, with the policy and a virtual clock. It plays a level by script.

    python3 sdapps/keen4/test_keen4.py [--shots DIR]

In the build VM, after sdapps/build.sh keen4: the game runs on the computer with its memory
checked, and once more as a 32-bit RISC-V program under qemu-riscv32, built with the badge's
compiler and C library. Two runs keep the computer's pace and write the sound into a file
(sdapps/sound/bsound_sim.py): the level's music, and the PC speaker's effects.
"""
import concurrent.futures
import glob
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "..", "sandbox", "test"))
sys.path.insert(0, os.path.join(HERE, "..", "sound"))
import bsound_sim  # noqa: E402
import sbsim  # noqa: E402

ENTER, ESC, UP, LEFT, DOWN, Y = 28, 1, 103, 105, 108, 21
SQUARE, TRIANGLE, CROSS = 59, 60, 61
SHOW_Y, SHOW_H = 85, 550
APP = "/mnt/sd/badge/apps/keen4"
CC = os.path.expanduser("~/br-badge/host/bin/riscv32-buildroot-linux-uclibc-gcc")
SRC = glob.glob(os.path.expanduser("~/sdapps/src/omnispeak-*/src"))[0]
DATA = os.path.expanduser("~/br-badge/sdapps/badge/apps/keen4")
FLAGS = ["-std=gnu99", "-DWITH_KEEN4", "-DWHYOS", "-I" + SRC, "-I" + bsound_sim.HERE]
RATE = 22050		# sound.c's


def held(code, start, end):
    return [(t, code) for t in range(start, end, 120)]


# past the intro, past the title to the menu: New Game, Normal, the status screen, then
# north to the gate
LEVEL = [(3000, ENTER), (5000, ENTER), (7000, ENTER), (9000, ENTER), (12000, ENTER), (14000, ENTER)]
LEVEL += held(UP, 16000, 19500) + held(LEFT, 19600, 20400) + held(UP, 20500, 22000)
LEVEL += [(22200, SQUARE), (22800, SQUARE)]
# jump, fire, pogo on the spot, then a walk: the level starts at its right end
PLAY = [(26000, SQUARE), (27000, CROSS), (28000, TRIANGLE), (29000, TRIANGLE)] + held(LEFT, 30000, 34000)
# the menu, Save Game, the first place and its name, back to the menu, whose Esc asks to quit
SAVE = [(35000, ESC), (36500, UP), (37000, UP), (37500, ENTER), (39000, ENTER), (40500, ENTER), (42500, ESC),
        (44000, ESC), (45500, Y)]
AMMO = (slice(144, 180), slice(120, 195))	# rows and columns of the score box's ammo
SOUND_MODES = 518	# in the settings: the effects (0 off, 1 PC speaker, 2 AdLib) and the music (0, 1 AdLib)
OTHER = 0.25		# of the picture: the same scene differs by 2 %, another by 37 % and more


def sandbox_kb():
    with open(os.path.join(HERE, "app.conf")) as f:
        return int(re.search(r"^SANDBOX=(\d+)", f.read(), re.M).group(1))


def sources(shim=None):
    with open(os.path.join(HERE, "sources")) as f:
        return [os.path.join(SRC, n) for n in f.read().split()] + [shim or os.path.join(HERE, "badge.c"),
                                                                   os.path.join(HERE, "sound.c")]


def build_rv32(exe, tmp):
    """The badge's compiler and C library, with sbsim's calls in place of the system's."""
    flags = FLAGS + ["-O1", "-g", "-static", "-w"] + sbsim.INCLUDE

    def compile_one(src):
        obj = os.path.join(tmp, os.path.basename(src) + ".o")
        subprocess.run([CC] + flags + ["-c", src, "-o", obj], check=True)
        return obj

    with concurrent.futures.ThreadPoolExecutor(os.cpu_count()) as pool:
        objs = list(pool.map(compile_one, sources() + [sbsim.SIM_C]))
    subprocess.run([CC, "-static"] + objs + bsound_sim.objects(tmp, CC) + bsound_sim.LIBS + ["-o", exe], check=True)


def region(pixels, rows, cols):
    return b"".join(pixels[(y * 720 + cols.start) * 3:(y * 720 + cols.stop) * 3] for y in range(rows.start, rows.stop))


def differing(a, b):
    return sum(a[i] != b[i] for i in range(0, len(a), 97)) / (len(a) / 97)


def main():
    tmp = tempfile.mkdtemp()
    exe = os.path.join(tmp, "keen4-sim")
    sound = bsound_sim.objects(tmp) + bsound_sim.LIBS
    sbsim.build(exe, sources() + sound, flags=FLAGS)
    out = sys.argv[sys.argv.index("--shots") + 1] if "--shots" in sys.argv else os.path.join(tmp, "shots")
    args = ["/GAMEPATH", APP, "/USERPATH", "/mnt/sd/badge/appdata/keen4"]

    def tree(name):
        root = os.path.join(tmp, "root-" + name)
        sbsim.tree(root, "keen4")
        for f in glob.glob(os.path.join(DATA, "*")):
            if f.upper().endswith(".CK4"):
                shutil.copy(f, os.path.join(root, APP[1:]))
        return root

    def run(name, exe=exe, root=None, **kw):
        root = root or tree(name)
        return root, sbsim.run(exe, root, os.path.join(out, name), "keen4", args=args, timeout=500, **kw)

    def shot(name, at):
        return sbsim.pixels(os.path.join(out, name), at)

    # a level through the PPA, with every copy and scaling as late as can be, a save and Quit
    shots = [4000, 11000, 15000, 25000, 26400, 27900, 29500, 34000, 34800]
    root, r = run("ppa", keys=LEVEL + PLAY + SAVE, shots=shots, end=48000)
    assert r["status"] == 0, r["stderr"][-400:]
    assert r["ppa_frames"] > 500 and r["ppa_bad"] == 0 and r["ppa_again"] == 0, r
    assert r["fb_rows"] == 720, "frames went through /dev/fb0: %d rows" % r["fb_rows"]
    assert r["torn"] == 0, r["first_torn"]
    assert r["ioctls_refused"] == 0 and not r["refused"], r
    assert r["heap_peak"] < sandbox_kb() * 1024, r["heap_peak"]
    assert r["end_ms"] < 47000, "Quit did not end it: %d" % r["end_ms"]
    # a VGA's 70 frames a second, also while the game only waits for a key
    assert r["ppa_frames"] <= r["end_ms"] * 71 // 1000, r
    title = shot("ppa", 4000)
    # the bars above and under the picture stay black, the picture does not
    assert not any(title[:SHOW_Y * 720 * 3]) and not any(title[(SHOW_Y + SHOW_H) * 720 * 3:])
    assert any(title[SHOW_Y * 720 * 3:(SHOW_Y + SHOW_H) * 720 * 3])
    shown = [shot("ppa", t) for t in shots]
    assert len(set(shown)) == len(shots), "the screen stood still"
    # a sound ended and the level came up: not the map's picture, or a fade that stays
    assert differing(shot("ppa", 25000), shot("ppa", 15000)) > OTHER, "no level"
    # the cross fired: the ammo in the score box went down, and only then
    assert region(shot("ppa", 25000), *AMMO) == region(shot("ppa", 26400), *AMMO), "ammo without a shot"
    assert region(shot("ppa", 26400), *AMMO) != region(shot("ppa", 27900), *AMMO), "the shot did not count"
    # walking left scrolls the level
    assert differing(shot("ppa", 29500), shot("ppa", 34000)) > OTHER, "the level did not scroll"
    data = os.path.join(root, "mnt/sd/badge/appdata/keen4")
    saves = glob.glob(os.path.join(data, "*"))
    assert any(re.search(r"SAVEGAM0\.CK4$", s, re.I) for s in saves), saves
    assert any(s.upper().endswith("CFG") for s in saves), saves
    print("ppa: %d frames, heap %d KB" % (r["ppa_frames"], r["heap_peak"] // 1024))

    # the saved game, in a new run: the menu's Load Game, its first place and a key for its message
    _, l = run("load", root=root, keys=[(3000, ENTER), (5000, ENTER), (6500, DOWN), (7000, ENTER), (8500, ENTER), (11000, ENTER)],
               shots=[13000], end=13500)
    assert l["status"] == 0 and not l["refused"], l
    # the camera centres on Keen again, so what counts is the shot he had fired: 84, not 85
    assert region(shot("load", 13000), *AMMO) == region(shot("ppa", 34800), *AMMO), "not the saved game"
    assert region(shot("load", 13000), *AMMO) != region(shot("ppa", 25000), *AMMO), "not the saved game"
    assert differing(shot("load", 13000), shot("ppa", 15000)) > OTHER, "no level"

    # the saved game again at the computer's pace, its sound into a file: the level's music
    load = [(3000, ENTER), (5000, ENTER), (6500, DOWN), (7000, ENTER), (8500, ENTER), (11000, ENTER)]
    wav = os.path.join(tmp, "music.raw")
    took = time.monotonic()
    _, m = run("music", root=root, keys=load, end=13500, SBSIM_REALTIME=1, BSOUND_FILE=wav)
    took = time.monotonic() - took
    assert m["status"] == 0 and not m["refused"], m
    music = bsound_sim.samples(wav)
    # 22050 a second of the computer's clock, from the sound's start to the end
    assert 0.6 * took < len(music) / RATE < took, (len(music), took)
    assert bsound_sim.loudest(music, RATE, 13500, 0, 9000) == 0, "sound before the level"
    assert bsound_sim.loudest(music, RATE, 13500, 12000, 13500) > 2000, "no music"

    # the PC speaker and no music, as the settings can have them: the effects of the level and
    # the shot (what the creatures do, and so their sounds, differs from run to run)
    cfg = [c for c in glob.glob(os.path.join(root, "mnt/sd/badge/appdata/keen4/*")) if re.search(r"CONFIG\.CK4$", c, re.I)][0]
    with open(cfg, "r+b") as f:
        f.seek(SOUND_MODES)
        f.write(struct.pack("<hh", 1, 0))
    wav = os.path.join(tmp, "speaker.raw")
    _, e = run("speaker", root=root, keys=load + [(14000, CROSS)], end=15500, SBSIM_REALTIME=1, BSOUND_FILE=wav)
    assert e["status"] == 0 and not e["refused"], e
    beeps = bsound_sim.samples(wav)
    assert bsound_sim.loudest(beeps, RATE, 15500, 0, 9000) == 0, "sound before the level"
    assert bsound_sim.loudest(beeps, RATE, 15500, 14000, 15500) > 4000, "no PC speaker"
    print("sound: %.1f s of music in %.1f s, loudest %d; the PC speaker %d" % (
        len(music) / RATE, took, bsound_sim.loudest(music, RATE, 13500, 12000, 13500),
        bsound_sim.loudest(beeps, RATE, 15500, 14000, 15500)))

    # a press and its release in one look at the keypad: the game still sees the key
    _, a = run("tap", keys=LEVEL, SBSIM_TAPS="27000:%d" % CROSS, shots=[26400, 27900], end=28000)
    assert region(shot("tap", 26400), *AMMO) != region(shot("tap", 27900), *AMMO), "a short press went unseen"

    # the logo key: SIGTERM from apprun ends it, and the settings are written
    root, t = run("term", end=20000, SBSIM_TERM=5000)
    assert t["status"] == 0 and t["end_ms"] < 6000, t
    assert any(s.upper().endswith("CFG") for s in glob.glob(os.path.join(root, "mnt/sd/badge/appdata/keen4/*"))), "no settings"

    # no /dev/ppa: the same picture through /dev/fb0
    _, f = run("fb", keys=[(3000, ENTER)], shots=[4000], end=4500, SBSIM_NO_PPA=1)
    assert f["status"] == 0 and f["fb_rows"] > 720 and f["ppa_frames"] == 0 and f["torn"] == 0, f
    assert differing(shot("fb", 4000), title) < 0.34, "the two ways show another picture"

    # the PPA says EAGAIN for a while: drawn through /dev/fb0 meanwhile, and back
    _, g = run("again", end=9000, SBSIM_PPA_OFF="4000-6000")
    assert g["status"] == 0 and g["ppa_again"] > 5 and g["fb_rows"] > 720 and g["torn"] == 0, g
    assert g["ppa_frames"] > 100, "it did not go back to the PPA: %s" % g

    # keys and what was drawn through the FIFO, as the badge test has them
    root, k = run("fifo", end=6000, SBSIM_FIFO="/tmp/app-keen4/keen4.keys 3000:28")
    with open(os.path.join(root, "tmp/app-keen4/keen4.where")) as w:
        where = dict(line.split() for line in w)
    assert int(where["ppa"]) > 10 and where["fb"] == "0", where

    # one buffer instead of two turns: this must show, or the rest proves nothing
    with open(os.path.join(HERE, "badge.c")) as f:
        text = f.read()
    assert "turn ^= 1;" in text
    bad = os.path.join(tmp, "badge_bad.c")
    with open(bad, "w") as f:
        f.write(text.replace("turn ^= 1;", ""))
    one = os.path.join(tmp, "one-buffer")
    sbsim.build(one, sources(bad) + sound, flags=FLAGS + ["-I" + HERE])
    _, b = run("one-buffer", exe=one, end=4000)
    assert b["torn"] > 0, "a torn picture went unseen"

    # the same level as the badge's program: 32 bits, its C library. Under qemu-riscv32 no
    # thread starts, so bsound does not either: the game plays on without sound.
    rv32 = os.path.join(tmp, "keen4-rv32")
    build_rv32(rv32, tmp)
    wav = os.path.join(tmp, "rv32.raw")
    _, v = run("rv32", exe=rv32, keys=LEVEL + PLAY, shots=[25000, 34000], end=35000, BSOUND_FILE=wav)
    assert v["status"] == 0 and v["torn"] == 0 and not v["refused"], v
    assert not os.path.exists(wav), "a thread under qemu-riscv32: test its sound as well"
    assert differing(shot("rv32", 25000), shot("ppa", 25000)) < 0.1, "32 bits show another level"
    print("rv32: %d frames" % v["ppa_frames"])

    shutil.rmtree(tmp, ignore_errors=True)
    print("ok")


if __name__ == "__main__":
    main()
