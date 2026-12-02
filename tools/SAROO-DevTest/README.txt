SAROO-DevTest 1.7
=================
1.7: rebuilt with jo engine's clock change fix (on some boots the picture
     rolled after the 352-pixel mode's clock switch); the tests are as in 1.6.

Tests saroo_dev.h (tools/saroo_dev) on a SAROO with the phase 5.1 or later
firmware: the function table and API level, saroo_log / saroo_logf, writing
a 512 KB file to the SD card and reading it back (timed and checked),
writing at an offset, a missing file (must fail, not hang), the FPGA's
microsecond timer against 60 vblanks (1.001 s at 60 Hz, 1.2 s at 50 Hz,
within 3%), that a file call leaves the SH-2's FRT alone, the cart RAM size,
and the emulated hard disk: open (or create) a 1 MB image, 64 sectors
written and read back, 32 single-sector writes (timed), and that sectors
past the end are refused, plus /SAROO/DISK.IMG if you made one (read only:
its size, and 8 sectors read at its start and end, timed). START runs it again; the speeds are averaged over
the runs.

C crashes the program on purpose (a misaligned 32-bit read): the screen
turns red and /SAROO/saroo.log gets a crash dump (registers, stack, code at
PC). Reset the console afterwards.

Files it leaves on the SD card: /SAROO/DEVTEST.BIN (512 KB),
/SAROO/DEVDISK.IMG (1 MB) and /SAROO/saroo.log. Delete them whenever you
like. It never writes /SAROO/DISK.IMG.