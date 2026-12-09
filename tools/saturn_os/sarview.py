#!/usr/bin/env python3
"""
sarview.py - the Saturn OS remote desktop viewer (stage R1 of
Firm_MCU/REMOTE-DESKTOP-PLAN.md). Windows, Python 3 with tkinter only (no
extra packages). Needs Saturn OS 1.13 or newer and the os147 mcuusb.bin, the
SAROO's USB socket connected.

  python sarview.py COM6            (scale 2)
  python sarview.py COM6 3          (scale 3)

R1: the window drives Saturn OS. It doesn't show the picture yet (that's R2);
it shows where the Saturn's pointer is.
  mouse over the window     moves the Saturn's pointer
  left button / right       A / B   (middle: C)
  arrows                    d-pad
  Enter or Z / Esc or X     A / B   (C: C)
  Tab                       START
  Page Up / Page Down       L / R
[SPEED TEST] asks Saturn OS to send 64 pieces of 3.5 KB as fast as the link
takes them and shows the speed both ends measured.

Nothing on the SD card or DISK.VHD is written: the link only carries input
to the Saturn and messages from it.
"""
import os, queue, struct, sys, threading, time, zlib
import ctypes
from ctypes import wintypes

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import sarlink                                      # the COM port (ctypes)

import tkinter as tk

KEY = dict(RIGHT=1 << 15, LEFT=1 << 14, DOWN=1 << 13, UP=1 << 12, START=1 << 11,
           A=1 << 10, C=1 << 9, B=1 << 8, R=1 << 7, X=1 << 6, Y=1 << 5, Z=1 << 4, L=1 << 3)
KEYMAP = {'Right': 'RIGHT', 'Left': 'LEFT', 'Down': 'DOWN', 'Up': 'UP', 'Tab': 'START',
          'Return': 'A', 'z': 'A', 'Z': 'A', 'Escape': 'B', 'x': 'B', 'X': 'B',
          'c': 'C', 'C': 'C', 'Prior': 'L', 'Next': 'R'}


class Port(sarlink.Link):
    """sarlink's port, but reads return at once (one thread does all the I/O)."""

    def __init__(self, port):
        super().__init__(port)
        t = sarlink.COMMTIMEOUTS(0xFFFFFFFF, 0, 0, 0, 2000)
        sarlink.k32.SetCommTimeouts(self.h, ctypes.byref(t))


def packet(op, x=0, y=0, buttons=0, pointer=False, keys=b'', cmd=0, arg=0):
    p = bytearray(64)
    p[0:4] = b'\x02SLV'
    p[4] = ord(op)
    if op == 'C':
        p[8] = cmd
        struct.pack_into('<I', p, 12, arg)
    else:
        struct.pack_into('<HHHBB', p, 8, x, y, buttons, len(keys[:16]), 1 if pointer else 0)
        p[16:16 + len(keys[:16])] = keys[:16]
    return bytes(p)


class LinkThread(threading.Thread):
    """Sends what the window queues, reads the board, parses 'SLR1' 'V' replies."""

    def __init__(self, port_name, events):
        super().__init__(daemon=True)
        self.port_name = port_name
        self.out = queue.Queue()
        self.events = events
        self.stop = False
        self.buf = bytearray()

    def run(self):
        port = None
        while not self.stop:
            if port is None:
                try:
                    port = Port(self.port_name)
                    self.events.put(('link', 'open'))
                    self.out.put(packet('H'))
                except sarlink.LinkError as e:
                    self.events.put(('link', 'waiting for %s' % self.port_name))
                    time.sleep(1.0)
                    continue
            try:
                busy = False
                while not self.out.empty():
                    port._write(self.out.get())
                    busy = True
                b = port._read(8192)
                if b:
                    self.buf += b
                    self.parse()
                    busy = True
                if not busy:
                    time.sleep(0.002)
            except sarlink.LinkError as e:
                self.events.put(('link', 'lost: %s' % e))
                try:
                    port.close()
                except Exception:
                    pass
                port = None
                self.buf = bytearray()
                time.sleep(0.5)
        if port is not None:
            try:
                port._write(packet('B'))
            except sarlink.LinkError:
                pass
            port.close()

    def parse(self):
        while True:
            i = self.buf.find(b'SLR1')
            if i < 0:
                keep = 3 if len(self.buf) > 3 else len(self.buf)
                if len(self.buf) > keep:
                    self.events.put(('text', bytes(self.buf[:-keep])))
                    del self.buf[:-keep]
                return
            if i:
                self.events.put(('text', bytes(self.buf[:i])))
                del self.buf[:i]
            if len(self.buf) < 12:
                return
            _, cmd, tag, status, ln = struct.unpack_from('<4sBBBxI', self.buf, 0)
            if ln > 0x100000:
                del self.buf[:4]
                continue
            if len(self.buf) < 12 + ln + 8:
                return
            data = bytes(self.buf[12:12 + ln])
            crc, e = struct.unpack_from('<IB', self.buf, 12 + ln)
            del self.buf[:12 + ln + 8]
            if e != ord('E') or crc != zlib.crc32(data):
                self.events.put(('bad', 1))
                continue
            if cmd == ord('V'):
                self.events.put(('packet', (time.time(), data)))


class Viewer:
    def __init__(self, port_name, scale):
        self.scale = scale
        self.w, self.h = 352, 240
        self.events = queue.Queue()
        self.link = LinkThread(port_name, self.events)
        self.buttons = 0
        self.held = set()
        self.ptr = None                             # where the Saturn says its pointer is
        self.mouse = None
        self.last_sent = 0.0
        self.dirty = False
        self.version = '?'
        self.state = '-'
        self.packets = 0
        self.bad = 0
        self.test = None
        self.result = ''

        self.root = tk.Tk()
        self.root.title('Saturn OS remote (%s)' % port_name)
        self.root.configure(bg='#202020')
        top = tk.Frame(self.root, bg='#202020')
        top.pack(fill='x')
        tk.Button(top, text='SPEED TEST', command=self.speed_test).pack(side='left', padx=4, pady=4)
        self.status = tk.Label(top, text='', fg='#e0e0e0', bg='#202020', anchor='w', font=('Consolas', 10))
        self.status.pack(side='left', fill='x', expand=True)
        self.canvas = tk.Canvas(self.root, width=self.w * scale, height=self.h * scale, bg='#103050',
                                highlightthickness=0, cursor='crosshair')
        self.canvas.pack()
        self.log = tk.Text(self.root, height=6, bg='#101010', fg='#a0a0a0', font=('Consolas', 9))
        self.log.pack(fill='x')

        c = self.canvas
        c.bind('<Motion>', self.on_motion)
        for b, k in ((1, 'A'), (2, 'C'), (3, 'B')):
            c.bind('<ButtonPress-%d>' % b, lambda e, k=k: self.press(k, True, e))
            c.bind('<ButtonRelease-%d>' % b, lambda e, k=k: self.press(k, False, e))
        self.root.bind('<KeyPress>', self.on_key)
        self.root.bind('<KeyRelease>', self.on_key)
        self.root.protocol('WM_DELETE_WINDOW', self.quit)
        self.draw()

    # input
    def saturn_xy(self, e):
        x = max(0, min(self.w - 2, e.x // self.scale))
        y = max(0, min(self.h - 2, e.y // self.scale))
        return x, y

    def on_motion(self, e):
        self.mouse = self.saturn_xy(e)
        self.dirty = True

    def press(self, k, down, e=None):
        if e is not None:
            self.mouse = self.saturn_xy(e)
            self.canvas.focus_set()
        if down:
            self.buttons |= KEY[k]
        else:
            self.buttons &= ~KEY[k]
        self.send_input()

    def on_key(self, e):
        k = KEYMAP.get(e.keysym)
        if not k:
            return
        down = e.type == tk.EventType.KeyPress
        if down and e.keysym in self.held:
            return 'break'                          # the keyboard's auto-repeat
        if down:
            self.held.add(e.keysym)
        else:
            self.held.discard(e.keysym)
        self.press(k, down)
        return 'break'

    def send_input(self):
        if self.mouse is not None:
            self.link.out.put(packet('I', self.mouse[0], self.mouse[1], self.buttons, True))
        else:
            self.link.out.put(packet('I', buttons=self.buttons))
        self.last_sent = time.time()
        self.dirty = False

    def speed_test(self):
        self.test = {'n': 0, 'bytes': 0, 't0': None, 't1': None}
        self.result = 'speed test: asked'
        self.link.out.put(packet('C', cmd=ord('T'), arg=64))

    # messages from the Saturn
    def handle(self, t, data):
        self.packets += 1
        i = 0
        while i + 3 <= len(data):
            typ = chr(data[i])
            n = (data[i + 1] << 8) | data[i + 2]
            d = data[i + 3:i + 3 + n]
            i += 3 + n
            if typ == 'H' and len(d) >= 4:
                self.w, self.h = struct.unpack('>HH', d[:4])
                self.version = d[4:].decode('ascii', 'replace')
                self.canvas.config(width=self.w * self.scale, height=self.h * self.scale)
            elif typ == 'P' and len(d) >= 4:
                self.ptr = struct.unpack('>HH', d[:4])
            elif typ == 'S' and d:
                self.state = {'D': 'desktop', 'G': 'GAME RUNNING'}.get(chr(d[0]), chr(d[0]))
            elif typ == 'T' and self.test is not None:
                if self.test['t0'] is None:
                    self.test['t0'] = t
                self.test['t1'] = t
                self.test['n'] += 1
                self.test['bytes'] += len(data)
            elif typ == 'R' and len(d) >= 14:
                pieces, sent, us, waits = struct.unpack('>HIII', d[:14])
                s = 'speed test: Saturn sent %d pieces, %d bytes in %.0f ms = %.0f KB/s (%d waits)' % (
                    pieces, sent, us / 1000, sent / 1024 / (us / 1e6) if us else 0, waits)
                if self.test and self.test['n'] > 1 and self.test['t1'] > self.test['t0']:
                    dt = self.test['t1'] - self.test['t0']
                    s += '; PC got %d, %.0f KB/s' % (self.test['n'], self.test['bytes'] * (self.test['n'] - 1)
                                                      / self.test['n'] / 1024 / dt)
                self.result = s
                self.test = None

    def poll(self):
        try:
            while True:
                kind, v = self.events.get_nowait()
                if kind == 'packet':
                    self.handle(*v)
                elif kind == 'text':
                    self.log.insert('end', v.decode('latin-1').replace('\r', ''))
                    if int(self.log.index('end-1c').split('.')[0]) > 400:
                        self.log.delete('1.0', '100.0')
                    self.log.see('end')
                elif kind == 'link':
                    self.state = v
                elif kind == 'bad':
                    self.bad += 1
        except queue.Empty:
            pass
        now = time.time()
        if (self.dirty and now - self.last_sent > 0.016) or now - self.last_sent > 1.0:
            self.send_input()                       # the pointer at ~60 a second; else a keep-alive
        self.draw()
        self.root.after(15, self.poll)

    def draw(self):
        c, s = self.canvas, self.scale
        c.delete('all')
        c.create_text(self.w * s // 2, self.h * s // 2, fill='#5070a0', font=('Consolas', 12),
                      text='Saturn OS %s  %dx%d\n(the picture comes in stage R2)' % (self.version, self.w, self.h),
                      justify='center')
        if self.ptr:
            x, y = self.ptr[0] * s, self.ptr[1] * s
            c.create_polygon(x, y, x, y + 14 * s // 2, x + 4 * s // 2, y + 10 * s // 2, x + 9 * s // 2, y + 10 * s // 2,
                             fill='white', outline='black')
        held = ' '.join(k for k, b in KEY.items() if self.buttons & b)
        self.status.config(text='%s | Saturn OS %s | pointer %s | buttons %s | packets %d%s | %s' % (
            self.state, self.version, '%d,%d' % self.ptr if self.ptr else '-', held or '-', self.packets,
            (' (%d bad)' % self.bad) if self.bad else '', self.result))

    def quit(self):
        self.link.stop = True
        self.link.join(timeout=1.0)
        self.root.destroy()

    def run(self):
        self.link.start()
        self.root.after(15, self.poll)
        self.root.mainloop()


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 1
    scale = int(sys.argv[2]) if len(sys.argv) > 2 else 2
    Viewer(sys.argv[1], max(1, min(4, scale))).run()
    return 0


if __name__ == '__main__':
    sys.exit(main())
