# USB link for the SAROO (mcuapp) — plan

Status (2026-12-07): **U1 works on hardware** (os119).
- Windows showed "USB Serial Device (COM6)", USB\VID_0483&PID_5740, so D+ and D- are proven.
- Opening the port gave the queued boot log (4344 chars).
- Enter gave `stm32>`, and typed text echoed back.
- The ring keeps the oldest 4 KB and drops newer output until the port is opened, so the log stops mid-line.
  A later choice: keep the newest output instead.
- Not yet checked: the game, CD audio and save regression with the cable in and out.
- `USB/usb_cdc.c` is the driver. Build it with `USB/build_usb.ps1`, which writes `USB/out/mcuusb.bin`
  (6716 bytes: 2.1 KB code, 4.4 KB of initialised ring buffers).
- mcuapp hooks are marked `[USB_LINK]`, in printk.c, uart4.c, saturn_main.c, main.h and inc/usb_api.h.
  mcuapp is 65,448 bytes, so 88 bytes of ITCM are left.
- Load order: saturn_config reads the file first, which queues the boot log. It calls start()
  last, after the bootrom and the tasks are set up.
- On the card: `O:\SAROO\mcuusb.bin` sits next to mcuapp.bin. It's a plain file, not in DISK.VHD.
Hardware: J1 micro-USB fitted by the user on the 1.66 board. D7 left out, so
VBUS goes nowhere and the PC's 5 V can't reach the board. GND checked to J2
pin 5, no shorts. D+ and D- not yet proven: the first COM port proves them.
The board is powered only by the Saturn, so the link exists only while the
console is on.

## What is already in place (found in the source)

- **The bootloader (in STM32 flash, not changed by this plan) already sets up USB:**
  - `system_init.c` (BOOT): enables the USB regulator (`PWR->CR3 |= 0x03000000`)
    and HSI48, and selects HSI48 as the USB clock (`D2CCIP2R = 0x00300000`).
  - `main.c device_init` (BOOT): enables the OTG2_FS clock (`AHB1ENR` bit 27).
    PA10, PA11 and PA12 are already alternate function 10 (OTG_FS ID/DM/DP).
  - The app starts without a reset, so all of this is still set when mcuapp runs.
    mcuapp will set the pins and clocks again anyway (cheap and safe).
- teeny_usb headers are in `inc/`, but only the headers. `board_config.h` says
  `NO_DEVICE`, so tpunix seems to have planned USB host (a USB disk), not device.
  No USB source code exists in the tree.
- printk goes through `uart4_puts`. The shell reads with `_getc` (it polls
  UART4 every 20 ms). XMODEM (`tiny_xm.c`) uses `_getc_tmout`.

## The main constraint: ITCM is full

`Objects\ssmaster.map` (SAROO-mcu-build, 2026-12-07): load image 0xFF08 + 8
bytes of 0x10000. **About 250 bytes are free.** The bootloader loads
`mcuapp.bin` into ITCM (64 KB at 0x00000000) and can't load more than that.
A USB stack is about 2-4 KB, so it can't go in ITCM.

**Plan: a second file, `mcuusb.bin`, that runs from D2 SRAM.**
- RAM in use today:
  - AXI SRAM 0x24000000-0x2407FFFF: SD and CD buffers. Full.
  - SRAM4 0x38000000: cover header. Full.
  - D2 SRAM: 0x30000000 is the UART queue (4 KB). 0x30002000-0x300145FF is
    32 CD audio buffers.
- **0x30040000-0x30047FFF (SRAM3, 32 KB) is unused.** USB code and buffers go
  there. `ABUF_BASE 0x30020000` is defined but unused. Check again before building.
- Keil scatter file gets a second load region:
  `LR_USB 0x30040000 0x8000 { ER_USB +0 { usb_cdc.o (+RO +RW +ZI) } }`.
  `fromelf --bin` then writes one file per load region. The AfterMake step
  (now `fromelf --bin -o "mcuapp.bin"`) changes to write both files and rename
  them to `mcuapp.bin` and `mcuusb.bin`.
  - Check in the map file that the start-up code doesn't zero or copy anything
    into ER_USB at boot, and that calls between the two regions get long-branch
    veneers.
- In mcuapp (ITCM), only a small part is added, about 150-250 bytes:
  1. In `saturn_config()`: open `/SAROO/mcuusb.bin`, read it to 0x30040000,
     check the header (magic + a build ID that must match mcuapp's own), then
     call its `usb_start()`.
     - If the file is missing or doesn't match, USB stays off and everything
       works as it does today.
  2. In printk: `if (usb_puts) usb_puts(buf);` so the log also goes to USB.
  3. In `_getc` / `_getc_tmout`: also take a byte from USB if one is waiting.
  - If that doesn't fit in about 250 bytes, compile one more small file with
    minsize, as was done for cdstate.c. Whole-project -Oz frees 5.7 KB, but it
    changes code generation everywhere. Keep that as a last resort.

## USB device design (in mcuusb.bin)

- **Own minimal CDC-ACM ("virtual COM port") driver for OTG2_FS** (the
  Synopsys DWC2 core at 0x40080000). Written for this project, with no
  third-party stack, so nothing needs downloading or licensing, and the size is
  known.
  - About 1.5-2.5 KB code.
  - Endpoints: EP0 control, EP1 IN interrupt (notifications), EP2 IN/OUT bulk,
    64-byte packets.
- **Windows 10/11 needs no driver:** the built-in usbser.sys binds to the CDC
  class. VID/PID for testing: ST's 0483:5740 (its virtual COM port ID). Before
  any public release, pick an ID you're allowed to use (pid.codes gives free
  PIDs to open-source projects).
- **Clock:** HSI48 is not accurate enough for USB on its own. Turn on CRS
  (`APB1HENR` CRSEN) synced to the USB start-of-frame, so HSI48 locks to the PC.
  The SYNCSRC value comes from RM0433 when building.
- **VBUS isn't wired:** turn off VBUS sensing (`GCCFG` VBDEN = 0) and force
  "B-session valid" (`GOTGCTL` BVALOEN | BVALOVAL). Force device mode
  (`GUSBCFG` FDMOD). The PC sees the board when D+ pull-up turns on (`DCTL`
  SDIS = 0).
- **Interrupt priority: the lowest in the system (15).** The CD interrupt
  (EXTI1), TIM6, SDIO (6) and the audio DMA all run first, so USB can't delay
  CD emulation.
- **Never block:** RX and TX are ring buffers in SRAM3. If no PC is connected,
  or the PC stops reading, output is dropped. printk must never wait on USB.

## Stages (each needs your OK, and goes to the card only on "Copy ...")

**U1: a COM port with the existing shell and log**
- What it gives: Device Manager shows a COM port while the Saturn is on. A
  terminal (PuTTY, or a small Python script) shows the boot log and printk
  output, and the shell commands work as they do on J2.
- Tests:
  - It enumerates. This proves D+/D- and the clock.
  - The shell echoes.
  - Unplug and replug while a game runs.
  - Regression with the cable in and with it out: Metal Slug with the
    debugger, a CD audio track, a save, the menu covers.
  - Without `mcuusb.bin` on the card, everything behaves as today.
- Card changes: `mcuapp.bin` and `mcuusb.bin`. The Saturn-side API is unchanged,
  but `ssfirm.bin` is still copied with it as a pair, as always.

**U2: files over USB (e.g. DEBUG.LOG without taking the card out)**
- A shell command such as `get <path>` that sends length + data + CRC, plus a PC
  script that saves it.
- Catch: FatFS is built with `FF_FS_REENTRANT 0`. Reading the SD from the shell
  while `disk_task` streams a CD image could corrupt FatFS state. Either add a
  lock around FatFS use, or allow `get` only when no disc image is in use. Decide
  in U2.
- Writing to the card from the PC (e.g. KERNEL.BIN into DISK.VHD) comes later.
  It's a bigger risk, so it gets its own decision.

**U3: debugger link**
- The Saturn debugger sends its log and stop reports live through the SS_CMD
  mailbox. The STM32 forwards them to USB, and a PC tool shows them. Later the PC
  could send commands back (stop, read memory).
- Needs a new SSCMD plus Saturn-side debugger code, so `ssfirm.bin` and the
  debugger change too.
- Full-speed USB gives roughly 500-900 KB/s in practice.

## Open questions before U1
1. Is SRAM3 0x30040000 truly free in the build that's on the card? Check with
   the map file and a grep for 0x3004 when building.
2. The exact size of the ITCM additions. Measure them; if they're over 250 bytes,
   use per-file minsize.
3. Keil: does the MDK Community build accept the custom scatter file and the
   two-file fromelf step? Command-line build:
   `UV4.exe -b ssmaster.uvprojx -t App`.

## U2 design: reading files over USB (WORKS on hardware, os120, 2026-12-07)

Hardware results (os120, COM6):
- **ping:** API 2, build 20261207.
- **ls /SAROO:** lists every file.
- **get:** ssfirm.bin (484,246 bytes) at 296 KB/s and mcuusb.bin both match the
  os120 copies by hash. saroo.log ran at 282 KB/s.
- **vhdls:** works. **vhdget DEBUG.LOG:** 7,799 bytes, identical to the copy read
  from the card after the 1.00 test.
- **Shell:** still answers afterwards.
- **Found:** mcuapp's RTX tick is 100 Hz (10 ms), not 1 ms. That made the
  uptime count 10× slow, so the 10 s wait was really about 100 s, and the
  "PC stopped reading" timeout was 20 s. Fixed in os121 (mcuusb 99D1B66E,
  `TICK_MS`); mcuapp is unchanged.
- **During gameplay (os121):** Metal Slug with the debugger and CD music. Nine
  fetches of ssfirm.bin, about 4.4 MB at 313 KB/s, all matched by hash. The
  last six ran without a break for 11 s. **No stutter** in picture or music
  (the user watched). The uptime is now correct too. U2 is done.

As built:
- **mcuusb.bin:** 17,576 bytes. That's 4.2 KB code; the rest is buffers,
  including a 3 KB stack, a 4 KB chunk buffer and the CRC table.
- **mcuapp:** 65,504 bytes, so **32 bytes of ITCM are left**. Anything more in
  mcuapp needs per-file minsize first.
- **PING:** reports API 2, link version 1, mcuapp's build date and about how
  long USB has been up. sarlink.py waits until that's 10 s.
- **No STAT through f_stat:** it isn't linked in mcuapp and would cost ITCM.
  STAT opens the file and reads its size instead.
- **PC tool:** `tools/saturn_os/sarlink.py` (ping, ls, get, vhdls, vhdget).
  Tested offline against a fake board, with replies split into random pieces,
  log text around them, a VHD FAT read and a damaged byte, which the CRC caught.

Goal: get files off the SD card from the PC while the SAROO runs, without
moving the card.
- **Plain files:** e.g. `/SAROO/saroo.log`, save files.
- **Files inside DISK.VHD:** e.g. DEBUG.LOG.
- **Read-only.** U2 never writes to the card.

### What the code says
- **FatFS is not reentrant** (`FF_FS_REENTRANT 0`). It is also built with
  `FF_FS_TINY 1`, so every open file shares the one sector buffer in the FATFS
  object. Two threads inside FatFS at once can corrupt that shared buffer. If the
  other thread is writing, the card itself can be damaged.
- **`fs_lock()` / `fs_unlock()` (saturn_main.c) exist already** and are used by
  everything that runs while a game plays:
  - the disk task's disc-image reads (saturn_main.c:251);
  - the Saturn's file calls (ssblock.c, including the debugger's DEBUG.LOG
    writes to DISK.VHD);
  - saves and memory cards (saturn_utils.c);
  - CD state (cdstate.c).
- **Still unlocked:** the subcode read (saturn_main.c:226), the disc mount
  (cdimg.c), cover reads (saturn_utils.c:845/1011) and the save files' first
  creation at boot. All of these happen at boot, in the menu or at a disc load.
- **ITCM:** 88 bytes free. `printk`/`_getc` hooks already use the rest.
- **PC side:**
  - pyserial isn't installed, and installing it would be a download. Python can
    open `\\.\COM6` directly and set timeouts with ctypes. No new packages.
  - `tools/saturn_os/mkdisk.py` already reads DISK.VHD's FAT (`ls`), so its
    reader can be reused over USB.

### Design
1. **Board services table (mcuapp, about 50 bytes of ITCM).** mcuapp passes a
   const table to `start()`: f_open, f_read, f_lseek, f_close, f_stat, f_opendir,
   f_readdir, fs_lock, fs_unlock, osThreadNew, osDelay. All the file and thread
   code lives in mcuusb.bin.
   - API version goes to **2**. The os119 mcuapp only accepts version 1, so a
     new mcuusb.bin with the old mcuapp stays off, and the old mcuusb.bin with
     the new mcuapp stays off too. Mismatched pairs are harmless.
2. **Worker thread in mcuusb.bin.** Priority BelowNormal, so CD, disk and
   Saturn command threads come first. It runs on its own 2 KB stack in SRAM3
   and polls for a command every 5 ms.
3. **Every FatFS call takes `fs_lock`, one chunk at a time:**
   - reads of at most 4 KB per chunk;
   - `osDelay(1)` between chunks, so the disk task never waits long for the
     lock;
   - a 4 KB read holds the lock for about 1-2 ms. The disk task streams a 2x CD
     at about 300 KB/s and has many sectors of buffer, so it should be
     unaffected. The regression test checks this.
4. **Unlocked paths (boot, menu, disc load):** the PC tool refuses to start a
   transfer in the first 10 s after power-on. Beyond that, don't fetch while a
   disc is being mounted or covers are scrolling. Reads can't damage the card on
   their own. The risk is a concurrent unlocked writer, and only the boot-time
   save creation is one. If this proves too loose, add fs_lock to those paths
   (more ITCM, per-file minsize).
5. **Protocol (binary, alongside the text shell):**
   - **PC to board:** one USB packet (at most 64 bytes):
     `02 'S' 'L' cmd tag` + u32 offset + u32 length + zero-terminated path.
     The USB interrupt recognises packets starting `02 'S' 'L'` and gives them
     to the worker. All other bytes go to the shell as now.
   - **Board to PC:** `'SLR1' cmd tag status u32 len` + `len` raw bytes + CRC32.
   - **While a reply is being sent, printk text is held back** (dropped, and the
     count is reported), so it can't interleave with the binary data. Transfers
     take seconds, so little is lost. The PC tool skips text until it sees
     `SLR1`.
   - **Commands:** PING (versions), STAT (size, date), LIST (directory entries),
     READ (byte range of a file).
6. **PC tool `tools/saturn_os/sarlink.py`:**
   - `sarlink.py COM6 ls /SAROO`
   - `sarlink.py COM6 get /SAROO/saroo.log out.log`
   - `sarlink.py COM6 vhdget DEBUG.LOG out.log`: reads DISK.VHD's boot sector,
     FAT and directory in ranges through READ, using mkdisk.py's FAT code, then
     the file's clusters. So DEBUG.LOG comes off without the card leaving the
     Saturn.
   - It checks the CRC32 of every reply.
   - **Caution:** if the debugger is writing DEBUG.LOG at that moment, the copy
     may be torn. Fetch after a stop.

### Size and speed estimates
- mcuusb.bin grows by about 2 KB of code, plus a 2 KB stack and a 4 KB chunk
  buffer. That's well inside SRAM3's 32 KB.
- Speed is about 300-600 KB/s, limited by our 256-byte transfers and the 4 KB
  locked chunks. A 1 MB DEBUG.LOG takes about 2-3 s.

### Tests
- ping/ls/get on a plain file, compared with the card's copy by hash.
- vhdget DEBUG.LOG, compared with `fatread.py` after the card is back in the PC.
- **While Metal Slug plays with CD audio:** fetch a 1 MB file. The game, music
  and video must not stutter.
- Unplug the cable during a transfer. The board must carry on, and printk must
  come back.

### Card changes
`mcuapp.bin` (services table, API 2) and `mcuusb.bin`. `ssfirm.bin` and
KERNEL.BIN are unchanged, but ssfirm is still copied with mcuapp as a pair.

Related: `FPGA/JTAG-LINK-PLAN.md` (a JTAG route to SDRAM, kept as an option).
