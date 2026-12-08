#!/usr/bin/env python3
"""OpenTyrian's badge code in the sandbox's simulation (sandbox/test/sbsim.c): through
/dev/ppa and /dev/fb0, with the policy and a virtual clock. It plays a level by script.

    python3 sdapps/opentyrian/test_opentyrian.py SOURCE DATA [--shots DIR]

SOURCE is an unpacked OpenTyrian with patches/ applied, DATA the Tyrian 2.1 data.
--shots keeps the screens, as PPM in DIR.
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "..", "sandbox", "test"))
import sbsim  # noqa: E402

ENTER, ESC, UP, LEFT, RIGHT, DOWN, SQUARE = 28, 1, 103, 105, 106, 108, 59
SHOW_Y, SHOW_H = 85, 550
APP = "/mnt/sd/badge/apps/opentyrian"

# title, Start New Game, on through the menus to Play Next Level, then fire and move
KEYS = [(7000, ENTER), (8500, ENTER), (10000, ENTER), (11500, ENTER)]
KEYS += [(13000, DOWN), (13500, DOWN), (14000, DOWN), (14500, DOWN), (15000, ENTER)]
KEYS += [(t, SQUARE) for t in range(18000, 30000, 400)]
KEYS += [(t, LEFT if t % 800 else RIGHT) for t in range(18200, 30000, 400)]
SHOTS = [6500] + list(range(18000, 31000, 1500))


def sandbox_kb():
    with open(os.path.join(HERE, "app.conf")) as f:
        return int(re.search(r"^SANDBOX=(\d+)", f.read(), re.M).group(1))


def stack_bytes():
    with open(os.path.join(HERE, "..", "build.sh")) as f:
        return int(re.search(r'-s (\d+) "\$s/opentyrian"', f.read()).group(1))


def main():
    source, data = sys.argv[1:3]
    tmp = tempfile.mkdtemp()
    build = os.path.join(tmp, "src")
    shutil.copytree(source, build)
    shutil.copy(os.path.join(HERE, "sdl", "sdl_badge.c"), os.path.join(build, "src"))
    shutil.copy(sbsim.SIM_C, os.path.join(build, "src"))
    flags = " ".join(["-D_GNU_SOURCE"] + sbsim.INCLUDE + ["-I" + os.path.join(HERE, "sdl")])
    make = ["make", "-s", "-j8", "PKG_CONFIG=false", "PLATFORM=UNIX", "WITH_NETWORK=false",
            "TYRIAN_DIR=/nonexistent", "VCS_IDREV=echo test", "CFLAGS=-O1 -g -w -fsanitize=address",
            "LDFLAGS=-fsanitize=address", "CPPFLAGS=" + flags]
    subprocess.run(make, cwd=build, check=True, capture_output=True)
    exe = os.path.join(build, "opentyrian")
    out = sys.argv[sys.argv.index("--shots") + 1] if "--shots" in sys.argv else os.path.join(tmp, "shots")

    def run(name, prepare=None, **kw):
        root = os.path.join(tmp, "root-" + name)
        sbsim.tree(root, "opentyrian")
        if prepare:
            prepare(root)
        os.symlink(os.path.abspath(data), os.path.join(root, APP[1:], "data"))
        return root, sbsim.run(exe, root, os.path.join(out, name), "opentyrian", args=["--data=%s/data" % APP], **kw)

    # a level through the PPA, with every copy and scaling as late as can be
    root, r = run("ppa", keys=KEYS, shots=SHOTS, end=31000)
    assert r["status"] == 0, r["stderr"][-400:]
    assert r["ppa_frames"] > 500 and r["ppa_bad"] == 0 and r["ppa_again"] == 0, r
    assert r["fb_rows"] == 720, "frames went through /dev/fb0: %d rows" % r["fb_rows"]
    assert r["torn"] == 0, r["first_torn"]
    assert r["ioctls_refused"] == 0, r
    # the game looks for its data and settings in a few places, as it should
    unknown = [p for p in r["refused"] if p[0] != "read" and not p[1].startswith("/root/.whyos/config/opentyrian")]
    assert not unknown, unknown
    assert r["heap_peak"] < sandbox_kb() * 1024, r["heap_peak"]
    # the host has megabytes of stack, the badge what build.sh gives it: over that it runs into
    # the game's variables
    assert r["stack_peak"] < stack_bytes(), r["stack_peak"]
    title = sbsim.pixels(os.path.join(out, "ppa"), 6500)
    # the bars above and under the picture stay black, the picture does not
    assert not any(title[:SHOW_Y * 720 * 3]) and not any(title[(SHOW_Y + SHOW_H) * 720 * 3:])
    assert any(title[SHOW_Y * 720 * 3:(SHOW_Y + SHOW_H) * 720 * 3])
    shown = {sbsim.pixels(os.path.join(out, "ppa"), t) for t in SHOTS}
    assert len(shown) >= len(SHOTS) - 2, "the screen stood still"
    print("ppa: %d frames, heap %d KB" % (r["ppa_frames"], r["heap_peak"] // 1024))

    # a scaler from the game's menu that doubles: still the PPA; one that goes past it: /dev/fb0
    for scaler, ppa in (("Scale2x", True), ("3x", False)):
        def conf(root, text="section 'video'\n\titem 'scaler' '%s'\n" % scaler):
            os.makedirs(os.path.join(root, "root/.whyos/config/opentyrian/opentyrian"))
            with open(os.path.join(root, "root/.whyos/config/opentyrian/opentyrian/opentyrian.cfg"), "w") as f:
                f.write(text)
        _, c = run("scaler-" + scaler, end=5000, prepare=conf)
        assert c["status"] == 0 and c["torn"] == 0 and (c["ppa_frames"] > 0) == ppa, (scaler, c)
        assert (c["fb_rows"] > 720) != ppa, (scaler, c)

    # no /dev/ppa: the same picture through /dev/fb0
    _, f = run("fb", shots=[6500], end=7000, SBSIM_NO_PPA=1)
    assert f["status"] == 0 and f["fb_rows"] > 0 and f["ppa_frames"] == 0 and f["torn"] == 0, f
    fb = sbsim.pixels(os.path.join(out, "fb"), 6500)
    differ = sum(fb[i] != title[i] for i in range(0, len(fb), 97))
    assert differ < len(fb) // 97 // 4, "the two ways show another picture: %d" % differ

    # the PPA says EAGAIN for a while: drawn through /dev/fb0 meanwhile, and back
    _, g = run("again", keys=KEYS, end=26000, SBSIM_PPA_OFF="20000-22000")
    assert g["status"] == 0 and g["ppa_again"] > 10 and g["fb_rows"] > 720 and g["torn"] == 0, g
    assert g["ppa_frames"] > r["ppa_frames"] // 2, "it did not go back to the PPA: %s" % g

    # the logo key: SIGTERM from apprun ends it
    _, t = run("term", end=20000, SBSIM_TERM=5000)
    assert t["status"] == 0 and t["end_ms"] < 6000, t

    # one buffer instead of two turns: this must show, or the rest proves nothing
    with open(os.path.join(build, "src", "sdl_badge.c")) as f:
        text = f.read()
    assert "turn ^= 1;" in text
    with open(os.path.join(build, "src", "sdl_badge.c"), "w") as f:
        f.write(text.replace("turn ^= 1;", ""))
    subprocess.run(make, cwd=build, check=True, capture_output=True)
    _, b = run("one-buffer", keys=KEYS, end=22000)
    assert b["torn"] > 0, "a torn picture went unseen"
    with open(os.path.join(build, "src", "sdl_badge.c"), "w") as f:
        f.write(text)
    subprocess.run(make, cwd=build, check=True, capture_output=True)

    # keys and what was drawn through the FIFO, as the badge test has them
    root, k = run("fifo", end=9000, SBSIM_FIFO="/tmp/app-opentyrian/opentyrian.keys 7000:28")
    with open(os.path.join(root, "tmp/app-opentyrian/opentyrian.where")) as w:
        assert re.search(r"^ppa [1-9]", w.read(), re.M)
    print("ok")


if __name__ == "__main__":
    main()
