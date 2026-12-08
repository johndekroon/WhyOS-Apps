"""A Bluetooth LE controller for BLEak's tests, written from the Core spec: it speaks H4 over a Unix
socket (BLEAK_HCI=unix:<path>), answers the commands BLEak sends, sends advertising reports of the
devices it is given while scanning is on, and is a peripheral with a GATT server for the one device
that has a table. Each connection to the socket starts from scratch, as the test framework runs an
app from its start for every question.

    ctl = Controller(path, [Device(...), ...]).start()
    ...
    ctl.stop()
"""
import os
import socket
import struct
import threading
import time

from fakesmp import KeyPair, Responder


def addr_bytes(s):
    return bytes(int(x, 16) for x in reversed(s.split(":")))


def ad(*fields):
    """AD structures from (type, bytes) pairs."""
    return b"".join(bytes([len(v) + 1, t]) + v for t, v in fields)


class Gatt:
    """An attribute table: (handle, type uuid bytes, value, perms). perms: 'r', 'w', 'a' (needs
    authentication to read)."""

    def __init__(self):
        self.attrs = []
        self.h = 1

    def _add(self, uuid, value, perms="r"):
        self.attrs.append([self.h, uuid, bytes(value), perms])
        self.h += 1
        return self.h - 1

    def service(self, uuid):
        return self._add(struct.pack("<H", 0x2800), uuid)

    def char(self, uuid, props, value=b"", perms="r", cccd=False):
        decl = self.h
        self._add(struct.pack("<H", 0x2803), bytes([props]) + struct.pack("<H", decl + 1) + uuid)
        v = self._add(uuid, value, perms)
        c = self._add(struct.pack("<H", 0x2902), b"\0\0", "rw") if cccd else None
        return v, c

    def by_handle(self, h):
        for a in self.attrs:
            if a[0] == h:
                return a
        return None


def u16(v):
    return struct.pack("<H", v)


def u128(s):
    return bytes(reversed(bytes.fromhex(s.replace("-", ""))))


VENDOR_SVC = "65786365-6c70-6f69-6e74-2e636f6d0000"
VENDOR_W = "65786365-6c70-6f69-6e74-2e636f6d0001"
VENDOR_A = "65786365-6c70-6f69-6e74-2e636f6d0002"


def speaker_gatt():
    """The design's JBL Flip 6: GAP, battery, a vendor service, Device Information."""
    g = Gatt()
    g.service(u16(0x1800))
    g.char(u16(0x2A00), 0x02, b"JBL Flip 6")
    g.char(u16(0x2A01), 0x02, u16(0x0841))
    g.service(u16(0x180F))
    g.battery = g.char(u16(0x2A19), 0x12, b"\x55", cccd=True)
    g.service(u128(VENDOR_SVC))
    g.vendor = g.char(u128(VENDOR_W), 0x1C, b"", perms="w", cccd=True)
    g.char(u128(VENDOR_A), 0x02, b"secret", perms="a")
    g.service(u16(0x180A))
    g.char(u16(0x2A29), 0x02, b"HARMAN")
    return g


class Periodic:
    """Periodic advertising of an extended advertising set: its data (or seconds since the sync -> the data
    then), its interval in 1.25 ms steps, a BIGInfo (the 17 bytes after the sync handle), and how many
    seconds after the first sync it stops (Sync Lost); a sync after that lasts."""

    def __init__(self, data, interval=80, sid=1, biginfo=None, stop_after=None, chunk=None):
        self.data = data
        self.interval = interval
        self.sid = sid
        self.biginfo = biginfo
        self.stop_after = stop_after
        self.chunk = chunk          # the data in parts of this many bytes (more to come, then complete)


class Device:
    def __init__(self, addr, adv, rsp=None, rssi=-60, addr_type=0, evtype=0, interval=0.2, gatt=None,
                 answers=True, rssi_fn=None, drop_after=None, on=None, security=None, fail_first=0,
                 periodic=None):
        self.addr = addr
        self.raw = addr_bytes(addr)
        self.adv = adv                  # or seconds since the first scan -> the advert then
        self.rsp = rsp
        self.rssi = rssi
        self.addr_type = addr_type
        self.evtype = evtype
        self.interval = interval
        self.gatt = gatt
        self.answers = answers      # connects when asked
        self.rssi_fn = rssi_fn      # seconds since the scan began -> rssi
        self.drop_after = drop_after  # the peripheral ends a connection after this many seconds
        self.on = on                # seconds since the first scan began -> advertising then (an address that changes)
        self.security = security    # fakesmp.Security: it pairs; None answers "pairing not supported"
        self.fail_first = fail_first  # its first connections end at once: Failed to be Established (0x3E)
        self.periodic = periodic    # Periodic: an extended advertiser with periodic advertising


class Conn:
    """One app's connection to the controller."""

    def __init__(self, ctl, sock):
        self.ctl = ctl
        self.sock = sock
        self.lock = threading.Lock()
        self.scanning = False
        self.active = True
        self.scan_t0 = 0
        self.first_scan = 0
        self.handle = 0
        self.up = False
        self.peer = None
        self.pending = None
        self.fails = {}               # per run: the connections that failed to be established, by address
        self.notify = {}
        self.values = {}
        self.writes = []
        self.mtu = 23
        self.alive = True
        self.log = []               # every H4 packet: ("in", bytes) to BLEak, ("out", bytes) from it
        self.keys = None            # the controller's P-256 key pair, for BLEak
        self.resp = None            # the peripheral's side of pairing
        self.sync = None            # (device, handle, since) of the periodic train followed
        self.sync_asked = None      # the device a Create Sync waits for
        self.n_syncs = 0

    def send(self, pkt):
        with self.lock:
            self.log.append(("in", bytes(pkt)))
            try:
                self.sock.sendall(pkt)
            except OSError:
                self.alive = False

    def event(self, code, params):
        self.send(bytes([4, code, len(params)]) + params)

    def complete(self, op, ret=b"\0"):
        self.event(0x0E, bytes([1]) + u16(op) + ret)

    def status(self, op, st=0):
        self.event(0x0F, bytes([st, 1]) + u16(op))

    def le(self, sub, params):
        self.event(0x3E, bytes([sub]) + params)

    def acl(self, cid, pdu):
        l2 = u16(len(pdu)) + u16(cid) + pdu
        self.send(bytes([2]) + u16(self.handle) + u16(len(l2)) + l2)

    # ---- the host's packets ----

    def command(self, op, p):
        self.ctl.ops.append(op)
        if op in (0x0C03, 0x0C01, 0x2001):
            if op == 0x0C03:
                self.scanning = False
            self.complete(op)
        elif op == 0x1009:
            self.complete(op, b"\0" + addr_bytes("3C:84:27:1A:2F:09"))
        elif op == 0x2002:
            self.complete(op, b"\0" + u16(251) + bytes([4]))
        elif op == 0x2003:
            self.complete(op, b"\0" + bytes([0, 0x10 if self.ctl.extended else 0, 0, 0, 0, 0, 0, 0]))
        elif op == 0x200B:
            self.active = bool(p[0])
            self.complete(op)
        elif op == 0x2041:
            self.active = bool(p[3])
            self.complete(op)
        elif op in (0x200C, 0x2042):
            if p[0] and not self.scanning:
                self.scan_t0 = time.time()
                self.first_scan = self.first_scan or self.scan_t0
            self.scanning = bool(p[0])
            self.ext = op == 0x2042
            self.complete(op)
        elif op in (0x200D, 0x2043):
            self.status(op)
            peer = p[6:12] if op == 0x200D else p[3:9]      # legacy, or Extended Create Connection
            dev = next((d for d in self.ctl.devices if d.raw == peer), None)
            self.pending = dev
            if dev and dev.answers:
                threading.Timer(0.15, self.connected, (dev,)).start()
        elif op == 0x200E:
            self.complete(op)
            if self.pending and not self.up:
                self.pending = None
                self.le(0x01, bytes([0x02]) + bytes(17))
        elif op == 0x2025:                  # LE Read Local P-256 Public Key
            self.status(op)
            self.keys = KeyPair()
            self.le(0x08, b"\0" + self.keys.air)
        elif op == 0x2026:                  # LE Generate DHKey
            self.status(op)
            dh = self.keys.dhkey(p[:64]) if self.keys else None
            self.le(0x09, (b"\0" + dh) if dh else b"\x12" + bytes(32))
        elif op == 0x2044:                  # LE Periodic Advertising Create Sync
            self.status(op)
            dev = next((d for d in self.ctl.devices if d.raw == p[3:9] and d.periodic and d.periodic.sid == p[1]),
                       None)
            self.ctl.syncs.append(bytes(p))
            self.sync_asked = dev
            if dev:
                threading.Timer(0.3, self.synced, (dev,)).start()
        elif op == 0x2045:                  # ... Cancel
            self.complete(op)
            if self.sync_asked or not self.sync:
                self.sync_asked = None
                self.le(0x0E, bytes([0x44]) + bytes(14))
        elif op == 0x2046:                  # LE Periodic Advertising Terminate Sync
            self.sync = None
            self.complete(op)
        elif op == 0x2019:                  # LE Enable Encryption
            self.status(op)
            st, out = self.resp.encrypt(p[12:28], struct.unpack("<H", p[10:12])[0], p[2:10]) if self.resp \
                else (0x06, [])
            self.event(0x08, bytes([st]) + u16(self.handle) + bytes([0 if st else 1]))
            for k in out:
                self.acl(6, k)
        elif op == 0x0406:
            h = struct.unpack("<H", p[:2])[0]
            self.status(op)
            if self.up and h == self.handle:
                self.up = False
                self.peer = None
                self.event(0x05, bytes([0]) + u16(h) + bytes([0x16]))
        else:
            self.complete(op, b"\x01")      # unknown command

    def connected(self, dev):
        if self.pending is not dev or not self.alive:
            return
        self.pending = None
        self.handle = 0x0000          # the C6's first handle is 0
        self.up = True
        self.peer = dev
        self.mtu = 23
        self.values = {a[0]: a[2] for a in dev.gatt.attrs} if dev.gatt else {}
        self.resp = Responder(dev.security, lambda pdu: self.acl(6, pdu), dev.raw, dev.addr_type & 1,
                              addr_bytes("3C:84:27:1A:2F:09"), 0) if dev.security else None
        self.le(0x01, bytes([0]) + u16(self.handle) + bytes([0, dev.addr_type]) + dev.raw + u16(24) + u16(0) +
                u16(400) + bytes([0]))
        self.ctl.connects += 1
        if self.fails.get(dev.addr, 0) < dev.fail_first:      # the first connection event was missed
            self.fails[dev.addr] = self.fails.get(dev.addr, 0) + 1
            threading.Timer(0.1, self.drop, (0x3E,)).start()
            return
        if dev.drop_after:
            threading.Timer(dev.drop_after, self.drop).start()

    def synced(self, dev):
        if self.sync_asked is not dev or not self.alive:
            return
        self.sync_asked = None
        self.sync = (dev, 0x0001, time.time())
        self.n_syncs += 1
        self.le(0x0E, bytes([0]) + u16(1) + bytes([dev.periodic.sid, dev.addr_type]) + dev.raw + bytes([2]) +
                u16(dev.periodic.interval) + bytes([0]))

    def periodic(self, now, t0):
        dev, h, since = self.sync
        pa = dev.periodic
        if pa.stop_after is not None and self.n_syncs == 1 and now - since >= pa.stop_after:
            self.sync = None
            self.le(0x10, u16(h))
            return
        if now - t0.get(("pa", h), 0) < max(pa.interval * 0.00125, 0.1):
            return
        t0[("pa", h)] = now
        data = pa.data(now - since) if callable(pa.data) else pa.data
        parts = [data[i:i + pa.chunk] for i in range(0, len(data), pa.chunk)] if pa.chunk and data else [data]
        for i, part in enumerate(parts):
            more = i + 1 < len(parts)
            self.le(0x0F, u16(h) + bytes([0x7F, (dev.rssi - 2) & 0xFF, 0xFF, 1 if more else 0, len(part)]) + part)
        if pa.biginfo:
            self.le(0x22, u16(h) + pa.biginfo)

    def drop(self, reason=0x13):
        """The peripheral ends the connection."""
        if self.up:
            h, self.up = self.handle, False
            self.peer = None
            self.event(0x05, bytes([0]) + u16(h) + bytes([reason]))

    def smp(self, pdu):
        if self.resp:
            self.resp.pdu(pdu)
        elif pdu[:1] == b"\x01":
            self.acl(6, b"\x05\x05")      # pairing not supported

    def security(self, perms):
        """The ATT error for an attribute's perms on this link: 'e' needs encryption, 'm' MITM."""
        enc = self.resp and self.resp.encrypted
        if "m" in perms and not (enc and self.resp.authenticated):
            return 0x05 if enc else 0x0F
        if "e" in perms and not enc:
            return 0x0F
        return 0

    def att(self, pdu):
        g = self.peer.gatt if self.peer else None
        if not g:
            return
        op = pdu[0]
        err = lambda h, code: self.acl(4, bytes([1, op]) + u16(h) + bytes([code]))  # noqa: E731
        if op == 0x02:
            self.mtu = min(struct.unpack("<H", pdu[1:3])[0], self.ctl.mtu)
            self.acl(4, bytes([3]) + u16(self.ctl.mtu))
        elif op == 0x10:                    # Read By Group Type
            s, e = struct.unpack("<HH", pdu[1:5])
            out, size = b"", None
            svcs = [a for a in g.attrs if a[1] == u16(0x2800)]
            for i, a in enumerate(svcs):
                if not s <= a[0] <= e:
                    continue
                end = svcs[i + 1][0] - 1 if i + 1 < len(svcs) else 0xFFFF
                item = u16(a[0]) + u16(end) + a[2]
                if size is None:
                    size = len(item)
                if len(item) != size or 2 + len(out) + size > self.mtu:
                    break
                out += item
            if not out:
                return err(s, 0x0A)
            self.acl(4, bytes([0x11, size]) + out)
        elif op == 0x08:                    # Read By Type
            s, e = struct.unpack("<HH", pdu[1:5])
            t = pdu[5:]
            out, size = b"", None
            for a in g.attrs:
                if s <= a[0] <= e and a[1] == t:
                    item = u16(a[0]) + a[2]
                    if size is None:
                        size = len(item)
                    if len(item) != size or 2 + len(out) + size > self.mtu:
                        break
                    out += item
            if not out:
                return err(s, 0x0A)
            self.acl(4, bytes([0x09, size]) + out)
        elif op == 0x04:                    # Find Information
            s, e = struct.unpack("<HH", pdu[1:5])
            out = b""
            for a in g.attrs:
                if s <= a[0] <= e and len(a[1]) == 2 and 2 + len(out) + 4 <= self.mtu:
                    out += u16(a[0]) + a[1]
            if not out:
                return err(s, 0x0A)
            self.acl(4, bytes([0x05, 1]) + out)
        elif op in (0x0A, 0x0C):            # Read, Read Blob
            h = struct.unpack("<H", pdu[1:3])[0]
            off = struct.unpack("<H", pdu[3:5])[0] if op == 0x0C else 0
            a = g.by_handle(h)
            if not a:
                return err(h, 0x01)
            if "a" in a[3]:
                return err(h, 0x05)
            if "r" not in a[3]:
                return err(h, 0x02)
            if self.security(a[3]):
                return err(h, self.security(a[3]))
            v = self.values.get(h, a[2])
            self.acl(4, bytes([op + 1]) + v[off:off + self.mtu - 1])
        elif op in (0x12, 0x52):            # Write Request, Write Command
            h = struct.unpack("<H", pdu[1:3])[0]
            v = pdu[3:]
            a = g.by_handle(h)
            if not a or "w" not in a[3]:
                return err(h, 0x03) if op == 0x12 else None
            if self.security(a[3]):
                return err(h, self.security(a[3])) if op == 0x12 else None
            self.values[h] = v
            self.writes.append((h, v, op == 0x12))
            self.ctl.writes.append((h, v, op == 0x12))
            if a[1] == u16(0x2902):
                self.notify[h - 1] = v[:1] in (b"\x01", b"\x02")
            if op == 0x12:
                self.acl(4, b"\x13")
        elif op == 0x1E:                    # a confirmation
            pass
        elif op & 1 == 0:
            err(0, 0x06)

    def adverts(self):
        t0 = {}
        while self.alive and not self.ctl.stopping:
            now = time.time()
            if self.scanning:
                for d in self.ctl.devices:
                    if now - t0.get(d.addr, 0) < d.interval or (d.on and not d.on(now - self.first_scan)):
                        continue
                    t0[d.addr] = now
                    rssi = d.rssi_fn(now - self.scan_t0) if d.rssi_fn else d.rssi
                    self.report(d, d.evtype, d.adv(now - self.first_scan) if callable(d.adv) else d.adv, rssi)
                    if d.rsp is not None and self.active and d.evtype in (0, 2):
                        self.report(d, 4, d.rsp, rssi - 1)
            if self.sync:
                self.periodic(now, t0)
            for h, on in list(self.notify.items()):
                if on and self.up and now - t0.get(("n", h), 0) >= 1:
                    t0[("n", h)] = now
                    self.ctl.notes += 1
                    self.acl(4, b"\x1b" + u16(h) + bytes([1, self.ctl.notes & 0xFF, 0, 0x3C, 0xFF, 0]))
            time.sleep(0.02)

    def report(self, d, evtype, data, rssi):
        if self.ext and d.periodic:     # an extended advert (on a secondary channel, 2M) with periodic advertising
            self.le(0x0D, bytes([1]) + u16(0x0000) + bytes([d.addr_type]) + d.raw + bytes([1, 2, d.periodic.sid,
                    0x7F, rssi & 0xFF]) + u16(d.periodic.interval) + bytes([0]) + bytes(6) + bytes([len(data)]) +
                    data)
        elif self.ext:
            t = {0: 0x13, 1: 0x15, 2: 0x12, 3: 0x10, 4: 0x1B}[evtype]
            self.le(0x0D, bytes([1]) + u16(t) + bytes([d.addr_type]) + d.raw + bytes([1, 0, 0xFF, 0x7F,
                    rssi & 0xFF]) + u16(0) + bytes([0]) + bytes(6) + bytes([len(data)]) + data)
        else:
            self.le(0x02, bytes([1, evtype, d.addr_type]) + d.raw + bytes([len(data)]) + data + bytes([rssi & 0xFF]))

    def run(self):
        self.ext = False
        threading.Thread(target=self.adverts, daemon=True).start()
        buf = b""
        acl = {}
        while self.alive and not self.ctl.stopping:
            try:
                b = self.sock.recv(4096)
            except OSError:
                break
            if not b:
                break
            buf += b
            while buf:
                t = buf[0]
                if t == 1 and len(buf) >= 4 and len(buf) >= 4 + buf[3]:
                    op = struct.unpack("<H", buf[1:3])[0]
                    self.log.append(("out", bytes(buf[:4 + buf[3]])))
                    p, buf = buf[4:4 + buf[3]], buf[4 + buf[3]:]
                    self.command(op, p)
                elif t == 2 and len(buf) >= 5:
                    hf, n = struct.unpack("<HH", buf[1:5])
                    if len(buf) < 5 + n:
                        break
                    self.log.append(("out", bytes(buf[:5 + n])))
                    data, buf = buf[5:5 + n], buf[5 + n:]
                    self.event(0x13, bytes([1]) + u16(hf & 0xFFF) + u16(1))
                    if hf >> 12 & 3 == 1:
                        acl["data"] = acl.get("data", b"") + data
                    else:
                        acl["data"] = data
                    d = acl["data"]
                    if len(d) >= 4 and len(d) >= 4 + struct.unpack("<H", d[:2])[0]:
                        n2, cid = struct.unpack("<HH", d[:4])
                        if cid == 4:
                            self.att(d[4:4 + n2])
                        elif cid == 6:
                            self.smp(d[4:4 + n2])
                        acl["data"] = b""
                else:
                    break
        self.alive = False
        self.sock.close()


class Controller:
    def __init__(self, path, devices, extended=False, mtu=247):
        self.path = path
        self.devices = devices
        self.extended = extended
        self.mtu = mtu
        self.stopping = False
        self.conns = []
        self.ops = []
        self.writes = []
        self.connects = 0
        self.notes = 0
        self.syncs = []             # the Create Sync commands' parameters

    def start(self):
        if os.path.exists(self.path):
            os.unlink(self.path)
        self.srv = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.srv.bind(self.path)
        self.srv.listen(8)
        threading.Thread(target=self.accept, daemon=True).start()
        return self

    def accept(self):
        while not self.stopping:
            try:
                s, _ = self.srv.accept()
            except OSError:
                return
            c = Conn(self, s)
            self.conns.append(c)
            threading.Thread(target=c.run, daemon=True).start()

    def stop(self):
        self.stopping = True
        self.srv.close()
        for c in self.conns:
            c.alive = False
            try:
                c.sock.close()
            except OSError:
                pass
