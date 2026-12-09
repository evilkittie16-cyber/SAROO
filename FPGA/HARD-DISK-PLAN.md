# Hard disk controller: DISK.VHD through the FPGA, not the CD channel

Plan, 2026-12-09. This is phase 6 of the Saturn OS plan ("disk
controller: registers + 8 KB buffer in the 0x25807000 range, direct SD
sectors for a contiguous disk image").

## Status (2026-12-09, later): working on hardware (os133)

hdc1 is flashed and kept; ale1 is the rollback in SAROO/fpga_rollback.
os133 (os132 firmware + Saturn OS 1.08 + SAROO-HDTest 1.5) passed all 11
HDTest tests on 10 runs in a row (about 60,000 back-to-back reads). Timings:
fast read 1 sector 0.58 ms, 16 sectors 5.3 ms, 64 sectors 20.8 ms (file
calls: 16 sectors 10.5 ms); fast write 64 sectors 50 ms, 1 sector 1.9 ms
(every write is read back).

How it got there:

| Set | Change | Result |
|---|---|---|
| os128 | first run, saroo_dev.h 5 | HDTest passed, but in OS use one read returned the previous command's data (zeros) and the OS wiped a DISK.VHD root sector (repaired by hand) |
| os129 | 4-bit tag in HD_CMD[15:12], echoed in HD_STAT[7:4]; LBA/count read back | passed; OS used without damage |
| os130 | trailer at buffer 0x1E00 (HDT1, LBA, seq/cmd/count, sum) on tagged commands of up to 15 sectors, both ways; bad write refused (result 4) | 1 bad read in 3000 not caught by the checks |
| os131 | STM32 poisons the AXI buffer before each SD read, reads back each write | the bad reads were timeouts (-4), no data |
| os132 | STM32 reads registers until two agree, rereads its result; Saturn resends stalled commands | still -4, with 0 resends: not real stalls |
| os133 | saroo_time_us returned 0 on one bad read of the SAROO ID; header 10: ID must fail 3 times, disk loops ignore clock steps of 50 ms or more | 10/10 runs pass, 653 bad clock reads ignored |

Lesson: the Saturn's reads of SAROO registers go wrong about 65 times per
million. No decision may rest on a single read.

Cause of the clock misreads, found in SSMaster.v: ss_bcr_data_out was
reloaded on every 100 MHz clock, also while the Saturn latched it, so a
register that changed then (the 1 us timer, HD_STAT) could come out with
old and new bits mixed. Two fixes (os134). On hardware: OS 1.09 on hdc1
gave TIME 0 with RAW CLOCK 401 bad steps per 1M reads; with ssh1 flashed
(hdc1 kept as the rollback) HDTest 1.6 passed 11 of 11 runs with RAW CLOCK
0 and every fix counter 0.

- saroo_dev.h 11 (Saturn OS 1.09): saroo_time_us reads HI-LO-HI-LO and
  accepts only when the two low halves are within 8 us. SAROO-HDTest 1.6
  counts bad steps in 1M raw clock reads (row 2), to compare FPGA images.
- FPGA ssh1 ([HOLD], SAROO-release/test/SSMaster_ssh1_UNTESTED.rbf, CRC
  16B085CC, seed 4; worst setup +0.501 ns, hold +0.168 ns at all corners):
  the register value follows the address until a chip select has been seen
  for 3 clocks and RD for 2, then holds until the cycle ends. Data is valid
  as early as before. tb_hdc.sv: HD_STAT finishing and the timer ticking
  during a long read keep the value steady (both checks fail without the
  hold); 35 checks pass.

### Original build status (os128)

| Part | Where | State |
|---|---|---|
| FPGA hdc1 | SAROO-release/test/SSMaster_hdc1_UNTESTED.rbf (CRC CC17AA3B), seed 2 | worst slack +0.176 ns; top-level ModelSim test (FPGA/sim/run_hdc.ps1) 30 checks pass |
| mcuapp + mcuusb (API 4) | SAROO-release/test/os128 | 65,408 / 65,536 B ITCM; module 18,944 B |
| Saturn OS 1.03 kernel | os128/KERNEL.BIN | saroo_dev.h 5 (fast path) |
| Boot loader | tools/saturn_os/boot | rebuilt with saroo_dev.h 5; not in the test set (the old one keeps working; it reads KERNEL.BIN through the file calls) |
| SAROO-HDTest 1.0 | os128/SAROO-HDTest (game.cue/bin) | 8 tests: fast vs file compare over the disk, footer, times, gap writes (sectors 1024-1087, put back), bounds, real CD on |

Changes from the plan below, made while building:

- hd() does the transfer itself, synchronously in sirq_task (no thread
  flag): the Saturn is waiting anyway, and every fs_lock holder only does
  card work while holding it, so sirq_task can't deadlock on it. Other
  Saturn commands wait for the transfer (at most 16 sectors).
- FMC copies are 32-bit (two 16-bit FMC accesses each).
- New FPGA multicycle constraint on fsmc_addr (SSMaster.sdc [HDC]): the
  ALE synchronizer acts on the third edge after ALE.
- HD_STAT results: 0 OK, 1 bad request, 2 SD error, 3 no mapped image.
  saroo_dev.h returns -5 - result.

Hardware order: (1) os128 mcuapp + mcuusb + ssfirm on ale1: everything
must work as on os127 (the controller isn't there: ST_STAT bit 3 always
reads 0 on ale1). (2) flash hdc1 by auto_update, ale1 kept as
SAROO/update rollback; check the USB log for "[hd] DISK.VHD mapped";
run SAROO-HDTest; then the OS (About shows 1.03) and the OS with CD
audio playing.

Decisions (user, 2026-12-09):

- Goal: faster disk calls AND a disk that works while the CD channel is
  busy or the real CD drive is on.
- STM32 code goes in the USB module (mcuusb.bin becomes the extension
  module: USB + disk). mcuapp only gets a small hook.
- The FPGA image is tested by flashing it, with the current image (ale1)
  kept on the card to flash back, as for ale1.

## Why

Today every OS disk call (saroo_disk_read/write in saroo_dev.h) is a
whole-file request through the CD data FIFO: SS_CMD FILERD/FILEWR, the
FIFO turned round twice, f_open + f_lseek + f_read/f_write + f_close of
/SAROO/DISK.VHD on the STM32. Measured (2026-12-02): about 5 ms fixed per
call, 8 sectors 7.2-10 ms, 32 KB read 16.5 ms, 32 KB write 83 ms. And:

- The FIFO belongs to CD emulation: while a CD transfer is open the STM32
  refuses file requests (blk_file_busy), and with the real CD drive on
  the OS has no disk at all.
- FatFs work per call (directory lookup, cluster walk) is repeated for
  every few sectors the OS's FAT driver asks for.

## Design

### The path

1. The Saturn writes LBA and count (1-16 sectors) into new FPGA registers,
   for a write fills the FPGA's 8 KB disk buffer first, then writes the
   command register. The FPGA sets "busy" and raises a new STM32
   interrupt bit.
2. mcuapp's sirq_task sees the bit and calls the module (usb_api->hd()),
   which wakes the module's disk thread. Nothing else in mcuapp changes.
3. The disk thread maps the LBA to an SD card sector with arithmetic
   (DISK.VHD is checked contiguous once, at start), reads or writes the
   card directly under fs_lock (no f_open, no FatFs per call), and copies
   between the card and the FPGA buffer, 4 KB at a time.
4. It writes the result into the status register; the FPGA clears busy.
5. The Saturn polls the status register (a "done" interrupt can come
   later) and for a read copies the buffer out.

No SDRAM, no CD FIFO, no SS_CMD: CD emulation, CD audio, the real CD
drive and the OS's disk no longer share anything but the card (fs_lock).

Expected: one call of 16 sectors about 2-3 ms (SD read ~1 ms, STM32 copy
into the FPGA ~0.4 ms, Saturn copy out ~1 ms), a 1-sector call well
under 1 ms (was ~5 ms). Writes are bound by the card (it was 83 ms per
32 KB through FatFs; raw multi-block writes should be much faster, to be
measured).

### FPGA (SSMaster.v)

New block [HDC], beside the STM32 link, not in it:

- Buffer: 8 KB true dual-port RAM (4096 x 16, 8 of the 30 M9K; 4 used
  now).
  - Saturn side: CS2 0x25804000-0x25805FFF (SS_ADDR[14:13] = 10). 16-bit
    reads and writes; bytes in the same order on both sides (the Saturn
    side swaps the two bytes, as the CD FIFO port does).
  - STM32 side: FMC 0x60800000-0x60801FFF (fsmc_addr[23] = 1). All the
    existing register decodes get fsmc_addr[23] == 0 so a buffer access
    never also hits a register alias. Buffer reads go through the
    registered st_reg_data_out mux (two clocks from address to data; the
    wait is released about four clocks after ALE), not into the ST_AD
    pin mux, which has no timing slack to spare.
- Registers, Saturn side at 0x25807040 (the existing ones at
  0x25807000-0x2580703F get SS_ADDR[6] == 0 so the two never alias):

  | Saturn | STM32 (FMC 0x600000xx) | Name | |
  |---|---|---|---|
  | 0x25807040 | 0x40 | HD_ID | reads 0x4844 "HD": the controller is there (an old FPGA reads 0x5253, the 0x25807000 alias) |
  | 0x25807044 | 0x44 | HD_LBA_H | Saturn writes, STM32 reads |
  | 0x25807046 | 0x46 | HD_LBA_L | |
  | 0x25807048 | 0x48 | HD_COUNT | sectors, 1-16 |
  | 0x2580704A | 0x4A | HD_CMD | Saturn writes 1 read, 2 write: sets busy + the STM32 interrupt |
  | 0x2580704C | 0x4C | HD_STAT | bit 15 busy (FPGA), bits 7-0 result (STM32 writes it, which clears busy); 0 OK |
  | 0x25807050 | 0x50 | HD_SECT_H | disk size in sectors, written by the STM32 when DISK.VHD is mapped; 0 = no fast path |
  | 0x25807052 | 0x52 | HD_SECT_L | |

- STM32 interrupt: new ST_STAT bit 3 (st_irq_hd), enabled by ST_CTRL bit 3,
  cleared like bits 0-2 (write 1 to ST_STAT).
- About 100 LEs. Must meet timing at all corners (seed sweep as for ale1).

Check on hardware: 0x25804000 and 0x25807040 must answer with the real CD
drive on (the 0x25807000 registers are expected to; the real CD block
uses addresses whose SS_ADDR[14:12] is 000).

### STM32

mcuapp (ITCM, 32 bytes free today):

- sirq_task: also wake on ST_STAT bit 3 (masks 7 -> 0xF in sirq_task and
  EXTI1_IRQHandler, ST_CTRL |= 0xF); on bit 3 call usb_api->hd() if the
  module is loaded.
- Services table gets four more entries: sd_read_sector, sd_write_sector,
  f_open's FATFS object (to invalidate its sector window after a raw
  write: FF_FS_TINY = 1, so file data passes through fs->win) and the
  module's FPGA-check hook.
- Room: the os127 FPGA_CHECK logging moves into the module (it runs from
  the module's thread instead of led_task), which frees ~150 bytes.

mcuusb.bin -> module version 4 (USB_API_VERSION 4, still at 0x30018000,
17.5 KB of 32 KB used):

- New table entry hd(): sets a thread flag, never blocks.
- Disk thread, at start: open /SAROO/DISK.VHD, walk it cluster by cluster
  with f_lseek and check every cluster follows the last (any FAT or
  exFAT card). Contiguous: write its size into HD_SECT. Not contiguous or
  missing: HD_SECT = 0 and a line in the log; the OS then keeps using the
  file calls. The VHD footer is the last sector; the OS's own size check
  already leaves it out.
- Per command: LBA + count checked against the size; card sector =
  first sector + LBA; read or write 8 sectors at a time through the free
  4 KB of AXI SRAM at 0x24001000 (the SD controller's DMA can't reach the
  module's own SRAM); 16-bit copies to/from 0x60800000. fs_lock is held
  per 4 KB, so CD audio keeps playing. After a write, if fs->winsect is
  one of the written sectors, it is invalidated.
- ITCM is not touched; if mcuusb.bin is missing the controller reports
  HD_SECT = 0 and nothing changes for the OS.

### Saturn

saroo_dev.h (kernel and boot loader): saroo_disk_open() uses the fast
path when HD_ID reads 0x4844, HD_SECT is not 0 and the path is
/SAROO/DISK.VHD; otherwise everything stays as today. saroo_disk_read /
saroo_disk_write split calls into 16-sector pieces, wait for busy to
clear (with a timeout -> error), copy with 16-bit accesses. diskio.c and
everything above it don't change. A new API level isn't needed: the
check is on the hardware itself.

## Steps

1. FPGA [HDC]: buffer + registers + interrupt bit; Quartus seed sweep;
   simulation of the two ports (Saturn and STM32 timing, as for change 8).
2. mcuapp hook + services; module version 4 with the disk thread and the
   moved FPGA check. Without the new FPGA, HD_ID reads 0x5253 and the
   module stays idle: this mcuapp/mcuusb pair is safe on ale1.
3. saroo_dev.h fast path; a DevTest/kernel test: speed table (1, 8, 16
   sectors, read and write) and a compare of fast-path reads against
   file-call reads over the whole disk.
4. Hardware, in this order: new mcuapp + mcuusb on ale1 (nothing must
   change); then flash the FPGA (auto_update, ale1 kept in
   SAROO/fpga_rollback); disk test; OS normal use; disk use with the real
   CD drive on and with CD audio playing from an image.

## Risks

- FPGA timing on the STM32 side: one more address bit in every register
  decode. If a seed sweep can't pass, the buffer moves to a decode that
  only adds a term on writes.
- The FPGA image has no verify. Rollback is the same as ale1 (the
  STM32 flashes through the FPGA's own registers, which [HDC] doesn't
  change); if that ever fails, the ST-Link + JTAG path.
- DISK.VHD fragmented on the card (copied onto a nearly full card):
  detected, falls back to the file path. Fix by copying it to an empty
  card or reformatting.
- Raw writes vs FatFs: the only cached copy is fs->win (invalidated);
  nothing else on the STM32 opens DISK.VHD for writing while the OS runs.
