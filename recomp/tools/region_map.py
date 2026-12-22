"""Make regions.txt's address tables: where each address of the USA game is in another region's boot program.

usage: python -I region_map.py <usa extract dir> <other extract dir> [...]     (extract.py's output folders)
Prints one [region] section for each. Only needed to add a disc or to redo the tables: a build reads regions.txt.

The regional versions are the same program built again: some functions grew or shrank, everything behind them moved.
Code is matched run by run with the addresses in it ignored. Data is matched through the code: when two matched
instructions name an address, those two addresses are the same thing. Runs with one shift are written as one entry;
places with no counterpart are holes, and asking for an address in a hole stops the build (regions.py).
"""
import collections
import json
import os
import struct
import sys

BASE = 0x80010000
RAM_END = 0x80200000


def load(d):
    info = json.load(open(os.path.join(d, "disc.json")))
    exe = open(os.path.join(d, "game.exe.bin"), "rb").read()[0x800:]
    return info, list(struct.unpack("<%dI" % (len(exe) // 4), exe[:len(exe) // 4 * 4]))


def code_end(w):
    """word index after the last jr ra"""
    return max(i for i, x in enumerate(w) if x == 0x03E00008) + 2


def shape(w):
    """a word without the address in it"""
    op = w >> 26
    if BASE <= w < RAM_END:
        return -1
    if op in (2, 3):
        return op << 26
    if op in (8, 9, 13, 15) or op >= 32:
        return w & 0xFFFF0000
    return w


def align(a, b):
    """[(i, j, n)]: a[i:i+n] matches b[j:j+n]"""
    i = j = 0
    seg = []
    na, nb = len(a), len(b)

    def good(i, j, k=8):
        return a[i:i + k] == b[j:j + k] and (len(set(a[i:i + k])) >= 4 or a[i:i + 24] == b[j:j + 24])

    def resync(i, j):
        for t in range(1, 6000):
            for di in range(t + 1):
                p, q = i + di, j + t - di
                if p + 8 <= na and q + 8 <= nb and a[p] == b[q] and a[p + 1] == b[q + 1] and good(p, q):
                    return p, q
        return None

    while i < na and j < nb:
        s = i
        while i < na and j < nb and a[i] == b[j]:
            i, j = i + 1, j + 1
        if i > s:
            seg.append((s, j - (i - s), i - s))
        f = resync(i, j) if i < na and j < nb else None
        if not f:
            break
        # as many words on both sides with the same instructions: only a number changed
        if f[0] - i == f[1] - j and all(x >> 16 == y >> 16 for x, y in zip(a[i:f[0]], b[j:f[1]])):
            seg.append((i, j, f[0] - i))
        i, j = f
    return seg


def refs(w, end):
    """word index -> the address its lui/addiu, lui/ori or lui/load pair names"""
    r, hi = {}, [None] * 32
    for i in range(end):
        x = w[i]
        op, rs, rt, im = x >> 26, x >> 21 & 31, x >> 16 & 31, x & 0xFFFF
        s = (im ^ 0x8000) - 0x8000
        if op == 15:
            hi[rt] = im << 16
        elif op in (8, 9, 13):
            if hi[rs]:
                r[i] = (hi[rs] + (im if op == 13 else s)) & 0xFFFFFFFF
            hi[rt] = None
        elif op >= 32:
            if hi[rs]:
                r[i] = (hi[rs] + s) & 0xFFFFFFFF
            if op < 40:
                hi[rt] = None
        elif op == 0:
            rd = x >> 11 & 31
            hi[rd] = (hi[rs] or hi[rt]) if x & 63 == 33 and rd else None
        if i and w[i - 1] == 0x03E00008:
            hi = [None] * 32
    return r


def gp_of(w):
    for i in range(len(w) - 4):
        if w[i] >> 16 == 0x3C1C:
            for x in w[i + 1:i + 4]:
                if x >> 16 == 0x279C:
                    return (((w[i] & 0xFFFF) << 16) + ((x & 0xFFFF) ^ 0x8000) - 0x8000) & 0xFFFFFFFF
    raise SystemExit("no gp setup found")


def pairs(u, t):
    """[(first address, last address + 1, shift)], sorted"""
    ue, te = code_end(u), code_end(t)
    seg = align([shape(x) for x in u], [shape(x) for x in t])
    ru, rt = refs(u, ue), refs(t, te)
    g0, g1 = gp_of(u), gp_of(t)
    votes = collections.defaultdict(collections.Counter)
    for i, j, n in seg:
        for q in range(n):
            x, y = u[i + q], t[j + q]
            if i + q < ue:
                if i + q in ru and j + q in rt:
                    votes[ru[i + q]][rt[j + q]] += 1
                op = x >> 26
                if op in (2, 3) and y >> 26 == op:
                    votes[BASE & 0xF0000000 | (x & 0x3FFFFFF) << 2][BASE & 0xF0000000 | (y & 0x3FFFFFF) << 2] += 1
                if (op >= 32 or op == 9) and x >> 21 & 31 == 28 and y >> 21 & 31 == 28:
                    votes[g0 + ((x & 0xFFFF) ^ 0x8000) - 0x8000][g1 + ((y & 0xFFFF) ^ 0x8000) - 0x8000] += 1
            if BASE <= x < RAM_END and BASE <= y < RAM_END:
                votes[x][y] += 1
    end, at = BASE + 4 * ue, {}
    for i, j, n in seg:
        some = {u[i + q] for q in range(n) if u[i + q]}
        for q in range(n):
            if i + q < ue or (n >= 8 and len(some) >= 4 and u[i + q]):
                at[BASE + 4 * (i + q)] = 4 * (j - i)
    for a, c in votes.items():
        c = c.most_common(2)
        d = c[0][0] - a
        # a tie is no answer; a shift that far or none at all behind the code is a plain number, not an address
        if BASE <= a < RAM_END and not (len(c) > 1 and c[1][1] * 2 >= c[0][1]) and abs(d) < 0x4000:
            if a >= end and d > 0 and (a & 3 == 0 or a & ~3 not in at):
                at[a] = d
            elif a < end and a not in at and a & 3 == 0:
                at[a] = d
    runs = []
    for a in sorted(at):
        last = runs[-1] if runs else None
        near = last and (a <= last[1] or (a >= end and last[0] >= end))      # data: the gap between is the same thing
        if near and last[2] == at[a]:
            last[1] = (a | 3) + 1
        else:
            runs.append([a, (a | 3) + 1, at[a]])
    # behind the program's own variables everything has the last shift
    return [r for r in runs if not (r[0] >= end and r[0] == r[1] - 4 and r[0] >= BASE + 4 * len(u))], g1


def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    _, u = load(sys.argv[1])
    for d in sys.argv[2:]:
        info, t = load(d)
        runs, _ = pairs(u, t)
        print(f"[{info['exe'].strip('/')}]")
        print(f"sha1 = {info['disc_sha1']}")   # size and crc32 of the image: by hand
        items = [f"{a - BASE:x}+{b - a:x}:{s}" for a, b, s in runs]
        line = "map ="
        for x in items:
            if len(line) + len(x) > 116:
                print(line)
                line = "map ="
            line += " " + x
        print(line + "\n")


if __name__ == "__main__":
    main()
