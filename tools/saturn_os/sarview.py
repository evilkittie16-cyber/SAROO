#!/usr/bin/env python3
"""
sarview.py - the Saturn OS remote desktop viewer (stages R1 and R2 of
Firm_MCU/REMOTE-DESKTOP-PLAN.md). Windows, Python 3 with tkinter only (no
extra packages). Needs Saturn OS 1.13 or newer (1.14 for the picture) and the os147 mcuusb.bin, the
SAROO's USB socket connected.

  python sarview.py COM6            (scale 2)
  python sarview.py COM6 3          (scale 3)

The window shows the Saturn OS screen (1.14 or newer; stage R2) and drives it.
  mouse over the window     moves the Saturn's pointer
  left button / right       A / B   (middle: C)
  arrows                    d-pad
  Enter or Z / Esc or X     A / B   (C: C)
  Tab                       START
  Page Up / Page Down       L / R
[GAMES] (Saturn OS 1.15) lists the SAROO's games: START (double-click) boots
one, MOUNT puts it in the CD drive window. The log panel shows the board's
text in grey and Saturn OS's log lines (1.15) in green.
[SCREENSHOT] saves the picture as saturn_<date>_<time>.png in the current
folder. [SPEED TEST] asks Saturn OS to send 64 pieces of 3.5 KB as fast as the link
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
from tkinter import messagebox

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


def _lut():
    lut = []
    for v in range(32768):                          # Saturn RGB555: red in the low bits
        r, g, b = v & 31, (v >> 5) & 31, (v >> 10) & 31
        lut.append(bytes(((r << 3) | (r >> 2), (g << 3) | (g >> 2), (b << 3) | (b >> 2))))
    return lut


LUT = _lut()


def spans(row_pixels):
    """[(x, rgb bytes)] for the runs of drawn pixels in a row (None: not drawn)."""
    out, x, n = [], 0, len(row_pixels)
    while x < n:
        if row_pixels[x] is None:
            x += 1
            continue
        x0 = x
        while x < n and row_pixels[x] is not None:
            x += 1
        out.append((x0, b''.join(row_pixels[x0:x])))
    return out


class Mirror:
    """The Saturn OS screen rebuilt from the 1.14 messages: the window layer
    (NBG1 tiles), the sprites (VDP1) over it, the text (NBG0) on top."""

    def __init__(self, w=352, h=240):
        self.reset(w, h)

    def reset(self, w, h):
        self.w, self.h = w, h
        self.base = bytearray(w * h * 3)
        self.text = [[(32, 0)] * 44 for _ in range(30)]
        self.font = {}
        self.pal = [b'\xff\xff\xff'] * 8
        self.images = {}                            # id: [w, h, rows of raw pixels, spans or None]
        self.draws = []
        self.glyphs = {}
        self.tiles = 0
        self.changed = True

    def message(self, typ, d):
        if typ == 'K' and len(d) >= 16:
            self.pal = [LUT[v & 0x7FFF] for v in struct.unpack('>8H', d[:16])]
            self.glyphs = {}
        elif typ == 'F' and len(d) >= 2:
            first, n = d[0], d[1]
            for i in range(min(n, (len(d) - 2) // 8)):
                self.font[first + i] = d[2 + 8 * i:10 + 8 * i]
            self.glyphs = {}
        elif typ == 'X' and len(d) >= 3:
            r, c0, n = d[0], d[1], d[2]
            if r < 30 and len(d) >= 3 + 2 * n:
                for i in range(n):
                    if c0 + i < 44:
                        self.text[r][c0 + i] = (d[3 + i], d[3 + n + i])
        elif typ == 'D' and len(d) >= 1:
            n = min(d[0], (len(d) - 1) // 7)
            self.draws = [struct.unpack_from('>BhhH', d, 1 + 7 * i) for i in range(n)]
        elif typ == 'I' and len(d) >= 5:
            iid, w, h, y0, n = d[:5]
            im = self.images.get(iid)
            if im is None or im[0] != w or im[1] != h or y0 == 0:
                im = self.images[iid] = [w, h, [None] * h, None]
            for i in range(n):
                if y0 + i < h:
                    im[2][y0 + i] = d[5 + i * w * 2:5 + (i + 1) * w * 2]
            im[3] = None
        elif typ == 'B' and len(d) >= 1:
            n, k, W = d[0], 1, self.w
            for _ in range(n):
                if k + 130 > len(d):
                    break
                t = (d[k] << 8) | d[k + 1]
                tx, ty = (t % 44) * 8, (t // 44) * 8
                k += 2
                for r in range(8):
                    px = struct.unpack_from('>8H', d, k)
                    k += 16
                    if ty + r < self.h and tx + 8 <= W:
                        o = ((ty + r) * W + tx) * 3
                        self.base[o:o + 24] = b''.join(LUT[v & 0x7FFF] for v in px)
                self.tiles += 1
        elif typ == 'C' and len(d) >= 1:            # (1.15) the same, each tile's pixels as runs
            n, k, W = d[0], 1, self.w
            for _ in range(n):
                if k + 2 > len(d):
                    break
                t = (d[k] << 8) | d[k + 1]
                k += 2
                px = []
                while len(px) < 64 and k < len(d):
                    c = d[k]
                    k += 1
                    if c < 128:
                        px.extend(struct.unpack_from('>%dH' % (c + 1), d, k))
                        k += 2 * (c + 1)
                    else:
                        px.extend([(d[k] << 8) | d[k + 1]] * (c - 127))
                        k += 2
                if len(px) != 64:
                    break                           # (a damaged tile: stop here)
                tx, ty = (t % 44) * 8, (t // 44) * 8
                for r in range(8):
                    if ty + r < self.h and tx + 8 <= W:
                        o = ((ty + r) * W + tx) * 3
                        self.base[o:o + 24] = b''.join(LUT[v & 0x7FFF] for v in px[r * 8:r * 8 + 8])
                self.tiles += 1
        else:
            return
        self.changed = True

    def sprite(self, iid):
        im = self.images.get(iid)
        if im is None or None in im[2]:
            return None                             # (not all of it here yet)
        if im[3] is None:
            w = im[0]
            im[3] = [spans([None if v == 0 else LUT[v & 0x7FFF] for v in struct.unpack('>%dH' % w, row)])
                     for row in im[2]]
        return im[3]

    def glyph(self, ch, col):
        g = self.glyphs.get((ch, col))
        if g is None:
            bits = self.font.get(ch, bytes(8))
            c = self.pal[col & 7]
            g = self.glyphs[(ch, col)] = [spans([c if b & (0x80 >> x) else None for x in range(8)]) for b in bits]
        return g

    def _blit(self, fb, x, y, rows):
        W, H = self.w, self.h
        for ry, row in enumerate(rows):
            yy = y + ry
            if yy < 0 or yy >= H:
                continue
            for x0, b in row:
                xx, n = x + x0, len(b) // 3
                if xx < 0:
                    b, n, xx = b[-xx * 3:], n + xx, 0
                if xx + n > W:
                    n = W - xx
                    b = b[:n * 3]
                if n > 0:
                    o = (yy * W + xx) * 3
                    fb[o:o + n * 3] = b

    def compose(self):
        """The screen as a binary PPM (P6)."""
        fb = bytearray(self.base)
        for iid, x, y, z in sorted(self.draws, key=lambda e: -e[3]):     # the far ones first
            rows = self.sprite(iid)
            if rows:
                self._blit(fb, x, y, rows)
        for r in range(min(30, self.h // 8)):
            line = self.text[r]
            for c in range(min(44, self.w // 8)):
                ch, col = line[c]
                if ch != 32 and ch != 0:
                    self._blit(fb, c * 8, r * 8, self.glyph(ch, col))
        self.changed = False
        return b'P6 %d %d 255\n' % (self.w, self.h) + bytes(fb)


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
        self.mirror = Mirror()
        self.photo = self.zoomed = None
        self.last_render = 0.0
        self.renders = 0
        self.quality = ''
        self.games, self.games_total = [], 0
        self.games_win = self.games_box = None

        self.root = tk.Tk()
        self.root.title('Saturn OS remote (%s)' % port_name)
        self.root.configure(bg='#202020')
        top = tk.Frame(self.root, bg='#202020')
        top.pack(fill='x')
        tk.Button(top, text='SPEED TEST', command=self.speed_test).pack(side='left', padx=4, pady=4)
        tk.Button(top, text='SCREENSHOT', command=self.screenshot).pack(side='left', padx=4, pady=4)
        tk.Button(top, text='GAMES', command=self.open_games).pack(side='left', padx=4, pady=4)
        self.status = tk.Label(top, text='', fg='#e0e0e0', bg='#202020', anchor='w', font=('Consolas', 10))
        self.status.pack(side='left', fill='x', expand=True)
        self.canvas = tk.Canvas(self.root, width=self.w * scale, height=self.h * scale, bg='#103050',
                                highlightthickness=0, cursor='crosshair')
        self.canvas.pack()
        self.image_item = self.canvas.create_image(0, 0, anchor='nw')
        self.log = tk.Text(self.root, height=6, bg='#101010', fg='#a0a0a0', font=('Consolas', 9))
        self.log.tag_configure('os', foreground='#80e080')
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
                self.mirror.reset(self.w, self.h)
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
            elif typ == 'N' and len(d) >= 5:
                total, first, n = struct.unpack('>HHB', d[:5])
                if first == 0:
                    self.games = []
                k = 5
                for _ in range(n):
                    ln = d[k]
                    self.games.append(d[k + 1:k + 1 + ln].decode('latin-1'))
                    k += 1 + ln
                self.games_total = total
                self.fill_games()
            elif typ == 'L':
                self.log_text(d.decode('latin-1'), 'os')
            elif typ == 'Q' and len(d) >= 4:
                us, waiting = struct.unpack('>HH', d[:4])
                self.quality = 'scan %.1f ms, %d tiles waiting' % (us / 1000, waiting)
            else:
                self.mirror.message(typ, d)

    def poll(self):
        try:
            while True:
                kind, v = self.events.get_nowait()
                if kind == 'packet':
                    self.handle(*v)
                elif kind == 'text':
                    self.log_text(v.decode('latin-1'))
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

    def log_text(self, s, tag=None):
        """The board's text (grey) and Saturn OS's log lines (green) in the log panel."""
        self.log.insert('end', s.replace('\r', ''), tag)
        if int(self.log.index('end-1c').split('.')[0]) > 400:
            self.log.delete('1.0', '100.0')
        self.log.see('end')

    # the games list (1.15)
    def open_games(self):
        if self.games_win is None or not self.games_win.winfo_exists():
            w = self.games_win = tk.Toplevel(self.root)
            w.title('Games on the SAROO')
            w.configure(bg='#202020')
            self.games_box = tk.Listbox(w, width=48, height=20, font=('Consolas', 10))
            self.games_box.pack(fill='both', expand=True, padx=4, pady=4)
            self.games_box.bind('<Double-Button-1>', lambda e: self.game_cmd('G'))
            row = tk.Frame(w, bg='#202020')
            row.pack(fill='x')
            tk.Button(row, text='START', command=lambda: self.game_cmd('G')).pack(side='left', padx=4, pady=4)
            tk.Button(row, text='MOUNT', command=lambda: self.game_cmd('M')).pack(side='left', padx=4, pady=4)
            tk.Button(row, text='REFRESH', command=self.ask_games).pack(side='left', padx=4, pady=4)
            self.games_label = tk.Label(row, text='', fg='#e0e0e0', bg='#202020')
            self.games_label.pack(side='left', padx=4)
        self.games_win.lift()
        self.ask_games()

    def ask_games(self):
        self.games = []
        self.fill_games()
        self.link.out.put(packet('C', cmd=ord('L')))

    def fill_games(self):
        if self.games_win is None or not self.games_win.winfo_exists():
            return
        box = self.games_box
        if box.size() > len(self.games):
            box.delete(0, 'end')
        for i in range(box.size(), len(self.games)):
            box.insert('end', '%3d  %s' % (i + 1, self.games[i]))
        self.games_label.config(text='%d of %d games' % (len(self.games), self.games_total)
                                if self.games_total else 'asking...')

    def game_cmd(self, cmd):
        sel = self.games_box.curselection() if self.games_box else ()
        if not sel:
            return
        g = sel[0]
        if cmd == 'G' and not messagebox.askyesno('Start game', 'Start %s on the Saturn?\nThe desktop closes.'
                                                  % self.games[g], parent=self.games_win):
            return
        self.link.out.put(packet('C', cmd=ord(cmd), arg=g))
        self.result = '%s: %s' % ('start' if cmd == 'G' else 'mount', self.games[g])

    def screenshot(self):
        if self.photo is None:
            self.result = 'screenshot: no picture yet'
            return
        name = time.strftime('saturn_%Y%m%d_%H%M%S.png')
        self.photo.write(name, format='png')
        self.result = 'screenshot: ' + os.path.abspath(name)

    def render(self):
        now = time.time()
        if not self.mirror.changed or now - self.last_render < 0.033:
            return                                  # (30 pictures a second at most)
        self.last_render = now
        self.photo = tk.PhotoImage(data=self.mirror.compose(), format='PPM')
        self.zoomed = self.photo.zoom(self.scale) if self.scale > 1 else self.photo
        self.canvas.itemconfig(self.image_item, image=self.zoomed)
        self.renders += 1

    def draw(self):
        self.render()
        held = ' '.join(k for k, b in KEY.items() if self.buttons & b)
        self.status.config(text='%s | Saturn OS %s | pointer %s | buttons %s | packets %d%s | %s | %s' % (
            self.state, self.version, '%d,%d' % self.ptr if self.ptr else '-', held or '-', self.packets,
            (' (%d bad)' % self.bad) if self.bad else '', self.quality or '-', self.result))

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
