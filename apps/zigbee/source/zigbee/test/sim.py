#!/usr/bin/env python3
"""A simulated radio and simulated Zigbee devices for testing zigbeed.

The C6: a SOCK_SEQPACKET server that speaks esp_zb_proto.h as /dev/zb0
does, with the radio's frame filter, hardware acks (frame pending set for
an address with an indirect frame), the indirect queue and the energy scan.

The devices: a small Zigbee stack written here, apart from zigbeed's, over
Python's cryptography package: joining by association (directly, or through
a router that sends Update Device and passes the tunnelled key on), the
Zigbee 3.0 link key exchange, Device Announce, answers to the interview,
ZCL On/Off, Level, Color, Basic, Temperature, reporting, polling for a
sleeping device, relaying with source routes and route records for a
router, and Leave.

Who hears whom is a set of links. Everything runs in one thread, in real
time, driven by Sim.run_for().
"""
import os
import random
import select
import socket
import struct
import time

from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes
from cryptography.hazmat.primitives.ciphers.aead import AESCCM

TC_LINK_KEY = b"ZigBeeAlliance09"

# esp_zb_proto.h
CMD_CONFIG, CMD_ENABLE, CMD_DISABLE, CMD_TX, CMD_ED_SCAN, CMD_STATUS = 1, 2, 3, 4, 5, 6
EVT_RX, EVT_TX_DONE, EVT_ED_DONE, EVT_STATUS, EVT_ERROR = 0x81, 0x82, 0x83, 0x84, 0x85
TX_OK, TX_NO_ACK, TX_EXPIRED = 0, 1, 4
CFG_COORD, CFG_PROMISC = 1, 2
TX_CCA, TX_INDIRECT = 1, 2

INDIRECT_S = 7.68


# ---- crypto --------------------------------------------------------------------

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


def hmac_mmo(key, data):
    return mmo(bytes(k ^ 0x5C for k in key) + mmo(bytes(k ^ 0x36 for k in key) + data))


def derived(link_key, key_id):
    if key_id == 2:
        return hmac_mmo(link_key, b"\x00")
    if key_id == 3:
        return hmac_mmo(link_key, b"\x02")
    return link_key


def secure(hdr_with_aux, sec_off, payload, key, src_ext, counter):
    """Encrypt: a = header + aux (level 5 in it), returns the frame as sent
    (level 0)."""
    a = bytearray(hdr_with_aux)
    a[sec_off] = (a[sec_off] & ~7) | 5
    nonce = src_ext + struct.pack("<I", counter) + bytes([a[sec_off]])
    c = AESCCM(key, tag_length=4).encrypt(nonce, payload, bytes(a))
    a[sec_off] &= ~7
    return bytes(a) + c


def unsecure(frame, sec_off, aux_len, key, src_ext, counter):
    a = bytearray(frame[:sec_off + aux_len])
    a[sec_off] = (a[sec_off] & ~7) | 5
    nonce = src_ext + struct.pack("<I", counter) + bytes([a[sec_off]])
    return AESCCM(key, tag_length=4).decrypt(nonce, frame[sec_off + aux_len:], bytes(a))


# ---- MAC -----------------------------------------------------------------------

def mac_build(ftype, seq, dst=None, dst_pan=None, src=None, src_pan=None, ack=False, pending=False,
              payload=b""):
    """dst and src: an int (short) or 8 bytes (long) or None."""
    dmode = 0 if dst is None else (2 if isinstance(dst, int) else 3)
    smode = 0 if src is None else (2 if isinstance(src, int) else 3)
    panc = dmode and smode and (src_pan is None or src_pan == dst_pan)
    fc = ftype | pending << 4 | ack << 5 | panc << 6 | dmode << 10 | smode << 14
    out = struct.pack("<HB", fc, seq)
    if dmode:
        out += struct.pack("<H", dst_pan)
        out += struct.pack("<H", dst) if dmode == 2 else dst
    if smode:
        if not panc:
            out += struct.pack("<H", src_pan)
        out += struct.pack("<H", src) if smode == 2 else src
    return out + payload


def mac_parse(f):
    fc, seq = struct.unpack_from("<HB", f)
    m = {"type": fc & 7, "pending": bool(fc & 0x10), "ack": bool(fc & 0x20), "seq": seq,
         "dst": None, "src": None, "dst_pan": None, "src_pan": None}
    dmode, smode, panc = (fc >> 10) & 3, (fc >> 14) & 3, fc & 0x40
    p = 3
    if dmode:
        m["dst_pan"] = struct.unpack_from("<H", f, p)[0]
        p += 2
        if dmode == 2:
            m["dst"] = struct.unpack_from("<H", f, p)[0]
            p += 2
        else:
            m["dst"] = bytes(f[p:p + 8])
            p += 8
    if smode:
        if not panc or not dmode:
            m["src_pan"] = struct.unpack_from("<H", f, p)[0]
            p += 2
        else:
            m["src_pan"] = m["dst_pan"]
        if smode == 2:
            m["src"] = struct.unpack_from("<H", f, p)[0]
            p += 2
        else:
            m["src"] = bytes(f[p:p + 8])
            p += 8
    m["payload"] = bytes(f[p:])
    return m


def ack_frame(seq, pending=False):
    return struct.pack("<HB", 2 | pending << 4, seq)


# ---- NWK -----------------------------------------------------------------------

def nwk_build(ftype, dst, src, seq, payload, key=None, counter=0, sec_src=None, key_seq=0, radius=30,
              dst_ext=None, src_ext=None, relays=None, relay_index=None):
    fc = ftype | 2 << 2 | (key is not None) << 9 | (relays is not None) << 10 | \
        (dst_ext is not None) << 11 | (src_ext is not None) << 12
    h = struct.pack("<HHHBB", fc, dst, src, radius, seq)
    if dst_ext:
        h += dst_ext
    if src_ext:
        h += src_ext
    if relays is not None:
        h += bytes([len(relays), relay_index]) + b"".join(struct.pack("<H", r) for r in relays)
    if key is None:
        return h + payload
    sec_off = len(h)
    h += bytes([1 << 3 | 0x20]) + struct.pack("<I", counter) + sec_src + bytes([key_seq])
    return secure(h, sec_off, payload, key, sec_src, counter)


def nwk_parse(f, key=None):
    fc, dst, src, radius, seq = struct.unpack_from("<HHHBB", f)
    n = {"type": fc & 3, "dst": dst, "src": src, "radius": radius, "seq": seq, "secure": bool(fc & 0x200),
         "dst_ext": None, "src_ext": None, "relays": None}
    p = 8
    if fc & 0x800:
        n["dst_ext"] = bytes(f[p:p + 8])
        p += 8
    if fc & 0x1000:
        n["src_ext"] = bytes(f[p:p + 8])
        p += 8
    if fc & 0x400:
        cnt, idx = f[p], f[p + 1]
        n["relays"] = [struct.unpack_from("<H", f, p + 2 + 2 * i)[0] for i in range(cnt)]
        n["relay_index"] = idx
        n["relay_index_off"] = p + 1
        p += 2 + 2 * cnt
    n["hdr_len"] = p
    if not n["secure"]:
        n["payload"] = bytes(f[p:])
        return n
    ctl = f[p]
    counter = struct.unpack_from("<I", f, p + 1)[0]
    sec_src = bytes(f[p + 5:p + 13])
    n.update(counter=counter, sec_src=sec_src, key_seq=f[p + 13])
    n["payload"] = unsecure(bytes(f), p, 14, key, sec_src, counter) if key else None
    return n


# ---- APS -----------------------------------------------------------------------

def aps_build(ftype, counter, payload, dst_ep=0, cluster=0, profile=0, src_ep=0, ack=False, delivery=0,
              key=None, key_id=0, sec_counter=0, sec_src=None, ack_format=False):
    fc = ftype | delivery << 2 | ack_format << 4 | (key is not None) << 5 | ack << 6
    h = bytes([fc])
    if ftype == 0 or (ftype == 2 and not ack_format):
        h += bytes([dst_ep]) + struct.pack("<HHB", cluster, profile, src_ep)
    h += bytes([counter])
    if key is None:
        return h + payload
    sec_off = len(h)
    h += bytes([key_id << 3 | 0x20]) + struct.pack("<I", sec_counter) + sec_src
    return secure(h, sec_off, payload, derived(key, key_id), sec_src, sec_counter)


def aps_parse(f, keys_for):
    """keys_for(sec_src) gives the link keys to try."""
    fc = f[0]
    a = {"type": fc & 3, "delivery": (fc >> 2) & 3, "ack_format": bool(fc & 0x10), "secure": bool(fc & 0x20),
         "ack": bool(fc & 0x40)}
    p = 1
    if a["type"] == 0 or (a["type"] == 2 and not a["ack_format"]):
        a["dst_ep"] = f[p]
        a["cluster"], a["profile"], a["src_ep"] = struct.unpack_from("<HHB", f, p + 1)
        p += 6
    a["counter"] = f[p]
    p += 1
    if not a["secure"]:
        a["payload"] = bytes(f[p:])
        return a
    ctl = f[p]
    key_id = (ctl >> 3) & 3
    counter = struct.unpack_from("<I", f, p + 1)[0]
    has_src = ctl & 0x20
    sec_src = bytes(f[p + 5:p + 13]) if has_src else None
    aux = 13 if has_src else 5
    for k in keys_for(sec_src):
        try:
            a["payload"] = unsecure(bytes(f), p, aux, derived(k, key_id), sec_src, counter)
            a["key_id"] = key_id
            return a
        except Exception:
            pass
    raise ValueError("APS MIC")


# ---- the simulated C6 ----------------------------------------------------------

class Ether:
    def __init__(self):
        self.nodes = []
        self.links = set()      # frozenset({a, b}) of node names
        self.channel_energy = {11: -60, 15: -92, 20: -70, 25: -80}

    def link(self, a, b):
        self.links.add(frozenset((a, b)))

    def unlink(self, a, b):
        self.links.discard(frozenset((a, b)))

    def hears(self, a, b):
        return frozenset((a, b)) in self.links

    def send(self, sender, frame):
        """Delivers a frame; returns the receiver's ack (bytes) if one acked it."""
        acked = None
        for n in self.nodes:
            if n is sender or not self.hears(sender.name, n.name) or n.channel != sender.channel:
                continue
            a = n.receive(frame, sender)
            if a is not None:
                acked = a
        return acked


class C6:
    """The badge's radio as zigbeed sees it through /dev/zb0."""

    name = "badge"

    def __init__(self, ether, path, ext):
        self.ether = ether
        ether.nodes.append(self)
        self.path = path
        self.ext = ext
        self.channel = 0
        self.on = False
        self.cfg = None
        self.indirect = []      # [mode, addr, seq, frame, deadline]
        self.srv = socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET)
        if os.path.exists(path):
            os.unlink(path)
        self.srv.bind(path)
        self.srv.listen(1)
        self.conn = None
        self.frames_in = []     # what zigbeed sent, for tests

    def fds(self):
        return [self.conn or self.srv]

    def readable(self, fd):
        if self.conn is None:
            self.conn, _ = self.srv.accept()
            return
        try:
            msg = self.conn.recv(512)
        except ConnectionResetError:
            msg = b""
        if not msg:
            self.conn.close()
            self.conn = None
            self.on = False
            return
        self.command(msg)

    def event(self, typ, seq, body):
        if self.conn:
            self.conn.send(bytes([typ, seq, 0, 0]) + body)

    def status(self, seq):
        body = bytes([1, 1 if self.on else 0, 1 if self.cfg else 0, self.channel]) + self.ext + \
            struct.pack("<IIIIBBH", 0, 0, 0, 0, 0, len(self.indirect), 0)
        self.event(EVT_STATUS, seq, body)

    def command(self, msg):
        typ, seq = msg[0], msg[1]
        body = msg[4:]
        if typ == CMD_CONFIG:
            ch, pw, pan, short, flags, _ = struct.unpack_from("<BbHHBB", body)
            ext = body[8:16]
            self.cfg = {"pan": pan, "short": short, "flags": flags,
                        "ext": ext if any(ext) else self.ext}
            self.channel = ch
            self.status(seq)
        elif typ == CMD_ENABLE:
            self.on = True
            self.status(seq)
        elif typ == CMD_DISABLE:
            self.on = False
            self.status(seq)
        elif typ == CMD_STATUS:
            self.status(seq)
        elif typ == CMD_ED_SCAN:
            chans = struct.unpack_from("<I", body)[0]
            dbm = bytes((self.ether.channel_energy.get(11 + i, -95) & 0xff) if chans & (1 << (11 + i)) else 0x80
                        for i in range(16))
            self.event(EVT_ED_DONE, seq, struct.pack("<I", chans) + dbm)
        elif typ == CMD_TX:
            flags, mode = body[0], body[1]
            dst = body[4:12]
            frame = body[12:]
            self.frames_in.append(frame)
            if flags & TX_INDIRECT:
                addr = struct.unpack_from("<H", dst)[0] if mode == 2 else dst
                self.indirect.append([mode, addr, seq, frame, time.monotonic() + INDIRECT_S])
                return
            self.transmit(seq, frame, 0)

    def transmit(self, seq, frame, flags):
        m = mac_parse(frame)
        ack = self.ether.send(self, frame)
        ok = ack is not None or not m["ack"]
        pend = bool(ack and ack[0] & 0x10)
        self.event(EVT_TX_DONE, seq, bytes([TX_OK if ok else TX_NO_ACK, (1 if pend else 0) | flags, 0, 0])
                   + struct.pack("<I", 0))

    def has_pending(self, src):
        return any(e[1] == src for e in self.indirect)

    def receive(self, frame, sender):
        """A frame on the air; returns an ack if the filter takes it and it asks for one."""
        if not self.on or not self.cfg:
            return None
        m = mac_parse(frame)
        if m["type"] == 2:
            return None
        c = self.cfg
        mine = False
        if m["dst"] is None:
            mine = bool(c["flags"] & CFG_COORD) and m["src_pan"] == c["pan"]
        elif m["dst_pan"] in (c["pan"], 0xffff):
            mine = m["dst"] in (0xffff, c["short"]) or m["dst"] == c["ext"]
        if not mine and not (c["flags"] & CFG_PROMISC):
            return None
        is_poll = m["type"] == 3 and m["payload"][:1] == b"\x04"
        pend = self.has_pending(m["src"])
        self.event(EVT_RX, 0, bytes([0xc4, 200, self.channel, 1 if (is_poll and pend) else 0]) +
                   struct.pack("<I", int(time.monotonic() * 1e6) & 0xffffffff) + frame)
        if is_poll and pend:
            for e in list(self.indirect):
                if e[1] == m["src"]:
                    self.indirect.remove(e)
                    self.transmit(e[2], e[3], 2)
                    break
        if mine and m["ack"] and m["dst"] != 0xffff:
            return ack_frame(m["seq"], pend)
        return None

    def tick(self, now):
        for e in list(self.indirect):
            if now > e[4]:
                self.indirect.remove(e)
                self.event(EVT_TX_DONE, e[2], bytes([TX_EXPIRED, 2, 0, 0]) + struct.pack("<I", 0))


# ---- a simulated Zigbee device ---------------------------------------------------

class Device:
    """A Zigbee 3.0 device: a router (lamp) or a sleeping end device (sensor)."""

    def __init__(self, sim, name, ext, router=True, clusters=(0x0000, 0x0003, 0x0006, 0x0008, 0x0300),
                 model="SimLamp", manuf="WhyOS test", zigbee3=True, poll_s=0.5):
        self.sim, self.name, self.ext = sim, name, ext
        self.router = router
        self.clusters = list(clusters)
        self.model, self.manuf = model, manuf
        self.zigbee3 = zigbee3
        self.poll_s = poll_s
        self.channel = 0
        self.pan = None
        self.nwk = None
        self.parent = None          # short address, 0 = the coordinator
        self.parent_ext = None
        self.nwk_key = None
        self.key_seq = 0
        self.link_key = TC_LINK_KEY
        self.joined = False
        self.counter = 0
        self.aps_counter = 0
        self.seq = random.randrange(256)
        self.nseq = random.randrange(256)
        self.aseq = random.randrange(256)
        self.state = {"on": False, "level": 254, "mireds": 370, "temp": 2140}
        self.bound = set()          # clusters bound to the coordinator
        self.reporting = {}         # cluster -> (attr, type, min, max)
        self.indirect = []          # router: frames for children [addr, frame]
        self.children = {}          # router: ext -> short
        self.next_poll = 0
        self.log = []
        self.counters_in = {}       # sec_src -> last NWK counter
        self.replays = 0
        self.zcl_tsn = 0
        self.got_confirm = False
        self.left = False
        self.received = []          # (cluster, cmd, payload) of ZCL commands
        self.seen_bcast = set()
        self.beacons = []
        self.pending_key = None
        sim.ether.nodes.append(self)

    # -- sending
    def mac_send(self, dst, payload, ack=True, src=None, dst_pan=None):
        self.seq = (self.seq + 1) & 0xff
        f = mac_build(1 if not isinstance(payload, tuple) else payload[0], self.seq, dst=dst,
                      dst_pan=self.pan if dst_pan is None else dst_pan,
                      src=self.nwk if src is None else src, src_pan=self.pan, ack=ack and dst != 0xffff,
                      payload=payload if not isinstance(payload, tuple) else payload[1])
        for _ in range(4):
            a = self.sim.ether.send(self, f)
            if a is not None or dst == 0xffff or not (ack and dst != 0xffff):
                return a
        return None

    def mac_cmd(self, dst, payload, src, dst_pan, ack=True):
        self.seq = (self.seq + 1) & 0xff
        f = mac_build(3, self.seq, dst=dst, dst_pan=dst_pan, src=src,
                      src_pan=0xffff if isinstance(src, bytes) and self.nwk is None else self.pan,
                      ack=ack, payload=payload)
        for _ in range(4):
            a = self.sim.ether.send(self, f)
            if a is not None or not ack:
                return a
        return None

    def secure_nwk(self, ftype, dst, payload, src=None, radius=30, relays=None, relay_index=None,
                   dst_ext=None, src_ext=None, seq=None):
        self.counter += 1
        if seq is None:
            self.nseq = (self.nseq + 1) & 0xff
            seq = self.nseq
        return nwk_build(ftype, dst, self.nwk if src is None else src, seq, payload, key=self.nwk_key,
                         counter=self.counter, sec_src=self.ext, key_seq=self.key_seq, radius=radius,
                         dst_ext=dst_ext, src_ext=src_ext, relays=relays, relay_index=relay_index)

    def to_coordinator(self, nwk_frame):
        """MAC next hop toward the coordinator: it directly, or the parent."""
        hop = 0x0000 if (self.parent in (None, 0) or self.router) else self.parent
        if self.router and not self.sim.ether.hears(self.name, "badge"):
            hop = self.parent
        return self.mac_send(hop, nwk_frame)

    def send_aps(self, dst, cluster, profile, payload, dst_ep=1, src_ep=1, ack=True):
        self.aseq = (self.aseq + 1) & 0xff
        a = aps_build(0, self.aseq, payload, dst_ep=dst_ep, cluster=cluster, profile=profile, src_ep=src_ep,
                      ack=ack)
        self.to_coordinator(self.secure_nwk(0, dst, a))

    def send_aps_cmd(self, payload, key=None, key_id=0):
        self.aseq = (self.aseq + 1) & 0xff
        self.aps_counter += 1
        a = aps_build(1, self.aseq, payload, key=key, key_id=key_id, sec_counter=self.aps_counter,
                      sec_src=self.ext)
        self.to_coordinator(self.secure_nwk(0, 0x0000, a))

    def zdo_send(self, cluster, payload, dst=0x0000):
        self.send_aps(dst, cluster, 0x0000, payload, dst_ep=0, src_ep=0, ack=False)

    def zcl_send(self, cluster, fc, cmd, payload, tsn=None):
        if tsn is None:
            self.zcl_tsn = (self.zcl_tsn + 1) & 0xff
            tsn = self.zcl_tsn
        self.send_aps(0x0000, cluster, 0x0104, bytes([fc, tsn, cmd]) + payload, dst_ep=1, src_ep=1, ack=True)

    # -- joining
    def join(self, via=None):
        """Scans the channels for a beacon, associates, and waits for the key."""
        for ch in (11, 15, 20, 25):
            self.channel = ch
            self.beacons = []
            self.seq = (self.seq + 1) & 0xff
            self.sim.ether.send(self, mac_build(3, self.seq, dst=0xffff, dst_pan=0xffff,
                                                payload=b"\x07"))
            self.sim.run_for(0.1)
            open_ = [b for b in self.beacons if b[2]]
            if via:
                open_ = [b for b in open_ if b[3] == via]
            if open_:
                break
        else:
            raise AssertionError(f"{self.name}: no open network")
        pan, parent, _, _ = open_[0]
        self.pan = pan
        self.parent = parent
        cap = 0x80 | (0x0e if self.router else 0x00)
        a = self.mac_cmd(parent, bytes([0x01, cap]), self.ext, pan)
        assert a is not None, f"{self.name}: association request not acked"
        # poll for the response
        for _ in range(10):
            self.sim.run_for(0.05)
            self.mac_cmd(parent, b"\x04", self.ext, pan)
            if self.nwk is not None:
                break
        assert self.nwk is not None, f"{self.name}: no association response"
        # the network key: a router listens, a sleeping device polls
        deadline = time.monotonic() + 5
        while self.nwk_key is None and time.monotonic() < deadline:
            self.sim.run_for(0.1)
            if not self.router:
                self.poll()
        assert self.nwk_key is not None, f"{self.name}: no network key"
        self.joined = True
        self.announce()
        if self.zigbee3:
            self.send_aps_cmd(bytes([0x08, 0x04]), key=self.link_key, key_id=0)

    def announce(self):
        cap = 0x80 | (0x0e if self.router else 0x00)
        self.nseq = (self.nseq + 1) & 0xff
        aps = aps_build(0, self.aseq, bytes([0x10]) + struct.pack("<H", self.nwk) + self.ext + bytes([cap]),
                        dst_ep=0, cluster=0x0013, profile=0, src_ep=0, delivery=2)
        f = self.secure_nwk(0, 0xfffd, aps, radius=30)
        if self.router or self.parent == 0:
            self.mac_send(0xffff, f)
        else:
            self.mac_send(self.parent, f)

    def poll(self):
        if self.nwk is None or self.parent is None:
            return
        self.mac_cmd(self.parent, b"\x04", self.nwk, self.pan)

    # -- receiving
    def receive(self, frame, sender):
        m = mac_parse(frame)
        if m["type"] == 0:  # beacon
            p = m["payload"]
            permit = bool(p[1] & 0x80)
            self.beacons.append((m["src_pan"], m["src"], permit, sender.name))
            return None
        if m["type"] == 2:
            return None
        to_me = m["dst"] in (self.ext, 0xffff) or (self.nwk is not None and m["dst"] == self.nwk)
        if not to_me:
            return None
        if self.pan is not None and m["dst_pan"] not in (self.pan, 0xffff):
            return None
        pend = False
        if m["type"] == 3:
            pend = self.on_mac_cmd(m)
        elif m["type"] == 1:
            try:
                self.on_nwk(m)
            except Exception as e:  # a test failure shows in the log
                self.log.append(f"error: {e!r}")
        if m["ack"] and m["dst"] != 0xffff:
            return ack_frame(m["seq"], pend)
        return None

    def on_mac_cmd(self, m):
        cmd = m["payload"][0]
        if cmd == 0x02 and m["dst"] == self.ext:              # association response
            short, status = struct.unpack_from("<HB", m["payload"], 1)
            if status == 0:
                self.nwk = short
                self.parent_ext = m["src"] if isinstance(m["src"], bytes) else None
            return False
        if cmd == 0x07 and self.router and self.joined:        # beacon request
            self.seq = (self.seq + 1) & 0xff
            # permit join, and PAN coordinator only for the coordinator
            sf = 0x0f | (0x80 if self.sim.permit_routers else 0) | (0x40 if self.nwk == 0 else 0)
            p = bytes([0xff, sf, 0, 0, 0, 0x22, 0x84]) + bytes(8) + b"\xff\xff\xff\x00"
            self.sim.sched(0.001, lambda: self.sim.ether.send(self, mac_build(0, self.seq, src=self.nwk,
                                                                               src_pan=self.pan, payload=p)))
            return False
        if cmd == 0x01 and self.router and self.joined:        # a child associates
            ext = m["src"]
            short = self.children.get(ext) or random.randrange(1, 0xfff0)
            self.children[ext] = short
            self.seq = (self.seq + 1) & 0xff
            rsp = mac_build(3, self.seq, dst=ext, dst_pan=self.pan, src=self.ext, ack=True,
                            payload=bytes([0x02]) + struct.pack("<HB", short, 0))
            self.indirect.append([ext, rsp])
            # tell the trust centre: Update Device, under our own link key
            self.aps_counter += 1
            self.aseq = (self.aseq + 1) & 0xff
            a = aps_build(1, self.aseq, bytes([0x06]) + ext + struct.pack("<HB", short, 0x01), key=self.link_key,
                          key_id=0, sec_counter=self.aps_counter, sec_src=self.ext)
            self.sim.sched(0.01, lambda: self.mac_send(0x0000, self.secure_nwk(0, 0x0000, a)))
            return False
        if cmd == 0x04 and self.router:                         # a child polls
            src = m["src"]
            for e in list(self.indirect):
                if e[0] == src or (isinstance(src, int) and e[0] == src):
                    self.indirect.remove(e)
                    self.sim.sched(0.001, lambda f=e[1]: self.sim.ether.send(self, f))
                    return True
            return False
        return False

    def child_short_to_ext(self, short):
        for ext, s in self.children.items():
            if s == short:
                return ext
        return None

    def relay(self, nwk_raw, n):
        """A router passes a frame on: decrypt, update the route, secure it again as ours."""
        payload = n["payload"]
        relays, idx = n["relays"], n.get("relay_index")
        dst = n["dst"]
        if relays is not None and idx is not None:
            if idx > 0:
                hop, idx = relays[idx - 1], idx - 1
            else:
                hop = dst
        elif dst == 0x0000:
            hop = 0x0000
            # a route record for the concentrator first
            rr = bytes([0x05, 1]) + struct.pack("<H", self.nwk)
            self.mac_send(0x0000, self.secure_nwk(1, 0x0000, rr, src=n["src"]))
        else:
            hop = dst
        f = self.secure_nwk(n["type"], dst, payload, src=n["src"], radius=max(0, n["radius"] - 1),
                            relays=relays, relay_index=idx if relays is not None else None,
                            dst_ext=n["dst_ext"], src_ext=n["src_ext"], seq=n["seq"])
        child = self.child_short_to_ext(hop)
        if child is not None:
            # a sleeping child: keep it until it polls
            self.seq = (self.seq + 1) & 0xff
            mf = mac_build(1, self.seq, dst=hop, dst_pan=self.pan, src=self.nwk, ack=True, payload=f)
            self.indirect.append([hop, mf])
        else:
            self.mac_send(hop, f)

    def on_nwk(self, m):
        raw = m["payload"]
        n0 = nwk_parse(raw)
        if n0["secure"]:
            if self.nwk_key is None:
                return
            n = nwk_parse(raw, self.nwk_key)
            last = self.counters_in.get(n["sec_src"], -1)
            if n["counter"] <= last and n["dst"] < 0xfff8:
                self.replays += 1
                return
            self.counters_in[n["sec_src"]] = n["counter"]
        else:
            n = n0
        mine = n["dst"] == self.nwk or (n["dst"] >= 0xfff8 and self.joined)
        if self.router and self.joined and not mine:
            self.relay(raw, n)
            return
        if n["dst"] >= 0xfff8 and self.router and self.joined and n["src"] not in (self.nwk, 0x0000) \
                and (n["src"], n["seq"]) not in self.seen_bcast and n["radius"] > 1:
            # pass a child's broadcast on (the coordinator's reach everyone here already)
            self.seen_bcast.add((n["src"], n["seq"]))
            f = self.secure_nwk(n["type"], n["dst"], n["payload"], src=n["src"], radius=n["radius"] - 1,
                                seq=n["seq"])
            self.sim.sched(0.002, lambda f=f: self.mac_send(0xffff, f))
        if not mine and not (self.nwk_key is None and n["dst"] == self.nwk):
            return
        if n["type"] == 1:
            self.on_nwk_cmd(n)
        else:
            self.on_aps(n)

    def on_nwk_cmd(self, n):
        p = n["payload"]
        if p[0] == 0x04 and n["dst"] == self.nwk:               # leave, as a request
            self.left = True
            self.joined = False
        if p[0] == 0x0c:
            self.log.append("ed timeout rsp")

    def keys_for(self, sec_src):
        return [self.link_key, TC_LINK_KEY] + ([self.pending_key] if self.pending_key else [])

    def on_aps(self, n):
        a = aps_parse(n["payload"], self.keys_for)
        if a["type"] == 1:
            self.on_aps_cmd(a, n)
            return
        if a["type"] != 0:
            return
        if a["ack"]:
            self.aseq_ack(a, n)
        if a["profile"] == 0 and a["dst_ep"] == 0:
            self.on_zdo(a["cluster"], a["payload"])
        else:
            self.on_zcl(a["cluster"], a["payload"])

    def aseq_ack(self, a, n):
        ack = aps_build(2, a["counter"], b"", dst_ep=a["src_ep"], cluster=a["cluster"], profile=a["profile"],
                        src_ep=a["dst_ep"])
        self.to_coordinator(self.secure_nwk(0, n["src"], ack))

    def on_aps_cmd(self, a, n):
        p = a["payload"]
        if p[0] == 0x05 and p[1] == 0x01:           # the network key
            assert a.get("key_id") == 2, "network key not under the key-transport key"
            assert p[19:27] == self.ext
            self.nwk_key = p[2:18]
            self.key_seq = p[18]
        elif p[0] == 0x05 and p[1] == 0x04:         # our own link key
            assert a.get("key_id") == 3, "link key not under the key-load key"
            new = p[2:18]
            self.pending_key = new
            verify = bytes([0x0f, 0x04]) + self.ext + hmac_mmo(new, b"\x03")
            self.send_aps_cmd(verify)
        elif p[0] == 0x10:                          # confirm key
            if p[1] == 0 and a.get("key_id") == 0:
                self.link_key = self.pending_key
                self.got_confirm = True
        elif p[0] == 0x0e and self.router:          # tunnel: pass the inner frame to the child
            ext = p[1:9]
            inner = p[9:]
            short = self.children.get(ext)
            self.nseq = (self.nseq + 1) & 0xff
            f = nwk_build(0, short, 0x0000, self.nseq, inner)
            self.seq = (self.seq + 1) & 0xff
            mf = mac_build(1, self.seq, dst=short, dst_pan=self.pan, src=self.nwk, ack=True, payload=f)
            self.indirect.append([short, mf])

    def on_zdo(self, cluster, p):
        tsn = p[0]
        if cluster == 0x0002:
            nd = bytes([0x01 if self.router else 0x02, 0x40, 0x8e if self.router else 0x80]) + \
                struct.pack("<HBHHHB", 0x1234, 82, 82, 0, 82, 0)
            self.zdo_send(0x8002, bytes([tsn, 0]) + struct.pack("<H", self.nwk) + nd)
        elif cluster == 0x0005:
            self.zdo_send(0x8005, bytes([tsn, 0]) + struct.pack("<H", self.nwk) + bytes([1, 1]))
        elif cluster == 0x0004:
            sd = bytes([1]) + struct.pack("<HHB", 0x0104, 0x010c if self.router else 0x0302, 1) + \
                bytes([len(self.clusters)]) + b"".join(struct.pack("<H", c) for c in self.clusters) + bytes([1]) + \
                struct.pack("<H", 0x0019)
            self.zdo_send(0x8004, bytes([tsn, 0]) + struct.pack("<H", self.nwk) + bytes([len(sd)]) + sd)
        elif cluster == 0x0021:
            cl = struct.unpack_from("<H", p, 10)[0]
            self.bound.add(cl)
            self.zdo_send(0x8021, bytes([tsn, 0]))
        elif cluster == 0x0034:
            self.zdo_send(0x8034, bytes([tsn, 0]))
            self.sim.sched(0.05, self.leave)

    def leave(self):
        self.mac_send(0x0000 if self.router else self.parent, self.secure_nwk(1, 0xfffd, bytes([0x04, 0x00])))
        self.left = True
        self.joined = False

    def attr(self, cluster, attr):
        """(type, bytes) of an attribute, or None."""
        s = self.state
        table = {
            (0x0000, 0x0004): (0x42, bytes([len(self.manuf)]) + self.manuf.encode()),
            (0x0000, 0x0005): (0x42, bytes([len(self.model)]) + self.model.encode()),
            (0x0000, 0x0007): (0x30, bytes([1 if self.router else 3])),
            (0x0006, 0x0000): (0x10, bytes([1 if s["on"] else 0])),
            (0x0008, 0x0000): (0x20, bytes([s["level"]])),
            (0x0300, 0x0007): (0x21, struct.pack("<H", s["mireds"])),
            (0x0402, 0x0000): (0x29, struct.pack("<h", s["temp"])),
            (0x0001, 0x0021): (0x20, bytes([150])),
        }
        return table.get((cluster, attr))

    def report(self, cluster, attr):
        if cluster not in self.reporting:
            return
        t, v = self.attr(cluster, attr)
        self.zcl_send(cluster, 0x18, 0x0a, struct.pack("<HB", attr, t) + v)

    def on_zcl(self, cluster, p):
        fc, tsn, cmd = p[0], p[1], p[2]
        pl = p[3:]
        if fc & 1:  # cluster specific
            self.received.append((cluster, cmd, pl))
            changed = None
            if cluster == 0x0006:
                self.state["on"] = {0: False, 1: True, 2: not self.state["on"]}.get(cmd, self.state["on"])
                changed = (0x0006, 0x0000)
            elif cluster == 0x0008 and cmd in (0, 4):
                self.state["level"] = pl[0]
                if cmd == 4:
                    self.state["on"] = pl[0] > 1
                changed = (0x0008, 0x0000)
            elif cluster == 0x0300 and cmd == 0x0a:
                self.state["mireds"] = struct.unpack_from("<H", pl)[0]
                changed = (0x0300, 0x0007)
            if not fc & 0x10:
                self.zcl_send(cluster, 0x18, 0x0b, bytes([cmd, 0]), tsn=tsn)
            if changed:
                self.sim.sched(0.05, lambda c=changed: self.report(*c))
            return
        if cmd == 0x00:  # read
            out = b""
            for i in range(0, len(pl), 2):
                at = struct.unpack_from("<H", pl, i)[0]
                v = self.attr(cluster, at)
                out += struct.pack("<H", at) + (bytes([0]) + bytes([v[0]]) + v[1] if v else bytes([0x86]))
            self.zcl_send(cluster, 0x18, 0x01, out, tsn=tsn)
        elif cmd == 0x06:  # configure reporting
            at, typ, mn, mx = struct.unpack_from("<HBHH", pl, 1)
            self.reporting[cluster] = (at, typ, mn, mx)
            self.zcl_send(cluster, 0x18, 0x07, bytes([0]), tsn=tsn)
        elif cmd == 0x02:  # write
            self.zcl_send(cluster, 0x18, 0x04, bytes([0]), tsn=tsn)

    def tick(self, now):
        if not self.router and self.joined and now >= self.next_poll:
            self.next_poll = now + self.poll_s
            self.poll()


class Sim:
    def __init__(self, tmp):
        self.ether = Ether()
        self.c6 = C6(self.ether, os.path.join(tmp, "radio"), bytes.fromhex("0102030405060708")[::-1])
        self.timers = []
        self.permit_routers = True

    def sched(self, delay, fn):
        self.timers.append((time.monotonic() + delay, fn))

    def run_for(self, seconds, until=None):
        end = time.monotonic() + seconds
        while True:
            now = time.monotonic()
            if now >= end or (until and until()):
                return
            for t in sorted(self.timers, key=lambda x: x[0]):
                if t[0] <= now:
                    self.timers.remove(t)
                    t[1]()
            self.c6.tick(now)
            for n in self.ether.nodes:
                if isinstance(n, Device):
                    n.tick(now)
            fds = self.c6.fds()
            r, _, _ = select.select(fds, [], [], 0.01)
            for fd in r:
                self.c6.readable(fd)
