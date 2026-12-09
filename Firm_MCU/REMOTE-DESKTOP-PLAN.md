# Saturn OS remote desktop over USB — plan (2026-12-09)

**Goal:** a window on the PC that shows the Saturn OS desktop and drives it
with the PC's mouse and keyboard, like VNC. It works over the SAROO's USB link
(J1, COM6), with no new hardware.

**Scope:**
- Saturn OS only. Commercial games take over the video hardware and read the
  pads themselves, so they can't be mirrored or controlled this way. When a game
  starts, the viewer says so and waits for the desktop to come back.
- No sound. It stays on the TV.
- **Nothing in this plan writes to the SD card or DISK.VHD over USB.** Remote
  input can do only what a person at the pad can do (delete still asks first).

## Why it can't be a screen grab

The Saturn never holds the finished picture in memory. Two chips build it as
the video signal goes out:

| Layer | What Saturn OS puts there |
|---|---|
| VDP2 NBG1, a 512-wide RGB555 bitmap | backdrop picture, desktop colour, window frames, gadgets, the picture viewer's image |
| VDP2 NBG0, 8×8 text cells | all text (`put()` / `text_end()`) |
| VDP1 sprites | desktop icons, game covers, the selection frames, the pointer |

So Saturn OS sends **what it draws, layer by layer**, and the PC viewer rebuilds
the screen the same way. That is also cheaper than sending pictures. Most of
the screen is flat colour and text, and only the changes need to travel.

## The channels (no mcuapp or FPGA change)

**Saturn to STM32: the disk controller's FPGA buffer.** It's an 8 KB dual-port
RAM, tested to 0 errors in millions of transfers, with a command, a sequence tag
and a checksummed trailer.
- Two new commands in mcuusb.bin, beside the disk commands 1–6.
- Saturn OS is single-threaded, so link commands and disk commands never
  overlap.
- The Saturn writes at about 2.8 MB/s (bus limit). This is not the bottleneck.

| Cmd | Name | What it does |
|---|---|---|
| 7 | LINK SEND | The Saturn fills half the buffer (up to 3.5 KB of messages) plus a trailer. The STM32 checks the sum and passes the bytes to the USB link as one framed packet with a CRC32. If no PC is reading, it is dropped (never waits). |
| 8 | LINK POLL | The STM32 answers with whatever the PC has sent since the last poll (pointer, buttons, keys, commands) in the buffer, or "nothing". Saturn OS asks once per frame: about 0.15 ms. |

**STM32 to PC:** the existing CDC-ACM link and framing:
- A new reply type next to `SLR1`.
- PC-to-board packets use the existing `02 'S' 'L'` prefix with a new command
  letter.
- printk text is already held back while binary data is sent. During a remote
  session, the text goes inside the stream as a "log" message instead, so it
  isn't lost.

**Expected speed:**
- USB bulk at 64-byte packets: roughly 0.5–1 MB/s. To be measured in R1;
  U2's file reads managed 300–600 KB/s with smaller transfers.

**Module size:**
- mcuusb.bin (os141) is 28.5 KB of its 32 KB region.
- Commands 7 and 8 need well under 2 KB, with no new buffers: the FPGA buffer
  is the staging area and it is streamed out in 64-byte packets.

## Messages (Saturn to PC)

Each message is a type byte, a length and the data:

| Type | Content | When |
|---|---|---|
| HELLO | screen size (320/352 × 224/240), OS version, palette of text colours | start of a session, after a screen-mode restart |
| FONT | the 8×8 font Saturn OS draws text with (from VDP2 VRAM, 2–3 KB) | once per session |
| TEXT | rows that changed: `row, col, len, chars + colours` | when `text_end()` finds changed rows (it already compares against `txt_old`) |
| TILES | changed 8×8 tiles of NBG1 (raw, or run-length coded), with their tile numbers | after a redraw (see below) |
| SPRITE | an image by id (RGB555, w × h) | the first time a sprite id is drawn: icons, covers, frames |
| DRAW | this frame's sprite list: `id, x, y, z` | each frame it changes (the pointer is drawn by the viewer itself) |
| POINTER | x, y | each frame it moves |
| STATE | DESKTOP / GAME RUNNING / RESTARTING | on change |
| LOG | printk text | as it comes |

**Finding changed NBG1 tiles:**
- Saturn OS redraws the whole NBG1 layer when something changes (`draw_frames`).
- After each redraw, it compares the visible part (up to 352 × 240) against a
  shadow copy in cart RAM, 8×8 tile by tile, and sends only the tiles that
  differ.
- The shadow copy is 170 KB; there are 12 MB free.
- Typical changes:

  | Action | Changed data |
  |---|---|
  | Pointer moving | nothing in NBG1 |
  | Opening a menu | about 5 KB |
  | Scrolling a file list | text only |
  | Dragging a window one step | about 20–60 KB |
  | The whole screen (new backdrop, first frame) | about 170 KB, or much less run-length coded |

- The compare costs a few ms of Saturn time, only on frames that redraw.
- **Flow control:** if the link is behind, Saturn OS sends only the newest
  state. Changed tiles are marked and sent when there is room, so the picture
  catches up and the desktop never slows down waiting for the PC.

## Messages (PC to Saturn), carried by LINK POLL

| Type | Content |
|---|---|
| POINTER | absolute x, y in Saturn pixels |
| BUTTONS | A, B, C, START, L, R, d-pad: a held-down bit mask |
| KEY | a typed character (queued; for the rename keyboard later) |
| COMMAND | `start game N`, `mount game N`, `open PATH`, `screenshot`, `bye` |

**Saturn OS changes:**
- `move_pointer()` takes a remote POINTER as an absolute position.
- Every `jo_is_input_key_down/pressed` call in main.c goes through a small
  helper that ORs in the remote buttons, so menus, requesters, drags and B-stop
  all work remotely with no new logic.
- Remote input is only listened to while a viewer is connected (it sends HELLO
  first).
- A Settings switch, SYSTEM > PC REMOTE (on/off, default on), turns the whole
  thing off.

## The PC viewer: `tools/saturn_os/sarview.py`

- **Python 3 with tkinter.** Both come with Python, so nothing to download. It
  reuses sarlink.py's COM-port code (ctypes, no pyserial).
- **Display:** a 352 × 240 picture, scaled ×2 (×3 optional). It applies TILES
  to a backdrop image, draws the TEXT cells with the received font, draws the
  sprites from DRAW, and draws the pointer last.
- **Mouse:** moving over the window moves the Saturn's pointer. Left button is
  A; right button is B.
- **Keyboard:**

  | PC key | Saturn |
  |---|---|
  | Arrows | d-pad |
  | Enter | A |
  | Esc | B |
  | Tab | START |
  | Page Up / Page Down | L / R |
  | Typed characters | KEY |

- **Extras:** a screenshot button saves a PNG (Tk 8.6 writes PNG). A status bar
  shows link speed, frames per second and "GAME RUNNING".
- **Start it with:** `python sarview.py COM6`

## Stages (each needs your OK; card copies only on "Copy ...")

**R1: the channel and PC input**
- Builds:
  - mcuusb.bin: commands 7 and 8, and the PC packet type.
  - saroo_dev.h 14: `saroo_link_send()`, `saroo_link_poll()`.
  - Saturn OS 1.13: polls each frame and merges remote input; HELLO, POINTER,
    STATE.
  - sarview.py: a blank window that drives the pointer and buttons, and shows
    the pointer position.
- Tests:
  - Drive the desktop from the PC: open windows, menus, copy a file, and press
    B to stop a copy.
  - Measure link speed with a test burst.
  - Regression: HDTest 2.3, all 11 pass. Disk speed is unchanged.
  - With the cable out, and with an old mcuusb.bin, Saturn OS behaves as 1.12.

**R2: the screen mirror**
- Built as os148 (Saturn OS 1.14). Changed tiles are found by hashing the
  window layer's tiles in VDP2 VRAM, a few rows a frame (1.5 ms at most),
  instead of comparing against a 170 KB shadow copy; one piece a frame at
  most, so a full screen takes about a second.
- Builds: FONT, TEXT, TILES (raw), SPRITE, DRAW in Saturn OS; rendering in
  sarview.py.
- Tests:
  - The viewer matches the TV on every window, menu, requester and screen
    mode.
  - The backdrop on and off.
  - Games drawer covers.
  - Dragging a window.
  - Frame rate and Saturn frame time with and without a viewer (the desktop
    must not slow down).

**R3: speed and extras**
- Built as os149 (Saturn OS 1.15; mcuusb.bin unchanged from os147): run-length
  tiles (a flat screen in 6 pieces instead of 49), the viewer's GAMES list
  with START and MOUNT, Saturn OS's log lines in the log panel, and SYSTEM >
  PC REMOTE (USB). Screenshots came in R2. "Open a file" was left out: a path
  doesn't fit LINK POLL's 4-byte argument without a module change.
- Builds: run-length coded tiles, COMMAND (start or mount a game, open a file),
  screenshots, the LOG panel, and the Settings switch.
- Tests: a full-screen update time, commands, and a session left running for
  an hour.

**Later, optional:** the debugger's U3b/U3c (stop, step and memory view of a
game from the PC) use the same packet route. The rename keyboard can take KEY.

## Risks and open questions

- **USB throughput** is the unknown. If it's nearer 300 KB/s, window drags will
  show a short lag in the viewer (not on the TV); run-length coding in R3 helps.
- **The disk controller channel is shared:**
  - Link commands use the same buffer halves as disk reads and writes, one at a
    time.
  - HDTest's back-to-back and gap tests are rerun in R1 to prove disk traffic
    is unaffected.
- **Font:** reading jo's font out of VDP2 VRAM must be confirmed. The fallback
  is to send it from the kernel's font data.
- **Remote input is as powerful as the pad.** It is local only (USB cable,
  nothing on the network) and can be turned off in Settings.
- **USB ID:** testing uses ST's 0483:5740, as now. Choose a proper VID/PID
  before any public release.

## Card changes per stage

| Stage | Files |
|---|---|
| R1 | `mcuusb.bin` (with `ssfirm.bin` and `mcuapp.bin` unchanged, as always), KERNEL.BIN 1.13 in DISK.VHD |
| R2 | KERNEL.BIN 1.14 |
| R3 | KERNEL.BIN 1.15, perhaps `mcuusb.bin` |

`mcuapp.bin`, `ssfirm.bin`, the FPGA and the boot loader stay as phase 6.3
throughout.

Related: `Firm_MCU/USB-LINK-PLAN.md` (U1–U3), `FPGA/HARD-DISK-PLAN.md` (the
disk controller and its buffer).
