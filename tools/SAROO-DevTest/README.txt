SAROO-DevTest 1.4
=================
Tests saroo_dev.h 2 (tools/saroo_dev) on a SAROO with the phase 5.1
firmware: the function table and API level, saroo_log / saroo_logf, writing
a 512 KB file to the SD card and reading it back (timed and checked),
writing at an offset, a missing file (must fail, not hang), the FPGA's
microsecond timer against 60 vblanks (1.001 s at 60 Hz, 1.2 s at 50 Hz,
within 3%), that a file call leaves the SH-2's FRT alone, and the cart RAM
size. START runs it again; the speeds are averaged over the runs.

C crashes the program on purpose (a misaligned 32-bit read): the screen
turns red and /SAROO/saroo.log gets a crash dump (registers, stack, code at
PC). Reset the console afterwards.

Files it leaves on the SD card: /SAROO/DEVTEST.BIN (512 KB) and
/SAROO/saroo.log. Delete them whenever you like.