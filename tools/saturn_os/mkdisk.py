#!/usr/bin/env python3
"""
mkdisk.py - the Saturn OS hard disk image (public domain).

Creates DISK.VHD: a fixed-size VHD (a plain disk image + a 512-byte footer,
which Windows mounts by double-click), with an MBR partition table and one
FAT16 partition (32 KB clusters), and copies files into its root directory.
The SAROO's saroo_dev.h reads it as 512-byte sectors.

  python mkdisk.py create DISK.VHD [--size-mb 2047] [--label "SATURN OS"]
  python mkdisk.py put    DISK.VHD KERNEL.BIN path\\to\\0.bin   (add or replace)
  python mkdisk.py ls     DISK.VHD [FOLDER]

Names are 8.3 (FAT short names) in the root directory; Windows can add
anything else once it has mounted the image.
"""
import os, random, struct, sys, time

SECTOR = 512
PART_START = 2048                 # 1 MB aligned
SPC = 64                          # sectors per cluster: 32 KB
RESERVED = 4
NFATS = 2
ROOT_ENTRIES = 512
MAX_CLUSTERS = 65524              # FAT16 limit


def le16(b, o): return struct.unpack_from('<H', b, o)[0]
def le32(b, o): return struct.unpack_from('<I', b, o)[0]


def vhd_footer(size):
    # disk geometry, as in the VHD specification
    ts = min(size // SECTOR, 65535 * 16 * 255)
    if ts >= 65535 * 16 * 63:
        spt, heads = 255, 16
        cth = ts // spt
    else:
        spt = 17
        cth = ts // spt
        heads = max((cth + 1023) // 1024, 4)
        if cth >= heads * 1024 or heads > 16:
            spt, heads, cth = 31, 16, ts // 31
        if cth >= heads * 1024:
            spt, heads, cth = 63, 16, ts // 63
    cyl = cth // heads
    f = bytearray(512)
    f[0:8] = b'conectix'
    struct.pack_into('>I', f, 8, 2)                       # features
    struct.pack_into('>I', f, 12, 0x00010000)             # version
    struct.pack_into('>Q', f, 16, 0xFFFFFFFFFFFFFFFF)     # data offset: fixed disk
    struct.pack_into('>I', f, 24, int(time.time()) - 946684800)
    f[28:32] = b'sato'
    struct.pack_into('>I', f, 32, 0x00010000)
    f[36:40] = b'Wi2k'
    struct.pack_into('>Q', f, 40, size)
    struct.pack_into('>Q', f, 48, size)
    struct.pack_into('>HBB', f, 56, cyl, heads, spt)
    struct.pack_into('>I', f, 60, 2)                      # fixed
    f[68:84] = bytes(random.getrandbits(8) for _ in range(16))
    struct.pack_into('>I', f, 64, (~sum(f)) & 0xFFFFFFFF)
    return bytes(f)


class Fat16:
    def __init__(self, path):
        self.f = open(path, 'r+b')
        mbr = self.read(0, 1)
        if mbr[510:512] != b'\x55\xaa':
            raise SystemExit('no partition table')
        self.part = le32(mbr, 0x1C6)
        bs = self.read(self.part, 1)
        if le16(bs, 11) != SECTOR:
            raise SystemExit('not a 512-byte sector FAT volume')
        self.spc = bs[13]
        self.res = le16(bs, 14)
        self.nfats = bs[16]
        self.rootn = le16(bs, 17)
        self.fatsz = le16(bs, 22)
        tot = le16(bs, 19) or le32(bs, 32)
        self.fat0 = self.part + self.res
        self.root = self.fat0 + self.nfats * self.fatsz
        self.data = self.root + (self.rootn * 32 + SECTOR - 1) // SECTOR
        self.nclus = (self.part + tot - self.data) // self.spc
        self.fat = bytearray(self.read(self.fat0, self.fatsz))
        self.dir = bytearray(self.read(self.root, self.data - self.root))

    def read(self, lba, n):
        self.f.seek(lba * SECTOR)
        return self.f.read(n * SECTOR)

    def write(self, lba, data):
        self.f.seek(lba * SECTOR)
        self.f.write(data)

    def entry(self, c): return le16(self.fat, 2 * c)
    def set_entry(self, c, v): struct.pack_into('<H', self.fat, 2 * c, v)

    def flush(self):
        for i in range(self.nfats):
            self.write(self.fat0 + i * self.fatsz, self.fat)
        self.write(self.root, self.dir)
        self.f.flush()

    def find(self, name83):
        for i in range(0, len(self.dir), 32):
            e = self.dir[i:i + 32]
            if e[0] == 0:
                return None, i
            if e[0] != 0xE5 and not (e[11] & 0x08) and e[0:11] == name83:
                return i, None
        return None, None

    def free_chain(self, c):
        while 2 <= c < 0xFFF8:
            n = self.entry(c)
            self.set_entry(c, 0)
            c = n

    def put(self, name, data):
        n83 = short_name(name)
        old, _ = self.find(n83)
        if old is not None:
            self.free_chain(le16(self.dir, old + 26))
            self.dir[old] = 0xE5
        need = (len(data) + self.spc * SECTOR - 1) // (self.spc * SECTOR)
        clus = [c for c in range(2, self.nclus + 2) if self.entry(c) == 0][:need]
        if len(clus) < need:
            raise SystemExit('disk full')
        for i, c in enumerate(clus):
            self.set_entry(c, clus[i + 1] if i + 1 < len(clus) else 0xFFFF)
            chunk = data[i * self.spc * SECTOR:(i + 1) * self.spc * SECTOR]
            self.write(self.data + (c - 2) * self.spc, chunk.ljust(self.spc * SECTOR, b'\0'))
        slot = None
        for i in range(0, len(self.dir), 32):
            if self.dir[i] in (0, 0xE5):
                slot = i
                break
        if slot is None:
            raise SystemExit('root directory full')
        t = time.localtime()
        dtime = (t.tm_hour << 11) | (t.tm_min << 5) | (t.tm_sec // 2)
        ddate = ((t.tm_year - 1980) << 9) | (t.tm_mon << 5) | t.tm_mday
        e = bytearray(32)
        e[0:11] = n83
        e[11] = 0x20                                       # archive
        struct.pack_into('<HHHHHHHI', e, 14, dtime, ddate, ddate, 0, dtime, ddate,
                         clus[0] if clus else 0, len(data))
        self.dir[slot:slot + 32] = e
        self.flush()
        print('%-12s %9d bytes, %d clusters' % (name.upper(), len(data), need))

    def read_chain(self, c):
        data = bytearray()
        while 2 <= c < 0xFFF8:
            data += self.read(self.data + (c - 2) * self.spc, self.spc)
            c = self.entry(c)
        return data

    def ls(self, sub=None):
        d = self.dir
        if sub:                                         # one folder level below the root
            for i in range(0, len(self.dir), 32):
                e = self.dir[i:i + 32]
                nm = (e[0:8].decode('ascii', 'replace').rstrip() +
                      ('.' + e[8:11].decode('ascii', 'replace').rstrip() if e[8:11].strip() else ''))
                if e[0] not in (0, 0xE5) and e[11] & 0x10 and nm.upper() == sub.strip('/\\').upper():
                    d = self.read_chain(le16(e, 26))
                    break
            else:
                raise SystemExit('no folder %s' % sub)
        for i in range(0, len(d), 32):
            e = d[i:i + 32]
            if e[0] == 0:
                break
            if e[0] == 0xE5 or e[11] == 0x0F:
                continue
            if e[11] & 0x08:
                print('%-12s <label>' % e[0:11].decode('ascii', 'replace').rstrip())
                continue
            nm = e[0:8].decode('ascii', 'replace').rstrip()
            ext = e[8:11].decode('ascii', 'replace').rstrip()
            kind = '<dir>' if e[11] & 0x10 else str(le32(e, 28))
            print('%-12s %s' % (nm + ('.' + ext if ext else ''), kind))
        free = sum(1 for c in range(2, self.nclus + 2) if self.entry(c) == 0)
        print('%d of %d clusters free (%.1f MB)' % (free, self.nclus, free * self.spc * SECTOR / 1048576))


def short_name(name):
    base, _, ext = name.upper().partition('.')
    if not base or len(base) > 8 or len(ext) > 3:
        raise SystemExit('%s: not an 8.3 name' % name)
    return (base.ljust(8) + ext.ljust(3)).encode('ascii')


def create(path, size_mb, label):
    size = size_mb * 1048576
    total = size // SECTOR
    psec = total - PART_START
    # FAT size: enough 16-bit entries for the clusters that remain
    rootsec = ROOT_ENTRIES * 32 // SECTOR
    fatsz = 1
    while True:
        clus = (psec - RESERVED - NFATS * fatsz - rootsec) // SPC
        need = ((clus + 2) * 2 + SECTOR - 1) // SECTOR
        if need <= fatsz:
            break
        fatsz = need
    if clus > MAX_CLUSTERS or clus < 4085:
        raise SystemExit('%d MB gives %d clusters: outside FAT16 with 32 KB clusters (use 128-2047 MB)' % (size_mb, clus))
    with open(path, 'wb') as f:
        f.truncate(size + SECTOR)
        mbr = bytearray(512)
        struct.pack_into('<I', mbr, 440, random.getrandbits(32))
        p = 446
        mbr[p + 4] = 0x06                                   # FAT16 (> 32 MB)
        mbr[p + 1:p + 4] = b'\xfe\xff\xff'
        mbr[p + 5:p + 8] = b'\xfe\xff\xff'
        struct.pack_into('<II', mbr, p + 8, PART_START, psec)
        mbr[510:512] = b'\x55\xaa'
        f.seek(0)
        f.write(mbr)
        bs = bytearray(512)
        bs[0:3] = b'\xeb\x3c\x90'
        bs[3:11] = b'SATURNOS'
        struct.pack_into('<HBHBHHBHHHII', bs, 11, SECTOR, SPC, RESERVED, NFATS, ROOT_ENTRIES,
                         0, 0xF8, fatsz, 63, 255, PART_START, psec)
        bs[36] = 0x80
        bs[38] = 0x29
        struct.pack_into('<I', bs, 39, random.getrandbits(32))
        bs[43:54] = label.upper()[:11].ljust(11).encode('ascii')
        bs[54:62] = b'FAT16   '
        bs[510:512] = b'\x55\xaa'
        f.seek(PART_START * SECTOR)
        f.write(bs)
        fat = bytearray(fatsz * SECTOR)
        struct.pack_into('<HH', fat, 0, 0xFFF8, 0xFFFF)
        for i in range(NFATS):
            f.seek((PART_START + RESERVED + i * fatsz) * SECTOR)
            f.write(fat)
        root = bytearray(rootsec * SECTOR)
        root[0:11] = label.upper()[:11].ljust(11).encode('ascii')
        root[11] = 0x08                                     # volume label
        f.seek((PART_START + RESERVED + NFATS * fatsz) * SECTOR)
        f.write(root)
        f.seek(size)
        f.write(vhd_footer(size))
    print('%s: %d MB, FAT16, %d clusters of 32 KB' % (path, size_mb, clus))


def main(a):
    if len(a) >= 2 and a[0] == 'create':
        size, label = 2047, 'SATURN OS'
        if '--size-mb' in a:
            size = int(a[a.index('--size-mb') + 1])
        if '--label' in a:
            label = a[a.index('--label') + 1]
        create(a[1], size, label)
    elif len(a) == 4 and a[0] == 'put':
        with open(a[3], 'rb') as f:
            Fat16(a[1]).put(a[2], f.read())
    elif len(a) in (2, 3) and a[0] == 'ls':
        Fat16(a[1]).ls(a[2] if len(a) == 3 else None)
    else:
        print(__doc__)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
