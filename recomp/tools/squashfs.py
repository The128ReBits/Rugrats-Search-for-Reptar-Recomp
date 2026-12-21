"""Write a SquashFS 4.0 image (zstd) from files in memory: the payload of the Linux AppImage (make_linux.py), so no
squashfs program is needed on Windows. Regular files, folders and symlinks, all owned by root, one fixed date.
Format: https://dr-emann.github.io/squashfs/  Needs Python 3.14+ (compression.zstd)."""
import struct
from concurrent.futures import ThreadPoolExecutor

BLOCK_LOG = 20   # 1 MB, the largest allowed
BLOCK = 1 << BLOCK_LOG
NONE64 = 0xFFFFFFFFFFFFFFFF


def _z(data):
    from compression import zstd
    c = zstd.compress(data, level=19)
    return (c, True) if len(c) < len(data) else (data, False)


class _Meta:
    """a table stored in 8 KB metadata blocks"""

    def __init__(self):
        self.out, self.buf, self.starts = bytearray(), bytearray(), []

    def _flush(self, n):
        c, packed = _z(bytes(self.buf[:n]))
        self.starts.append(len(self.out))
        self.out += struct.pack("<H", len(c) | (0 if packed else 0x8000)) + c
        del self.buf[:n]

    def pos(self):
        return len(self.out), len(self.buf)

    def add(self, data):
        self.buf += data
        while len(self.buf) >= 8192:
            self._flush(8192)

    def done(self):
        if self.buf:
            self._flush(len(self.buf))
        return bytes(self.out)


def make(files, links, executable, mtime):
    """files: path -> bytes; links: path -> target; executable: set of paths. Returns the image."""
    tree = {}
    for path in [*files, *links]:
        d = tree
        *dirs, name = path.split("/")
        for p in dirs:
            d = d.setdefault(p, {})
        d[name] = path

    # data: whole blocks, then the files' ends packed together (fragments)
    body, frags, where, tails = bytearray(), [], {}, bytearray()
    with ThreadPoolExecutor() as pool:
        blocks = {p: [pool.submit(_z, b[i:i + BLOCK]) for i in range(0, len(b) - len(b) % BLOCK, BLOCK)]
                  for p, b in files.items()}
        jobs = []
        for p in sorted(files, key=lambda p: (p.rsplit(".", 1)[-1], p)):   # alike files share a block
            tail = files[p][len(files[p]) - len(files[p]) % BLOCK:]
            if len(tails) + len(tail) > BLOCK:
                jobs.append(pool.submit(_z, bytes(tails)))
                tails.clear()
            where[p] = (len(jobs), len(tails)) if tail else (0xFFFFFFFF, 0)
            tails += tail
        if tails:
            jobs.append(pool.submit(_z, bytes(tails)))

        def put(job):
            c, packed = job.result()
            at = 96 + len(body)
            body.extend(c)
            return at, len(c) | (0 if packed else 1 << 24)
        for p in sorted(files):
            start = 96 + len(body) if blocks[p] else 0
            where[p] = (start, [put(j)[1] for j in blocks[p]], *where[p])
        frags = [put(j) for j in jobs]

    inodes, listing, count = _Meta(), _Meta(), 0
    numbers = {}

    def number(d, path):   # inode numbers in the order the inodes are written: a folder after what is in it
        nonlocal count
        for name in sorted(d, key=str.encode):
            if isinstance(d[name], dict):
                number(d[name], path + name + "/")
            else:
                count += 1
                numbers[path + name] = count
        count += 1
        numbers[path] = count

    def head(kind, mode, num):
        return struct.pack("<HHHHII", kind, mode, 0, 0, mtime, num)

    def write(d, path, parent):
        ents = []
        for name in sorted(d, key=str.encode):
            v = d[name]
            if isinstance(v, dict):
                at, kind, num = write(v, path + name + "/", numbers[path]), 1, numbers[path + name + "/"]
            else:
                at, num = inodes.pos(), numbers[v]
                if v in links:
                    t = links[v].encode()
                    kind = 3
                    inodes.add(head(3, 0o777, num) + struct.pack("<II", 1, len(t)) + t)
                else:
                    kind = 2
                    start, sizes, frag, off = where[v]
                    inodes.add(head(2, 0o755 if v in executable else 0o644, num) +
                               struct.pack(f"<IIII{len(sizes)}I", start, frag, off, len(files[v]), *sizes))
            ents.append((name.encode(), at, kind, num))
        block, offset = listing.pos()
        size, i = 0, 0
        while i < len(ents):
            first = ents[i]
            run = [e for e in ents[i:i + 256]]
            n = next((k for k, e in enumerate(run) if e[1][0] != first[1][0] or abs(e[3] - first[3]) > 32000), len(run))
            data = struct.pack("<III", n - 1, first[1][0], first[3])
            for name, at, kind, num in run[:n]:
                data += struct.pack("<HhHH", at[1], num - first[3], kind, len(name) - 1) + name
            listing.add(data)
            size += len(data)
            i += n
        if size + 3 > 0xFFFF:
            raise ValueError(path + ": too many names in one folder")
        at = inodes.pos()
        subdirs = sum(isinstance(v, dict) for v in d.values())
        inodes.add(head(1, 0o755, numbers[path]) + struct.pack("<IIHHI", block, 2 + subdirs, size + 3, offset, parent))
        return at

    number(tree, "")
    root = write(tree, "", count + 1)

    def table(data, base):   # an indexed table: metadata blocks, then their positions; returns (bytes, index position)
        m = _Meta()
        m.add(data)
        out = m.done()
        return out + b"".join(struct.pack("<Q", base + s) for s in m.starts), base + len(out)
    img = body
    inode_start = 96 + len(img)
    img += inodes.done()
    dir_start = 96 + len(img)
    img += listing.done()
    t, frag_start = table(b"".join(struct.pack("<QII", a, s, 0) for a, s in frags), 96 + len(img))
    img += t
    t, id_start = table(struct.pack("<I", 0), 96 + len(img))
    img += t
    used = 96 + len(img)
    sb = struct.pack("<IIIIIHHHHHHQQQQQQQQ", 0x73717368, count, mtime, BLOCK, len(frags), 6, BLOCK_LOG, 0x200, 1, 4, 0,
                     root[0] << 16 | root[1], used, id_start, NONE64, inode_start, dir_start, frag_start, NONE64)
    return sb + bytes(img) + bytes(-used % 4096)
