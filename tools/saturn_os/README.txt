Saturn OS 0.14 for the SAROO (unofficial, experimental)
=======================================================
An Amiga Workbench-style desktop for the Sega Saturn that starts from a hard
disk image on the SAROO's SD card: a pointer, windows, the games on the card
as cover icons, a CD drive and CD player, a file manager, and viewers and
players for text, pictures, WAV, MIDI and MOD/S3M music.

Needs the saturn-owned-sdram firmware, phase 5.2 or later (Saturn firmware
API level 4). Older firmware is not supported.

Files
-----
BOOT@200000.BIN  the boot loader: put it in /SAROO/BIN/ on the SD card
DISK.VHD         the hard disk (2 GB, FAT16): put it in /SAROO/
                 It holds KERNEL.BIN (the OS) and README.TXT.
KERNEL.BIN       the OS on its own, to update a disk you already have
autoboot.txt     optional: put it in /SAROO/ to start the OS at power-on
mkdisk.py        PC tool (Python 3): make a new disk, copy files into it

DISK.VHD is a "fixed VHD": on Windows 8 and later, double-click it and it
appears as a drive. Copy files and folders onto it, then eject the drive
(right-click > Eject) before you take the SD card out. Don't copy a new
DISK.VHD over yours: that empties your disk.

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
                    on a window's title bar to drag the window
  B, C (right)      close the front window, or go up a folder
  L, R              turn pages (games, files, tracks)
The box at the left of a title bar closes that window; a click on a window
brings it to the front.

The desktop
-----------
Hard disk   the files on DISK.VHD. [OPEN] (or click twice) opens a file or
            a folder, [DELETE] deletes (click it twice; KERNEL.BIN is
            protected), [NEW DIR] makes a folder.
              .TXT .CFG .LOG .INI   text viewer (the first 16 KB)
              .BMP .TGA             picture viewer: BMP 8/24/32-bit, TGA
                                    16/24/32-bit plain or RLE, up to 5 MB;
                                    [BACKDROP] makes it the desktop picture
              .WAV                  PCM 8 or 16-bit, mono or stereo, any rate
              .MID .MIDI .SMF       MIDI type 0 and 1 on a built-in chiptune
                                    synthesiser (no sound bank needed)
              .MOD .S3M             ProTracker (4-32 channels) and Scream
                                    Tracker 3; up to 2 MB, samples are fitted
                                    into the Saturn's 512 KB of sound RAM
Games       a drawer with a cover icon for every game on the SD card. Click
            a game twice to start it; [MOUNT] puts it in the CD drive
            without starting it (for the CD player or its files). A reset
            during a game comes back to the OS with the drawer open.
CD drive    the disc in the SAROO's drive (a mounted game) or in the
            console's own drive: tracks, play / pause / stop, and [FILES]
            for a data disc's folders and files.
Settings    desktop colour, pointer speed, screen mode (320 or 352 pixels
            wide, 224 or 240 lines: [SAVE] restarts the OS in that mode in
            about a second), backdrop and its style (fit, fill, stretch,
            centre, tile), and how games start:
              RESET  the console resets and the SAROO starts the game, as
                     from its own menu (the safe way)
              FAST   no reset, a few seconds quicker; try it per game
            [SAVE] writes SETTINGS.CFG on the disk.
SAROO       back to the SAROO's own menu.

If a screen mode doesn't suit your TV: hold START at power-on for the SAROO
menu, or open DISK.VHD on a PC and set SCREEN=1 in SETTINGS.CFG
(0 320x224, 1 352x224, 2 320x240, 3 352x240).

Files the OS writes on its disk: SETTINGS.CFG, STATE.CFG (the drawer after
a reset), ICONS.DAT (the cover icon cache), BOOTS.TXT (a boot counter). It logs to /SAROO/saroo.log.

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
- Not yet: XM/IT, MIDI pitch bend, the second CPU, hi-res screen modes.

Building
--------
boot\build.ps1 builds the boot loader. The kernel is a jo engine 2026.1
project (kernel\makefile; jo needs the local changes in jo_patch\); its
game.raw is KERNEL.BIN. kernel\mod.c and kernel\pic.c have PC test switches
(MOD_PC_TEST, PIC_PC_TEST).

Public domain, except FatFs R0.15 (C) ChaN (BSD-style licence, ff.c) and
jo engine (C) Johannes Fetz (BSD licence).
