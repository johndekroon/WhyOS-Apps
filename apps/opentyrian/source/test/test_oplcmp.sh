#!/usr/bin/env bash
# The OPL patch (patches/0003-opl-float.patch) against the original, on the build host
# (sdapps/build.sh fetched OpenTyrian into ~/sdapps/src). Fails when a sample differs by more
# than MAX (default 128 of 32767) or when the patched one is silent. The integer output alone is
# exact to 1; single precision in the envelope moves a few hundred samples, by 101 at most.
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
mkdir -p "$T/orig" "$T/new/src"
tar -C "$T/orig" -xzf "$(ls "$HOME"/sdapps/src/dl/opentyrian-*.tar.gz | head -1)" --strip-components=1
cp "$T/orig/src/opl.c" "$T/orig/src/opl.h" "$T/new/src/"
patch -s -d "$T/new" -p1 < "$HERE/../patches/0003-opl-float.patch"
for v in orig new; do
	cc -O2 -w -I"$T/$v/src" -I"$T/orig/src" -I"$HERE/../sdl" -o "$T/$v.bin" "$HERE/oplcmp.c" "$T/$v/src/opl.c" -lm
	"$T/$v.bin" > "$T/$v.raw"
done
python3 - "$T/orig.raw" "$T/new.raw" "${MAX:-128}" <<'PY'
import array, sys
a, b = (array.array("h", open(p, "rb").read()) for p in sys.argv[1:3])
d = [abs(x - y) for x, y in zip(a, b)]
print("samples %d, loudest %d (orig %d), most off %d, mean off %.3f" %
      (len(a), max(map(abs, b)), max(map(abs, a)), max(d), sum(d) / len(d)))
sys.exit(0 if len(a) == len(b) and max(d) <= int(sys.argv[3]) and max(map(abs, b)) > 1000 else 1)
PY
