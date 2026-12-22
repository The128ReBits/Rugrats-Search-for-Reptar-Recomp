"""The seven discs of the game, and the USA addresses of this project moved to each of them.

Everything here (hook tables, native code, mod tools) names places by their address in the USA game. The other
regions have the same program with its functions shifted, so a build for one of them is the same source with every
address moved by regions.txt. That file holds only numbers: disc hashes and address ranges (region_map.py makes it).
"""
import bisect
import os
import re

HERE = os.path.dirname(os.path.abspath(__file__))
BASE, STACK = 0x80010000, 0x801F0000  # the stack and the end of memory are the same everywhere
GP = 0x800C3E80                     # the USA game's gp: its small variables are written as gp + offset


class Region:
    def __init__(self, boot):
        self.boot = boot            # boot program on the disc, e.g. SLES_020.49
        self.name = self.language = self.sha1 = self.crc32 = ""
        self.size = 0               # bytes of the disc image
        self.pal = self.lba = 0     # lba: added by the game to every place in its file table
        self.glyphs = 91            # letters per font
        self.ranges = []            # (first, end, shift)
        self.starts = []

    @property
    def serial(self):
        return self.boot.replace("_", "-").replace(".", "")

    @property
    def usa(self):
        return not self.ranges

    def move(self, a):
        """a USA address -> this region's; KeyError where the region has nothing that matches"""
        if self.usa or not BASE <= a < STACK:
            return a
        i = bisect.bisect_right(self.starts, a) - 1
        if i < 0 or a >= self.ranges[i][1]:
            raise KeyError(f"{a:08x} has no known place in {self.boot} (see tools/regions.py)")
        return a + self.ranges[i][2]

    def move_gp(self, off):
        return self.move(GP + off) - self.move(GP)

    def defines(self):
        """compiler flags for the runtime (region.h)"""
        if self.usa:
            return []
        return ["-DREGION_PAL=%d" % self.pal, "-DREGION_LBA=%d" % self.lba, "-DREGION_GLYPHS=%d" % self.glyphs,
                '-DREGION_BOOT="%s"' % self.boot, "-DREGION_LANG=GAME_" + self.language.upper()]


def load():
    out, cur = [], None
    for n, line in enumerate(open(os.path.join(HERE, "regions.txt"), encoding="ascii"), 1):
        line = line.split("#")[0].strip()
        if not line:
            continue
        if line[0] == "[":
            cur = Region(line[1:-1])
            out.append(cur)
            continue
        key, val = (x.strip() for x in line.split("=", 1))
        if key == "map":
            for item in val.split():
                m = re.fullmatch(r"([0-9a-f]+)\+([0-9a-f]+):(-?\d+)", item)
                if not m:
                    raise ValueError(f"regions.txt:{n}: {item}")
                a = BASE + int(m[1], 16)
                cur.ranges.append((a, a + int(m[2], 16), int(m[3])))
        elif key in ("pal", "lba", "glyphs", "size"):
            setattr(cur, key, int(val))
        elif key in ("name", "language", "sha1", "crc32"):
            setattr(cur, key, val)
        else:
            raise ValueError(f"regions.txt:{n}: unknown key {key}")
    for r in out:
        r.ranges.sort()
        r.starts = [x[0] for x in r.ranges]
        # the last range goes on to the stack: behind the game's variables nothing moves on its own
        if r.ranges:
            r.ranges[-1] = (r.ranges[-1][0], STACK, r.ranges[-1][2])
    return out


REGIONS = load()
USA = REGIONS[0]


def by_sha1(h):
    return next((r for r in REGIONS if r.sha1 == h), None)


def by_boot(name):
    return next((r for r in REGIONS if r.boot == name.strip("/")), None)


def supported():
    return ", ".join(f"{r.name} ({r.serial})" for r in REGIONS)


_TOKEN = re.compile(r'"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])*\'|/\*.*?\*/|//[^\n]*|'
                    r"(?P<gp>\b0x800C3E80u?|\bgp\b|\bGP\b|\bcpu\.r\[28\])(?P<plus>\s*\+\s*)(?P<off>0x[0-9A-Fa-f]+|\d+)(?P<u>u?)\b|"
                    r"\b0x(?P<hex>80[012][0-9A-Fa-f]{5})(?P<hu>u?)\b|"
                    r"(?<=_)(?P<name>80[012][0-9a-f]{5})(?![0-9A-Za-z])", re.S)


def move_c(text, region, where=""):
    """C source with every USA address (numbers, f_<address> names and gp offsets) moved; comments and strings stay"""
    if region.usa:
        return text
    bad = []

    def sub(m):
        try:
            if m["hex"]:
                return "0x%08X%s" % (region.move(int(m["hex"], 16)), m["hu"])
            if m["name"]:
                return "%08x" % region.move(int(m["name"], 16))
            if m["gp"]:
                g = m["gp"]
                if g.startswith("0x"):
                    g = "0x%08Xu" % region.move(GP)
                off = region.move_gp(int(m["off"], 0))
                return f"({g} + {off}{m['u']})" if off < 0 else f"{g}{m['plus']}{off}{m['u']}"
        except KeyError as e:
            bad.append(f"{where}:{text.count(chr(10), 0, m.start()) + 1}: {e.args[0]}")
        return m[0]

    out = _TOKEN.sub(sub, text)
    if bad:
        raise SystemExit("\n".join(bad))
    return out
