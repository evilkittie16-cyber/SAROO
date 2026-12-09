SAROO saturn-owned-sdram phase 6.3 - full update (unofficial, experimental)
==========================================================================
Source: https://github.com/evilkittie16-cyber/SAROO  branch saturn-owned-sdram
Based on tpunix/SAROO (GPL-3.0). Tested on ONE console with a SAROO board
marked 1.66 (64 MB SDRAM, AA24 routed). Use at your own risk.

What's new in 6.3
-----------------
Saturn OS 1.12: copy and move files on the hard disk. Only KERNEL.BIN (and
the fresh DISK.VHD) change; the firmware and FPGA are the same as 6.2.

- DISK menu COPY, CUT and PASTE. Pick a file with COPY or CUT, open another
  folder and PASTE. CUT + PASTE moves a file or a folder (instantly, not
  into itself); COPY + PASTE copies a file, with its progress in the status
  line (B stops it and removes the part copied).
- Nothing is overwritten: a copy into a folder that has a file of that name
  becomes NAME_2.EXT (_3 ...); a move onto a taken name is refused.
- The Hard Disk window shows what PASTE would put there, and its free space
  is read again after a copy, delete or new folder.
- Updating from 6.2: put the new KERNEL.BIN into DISK.VHD. From 6 or 6.1:
  also the three .bin files. No FPGA update needed if you have phase 6's.

What's new in 6.2
-----------------
Faster hard disk writes: a new mcuusb.bin and Saturn OS 1.11. The FPGA,
ssfirm.bin and mcuapp.bin are still the same as phase 6.

- Overlapped writes: the Saturn fills one half of the controller's buffer
  while the STM32 checks and writes the other half to the card.
- The STM32 copies a write out of the FPGA buffer once (checking it as it
  goes) and compares the card's read-back against that copy.
- 64 sectors in 26.3 ms instead of 36 ms (about 1.4x). Every write is still
  checked before it reaches the card and read back afterwards. The SD card
  itself sometimes pauses for its own housekeeping, so the odd write takes
  longer.
- Saturn OS 1.11: 1.10 built with saroo_dev.h 13. With an older mcuusb.bin
  it writes as 1.10 did.
- saroo_dev.h 13 and SAROO-HDTest 2.3 (overlapped writes timed against the
  old way, both checked by file reads).
- mcuusb.bin is now 28.6 KB (a 7.5 KB staging buffer stored in the file).
- Updating from phase 6 or 6.1: copy the new mcuusb.bin (with the other two
  .bin files, as always) and put the new KERNEL.BIN into DISK.VHD. No FPGA
  update needed if you already have phase 6's.

What's new in 6.1
-----------------
Faster hard disk reads: a new mcuusb.bin and Saturn OS 1.10. The FPGA,
ssfirm.bin and mcuapp.bin are the same as phase 6.

- Overlapped reads: the STM32 fills one half of the controller's 8 KB
  buffer while the Saturn copies out the other half. 64 sectors in 13.0 ms
  instead of 20.9 ms (1.6x), 16 sectors in 3.9 ms instead of 5.2 ms.
  Single sectors are unchanged (0.58 ms). Reads are now limited by the
  cartridge bus itself.
- Saturn OS 1.10: phase 6's 1.09 built with saroo_dev.h 12. With an older
  mcuusb.bin it reads as 1.09 did.
- saroo_dev.h 12 and SAROO-HDTest 2.1 (overlapped reads timed against the
  old path and compared word by word).
- (6.1 shipped mcuusb.bin and KERNEL.BIN 1.10 for this; 6.2's replace them.)

What's new since 5.2 (phase 6)
------------------------------
All four files change: the FPGA (SSMaster.rbf), ssfirm.bin, mcuapp.bin, and
a new STM32 extension module, mcuusb.bin.

- Hard disk controller in the FPGA: the Saturn reads and writes DISK.VHD
  through 512-byte disk registers and an 8 KB buffer (0x25807040,
  0x25804000) instead of the CD channel. About twice as fast as the file
  calls (16 sectors in 5.3 ms instead of 10.5 ms), and the disk works while
  the CD channel is busy or the console's own CD drive is on. Every
  transfer is checked end to end (tagged commands, a checksum trailer both
  ways, card writes read back). Needs DISK.VHD stored in one piece on the
  card (see the Saturn OS notes).
- FPGA fixes: the STM32's address latch goes through a synchroniser (from
  tpunix/SAROO aaf0988), and a Saturn read of a SAROO register now holds
  its value for the whole bus cycle (the 1 us timer and the disk status
  could read with old and new bits mixed, about 200 reads in a million).
- Saturn OS 1.09 (was 0.14): menus, requesters and gadgets, settings in
  tabs, a game debugger with save states, return to the desktop from a
  game. See saturn_os/README.txt.
- Firmware API level 5 (debugger hook) and level 6 (the SAROO CD drive's
  state saved and restored, for save states).
- USB link (mcuusb.bin): with a micro-USB socket fitted at J1 (and D7 left
  out, so the PC's 5 V can't reach the board) the SAROO shows up on a
  Windows PC as a serial port: boot log, reading SD card files, live
  debugger text. saturn_os/sarlink.py is the PC tool. Boards without the
  socket: nothing changes.
- Homebrew header saroo_dev.h 13 (fast disk path, overlapped reads and
  writes, checks), SAROO-HDTest 2.3.

Without autoboot.txt the SAROO starts its own menu as before. Game CD reads
are not changed: CD emulation timing, sector_delay / play_delay in
saroocfg.txt and the per-game patches work as before.

What's inside
-------------
SAROO/update/SSMaster.rbf  FPGA (as phase 6: hard disk controller, read hold,
                           ALE)
SAROO/ssfirm.bin           Saturn firmware (API level 6)
SAROO/mcuapp.bin           STM32 firmware
SAROO/mcuusb.bin           STM32 extension module: USB link + hard disk (new)
SAROO/BIN/BOOT@200000.BIN  the Saturn OS boot loader (same as 5.2)
saturn_os/                 DISK.VHD (a new, empty 2 GB disk with the OS),
                           KERNEL.BIN, autoboot.txt, mkdisk.py, sarlink.py,
                           README.txt, DEBUGGER.txt
homebrew/saroo_dev.h       the homebrew header, version 13 (public domain)
homebrew/SAROO-HDTest/     hard disk controller test disc 2.3
Test disc: put game.cue + game.bin in a folder under /SAROO/ISO/ and start
it from the menu.

SHA-256
  SSMaster.rbf     7628A434BC30C2B3BCC02D1CAC253EDA807F29CC9BDBB4CB13195ACF77993D53
  ssfirm.bin       E999B924CB3455CAC2D678E945B0DB074D0E67D747A1717340351712AC8A0DC4
  mcuapp.bin       965848E3F7BB4AA1A75E5080DF8C0212CF52DA2EDEBF3B8CA869B27901239188
  mcuusb.bin       96C6421A5867EBE10A76D5EBDB22018CD316D08E79C3B523A27E4E23121FA68E
  BOOT@200000.BIN  4B290F27F79A9AEF85BCCA2A68617F565F29DB302FBFA7C4105998F9DC7F0D65
  KERNEL.BIN       1F068E51BCD91C3D17B57E3F09E059A98A9F747379CFA54BC5BD1D472B48FEA3
  DISK.VHD         7466140CED7A65F19118CC2A97963203F5C670C1FAF6570A3E8A05352B35722F

Before you start
----------------
1. Back up your whole /SAROO folder, especially SS_SAVE.BIN and SS_MEMS.BIN
   (saves), DISK.VHD, and your current ssfirm.bin, mcuapp.bin, saroocfg.txt
   and SSMaster.rbf (if you still have it: you need it to go back).
2. Keep the official v0.9 release (github.com/tpunix/SAROO/releases) for
   going back.

WARNING - FPGA update: SSMaster.rbf in /SAROO/update/ is written to the FPGA
configuration flash with no verify and no fallback. A bad or interrupted
update means opening the cart and using JTAG on the unpopulated pads.
ssfirm.bin, mcuapp.bin and mcuusb.bin are only loaded from the SD card at
every power-up: changing them is a file swap and safe to undo.

Installing
----------
1. Copy SAROO/ssfirm.bin, SAROO/mcuapp.bin and SAROO/mcuusb.bin to /SAROO/
   on the SD card (all three; they belong together). Do NOT copy your old
   saroocfg.txt over anything.
2. Copy SAROO/update/SSMaster.rbf to /SAROO/update/, power on and start the
   FPGA update from the SAROO menu (or set auto_update=1 under [global] in
   saroocfg.txt, and take it out again afterwards). Don't switch off while
   it updates. The file is deleted when it is done.

The Saturn OS (optional):
3. New to the OS: copy SAROO/BIN/BOOT@200000.BIN to /SAROO/BIN/ and
   saturn_os/DISK.VHD to /SAROO/. Updating from 5.2 to 6.2: keep your
   DISK.VHD and put only the new KERNEL.BIN into it (double-click DISK.VHD
   on Windows, copy KERNEL.BIN over the old one, eject).
4. To start the OS at power-on, copy saturn_os/autoboot.txt to /SAROO/.
   Otherwise start BOOT@200000.BIN from the SAROO menu's binary list.

Switch the console off and on. To check the hard disk controller, run
SAROO-HDTest: all 11 tests should pass.

Going back
----------
To phase 6 or 6.1: its mcuusb.bin (with its ssfirm.bin and mcuapp.bin,
which are the same files). Saturn OS 1.12 runs on them too, writing (and on
phase 6 also reading) as before. To 6.2: its KERNEL.BIN (1.11, no COPY).
To phase 5.2: its ssfirm.bin, mcuapp.bin AND SSMaster.rbf (all three), and
delete /SAROO/mcuusb.bin. To stock: the official v0.9 ssfirm.bin and
mcuapp.bin first, then the official SSMaster.rbf. A KERNEL.BIN from this
release must not run with the 5.2 firmware: put 5.2's KERNEL.BIN back into
DISK.VHD as well.

Homebrew API (saroo_dev.h 13)
-----------------------------
API level (saroo_api_level()): -1 none, 0 phase 5, 1 phase 5.1, 4 phase 5.2,
6 phase 6. Everything from 5.2 is still there (see saroo_dev.h for the full
list). New:
  level 5   the game debugger hook (used by the Saturn OS)
  level 6   the SAROO CD drive's state saved and restored (save states)
  saroo_disk_open/read/write   take the FPGA disk path by themselves when
            the controller is there and the image is /SAROO/DISK.VHD stored
            in one piece; otherwise the file calls, as before. Up to 15
            sectors per controller command, checked both ways; three
            retries; the counts are in saroo_hd_* (see the header).
            Header 12: reads over 7 sectors overlap (command 5, the 6.1
            mcuusb.bin; an older one is detected and the old path used).
            Header 13: writes over 7 sectors overlap too (command 6, the
            6.2 mcuusb.bin; detected with a probe that can't write).
  saroo_time_us()  read twice, so an older FPGA's mixed reads are filtered.

Measured on the test board: fast path 1 sector 0.58 ms, 16 sectors 3.9 ms,
64 sectors 13 ms reading (phase 6: 5.3 and 21 ms); 64 sectors 26 ms,
1 sector 1.9 ms writing (each write is read back from the card; phase 6:
36 ms for 64). File calls: about 2.5 MB/s reading, 0.8 MB/s writing.

Memory map (for homebrew)
-------------------------
0x22000000-0x23FFFFFF  CS0: free RAM, 32 MB (16 MB without AA24; the upper
                       16 MB needs a board that routes AA24 and ROMCTL, see
                       README_SEGA_ABUS.md in the repository).
                       0x22000000-0x22000FFF holds the cart header copy and
                       0x02000F00 (branch + the function table saroo_dev.h
                       uses). Overwrite it only if you use neither the
                       table nor reset.
0x24000000-0x24FEFFFF  CS1: the SAROO's own (firmware, saves) - never use
0x24FF0000-0x24FFFFFF  CS1: cart ID (read-only)
0x25804000-0x25805FFF  hard disk buffer (8 KB); registers 0x25807040-7F
While the SAROO menu runs it uses low work RAM 0x002C0000-0x002FFFFF and high
work RAM 0x060C0000-0x060E0400 (a game started from it may use both freely).

Test results (one console, 2026-12-09)
--------------------------------------
- Phase 6.3: Saturn OS 1.12 boots; COPY + PASTE (into another folder and
  into the same one, as NAME_2), stopping a copy with B, and CUT + PASTE
  all work on DISK.VHD.
- Phase 6.2: SAROO-HDTest 2.3, 10 runs in a row, all 11 tests pass; the
  64-sector writes (overlapped and the old way) checked by file reads and
  the gap put back in every run; a bad write refused. Saturn OS 1.11 boots,
  saves its settings and makes folders on DISK.VHD.
- Phase 6.1: SAROO-HDTest 2.1, 11 runs in a row, all 11 tests pass; the
  64-sector overlapped read matched the old path word for word in every
  run (also 10 runs of HDTest 1.9 and 10 of 2.0 with the same module).
  Saturn OS 1.10 boots from DISK.VHD. The FPGA, ssfirm.bin and mcuapp.bin
  are phase 6's, tested as below.
- Hard disk controller: SAROO-HDTest 1.6, 11 runs in a row, all 11 tests
  pass (fast vs file compare over the disk, VHD footer, gap writes put
  back, bounds, the console's CD drive on, 3000 back-to-back reads on each
  protocol, a bad write refused); 1 million raw timer reads with no mixed
  value (the old FPGA: 401 bad steps).
- Saturn OS 1.09 on it: boots from DISK.VHD, games started from the drawer
  and back to the desktop (also with the debugger), CD audio from the
  SAROO drive; DISK.VHD checked afterwards (both FATs equal, every file's
  clusters match its size).
- Tested during development on the same board, with earlier builds of
  this firmware: debugger stops, save and load in a game and from the
  desktop (Metal Slug, with music), the SAROO CD drive's state in states,
  return to the desktop, the USB link (boot log, file reads during play,
  live debugger text). Cotton Boomerang with the debugger fixed in 1.02.
- Not tested: other consoles; boards without AA24 or with 32 MB SDRAM;
  boards without a USB socket at J1 (the USB link then stays off, the rest
  works); the ROM-cart games. Treat as experimental.
