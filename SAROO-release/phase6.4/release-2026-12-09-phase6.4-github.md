**Tag:** `saturn-owned-sdram-phase6.4-2026-12-09`  **Target:** `saturn-owned-sdram`
**Title:** saturn-owned-sdram phase 6.4: the PC remote desktop for Saturn OS 1.15 (unofficial, experimental)
**Assets:**
- `SAROO-saturn-owned-sdram-phase6.4-2026-12-09.zip` (SHA-256 `6040D85331A5322CF8B1D4FCD0403B1F8D525EC8A413F8AFCF629744E71D3B47`)

Tick "Set as a pre-release".

---

Phase 6.4 adds a remote desktop: a Windows PC can show the Saturn OS desktop and control it over the SAROO's USB link. It needs the micro-USB socket at J1. This release has a new `mcuusb.bin` and Saturn OS 1.15. `ssfirm.bin`, `mcuapp.bin` and the FPGA are the same as phase 6.

### The PC remote
- **`saturn_os/sarview.py`** needs Python 3 with tkinter and nothing else to download. Start it with `python sarview.py COM6`.
  - It opens a window with a live picture of the desktop: the windows, the text, and the icons and covers.
  - The mouse moves the pointer: left button is A, right button is B.
  - Keys: arrows are the d-pad, Enter is A, Esc is B, Tab is START, Page Up/Down are L/R.
- **GAMES** lists the SAROO's games. START boots one; MOUNT puts it in the CD drive window.
- **SCREENSHOT** saves a PNG.
- **The log panel** shows the board's text and Saturn OS's own log lines.
- **SPEED TEST** measures the link: about 700 KB/s on the test board.
- **Effect on the Saturn:** the desktop never waits for the PC. While a viewer is connected, Saturn OS sends at most one 3.5 KB piece and spends a few ms per frame on it. Settings > SYSTEM > PC REMOTE (USB) turns it off completely.
- **Homebrew:** `saroo_dev.h` 14 adds `saroo_link_send()` and `saroo_link_poll()`. SAROO-HDTest 2.4 is included.

### Install
**From 6.3:**
1. Copy the new `mcuusb.bin` to `/SAROO/` with `ssfirm.bin` and `mcuapp.bin`, as always.
2. Put the new `KERNEL.BIN` into your `DISK.VHD`.

**From 6, 6.1 or 6.2:** the same two steps. No FPGA update is needed.

**From 5.2 or older:** follow the full phase 6 install in `README.txt`, including the FPGA update. **The FPGA update has no verify: don't switch off while it runs.**

### Files
| File | SHA-256 |
|---|---|
| `SAROO/update/SSMaster.rbf` (same as phase 6) | `7628A434BC30C2B3BCC02D1CAC253EDA807F29CC9BDBB4CB13195ACF77993D53` |
| `SAROO/ssfirm.bin` (same as phase 6) | `E999B924CB3455CAC2D678E945B0DB074D0E67D747A1717340351712AC8A0DC4` |
| `SAROO/mcuapp.bin` (same as phase 6) | `965848E3F7BB4AA1A75E5080DF8C0212CF52DA2EDEBF3B8CA869B27901239188` |
| `SAROO/mcuusb.bin` (new) | `11D544BC3DB6A7C38DA0EAF2AA8CDC344B8A8B41B9A8F4C0D8553AADE1D7CF54` |
| `SAROO/BIN/BOOT@200000.BIN` (same as 5.2) | `4B290F27F79A9AEF85BCCA2A68617F565F29DB302FBFA7C4105998F9DC7F0D65` |
| `saturn_os/KERNEL.BIN` (Saturn OS 1.15) | `4C52ECDEA49426966C70ED0F1975C23AA8F4FE28A05BD85DB25AF095DB1814A6` |
| `saturn_os/DISK.VHD` (2 GB, compresses to ~2 MB) | `8A37704F1998DEF0AAFB5DC26C4B7AD0C77D111FD8DF31C3FE44AB0231080FEC` |
| `saturn_os/sarview.py` | `E6949745E816A35ADDD9AA1C1CCEA5B12D8AF28EA2DEDAE8D82D740E19D3F01B` |

### Tested
One console, SAROO board 1.66 (64 MB SDRAM, AA24 routed), USB socket at J1:
- **Control:** the PC drives the desktop: menus, windows, and stopping a copy.
- **Picture:** it matched the TV in every window tried, including the games drawer's covers, dragging a window, the backdrop on and off, and a screen-mode change.
- **Viewer features:** the games list, MOUNT and START, the log lines and the PC REMOTE switch all work.
- **Link:** 697 KB/s with no damaged packets.
- **Disk:** SAROO-HDTest passes all tests with the new `mcuusb.bin`.

Not tested: other consoles, boards without AA24 or with 32 MB SDRAM, PCs other than Windows 11. Experimental; use at your own risk.

Based on [tpunix/SAROO](https://github.com/tpunix/SAROO) (GPL-3.0). Saturn OS uses FatFs (ChaN, BSD-style licence) and jo engine (Johannes Fetz, BSD licence).
