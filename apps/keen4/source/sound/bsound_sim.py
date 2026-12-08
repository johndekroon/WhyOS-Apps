"""bsound (bsound.h) in a test in the sandbox's simulation (sandbox/test/sbsim.c), in the build VM.

Its thread calls nothing of the simulation, so bsound.c is built without sbsim.h, and tinyalsa is
left out: with BSOUND_FILE set it writes what it would play into that file, at the pace of the
computer's clock. Run the game with SBSIM_REALTIME=1 to keep the two clocks together.

A program under qemu-riscv32 cannot start a thread (LinuxThreads' clone is refused there); it
links bsound_sim.c instead, which plays on the simulation's clock in the game's own thread.
"""
import array
import glob
import os
import subprocess

HERE = os.path.dirname(os.path.abspath(__file__))
TINYALSA = glob.glob(os.path.expanduser("~/sdapps/src/tinyalsa-*/include"))
LIBS = ["-lpthread", "-lm"]

# no sound card in the simulation
NO_CARD = r"""
#include <tinyalsa/pcm.h>
struct pcm *pcm_open(unsigned int card, unsigned int device, unsigned int flags, const struct pcm_config *config)
{ (void)card, (void)device, (void)flags, (void)config; return 0; }
int pcm_is_ready(const struct pcm *pcm) { (void)pcm; return 0; }
int pcm_close(struct pcm *pcm) { (void)pcm; return 0; }
int pcm_prepare(struct pcm *pcm) { (void)pcm; return 0; }
int pcm_writei(struct pcm *pcm, const void *data, unsigned int frames) { (void)pcm, (void)data, (void)frames; return -1; }
"""


def objects(tmp, cc="cc", thread=True):
    """bsound.c and a tinyalsa without a card, or bsound_sim.c, built with cc into tmp: objects to link."""
    if not thread:
        obj = os.path.join(tmp, "bsound_sim-%s.o" % os.path.basename(cc))
        subprocess.run([cc, "-O1", "-g", "-w", "-c", os.path.join(HERE, "bsound_sim.c"), "-o", obj], check=True)
        return [obj]
    if not TINYALSA:
        raise RuntimeError("no tinyalsa headers: run sdapps/build.sh with a game that has sound first")
    tag = os.path.basename(cc)
    stub = os.path.join(tmp, "nocard.c")
    with open(stub, "w") as f:
        f.write(NO_CARD)
    objs = []
    for src in (os.path.join(HERE, "bsound.c"), stub):
        obj = os.path.join(tmp, "%s-%s.o" % (os.path.basename(src)[:-2], tag))
        subprocess.run([cc, "-O1", "-g", "-w", "-I" + TINYALSA[0], "-c", src, "-o", obj], check=True)
        objs.append(obj)
    return objs


def samples(path):
    """The left channel of what bsound wrote."""
    a = array.array("h")
    with open(path, "rb") as f:
        a.frombytes(f.read())
    return a[0::2]


def loudest(s, rate, end_ms, start, stop):
    """The loudest sample from start to stop in ms of a run that ended at end_ms; the file ends then."""
    first = max(0, len(s) - (end_ms - start) * rate // 1000)
    last = max(0, len(s) - (end_ms - stop) * rate // 1000)
    return max((abs(x) for x in s[first:last]), default=0)


def loudest_at(s, rate, start, stop):
    """The loudest sample from start to stop in ms of the file (bsound_sim.c's: the game's time)."""
    return max((abs(x) for x in s[start * rate // 1000:stop * rate // 1000]), default=0)
