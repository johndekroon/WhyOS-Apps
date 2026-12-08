# Corresponding source: AirPlay

Together with the downloads below, this directory is the complete
corresponding source of the `airplay` package (docs/package.md §2.10). The
files here are copied from WhyOS at commit `5de569d`; the toolchain and the
build script are in [toolchain/](../../../toolchain/README.md).

| Upstream | URL | SHA-256 |
|---|---|---|
| Shairport Sync 4.3.7 | https://github.com/mikebrady/shairport-sync/archive/4.3.7/shairport-sync-4.3.7.tar.gz | `a1242d100b61fe1fffbbf706e919ed51d6a341c9fb8293fb42046e32ae2b3338` |
| libconfig 1.7.3 | https://github.com/hyperrealm/libconfig/releases/download/v1.7.3/libconfig-1.7.3.tar.gz | `545166d6cac037744381d1e9cc5a5405094e7bfad16a411699bcff40bbb31ee7` |
| popt 1.19 | http://ftp.rpm.org/popt/releases/popt-1.x/popt-1.19.tar.gz | `c25a4838fc8e4c1c8aacb8bd620edb3084a3d63bf8987fdad3ca2758c63240f9` |
| Mbed TLS 3.6.6 | https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-3.6.6/mbedtls-3.6.6.tar.bz2 | `8fb65fae8dcae5840f793c0a334860a411f884cc537ea290ce1c52bb64ca007a` |
| Monocypher 4.0.2 | https://monocypher.org/download/monocypher-4.0.2.tar.gz | `38d07179738c0c90677dba3ceb7a7b8496bcfea758ba1a53e803fed30ae0879c` |
| tinyalsa 2.0.0 | https://github.com/tinyalsa/tinyalsa/archive/v2.0.0/tinyalsa-2.0.0.tar.gz | `573ae0b2d3480851c1d2a12503ead2beea27f92d44ed47b74b553ba947994ef1` |

| File | What |
|---|---|
| `0001-tinyalsa-backend-badge.patch` | our changes to Shairport Sync (`sdapps/airplay/`): a tinyalsa back end (`--with-tinyalsa`), 512 packets of buffer instead of 1024, no `fork`, and an ALAC decoder that refuses a frame with more samples than its buffers hold |
| `audio_tinyalsa.c` | the tinyalsa back end the patch adds to the build: the badge's speaker through the kernel's PCM ioctls, open only while a sender plays |
| `threadstack.c` | linked into Shairport Sync with `--wrap=pthread_create`: 128 KB of stack per thread instead of uClibc's 2 MB |
| `raopsend.c` | raopsend, our program: the badge's sound to an AirPlay speaker (AirPlay 1, AirPlay 2 to open speakers, pairing with a code), the speakers nearby, and what sysui needs for the Sound panel; Ed25519 and X25519 from Monocypher |
| `start` | what the menu runs: Shairport Sync under the badge's name, with `shairport-sync.conf` |
| `shairport-sync.conf` | Shairport Sync's settings: the tinyalsa back end and its buffer, tinysvcmdns, software volume, one sender at a time |
| `app.conf` | the menu entry of the hand-installed app (the store writes its own) |
| `tinyalsa/0001-sync-ptr-without-mmap.patch`, `tinyalsa/noplugins.c` | tinyalsa as a library without mmap and plugins (`sdapps/tinyalsa/`) |

Build: put these files (but `tinyalsa/`) in `sdapps/airplay/` and
`tinyalsa/` in `sdapps/`, and run `sdapps-build.sh airplay`. It builds
Mbed TLS, libconfig, popt and tinyalsa as static libraries, applies the
patch, configures Shairport Sync with `--with-tinyalsa --with-tinysvcmdns
--with-ssl=mbedtls --without-airplay-2` (no alsa-lib, Avahi, libdaemon or
soxr), sets its stack to 128 KB with `flthdr -s 131072`, and builds
`raopsend.c` with `-DRAOP_CRYPTO` against Mbed TLS, tinyalsa and
Monocypher's `monocypher.c` and `optional/monocypher-ed25519.c`. The
package holds `shairport-sync`, `raopsend`, `start`, `shairport-sync.conf`
and the build's `LICENSE` (Shairport Sync's `LICENSES` and Monocypher's
licence).
