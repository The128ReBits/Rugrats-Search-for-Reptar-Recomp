"""Start the TempleOS version in VMware Workstation: makes the virtual machine, starts it, waits for TempleOS's prompts by
reading the text on its screen, and types the commands that load the game.

usage: python -I tos_play.py <folder>            the folder tos_build.py wrote rugrats.iso to
       python -I tos_play.py <folder> --check    only say whether everything needed is there
       python -I tos_play.py <folder> --saves    what is on the save disk
       python -I tos_play.py <folder> --export FILE   copy the memory card out as a .mcd (virtual machine off)
testing: --nogui (no VMware window), --shot FILE (the text screen at the end), --run "HOLYC;" (instead of Rugrats;)

In the folder: rugrats.iso (the game: never share it), TempleOS.ISO (downloaded once from templeos.org, checked),
saves.vmdk + saves-flat.vmdk (the memory card: the player's progress, made once and never overwritten), TempleOS.vmx.
The screen and keyboard go through the virtual machine's own VNC server, on 127.0.0.1 only."""
import argparse
import hashlib
import os
import select
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import time
import urllib.request

ISO_URL = "https://templeos.org/Downloads/TempleOS.ISO"
ISO_SHA256 = "5d0fc944e5d89c155c0fc17c148646715bc1db6fa5750c0b913772cfec19ba26"   # V5.03, 2017
VMWARE_URL = "https://www.vmware.com/products/desktop-hypervisor/workstation-and-fusion"
NO_WINDOW = 0x08000000


class TosError(Exception):
    pass


# ---- VMware ------------------------------------------------------------------------------------------------------
def find_vmrun():
    dirs = []
    if os.name == "nt":
        import winreg
        for key in (r"SOFTWARE\WOW6432Node\VMware, Inc.\VMware Workstation", r"SOFTWARE\VMware, Inc.\VMware Workstation"):
            try:
                with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, key) as k:
                    dirs.append(winreg.QueryValueEx(k, "InstallPath")[0])
            except OSError:
                pass
        for v in ("ProgramFiles(x86)", "ProgramFiles"):
            if os.environ.get(v):
                dirs.append(os.path.join(os.environ[v], "VMware", "VMware Workstation"))
    for d in dirs:
        if os.path.isfile(os.path.join(d, "vmrun.exe")):
            return os.path.join(d, "vmrun.exe")
    return shutil.which("vmrun") or ""


def vmrun(exe, *a, timeout=90):
    # the answer goes through a file: a pipe would stay open as long as the VMware window vmrun starts
    with tempfile.TemporaryFile() as f:
        try:
            r = subprocess.run([exe, "-T", "ws", *a], stdout=f, stderr=f, timeout=timeout, stdin=subprocess.DEVNULL,
                               creationflags=NO_WINDOW if os.name == "nt" else 0)
        except subprocess.TimeoutExpired:
            raise TosError("VMware did not answer. Open VMware Workstation once by hand (it may be asking something), then try again.")
        f.seek(0)
        return r.returncode, f.read().decode("utf-8", errors="replace").strip()


def running(exe, vmx):
    want = os.path.normcase(os.path.realpath(vmx))
    return any(os.path.normcase(os.path.realpath(x.strip())) == want for x in vmrun(exe, "list")[1].splitlines()[1:] if x.strip())


def vmx_get(vmx, key):
    try:
        for line in open(vmx, encoding="utf-8", errors="replace"):
            k, _, v = line.partition("=")
            if k.strip().lower() == key.lower():
                return v.strip().strip('"')
    except OSError:
        pass
    return ""


def suspended(folder):
    """-> the suspend file when VMware suspended the virtual machine (what closing its window usually does), else """""
    vmx = os.path.join(folder, "TempleOS.vmx")
    n = vmx_get(vmx, "checkpoint.vmState")
    p = os.path.join(folder, n) if n else ""
    return p if p and os.path.isfile(p) else ""


def state(folder, exe=None):
    """none (never set up), off, suspended or running"""
    vmx = os.path.join(folder, "TempleOS.vmx")
    if not os.path.isfile(vmx):
        return "none"
    exe = find_vmrun() if exe is None else exe
    if exe and running(exe, vmx):
        return "running"
    return "suspended" if suspended(folder) else "off"


def discard_suspend(folder):
    """forgets the suspended state (the game was rebuilt: the old one in its memory no longer matches the CD). The save
    disk is independent-persistent, so what the game saved stays."""
    vmx, vmss = os.path.join(folder, "TempleOS.vmx"), suspended(folder)
    for p in [vmss] + [os.path.join(folder, n) for n in os.listdir(folder) if n.lower().endswith(".vmem")]:
        if p and os.path.isfile(p):
            os.remove(p)
    lines = [x for x in open(vmx, encoding="utf-8", errors="replace") if x.split("=")[0].strip().lower() != "checkpoint.vmstate"]
    with open(vmx + ".part", "w", encoding="utf-8", newline="\n") as f:
        f.write("".join(lines))
    os.replace(vmx + ".part", vmx)


def show(folder):
    """brings the running virtual machine's window up (opens it in VMware Workstation)"""
    exe = find_vmrun()
    ws = os.path.join(os.path.dirname(exe), "vmware.exe") if exe else ""
    if not os.path.isfile(ws):
        raise TosError("TempleOS is already running: use its VMware window.")
    subprocess.Popen([ws, os.path.join(folder, "TempleOS.vmx")], creationflags=0x00000008 if os.name == "nt" else 0,   # DETACHED_PROCESS
                     stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, close_fds=True)


def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def write_vmx(path, port):
    """our settings replace the same keys, anything VMware added itself (UUIDs, slots) stays"""
    ours = {
        ".encoding": "UTF-8", "config.version": "8", "virtualHW.version": "18", "displayName": "Rugrats in TempleOS",
        "guestOS": "other-64", "firmware": "bios", "bios.bootOrder": "cdrom,hdd", "numvcpus": "2", "cpuid.coresPerSocket": "2",
        "memsize": "1024", "pciBridge0.present": "TRUE",
        "ide0:0.present": "TRUE", "ide0:0.deviceType": "cdrom-image", "ide0:0.fileName": "TempleOS.ISO", "ide0:0.startConnected": "TRUE",
        "ide0:1.present": "TRUE", "ide0:1.deviceType": "disk", "ide0:1.fileName": "saves.vmdk", "ide0:1.mode": "independent-persistent",
        "ide1:0.present": "TRUE", "ide1:0.deviceType": "cdrom-image", "ide1:0.fileName": "rugrats.iso", "ide1:0.startConnected": "TRUE",
        "floppy0.present": "FALSE", "ethernet0.present": "FALSE", "usb.present": "FALSE",
        "sound.present": "TRUE", "sound.virtualDev": "es1371", "sound.autoDetect": "TRUE", "sound.fileName": "-1",
        "sound.startConnected": "TRUE", "mks.enable3d": "FALSE", "svga.present": "TRUE",
        "RemoteDisplay.vnc.enabled": "TRUE", "RemoteDisplay.vnc.ip": "127.0.0.1", "RemoteDisplay.vnc.port": str(port),
        "msg.autoAnswer": "TRUE", "uuid.action": "create"}
    keep = []
    if os.path.exists(path):
        for line in open(path, encoding="utf-8", errors="replace"):
            k = line.split("=")[0].strip()
            if k and k.lower() not in {x.lower() for x in ours}:
                keep.append(line.rstrip("\n"))
    with open(path + ".part", "w", encoding="utf-8", newline="\n") as f:
        f.write("".join(f'{k} = "{v}"\n' for k, v in ours.items()) + "".join(x + "\n" for x in keep))
    os.replace(path + ".part", path)


# ---- the save disk: 16 MB, raw 512-byte sectors ------------------------------------------------------------------
# 0 a partition table (one partition of type 52h at 64: TempleOS mounts it as an unknown file system and leaves it
# alone), 64 the marker loader.HC looks for, 72 and 336 two copies of the memory card (libc_tos.c writes them in turn):
# one header sector (magic, generation, size, sum) + 256 sectors. 600 and 608: two copies of the F1 menu's settings
# (menu_tos.c, 8 sectors each).
SECTORS, MARK, SLOT, CARD = 32 * 16 * 63, b"RUGRATS TEMPLEOS SAVE DISK 1\0", (72, 336), 0x20000


def make_disk(folder):
    text, flat = os.path.join(folder, "saves.vmdk"), os.path.join(folder, "saves-flat.vmdk")
    if not os.path.exists(flat):
        d = bytearray(SECTORS * 512)
        d[0:2] = b"\xcd\x18"
        d[446:462] = struct.pack("<B3sB3sII", 0, b"\xfe\xff\xff", 0x52, b"\xfe\xff\xff", 64, SECTORS - 64)
        d[510:512] = b"\x55\xaa"
        d[64 * 512:64 * 512 + len(MARK)] = MARK
        with open(flat + ".part", "wb") as f:
            f.write(d)
        os.rename(flat + ".part", flat)   # never over an existing disk
    if not os.path.exists(text):
        with open(text, "x", newline="\n") as f:
            f.write('# Disk DescriptorFile\nversion=1\nCID=5e7a1998\nparentCID=ffffffff\ncreateType="monolithicFlat"\n\n'
                    f'RW {SECTORS} FLAT "saves-flat.vmdk" 0\n\nddb.adapterType = "ide"\nddb.geometry.cylinders = "32"\n'
                    'ddb.geometry.heads = "16"\nddb.geometry.sectors = "63"\nddb.virtualHWVersion = "18"\n')


def cards(folder):
    """-> [(generation, card bytes or None, state)] for the two copies"""
    try:
        d = open(os.path.join(folder, "saves-flat.vmdk"), "rb").read()
    except OSError as e:
        raise TosError(f"Can't read the save disk (is the virtual machine still on?): {e}")
    if not d[64 * 512:].startswith(MARK):
        raise TosError("saves-flat.vmdk is not a Rugrats save disk.")
    out = []
    for b in SLOT:
        m, gen, size, s = struct.unpack_from("<8sQQQ", d, b * 512)
        c = d[(b + 1) * 512:(b + 1) * 512 + CARD]
        if m != b"RUGCARD1" or size != CARD:
            out.append((0, None, "empty"))
            continue
        h = 0xcbf29ce484222325 ^ gen
        for x in struct.unpack("<%dQ" % (CARD // 8), c):
            h = (h ^ x) * 0x100000001b3 & (1 << 64) - 1
        out.append((gen, c, "ok") if h == s else (0, None, "damaged"))
    return out


# ---- TempleOS.ISO --------------------------------------------------------------------------------------------------
def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for b in iter(lambda: f.read(1 << 20), b""):
            h.update(b)
    return h.hexdigest()


def get_iso(folder, say):
    p = os.path.join(folder, "TempleOS.ISO")
    if os.path.exists(p):
        if sha256(p) == ISO_SHA256:
            return
        raise TosError(f"This is not the TempleOS version the game was made for (V5.03):\n{p}\n\nMove it away to have the right one "
                       "downloaded.")
    say("Downloading TempleOS (17 MB) from templeos.org...")
    try:
        req = urllib.request.Request(ISO_URL, headers={"User-Agent": "generic-client"})
        with urllib.request.urlopen(req, timeout=30) as r, open(p + ".part", "wb") as f:
            shutil.copyfileobj(r, f, 1 << 18)
    except OSError as e:
        raise TosError(f"Can't download TempleOS: {e}\n\nYou can also download it yourself from\n{ISO_URL}\nand put it here:\n{p}")
    got = sha256(p + ".part")
    if got != ISO_SHA256:
        raise TosError(f"The file from templeos.org is not the version the game was made for.\nSHA256 wanted {ISO_SHA256}\nSHA256 got    {got}\n"
                       f"It was kept as {p}.part and is not used.")
    os.replace(p + ".part", p)


# ---- the screen as text ------------------------------------------------------------------------------------------------
# TempleOS's 8x8 font (public domain, Kernel/FontStd.HC), characters 33-126, 16 hex digits each: lowest byte = top row,
# lowest bit = left pixel.
FONT = (
    "00180018183C3C180000000000363636006C6CFE6CFE6C6C00187ED07C16FC300060660C1830660600DC66B61C36361C"
    "00000000001818180030180C0C0C1830000C18303030180C0000187E3C7E1800000018187E1818000C18180000000000"
    "000000007E00000000181800000000000000060C18306000003C666E7E76663C007E181818181C18007E0C183060663C"
    "003C66603860663C0030307E363C3830003C6660603E067E003C66663E060C38000C0C0C1830607E003C66663C66663C"
    "001C30607C66663C00181800181800000C181800181800000030180C060C18300000007E007E0000000C18306030180C"
    "001800181830663C003C06765676663C006666667E66663C003E66663E66663E003C66060606663C001E36666666361E"
    "007E06063E06067E000606063E06067E003C66667606663C006666667E666666007E18181818187E001C36303030307C"
    "0066361E0E1E3666007E06060606060600C6C6D6D6FEEEC6006666767E6E6666003C66666666663C000606063E66663E"
    "006C36566666663C006666363E66663E003C66603C06663C001818181818187E003C66666666666600183C6666666666"
    "00C6EEFED6D6C6C60066663C183C6666001818183C666666007E060C1830607E003E06060606063E00006030180C0600"
    "007C60606060607C000000000000663CFFFF000000000000000000000030180C007C667C603C0000003E6666663E0606"
    "003C6606663C0000007C6666667C6060003C067E663C0000000C0C0C3E0C0C383C607C66667C000000666666663E0606"
    "003C1818181C00180E181818181C00180066361E36660606003C18181818181C00C6D6D6FE6C000000666666663E0000"
    "003C6666663C000006063E66663E0000E0607C66667C0000000606066E360000003E603C067C000000380C0C0C3E0C0C"
    "007C66666666000000183C6666660000006CFED6D6C6000000663C183C6600003C607C6666660000007E0C18307E0000"
    "003018180E1818300018181818181818000C18187018180C000000000062D68C")
GLYPH = {}
for _i in range(len(FONT) // 16):
    GLYPH.setdefault(int(FONT[_i * 16:_i * 16 + 16], 16), chr(33 + _i))


class Vnc:
    KEYS = {"\n": 0xff0d, "\b": 0xff08}
    SHIFTED = '~!@#$%^&*()_+{}|:"<>?'

    def __init__(self, port):
        self.s = socket.create_connection(("127.0.0.1", port), 3)
        self.s.settimeout(10)
        self.rd(12)
        self.s.sendall(b"RFB 003.008\n")
        n = self.rd(1)[0]
        if n == 0 or 1 not in self.rd(n):
            raise OSError("the virtual machine's screen needs a password")
        self.s.sendall(b"\1")
        if self.rd(4) != bytes(4):
            raise OSError("the virtual machine's screen refused the connection")
        self.s.sendall(b"\1")
        self.w, self.h = struct.unpack(">HH", self.rd(4))
        self.rd(16)
        self.rd(struct.unpack(">I", self.rd(4))[0])
        self.s.sendall(struct.pack(">BxxxBBBBHHHBBBxxx", 0, 32, 24, 0, 1, 255, 255, 255, 16, 8, 0))
        self.s.sendall(struct.pack(">BxHii", 2, 2, 0, -223))   # raw pixels, tell about size changes
        self.fb = bytearray(self.w * self.h * 4)

    def rd(self, n):
        b = bytearray()
        while len(b) < n:
            c = self.s.recv(n - len(b))
            if not c:
                raise OSError("the virtual machine closed its screen")
            b += c
        return bytes(b)

    def grab(self):
        """reads the whole screen into self.fb"""
        ask = lambda: self.s.sendall(struct.pack(">BBHHHH", 3, 0, 0, 0, self.w, self.h))
        ask()
        got, end = 0, time.monotonic() + 10
        while got < self.w * self.h and time.monotonic() < end:
            if not select.select([self.s], [], [], 1.5)[0]:
                break   # VMware says nothing while the screen changes its mode: keep what is there, ask again later
            m = self.rd(1)[0]
            if m == 0:
                self.rd(1)
                for _ in range(struct.unpack(">H", self.rd(2))[0]):
                    x, y, w, h, enc = struct.unpack(">HHHHi", self.rd(12))
                    if enc == -223:
                        self.w, self.h, got = w, h, 0
                        self.fb = bytearray(w * h * 4)
                        ask()
                        break
                    if enc != 0:
                        raise OSError("unknown picture encoding")
                    d = self.rd(w * h * 4)
                    if x + w > self.w or y + h > self.h:
                        continue
                    for r in range(h):
                        o = ((y + r) * self.w + x) * 4
                        self.fb[o:o + w * 4] = d[r * w * 4:(r + 1) * w * 4]
                    got += w * h
            elif m == 1:
                self.rd(3)
                self.rd(6 * struct.unpack(">H", self.rd(2))[0])
            elif m == 3:
                self.rd(3)
                self.rd(struct.unpack(">I", self.rd(4))[0])
            elif m != 2:
                raise OSError("unknown message from the virtual machine's screen")

    def text(self):
        """the screen as lines of 8x8 characters; ' ' where a cell is no character of TempleOS's font"""
        self.grab()
        if (self.w, self.h) != (640, 480):
            return []
        px = memoryview(self.fb).cast("I")
        out = []
        for cy in range(60):
            line = []
            for cx in range(80):
                rows = [px[(cy * 8 + y) * 640 + cx * 8:(cy * 8 + y) * 640 + cx * 8 + 8].tolist() for y in range(8)]
                first = rows[0][0]
                bits = 0
                for y in range(8):
                    for x in range(8):
                        if rows[y][x] != first:
                            bits |= 1 << (y * 8 + x)
                line.append(GLYPH.get(bits) or GLYPH.get(bits ^ (1 << 64) - 1) or " ")
            out.append("".join(line))
        return out

    def key(self, k, down):
        self.s.sendall(struct.pack(">BBxxI", 4, down, k))
        time.sleep(0.02)

    def type(self, text):
        for c in text:
            k = self.KEYS.get(c) or ord(c)
            shift = c in self.SHIFTED or c.isupper()
            if shift:
                self.key(0xffe1, 1)
            self.key(k, 1)
            self.key(k, 0)
            if shift:
                self.key(0xffe1, 0)

    def close(self):
        self.s.close()


PROMPT = "T:/Home>"


def left(lines):
    """the left window, where the commands go: its rows without the frame, without trailing blanks"""
    rows = [x[1:40].rstrip() for x in lines[2:59]]
    while rows and not rows[-1]:
        rows.pop()
    return rows


def at_prompt(lines):
    r = left(lines)
    return bool(r) and r[-1].strip() == PROMPT


def wait_for(v, what, cond, seconds):
    end = time.monotonic() + seconds
    lines = []
    while time.monotonic() < end:
        lines = v.text()
        if cond(lines):
            return lines
        time.sleep(0.25)
    seen = "\n".join(x for x in left(lines) if x.strip())[-900:]
    raise TosError(f"TempleOS did not get as far as expected (waiting for: {what}).\n\nOn its screen:\n{seen or '(no text)'}")


def command(v, line, seconds=30, done=None):
    """types one command at the prompt, checks that it arrived as typed, then presses Enter"""
    want = (PROMPT + line).replace(" ", "")
    for _ in range(3):
        v.type(line)
        end = time.monotonic() + 6
        while time.monotonic() < end:
            if "".join(left(v.text())).replace(" ", "").endswith(want):
                break
            time.sleep(0.2)
        else:
            v.type("\b" * (len(line) + 8))   # something else was typed in between: clear the line, try again
            time.sleep(0.5)
            continue
        v.type("\n")
        time.sleep(0.3)
        return wait_for(v, done or "the prompt after a command", lambda t: at_prompt(t) and (not done or done in "\n".join(left(t))), seconds)
    raise TosError("The commands did not reach TempleOS as typed. Leave the keyboard and mouse alone while it starts, then try again.")


def start(folder, say=print, gui=True, run="Rugrats;", shot=""):
    """Starts the virtual machine of this folder: the same one every time (TempleOS.vmx keeps what VMware added to it,
    the save disk is made once). Suspended = resumed where the player left it; off = TempleOS boots and the game is
    loaded; running = an error (the launcher shows its window instead)."""
    folder = os.path.abspath(folder)
    exe = find_vmrun()
    if not exe:
        raise TosError("VMware Workstation Pro is needed to run TempleOS, and it is not installed.\n\nIt is free; get it from\n" + VMWARE_URL)
    iso = os.path.join(folder, "rugrats.iso")
    if not os.path.isfile(iso):
        raise TosError("The TempleOS version has not been built yet.")
    vmx = os.path.join(folder, "TempleOS.vmx")
    now = state(folder, exe)
    if now == "running":
        raise TosError("TempleOS is already running: use its VMware window, or shut it down there first.")
    if now == "suspended" and os.path.getmtime(iso) > os.path.getmtime(suspended(folder)):
        say("The game was rebuilt since TempleOS was paused: starting it fresh (your saves are kept).")
        discard_suspend(folder)
        now = "off"
    get_iso(folder, say)
    make_disk(folder)
    if now == "suspended":   # a suspended machine is resumed as it was: its settings (and VNC port) stay as they are
        port = int(vmx_get(vmx, "RemoteDisplay.vnc.port") or 0)
        if not port:
            raise TosError(f"Can't read the screen port from {vmx}.")
        say("Resuming TempleOS where you left it...")
    else:
        port = free_port()
        write_vmx(vmx, port)
        say("Starting the virtual machine...")
    rc, msg = vmrun(exe, "start", vmx, "gui" if gui else "nogui")
    if rc:
        raise TosError("VMware could not start the virtual machine:\n" + msg)
    v = None
    end = time.monotonic() + 30
    while v is None:
        try:
            v = Vnc(port)
        except OSError as e:
            if time.monotonic() > end:
                raise TosError(f"Can't see the virtual machine's screen: {e}")
            time.sleep(0.5)
    try:
        if now == "suspended":
            resume(v, say, run)
        else:
            boot(v, say, run)
        say("The game is running. Click inside the VMware window to play; Ctrl+Alt gives the mouse back.")
        if shot:
            time.sleep(float(os.environ.get("TOS_SHOT_WAIT", "5")))
            t = v.text()
            open(shot, "w").write("\n".join(t))
            with open(shot + ".ppm", "wb") as f:
                f.write(b"P6 %d %d 255\n" % (v.w, v.h) + bytes(b for i in range(0, len(v.fb), 4) for b in (v.fb[i + 2], v.fb[i + 1], v.fb[i])))
    except OSError as e:
        raise TosError(f"Lost the connection to the virtual machine: {e}")
    finally:
        v.close()


INSTALL_Q, TOUR_Q = "Install onto hard drive (y or n)?", "Take Tour(y or n)?"
LOADED = ("(click to play)", "Loader ready")   # loader.HC prints these: the game can be started with Rugrats;


def ends(s):
    return lambda t: "".join(left(t)).replace(" ", "").endswith(s.replace(" ", ""))


def load(v, say, run):
    """at TempleOS's prompt: the game's CD as drive U, loader.HC from it, then the game"""
    say("Loading the game...")
    for line in ("AutoComplete(OFF);",
                 "CBlkDev *bd=BlkDevNextFreeSlot('U',BDT_ATAPI);",
                 "bd->unit=0;bd->base0=0x170;bd->base1=0x376;BlkDevAdd(bd,,FALSE,FALSE);"):
        command(v, line)
    command(v, "U8 *b=MAlloc(65536);BlkRead(Let2Drv('U'),b,0,64);ExePutS(b);", 60, "(click to play)")
    play(v, run)


def play(v, run):
    v.type(run + "\n")
    wait_for(v, "the game's picture", lambda t: bool(t) and PROMPT not in "\n".join(t), 60)


def boot(v, say, run):
    say("TempleOS is starting. Please don't type or click in its window yet.")
    wait_for(v, "the install question", ends(INSTALL_Q), 180)
    v.type("n")
    wait_for(v, "the tour question", ends(TOUR_Q), 60)
    v.type("n")
    wait_for(v, "the first prompt", at_prompt, 60)
    load(v, say, run)


def resume(v, say, run):
    """carries on from wherever it was paused: in the game, at the prompt, or still starting up"""
    time.sleep(1.5)   # the screen as it was paused, then as it is
    t = wait_for(v, "the screen after resuming", lambda t: bool(t), 30)
    s = "\n".join(left(t))
    if ends(INSTALL_Q)(t):
        v.type("n")
        wait_for(v, "the tour question", ends(TOUR_Q), 60)
    if ends(INSTALL_Q)(t) or ends(TOUR_Q)(t):
        v.type("n")
        wait_for(v, "the first prompt", at_prompt, 60)
        load(v, say, run)
    elif at_prompt(t):
        if any(x in s for x in LOADED):
            say("Starting the game again...")
            play(v, run)
        else:
            load(v, say, run)
    elif PROMPT in "\n".join(t):   # TempleOS busy with something else at its prompt: leave it to the player
        say("TempleOS is back as you left it.")
    # else: the game's picture, it carries on by itself


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("folder")
    ap.add_argument("--check", action="store_true")
    ap.add_argument("--saves", action="store_true")
    ap.add_argument("--export", metavar="FILE")
    ap.add_argument("--nogui", action="store_true")
    ap.add_argument("--run", default="Rugrats;")
    ap.add_argument("--shot", default="")
    a = ap.parse_args()
    try:
        if a.check:
            print("VMware:", find_vmrun() or "not installed")
            for n in ("rugrats.iso", "TempleOS.ISO", "saves-flat.vmdk"):
                print(n + ":", "there" if os.path.isfile(os.path.join(a.folder, n)) else "missing")
        elif a.saves or a.export:
            r = cards(a.folder)
            for i, (g, c, st) in enumerate(r):
                files = [c[k * 128 + 10:k * 128 + 30].split(b"\0")[0].decode("latin1").strip() for k in range(1, 16) if c[k * 128] == 0x51] if c else []
                print(f"copy {i + 1}: {st}" + (f", save {g}, files {files}" if c else ""))
            if a.export:
                c = max(r, key=lambda x: x[0])[1]
                if not c:
                    raise TosError("There is no memory card on the save disk yet.")
                with open(a.export, "xb") as f:
                    f.write(c)
                print("wrote", a.export)
        else:
            start(a.folder, lambda s: print(s, flush=True), not a.nogui, a.run, a.shot)
    except TosError as e:
        sys.exit(str(e))


if __name__ == "__main__":
    main()
