#!/usr/bin/env python3
"""zcrypt.c against Python's cryptography package and the published vectors.

    python3 test/test_crypto.py build-host/zbcrypt

AES-128 against FIPS 197 and random blocks; CCM* (M = 4) against
cryptography's AESCCM with a 4-byte tag, both ways, and a flipped bit that
must fail; the MMO hash and HMAC-MMO against a separate implementation here,
written from annex B.6 of the Zigbee specification over cryptography's AES.
"""
import os
import random
import subprocess
import sys

from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes
from cryptography.hazmat.primitives.ciphers.aead import AESCCM

TOOL = sys.argv[1] if len(sys.argv) > 1 else "build-host/zbcrypt"
rng = random.Random(2026)


def run(*args):
    args = [a.hex() if isinstance(a, (bytes, bytearray)) else a for a in args]
    args = [a if a else "-" for a in args]
    return subprocess.run([TOOL, *args], check=True, capture_output=True, text=True).stdout.split()


def aes(key, block):
    e = Cipher(algorithms.AES(key), modes.ECB()).encryptor()
    return e.update(block) + e.finalize()


def mmo(data):
    n = len(data)
    padded = data + b"\x80"
    while (len(padded) + 2) % 16:
        padded += b"\x00"
    padded += (n * 8).to_bytes(2, "big")
    h = bytes(16)
    for i in range(0, len(padded), 16):
        blk = padded[i:i + 16]
        h = bytes(x ^ y for x, y in zip(aes(h, blk), blk))
    return h


def hmac(key, data):
    ipad = bytes(k ^ 0x36 for k in key)
    opad = bytes(k ^ 0x5C for k in key)
    return mmo(opad + mmo(ipad + data))


def rb(n):
    return bytes(rng.randrange(256) for _ in range(n))


def main():
    fails = 0

    def check(name, got, want):
        nonlocal fails
        if got != want:
            fails += 1
            print(f"FAIL {name}: got {got} want {want}")

    # FIPS 197 appendix C.1
    check("fips197", run("aes", bytes.fromhex("000102030405060708090a0b0c0d0e0f"),
                         bytes.fromhex("00112233445566778899aabbccddeeff"))[0],
          "69c4e0d86a7b0430d8cdb78070b4c55a")
    for i in range(50):
        k, b = rb(16), rb(16)
        check(f"aes {i}", run("aes", k, b)[0], aes(k, b).hex())

    for i in range(80):
        k, nonce = rb(16), rb(13)
        a = rb(rng.choice([0, 1, 8, 13, 14, 15, 16, 30, 40]))
        m = rb(rng.choice([0, 1, 15, 16, 17, 33, 80]))
        want = AESCCM(k, tag_length=4).encrypt(nonce, m, a if a else None)
        c, mic = run("ccm-enc", k, nonce, a, m)
        got = (bytes.fromhex(c) if c != "-" else b"") + bytes.fromhex(mic)
        check(f"ccm-enc {i} a={len(a)} m={len(m)}", got.hex(), want.hex())
        ct, tag = want[:-4], want[-4:]
        check(f"ccm-dec {i}", run("ccm-dec", k, nonce, a, ct, tag)[0], m.hex() if m else "-")
        bad = bytearray(tag)
        bad[0] ^= 1
        check(f"ccm-dec bad {i}", run("ccm-dec", k, nonce, a, ct, bytes(bad))[0], "fail")

    for n in (0, 1, 13, 14, 15, 16, 17, 31, 32, 64):
        d = rb(n)
        check(f"mmo {n}", run("mmo", d)[0], mmo(d).hex())
    for i in range(10):
        k, d = rb(16), rb(rng.choice([1, 5, 16]))
        check(f"hmac {i}", run("hmac", k, d)[0], hmac(k, d).hex())

    tc = b"ZigBeeAlliance09"
    got = run("keys", tc)
    check("key-transport", got[0], hmac(tc, b"\x00").hex())
    check("key-load", got[1], hmac(tc, b"\x02").hex())
    check("verify-hash", got[2], hmac(tc, b"\x03").hex())

    print("crypto: %s" % ("ok" if not fails else f"{fails} failed"))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
