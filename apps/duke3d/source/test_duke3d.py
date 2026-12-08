#!/usr/bin/env python3
"""Duke Nukem 3D's badge code in the sandbox's simulation (sandbox/test/sbsim.c): through
/dev/ppa and /dev/fb0, with the policy and a virtual clock. It plays a level by script.

    python3 sdapps/duke3d/test_duke3d.py [--shots DIR]

In the build VM, after sdapps/build.sh duke3d: the game keeps pointers in 32-bit integers,
so this builds it with the badge's compiler and runs it as a 32-bit RISC-V program under
qemu-riscv32, where a 64-bit computer would cut them off. There it cannot start a thread, so
its sound plays on the simulation's clock in the game's thread (sdapps/sound/bsound_sim.c).
"""
import concurrent.futures
import glob
import os
import re
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "..", "sandbox", "test"))
sys.path.insert(0, os.path.join(HERE, "..", "sound"))
import bsound_sim  # noqa: E402
import sbsim  # noqa: E402

ENTER, ESC, TAB, UP, LEFT, RIGHT, DOWN = 28, 1, 15, 103, 105, 106, 108
SQUARE, TRIANGLE, CROSS, CIRCLE, CLOUD = 59, 60, 61, 62, 63
BACKSPACE, Y = 14, 21
SHOW_Y, SHOW_H = 85, 550
FRAME_MS = 40		# a game that never waits: what a frame takes, roughly
RATE = 22050		# the mixer's (patches/0002-sound.patch)
SRC = os.path.expanduser("~/sdapps/src")
CC = os.path.expanduser("~/br-badge/host/bin/riscv32-buildroot-linux-uclibc-gcc")

# New Game, the episode and the skill, then a walk with all that the thumbs do
LEVEL = [(3000, ENTER), (5000, ENTER), (7000, ENTER)]
PLAY = [(t, UP) for t in range(14000, 16000, 200)] + [(16000, LEFT), (16300, LEFT), (17000, SQUARE), (17500, SQUARE),
        (18000, UP), (18500, CROSS), (19000, CIRCLE), (20000, TRIANGLE), (21000, CLOUD), (23000, CLOUD)]
# off the map, the menu, Save Game, the first place, and its name
SAVE = [(25000, ESC), (26000, ESC), (27500, DOWN), (28500, ENTER), (30000, ENTER), (31500, ENTER), (33000, ENTER)]


# the next place, with a name typed in: every letter and digit, a b c with c wiped first
TYPED = (30, 48, 46, BACKSPACE, 32, 18, 33, 34, 35, 23, 36, 37, 38, 50, 49, 24, 25, 16, 19)
TYPED2 = (31, 20, 22, 47, 17, 45, 21, 44, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 39)
NAME, NAME2 = b"ABDEFGHIJKLMNOPQR", b"STUVWXYZ1234567890;"


def typing(start, codes):
    return [(start + 400 * i, c) for i, c in enumerate(codes)]


def sandbox_kb():
    with open(os.path.join(HERE, "app.conf")) as f:
        return int(re.search(r"^SANDBOX=(\d+)", f.read(), re.M).group(1))


def stack_bytes():
    with open(os.path.join(HERE, "..", "build.sh")) as f:
        return int(re.search(r"build_duke3d\(\).*?flat (\d+)", f.read(), re.S).group(1))


def save_name(root, n):
    with open(os.path.join(root, "mnt/sd/badge/appdata/duke3d/game%d.sav" % n), "rb") as f:
        return f.read()[26:45].split(b"\0")[0]


def build(exe, tmp, shim=None):
    """The badge's sources with sbsim's calls in place of the system's."""
    s = os.path.join(SRC, "duke3d")
    with open(os.path.join(HERE, "flags")) as f:
        flags = f.read().split()
    flags += ["-O1", "-g", "-static", "-w", "-I" + os.path.join(HERE, "sdl"), "-I" + bsound_sim.HERE]
    flags += ["-I" + os.path.join(s, d) for d in ("compat", "Engine", "Game", "audiolib")]
    flags += sbsim.INCLUDE
    with open(os.path.join(HERE, "sources")) as f:
        sources = [os.path.join(s, n) for n in f.read().split()]
    sources += [shim or os.path.join(HERE, "sdl", "sdl_badge.c"), sbsim.SIM_C]

    def compile_one(src):
        obj = os.path.join(tmp, os.path.basename(src) + ".o")
        if not os.path.exists(obj) or src == sources[-2]:
            subprocess.run([CC] + flags + ["-c", src, "-o", obj], check=True)
        return obj

    with concurrent.futures.ThreadPoolExecutor(os.cpu_count()) as pool:
        objs = list(pool.map(compile_one, sources))
    # no thread under qemu-riscv32: bsound on the simulation's clock instead
    sound = bsound_sim.objects(tmp, CC, thread=False) + bsound_sim.LIBS
    subprocess.run([CC, "-static"] + objs + sound + ["-o", exe], check=True)


def main():
    tmp = tempfile.mkdtemp()
    grp = glob.glob(os.path.join(SRC, "dl", "RetroESP32-P4-*", "SDcard", "roms", "duke3d", "duke3d.grp"))[0]
    exe = os.path.join(tmp, "duke3d-sim")
    build(exe, tmp)
    out = sys.argv[sys.argv.index("--shots") + 1] if "--shots" in sys.argv else os.path.join(tmp, "shots")

    def run(name, exe=exe, frame_ms=FRAME_MS, prepare=None, **kw):
        root = os.path.join(tmp, "root-" + name)
        sbsim.tree(root, "duke3d")
        os.link(grp, os.path.join(root, "mnt/sd/badge/appdata/duke3d/duke3d.grp"))
        if prepare:
            prepare(root)
        return root, sbsim.run(exe, root, os.path.join(out, name), "duke3d", SBSIM_FRAME_MS=frame_ms, timeout=500, **kw)

    # a level through the PPA, with every copy and scaling as late as can be, and a save
    shots = [2000, 4000, 6000, 12000, 15000, 18000, 22000, 24000, 27000, 29500, 31000, 32500, 36000]
    root, r = run("ppa", keys=LEVEL + PLAY + SAVE, shots=shots, end=37000)
    assert r["status"] == 0, r["stderr"][-400:]
    assert r["ppa_frames"] > 500 and r["ppa_bad"] == 0 and r["ppa_again"] == 0, r
    assert r["fb_rows"] == 720, "frames went through /dev/fb0: %d rows" % r["fb_rows"]
    assert r["torn"] == 0, r["first_torn"]
    assert r["ioctls_refused"] == 0, r
    # it looks for a level on disk first, and for its own program to sum up
    unknown = [p for p in r["refused"] if p[0] != "read"]
    assert not unknown, unknown
    assert r["heap_peak"] < sandbox_kb() * 1024, r["heap_peak"]
    assert r["stack_peak"] < stack_bytes(), r["stack_peak"]
    menu = sbsim.pixels(os.path.join(out, "ppa"), 2000)
    # the bars above and under the picture stay black, the picture does not
    assert not any(menu[:SHOW_Y * 720 * 3]) and not any(menu[(SHOW_Y + SHOW_H) * 720 * 3:])
    assert any(menu[SHOW_Y * 720 * 3:(SHOW_Y + SHOW_H) * 720 * 3])
    shown = [sbsim.pixels(os.path.join(out, "ppa"), t) for t in shots]
    assert len(set(shown)) >= len(shots) - 1, "the screen stood still"
    data = os.path.join(root, "mnt/sd/badge/appdata/duke3d")
    assert os.path.getsize(os.path.join(data, "game0.sav")) > 100000, "no saved game"
    print("ppa: %d frames, heap %d KB" % (r["ppa_frames"], r["heap_peak"] // 1024))

    # the sound into a file, on the game's clock to the run's end: the menu's sound at each
    # key and nothing between, then the level
    wav = os.path.join(tmp, "sound.raw")
    _, a = run("sound", keys=LEVEL + [(12000, SQUARE), (13000, SQUARE)], end=15000, BSOUND_FILE=wav)
    assert a["status"] == 0, a["stderr"][-400:]
    pcm = bsound_sim.samples(wav)
    start = 15000 - len(pcm) * 1000 // RATE
    assert 0 < start < 2500, "sound from %d ms" % start

    def loudest(t0, t1):
        return bsound_sim.loudest(pcm, RATE, 15000, t0, t1)

    assert loudest(2000, 2950) == 0 and loudest(3600, 4950) == 0, "sound without a key"
    assert loudest(3000, 3500) > 1000 and loudest(5000, 5500) > 1000, "the menu made no sound"
    assert loudest(12000, 14000) > 2000, "the level made no sound"
    print("sound: from %d ms, the menu %d, the level %d" % (start, loudest(3000, 3500), loudest(12000, 14000)))

    # names typed in, and the game back from the first save: what the status bar shows
    keys = LEVEL + [(t, SQUARE) for t in range(12000, 14400, 600)]
    keys += [(15000, ESC), (16000, DOWN), (17000, ENTER), (19000, ENTER)]       # Save Game, the first place
    keys += typing(20500, TYPED) + [(29000, ENTER)]
    keys += [(31000, ESC), (32000, ENTER), (34000, DOWN), (35000, ENTER)]       # again, the next place
    keys += typing(36500, TYPED2) + [(45000, ENTER)]
    keys += [(t, SQUARE) for t in range(47000, 48800, 600)]                     # ammo that the save has not
    keys += [(50000, ESC), (51000, DOWN), (52000, ENTER), (54000, UP), (55000, ENTER), (57000, Y)]
    root, n = run("names", keys=keys, shots=[14800, 49500, 60000], end=61000)
    assert n["status"] == 0, n["stderr"][-400:]
    assert save_name(root, 0) == NAME and save_name(root, 1) == NAME2, (save_name(root, 0), save_name(root, 1))
    bar = [sbsim.pixels(os.path.join(out, "names"), t)[546 * 720 * 3:630 * 720 * 3] for t in (14800, 49500, 60000)]
    assert bar[0] != bar[1], "firing changed nothing"
    assert bar[0] == bar[2], "the game did not come back as it was saved"

    # less room in the pool than the tiles ask for: they stop short of what apprun's guard needs
    def pool(root):
        os.makedirs(os.path.join(root, "proc"))
        with open(os.path.join(root, "proc/userpool"), "w") as f:
            f.write("size 14483456\nfree 5000000\nlargest 4000000\n")

    _, p = run("pool", prepare=pool, end=3000)
    assert p["status"] == 0 and p["heap_peak"] < 5000000 - (3584 << 10) + (1 << 20), p["heap_peak"]

    # the menu of a run that draws as fast as it can: the engine's pixel budget, which ran
    # out after 1.4 billion pixels without a 3D view, must stay gone
    _, m = run("menu", frame_ms=0, shots=[5000, 7000, 9000], end=9500)
    assert m["status"] == 0, m["stderr"][-400:]
    pics = [sbsim.pixels(os.path.join(out, "menu"), t) for t in (5000, 7000, 9000)]
    assert len(set(pics)) == 3, "the menu stood still"

    # settings written where they are ours, and the logo key: SIGTERM from apprun ends it
    root, t = run("term", end=20000, SBSIM_TERM=4000)
    assert t["status"] == 0 and t["end_ms"] < 5000, t
    assert os.path.exists(os.path.join(root, "mnt/sd/badge/appdata/duke3d/duke3d.cfg")), "no settings"

    # no /dev/ppa: the same picture through /dev/fb0
    _, f = run("fb", shots=[2000], end=2500, SBSIM_NO_PPA=1)
    assert f["status"] == 0 and f["fb_rows"] > 720 and f["ppa_frames"] == 0 and f["torn"] == 0, f
    fb = sbsim.pixels(os.path.join(out, "fb"), 2000)
    differ = sum(fb[i] != menu[i] for i in range(0, len(fb), 97))
    assert differ < len(fb) // 97 // 3, "the two ways show another picture: %d" % differ

    # the PPA says EAGAIN for a while: drawn through /dev/fb0 meanwhile, and back
    _, g = run("again", keys=LEVEL, end=16000, SBSIM_PPA_OFF="12000-13000")
    assert g["status"] == 0 and g["ppa_again"] > 5 and g["fb_rows"] > 720 and g["torn"] == 0, g

    # keys and what was drawn through the FIFO, as the badge test has them
    root, k = run("fifo", end=4000, SBSIM_FIFO="/tmp/app-duke3d/duke3d.keys 2000:28")
    with open(os.path.join(root, "tmp/app-duke3d/duke3d.where")) as w:
        where = dict(line.split() for line in w)
    assert int(where["ppa"]) > 10 and where["fb"] == "0", where

    # one buffer instead of two turns: this must show, or the rest proves nothing
    with open(os.path.join(HERE, "sdl", "sdl_badge.c")) as f:
        text = f.read()
    assert "turn ^= 1;" in text
    bad = os.path.join(tmp, "sdl_badge_bad.c")
    with open(bad, "w") as f:
        f.write(text.replace("turn ^= 1;", ""))
    one = os.path.join(tmp, "one-buffer")
    build(one, tmp, shim=bad)
    _, b = run("one-buffer", exe=one, end=4000)
    assert b["torn"] > 0, "a torn picture went unseen"

    shutil.rmtree(tmp, ignore_errors=True)
    print("ok")


if __name__ == "__main__":
    main()
