**Tag:** `saturn-owned-sdram-phase6.2-2026-12-09`  **Target:** `saturn-owned-sdram`
**Title:** saturn-owned-sdram phase 6.2: faster hard disk writes, Saturn OS 1.11 (unofficial, experimental)
**Assets:**
- `SAROO-saturn-owned-sdram-phase6.2-2026-12-09.zip` (SHA-256 `96C1A967F7E9E98C488859C2E05FA987382BB26546BD7B8E3E9C09A5B2EC331C`)

Tick "Set as a pre-release".

---

Phase 6.2 makes the FPGA hard disk controller's writes faster, after 6.1 did the reads. Only `mcuusb.bin` and the Saturn OS change; the FPGA, `ssfirm.bin` and `mcuapp.bin` are still phase 6's.

### Overlapped writes
- The Saturn fills one half of the controller's 8 KB buffer while the STM32 checks and writes the other half to the SD card.
- The STM32 copies a write out of the FPGA buffer once, checking it as it goes, and compares the card's read-back against that copy.
- 64 sectors in 26.3 ms instead of 36 ms (about 1.4×). Every write is still checked before it reaches the card and read back afterwards. The SD card sometimes pauses for its own housekeeping, so the odd write takes longer.
- An older `mcuusb.bin` is detected with a probe that can't write, and the old path is used.

### Saturn OS 1.11
1.10 built with `saroo_dev.h` 13. With an older `mcuusb.bin` it writes as 1.10 did.

### Homebrew
`saroo_dev.h` 13 (overlapped reads and writes in `saroo_disk_read` / `saroo_disk_write`) and SAROO-HDTest 2.3, which times the overlapped write against the old way, both checked by file reads.

### Install
**From phase 6 or 6.1:** copy `ssfirm.bin`, `mcuapp.bin` and `mcuusb.bin` to `/SAROO/` (only `mcuusb.bin` is different, but they go together) and put the new `KERNEL.BIN` into your `DISK.VHD`. No FPGA update.
**From 5.2 or older:** the full phase 6 install in `README.txt`, including the FPGA update. **The FPGA update has no verify: don't switch off while it runs.**
Going back to 6 or 6.1 needs only its `mcuusb.bin`.

### Files
| File | SHA-256 |
|---|---|
| `SAROO/update/SSMaster.rbf` (same as phase 6) | `7628A434BC30C2B3BCC02D1CAC253EDA807F29CC9BDBB4CB13195ACF77993D53` |
| `SAROO/ssfirm.bin` (same as phase 6) | `E999B924CB3455CAC2D678E945B0DB074D0E67D747A1717340351712AC8A0DC4` |
| `SAROO/mcuapp.bin` (same as phase 6) | `965848E3F7BB4AA1A75E5080DF8C0212CF52DA2EDEBF3B8CA869B27901239188` |
| `SAROO/mcuusb.bin` | `96C6421A5867EBE10A76D5EBDB22018CD316D08E79C3B523A27E4E23121FA68E` |
| `SAROO/BIN/BOOT@200000.BIN` (same as 5.2) | `4B290F27F79A9AEF85BCCA2A68617F565F29DB302FBFA7C4105998F9DC7F0D65` |
| `saturn_os/KERNEL.BIN` (Saturn OS 1.11) | `2DB303FF7C52EC2CF668A0F57909F6BECD8A9D3AED42389F96B3696EF28119BA` |
| `saturn_os/DISK.VHD` (2 GB, compresses to ~2 MB) | `98309D8FE2CFA6A213CFA2C4641B30A5B169CC5C70662C73C2D3842831E7C672` |

### Tested
One console, SAROO board 1.66 (64 MB SDRAM, AA24 routed, USB socket fitted):
- SAROO-HDTest 2.3, 10 runs in a row: all 11 tests pass; the 64-sector writes (overlapped and the old way) checked by file reads and the test area put back in every run; a bad write refused.
- Saturn OS 1.11 boots, saves its settings and makes folders on `DISK.VHD`.
- Reads, the FPGA, `ssfirm.bin` and `mcuapp.bin` as tested for 6.1 and phase 6.

Not tested: other consoles, boards without AA24 or with 32 MB SDRAM, the ROM-cart games. Experimental; use at your own risk.

Based on [tpunix/SAROO](https://github.com/tpunix/SAROO) (GPL-3.0). Saturn OS uses FatFs (ChaN, BSD-style licence) and jo engine (Johannes Fetz, BSD licence).
