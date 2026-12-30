"""Tests chromatic.py with a pretend console:  python test/test_chromatic.py"""
import asyncio, hashlib, json, pathlib, random, struct, sys, tempfile, types, zlib
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))
import chromatic as c

def make_game(seed, size=0x40000):
    r = random.Random(seed)
    game = bytearray(b"".join(b"\xff" * 4096 if page % 3 == 2 else bytes(r.choices(b"abcdefgh", k=2048)) + r.randbytes(2048) for page in range(size // 4096)))
    game[0x14D] = (-sum(game[0x134:0x14D]) - 25) & 255
    return bytes(game)

class Pretend:
    """The rules of game_store.c, without the radio."""
    def __init__(self, before=b"", fault=""):
        self.flash = bytearray(before.ljust(0x200000, b"\xff")); self.fault = fault; self.count = self.opens = self.state = self.error = self.size = self.got = self.known = self.cart = self.pct = 0
        self.have, self.next, self.at, self.rec, self.written = set(), None, 0, b"", 0
    async def open(self):
        self.opens += 1; self.up = True
        if self.fault == "off": raise c.Lost("can't find it")
    async def close(self): self.up = False
    def skip(self):
        while self.got < self.size and self.got % 4096 == 0 and self.got // 4096 in self.have: self.got += 4096
    async def write(self, m, wait=True):
        if not self.up: raise OSError("not connected")
        self.count += 1; k, m = m[:1], bytes(m)
        if self.fault == "drops" and self.count in (40, 90, 200): self.up = False; raise OSError("connection dropped")
        if self.fault == "loses" and not wait and self.count % 97 == 0: return
        if k in b"ML" and len(m) == 1: self.next = k; return
        if k == b"B":
            size, h = struct.unpack("<I", m[1:5])[0], m[5:]
            if not (self.state == 1 and h == self.hash): self.size, self.hash, self.state, self.error, self.got, self.known, self.cart = size, h, 1, 0, 0, 0, 0
        elif self.state != 1: return
        elif k == b"P":
            first, *sums = struct.unpack(f"<H{(len(m) - 3) // 4}I", m[1:])
            if first == 0: self.known = self.got = 0; self.have = set()
            for page, s in enumerate(sums, first):
                if s == c.BLANK: self.flash[page * 4096:page * 4096 + 4096] = b"\xff" * 4096
                if zlib.crc32(self.flash[page * 4096:page * 4096 + 4096]) == s or (self.fault == "wrongmap" and page == 4): self.have.add(page)
            self.known += len(sums); self.known == self.size // 4096 and self.skip()
        elif k == b"S":
            at = struct.unpack("<I", m[1:5])[0]
            if at == 0:
                self.at, self.rec = 0, b""
                if self.fault == "nomemory": self.state, self.error = 4, 6; return
            if at != self.at: return
            self.at += len(m) - 5; self.rec += m[5:]
            while len(self.rec) >= 4:
                page, n = struct.unpack("<HH", self.rec[:4])
                if len(self.rec) < 4 + n: break
                part = self.rec[4:4 + n]; self.rec = self.rec[4 + n:]; part = part if n == 4096 else zlib.decompress(part, -15)
                assert page * 4096 == self.got and len(part) == 4096; self.flash[self.got:self.got + 4096] = part; self.got += 4096; self.skip()
        elif k == b"D":
            at = struct.unpack("<I", m[1:5])[0]
            if at == self.got: self.flash[at:at + len(m) - 5] = m[5:]; self.got += len(m) - 5
        elif k == b"E":
            good = self.got == self.size and hashlib.sha256(self.flash[:self.size]).digest() == self.hash
            self.state, self.error = (3, 0) if good else (4, 4 if self.got == self.size else 3); self.cart, self.pct = (1 if good else 0), 0
    async def read(self):
        if not self.up: raise OSError("not connected")
        n, self.next = self.next, None
        if n == b"M": return bytes([self.state == 1 and self.known == self.size // 4096, 0]) + bytes(sum((p * 8 + b in self.have) << b for b in range(8)) for p in range(64))
        if self.cart == 1:
            self.pct += 9
            if self.fault == "nocart": self.cart = 3
            elif self.pct >= 100: self.cart, self.written = 2, self.written + 1
        return struct.pack("<4B4I4B", 1, self.state, self.error, 1 if self.fault == "old" else 2, self.size, self.got, 1, 1, self.cart, 2 if self.cart == 3 else 0, min(self.pct, 100), 1)

bad = 0
def ok(good, text):
    global bad; bad += not good; print("PASS" if good else "FAIL", text)
def sending(name, new, before=b"", fault="", works=True, most=None):
    p, out = Pretend(before, fault), []
    try: asyncio.run(c.Sender(p, new, out.append, 0).run()); end = "DONE"
    except c.Stop as e: end = str(e)
    ok((end == "DONE") == works and (not works or (p.flash[:len(new)] == new and p.written == 1)) and (most is None or p.count <= most), f"send, {name}: {end}, {p.count} messages, {p.opens} connections")
A, B = make_game(1), make_game(1)
B = bytearray(B); B[0x4000:0x4010] = b"something new :)"; B = bytes(B)
sending("new game", A); sending("small change", B, A, most=60); sending("the same again", A, A, most=8)
for f in ("drops", "loses", "wrongmap", "nomemory"): sending(f, A, B if f == "wrongmap" else b"", f)
for f in ("nocart", "off", "old"): sending(f, A, b"", f, works=False)
for name, data in (("odd size", b"x" * 40000), ("not a game", bytes(0x8000))):
    with tempfile.TemporaryDirectory() as t:
        f = pathlib.Path(t) / "x.gbc"; f.write_bytes(data)
        try: c.load_game(f); ok(False, name)
        except c.Stop as e: ok(True, f"refuses {name}: {e}")

# ---- installing: esptool and openFPGALoader are pretended, so the commands themselves are tested too
import re, types
r = random.Random(7); K4 = 0x400000
def app(seed, version): return b"\xe9" + bytes(31) + struct.pack("<I", 0xABCD5432) + bytes(12) + version.encode().ljust(32, b"\0") + b"mcu_fw".ljust(32, b"\0") + random.Random(seed).randbytes(900000)
def chip(seed, size): return b"\xff" * 64 + b"\xa5\xc3" + bytes.fromhex("0001281b") + random.Random(seed).randbytes(size)
STOCK_MENU = bytearray(r.randbytes(K4)); STOCK_MENU[0x10000:0x110000] = app(1, "0.13.8").ljust(0x100000, b"\xff"); STOCK_MENU = bytes(STOCK_MENU)
STOCK_GAME = chip(2, 900000).ljust(K4, b"\xff"); MENU, GAME = app(3, "2.0"), chip(4, 880000); END = 900070
c.STOCK_LAYOUT = (0x1000, 0x9000, c.sha(STOCK_MENU[0x1000:0x9000])); c.STOCK_CHIP = (END, c.sha(STOCK_GAME[:END]))
class Console:
    def __init__(self, fault=""): self.menu, self.game, self.fault, self.writes = bytearray(STOCK_MENU), bytearray(STOCK_GAME), fault, []
    def alive(self): return bytes(self.game[64:66]) == b"\xa5\xc3" and not (self.fault == "wontstart" and self.game[:len(GAME)] == GAME)
    def run(self, *a, limit=0, env=None):
        a = [str(x) for x in a]
        if "esptool" in a:
            if not self.alive(): return 1, "no answer"
            if "read_mac" in a: return 0, "MAC: aa:bb:cc:dd:ee:ff\n"
            if "read_flash" in a: i = a.index("read_flash"); s, n = int(a[i + 1], 16), int(a[i + 2], 16); pathlib.Path(a[i + 3]).write_bytes(self.menu[s:s + n]); return 0, ""
            s, d = int(a[-2], 16), pathlib.Path(a[-1]).read_bytes()
            if "write_flash" in a:
                self.menu[s:s + len(d)] = d; self.writes.append("menu")
                if self.fault == "badmenu" and d[:len(MENU)] == MENU: self.menu[s + 500] ^= 1
                return 0, ""
            return (0 if self.menu[s:s + len(d)] == d else 1), "verify"
        if "--detect" in a: return 0, "idcode 0x1281b model GW5A-25"
        if "--dump-flash" in a:
            n = int(a[a.index("--file-size") + 1]); d = bytearray(self.game[:n])
            if self.fault == "badcable": d[random.randrange(100, n)] ^= 1
            pathlib.Path(a[-1]).write_bytes(d); return 0, ""
        if "--write-flash" in a:
            d = pathlib.Path(a[-1]).read_bytes(); assert len(d) % 0x10000 == 0; self.game[:len(d)] = d; self.writes.append("game")
            if self.fault == "badwrite" and d[:len(GAME)] == GAME: self.game[5000] ^= 1
        return 0, ""
real_back = c.come_back; c.come_back = lambda mac, seconds=0: real_back(mac, 0.02); c.need = lambda *a: None; c.shutil.which = lambda n, path=None: n; c.time.sleep = lambda s: None
def attempt(what):
    try: what(); return "DONE"
    except c.Stop as e: return str(e)
def installing(name, fault="", want="DONE", new=True, answer=None, change=None, then=None):
    with tempfile.TemporaryDirectory() as t:
        t = pathlib.Path(t); (t / "fw").mkdir(); (t / "fw/menu-chip.bin").write_bytes(MENU); (t / "fw/game-chip.bin").write_bytes(GAME)
        (t / "fw/sha256.txt").write_text(f"{c.sha(MENU)}  menu-chip.bin\n{c.sha(GAME) if fault != 'damaged' else '0' * 64}  game-chip.bin\n")
        x = Console(fault); change and change(x); first = bytes(x.menu), bytes(x.game); c.run, c.HOME, c.BACKUPS, c.FIRMWARE = x.run, t, t / "b", t / "fw"; c.input = lambda q: answer or q.split()[1]
        ports = types.ModuleType("serial.tools"); ports.list_ports = types.SimpleNamespace(comports=lambda: [types.SimpleNamespace(device="P", vid=0x374E, pid=0x0101)] if x.alive() else []); sys.modules["serial"] = types.ModuleType("serial"); sys.modules["serial.tools"] = ports
        end = attempt(c.install); right = (x.menu[0x10000:0x10000 + len(MENU)] == MENU and x.game[:len(GAME)] == GAME and x.menu[:0x10000] == first[0][:0x10000] and x.menu[0x110000:] == first[0][0x110000:]) if new else (bytes(x.menu), bytes(x.game)) == first
        ok(want in end and right and x.alive(), f"install, {name}: {end}")
        if then: then(x, first)
def put_back(x, first): end = attempt(c.restore); ok(end == "DONE" and (bytes(x.menu), bytes(x.game)) == first, f"  restore: {end}, exactly as before")
def broken(x, first): x.game[60:70] = bytes(10); put_back(x, first)
def update(x, first):
    x.menu[0x10000:0x10000 + 0x100000] = app(9, "1.0").ljust(0x100000, b"\xff"); x.writes.clear(); end = attempt(c.install); ok(end == "DONE" and x.writes == ["menu"] and x.menu[0x10000:0x10000 + len(MENU)] == MENU, f"  update: {end}, wrote only {x.writes}"); put_back(x, first)
def other(x): x.menu[0x10000:0x110000] = app(1, "0.14.0").ljust(0x100000, b"\xff")
def otherchip(x): x.game[70000] ^= 1
installing("a new console", then=put_back); installing("then the game chip breaks", then=broken); installing("then a newer version", then=update)
for name, fault in (("the new game chip doesn't start", "wontstart"), ("the game chip writes wrong", "badwrite"), ("the menu chip writes wrong", "badmenu")): installing(name, fault, "Your own versions are back", new=False)
for name, k in (("bad cable", dict(fault="badcable", want="Try another cable")), ("another firmware", dict(change=other, want="0.14.0")), ("another game chip", dict(change=otherchip, want="game chip doesn't have")), ("damaged download", dict(fault="damaged", want="damaged")), ("the user says no", dict(answer="no", want="nothing was changed"))): installing(name, new=False, **k)
root = pathlib.Path(c.__file__).resolve().parent; head = (root / "mcu/components/bt_port/console_name.h").read_text(); real = (root / "firmware/menu-chip.bin").read_bytes()
ok(f'"{c.VERSION}"' in head and c.VERSION.encode() + b"\0" in real and c.VERSION in (root / "RELEASE.md").read_text(), f"version {c.VERSION} is the same in the script, the source, the firmware file and the release notes")
print("failures:", bad); sys.exit(bool(bad))
