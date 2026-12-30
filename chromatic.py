#!/usr/bin/env python3
"""Send Game Boy games to a ModRetro Chromatic over Bluetooth. Works on Windows, macOS and Linux.

  python chromatic.py                  a small menu
  python chromatic.py send GAME.gbc    put a game on the cartridge (replaces the one on it)
  python chromatic.py install          put the Bluetooth firmware on the console, by USB
  python chromatic.py restore          put back what was on it before
  python chromatic.py log              what the last cartridge write went through
  python chromatic.py build            build the game chip file yourself (needs a licence from Gowin)

Another console name:  add  --name "My Chromatic"
"""
import argparse
import asyncio
import hashlib
import importlib.util
import json
import os
import pathlib
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import urllib.request
import zlib

HERE = pathlib.Path(__file__).resolve().parent


class Stop(Exception):
    """Trying again would not help."""


class Lost(Exception):
    """Connect again and carry on."""


def need(module, package=None):
    if importlib.util.find_spec(module) is None:
        raise Stop(f"first run:  {sys.executable} -m pip install {package or module}")


# ---------------------------------------------------------------- sending

UUID = "434d000%d-206e-3da1-8f4b-42771e5c9a01"
PAGE = 4096
BLANK = zlib.crc32(b"\xff" * PAGE)
RECEIVING, READY = 1, 3
GAME_ERRORS = ["?", "wrong size", "the console could not save it", "parts were missing", "it was damaged on the way",
               "it is not a Game Boy game", "not enough memory"]
CART_ERRORS = ["?", "the console needs the new game chip version too", "there is no cartridge in it", "unknown cartridge",
               "the cartridge is locked", "the game is too big for this cartridge", "there is no game to write",
               "the game chip stopped answering", "the cartridge doesn't keep what is written", "not enough memory",
               "the cartridge doesn't answer. Switch off, clean the cartridge and push it in firmly"]


def why(texts, number):
    return texts[number] if number < len(texts) else f"error {number}"


def load_game(path):
    game = pathlib.Path(path).read_bytes()
    size = len(game)
    if not 0x8000 <= size <= 0x200000 or size & (size - 1):
        raise Stop(f"that is not a Game Boy game (size {size})")
    if (-sum(game[0x134:0x14D]) - 25) & 255 != game[0x14D]:
        raise Stop("that is not a Game Boy game (header check)")
    return game


class Radio:
    """The Bluetooth connection. The tests put something else in its place."""

    def __init__(self, name):
        self.name, self.client = name, None

    async def open(self):
        from bleak import BleakClient, BleakScanner
        found = await BleakScanner.find_device_by_filter(
            lambda device, seen: self.name in (device.name, seen.local_name), timeout=10)
        if found is None:
            raise Lost(f'can\'t find "{self.name}". Is Bluetooth ON in its SYSTEM menu?')
        try:
            await self._connect(BleakClient(found))
        except Exception:
            if sys.platform != "win32":
                raise
            # After a firmware update Windows can refuse the new list of features. The one it remembers still works.
            await self.close()
            await self._connect(BleakClient(found, winrt={"use_cached_services": True}))

    async def _connect(self, client):
        self.client = client
        await client.connect()
        self.rx = client.services.get_characteristic(UUID % 1)
        self.status = client.services.get_characteristic(UUID % 2)
        if not self.rx or not self.status:
            raise Stop("this Chromatic doesn't have the Bluetooth firmware")
        self.quick = "write-without-response" in self.rx.properties
        self._hurry()

    def _hurry(self):
        """Windows 11 talks to the console 4 times more often if asked. Everything works without it."""
        try:
            from winrt.windows.devices.bluetooth import BluetoothLEPreferredConnectionParameters as Wish
            device = self.client._backend._requester
            self._wish = device.request_preferred_connection_parameters(Wish.throughput_optimized)
        except Exception:
            pass

    async def write(self, message, wait=True):
        await self.client.write_gatt_char(self.rx, message, response=wait or not self.quick)

    async def read(self):
        return bytes(await self.client.read_gatt_char(self.status))

    async def close(self):
        if self.client:
            try:
                await self.client.disconnect()
            except Exception:
                pass
        self.client = None


class Sender:
    def __init__(self, radio, game, say=print, nap=0.03):
        self.radio, self.game, self.say, self.nap = radio, game, say, nap
        self.plain = False      # send everything as it is: only if packing did not work
        self.sent = False       # everything is there, and it was told to check
        self.shown = {}

    async def ask(self):
        """The console's status."""
        data = await self.radio.read()
        if len(data) != 24 or data[3] < 2:
            raise Stop("this Chromatic has another version of the Bluetooth firmware. Run: chromatic.py install")
        names = "version state error features size got free low cart cart_error percent itself"
        return argparse.Namespace(**dict(zip(names.split(), struct.unpack("<4B4I4B", data))))

    async def extra(self, letter, size):
        """The map ('M') or the log ('L') comes once in place of the status."""
        await self.radio.write(letter)
        for _ in range(20):
            data = await self.radio.read()
            if len(data) == size:
                return data
            await asyncio.sleep(self.nap)
        raise Lost("the Chromatic doesn't answer")

    def progress(self, what, percent):
        if percent // 10 > self.shown.get(what, 0):
            self.shown[what] = percent // 10
            self.say(f"  {what} {percent // 10 * 10}%")

    def check(self, status):
        if status.state == RECEIVING:
            return
        if status.error in (4, 6) and not self.plain:
            self.plain = True
            raise Lost("packing didn't work, sending it unpacked")
        raise Stop("the Chromatic stopped: " + why(GAME_ERRORS, status.error))

    async def run(self):
        """Sends the game and stays until it is on the cartridge."""
        start = time.monotonic()
        for attempt in range(6):
            try:
                await self.radio.open()
                await self.transfer()
                await self.watch()
                self.say(f"DONE! The game is on the cartridge. It took {time.monotonic() - start:.0f} s.")
                return
            except Stop:
                raise
            except Exception as error:      # Lost, or whatever the computer's Bluetooth came up with
                if attempt == 5:
                    raise Stop(str(error) or type(error).__name__) from error
                self.say(f"  connection trouble ({error or type(error).__name__}), trying again...")
            finally:
                await self.radio.close()
            await asyncio.sleep(self.nap * 60)

    async def transfer(self):
        game, status = self.game, await self.ask()
        if not (self.sent and status.size == len(game) and status.state in (2, READY)):
            self.sent = False
            if status.cart == 1:
                raise Stop("the Chromatic is still writing the last game. Wait for DONE!")
            await self.radio.write(b"B" + struct.pack("<I", len(game)) + hashlib.sha256(game).digest())
            for turn in range(60):
                status = await self.ask()
                if status.size == len(game) and (status.state == RECEIVING or (status.state == 4 and turn > 15)):
                    break
                await asyncio.sleep(self.nap)
            self.check(status)
            await (self.send_plain(status) if self.plain else self.send_changes())
            self.sent = True
            await self.radio.write(b"E")
        for turn in range(700):
            status = await self.ask()
            if status.state >= READY:
                break
            if status.state == RECEIVING and turn % 20 == 19:
                await self.radio.write(b"E")
            await asyncio.sleep(self.nap * 3)
        if status.state != READY:
            self.sent = False
            self.check(status)
            raise Lost("the Chromatic takes too long to check the game")
        self.say("The game arrived and is complete. Writing the cartridge, don't switch off...")

    async def missing(self):
        """The console compares checksums of all 4 KB parts with what it has, and tells which ones it needs."""
        sums = [zlib.crc32(self.game[at:at + PAGE]) for at in range(0, len(self.game), PAGE)]
        for first in range(0, len(sums), 60):
            some = sums[first:first + 60]
            await self.radio.write(b"P" + struct.pack(f"<H{len(some)}I", first, *some))
        for _ in range(300):
            have = await self.extra(b"M", 66)
            if have[0] == 1:
                return [page for page in range(len(sums)) if not have[2 + page // 8] >> page % 8 & 1]
            self.check(await self.ask())
            await asyncio.sleep(self.nap * 5)
        raise Lost("the Chromatic didn't compare the game")

    async def send_changes(self):
        before = None
        for _ in range(6):
            pages = await self.missing()
            stream = b""
            for page in pages:
                part = self.game[page * PAGE:(page + 1) * PAGE]
                packer = zlib.compressobj(9, zlib.DEFLATED, -15)
                packed = packer.compress(part) + packer.flush()
                packed = packed if len(packed) < PAGE else part
                stream += struct.pack("<HH", page, len(packed)) + packed
            if before is None:
                self.say(f"Sending {len(pages)} of {len(self.game) // PAGE} parts, {(len(stream) + 1023) // 1024} KB packed...")
            before = pages
            if not pages:
                return
            await self.pour([b"S" + struct.pack("<I", at) + stream[at:at + 239] for at in range(0, len(stream), 239)])
            if await self.settle():
                return
        raise Lost("nothing gets through")

    async def send_plain(self, status):
        for _ in range(6):
            game = self.game
            await self.pour([b"D" + struct.pack("<I", at) + game[at:at + 236] for at in range(status.got, len(game), 236)])
            if await self.settle():
                return
            status = await self.ask()
        raise Lost("nothing gets through")

    async def pour(self, messages):
        got = -1
        for number, message in enumerate(messages, 1):
            await self.radio.write(message, wait=False)
            self.progress("sent", 100 * number // len(messages))
            if number % 64 == 0:        # look now and then if it still moves on
                status = await self.ask()
                self.check(status)
                if status.got == got:
                    return
                got = status.got

    async def settle(self):
        """Waits until everything on its way is saved. True if nothing is missing."""
        last, same = -1, 0
        while same < 12:
            status = await self.ask()
            self.check(status)
            if status.got >= len(self.game):
                return True
            same = same + 1 if status.got == last else 0
            last = status.got
            await asyncio.sleep(self.nap)
        return False

    async def watch(self):
        """The console writes the cartridge by itself. This only looks."""
        last, same = None, 0
        while same < 400:
            status = await self.ask()
            if status.cart == 2:
                return
            if status.cart == 3:
                raise Stop("the game arrived but is not on the cartridge: " + why(CART_ERRORS, status.cart_error))
            if status.cart == 0 and same > 33:
                raise Stop("the Chromatic closed the result. Look at its screen")
            self.progress("written", status.percent)
            same = same + 1 if (status.cart, status.percent) == last else 0
            last = (status.cart, status.percent)
            await asyncio.sleep(self.nap * 10)
        raise Stop("the writing doesn't move on. Look at the Chromatic's screen")


def send(path, name):
    game = load_game(path)
    need("bleak")
    print(f'Sending {pathlib.Path(path).name} to "{name}". It replaces the game on the cartridge.')
    asyncio.run(Sender(Radio(name), game).run())


def show_log(name):
    need("bleak")

    async def get():
        radio = Radio(name)
        try:
            await radio.open()
            return struct.unpack("<21I", await Sender(radio, b"").extra(b"L", 84))
        finally:
            await radio.close()
    log = asyncio.run(get())
    if log[0] != 1:
        print("No cartridge write since it was switched on.")
        return
    results = ["not tried", "works", "not known by the game chip", "no clean answer", "too fast for the cartridge", "broke later"]
    print(f"cartridge chip {log[1]:08X}, {log[10]} parts written, {log[11]} erases")
    for turn in range(4):
        clocks, result = log[2] >> 8 * turn & 255, log[3] >> 8 * turn & 255
        print(f"link at {8388608 // clocks if clocks else 0}: {why(results, result)}")
    names = "link compare erase send verify total"
    print("milliseconds: " + ", ".join(f"{word} {value}" for word, value in zip(names.split(), log[15:21])))


# ---------------------------------------------------------------- the two chips

HOME = pathlib.Path(os.environ.get("CHROMATIC_BT_HOME", pathlib.Path.home() / "chromatic-bt"))
BACKUPS = HOME / "backups"
FIRMWARE = HERE / "firmware"
VERSION = "0.3.0"                           # what the console shows under SYSTEM > VERSION after installing

# The only original versions this was made for. Anything else is refused.
STOCK_FIRMWARE = "0.13.8"
STOCK_CHIP = (0xE2B2C, "ce4603bf1a419bb8c23863ad47fc782935c851f9ac9c9808c8f756beb5492783")
STOCK_LAYOUT = (0x1000, 0x9000, "99f0bbd227b1038349e1389210f0b8e71cba89ad445a061de74dfc79f51eac12")

FLASH, BLOCK = 0x400000, 0x10000            # both chips have 4 MB
APP, APP_SIZE = 0x10000, 0x100000           # the only part of the menu chip that is written
CHIP_SIZE = 15 * BLOCK                      # the part of the game chip's memory that its design may use


def sha(data):
    return hashlib.sha256(data).hexdigest()


def fill(data, size):
    return data + b"\xff" * (size - len(data))


def run(*command, limit=1800, env=None):
    try:
        done = subprocess.run([str(part) for part in command], capture_output=True, text=True, errors="replace", timeout=limit, env=env)
    except subprocess.TimeoutExpired:
        raise Stop(f"{command[0]} got stuck") from None
    return done.returncode, done.stdout + done.stderr


class MenuChip:
    """The ESP32: menu and Bluetooth. It is reached through the console's USB, which only works if the game chip does."""

    def __init__(self):
        from serial.tools import list_ports
        ports = [port.device for port in list_ports.comports() if (port.vid, port.pid) == (0x374E, 0x0101)]
        if len(ports) != 1:
            raise Stop(f"plug in exactly one Chromatic by USB and switch it on ({len(ports)} found)")
        self.port = ports[0]
        answer = self.esptool("read_mac", after="hard_reset").split("MAC:")
        if len(answer) < 2:
            raise Stop("the menu chip doesn't answer")
        self.mac = answer[-1].split()[0]        # tells one console from another

    def esptool(self, *what, after="no_reset"):
        code, text = run(sys.executable, "-m", "esptool", "--chip", "esp32", "-p", self.port, "-b", "115200", "--after", after, *what)
        if code:
            raise Stop("the menu chip doesn't answer: " + " ".join(text.split())[-200:])
        return text

    def read(self):
        data = b""
        with tempfile.TemporaryDirectory() as folder:
            file = pathlib.Path(folder) / "read.bin"
            for part in range(16):
                self.esptool("read_flash", hex(part * FLASH // 16), hex(FLASH // 16), file)
                data += file.read_bytes()
                print(f"\r  {(part + 1) * 100 // 16}%", end="", flush=True)
        print()
        self.restart()
        return data

    def write(self, data):
        """True if it reads back exactly the same."""
        with tempfile.TemporaryDirectory() as folder:
            file = pathlib.Path(folder) / "write.bin"
            file.write_bytes(fill(data, APP_SIZE))
            keep = ("--flash_mode", "keep", "--flash_freq", "keep", "--flash_size", "keep")
            try:
                self.esptool("write_flash", *keep, hex(APP), file)
                self.esptool("verify_flash", hex(APP), file)
                self.restart()
                return True
            except Stop as error:
                print("  ", error)
                return False

    def restart(self):
        self.esptool("read_mac", after="hard_reset")


class GameChip:
    """The FPGA: games, screen, sound, buttons, USB. It has its own programming chip, so it can be repaired even if it doesn't start."""

    def __init__(self):
        suite = HOME / "oss-cad-suite"
        paths = os.pathsep.join([str(suite / "bin"), str(suite / "lib"), os.environ.get("PATH", "")])
        self.env = dict(os.environ, PATH=paths)
        self.tool = shutil.which("openFPGALoader", path=paths)
        if not self.tool:
            raise Stop("first install openFPGALoader: https://trabucayre.github.io/openFPGALoader/guide/install.html")
        code, text = self.loader("--detect")
        if code or text.count("idcode") != 1 or "GW5A-25" not in text:
            raise Stop("the game chip doesn't answer. Plug in exactly one Chromatic and switch it on.\n"
                       "On Windows the device GWU2X may need the WinUSB driver: https://zadig.akeo.ie")

    def loader(self, *what):
        return run(self.tool, "--cable", "gwu2x", *what, env=self.env)

    def read(self, size=FLASH):
        with tempfile.TemporaryDirectory() as folder:
            file = pathlib.Path(folder) / "read.bin"
            code, text = self.loader("--dump-flash", "--external-flash", "--file-size", size, "-o", 0, file)
            if code or not file.exists() or file.stat().st_size != size:
                raise Stop("could not read the game chip: " + " ".join(text.split())[-200:])
            return file.read_bytes()

    def write(self, data):
        """True if it reads back exactly the same."""
        data = fill(data, -(-len(data) // BLOCK) * BLOCK)
        with tempfile.TemporaryDirectory() as folder:
            file = pathlib.Path(folder) / "write.bin"
            file.write_bytes(data)
            self.loader("--write-flash", "--external-flash", "--file-type", "bin", "--skip-reset", "-o", 0, file)
        try:
            return self.read(len(data)) == data
        except Stop as error:
            print("  ", error)
            return False

    def restart(self):
        self.loader("--reset")


def is_chip_file(data):
    start = data[:0x1000].find(b"\xa5\xc3")
    return start >= 0 and bytes.fromhex("0001281b") in data[start:start + 64] and 0x20000 <= len(data) <= CHIP_SIZE


def version(app):
    """The version written in a menu chip firmware."""
    start = app[:0x200].find(struct.pack("<I", 0xABCD5432))
    known = start >= 0 and app[start + 48:start + 54] == b"mcu_fw"
    return app[start + 16:start + 48].split(b"\0")[0].decode("ascii", "replace") if known else "unknown"


def why_not(menu, game):
    """Why a console with these original contents can't be used, or None."""
    if version(menu[APP:]) != STOCK_FIRMWARE:
        return f"its menu chip has version {version(menu[APP:])}, not {STOCK_FIRMWARE}"
    if sha(menu[STOCK_LAYOUT[0]:STOCK_LAYOUT[1]]) != STOCK_LAYOUT[2]:
        return "its menu chip is laid out differently"
    if sha(game[:STOCK_CHIP[0]]) != STOCK_CHIP[1] or game[STOCK_CHIP[0]:CHIP_SIZE].strip(b"\xff"):
        return "its game chip doesn't have the original version this was made for"
    return None


def come_back(mac, seconds=40):
    """Waits for the console after a restart."""
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        try:
            console = MenuChip()
            return console if console.mac == mac else None
        except Stop:
            time.sleep(2)
    return None


def load_backup(mac):
    folder = BACKUPS / mac.replace(":", "")
    if not (folder / "backup.json").exists():
        return None
    note = json.loads((folder / "backup.json").read_text())
    menu, game = (folder / "bluetooth-chip.bin").read_bytes(), (folder / "game-chip.bin").read_bytes()
    if len(menu) != FLASH or len(game) != FLASH or [sha(menu), sha(game), mac] != [note["bluetooth"], note["game"], note["mac"]]:
        raise Stop(f"the backup in {folder} is damaged. Nothing was changed")
    return menu, game


def make_backup(mac, chip):
    print("Backup first. Game chip, twice...")
    game = chip.read()
    same = chip.read() == game
    chip.restart()
    if not same or not is_chip_file(game[:CHIP_SIZE]):
        raise Stop("the copies of the game chip are not good. Try another cable. Nothing was changed")
    console = come_back(mac)
    if not console:
        raise Stop("the Chromatic didn't come back after reading. Switch it off and on, and try again. Nothing was changed")
    print("Menu chip, about 8 minutes...")
    menu = console.read()
    folder = BACKUPS / mac.replace(":", "")
    folder.mkdir(parents=True, exist_ok=True)
    (folder / "bluetooth-chip.bin").write_bytes(menu)
    (folder / "game-chip.bin").write_bytes(game)
    note = {"mac": mac, "bluetooth": sha(menu), "game": sha(game), "made": time.strftime("%Y-%m-%d %H:%M")}
    (folder / "backup.json").write_text(json.dumps(note, indent=2))
    print(f"Backup saved in {folder}. Keep it, it belongs to this one console.")
    return load_backup(mac)


def new_versions():
    """The two files to install. The package has them; a game chip file built here goes first."""
    built = HOME / "game-chip.bin"
    places = [FIRMWARE / "menu-chip.bin", built if built.exists() else FIRMWARE / "game-chip.bin"]
    for place in places:
        if not place.exists():
            raise Stop(f"{place.name} is missing. Get the package from the Releases page" +
                       (", or run: chromatic.py build" if place.name == "game-chip.bin" else ""))
    menu, game = (place.read_bytes() for place in places)
    sums = (FIRMWARE / "sha256.txt").read_text().split()
    if sha(menu) not in sums or (places[1] != built and sha(game) not in sums):
        raise Stop("a firmware file is damaged. Download the package again")
    if version(menu) == "unknown" or len(menu) > APP_SIZE or not is_chip_file(game):
        raise Stop("these are not the right firmware files")
    return menu, game


def sure(question, word):
    print(question)
    if input(f"Type {word} to go on: ").strip() != word:
        raise Stop("nothing was changed")


def tools():
    need("esptool", '"esptool<5"')
    need("serial", "pyserial")


def install():
    menu_new, game_new = new_versions()
    tools()
    chip, console = GameChip(), MenuChip()
    mac = console.mac
    old = load_backup(mac) or make_backup(mac, chip)
    reason = why_not(*old)
    if reason:
        raise Stop(f"this Chromatic can't be used: {reason}. Nothing was changed")
    has = chip.read(CHIP_SIZE) == fill(game_new, CHIP_SIZE)
    chip.restart()
    sure(f"\nThis puts version {VERSION} on your Chromatic, in place of the firmware it has. It is unofficial and experimental, and you do it at your own risk.\n"
         "Games and saves are not touched. Keep it charged, switched on and plugged in until this says INSTALLED.", "INSTALL")
    console = come_back(mac)
    print("1 of 2: menu and Bluetooth...")
    if not console or not (console.write(menu_new) or console.write(menu_new)) or not come_back(mac):
        put_back(mac, chip, old)
        raise Stop("not installed. Your own versions are back")
    print("2 of 2: game chip" + (", already up to date" if has else ". Don't touch anything..."))
    if not has:
        good = chip.write(game_new) or chip.write(game_new)
        chip.restart()
        if not good or not come_back(mac):
            put_back(mac, chip, old)
            raise Stop("not installed. Your own versions are back")
    print("INSTALLED. On the Chromatic: SYSTEM > BLUETOOTH, press A, and pair it in this computer's Bluetooth settings.\n"
          f"SYSTEM > VERSION should now show {VERSION}.")


def put_back(mac, chip, old):
    """The game chip goes first: the console's USB needs it."""
    print("Putting your own versions back...")
    if not any(chip.write(old[1]) for _ in range(3)):
        raise Stop("the game chip's own version did NOT go back. Leave it switched on and plugged in, and run: chromatic.py restore")
    chip.restart()
    console = come_back(mac)
    if not console:
        raise Stop("the game chip is back, but the console doesn't answer. Switch it off and on, and run: chromatic.py restore")
    if not any(console.write(old[0][APP:APP + APP_SIZE]) for _ in range(3)):
        raise Stop("the menu chip's own version did NOT go back. Run: chromatic.py restore")


def restore():
    tools()
    chip = GameChip()
    try:
        mac = MenuChip().mac
    except Stop:                        # normal if the game chip doesn't start: the console's USB is gone too
        known = [json.loads(note.read_text())["mac"] for note in BACKUPS.glob("*/backup.json")]
        if len(known) != 1:
            raise Stop("the console doesn't say which one it is, and there is not exactly one backup on this computer") from None
        mac = known[0]
        print(f"The console's USB doesn't answer. I will use the only backup, of console {mac}.")
    old = load_backup(mac)
    if not old:
        raise Stop("there is no backup of this Chromatic on this computer")
    sure("This puts your own versions back on both chips.", "RESTORE")
    put_back(mac, chip, old)
    print("RESTORED. Your Chromatic is as it was before.")


# ---------------------------------------------------------------- building the game chip file

def build():
    """Needs Gowin EDA and a licence from Gowin. Only to change the game chip: the package has a ready-made file."""
    tool = os.environ.get("GOWIN_SH") or shutil.which("gw_sh") or next(iter(sorted(pathlib.Path("C:/Gowin").glob("Gowin_V*/IDE/bin/gw_sh.exe"), reverse=True)), None)
    if not tool:
        raise Stop("first install Gowin EDA with your licence: https://www.gowinsemi.com/en/support/license/\n"
                   "Then set GOWIN_SH to its gw_sh program")
    work = HOME / "build" / time.strftime("%Y%m%d-%H%M%S")
    shutil.copytree(HERE / "fpga", work)
    locked = json.loads((HERE / "fpga" / "locked_files.json").read_text())
    print(f"Getting {len(locked['sha256'])} locked Gowin files from ModRetro's GitHub...")
    for name, right in locked["sha256"].items():
        with urllib.request.urlopen(locked["from"] + name, timeout=60) as answer:
            data = answer.read()
        if sha(data) != right:
            raise Stop(f"{name} on ModRetro's GitHub is not the expected file")
        (work / name).parent.mkdir(parents=True, exist_ok=True)
        (work / name).write_bytes(data)
    options = work / "esp32t" / "build_options.tcl"         # not every version of Gowin EDA knows this one
    options.write_bytes(b"".join(line for line in options.read_bytes().splitlines(True) if b"gen_text_timing_rpt" not in line))
    print("Building, 10 minutes or more...")
    with open(work / "build.log", "wb") as log:
        code = subprocess.run([str(tool), "build.tcl"], cwd=work / "esp32t", stdout=log, stderr=log, stdin=subprocess.DEVNULL).returncode
    out, report = work / "esp32t/impl/pnr/evt1_x2.bin", work / "esp32t/impl/pnr/evt1_x2_tr_content.html"
    if code or not out.exists() or not is_chip_file(out.read_bytes()):
        raise Stop(f"the build failed, see {work / 'build.log'}")
    text = re.sub(r"<[^>]+>", "|", report.read_text(errors="replace")) if report.exists() else ""
    late = re.findall(r"Numbers of (?:Setup|Hold) Violated Endpoints[|\s:]*(\d+)", text)
    if len(late) < 2 or any(int(number) for number in late):
        raise Stop(f"the timing of this build is not proven good, see {report}")
    shutil.copy(out, HOME / "game-chip.bin")
    print(f"BUILT: {HOME / 'game-chip.bin'}. chromatic.py install will use it.")


# ---------------------------------------------------------------- start

def menu(name):
    print("ModRetro Chromatic over Bluetooth\n\n  1  send a game\n  2  install the firmware (once, by USB)\n"
          "  3  put the old firmware back\n")
    choice = input("Your choice: ").strip()
    if choice == "1":
        print("On the Chromatic: SYSTEM > BLUETOOTH, press A, stay on that page.\n"
              "The first time, pair it in this computer's Bluetooth settings with the code on its screen.")
        send(input("Game file (you can drag it here): ").strip().strip("\"'"), name)
    elif choice == "2":
        install()
    elif choice == "3":
        restore()


def main(arguments=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter, usage=argparse.SUPPRESS)
    parser.add_argument("what", nargs="?", choices=["send", "install", "restore", "log", "build"])
    parser.add_argument("game", nargs="?")
    parser.add_argument("--name", default="Chromatic")
    wish = parser.parse_args(arguments)
    try:
        if wish.what == "send":
            if not wish.game:
                raise Stop("which game?  chromatic.py send GAME.gbc")
            send(wish.game, wish.name)
        elif wish.what == "log":
            show_log(wish.name)
        elif wish.what:
            {"install": install, "restore": restore, "build": build}[wish.what]()
        else:
            menu(wish.name)
    except (Stop, Lost, OSError, subprocess.CalledProcessError) as error:
        sys.exit(f"STOP: {error}")
    except (KeyboardInterrupt, EOFError):
        sys.exit("\nStopped.")


if __name__ == "__main__":
    main()
