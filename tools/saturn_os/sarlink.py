#!/usr/bin/env python3
"""
sarlink.py - read files from the SAROO's SD card over its USB serial port
(USB link U2, Firm_MCU/USB-LINK-PLAN.md). Read-only: nothing on the card is
changed. Windows only (opens \\\\.\\COMn directly; no extra packages).

  python sarlink.py COM6 ping
  python sarlink.py COM6 ls   /SAROO
  python sarlink.py COM6 get  /SAROO/saroo.log  saroo.log
  python sarlink.py COM6 vhdget DEBUG.LOG  DEBUG.LOG     (a file inside DISK.VHD)
  python sarlink.py COM6 vhdls                           (DISK.VHD's root folder)
  python sarlink.py COM6 watch [log.txt]                 (live text; Ctrl+C stops)

watch shows everything the board prints, the debugger's lines (from
"@D ", pieces of a long one joined) marked "DBG>", and appends it all to the
file if one is given. It waits for the port if the board is off or reset.
The debugger's lines need "debug = 8" in /SAROO/saroocfg.txt (the SAROO's
printk only goes to the MCU with it).

Add -v to show the board's log text that arrives between replies.
Don't fetch in the first 10 s after power-on, or while a disc is mounting or
covers are loading: those firmware paths don't take the file lock yet.
A DEBUG.LOG fetched while the debugger is writing it may be torn: fetch after
a stop.
"""
import ctypes, os, struct, sys, time, zlib
from ctypes import wintypes

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import mkdisk                                       # FAT16 reader for DISK.VHD

VHD_PATH = '/SAROO/DISK.VHD'
PATH_MAX = 46                                       # 16 + 46 + 1 < 64: one short USB packet
READ_STEP = 0x40000                                 # bytes per READ request
STATUS = {0: 'OK', 0x80: 'list cut short', 0xFE: 'bad request',
          1: 'disk error', 2: 'internal error', 3: 'not ready', 4: 'no file', 5: 'no path',
          6: 'invalid name', 7: 'denied', 9: 'invalid object', 11: 'not enabled',
          12: 'no filesystem', 15: 'timeout', 16: 'locked'}

k32 = ctypes.WinDLL('kernel32', use_last_error=True)


class COMMTIMEOUTS(ctypes.Structure):
    _fields_ = [(n, wintypes.DWORD) for n in ('ReadIntervalTimeout', 'ReadTotalTimeoutMultiplier',
                'ReadTotalTimeoutConstant', 'WriteTotalTimeoutMultiplier', 'WriteTotalTimeoutConstant')]


class LinkError(Exception):
    pass


class Link:
    def __init__(self, port, verbose=False):
        self.verbose = verbose
        self.tag = 0
        self.buf = bytearray()
        h = k32.CreateFileW('\\\\.\\' + port, 0xC0000000, 0, None, 3, 0, None)
        if h == wintypes.HANDLE(-1).value:
            raise LinkError('cannot open %s (error %d): is it the SAROO, and is a terminal using it?'
                            % (port, ctypes.get_last_error()))
        self.h = h
        t = COMMTIMEOUTS(0, 0, 100, 0, 2000)        # reads return after <= 100 ms
        k32.SetCommTimeouts(h, ctypes.byref(t))
        k32.EscapeCommFunction(h, 5)                # SETDTR
        k32.PurgeComm(h, 0x0F)

    def close(self):
        k32.CloseHandle(self.h)

    def _read(self, n=4096):
        b = ctypes.create_string_buffer(n)
        got = wintypes.DWORD()
        if not k32.ReadFile(self.h, b, n, ctypes.byref(got), None):
            raise LinkError('read failed (error %d)' % ctypes.get_last_error())
        return b.raw[:got.value]

    def _write(self, data):
        got = wintypes.DWORD()
        if not k32.WriteFile(self.h, data, len(data), ctypes.byref(got), None) or got.value != len(data):
            raise LinkError('write failed (error %d)' % ctypes.get_last_error())

    def _text(self, b):
        if self.verbose and b:
            sys.stderr.write(b.decode('latin-1'))

    def _need(self, n, deadline):
        while len(self.buf) < n:
            if time.time() > deadline:
                raise LinkError('no reply (timeout)')
            b = self._read()
            if b:
                deadline = time.time() + 3           # keep going while data flows
            self.buf += b
        return deadline

    def request(self, cmd, path='', off=0, length=0, timeout=5.0):
        p = path.encode('ascii')
        if len(p) > PATH_MAX:
            raise LinkError('path longer than %d characters: %s' % (PATH_MAX, path))
        self.tag = (self.tag + 1) & 0xFF
        pkt = struct.pack('<3sBBxxxII', b'\x02SL', ord(cmd), self.tag, off, length) + p + b'\0'
        self._text(bytes(self.buf))                  # log text seen before this request
        self.buf = bytearray()
        self._write(pkt)

        deadline = time.time() + timeout
        while True:                                  # skip log text up to the reply header
            i = self.buf.find(b'SLR1')
            if i >= 0:
                self._text(bytes(self.buf[:i]))
                del self.buf[:i]
                break
            keep = 3
            self._text(bytes(self.buf[:-keep]) if len(self.buf) > keep else b'')
            self.buf = self.buf[-keep:] if len(self.buf) > keep else self.buf
            deadline = self._need(len(self.buf) + 1, deadline)

        deadline = self._need(12, deadline)
        _, rcmd, rtag, status, ln = struct.unpack_from('<4sBBBxI', self.buf, 0)
        if rcmd != ord(cmd) or rtag != self.tag:
            raise LinkError('reply out of step (cmd %r tag %d, wanted %r tag %d)'
                            % (chr(rcmd), rtag, cmd, self.tag))
        deadline = self._need(12 + ln + 8, deadline)
        data = bytes(self.buf[12:12 + ln])
        crc, e, fstatus = struct.unpack_from('<IBB', self.buf, 12 + ln)
        del self.buf[:12 + ln + 8]
        if e != ord('E'):
            raise LinkError('reply trailer missing (data lost?)')
        if crc != zlib.crc32(data):
            raise LinkError('CRC error: data damaged on the way')
        st = fstatus if fstatus else status
        if st and st != 0x80:
            raise LinkError('%s: %s (status %d)' % (path or cmd, STATUS.get(st, '?'), st))
        if st == 0x80:
            sys.stderr.write('note: listing cut short (too many entries)\n')
        return data

    # commands
    def ping(self):
        api, link, build, up = struct.unpack('<IIII', self.request('P'))
        return api, link, build, up

    def size(self, path):
        return struct.unpack('<I', self.request('S', path))[0]

    def ls(self, path):
        d = self.request('L', path)
        out, i = [], 0
        while i < len(d):
            size, attr, n = struct.unpack_from('<IBB', d, i)
            out.append((d[i + 6:i + 6 + n].decode('latin-1'), size, attr))
            i += 6 + n
        return out

    def read(self, path, off, length):
        out = bytearray()
        while length > 0:
            n = min(length, READ_STEP)
            d = self.request('R', path, off, n, timeout=10)
            if not d:
                break
            out += d
            off += len(d)
            length -= len(d)
        return bytes(out)


class UsbFat16(mkdisk.Fat16):
    """mkdisk's FAT16 reader, with sectors fetched from DISK.VHD over USB."""
    def __init__(self, link):
        self.link = link
        S = mkdisk.SECTOR
        mbr = self.read(0, 1)
        if mbr[510:512] != b'\x55\xaa':
            raise LinkError('DISK.VHD: no partition table')
        self.part = mkdisk.le32(mbr, 0x1C6)
        bs = self.read(self.part, 1)
        if mkdisk.le16(bs, 11) != S:
            raise LinkError('DISK.VHD: not a 512-byte sector FAT volume')
        self.spc = bs[13]
        self.res = mkdisk.le16(bs, 14)
        self.nfats = bs[16]
        self.rootn = mkdisk.le16(bs, 17)
        self.fatsz = mkdisk.le16(bs, 22)
        tot = mkdisk.le16(bs, 19) or mkdisk.le32(bs, 32)
        self.fat0 = self.part + self.res
        self.root = self.fat0 + self.nfats * self.fatsz
        self.data = self.root + (self.rootn * 32 + S - 1) // S
        self.nclus = (self.part + tot - self.data) // self.spc
        self.fat = bytearray(self.read(self.fat0, self.fatsz))
        self.dir = bytearray(self.read(self.root, self.data - self.root))

    def read(self, lba, n):
        d = self.link.read(VHD_PATH, lba * mkdisk.SECTOR, n * mkdisk.SECTOR)
        if len(d) != n * mkdisk.SECTOR:
            raise LinkError('DISK.VHD: short read at sector %d' % lba)
        return d

    def write(self, lba, data):
        raise LinkError('read-only')

    def get(self, name):
        i, _ = self.find(mkdisk.short_name(name))
        if i is None:
            raise LinkError('%s: not in DISK.VHD\'s root folder' % name)
        size = mkdisk.le32(self.dir, i + 28)
        return bytes(self.read_chain(mkdisk.le16(self.dir, i + 26))[:size])


def check_uptime(link):
    api, ver, build, up = link.ping()
    if up < 10000:
        wait = (10000 - up) / 1000.0 + 0.5
        sys.stderr.write('the board started %.1f s ago: waiting %.1f s (boot-time file use)\n'
                         % (up / 1000.0, wait))
        time.sleep(wait)


class Watch:
    """Splits the board's text into lines; joins the debugger's "@D+ " pieces."""
    def __init__(self, out, log=None):
        self.out, self.log = out, log
        self.part = b''
        self.dbg = None                              # a debugger line still being joined

    def _emit(self, s):
        self.out.write(s + '\n')
        self.out.flush()
        if self.log:
            self.log.write(s + '\n')
            self.log.flush()

    def _flush_dbg(self):
        if self.dbg is not None:
            self._emit('DBG> ' + self.dbg)
            self.dbg = None

    def feed(self, b):
        self.part += b
        while b'\n' in self.part:
            line, self.part = self.part.split(b'\n', 1)
            s = line.decode('latin-1').rstrip('\r')
            if s.startswith('@D+ ') and self.dbg is not None:
                self.dbg += s[4:]
                continue
            self._flush_dbg()
            if s.startswith('@D '):
                self.dbg = s[3:]
            else:
                self._emit(s)

    def idle(self):                                  # nothing came for a while
        self._flush_dbg()


def watch(port, path):
    log = open(path, 'a', encoding='utf-8') if path else None
    sys.stdout.reconfigure(errors='replace')
    w = Watch(sys.stdout, log)
    told = False
    try:
        while True:
            try:
                link = Link(port)
            except LinkError:
                if not told:
                    sys.stderr.write('waiting for %s...\n' % port)
                    told = True
                time.sleep(1)
                continue
            sys.stderr.write('watching %s (Ctrl+C stops)\n' % port)
            told = False
            try:
                while True:
                    b = link._read()
                    if b:
                        w.feed(b)
                    else:
                        w.idle()
            except LinkError:
                w.idle()
                sys.stderr.write('%s lost\n' % port)
            finally:
                link.close()
    except KeyboardInterrupt:
        w.idle()
    finally:
        if log:
            log.close()
    return 0


def main(a):
    verbose = '-v' in a
    a = [x for x in a if x != '-v']
    if len(a) < 2:
        print(__doc__)
        return 1
    port, cmd, args = a[0], a[1], a[2:]
    if cmd == 'watch' and len(args) <= 1:
        return watch(port, args[0] if args else None)
    link = Link(port, verbose)
    try:
        if cmd == 'ping':
            api, ver, build, up = link.ping()
            print('API %d, link %d, mcuapp build %08X, USB up about %.1f s' % (api, ver, build, up / 1000.0))
        elif cmd == 'ls' and len(args) == 1:
            for name, size, attr in link.ls(args[0]):
                print('%-40s %s' % (name, '<dir>' if attr & 0x10 else size))
        elif cmd == 'get' and len(args) == 2:
            check_uptime(link)
            t = time.time()
            size = link.size(args[0])
            data = link.read(args[0], 0, size)
            with open(args[1], 'wb') as f:
                f.write(data)
            dt = max(time.time() - t, 0.001)
            print('%s: %d bytes in %.1f s (%.0f KB/s)' % (args[1], len(data), dt, len(data) / dt / 1024))
        elif cmd in ('vhdget', 'vhdls'):
            check_uptime(link)
            t = time.time()
            fat = UsbFat16(link)
            if cmd == 'vhdls':
                fat.ls()
            elif len(args) == 2:
                data = fat.get(args[0])
                with open(args[1], 'wb') as f:
                    f.write(data)
                print('%s: %d bytes in %.1f s' % (args[1], len(data), time.time() - t))
            else:
                print(__doc__)
                return 1
        else:
            print(__doc__)
            return 1
    except LinkError as e:
        print('error:', e)
        return 2
    finally:
        link.close()
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
