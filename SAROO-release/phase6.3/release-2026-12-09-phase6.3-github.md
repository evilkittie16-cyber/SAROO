**Tag:** `saturn-owned-sdram-phase6.3-2026-12-09`  **Target:** `saturn-owned-sdram`
**Title:** saturn-owned-sdram phase 6.3: copy and move files in Saturn OS 1.12 (unofficial, experimental)
**Assets:**
- `SAROO-saturn-owned-sdram-phase6.3-2026-12-09.zip` (SHA-256 `B25E05F1436BBB7C8E49001EBD86C8C8BB8A06E9B61EE0E6CF3A8376CFAEFE5D`)

Tick "Set as a pre-release".

---

Phase 6.3 adds file copy and move to Saturn OS (1.12). The firmware (`ssfirm.bin`, `mcuapp.bin`, `mcuusb.bin`) and the FPGA are the same as 6.2.

### Copy, cut and paste
- **DISK menu COPY, CUT and PASTE.** Pick a file with COPY or CUT, open another folder and PASTE.
- **CUT + PASTE** moves a file or a folder. It's instant, and a folder can't be moved into itself. KERNEL.BIN is protected, and a moved backdrop picture stays the backdrop.
- **COPY + PASTE** copies a file, with its progress in the status line. B stops it and removes the part copied. The free space is checked first.
- **Nothing is overwritten.** A copy into a folder that already has a file of that name becomes `NAME_2.EXT` (then `_3`, and so on). A move onto a taken name is refused.
- **The Hard Disk window** shows what PASTE would put there. Its free space is read again after a copy, a delete or a new folder.
- **Folders** can be moved but not yet copied.

### Install
**From 6.2:** put the new `KERNEL.BIN` into your `DISK.VHD`.
**From 6 or 6.1:** also copy `ssfirm.bin`, `mcuapp.bin` and `mcuusb.bin` to `/SAROO/`. No FPGA update is needed.
**From 5.2 or older:** follow the full phase 6 install in `README.txt`, including the FPGA update. **The FPGA update has no verify: don't switch off while it runs.**

### Files
| File | SHA-256 |
|---|---|
| `SAROO/update/SSMaster.rbf` (same as phase 6) | `7628A434BC30C2B3BCC02D1CAC253EDA807F29CC9BDBB4CB13195ACF77993D53` |
| `SAROO/ssfirm.bin` (same as phase 6) | `E999B924CB3455CAC2D678E945B0DB074D0E67D747A1717340351712AC8A0DC4` |
| `SAROO/mcuapp.bin` (same as phase 6) | `965848E3F7BB4AA1A75E5080DF8C0212CF52DA2EDEBF3B8CA869B27901239188` |
| `SAROO/mcuusb.bin` (same as 6.2) | `96C6421A5867EBE10A76D5EBDB22018CD316D08E79C3B523A27E4E23121FA68E` |
| `SAROO/BIN/BOOT@200000.BIN` (same as 5.2) | `4B290F27F79A9AEF85BCCA2A68617F565F29DB302FBFA7C4105998F9DC7F0D65` |
| `saturn_os/KERNEL.BIN` (Saturn OS 1.12) | `1F068E51BCD91C3D17B57E3F09E059A98A9F747379CFA54BC5BD1D472B48FEA3` |
| `saturn_os/DISK.VHD` (2 GB, compresses to ~2 MB) | `7466140CED7A65F19118CC2A97963203F5C670C1FAF6570A3E8A05352B35722F` |

### Tested
One console, SAROO board 1.66 (64 MB SDRAM, AA24 routed):
- Saturn OS 1.12 boots.
- On `DISK.VHD`, these all work: COPY + PASTE into another folder and into the same folder (as `NAME_2`), stopping a copy with B, and CUT + PASTE.
- The disk controller and firmware were tested as for 6.2 (SAROO-HDTest 2.3, 10 runs).

Not tested: other consoles, boards without AA24 or with 32 MB SDRAM. Experimental; use at your own risk.

Based on [tpunix/SAROO](https://github.com/tpunix/SAROO) (GPL-3.0). Saturn OS uses FatFs (ChaN, BSD-style licence) and jo engine (Johannes Fetz, BSD licence).
