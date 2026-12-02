SAROO-DevTest 1.0
=================
Tests saroo_dev.h (tools/saroo_dev) on a SAROO with the phase 5 firmware:
the SAROO function table, appending to /SAROO/saroo.log, writing a 512 KB
file to the SD card and reading it back (timed and checked), writing at an
offset, and reading a missing file (must fail, not hang). START runs it
again; the speeds are averaged over the runs.

Files it leaves on the SD card: /SAROO/DEVTEST.BIN (512 KB) and
/SAROO/saroo.log (one start line and one result line per run). Delete them
whenever you like.
