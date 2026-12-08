"""The Security Manager of fakehci's peripheral (the responder) and of its controller (P-256 and the
DHKey for BLEak), written from the Core spec (Vol 3, Part H) on Python's cryptography package, apart
from BLEak's smp.c and crypt.c: two writings of the same functions check each other.

Values on air are least significant byte first; the functions take them most significant first."""
import os
import threading
import time

from cryptography.hazmat.primitives.asymmetric import ec
from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes
from cryptography.hazmat.primitives.cmac import CMAC

NOIO, DISPLAY, KEYBOARD, YESNO, KBDISP = 0x03, 0x00, 0x02, 0x01, 0x04
BOND, MITM, SC = 0x01, 0x04, 0x08
KEY_ENC, KEY_ID = 0x01, 0x02


def rev(b):
    return bytes(reversed(b))


def e(k, p):
    c = Cipher(algorithms.AES(k), modes.ECB()).encryptor()
    return c.update(p) + c.finalize()


def cmac(k, m):
    c = CMAC(algorithms.AES(k))
    c.update(m)
    return c.finalize()


def xor(a, b):
    return bytes(x ^ y for x, y in zip(a, b))


def c1(k, r, preq, pres, iat, rat, ia, ra):
    return e(k, xor(e(k, xor(r, pres + preq + bytes([rat, iat]))), bytes(4) + ia + ra))


def s1(k, r1, r2):
    return e(k, r1[8:] + r2[8:])


def f4(u, v, x, z):
    return cmac(x, u + v + bytes([z]))


def f5(w, n1, n2, a1, a2):
    t = cmac(bytes.fromhex("6c888391aaf5a53860370bdb5a6083be"), w)
    m = b"btle" + n1 + n2 + a1 + a2 + b"\x01\x00"
    return cmac(t, b"\x00" + m), cmac(t, b"\x01" + m)


def f6(w, n1, n2, r, io, a1, a2):
    return cmac(w, n1 + n2 + r + io + a1 + a2)


def g2(u, v, x, y):
    return int.from_bytes(cmac(x, u + v + y)[12:], "big") % 1000000


def ah(irk, prand):
    return e(irk, bytes(13) + prand)[13:]


def rpa(irk_air, prand=b"\x41\x22\x33"):
    """A resolvable private address for an IRK (as on air), as report bytes (least significant first)."""
    p = bytes([prand[0] & 0x3F | 0x40]) + prand[1:]        # the top two bits 01
    return rev(ah(rev(irk_air), p)) + rev(p)


class KeyPair:
    def __init__(self):
        self.priv = ec.generate_private_key(ec.SECP256R1())
        n = self.priv.public_key().public_numbers()
        self.air = n.x.to_bytes(32, "little") + n.y.to_bytes(32, "little")

    def dhkey(self, peer_air):
        """The shared X as on air, or None for a key that is not on the curve."""
        try:
            pub = ec.EllipticCurvePublicNumbers(int.from_bytes(peer_air[:32], "little"),
                                                int.from_bytes(peer_air[32:], "little"), ec.SECP256R1()).public_key()
        except ValueError:
            return None
        return rev(self.priv.exchange(ec.ECDH(), pub))


class Security:
    """A peripheral's side of pairing: Device(..., security=Security(io=DISPLAY, sc=True, ...)).

    passkey      what it shows (DISPLAY, YESNO with legacy pairing)
    typed        what it types (KEYBOARD): set it to the number BLEak shows
    accept       its answer to a numeric comparison
    shown, compared   what it showed and the number it compared (the last pairing)
    bonds        central address -> (ltk, ediv, rand, authenticated): its keys, across connections"""

    def __init__(self, io=NOIO, sc=True, mitm=False, bond=True, passkey=123456, accept=True,
                 irk=bytes(range(0x30, 0x40))):
        self.io, self.sc, self.mitm, self.bond = io, sc, mitm, bond
        self.passkey, self.typed, self.accept = passkey, None, accept
        self.irk = irk
        self.shown = self.compared = None
        self.bonds = {}
        self.pairings = 0


class Responder:
    """One connection's pairing, as the peripheral; send(pdu) sends on CID 6."""

    def __init__(self, sec, send, own, own_type, peer, peer_type):
        self.sec, self.send = sec, send
        self.a = bytes([peer_type]) + rev(peer)              # the central (initiator), as f5 and f6 take it
        self.b = bytes([own_type]) + rev(own)                # we
        self.ia, self.ra, self.iat, self.rat = rev(peer), rev(own), peer_type, own_type
        self.peer = peer
        self.stk = None
        self.method = None
        self.encrypted = self.authenticated = False
        self.failed = None

    def fail(self, reason):
        self.failed = reason
        self.send(bytes([5, reason]))

    def pdu(self, p):
        code = p[0]
        if code == 0x01:
            self.request(p[:7])
        elif code == 0x03:
            self.confirm(p[1:17])
        elif code == 0x04:
            self.random(p[1:17])
        elif code == 0x0C:
            self.public_key(p[1:65])
        elif code == 0x0D:
            self.dhkey_check(p[1:17])
        elif code == 0x05:
            self.failed = p[1]

    def request(self, preq):
        s = self.sec
        self.sec.pairings += 1
        self.preq = preq
        auth = (BOND if s.bond else 0) | (MITM if s.mitm else 0) | (SC if s.sc else 0)
        self.pres = bytes([0x02, s.io, 0, auth, 16, 0, preq[6] & (KEY_ENC | KEY_ID)])
        self.sc = bool(preq[3] & SC and s.sc)
        mitm = (preq[3] | auth) & MITM
        assert preq[1] == KBDISP, "BLEak is KeyboardDisplay"
        if not mitm or s.io == NOIO:
            self.method = "jw"
        elif s.io == DISPLAY or (s.io == YESNO and not self.sc):
            self.method = "show"            # we show, BLEak types
        elif s.io == KEYBOARD or (s.io == KBDISP and not self.sc):
            self.method = "type"            # BLEak shows, we type
        else:
            self.method = "compare"
        self.key = None if self.method in ("jw", "compare") else s.passkey if self.method == "show" else None
        if self.method == "show":
            s.shown = s.passkey
        self.round = 0
        self.send(self.pres)

    def passkey(self):
        if self.method == "show":
            return self.sec.passkey
        if self.method == "type":
            return self.sec.typed
        return 0

    # ---- legacy ----

    def tk(self):
        return self.passkey().to_bytes(16, "big") if self.method in ("show", "type") else bytes(16)

    def legacy_confirm(self, mconfirm):
        self.mconfirm = rev(mconfirm)
        self.srand = os.urandom(16)
        c = c1(self.tk(), self.srand, rev(self.preq), rev(self.pres), self.iat, self.rat, self.ia, self.ra)
        self.send(b"\x03" + rev(c))

    def legacy_random(self, mrand):
        mrand = rev(mrand)
        if c1(self.tk(), mrand, rev(self.preq), rev(self.pres), self.iat, self.rat, self.ia, self.ra) != self.mconfirm:
            return self.fail(0x04)
        self.send(b"\x04" + rev(self.srand))
        self.stk = rev(s1(self.tk(), self.srand, mrand))

    # ---- LE Secure Connections ----

    def public_key(self, pka):
        self.pka = pka
        self.keys = KeyPair()
        self.dh = self.keys.dhkey(pka)
        if self.dh is None:
            return self.fail(0x0A)
        self.send(b"\x0C" + self.keys.air)
        if self.method in ("jw", "compare"):
            self.nb = os.urandom(16)
            self.send(b"\x03" + rev(f4(rev(self.keys.air[:32]), rev(pka[:32]), self.nb, 0)))

    def bit(self):
        return 0x80 | (self.passkey() >> self.round & 1)

    def sc_confirm(self, cai):
        self.cai = rev(cai)
        self.nb = os.urandom(16)
        self.send(b"\x03" + rev(f4(rev(self.keys.air[:32]), rev(self.pka[:32]), self.nb, self.bit())))

    def sc_random(self, na):
        self.na = rev(na)
        if self.method in ("show", "type"):
            if f4(rev(self.pka[:32]), rev(self.keys.air[:32]), self.na, self.bit()) != self.cai:
                return self.fail(0x04)
            self.round += 1
        self.send(b"\x04" + rev(self.nb))
        if self.method == "compare":
            self.sec.compared = g2(rev(self.pka[:32]), rev(self.keys.air[:32]), self.na, self.nb)

    def dhkey_check(self, ea):
        if self.method == "compare" and not self.sec.accept:
            return self.fail(0x0C)
        mac, ltk = f5(rev(self.dh), self.na, self.nb, self.a, self.b)
        r = self.passkey().to_bytes(16, "big") if self.method in ("show", "type") else bytes(16)
        io_a = bytes([self.preq[3], self.preq[2], self.preq[1]])
        io_b = bytes([self.pres[3], self.pres[2], self.pres[1]])
        if f6(mac, self.na, self.nb, r, io_a, self.a, self.b) != rev(ea):
            return self.fail(0x0B)
        self.send(b"\x0D" + rev(f6(mac, self.nb, self.na, r, io_b, self.b, self.a)))
        self.stk = rev(ltk)

    def confirm(self, c):
        if self.method == "type" and self.sec.typed is None:     # a person types what BLEak shows
            def later():
                t = time.time()
                while self.sec.typed is None and time.time() - t < 25:
                    time.sleep(0.05)
                if self.sec.typed is None:
                    return self.fail(0x01)
                self.confirm(c)
            threading.Thread(target=later, daemon=True).start()
            return
        if self.sc:
            self.sc_confirm(c)
        else:
            self.legacy_confirm(c)

    def random(self, r):
        if self.sc:
            self.sc_random(r)
        else:
            self.legacy_random(r)

    # ---- the link ----

    def encrypt(self, ltk, ediv, rand):
        """LE Enable Encryption from the central: the status, and then the keys it hands out."""
        if self.stk is not None and ediv == 0 and rand == bytes(8):
            if ltk != self.stk:
                return 0x06, []
            self.encrypted, self.authenticated = True, self.method != "jw"
            out = []
            ltk_keep, ediv_keep, rand_keep = self.stk, 0, bytes(8)
            if not self.sc and self.pres[6] & KEY_ENC:
                ltk_keep, ediv_keep, rand_keep = os.urandom(16), 0x1234, os.urandom(8)
                out += [b"\x06" + ltk_keep, b"\x07" + ediv_keep.to_bytes(2, "little") + rand_keep]
            if self.pres[6] & KEY_ID:
                out += [b"\x08" + self.sec.irk, b"\x09" + bytes([self.rat]) + rev(self.ra)]
            if self.preq[3] & BOND and self.sec.bond:
                self.sec.bonds[self.peer] = (ltk_keep, ediv_keep, rand_keep, self.authenticated)
            self.stk = None
            return 0, out
        b = self.sec.bonds.get(self.peer)
        if not b or (b[0], b[1], b[2]) != (ltk, ediv, rand):
            return 0x06, []                 # PIN or Key Missing
        self.encrypted, self.authenticated = True, b[3]
        return 0, []
