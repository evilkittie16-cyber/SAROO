**Tag:** `saturn-owned-sdram-phase6-2026-12-09`  **Target:** `saturn-owned-sdram`
**Title:** saturn-owned-sdram phase 6: FPGA hard disk controller, Saturn OS 1.09 with a game debugger and save states (unofficial, experimental)
**Assets:**
- `SAROO-saturn-owned-sdram-phase6-2026-12-09.zip` (SHA-256 `06C7FB34B5E5AF92A7CFB7CE14D4CA5EE4F5EA7CA6DA363AD243CDCBC51504C2`)

Tick "Set as a pre-release".

---

Phase 6 puts a **hard disk controller in the FPGA**: the Saturn OS's disk (`DISK.VHD` on the SD card) no longer goes through the CD channel. All four files change: the FPGA, `ssfirm.bin`, `mcuapp.bin`, and a new STM32 module `mcuusb.bin`.

### Hard disk controller
- Disk registers and an 8 KB buffer in the FPGA; the STM32 moves the sectors straight between the SD card and the buffer.
- About twice as fast as the file calls (16 sectors 5.3 ms instead of 10.5 ms), and the disk works while the CD channel is busy or the console's own CD drive is on.
- Every transfer is checked end to end: tagged commands, a checksum trailer both ways, card writes read back. A bad write is refused before it reaches the card.
- Needs `DISK.VHD` in one piece on the card; otherwise the OS uses the file calls by itself.

### FPGA fixes
- A Saturn read of a SAROO register holds its value for the whole bus cycle. Before, the 1 µs timer and the disk status could read with old and new bits mixed (about 200 reads in a million).
- The STM32's address latch goes through a synchroniser (from tpunix/SAROO aaf0988).

### Saturn OS 1.09 (was 0.14)
- Menu bar, requesters, gadgets; Settings in tabs (DESKTOP, DISPLAY, SYSTEM, DEBUG); TV EDGE safe margins; interface sounds; files loaded into all the free cart RAM.
- The desktop comes back after a game as you left it.
- **Game debugger** (API level 5): the reset button stops a game; registers, code, memory, VDP2; breakpoints, write watches, stepping; RETURN TO DESKTOP without a console reset.
- **Save states**: four slots per game in `/STATE` on the SD card, saved and loaded in the game or loaded from the desktop. They include the RAM cart, the CD block's buffer and (API level 6) the SAROO CD drive's state.

### USB link
With a micro-USB socket fitted at J1 (and D7 left out), `mcuusb.bin` makes the SAROO a serial port on a Windows PC: boot log, reading SD card files, live debugger text (`sarlink.py`). Boards without the socket are unaffected.

### Install
Back up your `/SAROO` folder first (saves, `DISK.VHD`, the current firmware and `SSMaster.rbf`). Copy `ssfirm.bin`, `mcuapp.bin` and `mcuusb.bin` to `/SAROO/`, then `SSMaster.rbf` to `/SAROO/update/` and run the FPGA update. **The FPGA update has no verify: don't switch off while it runs.** Saturn OS users: put the new `KERNEL.BIN` into your `DISK.VHD`. Going back to 5.2 means its three files *and* its `KERNEL.BIN`.

### Files
| File | SHA-256 |
|---|---|
| `SAROO/update/SSMaster.rbf` | `7628A434BC30C2B3BCC02D1CAC253EDA807F29CC9BDBB4CB13195ACF77993D53` |
| `SAROO/ssfirm.bin` | `E999B924CB3455CAC2D678E945B0DB074D0E67D747A1717340351712AC8A0DC4` |
| `SAROO/mcuapp.bin` | `965848E3F7BB4AA1A75E5080DF8C0212CF52DA2EDEBF3B8CA869B27901239188` |
| `SAROO/mcuusb.bin` | `0A118EA7C902FC469CC6C169B5A36FFED9B0FE8D9338ABD2C0B4B00BD7395F4B` |
| `SAROO/BIN/BOOT@200000.BIN` (same as 5.2) | `4B290F27F79A9AEF85BCCA2A68617F565F29DB302FBFA7C4105998F9DC7F0D65` |
| `saturn_os/KERNEL.BIN` (Saturn OS 1.09) | `8ECF9DB50F61EF4BE92D4BD5F6D34EC831A915A2BC636069CC826714D789F4DD` |
| `saturn_os/DISK.VHD` (2 GB, compresses to ~2 MB) | `836BBA0B0728E906C6A63F84D8A13E4AA35A80EAD4CE3B2B2373B79823226FBC` |

Full install, going back, the OS guide, the debugger and the homebrew API (`saroo_dev.h` 11) are in `README.txt`, `saturn_os/README.txt` and `saturn_os/DEBUGGER.txt` inside the zip.

### Tested
One console, SAROO board 1.66 (64 MB SDRAM, AA24 routed, USB socket fitted):
- SAROO-HDTest 1.6, 11 runs in a row: all 11 tests pass, including 3000 back-to-back reads per protocol, the console's CD drive on, and a bad write refused; 1 million raw timer reads with no mixed value (old FPGA: 401).
- Saturn OS 1.09: games from the drawer and back to the desktop (also with the debugger), CD audio from the SAROO drive; `DISK.VHD` consistent afterwards.
- With earlier builds of this firmware on the same board: debugger stops, save states in a game and from the desktop (Metal Slug, with music), return to the desktop, the USB link.

Not tested: other consoles, boards without AA24 or with 32 MB SDRAM, the ROM-cart games. Experimental; use at your own risk.

Based on [tpunix/SAROO](https://github.com/tpunix/SAROO) (GPL-3.0). Saturn OS uses FatFs (ChaN, BSD-style licence) and jo engine (Johannes Fetz, BSD licence).
