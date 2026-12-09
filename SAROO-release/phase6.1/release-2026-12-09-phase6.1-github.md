**Tag:** `saturn-owned-sdram-phase6.1-2026-12-09`  **Target:** `saturn-owned-sdram`
**Title:** saturn-owned-sdram phase 6.1: faster hard disk reads, Saturn OS 1.10 (unofficial, experimental)
**Assets:**
- `SAROO-saturn-owned-sdram-phase6.1-2026-12-09.zip` (SHA-256 `DE18531198C1C159DF0967ED8A6CB2E18DD0D22E94A3FA54E70DDFAC380B2BB8`)

Tick "Set as a pre-release".

---

Phase 6.1 makes the FPGA hard disk controller's reads faster. Only `mcuusb.bin` and the Saturn OS change; the FPGA, `ssfirm.bin` and `mcuapp.bin` are phase 6's.

### Overlapped reads
- The STM32 fills one half of the controller's 8 KB buffer while the Saturn copies out the other half (the buffer is dual-port RAM, so no FPGA change).
- 64 sectors in 13.0 ms instead of 20.9 ms (1.6×), 16 sectors in 3.9 ms instead of 5.2 ms; single sectors unchanged (0.58 ms). Reads are now limited by the cartridge bus.
- Every piece is still checked by its trailer and read again on its own if bad. An older `mcuusb.bin` is detected and the old path used.

### Saturn OS 1.10
Phase 6's 1.09 built with `saroo_dev.h` 12. With an older `mcuusb.bin` it reads as 1.09 did.

### Homebrew
`saroo_dev.h` 12 (overlapped reads in `saroo_disk_read`) and SAROO-HDTest 2.1, which times the overlapped read against the old path and compares them word by word.

### Install
**From phase 6:** copy `ssfirm.bin`, `mcuapp.bin` and `mcuusb.bin` to `/SAROO/` (only `mcuusb.bin` is different, but they go together) and put the new `KERNEL.BIN` into your `DISK.VHD`. No FPGA update.
**From 5.2 or older:** the full phase 6 install in `README.txt`, including the FPGA update. **The FPGA update has no verify: don't switch off while it runs.**
Going back to phase 6 needs only its `mcuusb.bin`.

### Files
| File | SHA-256 |
|---|---|
| `SAROO/update/SSMaster.rbf` (same as phase 6) | `7628A434BC30C2B3BCC02D1CAC253EDA807F29CC9BDBB4CB13195ACF77993D53` |
| `SAROO/ssfirm.bin` (same as phase 6) | `E999B924CB3455CAC2D678E945B0DB074D0E67D747A1717340351712AC8A0DC4` |
| `SAROO/mcuapp.bin` (same as phase 6) | `965848E3F7BB4AA1A75E5080DF8C0212CF52DA2EDEBF3B8CA869B27901239188` |
| `SAROO/mcuusb.bin` | `B28D1CA479A0A4C2F8F78D9FAC9AB5C9515C2E18DCD2994CDFA4AA04B6D22B5F` |
| `SAROO/BIN/BOOT@200000.BIN` (same as 5.2) | `4B290F27F79A9AEF85BCCA2A68617F565F29DB302FBFA7C4105998F9DC7F0D65` |
| `saturn_os/KERNEL.BIN` (Saturn OS 1.10) | `2204350DF5985B4834C333AE602D1848E1F07312CC2B31D63FB4E979C3F45C2A` |
| `saturn_os/DISK.VHD` (2 GB, compresses to ~2 MB) | `EB4740AD620FE90D87EECDEBC6FEE7CE9C0F2572B06DD0C05E930E202185698F` |

### Tested
One console, SAROO board 1.66 (64 MB SDRAM, AA24 routed, USB socket fitted):
- SAROO-HDTest 2.1, 11 runs in a row: all 11 tests pass; the 64-sector overlapped read matched the old path word for word in every run (also 10 runs each of HDTest 1.9 and 2.0 with the same module).
- Saturn OS 1.10 boots from `DISK.VHD`.
- The FPGA, `ssfirm.bin` and `mcuapp.bin` as tested for phase 6.

Not tested: other consoles, boards without AA24 or with 32 MB SDRAM, the ROM-cart games. Experimental; use at your own risk.

Based on [tpunix/SAROO](https://github.com/tpunix/SAROO) (GPL-3.0). Saturn OS uses FatFs (ChaN, BSD-style licence) and jo engine (Johannes Fetz, BSD licence).
