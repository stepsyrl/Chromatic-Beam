"""chromatic-beam: Bluetooth game sending for the ModRetro Chromatic. Unofficial: not made, checked or supported by ModRetro.

  chromatic_bt.py              guided start: Gowin's software, your licence file, then how it works
  chromatic_bt.py build        build the game chip file on this PC with your own Gowin licence
  chromatic_bt.py check        look at the plugged in Chromatic; changes nothing
  chromatic_bt.py backup       copy both chips to this PC; changes nothing
  chromatic_bt.py install      backup, then put the new versions on
  chromatic_bt.py restore      put your own backup back
  chromatic_bt.py send GAME    send a .gb or .gbc file over Bluetooth
  chromatic_bt.py how          how it works

Everything is kept in the folder chromatic-bt in your user folder (CHROMATIC_BT_HOME changes that).
Your licence file is only read by Gowin's software on this PC. This tool never copies or sends it."""
import glob
import hashlib
import json
import os
import pathlib
import re
import shutil
import struct
import subprocess
import sys
import tarfile
import tempfile
import time
import urllib.error
import urllib.request
import zipfile

HERE = pathlib.Path(__file__).resolve().parent
ROOT = HERE.parent
HOME = pathlib.Path(os.environ.get("CHROMATIC_BT_HOME", pathlib.Path.home() / "chromatic-bt"))
BACKUPS = HOME / "backups"
CHIP_FILE = HOME / "game-chip.bin"
FIRMWARE = HERE / "bluetooth-firmware.bin"
FIRMWARE_SHA = HERE / "bluetooth-firmware.sha256"

GOWIN = {
    "name": "Gowin EDA V1.9.12.04", "size": 556457836,
    "url": "https://eda.gowinsemi.cn/Gowin_V1.9.12.04_x64_win.zip",
    "sha256": "9d079015f2fdbecdafc0090d8cd58eba3d959dfd0f874db22c94f3153612315b",
}
GOWIN_DIR = pathlib.Path(os.environ.get("GOWIN_ROOT", r"C:\Gowin"))
CAD = {
    "name": "OSS CAD Suite 2026-12-27 (for openFPGALoader)", "size": 566343302,
    "url": "https://github.com/YosysHQ/oss-cad-suite-build/releases/download/2026-12-27/oss-cad-suite-windows-x64-20261227.tgz",
    "sha256": "d20e66824d8a1a640cf54fc8fa19aa60994e2946f094ad198574625d772fb9e5",
}

# The only versions this was made for. Anything else is refused.
STOCK_CHIP = (0xE2B2C, "ce4603bf1a419bb8c23863ad47fc782935c851f9ac9c9808c8f756beb5492783")
STOCK_FIRMWARE = "0.13.8"
STOCK_BOOT, STOCK_TABLE = "3f5db2e1dc46", "b9118aa3840f"
FLASH, BLOCK, APP, APP_LEN = 0x400000, 0x10000, 0x10000, 0x100000
IDCODE = bytes.fromhex("0001281b")
USB_ID = (0x374E, 0x0101)


class Stop(Exception):
    pass


def sha(data):
    return hashlib.sha256(data).hexdigest()


def ask(text):
    try:
        return input(text).strip()
    except EOFError:
        raise Stop("no answer, nothing was done")


def yes(text):
    return ask(text + " [y/N] ").lower() in ("y", "yes")


# ---------------------------------------------------------------- downloads

def download(what, target):
    """Downloads once, carries on after a break, and keeps the file only if it is exactly the expected one."""
    if target.exists():
        return target
    target.parent.mkdir(parents=True, exist_ok=True)
    part = target.with_name(target.name + ".part")
    have = part.stat().st_size if part.exists() else 0
    if have < what["size"]:
        req = urllib.request.Request(what["url"], headers={"Range": f"bytes={have}-"} if have else {})
        with urllib.request.urlopen(req, timeout=60) as r:
            if have and r.status != 206:
                have = 0
            with open(part, "ab" if have else "wb") as f:
                shown = -1
                while chunk := r.read(1 << 20):
                    f.write(chunk)
                    have += len(chunk)
                    if have * 100 // what["size"] != shown:
                        shown = have * 100 // what["size"]
                        print(f"\r  {shown}% of {what['size'] >> 20} MB", end="", flush=True)
        print()
    h = hashlib.sha256()
    with open(part, "rb") as f:
        while chunk := f.read(1 << 20):
            h.update(chunk)
    if h.hexdigest() != what["sha256"]:
        part.unlink()
        raise Stop("the download is not the file this tool was tested with, so it was deleted. Try again")
    part.replace(target)
    return target


# ---------------------------------------------------------------- Gowin's software and licence

def find_gowin():
    found = os.environ.get("GOWIN_SH")
    if found and pathlib.Path(found).exists():
        return pathlib.Path(found)
    places = sorted(glob.glob(str(GOWIN_DIR / "Gowin_V*" / "IDE" / "bin" / "gw_sh.exe")))
    exact = [p for p in places if "V1.9.12.04" in p]
    return pathlib.Path((exact or places)[-1]) if places else None


def get_gowin():
    gw = find_gowin()
    if gw:
        print("Gowin's software is already here:", gw)
        return gw
    print(f"The game chip file is built with {GOWIN['name']}, Gowin's own free-to-download software.")
    if not yes(f"May I download it from Gowin ({GOWIN['size'] >> 20} MB, eda.gowinsemi.cn)?"):
        raise Stop("nothing was downloaded. You can also install it yourself and start this again")
    z = download(GOWIN, HOME / "downloads" / "gowin.zip")
    with zipfile.ZipFile(z) as f:
        exe = next(n for n in f.namelist() if n.lower().endswith(".exe"))
        f.extract(exe, z.parent)
    print("\nGowin's installer opens now. Read and accept its terms yourself, and keep the suggested folder.")
    os.startfile(z.parent / exe)
    while not (gw := find_gowin()):
        if ask("Press Enter when it has finished, or type stop: ").lower() == "stop":
            raise Stop("start this again when Gowin's software is installed")
        if not find_gowin():
            print(f"I can't find it in {GOWIN_DIR} yet.")
    return gw


def macs():
    try:
        out = subprocess.run(["getmac", "/fo", "csv", "/nh", "/v"], capture_output=True, text=True, errors="replace").stdout
    except OSError:
        return []
    return [(r[0], r[2]) for line in out.splitlines()
            if len(r := [x.strip('"') for x in line.split('","')]) >= 3 and re.fullmatch(r"([0-9A-F]{2}-){5}[0-9A-F]{2}", r[2])]


def licence_help():
    print("""
How to get a free licence file:

  1. Open  https://www.gowinsemi.com/en/support/license/
  2. Make a free account if it asks for one, and log in.
  3. Ask for a LOCAL licence for Gowin EDA (Standard), for this PC.
  4. It wants this PC's MAC address. Yours:""")
    for name, mac in macs() or [("type getmac in a command window to see it", "")]:
        print(f"       {mac}   {name}")
    print("""     Take the network card that is built in, not a VPN or a virtual one.
  5. The file, ending in .lic, comes by email. ModRetro says this takes a few minutes. Check the spam folder.
  6. Save it somewhere it can stay, for example C:\\Gowin\\gowin.lic

The licence is personal and lasts a year. Don't share the file and don't put it on GitHub.
""")


def looks_like_licence(p):
    try:
        t = p.read_bytes()[:200000].decode("latin-1")
    except OSError:
        return False
    return bool(re.search(r"^\s*(FEATURE|INCREMENT|SERVER|PACKAGE)\b", t, re.M)) or "gowin" in t.lower()


def licence_ini(gw):
    return gw.parent / "gwlicense.ini"


def current_licence(gw):
    try:
        m = re.search(r'^\s*lic\s*=\s*"?([^"\r\n]+)"?', licence_ini(gw).read_text(errors="replace"), re.M)
    except OSError:
        return None
    p = pathlib.Path(m.group(1)) if m else None
    return p if p and p.is_file() and looks_like_licence(p) else None


def get_licence(gw):
    now = current_licence(gw)
    if now:
        print("Gowin's software already has a licence file:", now)
        return now
    while True:
        a = ask("\nPath of your Gowin licence file (.lic). Leave empty if you don't have one: ").strip('"')
        if not a:
            licence_help()
            if ask("Press Enter when you have the file, or type later to stop here: ").lower() == "later":
                raise Stop("start this again when you have the licence file. Everything so far is kept")
            continue
        p = pathlib.Path(a).expanduser()
        if not p.is_file():
            print("There is no file at that place.")
        elif not looks_like_licence(p):
            print("That doesn't look like a Gowin licence file.")
        else:
            break
    ini = licence_ini(gw)
    try:
        if ini.exists():
            shutil.copy(ini, ini.with_name(f"gwlicense.before-{time.strftime('%Y%m%d-%H%M%S')}.ini"))
        ini.write_text('[license]\nlic="%s"\n' % p.resolve().as_posix())
    except OSError:
        raise Stop(f"Windows doesn't let me tell Gowin's software about it. Open Gowin's IDE once and choose the file there: {p}")
    print("Gowin's software will use it from where it is. It was not copied.")
    return p


# ---------------------------------------------------------------- building the game chip file

def build(gw=None):
    gw = gw or find_gowin()
    if not gw:
        raise Stop("Gowin's software isn't installed. Start this tool without anything behind it")
    if not current_licence(gw):
        raise Stop("Gowin's software has no licence file yet. Start this tool without anything behind it")
    locked = json.loads((HERE / "locked_files.json").read_text())
    work = HOME / "build" / time.strftime("%Y%m%d-%H%M%S")
    print("Copying the source...")
    shutil.copytree(ROOT / "fpga", work)
    print(f"Getting {len(locked['sha256'])} locked Gowin files from ModRetro's GitHub...")
    for name, want in locked["sha256"].items():
        with urllib.request.urlopen(locked["from"] + name, timeout=60) as r:
            data = r.read()
        if sha(data) != want:
            raise Stop("a file from ModRetro's GitHub is not the expected one: " + name)
        (work / name).parent.mkdir(parents=True, exist_ok=True)
        (work / name).write_bytes(data)
    project = work / "esp32t"
    options = project / "build_options.tcl"     # V1.9.12.04 doesn't know this one
    options.write_bytes(b"".join(x for x in options.read_bytes().splitlines(True) if b"gen_text_timing_rpt" not in x))
    print("Building. This can take 10 minutes or more...")
    log = project / "build.log"
    with open(log, "wb") as f:
        code = subprocess.run([str(gw), "build.tcl"], cwd=project, stdout=f, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL).returncode
    out = project / "impl/pnr/evt1_x2.bin"
    if code or not out.exists():
        tail = "\n  ".join(log.read_text(errors="replace").strip().splitlines()[-6:])
        raise Stop(f"the build failed. The last lines of {log}:\n  {tail}")
    data = out.read_bytes()
    if not is_chip_file(data):
        raise Stop("the result is not a file for the Chromatic's game chip")
    report = project / "impl/pnr/evt1_x2_tr_content.html"
    text = re.sub(r"<[^>]+>", "|", report.read_text(errors="replace")) if report.exists() else ""
    bad = [int(n) for n in re.findall(r"Numbers of (?:Setup|Hold) Violated Endpoints[|\s:]*(\d+)", text)]
    if len(bad) < 2 or any(bad):
        raise Stop(f"the timing of this build is not proven good, so it is not kept. See {report}")
    HOME.mkdir(parents=True, exist_ok=True)
    CHIP_FILE.write_bytes(data)
    print("BUILT:", CHIP_FILE)


# ---------------------------------------------------------------- the two chips

def is_chip_file(b):
    i = b[:0x1000].find(b"\xa5\xc3")
    return i >= 0 and IDCODE in b[i:i + 64] and 0x20000 <= len(b) <= 15 * BLOCK


def loader_cmd():
    if "CHROMATIC_BT_LOADER" in os.environ:
        return json.loads(os.environ["CHROMATIC_BT_LOADER"]), dict(os.environ)
    suite = HOME / "oss-cad-suite"
    exe = suite / "bin" / "openFPGALoader.exe"
    if not exe.exists():
        print(f"To reach the game chip I need {CAD['name']}.")
        if not yes(f"May I download it from GitHub ({CAD['size'] >> 20} MB)?"):
            raise Stop("nothing was downloaded")
        t = download(CAD, HOME / "downloads" / "oss-cad-suite.tgz")
        print("Unpacking...")
        with tarfile.open(t) as f:
            f.extractall(HOME, filter="data")
    return [str(exe)], dict(os.environ, PATH=os.pathsep.join([str(suite / "bin"), str(suite / "lib"), os.environ["PATH"]]))


def loader(*args, limit=900):
    cmd, env = loader_cmd()
    try:
        r = subprocess.run([*cmd, "--cable", "gwu2x", *map(str, args)], capture_output=True, text=True, errors="replace", env=env, timeout=limit)
    except subprocess.TimeoutExpired:
        raise Stop("the programming tool got stuck")
    return r.returncode, r.stdout + r.stderr


def chip_find():
    code, out = loader("--detect", limit=60)
    if code or "GW5A-25" not in out:
        raise Stop("I can't reach the game chip. Is the Chromatic switched ON and plugged in with a data cable?\n"
                   "If it is, Windows may miss the WinUSB driver for the device GWU2X. Zadig (https://zadig.akeo.ie) can install it.\n"
                   "Choose GWU2X there and nothing else.")
    if out.count("idcode") != 1:
        raise Stop("I see more than one game chip. Plug in only one Chromatic")


def chip_read(length=FLASH, offset=0):
    with tempfile.TemporaryDirectory() as t:
        f = pathlib.Path(t) / "dump.bin"
        code, out = loader("--dump-flash", "--external-flash", "--file-size", length, "-o", offset, f)
        if code or not f.exists() or f.stat().st_size != length:
            raise Stop("could not read the game chip: " + " ".join(out.split())[-300:])
        return f.read_bytes()


def chip_write(data):
    """From the start, whole blocks. True when it reads back exactly the same."""
    assert len(data) % BLOCK == 0 and len(data) <= FLASH
    with tempfile.TemporaryDirectory() as t:
        f = pathlib.Path(t) / "image.bin"
        f.write_bytes(data)
        code, out = loader("--write-flash", "--external-flash", "--file-type", "bin", "--skip-reset", "-o", 0, f)
    if code:
        print("   the programming tool said:", " ".join(out.split())[-200:])
    try:
        return chip_read(len(data)) == data
    except Stop as e:
        print("  ", e)
        return False


def chip_restart():
    loader("--reset", limit=60)


def port():
    if "CHROMATIC_BT_PORT" in os.environ:
        return os.environ["CHROMATIC_BT_PORT"]
    from serial.tools import list_ports
    p = [x.device for x in list_ports.comports() if (x.vid, x.pid) == USB_ID]
    if len(p) > 1:
        raise Stop("I see more than one Chromatic. Plug in only one")
    return p[0] if p else None


def esp(*args, after="no_reset", where=None):
    where = where or port()
    if not where:
        return 1, "no Chromatic found"
    cmd = json.loads(os.environ["CHROMATIC_BT_ESPTOOL"]) if "CHROMATIC_BT_ESPTOOL" in os.environ else [sys.executable, "-m", "esptool"]
    r = subprocess.run([*cmd, "--chip", "esp32", "-p", where, "-b", "115200", "--after", after, *map(str, args)], capture_output=True, text=True, errors="replace")
    return r.returncode, r.stdout + r.stderr


def console_id():
    """The Bluetooth chip's own number. It tells one Chromatic from another."""
    code, out = esp("read_mac", after="hard_reset")
    return next((x.split()[-1] for x in out.splitlines() if x.startswith("MAC:")), None)


def wait_console(want):
    end = time.time() + float(os.environ.get("CHROMATIC_BT_WAIT", 40))
    while time.time() < end:
        if (now := console_id()) is not None:
            return now == want
        time.sleep(2)
    return False


def esp_read(offset, length):
    with tempfile.TemporaryDirectory() as t:
        f = pathlib.Path(t) / "x.bin"
        for _ in range(3):
            code, out = esp("read_flash", hex(offset), hex(length), f)      # esptool compares each read with the chip's own checksum
            if code == 0 and f.exists() and f.stat().st_size == length:
                return f.read_bytes()
            time.sleep(1)
    raise Stop("could not read the Bluetooth chip: " + out[-300:])


def esp_same(offset, data):
    with tempfile.TemporaryDirectory() as t:
        f = pathlib.Path(t) / "x.bin"
        f.write_bytes(data)
        code, out = esp("verify_flash", hex(offset), f)
        if code and "digest mismatch" not in out:
            raise Stop("could not check the Bluetooth chip: " + out[-300:])
        return code == 0


def esp_write(offset, data):
    with tempfile.TemporaryDirectory() as t:
        f = pathlib.Path(t) / "x.bin"
        f.write_bytes(data)
        code, out = esp("write_flash", "--flash_mode", "keep", "--flash_freq", "keep", "--flash_size", "keep", "-z", hex(offset), f)
    if code:
        print("   esptool said:", out[-200:])
    return code == 0 and esp_same(offset, data)


def firmware_version(app):
    i = app[:0x200].find(struct.pack("<I", 0xABCD5432))
    return app[i + 16:i + 48].split(b"\0")[0].decode("ascii", "replace") if i >= 0 and app[i + 48:i + 54] == b"mcu_fw" else None


def why_not(esp_image, chip_image):
    """Why this console can't be used, or None. Works on complete copies of both chips."""
    end, want = STOCK_CHIP
    v = firmware_version(esp_image[APP:])
    if v != STOCK_FIRMWARE:
        return f"its Bluetooth chip has firmware {v or 'unknown'}, not {STOCK_FIRMWARE}"
    if sha(esp_image[0x1000:0x8000])[:12] != STOCK_BOOT or sha(esp_image[0x8000:0x9000])[:12] != STOCK_TABLE:
        return "its Bluetooth chip is laid out differently"
    if sha(chip_image[:end]) != want or chip_image[end:15 * BLOCK].strip(b"\xff"):
        return "its game chip doesn't have the original version this was made for"
    return None


def folder(mac):
    return BACKUPS / mac.replace(":", "")


def load_backup(mac):
    d = folder(mac)
    try:
        note = json.loads((d / "backup.json").read_text())
        e, c = (d / "bluetooth-chip.bin").read_bytes(), (d / "game-chip.bin").read_bytes()
    except (OSError, ValueError):
        return None
    if len(e) != FLASH or len(c) != FLASH or sha(e) != note["bluetooth"] or sha(c) != note["game"] or note["mac"] != mac:
        raise Stop(f"the backup in {d} is damaged. Nothing was changed")
    return e, c


def tools():
    if "CHROMATIC_BT_ESPTOOL" in os.environ:
        return
    try:
        import esptool  # noqa: F401
        import serial  # noqa: F401
    except ImportError:
        if not yes("To talk to the Chromatic I need esptool 4.14.0 and pyserial. May I install them with pip?"):
            raise Stop("nothing was installed")
        if subprocess.run([sys.executable, "-m", "pip", "install", "--user", "esptool==4.14.0", "pyserial"]).returncode:
            raise Stop("pip could not install them")


def connect():
    tools()
    chip_find()
    mac = console_id()
    if not mac:
        raise Stop("the Chromatic's USB doesn't answer. Switch it off and on, and close other programs that use it")
    return mac


def backup(mac=None):
    mac = mac or connect()
    old = load_backup(mac)
    if old:
        print("There is already a good backup of this Chromatic. It stays as it is.")
        return old
    print("Copying the game chip, twice...")
    try:
        c = chip_read()
        same = chip_read() == c
    finally:
        chip_restart()
    if not same or not is_chip_file(c[:15 * BLOCK]):
        raise Stop("the copies of the game chip are not good. Nothing was kept, try another cable")
    if not wait_console(mac):
        raise Stop("the Chromatic didn't come back after reading. Switch it off and on, then try again")
    print("Copying the Bluetooth chip. This takes about 8 minutes...")
    e = b""
    for i in range(16):
        e += esp_read(i * 0x40000, 0x40000)
        print(f"\r  {(i + 1) * 100 // 16}%", end="", flush=True)
    print()
    esp("read_mac", after="hard_reset")
    d = folder(mac)
    d.mkdir(parents=True, exist_ok=True)
    (d / "bluetooth-chip.bin").write_bytes(e)
    (d / "game-chip.bin").write_bytes(c)
    (d / "backup.json").write_text(json.dumps({"mac": mac, "bluetooth": sha(e), "game": sha(c), "made": time.strftime("%Y-%m-%d %H:%M")}, indent=2))
    good = load_backup(mac)
    print("BACKUP DONE:", d, "\nKeep it, and don't share it: it belongs to this one console.")
    return good


def check():
    mac = connect()
    print("Found a Chromatic.")
    app = esp_read(APP, 0x1000)
    boot, table = esp_read(0x1000, 0x7000), esp_read(0x8000, 0x1000)
    esp("read_mac", after="hard_reset")
    v = firmware_version(app)
    print("Bluetooth chip firmware:", v or "unknown")
    try:
        c = chip_read(15 * BLOCK)
    finally:
        chip_restart()
    end, want = STOCK_CHIP
    stock = sha(c[:end]) == want
    print("Game chip:", "the original version this was made for" if stock else "NOT the original version this was made for")
    print("Backup on this PC:", "yes" if load_backup(mac) else "no")
    fits = stock and v == STOCK_FIRMWARE and sha(boot)[:12] == STOCK_BOOT and sha(table)[:12] == STOCK_TABLE
    print("Can be installed on:", "yes" if fits else "NO")


def firmware():
    if not FIRMWARE.exists() or not FIRMWARE_SHA.exists():
        raise Stop("bluetooth-firmware.bin isn't here. It comes with the release; the source folder doesn't have it")
    b = FIRMWARE.read_bytes()
    if sha(b) != FIRMWARE_SHA.read_text().split()[0] or not 0x40000 < len(b) <= APP_LEN or firmware_version(b) is None:
        raise Stop("bluetooth-firmware.bin is damaged")
    return b


def install():
    if not CHIP_FILE.exists():
        raise Stop("there is no game chip file yet. Start this tool without anything behind it")
    new_app, new_chip = firmware(), CHIP_FILE.read_bytes()
    if not is_chip_file(new_chip):
        raise Stop("the game chip file is damaged. Build it again")
    mac = connect()
    old_esp, old_chip = backup(mac)
    reason = why_not(old_esp, old_chip)
    if reason:
        raise Stop(f"this Chromatic can't be used: {reason}. Nothing was changed")
    print("""
  This replaces the firmware of BOTH chips in this Chromatic.
  It is unofficial and experimental. It has run on very few consoles. If something goes wrong the console may not start
  until it is repaired over USB, and it may affect your warranty. You do this at your own risk.
  Keep it switched on, charged and plugged in until this says INSTALLED.
""")
    if ask("Type INSTALL to go on: ") != "INSTALL":
        raise Stop("nothing was changed")

    print("1 of 2: the Bluetooth chip...")
    image = new_app + b"\xff" * (APP_LEN - len(new_app))
    if not (esp_write(APP, image) or esp_write(APP, image)):
        print("It could not be written correctly. Putting your own version back...")
        if not esp_write(APP, old_esp[APP:APP + APP_LEN]):
            raise Stop("your own version did NOT go back. Leave it plugged in and run: chromatic_bt.py restore")
        esp("read_mac", after="hard_reset")
        raise Stop("not installed; your own version is back")
    esp("read_mac", after="hard_reset")
    if not wait_console(mac):
        raise Stop("the Chromatic doesn't answer any more. Run: chromatic_bt.py restore")

    print("2 of 2: the game chip. Don't touch anything...")
    size = -(-len(new_chip) // BLOCK) * BLOCK
    image = new_chip + b"\xff" * (size - len(new_chip))
    ok = chip_write(image) or chip_write(image)
    if ok:
        chip_restart()
        ok = wait_console(mac)
    if not ok:
        print("That didn't work. Putting your own versions back...")
        put_back(mac, old_esp, old_chip)
        raise Stop("not installed; your own versions are back")
    print("INSTALLED, and both chips were read back.\nSwitch the Chromatic off and on, then look for SYSTEM > BLUETOOTH in its menu.")


def put_back(mac, old_esp, old_chip):
    # The game chip first: the console's USB goes through it
    for _ in range(3):
        if chip_write(old_chip):
            break
        print("   not right yet, once more")
    else:
        raise Stop("the game chip's own version did NOT go back. Leave it plugged in and switched on, and run restore again")
    chip_restart()
    if not wait_console(mac):
        raise Stop("the game chip is back, but the console doesn't answer. Switch it off and on, and run restore again")
    if not (esp_write(APP, old_esp[APP:APP + APP_LEN]) or esp_write(APP, old_esp[APP:APP + APP_LEN])):
        raise Stop("the Bluetooth chip's own version did NOT go back. Run restore again")
    esp("read_mac", after="hard_reset")


def restore():
    tools()
    chip_find()
    mac = console_id()
    if not mac:
        # With a broken game chip the console's USB is gone, so it can't say which one it is
        known = [d for d in BACKUPS.glob("*") if (d / "backup.json").exists()]
        if len(known) != 1:
            raise Stop("the console doesn't say which one it is, and there is not exactly one backup on this PC")
        mac = json.loads((known[0] / "backup.json").read_text())["mac"]
        print("The console's USB doesn't answer. There is one backup on this PC:", mac)
        if not yes("Is this the same Chromatic?"):
            raise Stop("nothing was changed")
    old = load_backup(mac)
    if not old:
        raise Stop("there is no backup of this Chromatic on this PC")
    if ask("Type RESTORE to put your own versions back: ") != "RESTORE":
        raise Stop("nothing was changed")
    put_back(mac, *old)
    print("RESTORED: your own versions are back on both chips.")


# ---------------------------------------------------------------- using it

def send(game):
    p = pathlib.Path(game)
    if not p.is_file():
        raise Stop("there is no file at that place")
    print("On the Chromatic: SYSTEM > BLUETOOTH, press A so it says ON, and stay on that page.")
    if not yes("This replaces the game on the cartridge. Go on?"):
        raise Stop("nothing was sent")
    code = subprocess.run(["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", str(ROOT / "pc" / "send_bluetooth.ps1"), "send", str(p.resolve())]).returncode
    if code:
        raise Stop("the game was not sent completely")


def how():
    print("""
HOW IT WORKS

  1. build     Makes the game chip file on this PC, with your own licence.
  2. install   Copies both chips of your Chromatic to this PC first. Then it puts the new versions on.
               Only consoles with the exact original versions are accepted.
  3. Pair      Chromatic: SYSTEM > BLUETOOTH, press A. Windows: add "Chromatic" in the Bluetooth settings and
               type the 6-digit code from the console. Only once.
  4. send      Sends a .gb or .gbc file. Only the parts that changed are sent, the whole game is checked, and then
               the Chromatic writes its cartridge by itself. It replaces the game that is on it.
  5. restore   Puts your own versions back whenever you want.

  Only send games you made or have the right to use.
""")


def start():
    print("CHROMATIC BEAM - unofficial, experimental, at your own risk\n")
    gw = get_gowin()
    get_licence(gw)
    how()
    if CHIP_FILE.exists():
        print("The game chip file is already built:", CHIP_FILE)
    elif yes("Build the game chip file now?"):
        build(gw)
    print("\nNext, with your Chromatic plugged in, in a terminal in this folder:  .\\chromatic-bt check   and then   .\\chromatic-bt install")


def main(args):
    jobs = {"build": build, "check": check, "backup": backup, "install": install, "restore": restore, "how": how}
    if not args:
        start()
    elif args[0] == "send" and len(args) == 2:
        send(args[1])
    elif args[0] in jobs and len(args) == 1:
        jobs[args[0]]()
    else:
        sys.exit(__doc__)


if __name__ == "__main__":
    try:
        main(sys.argv[1:])
    except Stop as e:
        sys.exit("STOP: %s" % e)
    except KeyboardInterrupt:
        sys.exit("\nStopped.")
    except urllib.error.URLError as e:
        sys.exit("STOP: the download failed (%s). Start again to carry on" % e.reason)
