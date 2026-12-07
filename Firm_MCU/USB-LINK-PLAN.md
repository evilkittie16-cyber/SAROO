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

**U3: debugger link** (detailed design below, "U3 design")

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

## U3 design: live debugger link (planned 2026-12-07; U3a built, os122)

Goal: while a game runs under the Saturn OS debugger, the PC sees what the
debugger sees as it happens, and can then drive a stop. No card moves, and no
reset is needed to read the result.

### What the code says
- **The Saturn already has a text path to the STM32.**
  - The SAROO's resident code `stm32_puts()` (Firm_Saturn/res_util.c) writes the
    string into its mailbox, TMPBUFF (CS1 0x240C7000), and issues `SSCMD_PRINTF`.
    The STM32 printk's it (saturn_main.c:626). Since U1, that also goes to USB.
  - Programs reach it through `saroo_printk` (function table slot 0x3C,
    saroo_dev.h).
  - **So Saturn-to-PC text needs no STM32 or ssfirm change.** It costs one
    command round trip per line, with no timeout in stm32_puts.
- **The debugger doesn't write DEBUG.LOG during the game.** mon records a
  snapshot (snap_t, 0x223BF000). After the reset, the OS's kernel/dbg.c turns it
  into DEBUG.LOG. mon's live notes (`dl_note`) go to saroo.log through file
  calls.
- **The stop screen is a loop in mon.c `ui()`:** draw, wait for VBLANK, read the
  pad. That's the natural place to poll the PC once per frame.
- **The Saturn may never write CS1**, so data to the STM32 must go through the
  resident code: stm32_puts (text, at most 255 characters a call) or the file
  calls. The file calls are refused while a CD transfer is open, which is often
  the case at a stop inside a game. Text is the path that always works.
- **The STM32 can only touch the cart's SDRAM while a Saturn command is
  pending** (the SDRAM lock). So any PC-to-Saturn data must be handed over
  during a Saturn-initiated command, written into the mailbox, which the Saturn
  can read in CS1.
- **ITCM:** 32 bytes free.

### U3a: live text from the debugger (Saturn side only: KERNEL.BIN)
- **mon sends its events as text lines through table slot 0x3C**, each line
  starting `@D `:
  - each `dl_note` (load from the desktop, exceptions, VBLANK notes);
  - at every stop, a summary: game, stop type, PC, SR, PR, GBR, VBR, R0-R15, the
    words around PC, and the store or watch breakpoint hit.
- **Safety rules for each call:**
  - only if `SS_CMD == 0`;
  - never when the stopped PC is in the SAROO's resident code (CS1, or the
    resident range in CS0). It may be inside its own mailbox use.
  - never from the debugger's fast paths (store breakpoints, capture traps):
    only at full entries and stops, which already cost milliseconds;
  - the PC tool doesn't need to be connected: printk output is dropped when
    nobody reads (U1).
- **PC:** `sarlink.py COM6 watch [file]` prints every line live, including the
  STM32's own log, and appends it to a file. It reconnects if the cable or
  Saturn power drops.
- **Cost to the game:** about one command round trip (expect 50-300 µs) per
  line, at stops and notes only. Measure it with saroo_time_us and put it in
  DEBUG.LOG.
- **Card changes:** KERNEL.BIN only. The debugger is built into it.

**Hardware 2026-12-07, os122 + `debug = 8`: WORKS.** Metal Slug booted from
the disc, then the reset button: `watch` showed the whole stop summary (5
`DBG>` lines: reason, game, PC, the other registers, R0-R15, code), lines not
sent 0, among the MCU's own log. No desktop load was done, so no `dl_note`
lines were expected. Cost still not measured.

**Open problem (2026-12-07, os122 + debug = 8, watch running):**
- After that stop, the desktop's games list came up empty. COM6 stayed in
  Windows but didn't answer, and the PC's sarlink process hung in a port
  call. A power cycle cleared it.
- Desktop load of Metal Slug S2: the log shows the whole state file read
  (last: the 4-byte DBGI read at 22:29:40), then nothing at all from the MCU
  for ~3 minutes. Then the game ran. During the run USB was dead again (ping
  hangs, the process can't be killed). The game was playable, but the
  picture stayed wrong: two credit counters (04 and 05) and a seam with
  another scene's backdrop on the left fifth, as if one layer kept a stale
  frame.
- After a power cycle, with no PC program opened since, the games list was
  empty again and a ping hung. So the PC watch is not needed for it.
- With `debug = 8` removed again: the slot 2 desktop load started without the
  long stall, the picture was right at first, then the backdrop went wrong
  and there was no music. A ping during the game still hung. So `debug = 8`
  is not what kills USB; the bad picture/sound is the state load itself
  (slot 2 may be from an older build: retest with a fresh save).
- User found: RETURN TO DESKTOP from the debugger (mon.c quit_to_desktop ->
  os_return, the return without a reset) leaves the games list blank. That
  explains the first blank list (after the reset-button stop). The STM32 is
  never reset there, so it may still be in the game's CD mode when the OS
  asks for the list. A debugger bug of its own, not U3a's.
- Then, after a fresh power cycle, a debugger save in Metal Slug failed
  ("SAVE FAILED: IS THERE A /STATE FOLDER?", the folder is there) and COM6
  had vanished from Windows (device not present). File calls failing, the
  list blank, USB gone while the game runs on from RAM: all fit **the STM32
  crashing (HardFault or similar)** during play. Suspect mcuusb.bin (new since
  os119; os118 and earlier did saves and desktop loads fine). Next: the same
  test with mcuusb.bin renamed away (mcuapp runs without it).
- With mcuusb.bin renamed away (no USB code at all): a debugger save in
  Metal Slug sent the console to the BIOS CD player (the SAROO stopped:
  STM32 crash or reset). So mcuusb.bin is not the cause. Left versus os118
  (saves fine): mcuapp 8C83018D -> E66DE821 (U1/U2 hooks, FPGA_WATCH, ITCM 32
  bytes free) and KERNEL 1.00 -> 1.01. ssfirm is the same (E999B924).
- With os118's mcuapp (8C83018D) + 1.01 kernel: **the save worked.** So
  the fault is in the mcuapp changes since: FPGA_WATCH (f9487d0) or the
  U1/U2 hooks (b970b1d, 266f58f). Every symptom fits a spontaneous **STM32
  restart**: CD player, then later file calls failing, the list blank and USB
  gone (a restarted STM32 loads ssfirm again and waits for a Saturn reset).
  FPGA_WATCH calls NVIC_SystemReset() when ST_CTRL bit 15 (st_lock) reads 0
  twice with the ID reading "SR". st_lock is cleared only by FPGA_NRESET
  (ST_GPIO0, pulsed only at boot), so a false read is the suspect. Next: a
  test mcuapp = today's source with the fpga_watch() call taken out.
- os123 (watch never armed): desktop load of slot 2 gave no music; RETURN
  TO DESKTOP gave a blank list; COM6 still present but a ping hung (no
  STM32 restart this time: it is stuck, or its USB interrupt never runs). So
  the watch is not the whole story. Not yet known whether os118's mcuapp
  does the same on this sequence (only its save was tried). Notes for the
  firmware: cds_pause/wait_pause_ok timeouts were written for a 1 ms tick
  (RTX is 10 ms: 20 s and 20 s instead of 2 s); OTG_FS_IRQHandler calls
  usb_api->isr() without checking usb_api.
- os118's mcuapp: games list fine, slot 2 desktop load **with music**. (The
  return to the desktop then froze the debugger's stop screen half drawn:
  still to look at.)
- **ROOT CAUSE FOUND (my U1 mistake):** mcuusb.bin is linked at 0x30040000-
  0x30047FFF, but REQBUF (cdc.h) is 0x3003F800 + 0x8800 = up to 0x30048000.
  cdstate's STAGE (REQBUF+0x1300) and ssblock's 34 KB save requests write
  over the USB code and data. Then the USB interrupt runs garbage and the
  STM32 hangs: no music after a CD-state load, blank list, dead USB, failed
  saves. Free RAM for it: SRAM1 0x30014600-0x3001FFFF (after the 32 audio
  buffers at 0x30002000, before IMGINFO 0x30020000). Fix: USB_API_ADDR
  0x30018000, max 0x8000.
- **FIXED in os124 (commit f06cd5f, USB API 3; mcuapp 61872878, mcuusb
  397477C0, FPGA watch still off). Hardware test 2026-12-07 passed:** save
  works; slot load from the desktop has music; played a while; return to the
  desktop loads the games list. So the blank list and the stop-screen hang
  were also caused by the overlap, not by separate debugger bugs.
- Not caused by usb_puts (it never waits) as far as the code shows. Not
  known yet whether `debug = 8`, the PC watch, the new kernel or mcuusb is the
  trigger. Next: the same load with no PC program open, then with `debug`
  removed.

**Built 2026-12-07 (Saturn OS 1.01, os122):**
- **Finding: slot 0x3C is silent by default.** It is the resident `printk`,
  which only calls stm32_puts when `res_to_stm32` is set, which is
  `debug_flag & 8` (Firm_Saturn/main.c:1077), from `debug = 8` in
  /SAROO/saroocfg.txt (Firm_MCU saturn_utils.c, SYSINFO+8). Without it the call
  returns at once, prints nothing, and costs nothing. So **U3a needs
  `debug = 8` in saroocfg.txt.** With it, the OS's own printk lines at game
  start go to the MCU's log too.
- **mon.c:**
  - `link_puts(f, s)` splits text into lines and pieces of at most 105
    characters (printk's buffer is 128). The first piece starts `@D `, the rest
    of a long line `@D+ `.
  - Dropped and counted (`link_drop`) when the SAROO isn't there, `SS_CMD`
    (0x25897010) isn't 0, or the stopped PC is in 0x02000000-0x04FFFFFF (the
    cart: the SAROO's resident code).
  - `dl_note` sends its line too (after its saroo.log write). Its buffer grew
    from 320 to 480 bytes: the first note with a long name could pass 320.
  - `link_stop(f, why)` at every full stop, before `ui()`: stop reason, game,
    lines not sent so far, PC, SR/PR/GBR/VBR/MACH/MACL, R0-R15, the 9 code
    words PC-8..PC+8.
  - The store or watch breakpoint's address isn't in the summary yet.
- **sarlink.py `watch [file]`:** prints everything, the debugger's lines
  joined and marked `DBG>`, appends to the file, waits for the port when it's
  gone.
- **Tests (PC):** pctest rt+mt 0 wrong; `link_puts` splitting and the 2 drop
  cases checked in a stub build; `Watch` joining checked with 50 random
  chunkings; sarlink_test still OK.
- **Cost not measured yet.** Each piece is one SSCMD_PRINTF round trip plus
  the MCU's UART print of it.

### U3b: PC commands at a stop (mcuapp hook + mcuusb + KERNEL.BIN)
- **mcuapp:** in `ss_cmd_handle`'s default case,
  `if (usb_api) { SS_ARG = usb_api->sscmd(cmd); SS_CMD = 0; }`. Any command
  mcuapp doesn't know goes to mcuusb.bin, so later commands need no mcuapp
  change. API version 3.
  - That's about 20-30 bytes of ITCM, which doesn't fit comfortably in 32.
    **First free ITCM:** compile one cold file with minsize (cdimg.c: disc
    mount; or shell.c) and measure. Whole-project -Oz stays the last resort.
- **New `SSCMD_LINK` 0x0070, handled in mcuusb.bin:** the Saturn asks "any PC
  command?".
  - mcuusb answers in SS_ARG: 0 for none, else a command code.
  - Arguments go into the mailbox (TMPBUFF + 0x800; bank 2 is selected through
    ST_CTRL, as sdram_bank() does). The SDRAM lock allows this because the
    Saturn's command is pending.
- **PC commands, carried in a new link packet 'C':**
  - **virtual pad presses:** fed into `ui()`'s `down` bits, so every stop-screen
    action works remotely with no new logic;
  - **`regs`:** the summary again;
  - **`mem ADDR LEN`:** a hex dump, returned as `@M` text lines through
    printk, about 100 bytes per line. Only readable areas, using mon's
    `readable()`;
  - **`continue`, `step`, `quit`.**
- **mon polls `SSCMD_LINK` once per stop-screen frame.** The stop screen
  already waits for VBLANK, so the cost doesn't matter there.
- **Card changes:** mcuapp.bin (with ssfirm.bin as the pair), mcuusb.bin and
  KERNEL.BIN.

### U3c: stop the game from the PC (KERNEL.BIN)
- **mon's VBLANK hook polls `SSCMD_LINK` about once a second,** only while no
  stop, record or capture is in progress.
  - It saves and restores SS_ARG around the poll, and skips it if `SS_CMD != 0`.
    This is because the game's resident code may be between writing SS_ARG and
    SS_CMD.
  - A "stop" answer enters the existing stop-at-next-VBLANK path, as after the
    reset button.
- **Cost:** one round trip per second. That's well below one fast-path trap per
  frame. The poll can be turned off in the debugger's settings.

### Order and tests
1. **U3a**, then test with Metal Slug: watch shows notes and the stop summary
   live, and DEBUG.LOG after the reset agrees with it.
2. **U3b**, then test at a stop: PC pad presses, regs and mem compared with the
   stop screen.
3. **U3c**, then test: stop from the PC mid-game, check the frame-time cost
   against os121 (the busiest frame in DEBUG.LOG), and check for no glitches.
- Each step is built and copied only with your OK.

Related: `FPGA/JTAG-LINK-PLAN.md` (a JTAG route to SDRAM, kept as an option).
