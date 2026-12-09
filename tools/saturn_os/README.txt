Saturn OS 1.15 for the SAROO (unofficial, experimental)
=======================================================
An Amiga Workbench-style desktop for the Sega Saturn that starts from a hard
disk image on the SAROO's SD card: a pointer, menus and windows, the games
on the card as cover icons, a CD drive and CD player, a file manager,
viewers and players for text, pictures, WAV, MIDI and MOD/S3M music, and a
game debugger with save states.

Needs the saturn-owned-sdram firmware, phase 6 (Saturn firmware API level
6, with mcuapp.bin and mcuusb.bin from the same release). With the phase 6
FPGA the hard disk goes through the FPGA's disk controller; without it, or
without mcuusb.bin, the OS uses the slower file calls by itself.
1.10 reads the disk about 1.6 times faster with the mcuusb.bin from 2026-12-09
(os137) or newer, which fills half of the controller's buffer while the
Saturn copies out the other half; with an older mcuusb.bin it reads as 1.09.
1.11 also writes about 1.4 times faster with the mcuusb.bin from os141 or
newer (the Saturn fills one half while the other is written; every write
is still checked and read back from the card).

Files
-----
BOOT@200000.BIN  the boot loader (in the release's SAROO/BIN/): put it in
                 /SAROO/BIN/ on the SD card
DISK.VHD         the hard disk (2 GB, FAT16): put it in /SAROO/
                 It holds KERNEL.BIN (the OS) and README.TXT.
KERNEL.BIN       the OS on its own, to update a disk you already have
autoboot.txt     optional: put it in /SAROO/ to start the OS at power-on
mkdisk.py        PC tool (Python 3): make a new disk, copy files into it
sarlink.py       PC tool (Python 3, Windows): the USB link (see below)
DEBUGGER.txt     the game debugger and save states in full

DISK.VHD is a "fixed VHD": on Windows 8 and later, double-click it and it
appears as a drive. Copy files and folders onto it, then eject the drive
(right-click > Eject) before you take the SD card out. Don't copy a new
DISK.VHD over yours: that empties your disk.

For the fast disk path DISK.VHD must be stored in one piece on the card.
Copying it onto a card with plenty of free space does that; on a nearly
full or much-edited card it may be split, and the OS then uses the file
calls (slower, otherwise the same).

Starting
--------
From the SAROO menu: open the binary list (/SAROO/BIN) and start
BOOT@200000.BIN. It loads KERNEL.BIN from the disk.

Auto-boot: with /SAROO/autoboot.txt (one line: BOOT@200000.BIN) the OS
starts at every power-on and reset. Hold START at power-on or reset for the
SAROO menu instead. Delete the file to turn auto-boot off.

Controls
--------
The d-pad moves the pointer (a Shuttle Mouse in port 1 works too).
  A (left button)   click to select, click again to open or start; hold it
                    on a title bar to drag a window, on a slider or scroll
                    bar to drag it
  B, C (right)      close the front window or requester, or go up a folder
  L, R              turn pages (games, files, tracks)
  START             open the menu bar (move across the titles to switch
                    menus; B, C or START closes it)
Gadgets: buttons, checkboxes, sliders, scroll bars (arrows repeat while
held, click the track for a page), and cycle gadgets "< value >" (click the
left half to go back, the right half to go forward).

Menus
-----
PROJECT  ABOUT... (version, disk, boot count, API level, screen, cart RAM),
         SAROO MENU...
WINDOW   HARD DISK, GAMES, CD DRIVE, SETTINGS, CLOSE ALL
DISK     OPEN, DELETE..., NEW DIR, PARENT, COPY, CUT, PASTE
DEBUG    DEBUGGER: ON/OFF, STOP AT START: ON/OFF, DEBUG SETTINGS...,
         LAST STOP... (opens DEBUG.LOG), LOAD STATE...
The right end of the menu bar shows the free cart RAM.

The desktop
-----------
Hard disk   the files on DISK.VHD. [OPEN] (or click twice) opens a file or
            a folder, [DELETE] asks first (KERNEL.BIN is protected), [NEW
            DIR] makes a folder.
            COPY or CUT (DISK menu) picks the file; open another folder and
            PASTE puts it there. CUT + PASTE moves a file or a folder; COPY +
            PASTE copies a file (B stops it), as NAME_2.EXT if the folder has
            one of that name already: nothing is overwritten. The window's
            bottom line shows what PASTE would put there.
              .TXT .CFG .LOG .INI   text viewer (the whole file)
              .BMP .TGA             picture viewer: BMP 8/24/32-bit, TGA
                                    16/24/32-bit plain or RLE; [BACKDROP]
                                    makes it the desktop picture
              .WAV                  PCM 8 or 16-bit, mono or stereo, any rate
              .MID .MIDI .SMF       MIDI type 0 and 1 on a built-in chiptune
                                    synthesiser (no sound bank needed)
              .MOD .S3M             ProTracker (4-32 channels) and Scream
                                    Tracker 3; samples are fitted into the
                                    Saturn's 512 KB of sound RAM
            Files are loaded into the cart RAM above the OS (12 MB, or
            28 MB on boards with AA24); a file too big for it says NOT
            ENOUGH FREE MEMORY.
Games       a drawer with a cover icon for every game on the SD card. Click
            a game twice to start it; [MOUNT] puts it in the CD drive
            without starting it (for the CD player or its files).
CD drive    the disc in the SAROO's drive (a mounted game) or in the
            console's own drive: tracks, play / pause / stop, and [FILES]
            for a data disc's folders and files. While the console's drive
            is selected the hard disk is off (settings aren't saved then).
Settings    four tabs, one [SAVE] for all of them (SETTINGS.CFG):
  DESKTOP   COLOUR (blue, teal, grey, black, purple), BACKDROP (set it from
            the picture viewer; OFF), BACKDROP STYLE (fit, fill, stretch,
            centre, tile)
  DISPLAY   SCREEN 320x224, 352x224, 320x240, 352x240 (asks, then restarts
            the OS in that mode in about a second); TV EDGE: FULL, or SAFE
            (keeps the menu bar, icons and windows a row or column in from
            each edge, for TVs that crop)
  SYSTEM    POINTER SPEED (slow, normal, fast), FAST GAME START (no console
            reset; try it per game, off is the safe way), INTERFACE SOUNDS
            (a click for buttons and menus, a chime for requesters), PC
            REMOTE (USB) (1.15; unticked, the OS doesn't listen for sarview.py
            at all)
  DEBUG     GAME DEBUGGER, STOP AT THE GAME'S START (see below)
SAROO       back to the SAROO's own menu (asks first).

After a game the desktop comes back as you left it (windows, folders, the
drawer, the CD track, the open file), whether you leave the game with the
reset button or with the debugger's RETURN TO DESKTOP.

If a screen mode doesn't suit your TV: hold START at power-on for the SAROO
menu, or open DISK.VHD on a PC and set SCREEN=1 in SETTINGS.CFG
(0 320x224, 1 352x224, 2 320x240, 3 352x240).

Game debugger and save states
-----------------------------
Turn on Settings > DEBUG > GAME DEBUGGER (or DEBUG > DEBUGGER in the menu)
and start a game from the Games drawer. It applies to games started from
the OS only.
- The console's reset button stops the game in the debugger instead of
  resetting it; so does a crash, and with STOP AT START the game's first
  instruction.
- The debugger screen: registers, and with L/R the CODE, MEMORY, VDP2 and
  SAVE STATES views. A runs on, B steps one instruction, C sets a
  breakpoint (CODE) or watches writes (MEMORY), X goes to an address, Y
  back to the PC or the stack, Z forces the picture on if the screen is
  black, START twice returns to the desktop without a console reset.
- Save states: four slots per game in /STATE on the SD card. Make the
  /STATE folder once yourself (the SAROO doesn't create folders). In the
  SAVE STATES view: C saves (about 5 seconds, about 4.2 MB), Y twice loads.
  From the desktop: select the game in GAMES, then DEBUG > LOAD STATE...
- A state holds the main CPU, both work RAMs, VDP1, VDP2, the sound chip,
  sound RAM and CPU, the RAM cart, the CD block's buffer and the SAROO CD
  drive's state. Not saved: the second CPU (restarted on load), backup RAM
  (your game saves stay as they are). Games from the console's own CD
  drive can't have their CD state saved.
- The last stop is written to DEBUG.LOG on the disk at the next start
  (DEBUG > LAST STOP...).
DEBUGGER.txt has the whole of it, with the known limits.

USB link
--------
On a board with a USB socket fitted at J1 (and D7 left out, so the PC's
5 V can't reach the board) and mcuusb.bin on the card, the SAROO appears on
a Windows PC as a serial port ("USB Serial Device", no driver needed) while
the Saturn is on. sarlink.py reads from it (read-only):
  python sarlink.py COM6 ping                       firmware and link info
  python sarlink.py COM6 ls /SAROO                  a folder on the card
  python sarlink.py COM6 get /SAROO/saroo.log saroo.log
  python sarlink.py COM6 vhdls                      DISK.VHD's root folder
  python sarlink.py COM6 vhdget DEBUG.LOG DEBUG.LOG a file from DISK.VHD
  python sarlink.py COM6 watch [log.txt]            live text (Ctrl+C)
The debugger's live text needs debug = 8 in /SAROO/saroocfg.txt. Don't
fetch files in the first 10 s after power-on or while a disc is mounting.
Without a socket at J1 nothing changes: the rest works as before.

PC remote (1.13; the picture 1.14; needs the mcuusb.bin from os147 or newer
and the fast disk path): sarview.py opens a window on the PC that shows the
desktop and drives it.
  python sarview.py COM6 [scale]
The mouse over the window moves the pointer; left button A, right B, middle
C; arrows the d-pad, Enter or Z = A, Esc or X = B, C = C, Tab START, Page
Up / Page Down L / R. The status line says PC REMOTE: CONNECTED. The picture
builds up in a moment and then follows the screen; while a game runs it stays
as it was. [GAMES] (1.15) lists the games: START (or a double-click) boots
one, MOUNT puts it in the CD drive. The panel under the picture shows the
board's text in grey and the OS's log lines in green (1.15). [SCREENSHOT]
saves the picture as a PNG, [SPEED TEST] measures the link. Nothing is
written to the card over USB.

Files the OS writes on its disk: SETTINGS.CFG, STATE.CFG (the drawer after
a reset), DESKTOP.CFG (while a game runs), ICONS.DAT (the cover icon
cache), BOOTS.TXT (a boot counter), DEBUG.LOG and BIOSINT.BIN (after a
debugger stop). It logs to /SAROO/saroo.log.

mkdisk.py
---------
  python mkdisk.py create DISK.VHD [--size-mb 2047] [--label "SATURN OS"]
  python mkdisk.py put    DISK.VHD KERNEL.BIN KERNEL.BIN   (add or replace)
  python mkdisk.py ls     DISK.VHD [FOLDER]
put and ls work on the root folder with 8.3 names; use Windows for the rest.

Limits
------
- FAT16, 2 GB at most, 200 entries per folder listed, 400 games.
- Sound: one player at a time (WAV, MIDI or MOD/S3M). Tracker ticks run once
  a frame, so a note can start up to 1/60 s late.
- Not yet: XM/IT, MIDI pitch bend, the second CPU in the debugger, writing
  to the card over USB.

Building
--------
boot\build.ps1 builds the boot loader. The kernel is a jo engine 2026.8
project (kernel\makefile; jo needs the local changes in jo_patch\); its
game.raw is KERNEL.BIN.

Public domain, except FatFs R0.15 (C) ChaN (BSD-style licence, ff.c) and
jo engine (C) Johannes Fetz (BSD licence).
