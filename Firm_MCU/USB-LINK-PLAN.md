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

Related: `FPGA/JTAG-LINK-PLAN.md` (a JTAG route to SDRAM, kept as an option).
